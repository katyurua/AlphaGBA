#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <archive.h>
#include <archive_entry.h>
#include <cctype>
#include <cerrno>
#include <jni.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <vector>

extern "C" {
#include <mgba/core/blip_buf.h>
#include <mgba/core/cheats.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/lockstep.h>
#include <mgba/core/serialize.h>
#include <mgba/internal/gb/gb.h>
#include <mgba/internal/gb/sio.h>
#include <mgba/internal/gb/sio/lockstep.h>
#include <mgba/core/timing.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <mgba/internal/gba/sio.h>
#include <mgba/internal/gba/sio/lockstep.h>
#include <mgba-util/vfs.h>
}

#include "audio_ring_buffer.h"
#include "lan_link.h"
#include "vbam_host.h"

#define LOG_TAG "AlphaGBA-Native"

namespace {

constexpr size_t kMaxLogLines = 10000;
constexpr size_t kMaxLogFileBytes = 10 * 1024 * 1024;
std::mutex g_logMutex;
std::deque<std::string> g_logLines;
std::string g_logFilePath;
FILE* g_logFile = nullptr;
int g_logFd = -1;
bool g_crashHandlerInstalled = false;
struct sigaction g_oldSigSegv{};
struct sigaction g_oldSigAbrt{};
struct sigaction g_oldSigBus{};
struct sigaction g_oldSigFpe{};

void crashSignalHandler(int sig, siginfo_t* info, void* ucontext) {
    if (g_logFd >= 0) {
        const char* name = "UNKNOWN";
        if (sig == SIGSEGV) name = "SIGSEGV";
        else if (sig == SIGABRT) name = "SIGABRT";
        else if (sig == SIGBUS) name = "SIGBUS";
        else if (sig == SIGFPE) name = "SIGFPE";
        char buf[160];
        int len = std::snprintf(
            buf,
            sizeof(buf),
            "23:59:59.999 E [Crash] FATAL NATIVE SIGNAL %d (%s) addr=%p\n",
            sig,
            name,
            info ? info->si_addr : nullptr);
        if (len > 0) {
            (void)write(g_logFd, buf, static_cast<size_t>(len));
            fsync(g_logFd);
        }
    }
    struct sigaction* oldAct = nullptr;
    if (sig == SIGSEGV) oldAct = &g_oldSigSegv;
    else if (sig == SIGABRT) oldAct = &g_oldSigAbrt;
    else if (sig == SIGBUS) oldAct = &g_oldSigBus;
    else if (sig == SIGFPE) oldAct = &g_oldSigFpe;
    if (oldAct && oldAct->sa_handler != SIG_DFL && oldAct->sa_handler != SIG_IGN) {
        sigaction(sig, oldAct, nullptr);
    } else {
        signal(sig, SIG_DFL);
    }
    raise(sig);
}

void installCrashHandler() {
    if (g_crashHandlerInstalled) return;
    g_crashHandlerInstalled = true;
    struct sigaction sa{};
    sa.sa_sigaction = crashSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &sa, &g_oldSigSegv);
    sigaction(SIGABRT, &sa, &g_oldSigAbrt);
    sigaction(SIGBUS, &sa, &g_oldSigBus);
    sigaction(SIGFPE, &sa, &g_oldSigFpe);
}

void initLogFileLocked(const std::string& path) {
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
        g_logFd = -1;
    }
    g_logFilePath = path;
    if (path.empty()) return;

    // 读取历史持久化日志（包括上次闪退前最后写入的记录）
    FILE* rf = std::fopen(path.c_str(), "rb");
    if (rf) {
        std::fseek(rf, 0, SEEK_END);
        long sz = std::ftell(rf);
        if (sz > static_cast<long>(kMaxLogFileBytes)) {
            std::fseek(rf, sz - static_cast<long>(kMaxLogFileBytes / 2), SEEK_SET);
            // 跳过半行
            int ch;
            while ((ch = std::fgetc(rf)) != EOF && ch != '\n') {}
        } else {
            std::fseek(rf, 0, SEEK_SET);
        }
        std::deque<std::string> restored;
        char lineBuf[2048];
        while (std::fgets(lineBuf, sizeof(lineBuf), rf)) {
            size_t len = std::strlen(lineBuf);
            while (len > 0 && (lineBuf[len - 1] == '\n' || lineBuf[len - 1] == '\r')) {
                lineBuf[--len] = '\0';
            }
            if (len > 0) {
                restored.emplace_back(lineBuf);
                if (restored.size() > kMaxLogLines) {
                    restored.pop_front();
                }
            }
        }
        std::fclose(rf);
        if (sz > static_cast<long>(kMaxLogFileBytes)) {
            FILE* wf = std::fopen(path.c_str(), "wb");
            if (wf) {
                for (const auto& l : restored) {
                    std::fwrite(l.data(), 1, l.size(), wf);
                    std::fputc('\n', wf);
                }
                std::fclose(wf);
            }
        }
        for (auto& l : restored) {
            g_logLines.push_back(std::move(l));
            if (g_logLines.size() > kMaxLogLines) {
                g_logLines.pop_front();
            }
        }
    }

    g_logFile = std::fopen(path.c_str(), "ab");
    if (g_logFile) {
        g_logFd = fileno(g_logFile);
    }
    installCrashHandler();
}

std::atomic<bool> g_logEnabled{true};

// 同时写入 logcat、内存环形缓冲区与持久化日志文件，闪退后重启仍可查看。
void logMessage(int priority, const char* fmt, ...) {
    if (!g_logEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    char body[4096];
    vsnprintf(body, sizeof(body), fmt, args);
    va_end(args);

    __android_log_write(priority, LOG_TAG, body);

    char level = 'I';
    switch (priority) {
        case ANDROID_LOG_DEBUG:
            level = 'D';
            break;
        case ANDROID_LOG_WARN:
            level = 'W';
            break;
        case ANDROID_LOG_ERROR:
            level = 'E';
            break;
        default:
            break;
    }

    const auto now = std::chrono::system_clock::now();
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()) %
                        1000;
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_r(&seconds, &local);
    char stamp[16];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &local);

    char line[4200];
    std::snprintf(
        line,
        sizeof(line),
        "%s.%03d %c %s",
        stamp,
        static_cast<int>(millis.count()),
        level,
        body);

    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logLines.emplace_back(line);
    if (g_logLines.size() > kMaxLogLines) {
        g_logLines.pop_front();
    }
    if (g_logFile) {
        std::fwrite(line, 1, std::strlen(line), g_logFile);
        std::fputc('\n', g_logFile);
        std::fflush(g_logFile);
    }
}

} // namespace

#define LOGD(...) logMessage(ANDROID_LOG_DEBUG, __VA_ARGS__)
#define LOGI(...) logMessage(ANDROID_LOG_INFO, __VA_ARGS__)
#define LOGW(...) logMessage(ANDROID_LOG_WARN, __VA_ARGS__)
#define LOGE(...) logMessage(ANDROID_LOG_ERROR, __VA_ARGS__)

namespace {

constexpr int32_t kDefaultAudioSampleRate = 48000;

struct CoreOptions {
    bool interframeBlending = false;
    int frameskip = 0;
    bool skipBios = true;
    std::string idleOptimization = "detect";
    bool allowOpposingDirections = false;
    bool muteDuringFastForward = false;
    int audioBufferSize = 2048;
    int audioSampleRate = kDefaultAudioSampleRate;
    std::string gbModel = "Autodetect";
    bool sgbBorders = true;
    bool crispPixelFilter = true;
};
constexpr double kTargetFrameDurationNs = 1000000000.0 / 59.7275;

struct CoreSlot {
    int index = 0;
    std::mutex coreMutex;
    std::mutex windowMutex;

    struct mCore* core = nullptr;
    bool useVbam = false;
    alphagba::VbamHost vbam;
    std::vector<int16_t> vbamResampleBuf;
    ANativeWindow* window = nullptr;
    unsigned videoWidth = 240;
    unsigned videoHeight = 160;
    std::vector<color_t> scratchBuffer;
    std::vector<color_t> lastFrame;
    std::string saveDir;
    std::string romBase;
    std::atomic<int> pendingThumbSlot{0};
    int lastSioMode = -1;
    std::atomic<bool> loggedFirstAudio{false};
    std::atomic<bool> loggedAudioDiag{false};

    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::atomic<uint16_t> keyMask{0};
    std::atomic<double> measuredFps{0.0};
    std::atomic<double> measuredSpeed{1.0};
    std::atomic<uint64_t> frameCounter{0};

    std::thread emuThread;
    std::vector<int16_t> tempAudioBuf;
};

struct EmulatorRuntime {
    CoreSlot slots[2];
    std::atomic<int> activeAudioSlot{0};
    std::atomic<double> speedMultiplier{1.0};
    std::atomic<int> frameskipMode{0}; // -1=auto, 0=off, 1..4=manual

    CoreOptions options;
    std::atomic<bool> audioMuted{false};
    std::atomic<bool> muteDuringFastForward{false};
    std::atomic<int32_t> activeSampleRate{kDefaultAudioSampleRate};
    std::atomic<bool> linearFilter{false};
    std::atomic<float> audioVolume{1.0f};

    SLObjectItf slEngineObj = nullptr;
    SLEngineItf slEngine = nullptr;
    SLObjectItf slOutputMix = nullptr;
    SLObjectItf slPlayerObj = nullptr;
    SLPlayItf slPlayer = nullptr;
    SLAndroidSimpleBufferQueueItf slBufferQueue = nullptr;
    static constexpr size_t kSlBufferFrames = 512;
    int16_t slBuffers[2][kSlBufferFrames * 2]{};
    int slBufferIndex = 0;
    AudioRingBuffer audioRing{16384};
};

EmulatorRuntime g_rt;

// Multi-core backend preference: single default = "mgba", dual default = "vbam".
std::mutex g_corePrefMutex;
std::string g_singleCorePref = "mgba";
std::string g_dualCorePref = "vbam";
std::string g_activeCoreName = "mgba";
std::atomic<bool> g_lastLoadWasDual{false};

void vbamHostLogSink(int level, const char* msg) {
    int prio = ANDROID_LOG_INFO;
    if (level == alphagba::VBAM_LOG_DEBUG) prio = ANDROID_LOG_DEBUG;
    else if (level == alphagba::VBAM_LOG_WARN) prio = ANDROID_LOG_WARN;
    else if (level == alphagba::VBAM_LOG_ERROR) prio = ANDROID_LOG_ERROR;
    logMessage(prio, "%s", msg ? msg : "");
}

template <int SlotIdx>
void vbamLogPrintfCb(int level, const char* fmt, ...) {
    char buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", args);
    va_end(args);
    // Trim trailing newlines
    size_t len = std::strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
    int prio = ANDROID_LOG_INFO;
    if (level == alphagba::VBAM_LOG_DEBUG) prio = ANDROID_LOG_DEBUG;
    else if (level == alphagba::VBAM_LOG_WARN) prio = ANDROID_LOG_WARN;
    else if (level == alphagba::VBAM_LOG_ERROR) prio = ANDROID_LOG_ERROR;
    logMessage(prio, "[VBA-M Core slot=%d] %s", SlotIdx, buf);
}

template <int SlotIdx>
bool vbamEnvCb(unsigned cmd, void* data) {
    return g_rt.slots[SlotIdx].vbam.handleEnvironment(cmd, data);
}

template <int SlotIdx>
void vbamVideoCb(const void* data, unsigned width, unsigned height, size_t pitch) {
    g_rt.slots[SlotIdx].vbam.onVideoRefresh(data, width, height, pitch);
}

template <int SlotIdx>
void vbamAudioCb(int16_t left, int16_t right) {
    g_rt.slots[SlotIdx].vbam.onAudioSample(left, right);
}

template <int SlotIdx>
size_t vbamAudioBatchCb(const int16_t* data, size_t frames) {
    return g_rt.slots[SlotIdx].vbam.onAudioBatch(data, frames);
}

template <int SlotIdx>
void vbamInputPollCb(void) {}

template <int SlotIdx>
int16_t vbamInputStateCb(unsigned port, unsigned device, unsigned index, unsigned id) {
    return g_rt.slots[SlotIdx].vbam.queryInputState(port, device, index, id);
}

void attachVbamCallbacksForSlot(int idx) {
    auto& host = g_rt.slots[idx].vbam;
    host.setLogger(vbamHostLogSink);
    if (idx == 0) {
        host.setLogPrintfHook(vbamLogPrintfCb<0>);
        host.attachCallbacks(vbamEnvCb<0>, vbamVideoCb<0>, vbamAudioCb<0>,
                             vbamAudioBatchCb<0>, vbamInputPollCb<0>, vbamInputStateCb<0>);
    } else {
        host.setLogPrintfHook(vbamLogPrintfCb<1>);
        host.attachCallbacks(vbamEnvCb<1>, vbamVideoCb<1>, vbamAudioCb<1>,
                             vbamAudioBatchCb<1>, vbamInputPollCb<1>, vbamInputStateCb<1>);
    }
}

void resolveCoreBackend(bool isDual) {
    std::string req;
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        req = isDual ? g_dualCorePref : g_singleCorePref;
    }
    const bool s0Vbam = g_rt.slots[0].useVbam && g_rt.slots[0].vbam.isGameLoaded();
    const bool s1Vbam = g_rt.slots[1].useVbam && g_rt.slots[1].vbam.isGameLoaded();
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        if (isDual) {
            g_activeCoreName = (s0Vbam && s1Vbam) ? "vbam" : "mgba";
        } else {
            g_activeCoreName = s0Vbam ? "vbam" : "mgba";
        }
    }
    LOGI("resolveCoreBackend(isDual=%d): req=%s active=%s slot0Vbam=%d slot1Vbam=%d",
         isDual ? 1 : 0, req.c_str(), g_activeCoreName.c_str(), s0Vbam ? 1 : 0, s1Vbam ? 1 : 0);
}


// In-process replacement for upstream VBA-M's LINKDATA shared memory (gbaLink.cpp).
// ABI MUST match VbamIpcShared in scripts/vbam_patches/vbam_link_bridge.cpp.
using VbamIpcLogFn = void (*)(int slotId,
                              uint32_t numXfer,
                              uint16_t p1,
                              uint16_t p2,
                              uint16_t siocnt,
                              uint16_t rcnt,
                              int irq);

struct VbamIpcShared {
    std::mutex mutex;
    std::condition_variable cv;

    bool active = false;
    uint8_t numgbas = 2;
    uint8_t trgbas = 2;
    uint8_t linkflags = 0x03;

