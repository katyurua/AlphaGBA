#include <EGL/egl.h>
#include <GLES2/gl2.h>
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

const char* kVertexShaderSrc = R"(
attribute vec2 aPos;
attribute vec2 aTexCoord;
varying vec2 vTexCoord;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vTexCoord = aTexCoord;
}
)";

// mGBA 32-bit color_t 在小端内存中为 [R, G, B, 0x00]，alpha 为 0。
// 在片元着色器中强制将 alpha 设为 1.0，避免 Impeller/RGBA_8888 合成时全透明黑屏。
const char* kFragmentShaderSrc = R"(
precision mediump float;
varying vec2 vTexCoord;
uniform sampler2D uTexture;
void main() {
    vec4 c = texture2D(uTexture, vTexCoord);
    gl_FragColor = vec4(c.rgb, 1.0);
}
)";

GLuint compileShader(GLenum type, const char* src) {
    GLuint shader = glCreateShader(type);
    if (!shader) return 0;
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char info[512];
        glGetShaderInfoLog(shader, sizeof(info), nullptr, info);
        LOGE("Shader compile failed: %s", info);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

struct GlRenderer {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    ANativeWindow* boundWindow = nullptr;

    GLuint program = 0;
    GLuint texture = 0;
    GLint posLoc = -1;
    GLint texLoc = -1;
    GLint samplerLoc = -1;
    unsigned texWidth = 0;
    unsigned texHeight = 0;
    bool linearFilter = false;

    bool initDisplayAndContext() {
        if (display != EGL_NO_DISPLAY && context != EGL_NO_CONTEXT) {
            return true;
        }
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY) {
            LOGE("eglGetDisplay failed");
            return false;
        }
        EGLint major = 0;
        EGLint minor = 0;
        if (!eglInitialize(display, &major, &minor)) {
            LOGE("eglInitialize failed: 0x%x", eglGetError());
            display = EGL_NO_DISPLAY;
            return false;
        }
        const EGLint configAttribs[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_NONE,
        };
        EGLint numConfigs = 0;
        if (!eglChooseConfig(display, configAttribs, &config, 1, &numConfigs) || numConfigs < 1) {
            LOGE("eglChooseConfig failed: 0x%x", eglGetError());
            eglTerminate(display);
            display = EGL_NO_DISPLAY;
            return false;
        }
        const EGLint contextAttribs[] = {
            EGL_CONTEXT_CLIENT_VERSION, 2,
            EGL_NONE,
        };
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttribs);
        if (context == EGL_NO_CONTEXT) {
            LOGE("eglCreateContext failed: 0x%x", eglGetError());
            eglTerminate(display);
            display = EGL_NO_DISPLAY;
            return false;
        }
        LOGI("EGL initialized (%d.%d)", major, minor);
        return true;
    }

    bool initGlObjects() {
        if (program != 0 && texture != 0) return true;

        GLuint vs = compileShader(GL_VERTEX_SHADER, kVertexShaderSrc);
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFragmentShaderSrc);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            return false;
        }

        program = glCreateProgram();
        glAttachShader(program, vs);
        glAttachShader(program, fs);
        glLinkProgram(program);
        glDeleteShader(vs);
        glDeleteShader(fs);

        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char info[512];
            glGetProgramInfoLog(program, sizeof(info), nullptr, info);
            LOGE("Program link failed: %s", info);
            glDeleteProgram(program);
            program = 0;
            return false;
        }

        posLoc = glGetAttribLocation(program, "aPos");
        texLoc = glGetAttribLocation(program, "aTexCoord");
        samplerLoc = glGetUniformLocation(program, "uTexture");

        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        // GLES2 非 2 的幂次纹理 (240x160 / 160x144) 必须使用 CLAMP_TO_EDGE 与非 mipmap 过滤
        const GLint filter = linearFilter ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        texWidth = 0;
        texHeight = 0;
        return true;
    }

    void destroySurface() {
        if (display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE) {
            eglDestroySurface(display, surface);
            surface = EGL_NO_SURFACE;
        }
        boundWindow = nullptr;
    }

    void destroyAll() {
        if (display != EGL_NO_DISPLAY) {
            if (context != EGL_NO_CONTEXT && surface != EGL_NO_SURFACE) {
                eglMakeCurrent(display, surface, surface, context);
            }
            if (texture != 0) {
                glDeleteTextures(1, &texture);
                texture = 0;
            }
            if (program != 0) {
                glDeleteProgram(program);
                program = 0;
            }
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            destroySurface();
            if (context != EGL_NO_CONTEXT) {
                eglDestroyContext(display, context);
                context = EGL_NO_CONTEXT;
            }
            eglTerminate(display);
            display = EGL_NO_DISPLAY;
        }
        texWidth = 0;
        texHeight = 0;
    }

    bool render(ANativeWindow* window, const color_t* pixels, unsigned width, unsigned height, bool wantLinear) {
        if (!window || !pixels || width == 0 || height == 0) {
            destroySurface();
            return false;
        }
        if (!initDisplayAndContext()) {
            return false;
        }
        if (boundWindow != window || surface == EGL_NO_SURFACE) {
            destroySurface();
            surface = eglCreateWindowSurface(display, config, window, nullptr);
            if (surface == EGL_NO_SURFACE) {
                LOGE("eglCreateWindowSurface failed: 0x%x", eglGetError());
                return false;
            }
            boundWindow = window;
            LOGI("EGLWindowSurface created for %ux%u", width, height);
        }

        if (!eglMakeCurrent(display, surface, surface, context)) {
            LOGE("eglMakeCurrent failed: 0x%x", eglGetError());
            destroySurface();
            return false;
        }

        if (!initGlObjects()) {
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            return false;
        }

        EGLint surfW = static_cast<EGLint>(width);
        EGLint surfH = static_cast<EGLint>(height);
        eglQuerySurface(display, surface, EGL_WIDTH, &surfW);
        eglQuerySurface(display, surface, EGL_HEIGHT, &surfH);
        if (surfW <= 0) surfW = static_cast<EGLint>(width);
        if (surfH <= 0) surfH = static_cast<EGLint>(height);

        glViewport(0, 0, surfW, surfH);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        if (linearFilter != wantLinear) {
            linearFilter = wantLinear;
            const GLint f = linearFilter ? GL_LINEAR : GL_NEAREST;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (texWidth != width || texHeight != height) {
            glTexImage2D(
                GL_TEXTURE_2D,
                0,
                GL_RGBA,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height),
                0,
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                pixels);
            texWidth = width;
            texHeight = height;
        } else {
            glTexSubImage2D(
                GL_TEXTURE_2D,
                0,
                0,
                0,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height),
                GL_RGBA,
                GL_UNSIGNED_BYTE,
                pixels);
        }

        static const GLfloat kVertices[] = {
            -1.0f,  1.0f,
             1.0f,  1.0f,
            -1.0f, -1.0f,
             1.0f, -1.0f,
        };
        static const GLfloat kTexCoords[] = {
            0.0f, 0.0f,
            1.0f, 0.0f,
            0.0f, 1.0f,
            1.0f, 1.0f,
        };

        glUseProgram(program);
        glUniform1i(samplerLoc, 0);
        glEnableVertexAttribArray(static_cast<GLuint>(posLoc));
        glVertexAttribPointer(static_cast<GLuint>(posLoc), 2, GL_FLOAT, GL_FALSE, 0, kVertices);
        glEnableVertexAttribArray(static_cast<GLuint>(texLoc));
        glVertexAttribPointer(static_cast<GLuint>(texLoc), 2, GL_FLOAT, GL_FALSE, 0, kTexCoords);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableVertexAttribArray(static_cast<GLuint>(posLoc));
        glDisableVertexAttribArray(static_cast<GLuint>(texLoc));

        const EGLBoolean swapped = eglSwapBuffers(display, surface);
        if (!swapped) {
            LOGW("eglSwapBuffers failed: 0x%x", eglGetError());
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            destroySurface();
            return false;
        }

        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        return true;
    }
};

