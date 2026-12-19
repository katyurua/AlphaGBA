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

#include "native_log.h"
#include "rom_archive.h"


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

#include "vbam_link_broker.h"

std::string buildFullDebugInfoJson();
void dumpFullStateToLog(const char* reason);


#include "mgba_link_broker.h"

#include "audio_engine.h"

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

#include "debug_snapshot.h"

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