    uint16_t linkdata[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    uint16_t linkcmd[4] = {0, 0, 0, 0};
    uint32_t numtransfers = 0;
    int32_t lastlinktime = 0;

    uint32_t slotDataSeq[2] = {0, 0};
    uint32_t slotDoneSeq[2] = {0, 0};

    uint16_t lastLoggedM0 = 0xFFFF;
    uint16_t lastLoggedM1 = 0xFFFF;
    VbamIpcLogFn logFn = nullptr;
};
// 0 = broker (0258 2-thread FIFO lockstep, default), 1 = cableIpc (0304 StartCableIPC/UpdateCableIPC)
std::atomic<int> g_vbamLinkMode{0};
VbamIpcShared g_vbamIpc;

static void vbamIpcLogCallback(int slotId,
                               uint32_t numXfer,
                               uint16_t p1,
                               uint16_t p2,
                               uint16_t siocnt,
                               uint16_t rcnt,
                               int irq) {
    LOGI("[VBA-M IPC] slot=%d xfer#%u P1=0x%04X P2=0x%04X SC=0x%04X RCNT=0x%04X irq=%d f=[%llu,%llu]",
         slotId, numXfer, p1, p2, siocnt, rcnt, irq,
         static_cast<unsigned long long>(g_rt.slots[0].frameCounter.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_rt.slots[1].frameCounter.load(std::memory_order_relaxed)));
}

struct VbamPendingXfer {
    bool active = false;
    int ticksLeft = 0;
    uint16_t m0 = 0xFFFF;
    uint16_t m1 = 0xFFFF;
    uint16_t siocntOut = 0;
    int raiseIrq = 0;
    uint64_t xferNo = 0;
};

struct VbamLinkBroker {
    std::mutex mutex;
    std::condition_variable cv;
    bool active = false;
    bool inMulti[2] = {false, false};
    uint16_t lastSiocnt[2] = {0, 0};
    uint16_t lastRcnt[2] = {0x8000, 0x8000};
    uint16_t cachedSend[2] = {0, 0};
    uint16_t cachedSiocnt[2] = {0, 0};
    uint16_t lastLoggedM0 = 0xFFFF;
    uint16_t lastLoggedM1 = 0xFFFF;
    int lastLoggedIrq0 = -1;
    int lastLoggedIrq1 = -1;
    uint64_t xferCount = 0;
    uint64_t deliveredCount[2] = {0, 0};
    uint64_t postDelivTicks[2] = {0, 0};
    uint64_t cntWrites[2] = {0, 0};
    uint64_t dropCount = 0;
    std::atomic<uint16_t> cachedSendAtomic[2]{{0}, {0}};
    std::atomic<uint16_t> cachedSiocntAtomic[2]{{0}, {0}};
    std::atomic<int> queueSizeAtomic[2]{{0}, {0}};
    std::atomic<uint64_t> postDelivTicksAtomic[2]{{0}, {0}};
    std::atomic<uint64_t> postDelivXferAtomic[2]{{0}, {0}};
    std::atomic<bool> postDelivWaiting[2]{{false}, {false}};
    std::atomic<bool> masterWaiting{false};
    int updateTickAccum[2] = {0, 0};
    std::mutex frameBarrierMutex;
    std::condition_variable frameBarrierCv;
    uint64_t frameDone[2] = {0, 0};
    std::deque<VbamPendingXfer> queue[2];
};
VbamLinkBroker g_vbamBroker;

static uint16_t vbamPinMultiBits(int slotId, uint16_t val, bool bothConnected) {
    val &= static_cast<uint16_t>(~0x003Cu); // clear SD/SI/ID bits
    if (bothConnected) {
        val |= 0x0008u; // SD = 1 (all GBAs ready)
        if (slotId == 1) {
            val |= 0x0004u; // SI = 1 (slave)
            val |= 0x0010u; // ID = 1
        }
    } else if (slotId == 1) {
        val |= 0x0004u | 0x0010u;
    }
    return val;
}

static bool vbamIsMultiMode(uint16_t siocnt, uint16_t rcnt) {
    return ((rcnt & 0x8000u) == 0) && ((siocnt & 0x3000u) == 0x2000u);
}

static void vbamLinkOnSiocntWrite(int slotId, uint16_t value) {
    const int id = (slotId == 1) ? 1 : 0;
    bool logXfer = false;
    bool waitForSlave = false;
    uint16_t m0 = 0xFFFF, m1 = 0xFFFF;
    uint16_t c0Out = 0, c1Out = 0;
    int irq0 = 0, irq1 = 0;
    uint64_t xferNo = 0;

    // Refresh ONLY this slot's own registers (never read the other slot's memory cross-thread).
    uint16_t myRegs[10] = {0};
    if (g_rt.slots[id].vbam.linkGetRegs_) {
        g_rt.slots[id].vbam.linkGetRegs_(myRegs);
    }

    {
        std::unique_lock<std::mutex> lock(g_vbamBroker.mutex);
        if (!g_vbamBroker.active) return;
        g_vbamBroker.cntWrites[id]++;
        g_vbamBroker.cachedSend[id] = myRegs[2];
        g_vbamBroker.cachedSendAtomic[id].store(myRegs[2], std::memory_order_release);

        const bool wasMulti = g_vbamBroker.inMulti[id];
        const bool nowMulti = vbamIsMultiMode(value, g_vbamBroker.lastRcnt[id]);
        g_vbamBroker.inMulti[id] = nowMulti;
        const bool both = g_vbamBroker.inMulti[0] && g_vbamBroker.inMulti[1];

        if (nowMulti != wasMulti) {
            LOGI("[VBA-M Broker] slot=%d %s SIO_MULTI (both=%d SIOCNT=0x%04X RCNT=0x%04X)",
                 id, nowMulti ? "ENTER" : "EXIT", both ? 1 : 0, value, g_vbamBroker.lastRcnt[id]);
        }

        const bool starting = (id == 0 &&
                               nowMulti &&
                               both &&
                               (value & 0x0080u) &&
                               g_vbamBroker.queue[0].empty());
        const uint16_t pinned = vbamPinMultiBits(
            id, starting ? value : static_cast<uint16_t>(value & ~0x0080u), both);
        g_vbamBroker.lastSiocnt[id] = pinned;
        g_vbamBroker.cachedSiocnt[id] = pinned;
        g_vbamBroker.cachedSiocntAtomic[id].store(pinned, std::memory_order_release);

        if (g_rt.slots[id].vbam.linkSetSiocnt_) {
            g_rt.slots[id].vbam.linkSetSiocnt_(pinned);
        }

        if (starting) {
            m0 = myRegs[2];                     // Slot 0 SIOMLT_SEND (fresh on own thread)
            m1 = g_vbamBroker.cachedSendAtomic[1].load(std::memory_order_acquire);
            const uint16_t s1Sc = g_vbamBroker.cachedSiocntAtomic[1].load(std::memory_order_acquire);
            c0Out = vbamPinMultiBits(0, static_cast<uint16_t>(value & ~0x0080u), true);
            c1Out = vbamPinMultiBits(1, static_cast<uint16_t>(s1Sc & ~0x0080u), true);
            irq0 = (c0Out & 0x4000u) ? 1 : 0;
            irq1 = (c1Out & 0x4000u) ? 1 : 0;
            xferNo = ++g_vbamBroker.xferCount;

            // Queue transfer into per-slot FIFOs so NO packet is ever overwritten.
            g_vbamBroker.queue[0].push_back({true, 256, m0, m1, c0Out, irq0, xferNo});
            g_vbamBroker.queue[1].push_back({true, 1,   m0, m1, c1Out, irq1, xferNo});
            g_vbamBroker.postDelivTicks[1] = 0;

            if (g_vbamBroker.queue[1].size() > 64) {
                g_vbamBroker.queue[1].pop_front();
                g_vbamBroker.dropCount++;
            }
            g_vbamBroker.queueSizeAtomic[0].store(static_cast<int>(g_vbamBroker.queue[0].size()), std::memory_order_release);
            g_vbamBroker.queueSizeAtomic[1].store(static_cast<int>(g_vbamBroker.queue[1].size()), std::memory_order_release);

            if (xferNo <= 30 ||
                (xferNo % 200 == 0) ||
                m0 != g_vbamBroker.lastLoggedM0 ||
                m1 != g_vbamBroker.lastLoggedM1 ||
                irq0 != g_vbamBroker.lastLoggedIrq0 ||
                irq1 != g_vbamBroker.lastLoggedIrq1) {
                g_vbamBroker.lastLoggedM0 = m0;
                g_vbamBroker.lastLoggedM1 = m1;
                g_vbamBroker.lastLoggedIrq0 = irq0;
                g_vbamBroker.lastLoggedIrq1 = irq1;
                logXfer = true;
            }

            // Every transfer must publish the slave's next SIOMLT_SEND before the master
            // can start another transfer.  Serial IRQ enable is protocol-dependent, so
            // IRQ state alone is not a reliable indication that slave software is ready.
            waitForSlave = true;
            g_vbamBroker.cv.notify_all();
        }
    }

    if (logXfer) {
        LOGI("[VBA-M Broker] qXfer#%llu P1=0x%04X P2=0x%04X siocnt=[0x%04X,0x%04X] irq=[%d,%d] f=[%llu,%llu]",
             static_cast<unsigned long long>(xferNo), m0, m1, c0Out, c1Out, irq0, irq1,
             static_cast<unsigned long long>(g_rt.slots[0].frameCounter.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_rt.slots[1].frameCounter.load(std::memory_order_relaxed)));
    }

    if (waitForSlave) {
        bool waitedOk = false;
        uint64_t timeoutDeliv1 = 0;
        uint64_t timeoutPdXfer = 0;
        uint64_t timeoutPdTicks = 0;
        size_t timeoutQ0 = 0;
        size_t timeoutQ1 = 0;
        {
            std::unique_lock<std::mutex> lock(g_vbamBroker.mutex);
            // Restore 0258 handshake: wait until Slave consumes packet AND runs 4096 ticks (~244us GBA time)
            // so its Serial IRQ handler loads the next SIOMLT_SEND word before Master starts the next transfer.
            {
                std::lock_guard<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
                g_vbamBroker.masterWaiting.store(true, std::memory_order_release);
                g_vbamBroker.frameBarrierCv.notify_all();
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
            waitedOk = g_vbamBroker.cv.wait_until(lock, deadline, [xferNo]() {
                return !g_vbamBroker.active ||
                       !g_rt.slots[1].running.load(std::memory_order_acquire) ||
                       g_rt.slots[1].paused.load(std::memory_order_acquire) ||
                       !g_vbamBroker.inMulti[0] ||
                       !g_vbamBroker.inMulti[1] ||
                       (g_vbamBroker.deliveredCount[1] >= xferNo &&
                        g_vbamBroker.postDelivXferAtomic[1].load(std::memory_order_acquire) >= xferNo &&
                        g_vbamBroker.postDelivTicksAtomic[1].load(std::memory_order_acquire) >= 4096);
            });
            g_vbamBroker.masterWaiting.store(false, std::memory_order_release);
            if (!waitedOk && g_vbamBroker.active) {
                timeoutDeliv1 = g_vbamBroker.deliveredCount[1];
                timeoutPdXfer = g_vbamBroker.postDelivXferAtomic[1].load(std::memory_order_acquire);
                timeoutPdTicks = g_vbamBroker.postDelivTicksAtomic[1].load(std::memory_order_acquire);
                timeoutQ0 = g_vbamBroker.queue[0].size();
                timeoutQ1 = g_vbamBroker.queue[1].size();
            }
        }
        if (!waitedOk) {
            static std::atomic<uint64_t> s_timeoutCount{0};
            const uint64_t tc = ++s_timeoutCount;
            if (tc <= 20 || (tc % 50 == 0)) {
                LOGW("[VBA-M Broker] WAIT_TIMEOUT#%llu xfer=#%llu deliv1=%llu pdXfer=%llu pdTicks=%llu q=[%zu,%zu]",
                     static_cast<unsigned long long>(tc),
                     static_cast<unsigned long long>(xferNo),
                     static_cast<unsigned long long>(timeoutDeliv1),
                     static_cast<unsigned long long>(timeoutPdXfer),
                     static_cast<unsigned long long>(timeoutPdTicks),
                     timeoutQ0, timeoutQ1);
            }
        }

        // Slot 1 publishes its own SIOMLT_SEND/SIOCNT snapshots to the atomics above
        // after the post-delivery window.  Only copy those published values here; never
        // read the other core's g_ioMem directly from the master thread.
        {
            std::lock_guard<std::mutex> refreshLock(g_vbamBroker.mutex);
            if (!g_vbamBroker.active) return;
            g_vbamBroker.cachedSend[1] =
                g_vbamBroker.cachedSendAtomic[1].load(std::memory_order_acquire);
            g_vbamBroker.cachedSiocnt[1] =
                g_vbamBroker.cachedSiocntAtomic[1].load(std::memory_order_acquire);
        }
    }
}

static void vbamLinkOnRcntWrite(int slotId, uint16_t value) {
    const int id = (slotId == 1) ? 1 : 0;
    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
    if (!g_vbamBroker.active) return;
    g_vbamBroker.lastRcnt[id] = value;
    g_vbamBroker.inMulti[id] = vbamIsMultiMode(g_vbamBroker.lastSiocnt[id], value);
    if (g_rt.slots[id].vbam.linkWriteIo_) {
        g_rt.slots[id].vbam.linkWriteIo_(0x134, value);
    }
}

static void vbamLinkOnUpdate(int slotId, int ticks) {
    const int id = (slotId == 1) ? 1 : 0;
    const int stepTicks = (ticks > 0) ? ticks : 1;

    // Lock-free fast path: when this slot has no queued transfer, DO NOT acquire
    // the global mutex on every LinkUpdate() call (keeps full 59.7 FPS).
    if (g_vbamBroker.queueSizeAtomic[id].load(std::memory_order_acquire) == 0) {
        if (id == 1 && g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire)) {
            const uint64_t pt = g_vbamBroker.postDelivTicksAtomic[1].fetch_add(
                static_cast<uint64_t>(stepTicks), std::memory_order_relaxed) + static_cast<uint64_t>(stepTicks);
            if (pt >= 4096) {
                g_vbamBroker.postDelivWaiting[1].store(false, std::memory_order_release);
                if (g_rt.slots[1].vbam.linkReadIo_) {
                    const uint16_t sc = g_rt.slots[1].vbam.linkReadIo_(0x128);
                    const uint16_t snd = g_rt.slots[1].vbam.linkReadIo_(0x12A);
                    g_vbamBroker.cachedSiocntAtomic[1].store(sc, std::memory_order_release);
                    g_vbamBroker.cachedSendAtomic[1].store(snd, std::memory_order_release);
                }
                {
                    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
                    g_vbamBroker.postDelivTicks[1] = pt;
                    g_vbamBroker.cv.notify_all();
                }
            }
            return;
        }
        g_vbamBroker.updateTickAccum[id] += stepTicks;
        if (g_vbamBroker.updateTickAccum[id] >= 512) {
            g_vbamBroker.updateTickAccum[id] = 0;
            if (g_rt.slots[id].vbam.linkReadIo_) {
                const uint16_t sc = g_rt.slots[id].vbam.linkReadIo_(0x128);
                const uint16_t snd = g_rt.slots[id].vbam.linkReadIo_(0x12A);
                g_vbamBroker.cachedSiocntAtomic[id].store(sc, std::memory_order_release);
                g_vbamBroker.cachedSendAtomic[id].store(snd, std::memory_order_release);
            }
        }
        return;
    }
    g_vbamBroker.updateTickAccum[id] = 0;
    uint16_t myRegs[10] = {0};
    if (g_rt.slots[id].vbam.linkGetRegs_) {
        g_rt.slots[id].vbam.linkGetRegs_(myRegs);
    }
    g_vbamBroker.cachedSendAtomic[id].store(myRegs[2], std::memory_order_release);
    g_vbamBroker.cachedSiocntAtomic[id].store(myRegs[0], std::memory_order_release);

    VbamPendingXfer deliver;
    bool shouldDeliver = false;
    {
        std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
        if (!g_vbamBroker.active) return;
        g_vbamBroker.cachedSend[id] = myRegs[2];
        g_vbamBroker.cachedSiocnt[id] = myRegs[0];
        g_vbamBroker.postDelivTicks[id] += static_cast<uint64_t>(stepTicks);
        if (id == 1 && g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire)) {
            const uint64_t pt = g_vbamBroker.postDelivTicksAtomic[1].fetch_add(
                static_cast<uint64_t>(stepTicks), std::memory_order_relaxed) + static_cast<uint64_t>(stepTicks);
            if (pt >= 4096) {
                g_vbamBroker.postDelivWaiting[1].store(false, std::memory_order_release);
                g_vbamBroker.cv.notify_all();
            }
        }

        if (!g_vbamBroker.queue[id].empty()) {
            VbamPendingXfer& p = g_vbamBroker.queue[id].front();
            p.ticksLeft -= stepTicks;
            if (p.ticksLeft <= 0) {
                deliver = p;
                g_vbamBroker.queue[id].pop_front();
                g_vbamBroker.queueSizeAtomic[id].store(static_cast<int>(g_vbamBroker.queue[id].size()), std::memory_order_release);
                shouldDeliver = true;
                g_vbamBroker.lastSiocnt[id] = deliver.siocntOut;
                g_vbamBroker.deliveredCount[id]++;
                g_vbamBroker.postDelivTicks[id] = 0;
                g_vbamBroker.postDelivTicksAtomic[id].store(0, std::memory_order_release);
                g_vbamBroker.postDelivXferAtomic[id].store(deliver.xferNo, std::memory_order_release);
                if (id == 1) {
                    g_vbamBroker.postDelivWaiting[1].store(true, std::memory_order_release);
                }
            }
        }
    }

    if (shouldDeliver && g_rt.slots[id].vbam.linkSetMulti_) {
        g_rt.slots[id].vbam.linkSetMulti_(
            deliver.m0, deliver.m1, 0xFFFFu, 0xFFFFu, deliver.siocntOut, deliver.raiseIrq);
        if (deliver.xferNo <= 12 || (deliver.xferNo % 200 == 0)) {
            uint16_t rb[10] = {0};
            if (g_rt.slots[id].vbam.linkGetRegs_) g_rt.slots[id].vbam.linkGetRegs_(rb);
            LOGI("[VBA-M Broker] deliv slot=%d #%llu M=[0x%04X,0x%04X] SC=0x%04X IF=0x%04X IE=0x%04X irq=%d",
                 id, static_cast<unsigned long long>(deliver.xferNo),
                 rb[3], rb[4], rb[0], rb[8], rb[7], deliver.raiseIrq);
        }
    }
}

static void attachVbamLinkBridge() {
    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
    g_vbamBroker.active = false;
    g_vbamBroker.inMulti[0] = g_vbamBroker.inMulti[1] = false;
    g_vbamBroker.cachedSend[0] = g_vbamBroker.cachedSend[1] = 0;
    g_vbamBroker.cachedSiocnt[0] = g_vbamBroker.cachedSiocnt[1] = 0;
    g_vbamBroker.lastLoggedM0 = 0xFFFF;
    g_vbamBroker.lastLoggedM1 = 0xFFFF;
    g_vbamBroker.lastLoggedIrq0 = -1;
    g_vbamBroker.lastLoggedIrq1 = -1;
    g_vbamBroker.xferCount = 0;
    g_vbamBroker.deliveredCount[0] = g_vbamBroker.deliveredCount[1] = 0;
    g_vbamBroker.postDelivTicks[0] = g_vbamBroker.postDelivTicks[1] = 0;
    g_vbamBroker.cntWrites[0] = g_vbamBroker.cntWrites[1] = 0;
    g_vbamBroker.dropCount = 0;
    g_vbamBroker.cachedSendAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.cachedSendAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.cachedSiocntAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.cachedSiocntAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.queueSizeAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.queueSizeAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivTicksAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivTicksAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivXferAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivXferAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivWaiting[0].store(false, std::memory_order_relaxed);
    g_vbamBroker.postDelivWaiting[1].store(false, std::memory_order_relaxed);
    g_vbamBroker.masterWaiting.store(false, std::memory_order_relaxed);
    g_vbamBroker.updateTickAccum[0] = g_vbamBroker.updateTickAccum[1] = 0;
    {
        std::lock_guard<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
        g_vbamBroker.frameDone[0] = g_vbamBroker.frameDone[1] = 0;
        g_vbamBroker.frameBarrierCv.notify_all();
    }
    g_vbamBroker.queue[0].clear();
    g_vbamBroker.queue[1].clear();

    if (!g_rt.slots[0].useVbam || !g_rt.slots[1].useVbam) return;
    if (!g_rt.slots[0].vbam.hasLinkBridge() || !g_rt.slots[1].vbam.hasLinkBridge()) {
        LOGW("[VBA-M Broker] vbam_link_* symbols missing in loaded .so (rebuild with scripts/vbam_patches).");
        return;
    }
    if (g_vbamLinkMode.load(std::memory_order_relaxed) == 1 && g_rt.slots[0].vbam.hasIpcBridge() && g_rt.slots[1].vbam.hasIpcBridge()) {
        {
            std::lock_guard<std::mutex> ipcLock(g_vbamIpc.mutex);
            g_vbamIpc.active = true;
            g_vbamIpc.numgbas = 2;
            g_vbamIpc.trgbas = 2;
            g_vbamIpc.linkflags = 0x03;
            for (int i = 0; i < 4; ++i) {
                g_vbamIpc.linkdata[i] = 0xFFFF;
                g_vbamIpc.linkcmd[i] = 0;
            }
            g_vbamIpc.numtransfers = 0;
            g_vbamIpc.lastlinktime = 0;
            g_vbamIpc.slotDataSeq[0] = g_vbamIpc.slotDataSeq[1] = 0;
            g_vbamIpc.slotDoneSeq[0] = g_vbamIpc.slotDoneSeq[1] = 0;
            g_vbamIpc.lastLoggedM0 = 0xFFFF;
            g_vbamIpc.lastLoggedM1 = 0xFFFF;
            g_vbamIpc.logFn = vbamIpcLogCallback;
        }
        g_rt.slots[0].vbam.linkAttachIpc_(0, &g_vbamIpc, vbamIpcLogCallback);
        g_rt.slots[1].vbam.linkAttachIpc_(1, &g_vbamIpc, vbamIpcLogCallback);
        g_vbamBroker.active = true;
        LOGI("[VBA-M IPC] ATTACHED native StartCableIPC/UpdateCableIPC in-process LINKDATA bridge to Slot 0 & Slot 1!");
        return;
    }

    g_rt.slots[0].vbam.linkSetCallbacks_(0, vbamLinkOnSiocntWrite, vbamLinkOnRcntWrite, vbamLinkOnUpdate);
    g_rt.slots[1].vbam.linkSetCallbacks_(1, vbamLinkOnSiocntWrite, vbamLinkOnRcntWrite, vbamLinkOnUpdate);
    g_rt.slots[0].vbam.linkSetConnected_(1);
    g_rt.slots[1].vbam.linkSetConnected_(1);
    g_vbamBroker.active = true;
    LOGI("[VBA-M Broker] ATTACHED legacy vbam_link_* bridge (2-thread FIFO lockstep) to Slot 0 & Slot 1!");
}

static void detachVbamLinkBridge() {
    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
    if (!g_vbamBroker.active) return;
    g_vbamBroker.active = false;
    g_vbamBroker.cv.notify_all();
    g_vbamBroker.frameBarrierCv.notify_all();
    {
        std::lock_guard<std::mutex> ipcLock(g_vbamIpc.mutex);
        g_vbamIpc.active = false;
        g_vbamIpc.logFn = nullptr;
        g_vbamIpc.cv.notify_all();
    }
    if (g_rt.slots[0].vbam.hasIpcBridge()) {
        g_rt.slots[0].vbam.linkDetachIpc_();
    } else if (g_rt.slots[0].vbam.hasLinkBridge()) {
        g_rt.slots[0].vbam.linkSetConnected_(0);
        g_rt.slots[0].vbam.linkSetCallbacks_(0, nullptr, nullptr, nullptr);
    }
    if (g_rt.slots[1].vbam.hasIpcBridge()) {
        g_rt.slots[1].vbam.linkDetachIpc_();
    } else if (g_rt.slots[1].vbam.hasLinkBridge()) {
        g_rt.slots[1].vbam.linkSetConnected_(0);
        g_rt.slots[1].vbam.linkSetCallbacks_(1, nullptr, nullptr, nullptr);
    }
    LOGI("[VBA-M Broker] detached (totalXfer=%llu)", static_cast<unsigned long long>(g_vbamBroker.xferCount));
}

std::string buildFullDebugInfoJson();
void dumpFullStateToLog(const char* reason);


// 自适应虚拟联机中间人（LinkBroker）：
// 两个 GBA 实例不直接互相访问或阻塞，各自通过独立的 GBASIODriver 与中间人通信；
// 中间人内部完成数据交换与状态自适应，彻底避免跨线程 mTiming 竞争与死锁。
struct LinkPacket {
    uint16_t p0 = 0xFFFF;
    uint16_t p1 = 0xFFFF;
    uint64_t seq = 0;
};

struct LinkBroker {
    std::mutex mutex;
    std::condition_variable cv;
    bool active = false;
    bool masterWaiting = false;
    bool masterTransferInFlight = false;
    uint32_t finishCycle0 = 0;
    bool connected[2] = {false, false};
    bool irqEnabled[2] = {false, false};
    uint16_t txWord[2] = {0xFFFF, 0xFFFF};
    uint16_t lastPacket[2] = {0xFFFF, 0xFFFF};
    std::deque<LinkPacket> slaveQueue;
    uint64_t packetSeq = 0;
    uint64_t slaveAckSeq = 0;
    uint64_t xferCount = 0;
    uint64_t masterDoneCount = 0;
    uint64_t slaveDeliverCount = 0;
    uint64_t queueDropCount = 0;
    uint64_t txWriteCount[2] = {0, 0};
    uint64_t cntWriteCount[2] = {0, 0};
    uint64_t otherRegWriteCount[2] = {0, 0};
    uint16_t lastLoggedTxWord[2] = {0xFFFF, 0xFFFF};
    uint16_t lastLoggedSiocntWrite[2] = {0xFFFF, 0xFFFF};
};

struct MiddlemanNode {
    struct GBASIODriver d{};
    struct mTimingEvent event{};
    int slotIndex = 0;
    uint64_t lastSeenSeq = 0;
    uint64_t pendingAckSeq = 0;
    bool eventScheduled = false;
    bool transferPending = false;
    uint16_t lastObservedRcnt = 0xFFFF;
    uint16_t lastObservedSiocnt = 0xFFFF;
    uint16_t lastObservedIe = 0xFFFF;
    int stateChangeLogs = 0;
};

struct LockstepCoordinator {
    LinkBroker broker;
    MiddlemanNode gbaNodes[2]{};
    bool isGba = true;
    bool active = false;
    std::atomic<bool> aborted{false};
    int64_t cycleSkew = 0;
    uint32_t stepStart[2] = {0, 0};
    int activeStepSlot = -1;

    // GB/GBC 兼容保留
    std::mutex mutex;
    std::condition_variable cv;
    int64_t totalCycles[2] = {0, 0};
    int waitingCount = 0;
    uint64_t signalSeq = 0;
    struct GBSIOLockstep gb{};
    struct GBSIOLockstepNode gbNodes[2]{};
    bool nodeAttached[2] = {false, false};
};

LockstepCoordinator g_lockstep;

int32_t currentSkewCycles() {
    int64_t skew = g_lockstep.cycleSkew;
    if (g_lockstep.activeStepSlot == 0 && g_rt.slots[0].core) {
        auto* gba0 = static_cast<struct GBA*>(g_rt.slots[0].core->board);
        if (gba0) {
            skew += static_cast<int32_t>(mTimingCurrentTime(&gba0->timing) - g_lockstep.stepStart[0]);
        }
    } else if (g_lockstep.activeStepSlot == 1 && g_rt.slots[1].core) {
        auto* gba1 = static_cast<struct GBA*>(g_rt.slots[1].core->board);
        if (gba1) {
            skew -= static_cast<int32_t>(mTimingCurrentTime(&gba1->timing) - g_lockstep.stepStart[1]);
        }
    }
    return static_cast<int32_t>(skew);
}

template <typename Arg2, typename Arg3>
void callRaiseIrq(void (*fn)(struct GBA*, Arg2, Arg3), struct GBA* gba, uint32_t bit) {
    fn(gba, static_cast<Arg2>(bit), 0);
}


inline void pinMultiStatusBits(struct GBA* gba, int slotIdx, bool bothConnected) {
    if (!gba || gba->sio.mode != SIO_MULTI) return;
    uint16_t cnt = gba->memory.io[0x128 >> 1];
    cnt = (cnt & ~0x0030u) | static_cast<uint16_t>((slotIdx & 3) << 4);
    if (slotIdx > 0) cnt |= 0x0004u; else cnt &= ~0x0004u;
    if (bothConnected) cnt |= 0x0008u; else cnt &= ~0x0008u;
    gba->memory.io[0x128 >> 1] = cnt;
}

