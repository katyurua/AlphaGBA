#pragma once

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <atomic>
#include <unistd.h>

namespace alphagba {

enum class LanState : int32_t {
    Idle = 0,
    Hosting = 1,
    Connecting = 2,
    Connected = 3,
    Error = 4,
};

enum class LanRole : int32_t {
    Host = 0,   // P1 / Master (ID=0, SI=0)
    Client = 1, // P2 / Slave  (ID=1, SI=1)
};

enum class LanMsgType : uint8_t {
    Hello = 1,
    TxUpdate = 2,
    MultiPkt = 3,
    Ping = 4,
    Pong = 5,
    Disconnect = 6,
    Ready = 7,
};

struct LanPacket {
    uint16_t p0 = 0xFFFF;
    uint16_t p1 = 0xFFFF;
    uint32_t seq = 0;
};

struct LanFrame {
    uint8_t type = 0;
    uint16_t flags = 0;
    uint16_t p0 = 0xFFFF;
    uint16_t p1 = 0xFFFF;
    uint32_t seq = 0;

    static constexpr uint8_t kMagic = 0xA7;
    static constexpr size_t kSize = 12;

    void encode(uint8_t out[kSize]) const {
        out[0] = kMagic;
        out[1] = type;
        out[2] = static_cast<uint8_t>(flags & 0xFFu);
        out[3] = static_cast<uint8_t>((flags >> 8) & 0xFFu);
        out[4] = static_cast<uint8_t>(p0 & 0xFFu);
        out[5] = static_cast<uint8_t>((p0 >> 8) & 0xFFu);
        out[6] = static_cast<uint8_t>(p1 & 0xFFu);
        out[7] = static_cast<uint8_t>((p1 >> 8) & 0xFFu);
        out[8] = static_cast<uint8_t>(seq & 0xFFu);
        out[9] = static_cast<uint8_t>((seq >> 8) & 0xFFu);
        out[10] = static_cast<uint8_t>((seq >> 16) & 0xFFu);
        out[11] = static_cast<uint8_t>((seq >> 24) & 0xFFu);
    }

    static bool decode(const uint8_t in[kSize], LanFrame& f) {
        if (in[0] != kMagic) return false;
        f.type = in[1];
        f.flags = static_cast<uint16_t>(in[2]) | (static_cast<uint16_t>(in[3]) << 8);
        f.p0 = static_cast<uint16_t>(in[4]) | (static_cast<uint16_t>(in[5]) << 8);
        f.p1 = static_cast<uint16_t>(in[6]) | (static_cast<uint16_t>(in[7]) << 8);
        f.seq = static_cast<uint32_t>(in[8]) |
                (static_cast<uint32_t>(in[9]) << 8) |
                (static_cast<uint32_t>(in[10]) << 16) |
                (static_cast<uint32_t>(in[11]) << 24);
        return true;
    }
};

struct LanDebugSnapshot {
    int32_t state = 0;
    int32_t role = 0;
    int32_t port = 45678;
    int32_t rttMs = -1;
    int32_t txCount = 0;
    int32_t rxCount = 0;
    uint32_t packetSeq = 0;
    uint16_t localTxWord = 0xFFFF;
    uint16_t remoteTxWord = 0xFFFF;
    bool localInMulti = false;
    bool peerInMulti = false;
    size_t outQueueSize = 0;
    size_t rxQueueSize = 0;
};

struct LanStatus {
    int32_t state = 0;
    int32_t role = 0;
    int32_t rttMs = -1;
    int32_t txCount = 0;
    int32_t rxCount = 0;
    int32_t port = 45678;
};

// Non-blocking TCP transport with dedicated IO thread.
// Emulation thread never stalls on network syscalls.
class LanLinkTransport {
public:
    static constexpr int kDefaultPort = 45678;
    static constexpr size_t kMaxOutQueue = 128;
    static constexpr size_t kMaxRxQueue = 64;

    ~LanLinkTransport() { stop(); }

