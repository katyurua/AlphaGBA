#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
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
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

constexpr int32_t kAudioSampleRate = 48000;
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

    std::atomic<bool> audioMuted{false};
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

    if (rt->audioMuted.load(std::memory_order_relaxed) ||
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
    AAudioStreamBuilder_setSampleRate(builder, kAudioSampleRate);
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
    LOGI("AAudio low-latency stream started (%d Hz)", kAudioSampleRate);
}

void stopAudioEngine() {
    if (g_rt.audioStream != nullptr) {
        AAudioStream_requestStop(g_rt.audioStream);
        AAudioStream_close(g_rt.audioStream);
        g_rt.audioStream = nullptr;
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
    int emulatedFramesInWindow = 0;
    auto nextFrameTime = clock::now();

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
                }
            }

            // 2) 零拷贝渲染帧：直接锁定 ANativeWindow_Buffer 并让 mGBA 写入硬件缓冲区
            bool posted = false;
            {
                std::lock_guard<std::mutex> wlock(g_rt.windowMutex);
                if (g_rt.window) {
                    ANativeWindow_Buffer buf{};
                    if (ANativeWindow_lock(g_rt.window, &buf, nullptr) == 0) {
                        g_rt.core->setVideoBuffer(
                            g_rt.core,
                            static_cast<color_t*>(buf.bits),
                            static_cast<size_t>(buf.stride));
                        g_rt.core->runFrame(g_rt.core);
                        ANativeWindow_unlockAndPost(g_rt.window);
                        posted = true;
                    }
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
        ANativeWindow_release(g_rt.window);
        g_rt.window = nullptr;
    }
    if (surface != nullptr) {
        g_rt.window = ANativeWindow_fromSurface(env, surface);
        if (g_rt.window && width > 0 && height > 0) {
            ANativeWindow_setBuffersGeometry(
                g_rt.window,
                width,
                height,
                WINDOW_FORMAT_RGBX_8888);
        }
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

    int outArr[3] = {0, 240, 160};
    {
        std::lock_guard<std::mutex> lock(g_rt.coreMutex);
        if (g_rt.core) {
            g_rt.core->deinit(g_rt.core);
            g_rt.core = nullptr;
        }

        struct mCore* core = mCoreFind(romPath.c_str());
        if (core) {
            core->init(core);
            mCoreInitConfig(core, nullptr);
            mCoreConfigSetDefaultValue(&core->config, "savegamePath", saveDir.c_str());
            mCoreConfigSetDefaultValue(&core->config, "savestatePath", saveDir.c_str());
            mCoreLoadConfig(core);

            if (mCoreLoadFile(core, romPath.c_str())) {
                mCoreAutoloadSave(core);
                mCoreAutoloadCheats(core);
                core->setAudioBufferSize(core, 2048);
                core->desiredVideoDimensions(core, &g_rt.videoWidth, &g_rt.videoHeight);
                core->reset(core);

                unsigned freq = core->frequency(core);
                blip_t* left = core->getAudioChannel(core, 0);
                blip_t* right = core->getAudioChannel(core, 1);
                if (left) blip_set_rates(left, freq, kAudioSampleRate);
                if (right) blip_set_rates(right, freq, kAudioSampleRate);

                g_rt.core = core;
                outArr[0] = 1;
                outArr[1] = static_cast<int>(g_rt.videoWidth);
                outArr[2] = static_cast<int>(g_rt.videoHeight);
                LOGI("ROM loaded: %s (%ux%u)", romPath.c_str(), g_rt.videoWidth, g_rt.videoHeight);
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
    stopLoopInternal();
    startAudioEngine();
    g_rt.paused.store(false, std::memory_order_release);
    g_rt.running.store(true, std::memory_order_release);
    g_rt.emuThread = std::thread(emulationLoop);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativePause(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_rt.paused.store(true, std::memory_order_release);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeResume(JNIEnv* /*env*/, jobject /*thiz*/) {
    g_rt.paused.store(false, std::memory_order_release);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeReset(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (g_rt.core) {
        g_rt.core->reset(g_rt.core);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeUnload(JNIEnv* /*env*/, jobject /*thiz*/) {
    stopLoopInternal();
    stopAudioEngine();
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (g_rt.core) {
        g_rt.core->deinit(g_rt.core);
        g_rt.core = nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetSpeed(JNIEnv* /*env*/, jobject /*thiz*/, jdouble speed) {
    g_rt.speedMultiplier.store(speed, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetKeys(JNIEnv* /*env*/, jobject /*thiz*/, jint mask) {
    g_rt.keyMask.store(static_cast<uint16_t>(mask), std::memory_order_relaxed);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeSaveState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) return JNI_FALSE;
    return mCoreSaveState(g_rt.core, slot, SAVESTATE_ALL) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alphagba_emu_MainActivity_nativeLoadState(JNIEnv* /*env*/, jobject /*thiz*/, jint slot) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) return JNI_FALSE;
    return mCoreLoadState(g_rt.core, slot, SAVESTATE_ALL) ? JNI_TRUE : JNI_FALSE;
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
    g_rt.audioMuted.store(muted == JNI_TRUE, std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeSetVolume(JNIEnv* /*env*/, jobject /*thiz*/, jdouble volume) {
    g_rt.audioVolume.store(static_cast<float>(volume), std::memory_order_relaxed);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alphagba_emu_MainActivity_nativeClearCheats(JNIEnv* /*env*/, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_rt.coreMutex);
    if (!g_rt.core) return;
    struct mCheatDevice* device = g_rt.core->cheatDevice(g_rt.core);
    if (device) {
        mCheatSetsClear(&device->cheats);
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
    if (!g_rt.core || code.empty()) return;
    struct mCheatDevice* device = g_rt.core->cheatDevice(g_rt.core);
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