inline MiddlemanNode* nodeFromDriver(struct GBASIODriver* driver) {
    return reinterpret_cast<MiddlemanNode*>(driver);
}

void middlemanProcessEvent(struct mTiming* /*timing*/, void* context, uint32_t cyclesLate) {
    auto* node = static_cast<MiddlemanNode*>(context);
    if (!node || !node->d.p || !node->d.p->p) return;
    struct GBA* gba = node->d.p->p;
    const int idx = node->slotIndex;
    node->eventScheduled = false;

    if (!g_lockstep.broker.active) return;
    if (node->d.p->mode != SIO_MULTI) return;

    uint16_t* io = gba->memory.io;
    const uint16_t siocnt = io[0x128 >> 1];
    const uint16_t rcnt = io[0x134 >> 1];
    const uint16_t ie = io[0x200 >> 1];
    const uint16_t irqFlags = io[0x202 >> 1];
    const uint16_t ime = io[0x208 >> 1];
    const uint16_t sendReg = io[0x12A >> 1];

    if (node->stateChangeLogs < 40 &&
        (rcnt != node->lastObservedRcnt ||
         siocnt != node->lastObservedSiocnt ||
         (ie & 0x0080u) != (node->lastObservedIe & 0x0080u))) {
        ++node->stateChangeLogs;
        LOGD("Middleman Slot %d state change: SIOCNT=0x%04X->0x%04X RCNT=0x%04X->0x%04X SEND=0x%04X IE=0x%04X IME=%u (late=%u)",
             idx,
             node->lastObservedSiocnt, siocnt,
             node->lastObservedRcnt, rcnt,
             sendReg, ie, ime & 1u, cyclesLate);
        node->lastObservedRcnt = rcnt;
        node->lastObservedSiocnt = siocnt;
        node->lastObservedIe = ie;
    }

    bool raiseIrq0 = false;
    bool raiseIrq1 = false;
    struct GBA* gba1Target = nullptr;
    bool logMasterDone = false;
    uint16_t p0 = 0xFFFF;
    uint16_t p1 = 0xFFFF;
    uint16_t nextCnt = siocnt;
    uint64_t doneNum = 0;
    bool bothConnected = false;

    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        g_lockstep.broker.txWord[idx] = sendReg;
        g_lockstep.broker.irqEnabled[idx] = (siocnt & 0x4000u) != 0;
        bothConnected = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];

        if (idx == 0 && node->transferPending) {
            // 同步双端直投：在 Master 传输完成时刻直接采样双方最新的 REG_SIOMLT_SEND (0x12A)
            // 同时写入 Slot 0 与 Slot 1，彻底避免跨板 mTimingSchedule 损坏队列及 slaveQueue 溢出丢包。
            node->transferPending = false;
            g_lockstep.broker.masterTransferInFlight = false;

            g_lockstep.broker.txWord[0] = sendReg;
            struct GBA* gba1 = nullptr;
            if (g_rt.slots[1].core &&
                g_rt.slots[1].core->platform(g_rt.slots[1].core) == mPLATFORM_GBA) {
                gba1 = static_cast<struct GBA*>(g_rt.slots[1].core->board);
            }
            if (gba1 && g_lockstep.broker.connected[1]) {
                g_lockstep.broker.txWord[1] = gba1->memory.io[0x12A >> 1];
            }

            p0 = g_lockstep.broker.connected[0] ? g_lockstep.broker.txWord[0] : 0xFFFF;
            p1 = g_lockstep.broker.connected[1] ? g_lockstep.broker.txWord[1] : 0xFFFF;
            g_lockstep.broker.lastPacket[0] = p0;
            g_lockstep.broker.lastPacket[1] = p1;
            const uint64_t seq = ++g_lockstep.broker.packetSeq;
            g_lockstep.broker.slaveAckSeq = seq;
            node->lastSeenSeq = seq;

            // 写入 Master (Slot 0)
            io[0x120 >> 1] = p0;
            io[0x122 >> 1] = p1;
            io[0x124 >> 1] = 0xFFFF;
            io[0x126 >> 1] = 0xFFFF;
            nextCnt = siocnt & ~0x0080u; // 清除 START 位
            nextCnt &= ~0x0030u;         // ID=0 (P1)
            nextCnt &= ~0x0004u;         // SI=0 (Master)
            if (bothConnected) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
            node->lastObservedSiocnt = nextCnt;
            if (nextCnt & 0x4000u) raiseIrq0 = true;

            // 同步写入 Slave (Slot 1) —— 仅当 Slot 1 确实处于 SIO_MULTI 模式
            if (bothConnected && gba1 && gba1->sio.mode == SIO_MULTI) {
                uint16_t* io1 = gba1->memory.io;
                io1[0x120 >> 1] = p0;
                io1[0x122 >> 1] = p1;
                io1[0x124 >> 1] = 0xFFFF;
                io1[0x126 >> 1] = 0xFFFF;
                uint16_t cnt1 = io1[0x128 >> 1];
                cnt1 &= ~0x0080u;                            // 清除 START/BUSY
                cnt1 = (cnt1 & ~0x0030u) | (1u << 4);        // ID=1 (P2)
                cnt1 |= 0x0004u;                             // SI=1 (Slave)
                cnt1 |= 0x0008u;                             // SD=1 (已连接)
                io1[0x128 >> 1] = cnt1;
                g_lockstep.gbaNodes[1].lastObservedSiocnt = cnt1;
                g_lockstep.gbaNodes[1].lastSeenSeq = seq;
                g_lockstep.gbaNodes[1].pendingAckSeq = seq;
                if (cnt1 & 0x4000u) {
                    raiseIrq1 = true;
                    gba1Target = gba1;
                }
                ++g_lockstep.broker.slaveDeliverCount;
            }

            doneNum = ++g_lockstep.broker.masterDoneCount;
            if (doneNum <= 25 || (doneNum % 500) == 0) {
                logMasterDone = true;
            }
        } else {
            // 维持连接状态位（SD/SI/ID），不强制触发中断
            nextCnt = (siocnt & ~0x0030u) | static_cast<uint16_t>((idx & 3) << 4);
            if (idx > 0) nextCnt |= 0x0004u; else nextCnt &= ~0x0004u;
            if (bothConnected) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
            node->lastObservedSiocnt = nextCnt;
        }
    }

    if (logMasterDone) {
        LOGI("Middleman sync done #%llu: MULTI=[0x%04X,0x%04X] SIOCNT=0x%04X->0x%04X irq0=%d irq1=%d (IE=0x%04X IF=0x%04X IME=%u)",
             static_cast<unsigned long long>(doneNum),
             p0, p1, siocnt, nextCnt, raiseIrq0 ? 1 : 0, raiseIrq1 ? 1 : 0, ie, irqFlags, ime & 1u);
    }

    // 在锁外触发双端 SIO 中断，避免任何重入死锁
    if (raiseIrq0) {
        callRaiseIrq(&GBARaiseIRQ, gba, static_cast<uint32_t>(GBA_IRQ_SIO));
    }
    if (raiseIrq1 && gba1Target) {
        callRaiseIrq(&GBARaiseIRQ, gba1Target, static_cast<uint32_t>(GBA_IRQ_SIO));
    }
}

bool middlemanInit(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    node->transferPending = false;
    node->eventScheduled = false;
    uint16_t siocnt = 0, rcnt = 0;
    int mode = -1;
    if (driver->p && driver->p->p) {
        mode = static_cast<int>(driver->p->mode);
        siocnt = driver->p->p->memory.io[0x128 >> 1];
        rcnt = driver->p->p->memory.io[0x134 >> 1];
    }
    LOGI("Middleman init Slot %d (sioMode=%d SIOCNT=0x%04X RCNT=0x%04X)",
         node->slotIndex, mode, siocnt, rcnt);
    return true;
}

void middlemanDeinit(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    const bool wasScheduled = node->eventScheduled;
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    LOGI("Middleman deinit Slot %d (wasScheduled=%d)", node->slotIndex, wasScheduled ? 1 : 0);
}

bool middlemanLoad(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    const int idx = node->slotIndex;
    bool both = false;
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        g_lockstep.broker.connected[idx] = true;
        node->lastSeenSeq = g_lockstep.broker.packetSeq;
        both = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];
    }
    uint16_t siocnt = 0, rcnt = 0, sendReg = 0, ie = 0, ime = 0;
    if (driver->p && driver->p->p) {
        const uint16_t* io = driver->p->p->memory.io;
        siocnt = io[0x128 >> 1];
        rcnt = io[0x134 >> 1];
        sendReg = io[0x12A >> 1];
        ie = io[0x200 >> 1];
        ime = io[0x208 >> 1];
        node->lastObservedSiocnt = siocnt;
        node->lastObservedRcnt = rcnt;
        node->lastObservedIe = ie;
        if (both) {
            for (int s = 0; s < 2; ++s) {
                if (g_rt.slots[s].core) {
                    auto* g = static_cast<struct GBA*>(g_rt.slots[s].core->board);
                    if (g) {
                        uint16_t cnt = g->memory.io[0x128 >> 1];
                        cnt = (cnt & ~0x0030u) | static_cast<uint16_t>((s & 3) << 4);
                        if (s > 0) cnt |= 0x0004u; else cnt &= ~0x0004u;
                        cnt |= 0x0008u; // SD=1
                        g->memory.io[0x128 >> 1] = cnt;
                    }
                }
            }
        }
        if (node->eventScheduled) {
            mTimingDeschedule(&driver->p->p->timing, &node->event);
        }
        node->eventScheduled = true;
        mTimingSchedule(&driver->p->p->timing, &node->event, 1024);
    }
    LOGI("Middleman: Slot %d entered SIO_MULTI (bothConnected=%d SIOCNT=0x%04X RCNT=0x%04X SEND=0x%04X IE=0x%04X IME=%u)",
         idx, both ? 1 : 0, siocnt, rcnt, sendReg, ie, ime & 1u);
    return true;
}

bool middlemanUnload(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    const int idx = node->slotIndex;
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        g_lockstep.broker.connected[idx] = false;
        g_lockstep.broker.irqEnabled[idx] = false;
        g_lockstep.broker.txWord[idx] = 0xFFFF;
        g_lockstep.broker.cv.notify_all();
    }
    node->transferPending = false;
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    uint16_t siocnt = 0, rcnt = 0;
    int mode = -1;
    if (driver->p && driver->p->p) {
        mode = static_cast<int>(driver->p->mode);
        siocnt = driver->p->p->memory.io[0x128 >> 1];
        rcnt = driver->p->p->memory.io[0x134 >> 1];
    }
    LOGI("Middleman: Slot %d exited SIO_MULTI (nextMode=%d SIOCNT=0x%04X RCNT=0x%04X)",
         idx, mode, siocnt, rcnt);
    return true;
}

uint16_t middlemanWriteRegister(struct GBASIODriver* driver, uint32_t address, uint16_t value) {
    auto* node = nodeFromDriver(driver);
    const int idx = node->slotIndex;
    if (!driver->p || !driver->p->p) return value;
    if (driver->p->mode != SIO_MULTI) return value;
    struct GBA* gba = driver->p->p;
    const uint16_t ie = gba->memory.io[0x200 >> 1];
    const uint16_t ime = gba->memory.io[0x208 >> 1];

    if (address == 0x12A) { // REG_SIOMLT_SEND
        uint16_t prev = 0xFFFF;
        uint64_t cnt = 0;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            prev = g_lockstep.broker.txWord[idx];
            g_lockstep.broker.txWord[idx] = value;
            cnt = ++g_lockstep.broker.txWriteCount[idx];
            changed = (value != g_lockstep.broker.lastLoggedTxWord[idx]);
            if (changed || cnt <= 15) {
                g_lockstep.broker.lastLoggedTxWord[idx] = value;
            }
        }
        static std::atomic<int> txChangeLogs{0};
        if (cnt <= 15 || (changed && txChangeLogs.fetch_add(1, std::memory_order_relaxed) < 200)) {
            LOGD("Middleman Slot %d write REG_SIOMLT_SEND (#%llu): 0x%04X -> 0x%04X",
                 idx, static_cast<unsigned long long>(cnt), prev, value);
        }
        return value;
    }

    if (address == 0x128) { // REG_SIOCNT
        const bool startBit = (value & 0x0080u) != 0;
        uint64_t xferNum = 0;
        uint64_t droppedSeq = 0;
        bool didDrop = false;
        uint16_t p0 = 0xFFFF;
        uint16_t p1 = 0xFFFF;
        size_t qSize = 0;
        bool both = false;
        uint64_t cntWrites = 0;
        bool cntChanged = false;

        if (startBit && idx == 0) {
            {
                std::lock_guard<std::mutex> lock(g_lockstep.mutex);
                g_lockstep.broker.txWord[0] = gba->memory.io[0x12A >> 1];
                p0 = g_lockstep.broker.connected[0] ? g_lockstep.broker.txWord[0] : 0xFFFF;
                p1 = g_lockstep.broker.connected[1] ? g_lockstep.broker.txWord[1] : 0xFFFF;
                qSize = 0;
                xferNum = ++g_lockstep.broker.xferCount;
                g_lockstep.broker.masterTransferInFlight = true;
            }
            static constexpr int32_t kBaudCycles[4] = {27962, 7000, 4660, 1800};
            const int32_t xferCycles = kBaudCycles[value & 3u];
            node->transferPending = true;
            if (node->eventScheduled) {
                mTimingDeschedule(&gba->timing, &node->event);
            }
            node->eventScheduled = true;
            mTimingSchedule(&gba->timing, &node->event, xferCycles);
            g_lockstep.broker.finishCycle0 = mTimingCurrentTime(&gba->timing) + static_cast<uint32_t>(xferCycles);
        }

        uint16_t out = value;
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            both = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];
            out = (out & ~0x0030u) | static_cast<uint16_t>((idx & 3) << 4);
            if (idx > 0) out |= 0x0004u; else out &= ~0x0004u;
            if (both) out |= 0x0008u; else out &= ~0x0008u;
            cntWrites = ++g_lockstep.broker.cntWriteCount[idx];
            cntChanged = (value != g_lockstep.broker.lastLoggedSiocntWrite[idx]);
            if (cntChanged || cntWrites <= 20) {
                g_lockstep.broker.lastLoggedSiocntWrite[idx] = value;
            }
            qSize = g_lockstep.broker.slaveQueue.size();
        }

        if (didDrop) {
            LOGW("Middleman slaveQueue overflow (>32), dropped seq=%llu",
                 static_cast<unsigned long long>(droppedSeq));
        }

        if (startBit) {
            static std::atomic<int> nzXferLogs{0};
            static std::atomic<int> pktChangeLogs{0};
            static uint16_t prevLoggedP0 = 0xFFFF;
            static uint16_t prevLoggedP1 = 0xFFFF;
            const bool nz = (p0 != 0 && p0 != 0xFFFF) || (p1 != 0 && p1 != 0xFFFF);
            const bool pktChanged = (p0 != prevLoggedP0 || p1 != prevLoggedP1);
            if (pktChanged) {
                prevLoggedP0 = p0;
                prevLoggedP1 = p1;
            }
            if (xferNum <= 25 || (xferNum % 500) == 0 ||
                (nz && nzXferLogs.fetch_add(1, std::memory_order_relaxed) < 15) ||
                (pktChanged && pktChangeLogs.fetch_add(1, std::memory_order_relaxed) < 200)) {
                LOGI("Middleman xfer#%llu by Slot %d: P1=0x%04X P2=0x%04X (conn=%d,%d q=%zu SIOCNT=0x%04X->0x%04X baud=%u irqEn=%d IE=0x%04X IME=%u)",
                     static_cast<unsigned long long>(xferNum),
                     idx,
                     p0,
                     p1,
                     g_lockstep.broker.connected[0] ? 1 : 0,
                     g_lockstep.broker.connected[1] ? 1 : 0,
                     qSize,
                     value,
                     out,
                     value & 3u,
                     (value & 0x4000u) ? 1 : 0,
                     ie,
                     ime & 1u);
            }
        } else if (cntWrites <= 20 || (cntChanged && cntWrites <= 60)) {
            LOGD("Middleman Slot %d write REG_SIOCNT (#%llu): in=0x%04X->out=0x%04X (baud=%u SI=%d SD=%d ID=%u IRQ=%d both=%d)",
                 idx,
                 static_cast<unsigned long long>(cntWrites),
                 value,
                 out,
                 value & 3u,
                 (out & 0x0004u) ? 1 : 0,
                 (out & 0x0008u) ? 1 : 0,
                 (out >> 4) & 3u,
                 (out & 0x4000u) ? 1 : 0,
                 both ? 1 : 0);
        }
        gba->memory.io[0x128 >> 1] = out;
        return out;
    }

    uint64_t otherCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        otherCount = ++g_lockstep.broker.otherRegWriteCount[idx];
    }
    if (otherCount <= 30) {
        LOGD("Middleman Slot %d write other SIO reg 0x%03X = 0x%04X", idx, address, value);
    }
    return value;
}

template <uint16_t (*Impl)(struct GBASIODriver*, uint32_t, uint16_t), typename R, typename... Args>
struct WriteRegAdapter {
    static R call(Args... args) {
        auto tup = std::tuple<Args...>(args...);
        return static_cast<R>(Impl(std::get<0>(tup), std::get<1>(tup), std::get<2>(tup)));
    }
};
template <uint16_t (*Impl)(struct GBASIODriver*, uint32_t, uint16_t), typename R, typename... Args>
constexpr auto makeWriteRegFn(R (*)(Args...)) -> R (*)(Args...) {
    return &WriteRegAdapter<Impl, R, Args...>::call;
}

template <bool (*Impl)(struct GBASIODriver*), typename R, typename... Args>
struct DriverBoolAdapter {
    static R call(Args... args) {
        auto tup = std::tuple<Args...>(args...);
        bool ok = Impl(std::get<0>(tup));
        if constexpr (!std::is_void_v<R>) {
            return static_cast<R>(ok);
        }
    }
};
template <bool (*Impl)(struct GBASIODriver*), typename R, typename... Args>
constexpr auto makeDriverFn(R (*)(Args...)) -> R (*)(Args...) {
    return &DriverBoolAdapter<Impl, R, Args...>::call;
}

// GB/GBC Lockstep 回调保留
inline bool bothSlotsActive() {
    return !g_lockstep.aborted.load(std::memory_order_acquire) &&
           g_rt.slots[0].running.load(std::memory_order_acquire) &&
           g_rt.slots[1].running.load(std::memory_order_acquire) &&
           !g_rt.slots[0].paused.load(std::memory_order_acquire) &&
           !g_rt.slots[1].paused.load(std::memory_order_acquire);
}

bool lockstepSignal(struct mLockstep* /*lockstep*/, unsigned /*mask*/) {
    std::lock_guard<std::mutex> lock(g_lockstep.mutex);
    ++g_lockstep.signalSeq;
    g_lockstep.cv.notify_all();
    return !g_lockstep.aborted.load(std::memory_order_acquire);
}

bool lockstepWait(struct mLockstep* /*lockstep*/, unsigned /*mask*/) {
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    const uint64_t startSeq = g_lockstep.signalSeq;
    ++g_lockstep.waitingCount;
    g_lockstep.cv.notify_all();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (bothSlotsActive() &&
           g_lockstep.signalSeq == startSeq &&
           std::chrono::steady_clock::now() < deadline) {
        g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
    }
    --g_lockstep.waitingCount;
    return !g_lockstep.aborted.load(std::memory_order_acquire);
}

void lockstepAddCycles(struct mLockstep* lockstep, int id, int32_t cycles) {
    if (id < 0 || id >= 2) return;
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    g_lockstep.totalCycles[id] += cycles;
    g_lockstep.cv.notify_all();
    if (lockstep && lockstep->attached > 1) {
        const int other = 1 - id;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
        while (bothSlotsActive() &&
               g_lockstep.waitingCount == 0 &&
               (g_lockstep.totalCycles[id] - g_lockstep.totalCycles[other]) > 140000 &&
               std::chrono::steady_clock::now() < deadline) {
            g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
        }
    }
}

int32_t lockstepUseCycles(struct mLockstep* lockstep, int id, int32_t cycles) {
    if (id < 0 || id >= 2) return cycles;
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    if (lockstep && lockstep->attached > 1) {
        const int other = 1 - id;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
        while (bothSlotsActive() &&
               g_lockstep.waitingCount == 0 &&
               (g_lockstep.totalCycles[id] + cycles) > g_lockstep.totalCycles[other] &&
               std::chrono::steady_clock::now() < deadline) {
            g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
        }
    }
    g_lockstep.totalCycles[id] += cycles;
    g_lockstep.cv.notify_all();
    return cycles;
}

void onLockstepUnload(struct mLockstep* /*lockstep*/) {
    std::lock_guard<std::mutex> lock(g_lockstep.mutex);
    g_lockstep.cv.notify_all();
}

template <typename R, typename... Args>
struct UnloadAdapter {
    static R call(Args... args) {
        auto* lockstep = std::get<0>(std::tuple<Args...>(args...));
        onLockstepUnload(lockstep);
        if constexpr (!std::is_void_v<R>) {
            return 0;
        }
    }
};
template <typename R, typename... Args>
constexpr auto makeUnloadFn(R (*)(Args...)) -> R (*)(Args...) {
    return &UnloadAdapter<R, Args...>::call;
}

void bindLockstepCallbacks(struct mLockstep* ls) {
    ls->signal = lockstepSignal;
    ls->wait = lockstepWait;
    ls->addCycles = lockstepAddCycles;
    ls->useCycles = lockstepUseCycles;
    ls->unload = makeUnloadFn(static_cast<decltype(ls->unload)>(nullptr));
}