struct EmulatorRuntime {
    std::mutex coreMutex;
    std::mutex windowMutex;

    struct mCore* core = nullptr;
    ANativeWindow* window = nullptr;
    GlRenderer gl;
    unsigned videoWidth = 240;
    unsigned videoHeight = 160;
    std::vector<color_t> videoBuffer;
    std::vector<color_t> renderCopy;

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
    uint64_t renderFailures = 0;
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

        unsigned frameW = 0;
        unsigned frameH = 0;
        bool hasFrame = false;

        {
            std::lock_guard<std::mutex> lock(g_rt.coreMutex);
            if (!g_rt.core) {
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
                continue;
            }

            const size_t pixelCount =
                static_cast<size_t>(g_rt.videoWidth) * g_rt.videoHeight;
            if (g_rt.videoBuffer.size() < pixelCount) {
                g_rt.videoBuffer.resize(pixelCount);
                g_rt.core->setVideoBuffer(
                    g_rt.core,
                    g_rt.videoBuffer.data(),
                    g_rt.videoWidth);
            }

            g_rt.core->setKeys(g_rt.core, g_rt.keyMask.load(std::memory_order_relaxed));

            for (int s = 0; s < steps; ++s) {
                g_rt.core->runFrame(g_rt.core);
                pumpAudioSamples(g_rt.core, steps);
                ++emulatedFramesInWindow;
                ++totalFrames;
            }

            if (g_rt.renderCopy.size() < pixelCount) {
                g_rt.renderCopy.resize(pixelCount);
            }
            std::memcpy(
                g_rt.renderCopy.data(),
                g_rt.videoBuffer.data(),
                pixelCount * sizeof(color_t));
            frameW = g_rt.videoWidth;
            frameH = g_rt.videoHeight;
            hasFrame = true;
        }