    bool startHost(int port) {
        stop();
        if (port <= 0 || port > 65535) port = kDefaultPort;
        role_.store(static_cast<int32_t>(LanRole::Host), std::memory_order_release);
        port_.store(port, std::memory_order_release);
        state_.store(static_cast<int32_t>(LanState::Hosting), std::memory_order_release);
        resetCounters();

        int listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listenFd < 0) {
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            return false;
        }
        int opt = 1;
        ::setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        setNonBlocking(listenFd);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(static_cast<uint16_t>(port));

        if (::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
            ::listen(listenFd, 1) < 0) {
            ::close(listenFd);
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            return false;
        }

        listenFd_.store(listenFd, std::memory_order_release);
        running_.store(true, std::memory_order_release);
        ioThread_ = std::thread([this]() { hostLoop(); });
        return true;
    }

    bool startClient(const std::string& hostIp, int port) {
        stop();
        if (port <= 0 || port > 65535) port = kDefaultPort;
        if (hostIp.empty()) {
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            return false;
        }
        role_.store(static_cast<int32_t>(LanRole::Client), std::memory_order_release);
        port_.store(port, std::memory_order_release);
        hostIp_ = hostIp;
        state_.store(static_cast<int32_t>(LanState::Connecting), std::memory_order_release);
        resetCounters();

        running_.store(true, std::memory_order_release);
        ioThread_ = std::thread([this]() { clientLoop(); });
        return true;
    }

    void stop() {
        const bool wasRunning = running_.exchange(false, std::memory_order_acq_rel);
        const int pfd = peerFd_.exchange(-1, std::memory_order_acq_rel);
        if (pfd >= 0) {
            // Best-effort disconnect frame
            LanFrame bye{};
            bye.type = static_cast<uint8_t>(LanMsgType::Disconnect);
            uint8_t raw[LanFrame::kSize];
            bye.encode(raw);
            ::send(pfd, raw, LanFrame::kSize, MSG_NOSIGNAL);
            ::shutdown(pfd, SHUT_RDWR);
            ::close(pfd);
        }
        const int lfd = listenFd_.exchange(-1, std::memory_order_acq_rel);
        if (lfd >= 0) {
            ::shutdown(lfd, SHUT_RDWR);
            ::close(lfd);
        }
        if (wasRunning && ioThread_.joinable()) {
            ioThread_.join();
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            outQueue_.clear();
            rxQueue_.clear();
            remoteTxWord_ = 0xFFFF;
            localTxWord_ = 0xFFFF;
            peerInMulti_ = false;
            localInMulti_ = false;
        }
        rttMs_.store(-1, std::memory_order_release);
        state_.store(static_cast<int32_t>(LanState::Idle), std::memory_order_release);
    }

    bool isActive() const {
        const int32_t s = state_.load(std::memory_order_acquire);
        return s == static_cast<int32_t>(LanState::Hosting) ||
               s == static_cast<int32_t>(LanState::Connecting) ||
               s == static_cast<int32_t>(LanState::Connected);
    }

    bool isConnected() const {
        return state_.load(std::memory_order_acquire) == static_cast<int32_t>(LanState::Connected);
    }

    bool isHost() const {
        return role_.load(std::memory_order_acquire) == static_cast<int32_t>(LanRole::Host);
    }