void detachDualLockstep() {
    g_lockstep.aborted.store(true, std::memory_order_release);
    g_lockstep.cv.notify_all();
    if (!g_lockstep.active) return;

    if (g_lockstep.isGba) {
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            g_lockstep.broker.active = false;
            g_lockstep.broker.masterWaiting = false;
            g_lockstep.broker.masterTransferInFlight = false;
            g_lockstep.broker.finishCycle0 = 0;
            g_lockstep.cycleSkew = 0;
            g_lockstep.activeStepSlot = -1;
            g_lockstep.broker.connected[0] = false;
            g_lockstep.broker.connected[1] = false;
            g_lockstep.broker.irqEnabled[0] = false;
            g_lockstep.broker.irqEnabled[1] = false;
            g_lockstep.broker.cv.notify_all();
        }
        for (int i = 0; i < 2; ++i) {
            if (g_rt.slots[i].core && g_rt.slots[i].core->platform(g_rt.slots[i].core) == mPLATFORM_GBA) {
                auto* gba = static_cast<struct GBA*>(g_rt.slots[i].core->board);
                if (gba) {
                    if (g_lockstep.gbaNodes[i].eventScheduled) {
                        mTimingDeschedule(&gba->timing, &g_lockstep.gbaNodes[i].event);
                        g_lockstep.gbaNodes[i].eventScheduled = false;
                    }
                    g_lockstep.gbaNodes[i].transferPending = false;
                    GBASIOSetDriver(&gba->sio, nullptr, SIO_MULTI);
                }
            }
        }
        LOGI("GBA Middleman detached (totalXfer=%llu seq=%llu masterDone=%llu slaveDeliver=%llu qRem=%zu qDrop=%llu)",
             static_cast<unsigned long long>(g_lockstep.broker.xferCount),
             static_cast<unsigned long long>(g_lockstep.broker.packetSeq),
             static_cast<unsigned long long>(g_lockstep.broker.masterDoneCount),
             static_cast<unsigned long long>(g_lockstep.broker.slaveDeliverCount),
             g_lockstep.broker.slaveQueue.size(),
             static_cast<unsigned long long>(g_lockstep.broker.queueDropCount));
    } else {
        for (int i = 0; i < 2; ++i) {
            if (g_rt.slots[i].core && g_rt.slots[i].core->platform(g_rt.slots[i].core) == mPLATFORM_GB) {
                auto* gb = static_cast<struct GB*>(g_rt.slots[i].core->board);
                if (gb) GBSIOSetDriver(&gb->sio, nullptr);
            }
            if (g_lockstep.nodeAttached[i]) {
                GBSIOLockstepDetachNode(&g_lockstep.gb, &g_lockstep.gbNodes[i]);
                g_lockstep.nodeAttached[i] = false;
            }
        }
        LOGI("GB/GBC lockstep detached");
    }
    g_lockstep.active = false;
}


// ============================================================
// 跨设备局域网联机（LAN Link Play - GBA SIO_MULTI）
// Host (role=0, Master, ID=0, SI=0) <-> Client (role=1, Slave, ID=1, SI=1)
// ============================================================
struct LanLinkNode {
    struct GBASIODriver d{};
    struct mTimingEvent event{};
    bool eventScheduled = false;
    bool transferPending = false;
    int role = 0; // 0=Host(Master), 1=Client(Slave)
};

struct LanLinkRuntime {
    alphagba::LanLinkTransport transport;
    LanLinkNode node{};
    std::atomic<bool> active{false};
    int role = 0;
};

LanLinkRuntime g_lan;

inline LanLinkNode* lanNodeFromDriver(struct GBASIODriver* driver) {
    return reinterpret_cast<LanLinkNode*>(driver);
}

void lanProcessEvent(struct mTiming* timing, void* context, uint32_t /*cyclesLate*/) {
    auto* node = static_cast<LanLinkNode*>(context);
    if (!node || !node->d.p || !node->d.p->p) return;
    struct GBA* gba = node->d.p->p;
    node->eventScheduled = false;

    if (!g_lan.active.load(std::memory_order_acquire)) return;

    uint16_t* io = gba->memory.io;
    const uint16_t siocnt = io[0x128 >> 1];
    const uint16_t sendReg = io[0x12A >> 1];
    const bool isHost = (node->role == 0);
    const bool peerConn = g_lan.transport.isConnected() && g_lan.transport.isPeerInMulti();
    const bool tcpConn = g_lan.transport.isConnected();

    g_lan.transport.setLocalTxWord(sendReg, !isHost);

    bool raiseIrq = false;
    uint16_t nextCnt = siocnt;

    if (isHost) {
        if (node->transferPending) {
            node->transferPending = false;
            const uint16_t p0 = sendReg;
            const uint16_t p1 = tcpConn ? g_lan.transport.getRemoteTxWord() : 0xFFFF;
            io[0x120 >> 1] = p0;
            io[0x122 >> 1] = p1;
            io[0x124 >> 1] = 0xFFFF;
            io[0x126 >> 1] = 0xFFFF;

            nextCnt = siocnt & ~0x0080u; // clear START
            nextCnt &= ~0x0030u;         // ID=0
            nextCnt &= ~0x0004u;         // SI=0 (Master)
            if (peerConn) {
                nextCnt |= 0x0008u;      // SD=1
                g_lan.transport.sendMultiPacket(p0, p1);
            } else {
                nextCnt &= ~0x0008u;
            }
            io[0x128 >> 1] = nextCnt;
            if (nextCnt & 0x4000u) raiseIrq = true;
        } else {
            nextCnt = (siocnt & ~0x0030u) & ~0x0004u;
            if (peerConn) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
        }
    } else {
        alphagba::LanPacket pkt{};
        if (g_lan.transport.popRxPacket(pkt)) {
            io[0x120 >> 1] = pkt.p0;
            io[0x122 >> 1] = pkt.p1;
            io[0x124 >> 1] = 0xFFFF;
            io[0x126 >> 1] = 0xFFFF;

            nextCnt = siocnt & ~0x0080u; // clear START/BUSY
            nextCnt = (nextCnt & ~0x0030u) | (1u << 4); // ID=1
            nextCnt |= 0x0004u;          // SI=1 (Slave)
            if (tcpConn) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
            if (nextCnt & 0x4000u) raiseIrq = true;
        } else {
            nextCnt = (siocnt & ~0x0030u) | (1u << 4);
            nextCnt |= 0x0004u;
            if (peerConn) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
        }
    }

    if (raiseIrq) {
        callRaiseIrq(&GBARaiseIRQ, gba, static_cast<uint32_t>(GBA_IRQ_SIO));
    }

    // Host idles until next START write; Client polls rxQueue while active in SIO_MULTI
    if (!isHost && g_lan.active.load(std::memory_order_acquire)) {
        const int32_t delay = g_lan.transport.hasRxPacket() ? 512 : 4096;
        if (!node->eventScheduled) {
            node->eventScheduled = true;
            mTimingSchedule(timing, &node->event, delay);
        }
    }
}

bool lanInit(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    node->transferPending = false;
    node->eventScheduled = false;
    LOGI("LAN SIO driver init (role=%d)", node->role);
    return true;
}

void lanDeinit(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    LOGI("LAN SIO driver deinit (role=%d)", node->role);
}

bool lanLoad(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    g_lan.transport.setLocalInMulti(true);
    if (driver->p && driver->p->p) {
        if (node->eventScheduled) {
            mTimingDeschedule(&driver->p->p->timing, &node->event);
        }
        node->eventScheduled = true;
        mTimingSchedule(&driver->p->p->timing, &node->event, 1024);
    }
    LOGI("LAN: entered SIO_MULTI (role=%d connected=%d)",
         node->role, g_lan.transport.isConnected() ? 1 : 0);
    return true;
}

bool lanUnload(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    g_lan.transport.setLocalInMulti(false);
    node->transferPending = false;
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    LOGI("LAN: exited SIO_MULTI (role=%d)", node->role);
    return true;
}

uint16_t lanWriteRegister(struct GBASIODriver* driver, uint32_t address, uint16_t value) {
    auto* node = lanNodeFromDriver(driver);
    if (!driver->p || !driver->p->p) return value;
    struct GBA* gba = driver->p->p;
    const bool isHost = (node->role == 0);

    if (address == 0x12A) { // REG_SIOMLT_SEND
        g_lan.transport.setLocalTxWord(value, !isHost);
        return value;
    }

    if (address == 0x128) { // REG_SIOCNT
        const bool startBit = (value & 0x0080u) != 0;
        const bool peerConn = g_lan.transport.isConnected() && g_lan.transport.isPeerInMulti();

        if (isHost && startBit) {
            g_lan.transport.setLocalTxWord(gba->memory.io[0x12A >> 1], false);
            static constexpr int32_t kBaudCycles[4] = {27962, 7000, 4660, 1800};
            const int32_t xferCycles = kBaudCycles[value & 3u];
            node->transferPending = true;
            if (node->eventScheduled) {
                mTimingDeschedule(&gba->timing, &node->event);
            }
            node->eventScheduled = true;
            mTimingSchedule(&gba->timing, &node->event, xferCycles);
        }

        uint16_t out = value;
        out = (out & ~0x0030u) | static_cast<uint16_t>((node->role & 3) << 4);
        if (isHost) out &= ~0x0004u; else out |= 0x0004u;
        if (peerConn) out |= 0x0008u; else out &= ~0x0008u;
        gba->memory.io[0x128 >> 1] = out;
        return out;
    }

    return value;
}

void detachLanLink() {
    g_lan.transport.stop();
    if (g_lan.active.exchange(false, std::memory_order_acq_rel)) {
        if (g_rt.slots[0].core && g_rt.slots[0].core->platform(g_rt.slots[0].core) == mPLATFORM_GBA) {
            std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
            auto* gba = static_cast<struct GBA*>(g_rt.slots[0].core->board);
            if (gba) {
                if (g_lan.node.eventScheduled) {
                    mTimingDeschedule(&gba->timing, &g_lan.node.event);
                    g_lan.node.eventScheduled = false;
                }
                GBASIOSetDriver(&gba->sio, nullptr, SIO_MULTI);
            }
        }
        LOGI("LAN link detached");
    }
}

bool attachLanLink(int role) {
    detachDualLockstep();
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (!g_rt.slots[0].core || g_rt.slots[0].core->platform(g_rt.slots[0].core) != mPLATFORM_GBA) {
        LOGW("LAN link requires a running GBA ROM in slot 0");
        return false;
    }
    auto* gba = static_cast<struct GBA*>(g_rt.slots[0].core->board);
    if (!gba) return false;

    auto& node = g_lan.node;
    std::memset(&node, 0, sizeof(node));
    node.role = role;
    node.d.init = makeDriverFn<lanInit>(static_cast<decltype(node.d.init)>(nullptr));
    node.d.deinit = lanDeinit;
    node.d.load = makeDriverFn<lanLoad>(static_cast<decltype(node.d.load)>(nullptr));
    node.d.unload = makeDriverFn<lanUnload>(static_cast<decltype(node.d.unload)>(nullptr));
    node.d.writeRegister = makeWriteRegFn<lanWriteRegister>(static_cast<decltype(node.d.writeRegister)>(nullptr));
    node.event.name = "AlphaGBA LanLink";
    node.event.callback = lanProcessEvent;
    node.event.context = &node;
    node.event.priority = 0x30;

    g_lan.role = role;
    g_lan.active.store(true, std::memory_order_release);
    GBASIOSetDriver(&gba->sio, &node.d, SIO_MULTI);
    LOGI("LAN link attached to slot 0 (role=%d)", role);
    return true;
}

void attachDualLockstep() {
    detachLanLink();
    detachDualLockstep();
    resolveCoreBackend(false);
    struct mCore* c0 = g_rt.slots[0].core;
    struct mCore* c1 = g_rt.slots[1].core;
    if (!c0 || !c1) return;

    const auto p0 = c0->platform(c0);
    const auto p1 = c1->platform(c1);
    if (p0 != p1) {
        LOGW("Dual-screen link skipped: mismatched platforms (%d vs %d)",
             static_cast<int>(p0), static_cast<int>(p1));
        return;
    }

    g_lockstep.aborted.store(false, std::memory_order_release);

    if (p0 == mPLATFORM_GBA) {
        g_lockstep.isGba = true;
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            g_lockstep.broker.active = true;
            g_lockstep.broker.masterWaiting = false;
            g_lockstep.broker.masterTransferInFlight = false;
            g_lockstep.broker.finishCycle0 = 0;
            g_lockstep.cycleSkew = 0;
            g_lockstep.activeStepSlot = -1;
            g_lockstep.broker.connected[0] = false;
            g_lockstep.broker.connected[1] = false;
            g_lockstep.broker.irqEnabled[0] = false;
            g_lockstep.broker.irqEnabled[1] = false;
            g_lockstep.broker.txWord[0] = 0xFFFF;
            g_lockstep.broker.txWord[1] = 0xFFFF;
            g_lockstep.broker.lastPacket[0] = 0xFFFF;
            g_lockstep.broker.lastPacket[1] = 0xFFFF;
            g_lockstep.broker.slaveQueue.clear();
            g_lockstep.broker.packetSeq = 0;
            g_lockstep.broker.slaveAckSeq = 0;
            g_lockstep.broker.xferCount = 0;
            g_lockstep.broker.masterDoneCount = 0;
            g_lockstep.broker.slaveDeliverCount = 0;
            g_lockstep.broker.queueDropCount = 0;
            g_lockstep.broker.txWriteCount[0] = 0;
            g_lockstep.broker.txWriteCount[1] = 0;
            g_lockstep.broker.cntWriteCount[0] = 0;
            g_lockstep.broker.cntWriteCount[1] = 0;
            g_lockstep.broker.otherRegWriteCount[0] = 0;
            g_lockstep.broker.otherRegWriteCount[1] = 0;
            g_lockstep.broker.lastLoggedTxWord[0] = 0xFFFF;
            g_lockstep.broker.lastLoggedTxWord[1] = 0xFFFF;
            g_lockstep.broker.lastLoggedSiocntWrite[0] = 0xFFFF;
            g_lockstep.broker.lastLoggedSiocntWrite[1] = 0xFFFF;
        }
        for (int i = 0; i < 2; ++i) {
            auto& node = g_lockstep.gbaNodes[i];
            std::memset(&node, 0, sizeof(node));
            node.slotIndex = i;
            node.d.init = makeDriverFn<middlemanInit>(static_cast<decltype(node.d.init)>(nullptr));
            node.d.deinit = middlemanDeinit;
            node.d.load = makeDriverFn<middlemanLoad>(static_cast<decltype(node.d.load)>(nullptr));
            node.d.unload = makeDriverFn<middlemanUnload>(static_cast<decltype(node.d.unload)>(nullptr));
            node.d.writeRegister = makeWriteRegFn<middlemanWriteRegister>(static_cast<decltype(node.d.writeRegister)>(nullptr));
            node.event.name = "AlphaGBA LinkBroker";
            node.event.callback = middlemanProcessEvent;
            node.event.context = &node;
            node.event.priority = 0x30;

            auto* gba = static_cast<struct GBA*>(g_rt.slots[i].core->board);
            if (gba) GBASIOSetDriver(&gba->sio, &node.d, SIO_MULTI);
        }
        g_lockstep.active = true;
        auto* gba0 = static_cast<struct GBA*>(c0->board);
        auto* gba1 = static_cast<struct GBA*>(c1->board);
        LOGI("GBA Middleman (LinkBroker) attached: slot0(mode=%d SIOCNT=0x%04X RCNT=0x%04X IE=0x%04X) slot1(mode=%d SIOCNT=0x%04X RCNT=0x%04X IE=0x%04X)",
             gba0 ? static_cast<int>(gba0->sio.mode) : -1,
             gba0 ? gba0->memory.io[0x128 >> 1] : 0,
             gba0 ? gba0->memory.io[0x134 >> 1] : 0,
             gba0 ? gba0->memory.io[0x200 >> 1] : 0,
             gba1 ? static_cast<int>(gba1->sio.mode) : -1,
             gba1 ? gba1->memory.io[0x128 >> 1] : 0,
             gba1 ? gba1->memory.io[0x134 >> 1] : 0,
             gba1 ? gba1->memory.io[0x200 >> 1] : 0);
    } else if (p0 == mPLATFORM_GB) {
        g_lockstep.isGba = false;
        g_lockstep.totalCycles[0] = 0;
        g_lockstep.totalCycles[1] = 0;
        g_lockstep.waitingCount = 0;
        g_lockstep.signalSeq = 0;
        std::memset(&g_lockstep.gb, 0, sizeof(g_lockstep.gb));
        std::memset(g_lockstep.gbNodes, 0, sizeof(g_lockstep.gbNodes));
        GBSIOLockstepInit(&g_lockstep.gb);
        bindLockstepCallbacks(&g_lockstep.gb.d);
        for (int i = 0; i < 2; ++i) {
            GBSIOLockstepNodeCreate(&g_lockstep.gbNodes[i]);
            GBSIOLockstepAttachNode(&g_lockstep.gb, &g_lockstep.gbNodes[i]);
            g_lockstep.nodeAttached[i] = true;
            auto* gb = static_cast<struct GB*>(g_rt.slots[i].core->board);
            if (gb) GBSIOSetDriver(&gb->sio, &g_lockstep.gbNodes[i].d);
        }
        g_lockstep.active = true;
        LOGI("GB/GBC Lockstep link-cable attached for 2 instances");
    }
}

void fillAudioOutputBuffer(int16_t* out, size_t numFrames) {
    const bool ffMute = g_rt.muteDuringFastForward.load(std::memory_order_relaxed) &&
                        g_rt.speedMultiplier.load(std::memory_order_relaxed) > 1.25;
    const int activeSlot = g_rt.activeAudioSlot.load(std::memory_order_relaxed);
    const CoreSlot& s = g_rt.slots[activeSlot == 1 ? 1 : 0];
    if (g_rt.audioMuted.load(std::memory_order_relaxed) ||
        ffMute ||
        s.paused.load(std::memory_order_relaxed) ||
        !s.running.load(std::memory_order_relaxed)) {
        std::memset(out, 0, numFrames * 2 * sizeof(int16_t));
        return;
    }

    g_rt.audioRing.read(out, numFrames);
    const float vol = g_rt.audioVolume.load(std::memory_order_relaxed);
    if (vol < 0.999f) {
        const size_t total = numFrames * 2;
        for (size_t i = 0; i < total; ++i) {
            out[i] = static_cast<int16_t>(out[i] * vol);
        }
    }
}

void slBufferCallback(SLAndroidSimpleBufferQueueItf bq, void* /*context*/) {
    int16_t* buf = g_rt.slBuffers[g_rt.slBufferIndex];
    g_rt.slBufferIndex = 1 - g_rt.slBufferIndex;
    fillAudioOutputBuffer(buf, EmulatorRuntime::kSlBufferFrames);
    (*bq)->Enqueue(bq, buf, EmulatorRuntime::kSlBufferFrames * 2 * sizeof(int16_t));
}

void stopAudioEngine() {
    if (g_rt.slPlayer) {
        (*g_rt.slPlayer)->SetPlayState(g_rt.slPlayer, SL_PLAYSTATE_STOPPED);
    }
    if (g_rt.slPlayerObj) {
        (*g_rt.slPlayerObj)->Destroy(g_rt.slPlayerObj);
        g_rt.slPlayerObj = nullptr;
        g_rt.slPlayer = nullptr;
        g_rt.slBufferQueue = nullptr;
    }
    if (g_rt.slOutputMix) {
        (*g_rt.slOutputMix)->Destroy(g_rt.slOutputMix);
        g_rt.slOutputMix = nullptr;
    }
    if (g_rt.slEngineObj) {
        (*g_rt.slEngineObj)->Destroy(g_rt.slEngineObj);
        g_rt.slEngineObj = nullptr;
        g_rt.slEngine = nullptr;
    }
    g_rt.audioRing.clear();
    LOGI("OpenSL ES audio stopped");
}

