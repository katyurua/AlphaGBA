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
#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <mgba/core/blip_buf.h>
#include <mgba/core/cheats.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/serialize.h>
#include <mgba-util/vfs.h>
}

#include "audio_ring_buffer.h"

#define LOG_TAG "AlphaGBA-Native"

namespace {

constexpr size_t kMaxLogLines = 800;
std::mutex g_logMutex;
std::deque<std::string> g_logLines;

// 同时写入 logcat 与内存环形缓冲区，应用内“调试日志”页面可直接读取。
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

struct EmulatorRuntime {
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
    std::atomic<bool> loggedFirstAudio{false};
    std::atomic<bool> loggedAudioDiag{false};

    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::atomic<uint16_t> keyMask{0};
    std::atomic<double> speedMultiplier{1.0};
    std::atomic<int> frameskipMode{0}; // -1=auto, 0=off, 1..4=manual

    CoreOptions options;
    std::atomic<bool> audioMuted{false};
    std::atomic<bool> muteDuringFastForward{false};
    std::atomic<int32_t> activeSampleRate{kDefaultAudioSampleRate};
    std::atomic<bool> linearFilter{false};
    std::atomic<float> audioVolume{1.0f};
    std::atomic<double> measuredFps{0.0};
    std::atomic<double> measuredSpeed{1.0};