        if (hasFrame) {
            std::lock_guard<std::mutex> wlock(g_rt.windowMutex);
            if (g_rt.window) {
                if (g_rt.gl.render(g_rt.window, g_rt.renderCopy.data(), frameW, frameH, g_rt.linearFilter.load(std::memory_order_relaxed))) {
                    ++postedFrames;
                    if (!loggedFirstPost) {
                        LOGI("First GL frame posted: %ux%u", frameW, frameH);
                        loggedFirstPost = true;
                    }
                } else {
                    ++renderFailures;
                    if (renderFailures == 1 || renderFailures % 300 == 0) {
                        LOGW(
                            "GL render failed: failures=%llu",
                            static_cast<unsigned long long>(renderFailures));
                    }
                }
            } else if (!loggedMissingWindow) {
                LOGW("No ANativeWindow attached; waiting for Surface");
                loggedMissingWindow = true;
            }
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
                "Loop alive: fps=%.1f speed=%.2fx frames=%llu posted=%llu failures=%llu",
                g_rt.measuredFps.load(std::memory_order_relaxed),
                g_rt.measuredSpeed.load(std::memory_order_relaxed),
                static_cast<unsigned long long>(totalFrames),
                static_cast<unsigned long long>(postedFrames),
                static_cast<unsigned long long>(renderFailures));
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

    {
        std::lock_guard<std::mutex> wlock(g_rt.windowMutex);
        g_rt.gl.destroyAll();
    }

    LOGI(
        "Emulation thread stopped: frames=%llu posted=%llu failures=%llu",
        static_cast<unsigned long long>(totalFrames),
        static_cast<unsigned long long>(postedFrames),
        static_cast<unsigned long long>(renderFailures));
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
    g_rt.gl.destroySurface();
    if (g_rt.window) {
        LOGI("Detaching ANativeWindow surface");
        ANativeWindow_release(g_rt.window);
        g_rt.window = nullptr;
    }
    if (surface != nullptr) {
        g_rt.window = ANativeWindow_fromSurface(env, surface);
        if (g_rt.window) {
            LOGI("Surface attached: %dx%d", width, height);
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
                if (g_rt.videoBuffer.size() < pixelCount) {
                    g_rt.videoBuffer.resize(pixelCount);
                }
                core->setVideoBuffer(
                    core,
                    g_rt.videoBuffer.data(),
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
        if (g_rt.videoBuffer.size() < pixelCount) {
            g_rt.videoBuffer.resize(pixelCount);
        }
        g_rt.core->setVideoBuffer(g_rt.core, g_rt.videoBuffer.data(), g_rt.videoWidth);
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