void startAudioEngine() {
    if (g_rt.slPlayerObj != nullptr) return;

    const SLuint32 sr = static_cast<SLuint32>(g_rt.activeSampleRate.load(std::memory_order_relaxed));

    if (slCreateEngine(&g_rt.slEngineObj, 0, nullptr, 0, nullptr, nullptr) != SL_RESULT_SUCCESS ||
        (*g_rt.slEngineObj)->Realize(g_rt.slEngineObj, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
        (*g_rt.slEngineObj)->GetInterface(g_rt.slEngineObj, SL_IID_ENGINE, &g_rt.slEngine) != SL_RESULT_SUCCESS) {
        LOGE("OpenSL ES slCreateEngine failed");
        stopAudioEngine();
        return;
    }

    if ((*g_rt.slEngine)->CreateOutputMix(g_rt.slEngine, &g_rt.slOutputMix, 0, nullptr, nullptr) != SL_RESULT_SUCCESS ||
        (*g_rt.slOutputMix)->Realize(g_rt.slOutputMix, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
        LOGE("OpenSL ES CreateOutputMix failed");
        stopAudioEngine();
        return;
    }

    SLDataLocator_AndroidSimpleBufferQueue locBufq = {
        SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE,
        2
    };
    SLDataFormat_PCM formatPcm = {
        SL_DATAFORMAT_PCM,
        2,
        sr * 1000u,
        SL_PCMSAMPLEFORMAT_FIXED_16,
        SL_PCMSAMPLEFORMAT_FIXED_16,
        SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT,
        SL_BYTEORDER_LITTLEENDIAN
    };
    SLDataSource audioSrc = {&locBufq, &formatPcm};

    SLDataLocator_OutputMix locOutmix = {SL_DATALOCATOR_OUTPUTMIX, g_rt.slOutputMix};
    SLDataSink audioSnk = {&locOutmix, nullptr};

    const SLInterfaceID ids[1] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[1] = {SL_BOOLEAN_TRUE};

    if ((*g_rt.slEngine)->CreateAudioPlayer(g_rt.slEngine, &g_rt.slPlayerObj, &audioSrc, &audioSnk, 1, ids, req) != SL_RESULT_SUCCESS ||
        (*g_rt.slPlayerObj)->Realize(g_rt.slPlayerObj, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
        (*g_rt.slPlayerObj)->GetInterface(g_rt.slPlayerObj, SL_IID_PLAY, &g_rt.slPlayer) != SL_RESULT_SUCCESS ||
        (*g_rt.slPlayerObj)->GetInterface(g_rt.slPlayerObj, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &g_rt.slBufferQueue) != SL_RESULT_SUCCESS) {
        LOGE("OpenSL ES CreateAudioPlayer failed (sr=%u)", sr);
        stopAudioEngine();
        return;
    }

    (*g_rt.slBufferQueue)->RegisterCallback(g_rt.slBufferQueue, slBufferCallback, nullptr);
    (*g_rt.slPlayer)->SetPlayState(g_rt.slPlayer, SL_PLAYSTATE_PLAYING);

    std::memset(g_rt.slBuffers, 0, sizeof(g_rt.slBuffers));
    g_rt.slBufferIndex = 0;
    (*g_rt.slBufferQueue)->Enqueue(g_rt.slBufferQueue, g_rt.slBuffers[0], EmulatorRuntime::kSlBufferFrames * 2 * sizeof(int16_t));
    (*g_rt.slBufferQueue)->Enqueue(g_rt.slBufferQueue, g_rt.slBuffers[1], EmulatorRuntime::kSlBufferFrames * 2 * sizeof(int16_t));

    LOGI("OpenSL ES audio started (%u Hz)", sr);
}

void pumpAudioSamples(CoreSlot& slot, struct mCore* core, int speedStepCount) {
    blip_t* left = core->getAudioChannel(core, 0);
    blip_t* right = core->getAudioChannel(core, 1);
    if (!left || !right) return;

    int avail = blip_samples_avail(left);
    if (avail <= 0) return;

    if (slot.tempAudioBuf.size() < static_cast<size_t>(avail) * 2) {
        slot.tempAudioBuf.resize(static_cast<size_t>(avail) * 2);
    }
    int produced = blip_read_samples(left, slot.tempAudioBuf.data(), avail, 1);
    blip_read_samples(right, slot.tempAudioBuf.data() + 1, avail, 1);
    if (produced <= 0) return;

    // 双屏模式下仅当前激活屏幕输出音频，非激活屏幕仅排空 blip 缓冲
    if (!slot.loggedFirstAudio.exchange(true, std::memory_order_relaxed)) {
        LOGI("Slot %d first audio samples produced: %d frames (activeAudioSlot=%d)",
             slot.index, produced, g_rt.activeAudioSlot.load(std::memory_order_relaxed));
    }

    if (slot.index != g_rt.activeAudioSlot.load(std::memory_order_relaxed)) {
        return;
    }

    if (speedStepCount <= 1) {
        g_rt.audioRing.write(slot.tempAudioBuf.data(), static_cast<size_t>(produced));
    } else {
        size_t downsampled = 0;
        for (int i = 0; i < produced; i += speedStepCount) {
            slot.tempAudioBuf[downsampled * 2] = slot.tempAudioBuf[static_cast<size_t>(i) * 2];
            slot.tempAudioBuf[downsampled * 2 + 1] = slot.tempAudioBuf[static_cast<size_t>(i) * 2 + 1];
            ++downsampled;
        }
        if (downsampled > 0) {
            g_rt.audioRing.write(slot.tempAudioBuf.data(), downsampled);
        }
    }
}

void writeBmpThumbnail(const std::string& path, const uint32_t* pixels, int32_t w, int32_t h, int32_t stride) {
    if (path.empty() || !pixels || w <= 0 || h <= 0) return;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const int rowBytes = w * 3;
    const int pad = (4 - (rowBytes % 4)) % 4;
    const uint32_t imgSize = static_cast<uint32_t>((rowBytes + pad) * h);
    const uint32_t fileSize = 54u + imgSize;
    uint8_t header[54] = {0};
    header[0] = 'B'; header[1] = 'M';
    std::memcpy(header + 2, &fileSize, 4);
    uint32_t offset = 54;
    std::memcpy(header + 10, &offset, 4);
    uint32_t dibSize = 40;
    std::memcpy(header + 14, &dibSize, 4);
    std::memcpy(header + 18, &w, 4);
    std::memcpy(header + 22, &h, 4);
    uint16_t planes = 1, bpp = 24;
    std::memcpy(header + 26, &planes, 2);
    std::memcpy(header + 28, &bpp, 2);
    std::memcpy(header + 34, &imgSize, 4);
    std::fwrite(header, 1, 54, f);

    std::vector<uint8_t> rowBuf(static_cast<size_t>(rowBytes + pad), 0);
    for (int32_t y = h - 1; y >= 0; --y) {
        const uint32_t* src = pixels + y * stride;
        for (int32_t x = 0; x < w; ++x) {
            const uint32_t c = src[x];
            rowBuf[x * 3 + 0] = static_cast<uint8_t>((c >> 16) & 0xFF);
            rowBuf[x * 3 + 1] = static_cast<uint8_t>((c >> 8) & 0xFF);
            rowBuf[x * 3 + 2] = static_cast<uint8_t>(c & 0xFF);
        }
        std::fwrite(rowBuf.data(), 1, rowBuf.size(), f);
    }
    std::fclose(f);
}

inline void fillOpaqueAlphaRow(uint32_t* row, int32_t width) {
    int32_t x = 0;
    if ((reinterpret_cast<uintptr_t>(row) & 7u) == 0) {
        auto* row64 = reinterpret_cast<uint64_t*>(row);
        const int32_t pairs = width / 2;
        for (int32_t i = 0; i < pairs; ++i) {
            row64[i] |= 0xFF000000FF000000ULL;
        }
        x = pairs * 2;
    }
    for (; x < width; ++x) {
        row[x] |= 0xFF000000u;
    }
}

void runSingleStepWindowed(CoreSlot* slot, bool drawToWindow, uint64_t& postedFrames, int& windowLockFailCount, int steps) {
    bool posted = false;
    if (drawToWindow) {
        std::lock_guard<std::mutex> wlock(slot->windowMutex);
        if (slot->window) {
            ANativeWindow_Buffer buf{};
            if (ANativeWindow_lock(slot->window, &buf, nullptr) == 0) {
                slot->core->setVideoBuffer(
                    slot->core,
                    static_cast<color_t*>(buf.bits),
                    static_cast<size_t>(buf.stride));
                slot->core->runFrame(slot->core);
                auto* pixels = static_cast<uint32_t*>(buf.bits);
                const int32_t maxH = buf.height < static_cast<int32_t>(slot->videoHeight)
                    ? buf.height
                    : static_cast<int32_t>(slot->videoHeight);
                const int32_t maxW = buf.width < static_cast<int32_t>(slot->videoWidth)
                    ? buf.width
                    : static_cast<int32_t>(slot->videoWidth);
                for (int32_t y = 0; y < maxH; ++y) {
                    fillOpaqueAlphaRow(pixels + y * buf.stride, maxW);
                }
                const int thumbSlot = slot->pendingThumbSlot.exchange(0, std::memory_order_relaxed);
                if (thumbSlot > 0 && !slot->saveDir.empty() && !slot->romBase.empty()) {
                    const std::string thumbPath = slot->saveDir + "/" + slot->romBase + ".ss" + std::to_string(thumbSlot) + ".bmp";
                    writeBmpThumbnail(thumbPath, pixels, maxW, maxH, buf.stride);
                }
                if (slot->paused.load(std::memory_order_relaxed)) {
                    slot->lastFrame.resize(static_cast<size_t>(maxW) * maxH);
                    for (int32_t y = 0; y < maxH; ++y) {
                        std::memcpy(slot->lastFrame.data() + y * maxW, pixels + y * buf.stride, static_cast<size_t>(maxW) * 4);
                    }
                }
                ANativeWindow_unlockAndPost(slot->window);
                posted = true;
                ++postedFrames;
            } else {
                ++windowLockFailCount;
            }
        }
    }
    if (!posted) {
        if (slot->scratchBuffer.size() < static_cast<size_t>(slot->videoWidth) * slot->videoHeight) {
            slot->scratchBuffer.resize(static_cast<size_t>(slot->videoWidth) * slot->videoHeight);
        }
        slot->core->setVideoBuffer(slot->core, slot->scratchBuffer.data(), slot->videoWidth);
        slot->core->runFrame(slot->core);
    }
    pumpAudioSamples(*slot, slot->core, steps);
}

void pumpVbamAudio(CoreSlot& slot, int speedStepCount) {
    const auto& pcm = slot.vbam.pendingAudio();
    const size_t inFrames = pcm.size() / 2;
    if (inFrames == 0) return;
    if (!slot.loggedFirstAudio.exchange(true, std::memory_order_relaxed)) {
        LOGI("[VBA-M Slot %d] first audio batch: %zu frames (sr=%.1f activeAudioSlot=%d)",
             slot.index, inFrames, slot.vbam.sampleRate(),
             g_rt.activeAudioSlot.load(std::memory_order_relaxed));
    }
    if (slot.index != g_rt.activeAudioSlot.load(std::memory_order_relaxed)) {
        return;
    }
    const double inSr = slot.vbam.sampleRate();
    const double outSr = static_cast<double>(g_rt.activeSampleRate.load(std::memory_order_relaxed));
    const double ratio = (inSr > 1000.0 && outSr > 1000.0) ? (inSr / outSr) : 1.0;
    const double step = ratio * (speedStepCount > 1 ? static_cast<double>(speedStepCount) : 1.0);
    if (std::fabs(step - 1.0) < 0.01) {
        g_rt.audioRing.write(pcm.data(), inFrames);
        return;
    }
    const size_t outFrames = static_cast<size_t>(std::max(1.0, inFrames / step));
    slot.vbamResampleBuf.resize(outFrames * 2);
    for (size_t i = 0; i < outFrames; ++i) {
        const size_t srcIdx = std::min(inFrames - 1, static_cast<size_t>(i * step));
        slot.vbamResampleBuf[i * 2] = pcm[srcIdx * 2];
        slot.vbamResampleBuf[i * 2 + 1] = pcm[srcIdx * 2 + 1];
    }
    g_rt.audioRing.write(slot.vbamResampleBuf.data(), outFrames);
}

void runSingleVbamStepWindowed(CoreSlot* slot, bool drawToWindow, uint64_t& postedFrames, int& windowLockFailCount, int steps) {
    const uint16_t keys = slot->keyMask.load(std::memory_order_relaxed);
    slot->vbam.runOneFrame(keys);
    slot->videoWidth = slot->vbam.width();
    slot->videoHeight = slot->vbam.height();

    if (drawToWindow) {
        const auto& rgba = slot->vbam.frameRgba();
        if (!rgba.empty()) {
            std::lock_guard<std::mutex> wlock(slot->windowMutex);
            if (slot->window) {
                ANativeWindow_Buffer buf{};
                if (ANativeWindow_lock(slot->window, &buf, nullptr) == 0) {
                    const int32_t maxH = std::min(buf.height, static_cast<int32_t>(slot->videoHeight));
                    const int32_t maxW = std::min(buf.width, static_cast<int32_t>(slot->videoWidth));
                    auto* dst = static_cast<uint32_t*>(buf.bits);
                    for (int32_t y = 0; y < maxH; ++y) {
                        std::memcpy(dst + y * buf.stride,
                                    rgba.data() + static_cast<size_t>(y) * slot->videoWidth,
                                    static_cast<size_t>(maxW) * 4);
                    }
                    const int thumbSlot = slot->pendingThumbSlot.exchange(0, std::memory_order_relaxed);
                    if (thumbSlot > 0 && !slot->saveDir.empty() && !slot->romBase.empty()) {
                        const std::string thumbPath = slot->saveDir + "/" + slot->romBase + ".ss" + std::to_string(thumbSlot) + ".bmp";
                        writeBmpThumbnail(thumbPath, dst, maxW, maxH, buf.stride);
                    }
                    if (slot->paused.load(std::memory_order_relaxed)) {
                        slot->lastFrame.resize(static_cast<size_t>(maxW) * maxH);
                        for (int32_t y = 0; y < maxH; ++y) {
                            std::memcpy(slot->lastFrame.data() + y * maxW, dst + y * buf.stride, static_cast<size_t>(maxW) * 4);
                        }
                    }
                    ANativeWindow_unlockAndPost(slot->window);
                    ++postedFrames;
                } else {
                    ++windowLockFailCount;
                }
            }
        }
    }
    pumpVbamAudio(*slot, steps);
}

void logSioModeIfChanged(CoreSlot* slot) {
    if (!slot->core || slot->core->platform(slot->core) != mPLATFORM_GBA) return;
    auto* gba = static_cast<struct GBA*>(slot->core->board);
    if (gba && static_cast<int>(gba->sio.mode) != slot->lastSioMode) {
        const int prevMode = slot->lastSioMode;
        slot->lastSioMode = static_cast<int>(gba->sio.mode);
        const uint16_t* io = gba->memory.io;
        LOGI("Slot %d SIO mode changed: %d -> %d (SIOCNT=0x%04X RCNT=0x%04X SEND=0x%04X IE=0x%04X IME=%u)",
             slot->index,
             prevMode,
             slot->lastSioMode,
             io[0x128 >> 1],
             io[0x134 >> 1],
             io[0x12A >> 1],
             io[0x200 >> 1],
             io[0x208 >> 1] & 1u);
    }
}

void logSlotHeartbeat(CoreSlot* slot, double fps, double spd, uint64_t totalFrames, uint64_t postedFrames, int& windowLockFailCount) {
    const uint16_t keys = slot->keyMask.load(std::memory_order_relaxed);
    if (g_lockstep.active && g_lockstep.isGba && slot->core && slot->core->platform(slot->core) == mPLATFORM_GBA) {
        auto* gba = static_cast<struct GBA*>(slot->core->board);
        const uint16_t* io = gba->memory.io;
        LOGD("[Heartbeat Slot %d] fps=%.1f (%.2fx) frames=%llu posted=%llu sioMode=%d SIOCNT=0x%04X RCNT=0x%04X SEND=0x%04X MULTI=[0x%04X,0x%04X] IE=0x%04X IF=0x%04X IME=%u keys=0x%04X",
             slot->index,
             fps,
             spd,
             static_cast<unsigned long long>(totalFrames),
             static_cast<unsigned long long>(postedFrames),
             static_cast<int>(gba->sio.mode),
             io[0x128 >> 1],
             io[0x134 >> 1],
             io[0x12A >> 1],
             io[0x120 >> 1],
             io[0x122 >> 1],
             io[0x200 >> 1],
             io[0x202 >> 1],
             io[0x208 >> 1] & 1u,
             keys);
        if (slot->index == 0) {
            std::lock_guard<std::mutex> block(g_lockstep.mutex);
            LOGD("[Broker] conn=[%d,%d] xfer=%llu seq=%llu masterDone=%llu slaveDeliver=%llu q=%zu qDrop=%llu tx=[0x%04X,0x%04X] last=[0x%04X,0x%04X]",
                 g_lockstep.broker.connected[0] ? 1 : 0,
                 g_lockstep.broker.connected[1] ? 1 : 0,
                 static_cast<unsigned long long>(g_lockstep.broker.xferCount),
                 static_cast<unsigned long long>(g_lockstep.broker.packetSeq),
                 static_cast<unsigned long long>(g_lockstep.broker.masterDoneCount),
                 static_cast<unsigned long long>(g_lockstep.broker.slaveDeliverCount),
                 g_lockstep.broker.slaveQueue.size(),
                 static_cast<unsigned long long>(g_lockstep.broker.queueDropCount),
                 g_lockstep.broker.txWord[0],
                 g_lockstep.broker.txWord[1],
                 g_lockstep.broker.lastPacket[0],
                 g_lockstep.broker.lastPacket[1]);
        }
    } else if (slot->useVbam) {
        const auto d = slot->vbam.getDebugInfo();
        LOGD("[Heartbeat VBA-M Slot %d] fps=%.1f (%.2fx) frames=%llu posted=%llu keys=0x%04X runs=%llu vFrames=%llu aFrames=%llu %ux%u pix=%s sr=%.1f env=%llu/%llu",
             slot->index,
             fps,
             spd,
             static_cast<unsigned long long>(totalFrames),
             static_cast<unsigned long long>(postedFrames),
             keys,
             static_cast<unsigned long long>(d.runCalls),
             static_cast<unsigned long long>(d.videoFrames),
             static_cast<unsigned long long>(d.audioFrames),
             d.width, d.height,
             alphagba::VbamHost::pixelFormatName(d.pixelFormat),
             d.sampleRate,
             static_cast<unsigned long long>(d.envCalls),
             static_cast<unsigned long long>(d.unhandledEnvCalls));
    } else {
        LOGD("[Heartbeat Slot %d] fps=%.1f (%.2fx) frames=%llu posted=%llu keys=0x%04X",
             slot->index,
             fps,
             spd,
             static_cast<unsigned long long>(totalFrames),
             static_cast<unsigned long long>(postedFrames),
             keys);
    }
    if (slot->index == 0) {
        dumpFullStateToLog("heartbeat");
    }
    if (windowLockFailCount > 0) {
        LOGW("Slot %d ANativeWindow_lock failed %d times in window", slot->index, windowLockFailCount);
        windowLockFailCount = 0;
    }
}

void runInterleavedGbaStep(CoreSlot* s0, CoreSlot* s1, bool drawToWindow, int steps, uint64_t& posted0, uint64_t& posted1, int& fail0, int& fail1) {
    struct mCore* c0 = s0->core;
    struct mCore* c1 = s1->core;
    auto* gba0 = static_cast<struct GBA*>(c0->board);
    auto* gba1 = static_cast<struct GBA*>(c1->board);
    if (!gba0 || !gba1) return;

    c0->setKeys(c0, s0->keyMask.load(std::memory_order_relaxed));
    c1->setKeys(c1, s1->keyMask.load(std::memory_order_relaxed));
    logSioModeIfChanged(s0);
    logSioModeIfChanged(s1);

    ANativeWindow_Buffer buf0{}, buf1{};
    bool locked0 = false, locked1 = false;
    if (drawToWindow) {
        s0->windowMutex.lock();
        if (s0->window && ANativeWindow_lock(s0->window, &buf0, nullptr) == 0) {
            locked0 = true;
            c0->setVideoBuffer(c0, static_cast<color_t*>(buf0.bits), static_cast<size_t>(buf0.stride));
        } else {
            if (s0->window) ++fail0;
            s0->windowMutex.unlock();
        }
        s1->windowMutex.lock();
        if (s1->window && ANativeWindow_lock(s1->window, &buf1, nullptr) == 0) {
            locked1 = true;
            c1->setVideoBuffer(c1, static_cast<color_t*>(buf1.bits), static_cast<size_t>(buf1.stride));
        } else {
            if (s1->window) ++fail1;
            s1->windowMutex.unlock();
        }
    }
    if (!locked0) {
        if (s0->scratchBuffer.size() < static_cast<size_t>(s0->videoWidth) * s0->videoHeight) {
            s0->scratchBuffer.resize(static_cast<size_t>(s0->videoWidth) * s0->videoHeight);
        }
        c0->setVideoBuffer(c0, s0->scratchBuffer.data(), s0->videoWidth);
    }
    if (!locked1) {
        if (s1->scratchBuffer.size() < static_cast<size_t>(s1->videoWidth) * s1->videoHeight) {
            s1->scratchBuffer.resize(static_cast<size_t>(s1->videoWidth) * s1->videoHeight);
        }
        c1->setVideoBuffer(c1, s1->scratchBuffer.data(), s1->videoWidth);
    }

    const uint32_t fc0 = c0->frameCounter(c0);
    const uint32_t fc1 = c1->frameCounter(c1);
    const uint32_t start0 = mTimingCurrentTime(&gba0->timing);
    const uint32_t start1 = mTimingCurrentTime(&gba1->timing);
    constexpr uint32_t kMaxFrameCycles = 350000u;

    while (s0->running.load(std::memory_order_relaxed) &&
           s1->running.load(std::memory_order_relaxed)) {
        const bool need0 = (c0->frameCounter(c0) == fc0) && ((mTimingCurrentTime(&gba0->timing) - start0) < kMaxFrameCycles);
        const bool need1 = (c1->frameCounter(c1) == fc1) && ((mTimingCurrentTime(&gba1->timing) - start1) < kMaxFrameCycles);
        if (!need0 && !need1) break;

        // 当双端均已进入 SIO_MULTI 联机模式时，切换为指令级精确锁步（step），
        // 确保 Master 每次传输完成时 Slave 已同步执行完上一轮 SIO 中断并更新了 0x12A，
        // 彻底消除单帧 runLoop 造成的丢包与过期数据导致的通讯错误。
        const bool tightSync = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];
        if (tightSync) {
            pinMultiStatusBits(gba0, 0, true);
            pinMultiStatusBits(gba1, 1, true);
            if (need0 && (!need1 || g_lockstep.cycleSkew <= 0)) {
                const uint32_t before = mTimingCurrentTime(&gba0->timing);
                g_lockstep.stepStart[0] = before;
                g_lockstep.activeStepSlot = 0;
                for (int k = 0; k < 16 && (!need1 || g_lockstep.cycleSkew <= 0); ++k) {
                    const uint32_t b = mTimingCurrentTime(&gba0->timing);
                    c0->step(c0);
                    const uint32_t a = mTimingCurrentTime(&gba0->timing);
                    g_lockstep.cycleSkew += static_cast<int32_t>(a - b);
                    if (c0->frameCounter(c0) != fc0) break;
                    if (!g_lockstep.broker.connected[0] || !g_lockstep.broker.connected[1]) break;
                }
                g_lockstep.activeStepSlot = -1;
            } else {
                const uint32_t before = mTimingCurrentTime(&gba1->timing);
                g_lockstep.stepStart[1] = before;
                g_lockstep.activeStepSlot = 1;
                for (int k = 0; k < 16 && (!need0 || g_lockstep.cycleSkew > 0); ++k) {
                    const uint32_t b = mTimingCurrentTime(&gba1->timing);
                    c1->step(c1);
                    const uint32_t a = mTimingCurrentTime(&gba1->timing);
                    g_lockstep.cycleSkew -= static_cast<int32_t>(a - b);
                    if (c1->frameCounter(c1) != fc1) break;
                    if (!g_lockstep.broker.connected[0] || !g_lockstep.broker.connected[1]) break;
                }
                g_lockstep.activeStepSlot = -1;
            }
        } else {
            if (need0 && (!need1 || g_lockstep.cycleSkew <= 0)) {
                const uint32_t before = mTimingCurrentTime(&gba0->timing);
                g_lockstep.stepStart[0] = before;
                g_lockstep.activeStepSlot = 0;
                c0->runLoop(c0);
                g_lockstep.activeStepSlot = -1;
                const uint32_t after = mTimingCurrentTime(&gba0->timing);
                g_lockstep.cycleSkew += static_cast<int32_t>(after - before);
            } else {
                const uint32_t before = mTimingCurrentTime(&gba1->timing);
                g_lockstep.stepStart[1] = before;
                g_lockstep.activeStepSlot = 1;
                c1->runLoop(c1);
                g_lockstep.activeStepSlot = -1;
                const uint32_t after = mTimingCurrentTime(&gba1->timing);
                g_lockstep.cycleSkew -= static_cast<int32_t>(after - before);
            }
        }
    }

    auto finishPost = [](CoreSlot* s, ANativeWindow_Buffer& buf, uint64_t& postedFrames) {
        auto* pixels = static_cast<uint32_t*>(buf.bits);
        const int32_t maxH = buf.height < static_cast<int32_t>(s->videoHeight) ? buf.height : static_cast<int32_t>(s->videoHeight);
        const int32_t maxW = buf.width < static_cast<int32_t>(s->videoWidth) ? buf.width : static_cast<int32_t>(s->videoWidth);
        for (int32_t y = 0; y < maxH; ++y) {
            fillOpaqueAlphaRow(pixels + y * buf.stride, maxW);
        }
        const int thumbSlot = s->pendingThumbSlot.exchange(0, std::memory_order_relaxed);
        if (thumbSlot > 0 && !s->saveDir.empty() && !s->romBase.empty()) {
            const std::string thumbPath = s->saveDir + "/" + s->romBase + ".ss" + std::to_string(thumbSlot) + ".bmp";
            writeBmpThumbnail(thumbPath, pixels, maxW, maxH, buf.stride);
        }
        if (s->paused.load(std::memory_order_relaxed)) {
            s->lastFrame.resize(static_cast<size_t>(maxW) * maxH);
            for (int32_t y = 0; y < maxH; ++y) {
                std::memcpy(s->lastFrame.data() + y * maxW, pixels + y * buf.stride, static_cast<size_t>(maxW) * 4);
            }
        }
        ANativeWindow_unlockAndPost(s->window);
        s->windowMutex.unlock();
        ++postedFrames;
    };

    if (locked0) finishPost(s0, buf0, posted0);
    if (locked1) finishPost(s1, buf1, posted1);

    pumpAudioSamples(*s0, c0, steps);
    pumpAudioSamples(*s1, c1, steps);
}

void emulationLoop(CoreSlot* slot) {
    using clock = std::chrono::steady_clock;
    auto lastStatTime = clock::now();
    auto lastHeartbeatTime = clock::now();
    int emulatedFramesInWindow = 0;
    uint64_t totalFrames = 0;
    uint64_t postedFrames = 0;
    uint64_t postedFrames1 = 0;
    int windowLockFailCount = 0;
    int windowLockFailCount1 = 0;
    auto nextFrameTime = clock::now();

    LOGI("Emulation thread started for slot %d (backend=%s speed=%.2fx fsMode=%d lockstep=%d)",
         slot->index,
         slot->useVbam ? "VBA-M" : "mGBA",
         g_rt.speedMultiplier.load(std::memory_order_relaxed),
         g_rt.frameskipMode.load(std::memory_order_relaxed),
         g_lockstep.active ? 1 : 0);
    while (slot->running.load(std::memory_order_acquire)) {
        // 单线程周期交错模式：仅 mGBA GBA 双屏联机由 Slot 0 统一驱动；VBA-M 使用双线程 FIFO 锁步并行运行
        if (slot->index == 1 &&
            g_lockstep.active && g_lockstep.isGba &&
            g_rt.slots[0].running.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            nextFrameTime = clock::now();
            continue;
        }

        if (slot->paused.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            nextFrameTime = clock::now();
            continue;
        }

        const bool isDualExact = g_lastLoadWasDual.load(std::memory_order_relaxed);
        const double speed = isDualExact ? 1.0 : g_rt.speedMultiplier.load(std::memory_order_relaxed);
        const int fsMode = isDualExact ? 0 : g_rt.frameskipMode.load(std::memory_order_relaxed);
        int steps = speed >= 1.5 ? static_cast<int>(std::round(speed)) : 1;
        if (steps == 1 && fsMode > 0) {
            steps = fsMode + 1;
        }

        const bool interleavedDual =
            !slot->useVbam &&
            !g_rt.slots[1].useVbam &&
            (slot->index == 0) &&
            g_lockstep.active &&
            g_lockstep.isGba &&
            g_rt.slots[1].running.load(std::memory_order_acquire) &&
            !g_rt.slots[1].paused.load(std::memory_order_acquire);

        if (interleavedDual) {
            CoreSlot* s1 = &g_rt.slots[1];
            std::lock_guard<std::mutex> lock0(slot->coreMutex);
            std::lock_guard<std::mutex> lock1(s1->coreMutex);
            if (!slot->core || !s1->core) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }
            for (int s = 0; s < steps; ++s) {
                if (!slot->running.load(std::memory_order_acquire) ||
                    slot->paused.load(std::memory_order_acquire) ||
                    !s1->running.load(std::memory_order_acquire) ||
                    s1->paused.load(std::memory_order_acquire)) {
                    break;
                }
                const bool draw = (s == steps - 1);
                runInterleavedGbaStep(slot, s1, draw, steps, postedFrames, postedFrames1, windowLockFailCount, windowLockFailCount1);
                ++emulatedFramesInWindow;
                ++totalFrames;
                slot->frameCounter.fetch_add(1, std::memory_order_relaxed);
                s1->frameCounter.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (slot->useVbam) {
            // Strict 1-frame barrier when dual VBA-M broker is active (runs only once per frame = 60x/sec,
            // so it keeps |f0 - f1| == 0 without hurting FPS or causing LinkUpdate lock contention).
            if (g_vbamBroker.active && g_rt.slots[0].useVbam && g_rt.slots[1].useVbam) {
                const int myIdx = (slot->index == 1) ? 1 : 0;
                const int otherIdx = 1 - myIdx;
                const uint16_t sc0 = g_vbamBroker.cachedSiocntAtomic[0].load(std::memory_order_acquire);
                const uint16_t sc1 = g_vbamBroker.cachedSiocntAtomic[1].load(std::memory_order_acquire);
                const bool linkIrqActive = ((sc0 | sc1) & 0x4000u) != 0;
                const bool transferActive =
                    linkIrqActive ||
                    g_vbamBroker.masterWaiting.load(std::memory_order_acquire) ||
                    g_vbamBroker.queueSizeAtomic[0].load(std::memory_order_acquire) > 0 ||
                    g_vbamBroker.queueSizeAtomic[1].load(std::memory_order_acquire) > 0 ||
                    g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire);
                if (transferActive &&
                    g_rt.slots[otherIdx].running.load(std::memory_order_acquire) &&
                    !g_rt.slots[otherIdx].paused.load(std::memory_order_acquire)) {
                    std::unique_lock<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
                    const uint64_t myDone = g_vbamBroker.frameDone[myIdx];
                    const uint64_t otherDone = g_vbamBroker.frameDone[otherIdx];
                    if (myDone > otherDone && (myDone - otherDone) <= 4) {
                        // Keep both instances locked within <=1 frame during active link play.
                        // Release Slot 1 early if Slot 0 is actively waiting for delivery / post-delivery ticks.
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
                        g_vbamBroker.frameBarrierCv.wait_until(flock, deadline, [myDone, myIdx, otherIdx, slot]() {
                            const bool slaveMustPump =
                                (myIdx == 1 &&
                                 (g_vbamBroker.masterWaiting.load(std::memory_order_acquire) ||
                                  g_vbamBroker.queueSizeAtomic[1].load(std::memory_order_acquire) > 0 ||
                                  g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire)));
                            return !g_vbamBroker.active ||
                                   !slot->running.load(std::memory_order_acquire) ||
                                   slot->paused.load(std::memory_order_acquire) ||
                                   !g_rt.slots[otherIdx].running.load(std::memory_order_acquire) ||
                                   g_rt.slots[otherIdx].paused.load(std::memory_order_acquire) ||
                                   g_vbamBroker.frameDone[otherIdx] >= myDone ||
                                   slaveMustPump;
                        });
                    }
                } else if (!transferActive) {
                    // No active link transfer/IRQ: resync frameDone counters so a previously ahead
                    // Slave never stalls at the barrier once link play ends.
                    std::lock_guard<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
                    const uint64_t syncBase = std::min(g_vbamBroker.frameDone[0], g_vbamBroker.frameDone[1]);
                    g_vbamBroker.frameDone[0] = syncBase;
                    g_vbamBroker.frameDone[1] = syncBase;
                }
            }
            std::lock_guard<std::mutex> lock(slot->coreMutex);
            if (!slot->vbam.isGameLoaded()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }
            for (int s = 0; s < steps; ++s) {
                if (!slot->running.load(std::memory_order_acquire) ||
                    slot->paused.load(std::memory_order_acquire)) {
                    break;
                }
                runSingleVbamStepWindowed(slot, s == steps - 1, postedFrames, windowLockFailCount, steps);
                ++emulatedFramesInWindow;
                ++totalFrames;
                slot->frameCounter.fetch_add(1, std::memory_order_relaxed);
                if (g_vbamBroker.active && g_rt.slots[0].useVbam && g_rt.slots[1].useVbam) {
                    const int myIdx = (slot->index == 1) ? 1 : 0;
                    std::lock_guard<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
                    g_vbamBroker.frameDone[myIdx]++;
                    g_vbamBroker.frameBarrierCv.notify_all();
                }
            }
        } else {
            std::lock_guard<std::mutex> lock(slot->coreMutex);
            if (!slot->core) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }

            slot->core->setKeys(slot->core, slot->keyMask.load(std::memory_order_relaxed));
            if (g_lockstep.active && g_lockstep.isGba) {
                logSioModeIfChanged(slot);
            }

            for (int s = 0; s < steps; ++s) {
                if (!slot->running.load(std::memory_order_acquire) ||
                    slot->paused.load(std::memory_order_acquire)) {
                    break;
                }
                runSingleStepWindowed(slot, s == steps - 1, postedFrames, windowLockFailCount, steps);
                ++emulatedFramesInWindow;
                ++totalFrames;
                slot->frameCounter.fetch_add(1, std::memory_order_relaxed);
            }
        }

        if (steps > 1) {
            std::this_thread::yield();
        }
        const auto now = clock::now();
        const double elapsedSec = std::chrono::duration<double>(now - lastStatTime).count();
        if (elapsedSec >= 0.5) {
            const double fps = emulatedFramesInWindow / elapsedSec;
            slot->measuredFps.store(fps, std::memory_order_relaxed);
            slot->measuredSpeed.store(fps / 59.7275, std::memory_order_relaxed);
            if (interleavedDual) {
                g_rt.slots[1].measuredFps.store(fps, std::memory_order_relaxed);
                g_rt.slots[1].measuredSpeed.store(fps / 59.7275, std::memory_order_relaxed);
            }
            emulatedFramesInWindow = 0;
            lastStatTime = now;
        }

        const double hbInterval = g_lockstep.active ? 2.0 : 5.0;
        if (std::chrono::duration<double>(now - lastHeartbeatTime).count() >= hbInterval) {
            lastHeartbeatTime = now;
            const double fps = slot->measuredFps.load(std::memory_order_relaxed);
            const double spd = slot->measuredSpeed.load(std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(slot->coreMutex);
                logSlotHeartbeat(slot, fps, spd, totalFrames, postedFrames, windowLockFailCount);
            }
            if (interleavedDual) {
                CoreSlot* s1 = &g_rt.slots[1];
                std::lock_guard<std::mutex> lock1(s1->coreMutex);
                logSlotHeartbeat(s1, fps, spd, totalFrames, postedFrames1, windowLockFailCount1);
            }
        }

        if (speed < 1.5 && fsMode < 0 && !g_lockstep.active && !g_vbamBroker.active) {
            const auto targetStepNs = std::chrono::nanoseconds(static_cast<int64_t>(kTargetFrameDurationNs));
            nextFrameTime += targetStepNs;
            int catchUp = 0;
            while (clock::now() > nextFrameTime + std::chrono::milliseconds(2) &&
                   catchUp < 3 &&
                   slot->running.load(std::memory_order_acquire) &&
                   !slot->paused.load(std::memory_order_acquire)) {
                {
                    std::lock_guard<std::mutex> lock(slot->coreMutex);
                    if (slot->useVbam) {
                        if (!slot->vbam.isGameLoaded()) break;
                        slot->vbam.runOneFrame(slot->keyMask.load(std::memory_order_relaxed));
                        pumpVbamAudio(*slot, 1);
                        ++emulatedFramesInWindow;
                        ++totalFrames;
                        break;
                    }
                    if (!slot->core) break;
                    if (slot->scratchBuffer.size() < static_cast<size_t>(slot->videoWidth) * slot->videoHeight) {
                        slot->scratchBuffer.resize(static_cast<size_t>(slot->videoWidth) * slot->videoHeight);
                    }
                    slot->core->setKeys(slot->core, slot->keyMask.load(std::memory_order_relaxed));
                    slot->core->setVideoBuffer(slot->core, slot->scratchBuffer.data(), slot->videoWidth);
                    slot->core->runFrame(slot->core);
                    pumpAudioSamples(*slot, slot->core, 1);
                    ++emulatedFramesInWindow;
                    ++totalFrames;
                }
                nextFrameTime += targetStepNs;
                ++catchUp;
            }
            if (nextFrameTime > clock::now()) {
                std::this_thread::sleep_until(nextFrameTime);
            } else if (catchUp >= 3) {
                nextFrameTime = clock::now();
            }
        } else {
            const int64_t batchNs = (speed < 1.5 && fsMode > 0)
                ? static_cast<int64_t>(kTargetFrameDurationNs * steps)
                : static_cast<int64_t>(kTargetFrameDurationNs);
            nextFrameTime += std::chrono::nanoseconds(batchNs);
            if (nextFrameTime > clock::now()) {
                if (slot->useVbam && slot->index == 1 &&
                    g_vbamBroker.active && g_rt.slots[0].useVbam && g_rt.slots[1].useVbam) {
                    // Wake Slot 1 immediately when Slot 0 is waiting on a broker transfer
                    // instead of blocking Slot 0 for the remainder of Slot 1's frame sleep.
                    std::unique_lock<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
                    g_vbamBroker.frameBarrierCv.wait_until(flock, nextFrameTime, [slot]() {
                        return !g_vbamBroker.active ||
                               !slot->running.load(std::memory_order_acquire) ||
                               slot->paused.load(std::memory_order_acquire) ||
                               g_vbamBroker.masterWaiting.load(std::memory_order_acquire) ||
                               g_vbamBroker.queueSizeAtomic[1].load(std::memory_order_acquire) > 0 ||
                               g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire);
                    });
                } else {
                    std::this_thread::sleep_until(nextFrameTime);
                }
            } else {
                nextFrameTime = clock::now();
            }
        }
    }
    LOGI("Emulation thread stopped for slot %d: frames=%llu posted=%llu",
         slot->index,
         static_cast<unsigned long long>(totalFrames),
         static_cast<unsigned long long>(postedFrames));
}

