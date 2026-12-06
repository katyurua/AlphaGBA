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
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/sio.h>
#include <mgba/internal/gba/sio/lockstep.h>
#include <mgba-util/vfs.h>
}

#include "audio_ring_buffer.h"

#define LOG_TAG "AlphaGBA-Native"

namespace {

constexpr size_t kMaxLogLines = 800;
constexpr size_t kMaxLogFileBytes = 512 * 1024;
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
        char lineBuf[1024];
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

// 同时写入 logcat、内存环形缓冲区与持久化日志文件，闪退后重启仍可查看。
void logMessage(int priority, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char body[768];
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

    char line[832];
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

struct LockstepCoordinator {
    std::mutex mutex;
    std::condition_variable cv;
    bool active = false;
    bool isGba = true;
    std::atomic<bool> aborted{false};
    int64_t totalCycles[2] = {0, 0};
    int waitingCount = 0;
    uint64_t signalSeq = 0;
    std::atomic<bool> loggedFirstSync{false};

    struct GBASIOLockstep gba{};
    struct GBASIOLockstepNode gbaNodes[2]{};
    struct GBSIOLockstep gb{};
    struct GBSIOLockstepNode gbNodes[2]{};
    bool nodeAttached[2] = {false, false};
};

LockstepCoordinator g_lockstep;

inline bool bothSlotsActive() {
    return !g_lockstep.aborted.load(std::memory_order_acquire) &&
           g_rt.slots[0].running.load(std::memory_order_acquire) &&
           g_rt.slots[1].running.load(std::memory_order_acquire) &&
           !g_rt.slots[0].paused.load(std::memory_order_acquire) &&
           !g_rt.slots[1].paused.load(std::memory_order_acquire);
}

bool lockstepSignal(struct mLockstep* lockstep, unsigned mask) {
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    const uint64_t seq = ++g_lockstep.signalSeq;
    if (seq <= 10 || (seq % 10000) == 0) {
        LOGD("Lockstep signal#%llu: mask=0x%x attached=%d transferActive=%d waitCnt=%d cyc=(%lld,%lld)",
             static_cast<unsigned long long>(seq),
             mask,
             lockstep ? lockstep->attached : -1,
             lockstep ? lockstep->transferActive : -1,
             g_lockstep.waitingCount,
             static_cast<long long>(g_lockstep.totalCycles[0]),
             static_cast<long long>(g_lockstep.totalCycles[1]));
    }
    if (lockstep && lockstep->transferActive && lockstep->attached > 1) {
        static std::atomic<int> xferLogs{0};
        if (xferLogs.fetch_add(1, std::memory_order_relaxed) < 10) {
            LOGI("Lockstep signal xfer: mask=0x%x transferActive=%d waitCnt=%d cyc=(%lld,%lld)",
                 mask,
                 lockstep->transferActive,
                 g_lockstep.waitingCount,
                 static_cast<long long>(g_lockstep.totalCycles[0]),
                 static_cast<long long>(g_lockstep.totalCycles[1]));
        }
    }
    g_lockstep.cv.notify_all();
    return !g_lockstep.aborted.load(std::memory_order_acquire);
}

bool lockstepWait(struct mLockstep* lockstep, unsigned mask) {
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    const uint64_t startSeq = g_lockstep.signalSeq;
    ++g_lockstep.waitingCount;
    static std::atomic<int> waitLogs{0};
    if (waitLogs.fetch_add(1, std::memory_order_relaxed) < 10) {
        LOGI("Lockstep wait enter: mask=0x%x transferActive=%d waitCnt=%d seq=%llu cyc=(%lld,%lld)",
             mask,
             lockstep ? lockstep->transferActive : -1,
             g_lockstep.waitingCount,
             static_cast<unsigned long long>(startSeq),
             static_cast<long long>(g_lockstep.totalCycles[0]),
             static_cast<long long>(g_lockstep.totalCycles[1]));
    }
    // 唤醒可能正在 useCycles/addCycles 中等待的另一端，防止互相卡死
    g_lockstep.cv.notify_all();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (bothSlotsActive() &&
           g_lockstep.signalSeq == startSeq &&
           std::chrono::steady_clock::now() < deadline) {
        g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
    }
    const bool timedOut = (g_lockstep.signalSeq == startSeq &&
                           std::chrono::steady_clock::now() >= deadline);
    --g_lockstep.waitingCount;
    if (timedOut) {
        LOGW("Lockstep wait timeout: mask=0x%x transferActive=%d seq=%llu",
             mask,
             lockstep ? lockstep->transferActive : -1,
             static_cast<unsigned long long>(startSeq));
        return false;
    }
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
    if (lockstep && lockstep->transferActive != 0) {
        static std::atomic<int> useXferLogs{0};
        if (useXferLogs.fetch_add(1, std::memory_order_relaxed) < 12) {
            LOGI("Lockstep useCycles xfer: id=%d cycles=%d transferActive=%d waitCnt=%d cyc=(%lld,%lld)",
                 id, cycles, lockstep->transferActive, g_lockstep.waitingCount,
                 static_cast<long long>(g_lockstep.totalCycles[0]),
                 static_cast<long long>(g_lockstep.totalCycles[1]));
        }
    }
    if (lockstep && lockstep->attached > 1) {
        const int other = 1 - id;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
        // 从端(id=1)绝不能超前主端(id=0)，确保主端发起联机传输时从端刚好在同步点后方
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
    LOGD("Lockstep node unload (SIO mode switch); waking waiters without aborting");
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
        for (int i = 0; i < 2; ++i) {
            if (g_rt.slots[i].core && g_rt.slots[i].core->platform(g_rt.slots[i].core) == mPLATFORM_GBA) {
                auto* gba = static_cast<struct GBA*>(g_rt.slots[i].core->board);
                if (gba) GBASIOSetDriver(&gba->sio, nullptr, SIO_MULTI);
            }
            if (g_lockstep.nodeAttached[i]) {
                GBASIOLockstepDetachNode(&g_lockstep.gba, &g_lockstep.gbaNodes[i]);
                g_lockstep.nodeAttached[i] = false;
            }
        }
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
    }
    g_lockstep.active = false;
    LOGI("Dual-screen lockstep detached");
}

void attachDualLockstep() {
    detachDualLockstep();
    struct mCore* c0 = g_rt.slots[0].core;
    struct mCore* c1 = g_rt.slots[1].core;
    if (!c0 || !c1) return;

    const auto p0 = c0->platform(c0);
    const auto p1 = c1->platform(c1);
    if (p0 != p1) {
        LOGW("Dual-screen lockstep skipped: mismatched platforms (%d vs %d)",
             static_cast<int>(p0), static_cast<int>(p1));
        return;
    }

    g_lockstep.aborted.store(false, std::memory_order_release);
    g_lockstep.totalCycles[0] = 0;
    g_lockstep.totalCycles[1] = 0;
    g_lockstep.waitingCount = 0;
    g_lockstep.signalSeq = 0;
    g_lockstep.loggedFirstSync.store(false, std::memory_order_relaxed);

    if (p0 == mPLATFORM_GBA) {
        g_lockstep.isGba = true;
        std::memset(&g_lockstep.gba, 0, sizeof(g_lockstep.gba));
        std::memset(g_lockstep.gbaNodes, 0, sizeof(g_lockstep.gbaNodes));
        GBASIOLockstepInit(&g_lockstep.gba);
        bindLockstepCallbacks(&g_lockstep.gba.d);
        for (int i = 0; i < 2; ++i) {
            GBASIOLockstepNodeCreate(&g_lockstep.gbaNodes[i]);
            GBASIOLockstepAttachNode(&g_lockstep.gba, &g_lockstep.gbaNodes[i]);
            LOGI("GBA Lockstep node[%d] attached (id=%d, attached=%d)",
                 i, g_lockstep.gbaNodes[i].id, g_lockstep.gba.d.attached);
            g_lockstep.nodeAttached[i] = true;
            auto* gba = static_cast<struct GBA*>(g_rt.slots[i].core->board);
            if (gba) GBASIOSetDriver(&gba->sio, &g_lockstep.gbaNodes[i].d, SIO_MULTI);
        }
        g_lockstep.active = true;
        LOGI("GBA Lockstep link-cable attached for 2 instances");
    } else if (p0 == mPLATFORM_GB) {
        g_lockstep.isGba = false;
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

void emulationLoop(CoreSlot* slot) {
    using clock = std::chrono::steady_clock;
    auto lastStatTime = clock::now();
    int emulatedFramesInWindow = 0;
    uint64_t totalFrames = 0;
    uint64_t postedFrames = 0;
    auto nextFrameTime = clock::now();

    LOGI("Emulation thread started for slot %d", slot->index);
    while (slot->running.load(std::memory_order_acquire)) {
        if (slot->paused.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            nextFrameTime = clock::now();
            continue;
        }

        const double speed = g_rt.speedMultiplier.load(std::memory_order_relaxed);
        const int fsMode = g_rt.frameskipMode.load(std::memory_order_relaxed);
        int steps = speed >= 1.5 ? static_cast<int>(std::round(speed)) : 1;
        if (steps == 1 && fsMode > 0) {
            steps = fsMode + 1;
        }

        {
            std::lock_guard<std::mutex> lock(slot->coreMutex);
            if (!slot->core) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }

            slot->core->setKeys(slot->core, slot->keyMask.load(std::memory_order_relaxed));
            if (g_lockstep.active && g_lockstep.waitingCount > 0) {
                static std::atomic<int> waitFrameLogs{0};
                if (waitFrameLogs.fetch_add(1, std::memory_order_relaxed) < 12) {
                    LOGI("Slot %d frame tick while waitCnt=%d", slot->index, g_lockstep.waitingCount);
                }
            }
            if (g_lockstep.active && g_lockstep.isGba &&
                slot->core->platform(slot->core) == mPLATFORM_GBA) {
                auto* gba = static_cast<struct GBA*>(slot->core->board);
                if (gba && static_cast<int>(gba->sio.mode) != slot->lastSioMode) {
                    slot->lastSioMode = static_cast<int>(gba->sio.mode);
                    LOGI("Slot %d SIO mode changed -> %d",
                         slot->index,
                         slot->lastSioMode);
                }
            }

            if (steps > 1) {
                if (slot->scratchBuffer.size() < static_cast<size_t>(slot->videoWidth) * slot->videoHeight) {
                    slot->scratchBuffer.resize(static_cast<size_t>(slot->videoWidth) * slot->videoHeight);
                }
                slot->core->setVideoBuffer(slot->core, slot->scratchBuffer.data(), slot->videoWidth);
                for (int s = 0; s < steps - 1; ++s) {
                    if (!slot->running.load(std::memory_order_acquire) ||
                        slot->paused.load(std::memory_order_acquire)) {
                        break;
                    }
                    slot->core->runFrame(slot->core);
                    pumpAudioSamples(*slot, slot->core, steps);
                    ++emulatedFramesInWindow;
                    ++totalFrames;
                }
            }

            if (!slot->running.load(std::memory_order_acquire) ||
                slot->paused.load(std::memory_order_acquire)) {
                continue;
            }

            bool posted = false;
            {
                std::lock_guard<std::mutex> wlock(slot->windowMutex);
                if (slot->window) {
                    ANativeWindow_Buffer buf{};
                    if (ANativeWindow_lock(slot->window, &buf, nullptr) == 0) {
                        slot->core->setVideoBuffer(
                            slot->core,
                            static_cast<color_t*>(buf.bits),
                            static_cast<size_t>(buf.stride));
                        const bool logWaitRun = g_lockstep.active && g_lockstep.waitingCount > 0;
                        if (logWaitRun) {
                            static std::atomic<int> runLogs{0};
                            if (runLogs.fetch_add(1, std::memory_order_relaxed) < 8) {
                                LOGI("Slot %d before runFrame (waitCnt=%d)", slot->index, g_lockstep.waitingCount);
                            }
                        }
                        slot->core->runFrame(slot->core);
                        if (logWaitRun) {
                            static std::atomic<int> runEndLogs{0};
                            if (runEndLogs.fetch_add(1, std::memory_order_relaxed) < 8) {
                                LOGI("Slot %d after runFrame (waitCnt=%d)", slot->index, g_lockstep.waitingCount);
                            }
                        }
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
            ++emulatedFramesInWindow;
            ++totalFrames;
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
            emulatedFramesInWindow = 0;
            lastStatTime = now;
        }

        if (speed < 1.5 && fsMode < 0 && !g_lockstep.active) {
            const auto targetStepNs = std::chrono::nanoseconds(static_cast<int64_t>(kTargetFrameDurationNs));
            nextFrameTime += targetStepNs;
            int catchUp = 0;
            while (clock::now() > nextFrameTime + std::chrono::milliseconds(2) &&
                   catchUp < 3 &&
                   slot->running.load(std::memory_order_acquire) &&
                   !slot->paused.load(std::memory_order_acquire)) {
                {
                    std::lock_guard<std::mutex> lock(slot->coreMutex);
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
                std::this_thread::sleep_until(nextFrameTime);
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

    s.core = core;
    outW = static_cast<int>(s.videoWidth);
    outH = static_cast<int>(s.videoHeight);
    LOGI("Slot %d ROM ready: %s (%ux%u)", idx, romPath.c_str(), s.videoWidth, s.videoHeight);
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
    detachDualLockstep();

    const char* romPathC = env->GetStringUTFChars(romPathJ, nullptr);
    const char* saveDirC = env->GetStringUTFChars(saveDirJ, nullptr);
    std::string romPath(romPathC ? romPathC : "");
    std::string saveDir(saveDirC ? saveDirC : "");
    env->ReleaseStringUTFChars(romPathJ, romPathC);
    env->ReleaseStringUTFChars(saveDirJ, saveDirC);

    int outArr[3] = {0, 240, 160};
    if (loadRomIntoSlot(0, romPath, saveDir, outArr[1], outArr[2])) {
        outArr[0] = 1;
    }
    g_rt.activeAudioSlot.store(0, std::memory_order_relaxed);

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

    int outArr[5] = {0, 240, 160, 240, 160};
    const bool ok0 = loadRomIntoSlot(0, topRom, topSave, outArr[1], outArr[2]);
    const bool ok1 = loadRomIntoSlot(1, botRom, botSave, outArr[3], outArr[4]);
    outArr[0] = (ok0 && ok1) ? 1 : 0;
    g_rt.activeAudioSlot.store(0, std::memory_order_relaxed);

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
    stopLoopInternal();
    attachDualLockstep();
    startAudioEngine();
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
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeResume(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_rt.slots[0].paused.store(false, std::memory_order_release);
    if (g_rt.slots[1].core) {
        g_rt.slots[1].paused.store(false, std::memory_order_release);
    }
    g_lockstep.cv.notify_all();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeReset(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (g_rt.slots[0].core) {
        const size_t pixelCount = static_cast<size_t>(g_rt.slots[0].videoWidth) * g_rt.slots[0].videoHeight;
        if (g_rt.slots[0].scratchBuffer.size() < pixelCount) {
            g_rt.slots[0].scratchBuffer.resize(pixelCount);
        }
        g_rt.slots[0].core->setVideoBuffer(g_rt.slots[0].core, g_rt.slots[0].scratchBuffer.data(), g_rt.slots[0].videoWidth);
        g_rt.slots[0].core->reset(g_rt.slots[0].core);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeUnload(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeUnload");
    g_rt.slots[0].paused.store(true, std::memory_order_release);
    g_rt.slots[1].paused.store(true, std::memory_order_release);
    g_rt.slots[0].running.store(false, std::memory_order_release);
    g_rt.slots[1].running.store(false, std::memory_order_release);
    g_lockstep.aborted.store(true, std::memory_order_release);
    g_lockstep.cv.notify_all();
    stopAudioEngine();
    stopLoopInternal();
    detachDualLockstep();
    for (int i = 0; i < 2; ++i) {
        std::lock_guard<std::mutex> lock(g_rt.slots[i].coreMutex);
        if (g_rt.slots[i].core) {
            g_rt.slots[i].core->deinit(g_rt.slots[i].core);
            g_rt.slots[i].core = nullptr;
        }
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetActiveSlot(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    g_rt.activeAudioSlot.store(slot == 1 ? 1 : 0, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSpeed(JNIEnv* /*env*/, jobject /*thiz*/, jdouble speed) {
    g_rt.speedMultiplier.store(speed, std::memory_order_relaxed);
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
    if (!g_rt.slots[0].core) return JNI_FALSE;
    const bool ok = mCoreSaveState(g_rt.slots[0].core, slot, SAVESTATE_ALL);
    if (ok) g_rt.slots[0].pendingThumbSlot.store(slot, std::memory_order_relaxed);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeSaveSlotState(JNIEnv* /*env*/, jobject /*thiz*/, jint coreSlot, jint stateSlot) {
    const int idx = (coreSlot == 1) ? 1 : 0;
    std::lock_guard<std::mutex> lock(g_rt.slots[idx].coreMutex);
    if (!g_rt.slots[idx].core) return JNI_FALSE;
    const bool ok = mCoreSaveState(g_rt.slots[idx].core, stateSlot, SAVESTATE_ALL);
    if (ok) g_rt.slots[idx].pendingThumbSlot.store(stateSlot, std::memory_order_relaxed);
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (!g_rt.slots[0].core) return JNI_FALSE;
    return mCoreLoadState(g_rt.slots[0].core, slot, SAVESTATE_ALL) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadSlotState(JNIEnv* /*env*/, jobject /*thiz*/, jint coreSlot, jint stateSlot) {
    const int idx = (coreSlot == 1) ? 1 : 0;
    std::lock_guard<std::mutex> lock(g_rt.slots[idx].coreMutex);
    if (!g_rt.slots[idx].core) return JNI_FALSE;
    return mCoreLoadState(g_rt.slots[idx].core, stateSlot, SAVESTATE_ALL) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeFlushBatterySave(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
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
        g_rt.frameskipMode.store(frameskip, std::memory_order_relaxed);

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