    LanDebugSnapshot getDebugSnapshot() const {
        LanDebugSnapshot d;
        d.state = state_.load(std::memory_order_acquire);
        d.role = role_.load(std::memory_order_acquire);
        d.port = port_.load(std::memory_order_relaxed);
        d.rttMs = rttMs_.load(std::memory_order_acquire);
        d.txCount = txCount_.load(std::memory_order_relaxed);
        d.rxCount = rxCount_.load(std::memory_order_relaxed);
        d.packetSeq = packetSeq_.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mutex_);
        d.localTxWord = localTxWord_;
        d.remoteTxWord = remoteTxWord_;
        d.localInMulti = localInMulti_;
        d.peerInMulti = peerInMulti_;
        d.outQueueSize = outQueue_.size();
        d.rxQueueSize = rxQueue_.size();
        return d;
    }

    LanStatus getStatus() const {
        LanStatus st;
        st.state = state_.load(std::memory_order_acquire);
        st.role = role_.load(std::memory_order_acquire);
        st.rttMs = rttMs_.load(std::memory_order_acquire);
        st.txCount = txCount_.load(std::memory_order_relaxed);
        st.rxCount = rxCount_.load(std::memory_order_relaxed);
        st.port = port_.load(std::memory_order_relaxed);
        return st;
    }

    void setLocalInMulti(bool inMulti) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            localInMulti_ = inMulti;
        }
        if (isConnected()) {
            LanFrame f{};
            f.type = static_cast<uint8_t>(LanMsgType::Ready);
            f.flags = inMulti ? 1u : 0u;
            enqueueOut(f);
        }
    }

    bool isPeerInMulti() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return peerInMulti_;
    }

    void setLocalTxWord(uint16_t word, bool notifyPeer) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            changed = (word != localTxWord_);
            localTxWord_ = word;
        }
        if (notifyPeer && changed && isConnected()) {
            LanFrame f{};
            f.type = static_cast<uint8_t>(LanMsgType::TxUpdate);
            if (isHost()) {
                f.p0 = word;
            } else {
                f.p1 = word;
            }
            enqueueOut(f);
        }
    }

    uint16_t getLocalTxWord() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return localTxWord_;
    }

    uint16_t getRemoteTxWord() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return remoteTxWord_;
    }

    void sendMultiPacket(uint16_t p0, uint16_t p1) {
        const uint32_t seq = packetSeq_.fetch_add(1, std::memory_order_relaxed) + 1;
        LanFrame f{};
        f.type = static_cast<uint8_t>(LanMsgType::MultiPkt);
        f.p0 = p0;
        f.p1 = p1;
        f.seq = seq;
        enqueueOut(f);
        txCount_.fetch_add(1, std::memory_order_relaxed);
    }

    bool popRxPacket(LanPacket& outPkt) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (rxQueue_.empty()) return false;
        outPkt = rxQueue_.front();
        rxQueue_.pop_front();
        return true;
    }

    bool hasRxPacket() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !rxQueue_.empty();
    }