void applyOptionsToCoreLocked(struct mCore* core) {
    if (!core) return;
    const auto& opt = g_rt.options;
    mCoreConfigSetDefaultIntValue(&core->config, "interframeBlending", opt.interframeBlending ? 1 : 0);
    mCoreConfigSetDefaultIntValue(&core->config, "frameskip", 0);
    mCoreConfigSetDefaultIntValue(&core->config, "skipBios", opt.skipBios ? 1 : 0);
    mCoreConfigSetDefaultValue(&core->config, "idleOptimization", opt.idleOptimization.c_str());
    mCoreConfigSetDefaultIntValue(&core->config, "allowOpposingDirections", opt.allowOpposingDirections ? 1 : 0);
    mCoreConfigSetDefaultValue(&core->config, "gb.model", opt.gbModel.c_str());
    mCoreConfigSetDefaultIntValue(&core->config, "sgb.borders", opt.sgbBorders ? 1 : 0);
    mCoreLoadConfig(core);
    core->setAudioBufferSize(core, static_cast<size_t>(opt.audioBufferSize));

    const int32_t sr = g_rt.activeSampleRate.load(std::memory_order_relaxed);
    mCoreConfigSetIntValue(&core->config, "mute", 0);
    mCoreConfigSetIntValue(&core->config, "volume", 0x100);
    mCoreConfigSetIntValue(&core->config, "audioBuffers", opt.audioBufferSize);
    mCoreConfigSetIntValue(&core->config, "sampleRate", sr);
    mCoreLoadConfig(core);
    core->opts.mute = false;
    core->opts.volume = 0x100;
    unsigned freq = core->frequency(core);
    if (freq > 0) {
        blip_t* left = core->getAudioChannel(core, 0);
        blip_t* right = core->getAudioChannel(core, 1);
        if (left) blip_set_rates(left, freq, sr);
        if (right) blip_set_rates(right, freq, sr);
    }
}

void stopSlotLoop(int idx) {
    CoreSlot& s = g_rt.slots[idx];
    s.running.store(false, std::memory_order_release);
    if (s.emuThread.joinable()) {
        s.emuThread.join();
    }
}

void stopLoopInternal() {
    g_lockstep.aborted.store(true, std::memory_order_release);
    g_lockstep.cv.notify_all();
    stopSlotLoop(0);
    stopSlotLoop(1);
}

void setSurfaceForSlot(JNIEnv* env, int idx, jobject surface, jint width, jint height) {
    LOGI("setSurfaceForSlot slot=%d surface=%s size=%dx%d",
         idx, surface != nullptr ? "valid" : "null", static_cast<int>(width), static_cast<int>(height));
    CoreSlot& s = g_rt.slots[idx];
    std::lock_guard<std::mutex> lock(s.windowMutex);
    if (s.window) {
        ANativeWindow_release(s.window);
        s.window = nullptr;
    }
    if (surface != nullptr) {
        s.window = ANativeWindow_fromSurface(env, surface);
        if (s.window && width > 0 && height > 0) {
            ANativeWindow_setBuffersGeometry(s.window, width, height, WINDOW_FORMAT_RGBA_8888);
            if (s.paused.load(std::memory_order_relaxed) && !s.lastFrame.empty()) {
                ANativeWindow_Buffer buf{};
                if (ANativeWindow_lock(s.window, &buf, nullptr) == 0) {
                    const int32_t maxH = buf.height < static_cast<int32_t>(s.videoHeight) ? buf.height : static_cast<int32_t>(s.videoHeight);
                    const int32_t maxW = buf.width < static_cast<int32_t>(s.videoWidth) ? buf.width : static_cast<int32_t>(s.videoWidth);
                    auto* dst = static_cast<uint32_t*>(buf.bits);
                    for (int32_t y = 0; y < maxH; ++y) {
                        std::memcpy(dst + y * buf.stride, s.lastFrame.data() + y * maxW, static_cast<size_t>(maxW) * 4);
                    }
                    ANativeWindow_unlockAndPost(s.window);
                }
            }
        }
    }
}

bool tryLoadVbamIntoSlot(int idx, const std::string& romPath, const std::string& saveDir, bool isolateCopy, int& outW, int& outH) {
    CoreSlot& s = g_rt.slots[idx];
    s.index = idx;
    std::lock_guard<std::mutex> lock(s.coreMutex);
    s.saveDir = saveDir;
    const size_t slash = romPath.find_last_of('/');
    const std::string fname = (slash == std::string::npos) ? romPath : romPath.substr(slash + 1);
    const size_t dot = fname.find_last_of('.');
    s.romBase = (dot == std::string::npos) ? fname : fname.substr(0, dot);
    s.loggedFirstAudio.store(false, std::memory_order_relaxed);
    s.loggedAudioDiag.store(false, std::memory_order_relaxed);
    s.lastSioMode = -1;
    s.frameCounter.store(0, std::memory_order_relaxed);

    if (s.useVbam || s.vbam.isGameLoaded()) {
        s.vbam.unloadGame();
        s.useVbam = false;
    }
    if (s.core) {
        s.core->deinit(s.core);
        s.core = nullptr;
    }

    s.vbam.setLogger(vbamHostLogSink);
    void* primaryHandle = (idx == 1) ? g_rt.slots[0].vbam.rawHandle() : nullptr;
    if (!s.vbam.ensureLoaded(idx, isolateCopy, saveDir, primaryHandle)) {
        LOGW("[VBA-M slot=%d] ensureLoaded failed: %s", idx, s.vbam.lastError().c_str());
        s.useVbam = false;
        return false;
    }
    attachVbamCallbacksForSlot(idx);
    unsigned w = 240, h = 160;
    if (!s.vbam.loadGame(romPath, saveDir, s.romBase, w, h)) {
        LOGW("[VBA-M slot=%d] loadGame failed: %s", idx, s.vbam.lastError().c_str());
        s.useVbam = false;
        return false;
    }
    s.videoWidth = w;
    s.videoHeight = h;
    s.useVbam = true;
    outW = static_cast<int>(w);
    outH = static_cast<int>(h);
    LOGI("Slot %d ROM ready on VBA-M: %s (%dx%d isolated=%d saveDir=%s romBase=%s)",
         idx, romPath.c_str(), outW, outH, s.vbam.isIsolatedCopy() ? 1 : 0, saveDir.c_str(), s.romBase.c_str());
    return true;
}

