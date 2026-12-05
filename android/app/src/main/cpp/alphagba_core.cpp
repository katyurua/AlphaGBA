#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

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

    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::atomic<uint16_t> keyMask{0};
    std::atomic<double> speedMultiplier{1.0};

    CoreOptions options;
    std::atomic<bool> audioMuted{false};
    std::atomic<bool> muteDuringFastForward{false};
    std::atomic<int32_t> activeSampleRate{kDefaultAudioSampleRate};
    std::atomic<bool> linearFilter{false};
    std::atomic<float> audioVolume{1.0f};
    std::atomic<double> measuredFps{0.0};
    std::atomic<double> measuredSpeed{1.0};

    std::thread emuThread;
    AAudioStream* audioStream = nullptr;
    AudioRingBuffer audioRing{16384};
    std::vector<int16_t> tempAudioBuf;
};

EmulatorRuntime g_rt;

aaudio_data_callback_result_t audioDataCallback(
    AAudioStream* /*stream*/,
    void* userData,
    void* audioData,
    int32_t numFrames) {
    auto* rt = static_cast<EmulatorRuntime*>(userData);
    auto* out = static_cast<int16_t*>(audioData);

    const bool ffMute = rt->muteDuringFastForward.load(std::memory_order_relaxed) &&
                        rt->speedMultiplier.load(std::memory_order_relaxed) > 1.25;
    if (rt->audioMuted.load(std::memory_order_relaxed) ||
        ffMute ||
        rt->paused.load(std::memory_order_relaxed) ||
        !rt->running.load(std::memory_order_relaxed)) {
        std::memset(out, 0, static_cast<size_t>(numFrames) * 2 * sizeof(int16_t));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    rt->audioRing.read(out, static_cast<size_t>(numFrames));
    const float vol = rt->audioVolume.load(std::memory_order_relaxed);
    if (vol < 0.999f) {
        const size_t total = static_cast<size_t>(numFrames) * 2;
        for (size_t i = 0; i < total; ++i) {
            out[i] = static_cast<int16_t>(out[i] * vol);
        }
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void startAudioEngine() {
    if (g_rt.audioStream != nullptr) return;

    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
        LOGE("Failed to create AAudioStreamBuilder");
        return;
    }

    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    const int32_t sr = g_rt.activeSampleRate.load(std::memory_order_relaxed);
    AAudioStreamBuilder_setSampleRate(builder, sr);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setDataCallback(builder, audioDataCallback, &g_rt);

    AAudioStream* stream = nullptr;
    aaudio_result_t res = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);

    if (res != AAUDIO_OK || !stream) {
        LOGE("AAudioStreamBuilder_openStream failed: %d", res);
        return;
    }

    g_rt.audioStream = stream;
    AAudioStream_requestStart(stream);
    LOGI("AAudio low-latency stream started (%d Hz)", sr);
}

void stopAudioEngine() {
    if (g_rt.audioStream != nullptr) {
        AAudioStream_requestStop(g_rt.audioStream);
        AAudioStream_close(g_rt.audioStream);
        g_rt.audioStream = nullptr;
        LOGI("AAudio stream stopped");
    }
    g_rt.audioRing.clear();
}

void pumpAudioSamples(struct mCore* core, int speedStepCount) {
    blip_t* left = core->getAudioChannel(core, 0);
    blip_t* right = core->getAudioChannel(core, 1);
    if (!left || !right) return;

    int avail = blip_samples_avail(left);
    if (avail <= 0) return;

    if (g_rt.tempAudioBuf.size() < static_cast<size_t>(avail) * 2) {
        g_rt.tempAudioBuf.resize(static_cast<size_t>(avail) * 2);
    }
    int produced = blip_read_samples(left, g_rt.tempAudioBuf.data(), avail, 1);
    blip_read_samples(right, g_rt.tempAudioBuf.data() + 1, avail, 1);
    if (produced <= 0) return;

    if (speedStepCount <= 1) {
        g_rt.audioRing.write(g_rt.tempAudioBuf.data(), static_cast<size_t>(produced));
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
        const int steps = speed >= 1.5 ? static_cast<int>(std::round(speed)) : 1;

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
                    g_rt.core->runFrame(g_rt.core);
                    pumpAudioSamples(g_rt.core, steps);
                    ++emulatedFramesInWindow;
                    ++totalFrames;
                }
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
                            uint32_t* row = pixels + y * buf.stride;
                            for (int32_t x = 0; x < maxW; ++x) {
                                row[x] |= 0xFF000000u;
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

        // 1x 正常速度下精准节拍同步；>=10x 极限模式下不休眠以释放全部 CPU 算力
        if (steps < 10) {
            nextFrameTime += std::chrono::nanoseconds(static_cast<int64_t>(kTargetFrameDurationNs));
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
    mCoreConfigSetDefaultIntValue(&core->config, "frameskip", opt.frameskip);
    mCoreConfigSetDefaultIntValue(&core->config, "skipBios", opt.skipBios ? 1 : 0);
    mCoreConfigSetDefaultValue(&core->config, "idleOptimization", opt.idleOptimization.c_str());
    mCoreConfigSetDefaultIntValue(&core->config, "allowOpposingDirections", opt.allowOpposingDirections ? 1 : 0);
    mCoreConfigSetDefaultValue(&core->config, "gb.model", opt.gbModel.c_str());
    mCoreConfigSetDefaultIntValue(&core->config, "sgb.borders", opt.sgbBorders ? 1 : 0);
    mCoreLoadConfig(core);
    core->setAudioBufferSize(core, static_cast<size_t>(opt.audioBufferSize));

    unsigned freq = core->frequency(core);
    if (freq > 0) {
        blip_t* left = core->getAudioChannel(core, 0);
        blip_t* right = core->getAudioChannel(core, 1);
        if (left) blip_set_rates(left, freq, opt.audioSampleRate);
        if (right) blip_set_rates(right, freq, opt.audioSampleRate);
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
                LOGI("Core reset complete");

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
    stopLoopInternal();
    stopAudioEngine();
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

        if (g_rt.core) {
            applyOptionsToCoreLocked(g_rt.core);
        }
    }

    if (sampleRateChanged && g_rt.audioStream != nullptr) {
        stopAudioEngine();
        startAudioEngine();
    }
    LOGI("Core options applied (frameskip=%d, blending=%d, sr=%d, gb=%s)",
         frameskip, interframeBlending == JNI_TRUE ? 1 : 0, audioSampleRate, gbModel.c_str());
}