private:
    static void setNonBlocking(int fd) {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
    }

    static void configureTcpSocket(int fd) {
        int nodelay = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        int keepalive = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
    }

    void resetCounters() {
        rttMs_.store(-1, std::memory_order_release);
        txCount_.store(0, std::memory_order_relaxed);
        rxCount_.store(0, std::memory_order_relaxed);
        packetSeq_.store(0, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mutex_);
        outQueue_.clear();
        rxQueue_.clear();
        remoteTxWord_ = 0xFFFF;
        localTxWord_ = 0xFFFF;
        peerInMulti_ = false;
    }

    void enqueueOut(const LanFrame& f) {
        std::lock_guard<std::mutex> lock(mutex_);
        outQueue_.push_back(f);
        if (outQueue_.size() > kMaxOutQueue) {
            outQueue_.pop_front();
        }
    }

    void hostLoop() {
        while (running_.load(std::memory_order_acquire)) {
            const int lfd = listenFd_.load(std::memory_order_acquire);
            if (lfd < 0) break;

            pollfd pfd{};
            pfd.fd = lfd;
            pfd.events = POLLIN;
            const int pr = ::poll(&pfd, 1, 100);
            if (!running_.load(std::memory_order_acquire)) break;
            if (pr <= 0) continue;

            sockaddr_in cliAddr{};
            socklen_t cliLen = sizeof(cliAddr);
            int cfd = ::accept(lfd, reinterpret_cast<sockaddr*>(&cliAddr), &cliLen);
            if (cfd < 0) continue;

            configureTcpSocket(cfd);
            setNonBlocking(cfd);
            peerFd_.store(cfd, std::memory_order_release);
            state_.store(static_cast<int32_t>(LanState::Connected), std::memory_order_release);

            // Send initial HELLO
            {
                LanFrame hello{};
                hello.type = static_cast<uint8_t>(LanMsgType::Hello);
                std::lock_guard<std::mutex> lock(mutex_);
                hello.flags = localInMulti_ ? 1u : 0u;
                hello.p0 = localTxWord_;
                outQueue_.push_back(hello);
            }

            pumpPeerLoop(cfd);

            const int oldPeer = peerFd_.exchange(-1, std::memory_order_acq_rel);
            if (oldPeer >= 0) {
                ::shutdown(oldPeer, SHUT_RDWR);
                ::close(oldPeer);
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                peerInMulti_ = false;
                remoteTxWord_ = 0xFFFF;
                outQueue_.clear();
                rxQueue_.clear();
            }
            rttMs_.store(-1, std::memory_order_release);
            if (running_.load(std::memory_order_acquire)) {
                state_.store(static_cast<int32_t>(LanState::Hosting), std::memory_order_release);
            }
        }
    }

    void clientLoop() {
        const int port = port_.load(std::memory_order_acquire);
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            running_.store(false, std::memory_order_release);
            return;
        }
        configureTcpSocket(fd);
        setNonBlocking(fd);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(port));
        if (::inet_pton(AF_INET, hostIp_.c_str(), &addr.sin_addr) != 1) {
            ::close(fd);
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            running_.store(false, std::memory_order_release);
            return;
        }

        int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        if (rc < 0 && errno != EINPROGRESS) {
            ::close(fd);
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            running_.store(false, std::memory_order_release);
            return;
        }

        if (rc < 0) {
            int waitedMs = 0;
            bool connected = false;
            while (running_.load(std::memory_order_acquire) && waitedMs < 5000) {
                pollfd pfd{};
                pfd.fd = fd;
                pfd.events = POLLOUT;
                const int pr = ::poll(&pfd, 1, 100);
                waitedMs += 100;
                if (pr > 0) {
                    int soErr = 0;
                    socklen_t len = sizeof(soErr);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 && soErr == 0) {
                        connected = true;
                        break;
                    } else {
                        break;
                    }
                }
            }
            if (!connected) {
                ::close(fd);
                if (running_.load(std::memory_order_acquire)) {
                    state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
                    running_.store(false, std::memory_order_release);
                }
                return;
            }
        }

        peerFd_.store(fd, std::memory_order_release);
        state_.store(static_cast<int32_t>(LanState::Connected), std::memory_order_release);

        {
            LanFrame hello{};
            hello.type = static_cast<uint8_t>(LanMsgType::Hello);
            std::lock_guard<std::mutex> lock(mutex_);
            hello.flags = localInMulti_ ? 1u : 0u;
            hello.p1 = localTxWord_;
            outQueue_.push_back(hello);
        }

        pumpPeerLoop(fd);

        const int oldPeer = peerFd_.exchange(-1, std::memory_order_acq_rel);
        if (oldPeer >= 0) {
            ::shutdown(oldPeer, SHUT_RDWR);
            ::close(oldPeer);
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            peerInMulti_ = false;
            remoteTxWord_ = 0xFFFF;
        }
        rttMs_.store(-1, std::memory_order_release);
        if (running_.load(std::memory_order_acquire)) {
            state_.store(static_cast<int32_t>(LanState::Error), std::memory_order_release);
            running_.store(false, std::memory_order_release);
        }
    }

    void pumpPeerLoop(int fd) {
        uint8_t rxBuf[LanFrame::kSize * 32];
        size_t rxUsed = 0;
        uint8_t txBuf[LanFrame::kSize];
        size_t txLen = 0;
        size_t txOff = 0;

        auto lastPing = std::chrono::steady_clock::now();
        uint32_t pingSeq = 0;
        auto pingSentAt = lastPing;

        while (running_.load(std::memory_order_acquire)) {
            const auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPing).count() >= 1000) {
                lastPing = now;
                pingSentAt = now;
                ++pingSeq;
                LanFrame ping{};
                ping.type = static_cast<uint8_t>(LanMsgType::Ping);
                ping.seq = pingSeq;
                enqueueOut(ping);
            }

            if (txOff >= txLen) {
                LanFrame next{};
                bool hasFrame = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (!outQueue_.empty()) {
                        next = outQueue_.front();
                        outQueue_.pop_front();
                        hasFrame = true;
                    }
                }
                if (hasFrame) {
                    next.encode(txBuf);
                    txLen = LanFrame::kSize;
                    txOff = 0;
                }
            }

            pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN | (txOff < txLen ? POLLOUT : 0);
            const int pr = ::poll(&pfd, 1, 2);
            if (!running_.load(std::memory_order_acquire)) break;
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }

            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                break;
            }

            if ((pfd.revents & POLLOUT) && txOff < txLen) {
                const ssize_t n = ::send(fd, txBuf + txOff, txLen - txOff, MSG_NOSIGNAL);
                if (n > 0) {
                    txOff += static_cast<size_t>(n);
                } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    break;
                }
            }

            if (pfd.revents & POLLIN) {
                const ssize_t n = ::recv(fd, rxBuf + rxUsed, sizeof(rxBuf) - rxUsed, 0);
                if (n == 0) {
                    break; // peer closed
                }
                if (n < 0) {
                    if (errno != EAGAIN && errno != EWOULDBLOCK) {
                        break;
                    }
                } else {
                    rxUsed += static_cast<size_t>(n);
                    size_t offset = 0;
                    while (rxUsed - offset >= LanFrame::kSize) {
                        if (rxBuf[offset] != LanFrame::kMagic) {
                            ++offset;
                            continue;
                        }
                        LanFrame f{};
                        if (LanFrame::decode(rxBuf + offset, f)) {
                            handleFrame(f, pingSeq, pingSentAt);
                        }
                        offset += LanFrame::kSize;
                    }
                    if (offset > 0) {
                        std::memmove(rxBuf, rxBuf + offset, rxUsed - offset);
                        rxUsed -= offset;
                    }
                }
            }
        }
    }

    void handleFrame(const LanFrame& f, uint32_t lastPingSeq, std::chrono::steady_clock::time_point pingSentAt) {
        const auto type = static_cast<LanMsgType>(f.type);
        switch (type) {
            case LanMsgType::Hello:
            case LanMsgType::Ready: {
                std::lock_guard<std::mutex> lock(mutex_);
                peerInMulti_ = (f.flags & 1u) != 0;
                if (type == LanMsgType::Hello) {
                    remoteTxWord_ = isHost() ? f.p1 : f.p0;
                }
                break;
            }
            case LanMsgType::TxUpdate: {
                std::lock_guard<std::mutex> lock(mutex_);
                remoteTxWord_ = isHost() ? f.p1 : f.p0;
                break;
            }
            case LanMsgType::MultiPkt: {
                if (!isHost()) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    rxQueue_.push_back(LanPacket{f.p0, f.p1, f.seq});
                    if (rxQueue_.size() > kMaxRxQueue) {
                        rxQueue_.pop_front();
                    }
                    rxCount_.fetch_add(1, std::memory_order_relaxed);
                }
                break;
            }
            case LanMsgType::Ping: {
                LanFrame pong{};
                pong.type = static_cast<uint8_t>(LanMsgType::Pong);
                pong.seq = f.seq;
                enqueueOut(pong);
                break;
            }
            case LanMsgType::Pong: {
                if (f.seq == lastPingSeq) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - pingSentAt).count();
                    rttMs_.store(static_cast<int32_t>(ms), std::memory_order_release);
                }
                break;
            }
            case LanMsgType::Disconnect: {
                running_.store(false, std::memory_order_release);
                break;
            }
            default:
                break;
        }
    }

    mutable std::mutex mutex_;
    std::deque<LanFrame> outQueue_;
    std::deque<LanPacket> rxQueue_;
    uint16_t localTxWord_ = 0xFFFF;
    uint16_t remoteTxWord_ = 0xFFFF;
    bool localInMulti_ = false;
    bool peerInMulti_ = false;

    std::atomic<bool> running_{false};
    std::atomic<int32_t> state_{static_cast<int32_t>(LanState::Idle)};
    std::atomic<int32_t> role_{static_cast<int32_t>(LanRole::Host)};
    std::atomic<int32_t> port_{kDefaultPort};
    std::atomic<int32_t> rttMs_{-1};
    std::atomic<int32_t> txCount_{0};
    std::atomic<int32_t> rxCount_{0};
    std::atomic<uint32_t> packetSeq_{0};
    std::atomic<int> listenFd_{-1};
    std::atomic<int> peerFd_{-1};
    std::string hostIp_;
    std::thread ioThread_;
};

} // namespace alphagba