bool loadRomIntoSlot(int idx, const std::string& romPath, const std::string& saveDir, int& outW, int& outH) {
    CoreSlot& s = g_rt.slots[idx];
    s.index = idx;
    std::lock_guard<std::mutex> lock(s.coreMutex);
    s.saveDir = saveDir;
    const size_t slash = romPath.find_last_of('/');
    const std::string fname = (slash == std::string::npos) ? romPath : romPath.substr(slash + 1);
    const size_t dot = fname.find_last_of('.');
    s.romBase = (dot == std::string::npos) ? fname : fname.substr(0, dot);
    s.loggedFirstAudio.store(false, std::memory_order_relaxed);
    s.loggedAudioDiag.store(false, std::memory_order_relaxed);
    s.lastSioMode = -1;
    s.frameCounter.store(0, std::memory_order_relaxed);

    if (s.core) {
        s.core->deinit(s.core);
        s.core = nullptr;
    }

    struct mCore* core = mCoreFind(romPath.c_str());
    if (!core) {
        LOGE("mCoreFind failed for slot %d: %s", idx, romPath.c_str());
        return false;
    }
    core->init(core);
    mCoreInitConfig(core, nullptr);
    mCoreConfigSetDefaultValue(&core->config, "savegamePath", saveDir.c_str());
    mCoreConfigSetDefaultValue(&core->config, "savestatePath", saveDir.c_str());
    applyOptionsToCoreLocked(core);

    if (!mCoreLoadFile(core, romPath.c_str())) {
        core->deinit(core);
        LOGE("mCoreLoadFile failed for slot %d: %s", idx, romPath.c_str());
        return false;
    }

    mCoreAutoloadSave(core);
    mCoreAutoloadCheats(core);
    core->setAudioBufferSize(core, static_cast<size_t>(g_rt.options.audioBufferSize));
    core->desiredVideoDimensions(core, &s.videoWidth, &s.videoHeight);

    const size_t pixelCount = static_cast<size_t>(s.videoWidth) * s.videoHeight;
    if (s.scratchBuffer.size() < pixelCount) {
        s.scratchBuffer.resize(pixelCount);
    }
    core->setVideoBuffer(core, s.scratchBuffer.data(), s.videoWidth);
    core->reset(core);
    core->opts.mute = false;
    core->opts.volume = 0x100;
    mCoreLoadConfig(core);

    unsigned freq = core->frequency(core);
    blip_t* left = core->getAudioChannel(core, 0);
    blip_t* right = core->getAudioChannel(core, 1);
    const int32_t outSr = g_rt.options.audioSampleRate;
    if (left) blip_set_rates(left, freq, outSr);
    if (right) blip_set_rates(right, freq, outSr);

    struct stat st{};
    const long long romBytes = (stat(romPath.c_str(), &st) == 0) ? static_cast<long long>(st.st_size) : -1;
    s.core = core;
    outW = static_cast<int>(s.videoWidth);
    outH = static_cast<int>(s.videoHeight);
    LOGI("Slot %d ROM ready: %s (size=%lld bytes, platform=%d, freq=%u Hz, %ux%u, saveDir=%s, romBase=%s)",
         idx,
         romPath.c_str(),
         romBytes,
         static_cast<int>(core->platform(core)),
         freq,
         s.videoWidth,
         s.videoHeight,
         saveDir.c_str(),
         s.romBase.c_str());
    return true;
}

} // namespace

// 供 Flutter dart:ffi 直接零开销调用的按键更新符号
extern "C" __attribute__((visibility("default"))) void alphagba_set_keys(uint16_t mask) {
    g_rt.slots[0].keyMask.store(mask, std::memory_order_relaxed);
}