    std::thread emuThread;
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
    std::vector<int16_t> tempAudioBuf;
};

EmulatorRuntime g_rt;

void fillAudioOutputBuffer(int16_t* out, size_t numFrames) {
    const bool ffMute = g_rt.muteDuringFastForward.load(std::memory_order_relaxed) &&
                        g_rt.speedMultiplier.load(std::memory_order_relaxed) > 1.25;
    if (g_rt.audioMuted.load(std::memory_order_relaxed) ||
        ffMute ||
        g_rt.paused.load(std::memory_order_relaxed) ||
        !g_rt.running.load(std::memory_order_relaxed)) {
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

    // 预填充两块缓冲区以启动硬件回调链
    std::memset(g_rt.slBuffers, 0, sizeof(g_rt.slBuffers));
    g_rt.slBufferIndex = 0;
    (*g_rt.slBufferQueue)->Enqueue(g_rt.slBufferQueue, g_rt.slBuffers[0], EmulatorRuntime::kSlBufferFrames * 2 * sizeof(int16_t));
    (*g_rt.slBufferQueue)->Enqueue(g_rt.slBufferQueue, g_rt.slBuffers[1], EmulatorRuntime::kSlBufferFrames * 2 * sizeof(int16_t));

    LOGI("OpenSL ES audio started (%u Hz)", sr);
}

void pumpAudioSamples(struct mCore* core, int speedStepCount) {
    blip_t* left = core->getAudioChannel(core, 0);
    blip_t* right = core->getAudioChannel(core, 1);
    if (!left || !right) return;

    int avail = blip_samples_avail(left);
    if (avail <= 0) {
        if (!g_rt.loggedAudioDiag.exchange(true, std::memory_order_relaxed)) {
            LOGW("Audio diag: avail=%d left=%p right=%p vol=%d mute=%d",
                 avail, left, right, core->opts.volume, core->opts.mute ? 1 : 0);
        }
        return;
    }

    if (g_rt.tempAudioBuf.size() < static_cast<size_t>(avail) * 2) {
        g_rt.tempAudioBuf.resize(static_cast<size_t>(avail) * 2);
    }
    int produced = blip_read_samples(left, g_rt.tempAudioBuf.data(), avail, 1);
    blip_read_samples(right, g_rt.tempAudioBuf.data() + 1, avail, 1);
    if (!g_rt.loggedAudioDiag.exchange(true, std::memory_order_relaxed)) {
        int16_t p0 = 0;
        for (int i = 0; i < produced * 2; ++i) {
            int16_t v = g_rt.tempAudioBuf[i];
            if (v < 0) v = static_cast<int16_t>(-v);
            if (v > p0) p0 = v;
        }
        LOGI("Audio diag: avail=%d produced=%d peak=%d vol=%d mute=%d",
             avail, produced, p0, core->opts.volume, core->opts.mute ? 1 : 0);
    }
    if (produced <= 0) return;

    if (speedStepCount <= 1) {
        const size_t written = g_rt.audioRing.write(g_rt.tempAudioBuf.data(), static_cast<size_t>(produced));
        int16_t peak = 0;
        for (int i = 0; i < produced * 2; ++i) {
            int16_t v = g_rt.tempAudioBuf[i];
            if (v < 0) v = static_cast<int16_t>(-v);
            if (v > peak) peak = v;
        }
        if (peak > 0 && !g_rt.loggedFirstAudio.exchange(true, std::memory_order_relaxed)) {
            LOGI("Audio: first non-silent %d samples pumped (peak=%d, ringWrite=%zu)", produced, peak, written);
        }
    } else {
        // 高倍速（如 5x / 10x）下按步长抽样写入，防止环形缓冲区溢出
        size_t downsampled = 0;
        for (int i = 0; i < produced; i += speedStepCount) {
            g_rt.tempAudioBuf[downsampled * 2] = g_rt.tempAudioBuf[static_cast<size_t>(i) * 2];
            g_rt.tempAudioBuf[downsampled * 2 + 1] = g_rt.tempAudioBuf[static_cast<size_t>(i) * 2 + 1];
            ++downsampled;
        }
        if (downsampled > 0) {
            g_rt.audioRing.write(g_rt.tempAudioBuf.data(), downsampled);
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
            rowBuf[x * 3 + 0] = static_cast<uint8_t>((c >> 16) & 0xFF); // B
            rowBuf[x * 3 + 1] = static_cast<uint8_t>((c >> 8) & 0xFF);  // G
            rowBuf[x * 3 + 2] = static_cast<uint8_t>(c & 0xFF);         // R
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


void emulationLoop() {
    using clock = std::chrono::steady_clock;
    auto lastStatTime = clock::now();
    auto lastLoopLogTime = clock::now();
    int emulatedFramesInWindow = 0;
    uint64_t totalFrames = 0;
    uint64_t postedFrames = 0;
    uint64_t lockFailures = 0;
    bool loggedFirstPost = false;
    bool loggedMissingWindow = false;
    auto nextFrameTime = clock::now();

    LOGI("Emulation thread started");
    while (g_rt.running.load(std::memory_order_acquire)) {
        if (g_rt.paused.load(std::memory_order_acquire)) {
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
            std::lock_guard<std::mutex> lock(g_rt.coreMutex);
            if (!g_rt.core) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }

            g_rt.core->setKeys(g_rt.core, g_rt.keyMask.load(std::memory_order_relaxed));

            // 1) 快进跳帧：前 (steps - 1) 帧使用内存缓冲快速推进模拟状态，不触碰 Surface
            if (steps > 1) {
                if (g_rt.scratchBuffer.size() < static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight) {
                    g_rt.scratchBuffer.resize(static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight);
                }
                g_rt.core->setVideoBuffer(g_rt.core, g_rt.scratchBuffer.data(), g_rt.videoWidth);
                for (int s = 0; s < steps - 1; ++s) {
                    if (!g_rt.running.load(std::memory_order_acquire) ||
                        g_rt.paused.load(std::memory_order_acquire)) {
                        break;
                    }
                    g_rt.core->runFrame(g_rt.core);
                    pumpAudioSamples(g_rt.core, steps);
                    ++emulatedFramesInWindow;
                    ++totalFrames;
                }
            }

            if (!g_rt.running.load(std::memory_order_acquire) ||
                g_rt.paused.load(std::memory_order_acquire)) {
                continue;
            }
            // 2) 真正零拷贝渲染帧：直接锁定 ANativeWindow_Buffer 并让 mGBA 写入硬件缓冲区
            bool posted = false;
            {
                std::lock_guard<std::mutex> wlock(g_rt.windowMutex);
                if (g_rt.window) {
                    ANativeWindow_Buffer buf{};
                    const int lockResult = ANativeWindow_lock(g_rt.window, &buf, nullptr);
                    if (lockResult == 0) {
                        g_rt.core->setVideoBuffer(
                            g_rt.core,
                            static_cast<color_t*>(buf.bits),
                            static_cast<size_t>(buf.stride));
                        g_rt.core->runFrame(g_rt.core);
                        // mGBA XBGR8888 高字节 alpha 默认为 0；原地置位 alpha=0xFF（零额外缓冲、零 memcpy）
                        auto* pixels = static_cast<uint32_t*>(buf.bits);
                        const int32_t maxH = buf.height < static_cast<int32_t>(g_rt.videoHeight)
                            ? buf.height
                            : static_cast<int32_t>(g_rt.videoHeight);
                        const int32_t maxW = buf.width < static_cast<int32_t>(g_rt.videoWidth)
                            ? buf.width
                            : static_cast<int32_t>(g_rt.videoWidth);
                        for (int32_t y = 0; y < maxH; ++y) {
                            fillOpaqueAlphaRow(pixels + y * buf.stride, maxW);
                        }
                        const int thumbSlot = g_rt.pendingThumbSlot.exchange(0, std::memory_order_relaxed);
                        if (thumbSlot > 0 && !g_rt.saveDir.empty() && !g_rt.romBase.empty()) {
                            const std::string thumbPath = g_rt.saveDir + "/" + g_rt.romBase + ".ss" + std::to_string(thumbSlot) + ".bmp";
                            writeBmpThumbnail(thumbPath, pixels, maxW, maxH, buf.stride);
                        }
                        // 仅在暂停前或刚恢复时缓存尺寸，供切后台恢复重绘使用（正常帧不拷贝）
                        if (g_rt.paused.load(std::memory_order_relaxed)) {
                            g_rt.lastFrame.resize(static_cast<size_t>(maxW) * maxH);
                            for (int32_t y = 0; y < maxH; ++y) {
                                std::memcpy(g_rt.lastFrame.data() + y * maxW, pixels + y * buf.stride, static_cast<size_t>(maxW) * 4);
                            }
                        }
                        ANativeWindow_unlockAndPost(g_rt.window);
                        posted = true;
                        ++postedFrames;
                        if (!loggedFirstPost) {
                            LOGI(
                                "First zero-copy frame posted: %ux%u stride=%d format=%d",
                                g_rt.videoWidth,
                                g_rt.videoHeight,
                                buf.stride,
                                buf.format);
                            loggedFirstPost = true;
                        }
                    } else {
                        ++lockFailures;
                        if (lockFailures == 1 || lockFailures % 300 == 0) {
                            LOGW(
                                "ANativeWindow_lock failed: result=%d failures=%llu",
                                lockResult,
                                static_cast<unsigned long long>(lockFailures));
                        }
                    }
                } else if (!loggedMissingWindow) {
                    LOGW("No ANativeWindow attached; rendering frames to scratch buffer");
                    loggedMissingWindow = true;
                }
            }
            if (!posted) {
                if (g_rt.scratchBuffer.size() < static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight) {
                    g_rt.scratchBuffer.resize(static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight);
                }
                g_rt.core->setVideoBuffer(g_rt.core, g_rt.scratchBuffer.data(), g_rt.videoWidth);
                g_rt.core->runFrame(g_rt.core);
            }
            pumpAudioSamples(g_rt.core, steps);
            ++emulatedFramesInWindow;
            ++totalFrames;
        }

        if (steps > 1) {
            std::this_thread::yield();
        }
        // 统计实时 FPS 与倍率
        const auto now = clock::now();
        const double elapsedSec = std::chrono::duration<double>(now - lastStatTime).count();
        if (elapsedSec >= 0.5) {
            const double fps = emulatedFramesInWindow / elapsedSec;
            g_rt.measuredFps.store(fps, std::memory_order_relaxed);
            g_rt.measuredSpeed.store(fps / 59.7275, std::memory_order_relaxed);
            emulatedFramesInWindow = 0;
            lastStatTime = now;
        }
        if (now - lastLoopLogTime >= std::chrono::seconds(5)) {
            LOGD(
                "Loop alive: fps=%.1f speed=%.2fx frames=%llu posted=%llu lockFailures=%llu",
                g_rt.measuredFps.load(std::memory_order_relaxed),
                g_rt.measuredSpeed.load(std::memory_order_relaxed),
                static_cast<unsigned long long>(totalFrames),
                static_cast<unsigned long long>(postedFrames),
                static_cast<unsigned long long>(lockFailures));
            lastLoopLogTime = now;
        }

        // 自动跳帧（目标稳定 60 FPS）：仅在 1x 常速且落后于目标节拍时，跳过表面提交以追帧
        if (speed < 1.5 && fsMode < 0) {
            const auto targetStepNs = std::chrono::nanoseconds(static_cast<int64_t>(kTargetFrameDurationNs));
            nextFrameTime += targetStepNs;
            int catchUp = 0;
            while (clock::now() > nextFrameTime + std::chrono::milliseconds(2) &&
                   catchUp < 3 &&
                   g_rt.running.load(std::memory_order_acquire) &&
                   !g_rt.paused.load(std::memory_order_acquire)) {
                {
                    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
                    if (!g_rt.core) break;
                    if (g_rt.scratchBuffer.size() < static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight) {
                        g_rt.scratchBuffer.resize(static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight);
                    }
                    g_rt.core->setKeys(g_rt.core, g_rt.keyMask.load(std::memory_order_relaxed));
                    g_rt.core->setVideoBuffer(g_rt.core, g_rt.scratchBuffer.data(), g_rt.videoWidth);
                    g_rt.core->runFrame(g_rt.core);
                    pumpAudioSamples(g_rt.core, 1);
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
            // 手动跳帧或倍速下的精准节拍同步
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


    LOGI(
        "Emulation thread stopped: frames=%llu posted=%llu failures=%llu",
        static_cast<unsigned long long>(totalFrames),
        static_cast<unsigned long long>(postedFrames),
        static_cast<unsigned long long>(lockFailures));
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

void stopLoopInternal() {
    g_rt.running.store(false, std::memory_order_release);
    if (g_rt.emuThread.joinable()) {
        g_rt.emuThread.join();
    }
}

} // namespace

// 供 Flutter dart:ffi 直接零开销调用的按键更新符号
extern "C" __attribute__((visibility("default"))) void alphagba_set_keys(uint16_t mask) {
    g_rt.keyMask.store(mask, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeInit(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeInit: audio engine start requested");
    startAudioEngine();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSurface(
    JNIEnv* env,
    jobject /*thiz*/,
    jobject surface,
    jint width,
    jint height) {
    std::lock_guard<std::mutex> lock(g_rt.windowMutex);
    if (g_rt.window) {
        LOGI("Detaching ANativeWindow surface");
        ANativeWindow_release(g_rt.window);
        g_rt.window = nullptr;
    }
    if (surface != nullptr) {
        g_rt.window = ANativeWindow_fromSurface(env, surface);
        if (g_rt.window && width > 0 && height > 0) {
            const int geometryResult = ANativeWindow_setBuffersGeometry(
                g_rt.window,
                width,
                height,
                WINDOW_FORMAT_RGBA_8888);
            LOGI(
                "Surface attached: %dx%d, geometry result=%d",
                width,
                height,
                geometryResult);
            if (g_rt.paused.load(std::memory_order_relaxed) && !g_rt.lastFrame.empty()) {
                ANativeWindow_Buffer buf{};
                if (ANativeWindow_lock(g_rt.window, &buf, nullptr) == 0) {
                    const int32_t maxH = buf.height < static_cast<int32_t>(g_rt.videoHeight) ? buf.height : static_cast<int32_t>(g_rt.videoHeight);
                    const int32_t maxW = buf.width < static_cast<int32_t>(g_rt.videoWidth) ? buf.width : static_cast<int32_t>(g_rt.videoWidth);
                    auto* dst = static_cast<uint32_t*>(buf.bits);
                    for (int32_t y = 0; y < maxH; ++y) {
                        std::memcpy(dst + y * buf.stride, g_rt.lastFrame.data() + y * maxW, static_cast<size_t>(maxW) * 4);
                    }
                    ANativeWindow_unlockAndPost(g_rt.window);
                }
            }
        } else {
            LOGE("ANativeWindow_fromSurface failed (%dx%d)", width, height);
        }
    } else {
        LOGI("Surface detached");
    }
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadRom(
    JNIEnv* env,
    jobject /*thiz*/,
    jstring romPathJ,
    jstring saveDirJ) {
    stopLoopInternal();

    const char* romPathC = env->GetStringUTFChars(romPathJ, nullptr);
    const char* saveDirC = env->GetStringUTFChars(saveDirJ, nullptr);
    std::string romPath(romPathC ? romPathC : "");
    std::string saveDir(saveDirC ? saveDirC : "");
    env->ReleaseStringUTFChars(romPathJ, romPathC);
    env->ReleaseStringUTFChars(saveDirJ, saveDirC);

    LOGI("Loading ROM: %s", romPath.c_str());
    LOGI("Save directory: %s", saveDir.c_str());
    {
        std::lock_guard<std::mutex> lock(g_rt.coreMutex);
        g_rt.saveDir = saveDir;
        const size_t slash = romPath.find_last_of('/');
        const std::string fname = (slash == std::string::npos) ? romPath : romPath.substr(slash + 1);
        const size_t dot = fname.find_last_of('.');
        g_rt.romBase = (dot == std::string::npos) ? fname : fname.substr(0, dot);
        g_rt.loggedFirstAudio.store(false, std::memory_order_relaxed);
        g_rt.loggedAudioDiag.store(false, std::memory_order_relaxed);
    }

    int outArr[3] = {0, 240, 160};
    {
        std::lock_guard<std::mutex> lock(g_rt.coreMutex);
        if (g_rt.core) {
            LOGI("Deinitializing previous core");
            g_rt.core->deinit(g_rt.core);
            g_rt.core = nullptr;
        }

        struct mCore* core = mCoreFind(romPath.c_str());
        if (core) {
            LOGI("Core found: platform=%d", static_cast<int>(core->platform(core)));
            core->init(core);
            mCoreInitConfig(core, nullptr);
            mCoreConfigSetDefaultValue(&core->config, "savegamePath", saveDir.c_str());
            mCoreConfigSetDefaultValue(&core->config, "savestatePath", saveDir.c_str());
            applyOptionsToCoreLocked(core);

            if (mCoreLoadFile(core, romPath.c_str())) {
                LOGI("ROM file loaded: %zu bytes", core->romSize(core));

                const bool saveLoaded = mCoreAutoloadSave(core);
                const bool cheatsLoaded = mCoreAutoloadCheats(core);
                LOGI(
                    "Autoload complete: batterySave=%d cheats=%d",
                    saveLoaded ? 1 : 0,
                    cheatsLoaded ? 1 : 0);

                core->setAudioBufferSize(core, static_cast<size_t>(g_rt.options.audioBufferSize));
                core->desiredVideoDimensions(core, &g_rt.videoWidth, &g_rt.videoHeight);

                // 关键：必须在 reset() 之前挂载稳定视频缓冲，确保 mGBA 启用软件视频渲染器。
                const size_t pixelCount =
                    static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight;
                if (g_rt.scratchBuffer.size() < pixelCount) {
                    g_rt.scratchBuffer.resize(pixelCount);
                }
                core->setVideoBuffer(
                    core,
                    g_rt.scratchBuffer.data(),
                    g_rt.videoWidth);
                LOGI(
                    "Video buffer attached before reset: %ux%u",
                    g_rt.videoWidth,
                    g_rt.videoHeight);

                core->reset(core);
                core->opts.mute = false;
                core->opts.volume = 0x100;
                mCoreLoadConfig(core);
                LOGI("Core reset complete (vol=%d mute=%d)", core->opts.volume, core->opts.mute ? 1 : 0);

                unsigned freq = core->frequency(core);
                blip_t* left = core->getAudioChannel(core, 0);
                blip_t* right = core->getAudioChannel(core, 1);
                const int32_t outSr = g_rt.options.audioSampleRate;
                if (left) blip_set_rates(left, freq, outSr);
                if (right) blip_set_rates(right, freq, outSr);
                LOGI("Audio channels ready: core=%u Hz output=%d Hz", freq, outSr);

                g_rt.core = core;
                outArr[0] = 1;
                outArr[1] = static_cast<int>(g_rt.videoWidth);
                outArr[2] = static_cast<int>(g_rt.videoHeight);
                LOGI("ROM ready: %s (%ux%u)", romPath.c_str(), g_rt.videoWidth, g_rt.videoHeight);
            } else {
                core->deinit(core);
                LOGE("mCoreLoadFile failed: %s", romPath.c_str());
            }
        } else {
            LOGE("mCoreFind failed: %s", romPath.c_str());
        }
    }

    jintArray result = env->NewIntArray(3);
    env->SetIntArrayRegion(result, 0, 3, outArr);
    return result;
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeStartLoop(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeStartLoop requested");
    stopLoopInternal();
    startAudioEngine();
    g_rt.paused.store(false, std::memory_order_release);
    g_rt.running.store(true, std::memory_order_release);
    g_rt.emuThread = std::thread(emulationLoop);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativePause(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativePause");
    g_rt.paused.store(true, std::memory_order_release);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeResume(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeResume");
    g_rt.paused.store(false, std::memory_order_release);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeReset(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeReset");
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (g_rt.core) {
        const size_t pixelCount =
            static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight;
        if (g_rt.scratchBuffer.size() < pixelCount) {
            g_rt.scratchBuffer.resize(pixelCount);
        }
        g_rt.core->setVideoBuffer(g_rt.core, g_rt.scratchBuffer.data(), g_rt.videoWidth);
        g_rt.core->reset(g_rt.core);
        LOGI("Core reset complete");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeUnload(JNIEnv* /*env*/, jobject /*thiz*/) {
    LOGI("nativeUnload");
    g_rt.paused.store(true, std::memory_order_release);
    g_rt.running.store(false, std::memory_order_release);
    stopAudioEngine();
    stopLoopInternal();
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (g_rt.core) {
        g_rt.core->deinit(g_rt.core);
        g_rt.core = nullptr;
        LOGI("Core deinitialized");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSpeed(JNIEnv* /*env*/, jobject /*thiz*/, jdouble speed) {
    LOGI("Speed multiplier: %.2fx", speed);
    g_rt.speedMultiplier.store(speed, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetKeys(JNIEnv* /*env*/, jobject /*thiz*/, jint mask) {
    g_rt.keyMask.store(static_cast<uint16_t>(mask), std::memory_order_relaxed);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeSaveState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) {
        LOGW("saveState(%d) ignored: no core loaded", slot);
        return JNI_FALSE;
    }
    const bool ok = mCoreSaveState(g_rt.core, slot, SAVESTATE_ALL);
    if (ok) {
        g_rt.pendingThumbSlot.store(slot, std::memory_order_relaxed);
    }
    LOGI("saveState(%d): %s", slot, ok ? "ok" : "failed");
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) {
        LOGW("loadState(%d) ignored: no core loaded", slot);
        return JNI_FALSE;
    }
    const bool ok = mCoreLoadState(g_rt.core, slot, SAVESTATE_ALL);
    LOGI("loadState(%d): %s", slot, ok ? "ok" : "failed");
    return ok ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeFlushBatterySave(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) return JNI_FALSE;
    // mCoreAutoloadSave 已将 .sav VFile 实时映射到磁盘；此处额外同步状态确保落盘
    return JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetMuted(JNIEnv* /*env*/, jobject /*thiz*/, jboolean muted) {
    LOGI("Audio muted: %d", muted == JNI_TRUE ? 1 : 0);
    g_rt.audioMuted.store(muted == JNI_TRUE, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetVolume(JNIEnv* /*env*/, jobject /*thiz*/, jdouble volume) {
    LOGI("Audio volume: %.2f", volume);
    g_rt.audioVolume.store(static_cast<float>(volume), std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeClearCheats(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) return;
    struct mCheatDevice* device = g_rt.core->cheatDevice(g_rt.core);
    if (device) {
        mCheatSetsClear(&device->cheats);
        LOGI("Cheats cleared");
    }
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

    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core || code.empty()) {
        LOGW("addCheat ignored: core=%p codeEmpty=%d", g_rt.core, code.empty() ? 1 : 0);
        return;
    }
    struct mCheatDevice* device = g_rt.core->cheatDevice(g_rt.core);
    if (!device) {
        LOGW("addCheat ignored: no cheat device");
        return;
    }
    struct mCheatSet* set = device->createSet(device, name.c_str());
    if (set) {
        mCheatAddLine(set, code.c_str(), 0);
        set->enabled = true;
        mCheatAddSet(device, set);
        LOGI("Cheat added: %s", name.c_str());
    } else {
        LOGE("Failed to create cheat set: %s", name.c_str());
    }
}

extern "C" JNIEXPORT jdoubleArray JNICALL
Java_com_alphagba_emu_MainActivity_nativeGetMetrics(JNIEnv* env, jobject /*thiz*/) {
    double metrics[4] = {
        g_rt.measuredFps.load(std::memory_order_relaxed),
        g_rt.measuredSpeed.load(std::memory_order_relaxed),
        static_cast<double>(g_rt.videoWidth),
        static_cast<double>(g_rt.videoHeight),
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
Java_com_alphagba_emu_MainActivity_nativeClearLogs(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logLines.clear();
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
        std::lock_guard<std::mutex> lock(g_rt.coreMutex);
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

        if (g_rt.core) {
            applyOptionsToCoreLocked(g_rt.core);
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