extern "C" __attribute__((visibility("default"))) void alphagba_set_keys_for_slot(int32_t slot, uint16_t mask) {
    const int idx = (slot == 1) ? 1 : 0;
    g_rt.slots[idx].keyMask.store(mask, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeInit(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_rt.slots[0].index = 0;
    g_rt.slots[1].index = 1;
    startAudioEngine();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSurface(
    JNIEnv* env,
    jobject /*thiz*/,
    jobject surface,
    jint width,
    jint height) {
    setSurfaceForSlot(env, 0, surface, width, height);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSlotSurface(
    JNIEnv* env,
    jobject /*thiz*/,
    jint slot,
    jobject surface,
    jint width,
    jint height) {
    setSurfaceForSlot(env, slot == 1 ? 1 : 0, surface, width, height);
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadRom(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring romPathJ,
    jstring saveDirJ) {
    stopLoopInternal();
    detachLanLink();
    detachDualLockstep();

    const char* romPathC = env->GetStringUTFChars(romPathJ, nullptr);
    const char* saveDirC = env->GetStringUTFChars(saveDirJ, nullptr);
    std::string romPath(romPathC ? romPathC : "");
    std::string saveDir(saveDirC ? saveDirC : "");
    env->ReleaseStringUTFChars(romPathJ, romPathC);
    env->ReleaseStringUTFChars(saveDirJ, saveDirC);

    g_lastLoadWasDual.store(false, std::memory_order_relaxed);
    std::string req;
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        req = g_singleCorePref;
    }
    int outArr[3] = {0, 240, 160};
    bool ok = false;
    if (req == "vbam") {
        ok = tryLoadVbamIntoSlot(0, romPath, saveDir, false, outArr[1], outArr[2]);
        if (!ok) {
            LOGE("Single mode VBA-M load failed (auto-fallback DISABLED): %s",
                 g_rt.slots[0].vbam.lastError().c_str());
        }
    } else {
        ok = loadRomIntoSlot(0, romPath, saveDir, outArr[1], outArr[2]);
    }
    outArr[0] = ok ? 1 : 0;
    resolveCoreBackend(false);
    g_rt.activeAudioSlot.store(0, std::memory_order_relaxed);
    dumpFullStateToLog("nativeLoadRom");

    jintArray result = env->NewIntArray(3);
    env->SetIntArrayRegion(result, 0, 3, outArr);
    return result;
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadDualRoms(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring topRomJ,
    jstring topSaveJ,
    jstring bottomRomJ,
    jstring bottomSaveJ) {
    stopLoopInternal();
    detachLanLink();
    detachDualLockstep();

    auto toStr = [env](jstring j) {
        const char* c = env->GetStringUTFChars(j, nullptr);
        std::string s(c ? c : "");
        env->ReleaseStringUTFChars(j, c);
        return s;
    };
    const std::string topRom = toStr(topRomJ);
    const std::string topSave = toStr(topSaveJ);
    const std::string botRom = toStr(bottomRomJ);
    const std::string botSave = toStr(bottomSaveJ);

    g_lastLoadWasDual.store(true, std::memory_order_relaxed);
    g_rt.speedMultiplier.store(1.0, std::memory_order_relaxed);
    g_rt.frameskipMode.store(0, std::memory_order_relaxed);
    std::string req;
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        req = g_dualCorePref;
    }
    int outArr[5] = {0, 240, 160, 240, 160};
    bool ok0 = false, ok1 = false;
    if (req == "vbam") {
        ok0 = tryLoadVbamIntoSlot(0, topRom, topSave, false, outArr[1], outArr[2]);
        if (ok0) {
            ok1 = tryLoadVbamIntoSlot(1, botRom, botSave, true, outArr[3], outArr[4]);
        }
        if (!(ok0 && ok1)) {
            LOGE("Dual mode VBA-M load FAILED (slot0=%d slot1=%d, auto-fallback DISABLED). slot0Err=%s | slot1Err=%s",
                 ok0 ? 1 : 0, ok1 ? 1 : 0,
                 g_rt.slots[0].vbam.lastError().c_str(),
                 g_rt.slots[1].vbam.lastError().c_str());
        } else {
            LOGI("Dual mode is running TWO isolated VBA-M libretro instances (no mGBA fallback).");
        }
    } else {
        ok0 = loadRomIntoSlot(0, topRom, topSave, outArr[1], outArr[2]);
        ok1 = loadRomIntoSlot(1, botRom, botSave, outArr[3], outArr[4]);
    }
    outArr[0] = (ok0 && ok1) ? 1 : 0;
    resolveCoreBackend(true);
    g_rt.activeAudioSlot.store(0, std::memory_order_relaxed);
    LOGI("nativeLoadDualRoms result=%d top=%s (%dx%d) bottom=%s (%dx%d)",
         outArr[0], topRom.c_str(), outArr[1], outArr[2], botRom.c_str(), outArr[3], outArr[4]);
    dumpFullStateToLog("nativeLoadDualRoms");

    jintArray result = env->NewIntArray(5);
    env->SetIntArrayRegion(result, 0, 5, outArr);
    return result;
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeStartLoop(JNIEnv* /*env*/, jobject /*thiz*/) {
    stopLoopInternal();
    startAudioEngine();
    g_rt.slots[0].paused.store(false, std::memory_order_release);
    g_rt.slots[0].running.store(true, std::memory_order_release);
    g_rt.slots[0].emuThread = std::thread(emulationLoop, &g_rt.slots[0]);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeStartDualLoop(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeStartDualLoop called");
    stopLoopInternal();
    resolveCoreBackend(true);
    if (!g_rt.slots[0].useVbam && !g_rt.slots[1].useVbam) {
        attachDualLockstep();
    } else {
        LOGI("Skipping mGBA LinkBroker/lockstep attach because dual slots are running VBA-M.");
        attachVbamLinkBridge();
    }
    startAudioEngine();
    dumpFullStateToLog("nativeStartDualLoop");
    for (int i = 0; i < 2; ++i) {
        g_rt.slots[i].paused.store(false, std::memory_order_release);
        g_rt.slots[i].running.store(true, std::memory_order_release);
        g_rt.slots[i].emuThread = std::thread(emulationLoop, &g_rt.slots[i]);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativePause(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_rt.slots[0].paused.store(true, std::memory_order_release);
    g_rt.slots[1].paused.store(true, std::memory_order_release);
    g_lockstep.cv.notify_all();
    g_lockstep.broker.cv.notify_all();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeResume(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_rt.slots[0].paused.store(false, std::memory_order_release);
    if (g_rt.slots[1].core || g_rt.slots[1].useVbam) {
        g_rt.slots[1].paused.store(false, std::memory_order_release);
    }
    g_lockstep.cv.notify_all();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeReset(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (g_rt.slots[0].useVbam) {
        g_rt.slots[0].vbam.reset();
        dumpFullStateToLog("nativeReset_vbam");
    } else if (g_rt.slots[0].core) {
        const size_t pixelCount = static_cast<size_t>(g_rt.slots[0].videoWidth) * g_rt.slots[0].videoHeight;
        if (g_rt.slots[0].scratchBuffer.size() < pixelCount) {
            g_rt.slots[0].scratchBuffer.resize(pixelCount);
        }
        g_rt.slots[0].core->setVideoBuffer(g_rt.slots[0].core, g_rt.slots[0].scratchBuffer.data(), g_rt.slots[0].videoWidth);
        g_rt.slots[0].core->reset(g_rt.slots[0].core);
        dumpFullStateToLog("nativeReset_mgba");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeUnload(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeUnload");
    detachLanLink();
    g_rt.slots[0].paused.store(true, std::memory_order_release);
    g_rt.slots[1].paused.store(true, std::memory_order_release);
    g_rt.slots[0].running.store(false, std::memory_order_release);
    g_rt.slots[1].running.store(false, std::memory_order_release);
    g_lockstep.aborted.store(true, std::memory_order_release);
    g_lockstep.cv.notify_all();
    stopAudioEngine();
    stopLoopInternal();
    detachVbamLinkBridge();
    detachDualLockstep();
    dumpFullStateToLog("nativeUnload");
    for (int i = 0; i < 2; ++i) {
        std::lock_guard<std::mutex> lock(g_rt.slots[i].coreMutex);
        if (g_rt.slots[i].useVbam || g_rt.slots[i].vbam.isGameLoaded()) {
            g_rt.slots[i].vbam.unloadGame();
            g_rt.slots[i].useVbam = false;
        }
        if (g_rt.slots[i].core) {
            g_rt.slots[i].core->deinit(g_rt.slots[i].core);
            g_rt.slots[i].core = nullptr;
        }
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetActiveSlot(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    const int target = (slot == 1) ? 1 : 0;
    g_rt.activeAudioSlot.store(target, std::memory_order_relaxed);
    LOGI("nativeSetActiveSlot -> %d", target);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSpeed(JNIEnv* /*env*/, jobject /*thiz*/, jdouble speed) {
    const double clamped = g_lastLoadWasDual.load(std::memory_order_relaxed) ? 1.0 : speed;
    g_rt.speedMultiplier.store(clamped, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetKeys(JNIEnv* /*env*/, jobject /*thiz*/, jint mask) {
    g_rt.slots[0].keyMask.store(static_cast<uint16_t>(mask), std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSlotKeys(JNIEnv* /*env*/, jobject /*thiz*/, jint slot, jint mask) {
    g_rt.slots[slot == 1 ? 1 : 0].keyMask.store(static_cast<uint16_t>(mask), std::memory_order_relaxed);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeSaveState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (g_rt.slots[0].useVbam) {
        const std::string path = g_rt.slots[0].saveDir + "/" + g_rt.slots[0].romBase + ".vbam.ss" + std::to_string(slot);
        const bool ok = g_rt.slots[0].vbam.saveStateToFile(path);
        if (ok) g_rt.slots[0].pendingThumbSlot.store(slot, std::memory_order_relaxed);
        return ok ? JNI_TRUE : JNI_FALSE;
    }
    if (!g_rt.slots[0].core) return JNI_FALSE;
    const bool ok = mCoreSaveState(g_rt.slots[0].core, slot, SAVESTATE_ALL);
    if (ok) g_rt.slots[0].pendingThumbSlot.store(slot, std::memory_order_relaxed);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeSaveSlotState(JNIEnv* /*env*/, jobject /*thiz*/, jint coreSlot, jint stateSlot) {
    const int idx = (coreSlot == 1) ? 1 : 0;
    std::lock_guard<std::mutex> lock(g_rt.slots[idx].coreMutex);
    if (g_rt.slots[idx].useVbam) {
        const std::string path = g_rt.slots[idx].saveDir + "/" + g_rt.slots[idx].romBase + ".vbam.ss" + std::to_string(stateSlot);
        const bool ok = g_rt.slots[idx].vbam.saveStateToFile(path);
        if (ok) g_rt.slots[idx].pendingThumbSlot.store(stateSlot, std::memory_order_relaxed);
        return ok ? JNI_TRUE : JNI_FALSE;
    }
    if (!g_rt.slots[idx].core) return JNI_FALSE;
    const bool ok = mCoreSaveState(g_rt.slots[idx].core, stateSlot, SAVESTATE_ALL);
    if (ok) g_rt.slots[idx].pendingThumbSlot.store(stateSlot, std::memory_order_relaxed);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (g_rt.slots[0].useVbam) {
        const std::string path = g_rt.slots[0].saveDir + "/" + g_rt.slots[0].romBase + ".vbam.ss" + std::to_string(slot);
        return g_rt.slots[0].vbam.loadStateFromFile(path) ? JNI_TRUE : JNI_FALSE;
    }
    if (!g_rt.slots[0].core) return JNI_FALSE;
    return mCoreLoadState(g_rt.slots[0].core, slot, SAVESTATE_ALL) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadSlotState(JNIEnv* /*env*/, jobject /*thiz*/, jint coreSlot, jint stateSlot) {
    const int idx = (coreSlot == 1) ? 1 : 0;
    std::lock_guard<std::mutex> lock(g_rt.slots[idx].coreMutex);
    if (g_rt.slots[idx].useVbam) {
        const std::string path = g_rt.slots[idx].saveDir + "/" + g_rt.slots[idx].romBase + ".vbam.ss" + std::to_string(stateSlot);
        return g_rt.slots[idx].vbam.loadStateFromFile(path) ? JNI_TRUE : JNI_FALSE;
    }
    if (!g_rt.slots[idx].core) return JNI_FALSE;
    return mCoreLoadState(g_rt.slots[idx].core, stateSlot, SAVESTATE_ALL) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeFlushBatterySave(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (g_rt.slots[0].useVbam) {
        g_rt.slots[0].vbam.saveBatterySave();
        return JNI_TRUE;
    }
    return g_rt.slots[0].core ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetMuted(JNIEnv* /*env*/, jobject /*thiz*/, jboolean muted) {
    g_rt.audioMuted.store(muted == JNI_TRUE, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetVolume(JNIEnv* /*env*/, jobject /*thiz*/, jdouble volume) {
    g_rt.audioVolume.store(static_cast<float>(volume), std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeClearCheats(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (!g_rt.slots[0].core) return;
    struct mCheatDevice* device = g_rt.slots[0].core->cheatDevice(g_rt.slots[0].core);
    if (device) mCheatSetsClear(&device->cheats);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeAddCheat(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring nameJ,
    jstring codeJ) {
    const char* nameC = env->GetStringUTFChars(nameJ, nullptr);
    const char* codeC = env->GetStringUTFChars(codeJ, nullptr);
    std::string name(nameC ? nameC : "Cheat");
    std::string code(codeC ? codeC : "");
    env->ReleaseStringUTFChars(nameJ, nameC);
    env->ReleaseStringUTFChars(codeJ, codeC);

    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (!g_rt.slots[0].core || code.empty()) return;
    struct mCheatDevice* device = g_rt.slots[0].core->cheatDevice(g_rt.slots[0].core);
    if (!device) return;
    struct mCheatSet* set = device->createSet(device, name.c_str());
    if (set) {
        mCheatAddLine(set, code.c_str(), 0);
        set->enabled = true;
        mCheatAddSet(device, set);
    }
}

extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeGetMetrics(JNIEnv* env, jobject /*thiz*/) {
    const int active = g_rt.activeAudioSlot.load(std::memory_order_relaxed);
    const CoreSlot& s = g_rt.slots[active == 1 ? 1 : 0];
    double metrics[4] = {
        s.measuredFps.load(std::memory_order_relaxed),
        s.measuredSpeed.load(std::memory_order_relaxed),
        static_cast<double>(s.videoWidth),
        static_cast<double>(s.videoHeight),
    };
    jdoubleArray arr = env->NewDoubleArray(4);
    env->SetDoubleArrayRegion(arr, 0, 4, metrics);
    return arr;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_alphagba_emu_MainActivity_nativeGetLogs(JNIEnv* env, jobject /*thiz*/) {
    std::string joined;
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        joined.reserve(g_logLines.size() * 96);
        for (const auto& line : g_logLines) {
            joined += line;
            joined += '\n';
        }
    }
    return env->NewStringUTF(joined.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetLogEnabled(JNIEnv* /*env*/, jobject /*thiz*/, jboolean enabled) {
    g_logEnabled.store(enabled == JNI_TRUE, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetLogPath(JNIEnv* env, jobject /*thiz*/, jstring pathJ) {
    const char* pathC = env->GetStringUTFChars(pathJ, nullptr);
    std::string path(pathC ? pathC : "");
    env->ReleaseStringUTFChars(pathJ, pathC);
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        initLogFileLocked(path);
    }
    LOGI("=== Native log session started (%s) ===", path.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeClearLogs(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logLines.clear();
    if (!g_logFilePath.empty()) {
        if (g_logFile) {
            std::fclose(g_logFile);
            g_logFile = nullptr;
            g_logFd = -1;
        }
        g_logFile = std::fopen(g_logFilePath.c_str(), "wb");
        if (g_logFile) {
            std::fclose(g_logFile);
            g_logFile = std::fopen(g_logFilePath.c_str(), "ab");
            if (g_logFile) g_logFd = fileno(g_logFile);
        }
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeApplyCoreOptions(
    JNIEnv* env,
    jobject /*thiz*/,
    jboolean interframeBlending,
    jint frameskip,
    jboolean skipBios,
    jstring idleOptimizationJ,
    jboolean allowOpposingDirections,
    jboolean muteDuringFastForward,
    jint audioBufferSize,
    jint audioSampleRate,
    jstring gbModelJ,
    jboolean sgbBorders,
    jboolean crispPixelFilter) {
    const char* idleC = env->GetStringUTFChars(idleOptimizationJ, nullptr);
    const char* gbC = env->GetStringUTFChars(gbModelJ, nullptr);
    std::string idleOpt(idleC ? idleC : "detect");
    std::string gbModel(gbC ? gbC : "Autodetect");
    env->ReleaseStringUTFChars(idleOptimizationJ, idleC);
    env->ReleaseStringUTFChars(gbModelJ, gbC);

    bool sampleRateChanged = false;
    {
        std::lock_guard<std::mutex> lock0(g_rt.slots[0].coreMutex);
        std::lock_guard<std::mutex> lock1(g_rt.slots[1].coreMutex);
        sampleRateChanged = (g_rt.options.audioSampleRate != audioSampleRate);
        g_rt.options.interframeBlending = (interframeBlending == JNI_TRUE);
        g_rt.options.frameskip = frameskip;
        g_rt.options.skipBios = (skipBios == JNI_TRUE);
        g_rt.options.idleOptimization = idleOpt;
        g_rt.options.allowOpposingDirections = (allowOpposingDirections == JNI_TRUE);
        g_rt.options.muteDuringFastForward = (muteDuringFastForward == JNI_TRUE);
        g_rt.options.audioBufferSize = audioBufferSize;
        g_rt.options.audioSampleRate = audioSampleRate;
        g_rt.options.gbModel = gbModel;
        g_rt.options.sgbBorders = (sgbBorders == JNI_TRUE);
        g_rt.options.crispPixelFilter = (crispPixelFilter == JNI_TRUE);

        g_rt.muteDuringFastForward.store(g_rt.options.muteDuringFastForward, std::memory_order_relaxed);
        g_rt.activeSampleRate.store(audioSampleRate, std::memory_order_relaxed);
        g_rt.linearFilter.store(!g_rt.options.crispPixelFilter, std::memory_order_relaxed);
        g_rt.frameskipMode.store(g_lastLoadWasDual.load(std::memory_order_relaxed) ? 0 : frameskip, std::memory_order_relaxed);

        for (int i = 0; i < 2; ++i) {
            if (g_rt.slots[i].core) {
                applyOptionsToCoreLocked(g_rt.slots[i].core);
            }
        }
    }

    if (sampleRateChanged && g_rt.slPlayerObj != nullptr) {
        stopAudioEngine();
        startAudioEngine();
    }
    LOGI("Core options applied (frameskip=%d, blending=%d, sr=%d, gb=%s)",
         frameskip, interframeBlending == JNI_TRUE ? 1 : 0, audioSampleRate, gbModel.c_str());
}

namespace {

bool isSupportedRomExt(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext == ".gba" || ext == ".gbc" || ext == ".gb";
}

bool mkdirRecursive(const std::string& dirPath) {
    if (dirPath.empty()) return false;
    std::string current;
    current.reserve(dirPath.size());
    for (size_t i = 0; i < dirPath.size(); ++i) {
        const char ch = dirPath[i];
        current.push_back(ch);
        if (ch == '/' && current.size() > 1) {
            if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
                return false;
            }
        }
    }
    if (mkdir(current.c_str(), 0755) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

std::string sanitizeRelativePath(const std::string& raw) {
    std::string out;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t slash = raw.find_first_of("/\\", start);
        if (slash == std::string::npos) slash = raw.size();
        const std::string seg = raw.substr(start, slash - start);
        if (!seg.empty() && seg != "." && seg != "..") {
            if (!out.empty()) out.push_back('/');
            out += seg;
        }
        start = slash + 1;
    }
    return out;
}

std::string decodeEntryPath(JNIEnv* env, jclass cls, jmethodID decodeMethod, struct archive_entry* entry) {
    const char* utf8 = archive_entry_pathname_utf8(entry);
    if (utf8 && utf8[0] != '\0') {
        std::string s(utf8);
        // 若 libarchive 未含 U+FFFD 替换符，直接信任 UTF-8
        if (s.find("\xEF\xBF\xBD") == std::string::npos) {
            return s;
        }
    }
    const char* raw = archive_entry_pathname(entry);
    if (!raw || raw[0] == '\0') return "";
    const jsize len = static_cast<jsize>(std::strlen(raw));
    jbyteArray arr = env->NewByteArray(len);
    env->SetByteArrayRegion(arr, 0, len, reinterpret_cast<const jbyte*>(raw));
    auto decodedJ = static_cast<jstring>(env->CallStaticObjectMethod(cls, decodeMethod, arr));
    env->DeleteLocalRef(arr);
    if (!decodedJ) return std::string(raw);
    const char* decodedC = env->GetStringUTFChars(decodedJ, nullptr);
    std::string out(decodedC ? decodedC : raw);
    env->ReleaseStringUTFChars(decodedJ, decodedC);
    env->DeleteLocalRef(decodedJ);
    return out;
}

} // namespace

extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeExtractArchive(
    JNIEnv* env,
    jobject thiz,
    jstring archivePathJ,
    jstring destDirJ) {
    const char* archC = env->GetStringUTFChars(archivePathJ, nullptr);
    const char* destC = env->GetStringUTFChars(destDirJ, nullptr);
    std::string archivePath(archC ? archC : "");
    std::string destDir(destC ? destC : "");
    env->ReleaseStringUTFChars(archivePathJ, archC);
    env->ReleaseStringUTFChars(destDirJ, destC);

    jclass strCls = env->FindClass("java/lang/String");
    jclass mainCls = env->GetObjectClass(thiz);
    jmethodID decodeMethod = env->GetStaticMethodID(mainCls, "decodeArchivePath", "([B)Ljava/lang/String;");

    std::vector<std::string> extractedFiles;
    struct archive* a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_zip(a);
    archive_read_support_format_7zip(a);
    archive_read_support_format_rar(a);
    archive_read_support_format_rar5(a);

    if (archive_read_open_filename(a, archivePath.c_str(), 16384) == ARCHIVE_OK) {
        struct archive_entry* entry = nullptr;
        while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
            if (archive_entry_filetype(entry) != AE_IFREG) {
                archive_read_data_skip(a);
                continue;
            }
            const std::string decoded = decodeEntryPath(env, mainCls, decodeMethod, entry);
            const std::string rel = sanitizeRelativePath(decoded);
            if (rel.empty() || !isSupportedRomExt(rel)) {
                archive_read_data_skip(a);
                continue;
            }

            const std::string outPath = destDir + "/" + rel;
            const size_t lastSlash = outPath.find_last_of('/');
            if (lastSlash != std::string::npos) {
                mkdirRecursive(outPath.substr(0, lastSlash));
            }

            FILE* out = std::fopen(outPath.c_str(), "wb");
            if (!out) {
                LOGE("Failed to open extracted output: %s", outPath.c_str());
                archive_read_data_skip(a);
                continue;
            }

            const void* buff = nullptr;
            size_t size = 0;
            la_int64_t offset = 0;
            bool writeOk = true;
            int r = ARCHIVE_OK;
            while ((r = archive_read_data_block(a, &buff, &size, &offset)) == ARCHIVE_OK) {
                if (size > 0 && std::fwrite(buff, 1, size, out) != size) {
                    writeOk = false;
                    break;
                }
            }
            std::fclose(out);

            if (writeOk && r == ARCHIVE_EOF) {
                extractedFiles.push_back(outPath);
                LOGI("Extracted ROM: %s", outPath.c_str());
            } else {
                LOGE("Archive read error for %s: %s", rel.c_str(), archive_error_string(a));
            }
        }
    } else {
        LOGE("Failed to open archive %s: %s", archivePath.c_str(), archive_error_string(a));
    }

    archive_read_free(a);

    jobjectArray res = env->NewObjectArray(static_cast<jsize>(extractedFiles.size()), strCls, nullptr);
    for (jsize i = 0; i < static_cast<jsize>(extractedFiles.size()); ++i) {
        jstring s = env->NewStringUTF(extractedFiles[static_cast<size_t>(i)].c_str());
        env->SetObjectArrayElement(res, i, s);
        env->DeleteLocalRef(s);
    }
    return res;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLanHost(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jint port) {
    if (!attachLanLink(0)) return JNI_FALSE;
    if (!g_lan.transport.startHost(static_cast<int>(port))) {
        detachLanLink();
        return JNI_FALSE;
    }
    LOGI("LAN Host started on port %d", static_cast<int>(port));
    return JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLanConnect(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring hostIpJ,
    jint port) {
    const char* ipC = env->GetStringUTFChars(hostIpJ, nullptr);
    std::string hostIp(ipC ? ipC : "");
    env->ReleaseStringUTFChars(hostIpJ, ipC);
    if (hostIp.empty()) return JNI_FALSE;
    if (!attachLanLink(1)) return JNI_FALSE;
    if (!g_lan.transport.startClient(hostIp, static_cast<int>(port))) {
        detachLanLink();
        return JNI_FALSE;
    }
    LOGI("LAN Client connecting to %s:%d", hostIp.c_str(), static_cast<int>(port));
    return JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeLanStop(
    JNIEnv* /*env*/,
    jobject /*thiz*/) {
    detachLanLink();
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeLanGetStatus(
    JNIEnv* env,
    jobject /*thiz*/) {
    const alphagba::LanStatus st = g_lan.transport.getStatus();
    jint vals[6] = {
        st.state,
        st.role,
        st.rttMs,
        st.txCount,
        st.rxCount,
        st.port,
    };
    jintArray arr = env->NewIntArray(6);
    env->SetIntArrayRegion(arr, 0, 6, vals);
    return arr;
}

namespace {
std::string buildFullDebugInfoJson() {
    char buf[8192] = {0};
    size_t pos = 0;
    auto append = [&](const char* fmt, ...) {
        if (pos >= sizeof(buf) - 1) return;
        va_list args;
        va_start(args, fmt);
        int n = std::vsnprintf(buf + pos, sizeof(buf) - pos, fmt, args);
        va_end(args);
        if (n > 0) {
            const size_t avail = sizeof(buf) - 1 - pos;
            pos += (static_cast<size_t>(n) < avail) ? static_cast<size_t>(n) : avail;
        }
    };

    const bool lanActive = g_lan.active.load(std::memory_order_acquire);
    const char* mode = "NONE";
    if (lanActive) {
        mode = "LAN_GBA";
    } else if (g_rt.slots[0].useVbam && g_rt.slots[1].useVbam) {
        mode = "DUAL_VBAM_ISOLATED";
    } else if (g_rt.slots[0].useVbam) {
        mode = "SINGLE_VBAM";
    } else if (g_lockstep.active && g_lockstep.isGba) {
        mode = "DUAL_GBA_BROKER";
    } else if (g_lockstep.active && !g_lockstep.isGba) {
        mode = "DUAL_GB_LOCKSTEP";
    }

    std::string reqCoreSnap, actCoreSnap;
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        reqCoreSnap = g_lastLoadWasDual.load(std::memory_order_relaxed) ? g_dualCorePref : g_singleCorePref;
        actCoreSnap = g_activeCoreName;
    }
    append("{\"mode\":\"%s\",\"reqCore\":\"%s\",\"activeCore\":\"%s\",\"vbamReady\":%s,\"vbamLinkMode\":\"%s\","
           "\"audioSlot\":%d,\"sr\":%d,\"muted\":%s,\"vol\":%.2f,\"spdSet\":%.2f,\"fsMode\":%d",
           mode, reqCoreSnap.c_str(), actCoreSnap.c_str(),
           g_rt.slots[0].vbam.isLoaded() ? "true" : "false",
           g_vbamLinkMode.load(std::memory_order_relaxed) == 1 ? "cableIpc" : "broker",
           g_rt.activeAudioSlot.load(std::memory_order_relaxed),
           g_rt.activeSampleRate.load(std::memory_order_relaxed),
           g_rt.audioMuted.load(std::memory_order_relaxed) ? "true" : "false",
           g_rt.audioVolume.load(std::memory_order_relaxed),
           g_rt.speedMultiplier.load(std::memory_order_relaxed),
           g_rt.frameskipMode.load(std::memory_order_relaxed));

    // Middleman / Broker snapshot
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        const auto& b = g_lockstep.broker;
        append(",\"broker\":{\"active\":%s,\"conn\":[%d,%d],\"irqEn\":[%d,%d],"
               "\"inFlight\":%s,\"skew\":%lld,\"activeSlot\":%d,"
               "\"tx\":[\"0x%04X\",\"0x%04X\"],\"lastPkt\":[\"0x%04X\",\"0x%04X\"],"
               "\"seq\":%llu,\"ackSeq\":%llu,\"xfer\":%llu,"
               "\"masterDone\":%llu,\"slaveDeliv\":%llu,"
               "\"qSize\":%zu,\"qDrop\":%llu,"
               "\"txW\":[%llu,%llu],\"cntW\":[%llu,%llu],\"otherW\":[%llu,%llu]}",
               b.active ? "true" : "false",
               b.connected[0] ? 1 : 0, b.connected[1] ? 1 : 0,
               b.irqEnabled[0] ? 1 : 0, b.irqEnabled[1] ? 1 : 0,
               b.masterTransferInFlight ? "true" : "false",
               static_cast<long long>(g_lockstep.cycleSkew),
               g_lockstep.activeStepSlot,
               b.txWord[0], b.txWord[1],
               b.lastPacket[0], b.lastPacket[1],
               static_cast<unsigned long long>(b.packetSeq),
               static_cast<unsigned long long>(b.slaveAckSeq),
               static_cast<unsigned long long>(b.xferCount),
               static_cast<unsigned long long>(b.masterDoneCount),
               static_cast<unsigned long long>(b.slaveDeliverCount),
               b.slaveQueue.size(),
               static_cast<unsigned long long>(b.queueDropCount),
               static_cast<unsigned long long>(b.txWriteCount[0]),
               static_cast<unsigned long long>(b.txWriteCount[1]),
               static_cast<unsigned long long>(b.cntWriteCount[0]),
               static_cast<unsigned long long>(b.cntWriteCount[1]),
               static_cast<unsigned long long>(b.otherRegWriteCount[0]),
               static_cast<unsigned long long>(b.otherRegWriteCount[1]));

        append(",\"gbLockstep\":{\"cycles\":[%lld,%lld],\"wait\":%d,\"sigSeq\":%llu,\"attached\":[%d,%d]}",
               static_cast<long long>(g_lockstep.totalCycles[0]),
               static_cast<long long>(g_lockstep.totalCycles[1]),
               g_lockstep.waitingCount,
               static_cast<unsigned long long>(g_lockstep.signalSeq),
               g_lockstep.nodeAttached[0] ? 1 : 0,
               g_lockstep.nodeAttached[1] ? 1 : 0);
    }

    // LAN snapshot
    {
        const auto d = g_lan.transport.getDebugSnapshot();
        append(",\"lan\":{\"active\":%s,\"state\":%d,\"role\":%d,\"port\":%d,"
               "\"rttMs\":%d,\"tx\":%d,\"rx\":%d,\"seq\":%u,"
               "\"localTx\":\"0x%04X\",\"remoteTx\":\"0x%04X\","
               "\"localMulti\":%s,\"peerMulti\":%s,"
               "\"outQ\":%zu,\"rxQ\":%zu}",
               lanActive ? "true" : "false",
               d.state, d.role, d.port, d.rttMs, d.txCount, d.rxCount, d.packetSeq,
               d.localTxWord, d.remoteTxWord,
               d.localInMulti ? "true" : "false",
               d.peerInMulti ? "true" : "false",
               d.outQueueSize, d.rxQueueSize);
    }

    // Per-slot instance snapshots (both mGBA and VBA-M)
    append(",\"slots\":[");
    for (int i = 0; i < 2; ++i) {
        if (i > 0) append(",");
        const auto& s = g_rt.slots[i];
        const bool loaded = s.useVbam ? s.vbam.isGameLoaded() : (s.core != nullptr);
        append("{\"slot\":%d,\"backend\":\"%s\",\"loaded\":%s,\"run\":%s,\"pause\":%s,"
               "\"fps\":%.1f,\"spd\":%.2f,\"fc\":%llu,\"keys\":\"0x%04X\",\"size\":\"%ux%u\"",
               i,
               s.useVbam ? "vbam" : "mgba",
               loaded ? "true" : "false",
               s.running.load(std::memory_order_relaxed) ? "true" : "false",
               s.paused.load(std::memory_order_relaxed) ? "true" : "false",
               s.measuredFps.load(std::memory_order_relaxed),
               s.measuredSpeed.load(std::memory_order_relaxed),
               static_cast<unsigned long long>(s.frameCounter.load(std::memory_order_relaxed)),
               s.keyMask.load(std::memory_order_relaxed),
               s.videoWidth,
               s.videoHeight);

        if (s.useVbam) {
            const auto vd = s.vbam.getDebugInfo();
            append(",\"vbam\":{\"loaded\":%s,\"game\":%s,\"iso\":%s,\"linkBridge\":%s,\"core\":\"%s %s\","
                   "\"pix\":\"%s\",\"fps\":%.3f,\"sr\":%.1f,\"env\":%llu,\"envUnh\":%llu,"
                   "\"runs\":%llu,\"vF\":%llu,\"aF\":%llu,\"sram\":%zu,\"ser\":%zu,\"err\":\"%s\"}",
                   vd.loaded ? "true" : "false",
                   vd.gameLoaded ? "true" : "false",
                   vd.isIsolatedCopy ? "true" : "false",
                   vd.hasLinkBridge ? "true" : "false",
                   vd.coreName.c_str(), vd.coreVersion.c_str(),
                   alphagba::VbamHost::pixelFormatName(vd.pixelFormat),
                   vd.fps, vd.sampleRate,
                   static_cast<unsigned long long>(vd.envCalls),
                   static_cast<unsigned long long>(vd.unhandledEnvCalls),
                   static_cast<unsigned long long>(vd.runCalls),
                   static_cast<unsigned long long>(vd.videoFrames),
                   static_cast<unsigned long long>(vd.audioFrames),
                   vd.sramBytes, vd.serializeBytes,
                   vd.lastError.c_str());
            if (s.vbam.linkGetRegs_) {
                uint16_t r[10] = {0};
                s.vbam.linkGetRegs_(r);
                append(",\"SIOCNT\":\"0x%04X\",\"RCNT\":\"0x%04X\",\"SEND\":\"0x%04X\","
                       "\"MULTI\":[\"0x%04X\",\"0x%04X\",\"0x%04X\",\"0x%04X\"],"
                       "\"IE\":\"0x%04X\",\"IF\":\"0x%04X\",\"IME\":%u",
                       r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9]);
            }
        } else if (loaded && s.core->board) {
            const auto plat = s.core->platform(s.core);
            if (plat == mPLATFORM_GBA) {
                auto* gba = static_cast<struct GBA*>(s.core->board);
                const uint16_t* io = gba->memory.io;
                const bool evSched = lanActive && i == 0
                    ? g_lan.node.eventScheduled
                    : g_lockstep.gbaNodes[i].eventScheduled;
                const bool txPend = lanActive && i == 0
                    ? g_lan.node.transferPending
                    : g_lockstep.gbaNodes[i].transferPending;
                append(",\"plat\":\"GBA\",\"sioMode\":%d,"
                       "\"SIOCNT\":\"0x%04X\",\"RCNT\":\"0x%04X\",\"SEND\":\"0x%04X\","
                       "\"MULTI\":[\"0x%04X\",\"0x%04X\",\"0x%04X\",\"0x%04X\"],"
                       "\"IE\":\"0x%04X\",\"IF\":\"0x%04X\",\"IME\":%u,"
                       "\"evSched\":%s,\"txPend\":%s,"
                       "\"lastSeq\":%llu,\"ackSeq\":%llu",
                       static_cast<int>(gba->sio.mode),
                       io[0x128 >> 1], io[0x134 >> 1], io[0x12A >> 1],
                       io[0x120 >> 1], io[0x122 >> 1], io[0x124 >> 1], io[0x126 >> 1],
                       io[0x200 >> 1], io[0x202 >> 1], io[0x208 >> 1] & 1u,
                       evSched ? "true" : "false",
                       txPend ? "true" : "false",
                       static_cast<unsigned long long>(g_lockstep.gbaNodes[i].lastSeenSeq),
                       static_cast<unsigned long long>(g_lockstep.gbaNodes[i].pendingAckSeq));
            } else if (plat == mPLATFORM_GB) {
                auto* gb = static_cast<struct GB*>(s.core->board);
                append(",\"plat\":\"GB\",\"SB\":\"0x%02X\",\"SC\":\"0x%02X\"",
                       gb->memory.io[0x01], gb->memory.io[0x02]);
            }
        }
        append("}");
    }
    append("]}");
    buf[sizeof(buf) - 1] = '\0';
    return std::string(buf);
}

void dumpFullStateToLog(const char* reason) {
    const std::string json = buildFullDebugInfoJson();
    LOGI("[FULL_STATE:%s] %s", reason ? reason : "manual", json.c_str());
}
} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_alphagba_emu_MainActivity_nativeGetLinkDebugInfo(
    JNIEnv* env,
    jobject /*thiz*/) {
    const std::string json = buildFullDebugInfoJson();
    return env->NewStringUTF(json.c_str());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_alphagba_emu_MainActivity_nativeDumpDebugSnapshot(
    JNIEnv* env,
    jobject /*thiz*/) {
    dumpFullStateToLog("manual_dump");
    const std::string json = buildFullDebugInfoJson();
    return env->NewStringUTF(json.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetCorePreference(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring singleCoreJ,
    jstring dualCoreJ) {
    const char* sC = env->GetStringUTFChars(singleCoreJ, nullptr);
    const char* dC = env->GetStringUTFChars(dualCoreJ, nullptr);
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        if (sC && sC[0] != '\0') g_singleCorePref = sC;
        if (dC && dC[0] != '\0') g_dualCorePref = dC;
    }
    env->ReleaseStringUTFChars(singleCoreJ, sC);
    env->ReleaseStringUTFChars(dualCoreJ, dC);
    LOGI("Core preference updated: single=%s dual=%s",
         g_singleCorePref.c_str(), g_dualCorePref.c_str());
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetVbamLinkMode(
    JNIEnv* /*env*/,
    jobject /*thiz*/,
    jint mode) {
    const int clamped = (mode == 1) ? 1 : 0;
    g_vbamLinkMode.store(clamped, std::memory_order_relaxed);
    LOGI("VBA-M link mode updated: %s (%d)", clamped == 1 ? "cableIpc (0304)" : "broker (0258)", clamped);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_alphagba_emu_MainActivity_nativeGetActiveCoreInfo(
    JNIEnv* env,
    jobject /*thiz*/) {
    std::string s, d, a;
    {
        std::lock_guard<std::mutex> lock(g_corePrefMutex);
        s = g_singleCorePref;
        d = g_dualCorePref;
        a = g_activeCoreName;
    }
    g_rt.slots[0].vbam.setLogger(vbamHostLogSink);
    const bool ready = g_rt.slots[0].vbam.ensureLoaded(0, false, "", nullptr);
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "{\"single\":\"%s\",\"dual\":\"%s\",\"active\":\"%s\",\"vbamReady\":%s,\"vbamErr\":\"%s\"}",
                  s.c_str(), d.c_str(), a.c_str(),
                  ready ? "true" : "false",
                  ready ? "" : g_rt.slots[0].vbam.lastError().c_str());
    return env->NewStringUTF(buf);
}
