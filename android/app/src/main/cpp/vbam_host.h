#pragma once

#include <dlfcn.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace alphagba {

// Minimal libretro C ABI constants & structs for dynamic VBA-M execution.
enum VbamPixelFormat : unsigned {
    VBAM_PIX_0RGB1555 = 0,
    VBAM_PIX_XRGB8888 = 1,
    VBAM_PIX_RGB565 = 2,
};

enum VbamEnvCmd : unsigned {
    VBAM_ENV_SET_ROTATION = 1,
    VBAM_ENV_GET_OVERSCAN = 2,
    VBAM_ENV_GET_CAN_DUPE = 3,
    VBAM_ENV_SET_MESSAGE = 6,
    VBAM_ENV_SHUTDOWN = 7,
    VBAM_ENV_SET_PERFORMANCE_LEVEL = 8,
    VBAM_ENV_GET_SYSTEM_DIRECTORY = 9,
    VBAM_ENV_SET_PIXEL_FORMAT = 10,
    VBAM_ENV_SET_INPUT_DESCRIPTORS = 11,
    VBAM_ENV_SET_KEYBOARD_CALLBACK = 12,
    VBAM_ENV_SET_DISK_CONTROL_INTERFACE = 13,
    VBAM_ENV_SET_VARIABLES = 16,
    VBAM_ENV_GET_VARIABLE = 15,
    VBAM_ENV_GET_VARIABLE_UPDATE = 17,
    VBAM_ENV_SET_SUPPORT_NO_GAME = 18,
    VBAM_ENV_GET_LIBRETRO_PATH = 19,
    VBAM_ENV_SET_FRAME_TIME_CALLBACK = 21,
    VBAM_ENV_GET_RUMBLE_INTERFACE = 23,
    VBAM_ENV_GET_INPUT_DEVICE_CAPABILITIES = 24,
    VBAM_ENV_GET_LOG_INTERFACE = 27,
    VBAM_ENV_GET_SAVE_DIRECTORY = 31,
    VBAM_ENV_SET_SYSTEM_AV_INFO = 32,
    VBAM_ENV_SET_CONTROLLER_INFO = 35,
    VBAM_ENV_SET_MEMORY_MAPS = 36,
    VBAM_ENV_SET_GEOMETRY = 37,
    VBAM_ENV_GET_USERNAME = 38,
    VBAM_ENV_GET_LANGUAGE = 39,
    VBAM_ENV_GET_INPUT_BITMASKS = 51,
    VBAM_ENV_GET_CORE_OPTIONS_VERSION = 52,
    VBAM_ENV_SET_CORE_OPTIONS = 53,
    VBAM_ENV_SET_CORE_OPTIONS_INTL = 54,
    VBAM_ENV_SET_CORE_OPTIONS_DISPLAY = 55,
    VBAM_ENV_SET_SERIALIZATION_QUIRKS = 44,
    VBAM_ENV_SET_SUPPORT_ACHIEVEMENTS = 42,
    VBAM_ENV_GET_AUDIO_VIDEO_ENABLE = 47,
};

enum VbamLogLevel : int {
    VBAM_LOG_DEBUG = 0,
    VBAM_LOG_INFO = 1,
    VBAM_LOG_WARN = 2,
    VBAM_LOG_ERROR = 3,
};

enum VbamJoypadId : unsigned {
    VBAM_JOY_B = 0,
    VBAM_JOY_Y = 1,
    VBAM_JOY_SELECT = 2,
    VBAM_JOY_START = 3,
    VBAM_JOY_UP = 4,
    VBAM_JOY_DOWN = 5,
    VBAM_JOY_LEFT = 6,
    VBAM_JOY_RIGHT = 7,
    VBAM_JOY_A = 8,
    VBAM_JOY_X = 9,
    VBAM_JOY_L = 10,
    VBAM_JOY_R = 11,
    VBAM_JOY_MASK = 256,
};

constexpr unsigned kVbamDeviceJoypad = 1;
constexpr unsigned kVbamMemorySaveRam = 0;

struct VbamSystemInfo {
    const char* library_name;
    const char* library_version;
    const char* valid_extensions;
    bool need_fullpath;
    bool block_extract;
};

struct VbamGameGeometry {
    unsigned base_width;
    unsigned base_height;
    unsigned max_width;
    unsigned max_height;
    float aspect_ratio;
};

struct VbamSystemTiming {
    double fps;
    double sample_rate;
};

struct VbamSystemAvInfo {
    VbamGameGeometry geometry;
    VbamSystemTiming timing;
};

struct VbamGameInfo {
    const char* path;
    const void* data;
    size_t size;
    const char* meta;
};

struct VbamVariable {
    const char* key;
    const char* value;
};

struct VbamMessage {
    const char* msg;
    unsigned frames;
};

using VbamLogPrintfFn = void (*)(int level, const char* fmt, ...);
struct VbamLogCallback {
    VbamLogPrintfFn log;
};

using VbamVideoRefreshFn = void (*)(const void* data, unsigned width, unsigned height, size_t pitch);
using VbamAudioSampleFn = void (*)(int16_t left, int16_t right);
using VbamAudioSampleBatchFn = size_t (*)(const int16_t* data, size_t frames);
using VbamInputPollFn = void (*)(void);
using VbamInputStateFn = int16_t (*)(unsigned port, unsigned device, unsigned index, unsigned id);
using VbamEnvFn = bool (*)(unsigned cmd, void* data);

using VbamHostLogSink = void (*)(int level, const char* msg);

struct VbamDebugInfo {
    bool loaded = false;
    bool gameLoaded = false;
    bool isIsolatedCopy = false;
    int slotIndex = 0;
    std::string libPath;
    std::string coreName;
    std::string coreVersion;
    std::string validExtensions;
    bool needFullpath = false;
    unsigned pixelFormat = VBAM_PIX_XRGB8888;
    unsigned width = 240;
    unsigned height = 160;
    double fps = 59.7275;
    double sampleRate = 32768.0;
    uint64_t envCalls = 0;
    uint64_t unhandledEnvCalls = 0;
    uint64_t runCalls = 0;
    uint64_t videoFrames = 0;
    uint64_t audioFrames = 0;
    size_t sramBytes = 0;
    size_t serializeBytes = 0;
    bool hasLinkBridge = false;
    std::string lastError;
};

// Full libretro host for VBA-M (libvbam_libretro.so).
class VbamHost {
public:
    ~VbamHost() { unload(); }

    void setLogger(VbamHostLogSink sink) { logger_ = sink; }

    static const char* pixelFormatName(unsigned fmt) {
        switch (fmt) {
            case VBAM_PIX_0RGB1555: return "0RGB1555";
            case VBAM_PIX_XRGB8888: return "XRGB8888";
            case VBAM_PIX_RGB565: return "RGB565";
            default: return "UNKNOWN";
        }
    }

    // Loads libvbam_libretro.so. When isolateCopy=true (for slot 1 in dual mode),
    // copies the .so to copyDir/libvbam_libretro_slot1.so so Bionic loads a distinct
    // instance with separate global state.
    bool ensureLoaded(int slotIndex = 0,
                      bool isolateCopy = false,
                      const std::string& copyDir = "",
                      void* primaryHandle = nullptr) {
        slotIndex_ = (slotIndex == 1) ? 1 : 0;
        if (handle_) return true;
        if (probed_ && !isolateCopy) return false;
        probed_ = true;

        std::string resolvedPath;
        if (isolateCopy) {
            // Preferred: load pre-bundled libvbam_libretro_slot1.so directly from APK nativeLibraryDir
            // (avoids APK virtual-path copy failures and Android W^X restrictions).
            ::dlerror();
            void* h = ::dlopen("libvbam_libretro_slot1.so", RTLD_NOW | RTLD_LOCAL);
            if (h && (!primaryHandle || h != primaryHandle)) {
                handle_ = h;
                isIsolatedCopy_ = true;
                resolvedPath = "libvbam_libretro_slot1.so";
            } else {
                const char* preErr = ::dlerror();
                const std::string preMsg = preErr ? std::string(preErr) : "not bundled";
                if (copyDir.empty()) {
                    lastError_ = "libvbam_libretro_slot1.so unavailable (" + preMsg + ") and no copyDir";
                    emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
                    return false;
                }
                const std::string srcPath = findLoadedSourcePath(primaryHandle);
                if (srcPath.empty()) {
                    lastError_ = "libvbam_libretro_slot1.so unavailable (" + preMsg + ") and dladdr failed";
                    emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
                    return false;
                }
                const std::string dstPath = copyDir + "/libvbam_libretro_slot1.so";
                if (!copyFileIfNeeded(srcPath, dstPath)) {
                    lastError_ = "libvbam_libretro_slot1.so not bundled (" + preMsg + "); copy from " + srcPath + " failed (rebuild APK with updated build_vbam_android.sh)";
                    emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
                    return false;
                }
                ::dlerror();
                h = ::dlopen(dstPath.c_str(), RTLD_NOW | RTLD_LOCAL);
                if (!h) {
                    const char* err = ::dlerror();
                    lastError_ = std::string("dlopen isolated copy failed (") + dstPath + "): " +
                                 (err ? err : "unknown");
                    emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
                    return false;
                }
                if (primaryHandle && h == primaryHandle) {
                    lastError_ = "Android linker returned shared handle for isolated copy";
                    emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
                    handle_ = nullptr;
                    return false;
                }
                handle_ = h;
                isIsolatedCopy_ = true;
                resolvedPath = dstPath;
            }
        } else {
            static constexpr const char* kCandidates[] = {
                "libvbam_libretro.so",
                "libvbam_libretro_android.so",
                "vbam_libretro_android.so",
            };
            std::string lastDlErr;
            for (const char* name : kCandidates) {
                ::dlerror();
                void* h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
                if (h) {
                    handle_ = h;
                    resolvedPath = name;
                    break;
                }
                const char* e = ::dlerror();
                if (e) lastDlErr = e;
            }
            if (!handle_) {
                lastError_ = lastDlErr.empty() ? "libvbam_libretro.so not found in APK" : lastDlErr;
                return false;
            }
            isIsolatedCopy_ = false;
        }

        if (!bindSymbols()) {
            ::dlclose(handle_);
            handle_ = nullptr;
            return false;
        }

        Dl_info info{};
        if (init_ && ::dladdr(reinterpret_cast<void*>(init_), &info) && info.dli_fname) {
            libPath_ = info.dli_fname;
        } else {
            libPath_ = resolvedPath;
        }

        if (getSystemInfo_) {
            VbamSystemInfo si{};
            getSystemInfo_(&si);
            coreName_ = si.library_name ? si.library_name : "VBA-M";
            coreVersion_ = si.library_version ? si.library_version : "";
            validExtensions_ = si.valid_extensions ? si.valid_extensions : "";
            needFullpath_ = si.need_fullpath;
        }

        lastError_.clear();
        emitLog(VBAM_LOG_INFO,
                "[VBA-M slot=%d] Loaded core=%s ver=%s path=%s isolated=%d needFullpath=%d ext=%s",
                slotIndex_,
                coreName_.c_str(),
                coreVersion_.c_str(),
                libPath_.c_str(),
                isIsolatedCopy_ ? 1 : 0,
                needFullpath_ ? 1 : 0,
                validExtensions_.c_str());
        return true;
    }

    void* rawHandle() const { return handle_; }
    bool isLoaded() const { return handle_ != nullptr; }
    bool isGameLoaded() const { return gameLoaded_; }
    bool isIsolatedCopy() const { return isIsolatedCopy_; }
    const std::string& lastError() const { return lastError_; }
    const std::string& libPath() const { return libPath_; }
    unsigned width() const { return width_; }
    unsigned height() const { return height_; }
    double fps() const { return fps_; }
    double sampleRate() const { return sampleRate_; }
    unsigned pixelFormat() const { return pixelFormat_; }

    void attachCallbacks(VbamEnvFn envFn,
                         VbamVideoRefreshFn vidFn,
                         VbamAudioSampleFn audFn,
                         VbamAudioSampleBatchFn audBatchFn,
                         VbamInputPollFn inpPollFn,
                         VbamInputStateFn inpStateFn) {
        if (!handle_) return;
        setEnv_(envFn);
        setVideoRefresh_(vidFn);
        setAudioSample_(audFn);
        setAudioSampleBatch_(audBatchFn);
        setInputPoll_(inpPollFn);
        setInputState_(inpStateFn);
        if (!coreInitialized_) {
            init_();
            coreInitialized_ = true;
            emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] retro_init() complete", slotIndex_);
        }
        if (setControllerPortDevice_) {
            setControllerPortDevice_(0, kVbamDeviceJoypad);
        }
    }

    bool handleEnvironment(unsigned cmd, void* data) {
        ++envCalls_;
        switch (cmd) {
            case VBAM_ENV_GET_CAN_DUPE:
                if (data) *reinterpret_cast<bool*>(data) = true;
                return true;
            case VBAM_ENV_GET_OVERSCAN:
                if (data) *reinterpret_cast<bool*>(data) = false;
                return true;
            case VBAM_ENV_SET_PIXEL_FORMAT:
                if (data) {
                    const unsigned fmt = *reinterpret_cast<const unsigned*>(data);
                    if (fmt == VBAM_PIX_0RGB1555 || fmt == VBAM_PIX_XRGB8888 || fmt == VBAM_PIX_RGB565) {
                        pixelFormat_ = fmt;
                        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] pixelFormat=%s (%u)",
                                slotIndex_, pixelFormatName(fmt), fmt);
                        return true;
                    }
                    emitLog(VBAM_LOG_WARN, "[VBA-M slot=%d] Unsupported pixelFormat=%u", slotIndex_, fmt);
                }
                return false;
            case VBAM_ENV_GET_SYSTEM_DIRECTORY:
            case VBAM_ENV_GET_SAVE_DIRECTORY:
                if (data) *reinterpret_cast<const char**>(data) = saveDir_.c_str();
                return !saveDir_.empty();
            case VBAM_ENV_GET_LOG_INTERFACE:
                if (data && logPrintfHook_) {
                    reinterpret_cast<VbamLogCallback*>(data)->log = logPrintfHook_;
                    return true;
                }
                return false;
            case VBAM_ENV_GET_VARIABLE:
                if (data) {
                    auto* var = reinterpret_cast<VbamVariable*>(data);
                    if (var->key) {
                        var->value = nullptr;
                        emitLog(VBAM_LOG_DEBUG, "[VBA-M slot=%d] ENV_GET_VARIABLE key=%s", slotIndex_, var->key);
                    }
                }
                return false;
            case VBAM_ENV_GET_VARIABLE_UPDATE:
                if (data) *reinterpret_cast<bool*>(data) = false;
                return true;
            case VBAM_ENV_SET_VARIABLES:
            case VBAM_ENV_SET_INPUT_DESCRIPTORS:
            case VBAM_ENV_SET_CONTROLLER_INFO:
            case VBAM_ENV_SET_MEMORY_MAPS:
            case VBAM_ENV_SET_SUPPORT_NO_GAME:
            case VBAM_ENV_SET_PERFORMANCE_LEVEL:
            case VBAM_ENV_SET_SERIALIZATION_QUIRKS:
            case VBAM_ENV_SET_SUPPORT_ACHIEVEMENTS:
            case VBAM_ENV_SET_CORE_OPTIONS:
            case VBAM_ENV_SET_CORE_OPTIONS_INTL:
            case VBAM_ENV_SET_CORE_OPTIONS_DISPLAY:
                return true;
            case VBAM_ENV_SET_MESSAGE:
                if (data) {
                    const auto* m = reinterpret_cast<const VbamMessage*>(data);
                    if (m->msg) {
                        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d MSG] %s", slotIndex_, m->msg);
                    }
                }
                return true;
            case VBAM_ENV_GET_INPUT_BITMASKS:
                if (data) *reinterpret_cast<bool*>(data) = true;
                return true;
            case VBAM_ENV_GET_CORE_OPTIONS_VERSION:
                if (data) *reinterpret_cast<unsigned*>(data) = 0;
                return true;
            case VBAM_ENV_GET_INPUT_DEVICE_CAPABILITIES:
                if (data) *reinterpret_cast<uint64_t*>(data) = (1ULL << kVbamDeviceJoypad);
                return true;
            case VBAM_ENV_GET_AUDIO_VIDEO_ENABLE:
                if (data) *reinterpret_cast<int*>(data) = 3; // video | audio
                return true;
            case VBAM_ENV_SET_GEOMETRY:
                if (data) {
                    const auto* g = reinterpret_cast<const VbamGameGeometry*>(data);
                    if (g->base_width > 0 && g->base_height > 0) {
                        width_ = g->base_width;
                        height_ = g->base_height;
                        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] ENV_SET_GEOMETRY %ux%u (max %ux%u)",
                                slotIndex_, g->base_width, g->base_height, g->max_width, g->max_height);
                    }
                }
                return true;
            case VBAM_ENV_SET_SYSTEM_AV_INFO:
                if (data) {
                    const auto* av = reinterpret_cast<const VbamSystemAvInfo*>(data);
                    applyAvInfo(*av);
                }
                return true;
            case VBAM_ENV_GET_LIBRETRO_PATH:
                if (data) *reinterpret_cast<const char**>(data) = libPath_.c_str();
                return !libPath_.empty();
            default:
                ++unhandledEnvCalls_;
                if (unhandledEnvCalls_ <= 24) {
                    emitLog(VBAM_LOG_DEBUG, "[VBA-M slot=%d] Unhandled ENV cmd=%u (0x%X)", slotIndex_, cmd, cmd);
                }
                return false;
        }
    }

    void setLogPrintfHook(VbamLogPrintfFn fn) { logPrintfHook_ = fn; }

    bool loadGame(const std::string& romPath,
                  const std::string& saveDir,
                  const std::string& romBase,
                  unsigned& outW,
                  unsigned& outH) {
        if (!handle_ || !loadGame_) {
            lastError_ = "VBA-M library not loaded";
            return false;
        }
        unloadGame();
        saveDir_ = saveDir;
        romBase_ = romBase;
        romPath_ = romPath;
        romData_.clear();

        VbamGameInfo gi{};
        gi.path = romPath.c_str();

        if (!needFullpath_) {
            FILE* f = std::fopen(romPath.c_str(), "rb");
            if (!f) {
                lastError_ = "Failed to open ROM file: " + romPath;
                emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
                return false;
            }
            std::fseek(f, 0, SEEK_END);
            const long sz = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            if (sz <= 0) {
                std::fclose(f);
                lastError_ = "ROM file is empty: " + romPath;
                return false;
            }
            romData_.resize(static_cast<size_t>(sz));
            const size_t nread = std::fread(romData_.data(), 1, romData_.size(), f);
            std::fclose(f);
            if (nread != romData_.size()) {
                lastError_ = "Short read on ROM file: " + romPath;
                return false;
            }
            gi.data = romData_.data();
            gi.size = romData_.size();
        }

        const bool ok = loadGame_(&gi);
        if (!ok) {
            lastError_ = "retro_load_game returned false for " + romPath;
            emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] %s", slotIndex_, lastError_.c_str());
            return false;
        }

        gameLoaded_ = true;
        runCalls_ = 0;
        videoFrames_ = 0;
        audioFrames_ = 0;

        if (getSystemAvInfo_) {
            VbamSystemAvInfo av{};
            getSystemAvInfo_(&av);
            applyAvInfo(av);
        }
        outW = width_;
        outH = height_;

        loadBatterySave();

        const size_t serSz = serializeSize_ ? serializeSize_() : 0;
        const size_t sramSz = getMemorySize_ ? getMemorySize_(kVbamMemorySaveRam) : 0;
        emitLog(VBAM_LOG_INFO,
                "[VBA-M slot=%d] Game ready: rom=%s bytes=%zu %ux%u fps=%.4f sr=%.1f pix=%s sram=%zu ser=%zu",
                slotIndex_,
                romBase_.c_str(),
                romData_.size(),
                width_,
                height_,
                fps_,
                sampleRate_,
                pixelFormatName(pixelFormat_),
                sramSz,
                serSz);
        return true;
    }

    void unloadGame() {
        if (gameLoaded_) {
            saveBatterySave();
            if (unloadGame_) unloadGame_();
            gameLoaded_ = false;
            emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] Game unloaded", slotIndex_);
        }
        romData_.clear();
    }

    void reset() {
        if (gameLoaded_ && reset_) {
            reset_();
            emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] retro_reset()", slotIndex_);
        }
    }

    void runOneFrame(uint16_t keyMask) {
        currentKeyMask_ = keyMask;
        if (!gameLoaded_ || !run_) return;
        pendingAudio_.clear();
        run_();
        ++runCalls_;
    }

    void onVideoRefresh(const void* data, unsigned width, unsigned height, size_t pitch) {
        if (!data) return; // duplicate frame: keep previous frameRgba_
        if (width == 0 || height == 0) return;
        width_ = width;
        height_ = height;
        frameRgba_.resize(static_cast<size_t>(width) * height);

        for (unsigned y = 0; y < height; ++y) {
            uint32_t* dst = frameRgba_.data() + static_cast<size_t>(y) * width;
            if (pixelFormat_ == VBAM_PIX_XRGB8888) {
                const auto* src = reinterpret_cast<const uint32_t*>(
                    static_cast<const uint8_t*>(data) + y * pitch);
                for (unsigned x = 0; x < width; ++x) {
                    const uint32_t p = src[x];
                    const uint32_t r = (p >> 16) & 0xFFu;
                    const uint32_t g = (p >> 8) & 0xFFu;
                    const uint32_t b = p & 0xFFu;
                    // Android WINDOW_FORMAT_RGBA_8888 little-endian: bytes R,G,B,A
                    dst[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
                }
            } else if (pixelFormat_ == VBAM_PIX_RGB565) {
                const auto* src = reinterpret_cast<const uint16_t*>(
                    static_cast<const uint8_t*>(data) + y * pitch);
                for (unsigned x = 0; x < width; ++x) {
                    const uint16_t p = src[x];
                    const uint32_t r = (((p >> 11) & 0x1Fu) * 255u + 15u) / 31u;
                    const uint32_t g = (((p >> 5) & 0x3Fu) * 255u + 31u) / 63u;
                    const uint32_t b = ((p & 0x1Fu) * 255u + 15u) / 31u;
                    dst[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
                }
            } else {
                // 0RGB1555
                const auto* src = reinterpret_cast<const uint16_t*>(
                    static_cast<const uint8_t*>(data) + y * pitch);
                for (unsigned x = 0; x < width; ++x) {
                    const uint16_t p = src[x];
                    const uint32_t r = (((p >> 10) & 0x1Fu) * 255u + 15u) / 31u;
                    const uint32_t g = (((p >> 5) & 0x1Fu) * 255u + 15u) / 31u;
                    const uint32_t b = ((p & 0x1Fu) * 255u + 15u) / 31u;
                    dst[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
                }
            }
        }
        ++videoFrames_;
    }

    void onAudioSample(int16_t left, int16_t right) {
        pendingAudio_.push_back(left);
        pendingAudio_.push_back(right);
        ++audioFrames_;
    }

    size_t onAudioBatch(const int16_t* data, size_t frames) {
        if (!data || frames == 0) return 0;
        const size_t oldSize = pendingAudio_.size();
        pendingAudio_.resize(oldSize + frames * 2);
        std::memcpy(pendingAudio_.data() + oldSize, data, frames * 2 * sizeof(int16_t));
        audioFrames_ += frames;
        return frames;
    }

    int16_t queryInputState(unsigned port, unsigned device, unsigned index, unsigned id) const {
        if (port != 0 || device != kVbamDeviceJoypad || index != 0) return 0;
        // AlphaGBA keyMask matches GBA KEYINPUT bit positions:
        // A=0, B=1, Select=2, Start=3, Right=4, Left=5, Up=6, Down=7, R=8, L=9
        const uint16_t m = currentKeyMask_;
        if (id == VBAM_JOY_MASK) {
            int16_t bm = 0;
            if (m & (1u << 0)) bm |= static_cast<int16_t>(1u << VBAM_JOY_A);
            if (m & (1u << 1)) bm |= static_cast<int16_t>(1u << VBAM_JOY_B);
            if (m & (1u << 2)) bm |= static_cast<int16_t>(1u << VBAM_JOY_SELECT);
            if (m & (1u << 3)) bm |= static_cast<int16_t>(1u << VBAM_JOY_START);
            if (m & (1u << 4)) bm |= static_cast<int16_t>(1u << VBAM_JOY_RIGHT);
            if (m & (1u << 5)) bm |= static_cast<int16_t>(1u << VBAM_JOY_LEFT);
            if (m & (1u << 6)) bm |= static_cast<int16_t>(1u << VBAM_JOY_UP);
            if (m & (1u << 7)) bm |= static_cast<int16_t>(1u << VBAM_JOY_DOWN);
            if (m & (1u << 8)) bm |= static_cast<int16_t>(1u << VBAM_JOY_R);
            if (m & (1u << 9)) bm |= static_cast<int16_t>(1u << VBAM_JOY_L);
            return bm;
        }
        switch (id) {
            case VBAM_JOY_A: return (m & (1u << 0)) ? 1 : 0;
            case VBAM_JOY_B: return (m & (1u << 1)) ? 1 : 0;
            case VBAM_JOY_SELECT: return (m & (1u << 2)) ? 1 : 0;
            case VBAM_JOY_START: return (m & (1u << 3)) ? 1 : 0;
            case VBAM_JOY_RIGHT: return (m & (1u << 4)) ? 1 : 0;
            case VBAM_JOY_LEFT: return (m & (1u << 5)) ? 1 : 0;
            case VBAM_JOY_UP: return (m & (1u << 6)) ? 1 : 0;
            case VBAM_JOY_DOWN: return (m & (1u << 7)) ? 1 : 0;
            case VBAM_JOY_R: return (m & (1u << 8)) ? 1 : 0;
            case VBAM_JOY_L: return (m & (1u << 9)) ? 1 : 0;
            default: return 0;
        }
    }

    const std::vector<uint32_t>& frameRgba() const { return frameRgba_; }
    const std::vector<int16_t>& pendingAudio() const { return pendingAudio_; }

    bool saveStateToFile(const std::string& path) {
        if (!gameLoaded_ || !serializeSize_ || !serialize_) return false;
        const size_t sz = serializeSize_();
        if (sz == 0) return false;
        std::vector<uint8_t> buf(sz);
        if (!serialize_(buf.data(), sz)) {
            emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] retro_serialize failed (%zu bytes)", slotIndex_, sz);
            return false;
        }
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) {
            emitLog(VBAM_LOG_ERROR, "[VBA-M slot=%d] Failed opening save state for write: %s", slotIndex_, path.c_str());
            return false;
        }
        const size_t written = std::fwrite(buf.data(), 1, sz, f);
        std::fclose(f);
        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] Save state written: %s (%zu bytes)", slotIndex_, path.c_str(), written);
        return written == sz;
    }

    bool loadStateFromFile(const std::string& path) {
        if (!gameLoaded_ || !unserialize_) return false;
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            emitLog(VBAM_LOG_WARN, "[VBA-M slot=%d] Save state file not found: %s", slotIndex_, path.c_str());
            return false;
        }
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (sz <= 0) {
            std::fclose(f);
            return false;
        }
        std::vector<uint8_t> buf(static_cast<size_t>(sz));
        const size_t nread = std::fread(buf.data(), 1, buf.size(), f);
        std::fclose(f);
        if (nread != buf.size()) return false;
        const bool ok = unserialize_(buf.data(), buf.size());
        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] Save state loaded: %s (%zu bytes, ok=%d)",
                slotIndex_, path.c_str(), buf.size(), ok ? 1 : 0);
        return ok;
    }

    void saveBatterySave() {
        if (!gameLoaded_ || !getMemoryData_ || !getMemorySize_ || saveDir_.empty() || romBase_.empty()) return;
        const size_t sz = getMemorySize_(kVbamMemorySaveRam);
        void* data = getMemoryData_(kVbamMemorySaveRam);
        if (!data || sz == 0) return;
        const std::string path = saveDir_ + "/" + romBase_ + ".sav";
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) {
            emitLog(VBAM_LOG_WARN, "[VBA-M slot=%d] Failed saving SRAM to %s", slotIndex_, path.c_str());
            return;
        }
        const size_t written = std::fwrite(data, 1, sz, f);
        std::fclose(f);
        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] SRAM saved: %s (%zu/%zu bytes)", slotIndex_, path.c_str(), written, sz);
    }

    void loadBatterySave() {
        if (!gameLoaded_ || !getMemoryData_ || !getMemorySize_ || saveDir_.empty() || romBase_.empty()) return;
        const size_t sz = getMemorySize_(kVbamMemorySaveRam);
        void* data = getMemoryData_(kVbamMemorySaveRam);
        if (!data || sz == 0) return;
        const std::string path = saveDir_ + "/" + romBase_ + ".sav";
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return;
        const size_t nread = std::fread(data, 1, sz, f);
        std::fclose(f);
        emitLog(VBAM_LOG_INFO, "[VBA-M slot=%d] SRAM loaded: %s (%zu/%zu bytes)", slotIndex_, path.c_str(), nread, sz);
    }

    VbamDebugInfo getDebugInfo() const {
        VbamDebugInfo info;
        info.loaded = (handle_ != nullptr);
        info.gameLoaded = gameLoaded_;
        info.isIsolatedCopy = isIsolatedCopy_;
        info.slotIndex = slotIndex_;
        info.libPath = libPath_;
        info.coreName = coreName_;
        info.coreVersion = coreVersion_;
        info.validExtensions = validExtensions_;
        info.needFullpath = needFullpath_;
        info.pixelFormat = pixelFormat_;
        info.width = width_;
        info.height = height_;
        info.fps = fps_;
        info.sampleRate = sampleRate_;
        info.envCalls = envCalls_;
        info.unhandledEnvCalls = unhandledEnvCalls_;
        info.runCalls = runCalls_;
        info.videoFrames = videoFrames_;
        info.audioFrames = audioFrames_;
        info.sramBytes = (gameLoaded_ && getMemorySize_) ? getMemorySize_(kVbamMemorySaveRam) : 0;
        info.serializeBytes = (gameLoaded_ && serializeSize_) ? serializeSize_() : 0;
        info.hasLinkBridge = hasLinkBridge();
        info.lastError = lastError_;
        return info;
    }

    void unload() {
        unloadGame();
        if (handle_) {
            if (coreInitialized_ && deinit_) {
                deinit_();
                coreInitialized_ = false;
            }
            ::dlclose(handle_);
            handle_ = nullptr;
        }
        resetSymbols();
        probed_ = false;
    }

    void (*init_)(void) = nullptr;
    void (*deinit_)(void) = nullptr;
    void (*reset_)(void) = nullptr;
    void (*run_)(void) = nullptr;
    void (*getSystemInfo_)(VbamSystemInfo*) = nullptr;
    void (*getSystemAvInfo_)(VbamSystemAvInfo*) = nullptr;
    bool (*loadGame_)(const VbamGameInfo*) = nullptr;
    void (*unloadGame_)(void) = nullptr;
    void (*setEnv_)(VbamEnvFn) = nullptr;
    void (*setVideoRefresh_)(VbamVideoRefreshFn) = nullptr;
    void (*setAudioSample_)(VbamAudioSampleFn) = nullptr;
    void (*setAudioSampleBatch_)(VbamAudioSampleBatchFn) = nullptr;
    void (*setInputPoll_)(VbamInputPollFn) = nullptr;
    void (*setInputState_)(VbamInputStateFn) = nullptr;
    size_t (*serializeSize_)(void) = nullptr;
    bool (*serialize_)(void*, size_t) = nullptr;
    bool (*unserialize_)(const void*, size_t) = nullptr;
    void* (*getMemoryData_)(unsigned) = nullptr;
    size_t (*getMemorySize_)(unsigned) = nullptr;
    void (*setControllerPortDevice_)(unsigned, unsigned) = nullptr;
    using LinkWriteFn = void (*)(int slotId, uint16_t value);
    using LinkUpdateFn = void (*)(int slotId, int ticks);
    using IpcLogFn = void (*)(int slotId, uint32_t numXfer, uint16_t p1, uint16_t p2, uint16_t siocnt, uint16_t rcnt, int irq);
    void (*linkAttachIpc_)(int slotId, void* sharedPtr, IpcLogFn logFn) = nullptr;
    void (*linkDetachIpc_)(void) = nullptr;
    void (*linkSetCallbacks_)(int, LinkWriteFn, LinkWriteFn, LinkUpdateFn) = nullptr;
    void (*linkSetConnected_)(int) = nullptr;
    void (*linkGetRegs_)(uint16_t*) = nullptr;
    void (*linkSetMulti_)(uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, int) = nullptr;
    void (*linkSetSiocnt_)(uint16_t) = nullptr;
    uint16_t (*linkReadIo_)(uint16_t) = nullptr;
    void (*linkWriteIo_)(uint16_t, uint16_t) = nullptr;

    bool hasIpcBridge() const {
        return linkAttachIpc_ && linkDetachIpc_ && linkGetRegs_;
    }

    bool hasLinkBridge() const {
        return hasIpcBridge() || (linkSetCallbacks_ && linkSetConnected_ && linkGetRegs_ && linkSetMulti_ && linkSetSiocnt_);
    }

private:
    void applyAvInfo(const VbamSystemAvInfo& av) {
        if (av.geometry.base_width > 0) width_ = av.geometry.base_width;
        if (av.geometry.base_height > 0) height_ = av.geometry.base_height;
        if (av.timing.fps > 1.0 && av.timing.fps < 240.0) fps_ = av.timing.fps;
        if (av.timing.sample_rate > 1000.0 && av.timing.sample_rate < 192000.0) {
            sampleRate_ = av.timing.sample_rate;
        }
        emitLog(VBAM_LOG_INFO,
                "[VBA-M slot=%d] AV info: %ux%u (max %ux%u) aspect=%.3f fps=%.4f sampleRate=%.1f",
                slotIndex_,
                av.geometry.base_width, av.geometry.base_height,
                av.geometry.max_width, av.geometry.max_height,
                av.geometry.aspect_ratio,
                av.timing.fps,
                av.timing.sample_rate);
    }

    static std::string findLoadedSourcePath(void* primaryHandle) {
        if (!primaryHandle) return "";
        void* sym = ::dlsym(primaryHandle, "retro_init");
        if (!sym) return "";
        Dl_info info{};
        if (::dladdr(sym, &info) && info.dli_fname) {
            return std::string(info.dli_fname);
        }
        return "";
    }

    static bool copyFileIfNeeded(const std::string& src, const std::string& dst) {
        struct stat stSrc{};
        if (::stat(src.c_str(), &stSrc) != 0 || stSrc.st_size <= 0) return false;
        struct stat stDst{};
        if (::stat(dst.c_str(), &stDst) == 0 && stDst.st_size == stSrc.st_size) {
            return true;
        }
        FILE* in = std::fopen(src.c_str(), "rb");
        if (!in) return false;
        FILE* out = std::fopen(dst.c_str(), "wb");
        if (!out) {
            std::fclose(in);
            return false;
        }
        std::vector<uint8_t> buf(65536);
        size_t n = 0;
        bool ok = true;
        while ((n = std::fread(buf.data(), 1, buf.size(), in)) > 0) {
            if (std::fwrite(buf.data(), 1, n, out) != n) {
                ok = false;
                break;
            }
        }
        std::fclose(in);
        std::fclose(out);
        if (ok) {
            ::chmod(dst.c_str(), 0700);
        }
        return ok;
    }

    void emitLog(int level, const char* fmt, ...) const {
        if (!logger_) return;
        char buf[1024];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);
        logger_(level, buf);
    }

    template <typename T>
    bool loadSym(const char* name, T& out) {
        void* sym = ::dlsym(handle_, name);
        if (!sym) {
            lastError_ = std::string("Missing libretro symbol: ") + name;
            return false;
        }
        out = reinterpret_cast<T>(sym);
        return true;
    }

    template <typename T>
    void loadOptSym(const char* name, T& out) {
        void* sym = ::dlsym(handle_, name);
        out = sym ? reinterpret_cast<T>(sym) : nullptr;
    }

    bool bindSymbols() {
        const bool ok =
            loadSym("retro_init", init_) &&
            loadSym("retro_deinit", deinit_) &&
            loadSym("retro_reset", reset_) &&
            loadSym("retro_run", run_) &&
            loadSym("retro_get_system_info", getSystemInfo_) &&
            loadSym("retro_load_game", loadGame_) &&
            loadSym("retro_unload_game", unloadGame_) &&
            loadSym("retro_set_environment", setEnv_) &&
            loadSym("retro_set_video_refresh", setVideoRefresh_) &&
            loadSym("retro_set_audio_sample", setAudioSample_) &&
            loadSym("retro_set_audio_sample_batch", setAudioSampleBatch_) &&
            loadSym("retro_set_input_poll", setInputPoll_) &&
            loadSym("retro_set_input_state", setInputState_) &&
            loadSym("retro_serialize_size", serializeSize_) &&
            loadSym("retro_serialize", serialize_) &&
            loadSym("retro_unserialize", unserialize_);
        loadOptSym("retro_get_system_av_info", getSystemAvInfo_);
        loadOptSym("retro_get_memory_data", getMemoryData_);
        loadOptSym("retro_get_memory_size", getMemorySize_);
        loadOptSym("retro_set_controller_port_device", setControllerPortDevice_);
        loadOptSym("vbam_link_attach_ipc", linkAttachIpc_);
        loadOptSym("vbam_link_detach_ipc", linkDetachIpc_);
        loadOptSym("vbam_link_set_callbacks", linkSetCallbacks_);
        loadOptSym("vbam_link_set_connected", linkSetConnected_);
        loadOptSym("vbam_link_get_regs", linkGetRegs_);
        loadOptSym("vbam_link_set_multi", linkSetMulti_);
        loadOptSym("vbam_link_set_siocnt", linkSetSiocnt_);
        loadOptSym("vbam_link_read_io", linkReadIo_);
        loadOptSym("vbam_link_write_io", linkWriteIo_);
        return ok;
    }

    void resetSymbols() {
        init_ = nullptr;
        deinit_ = nullptr;
        reset_ = nullptr;
        run_ = nullptr;
        getSystemInfo_ = nullptr;
        getSystemAvInfo_ = nullptr;
        loadGame_ = nullptr;
        unloadGame_ = nullptr;
        setEnv_ = nullptr;
        setVideoRefresh_ = nullptr;
        setAudioSample_ = nullptr;
        setAudioSampleBatch_ = nullptr;
        setInputPoll_ = nullptr;
        setInputState_ = nullptr;
        serializeSize_ = nullptr;
        serialize_ = nullptr;
        unserialize_ = nullptr;
        getMemoryData_ = nullptr;
        getMemorySize_ = nullptr;
        setControllerPortDevice_ = nullptr;
        linkAttachIpc_ = nullptr;
        linkDetachIpc_ = nullptr;
        linkSetCallbacks_ = nullptr;
        linkSetConnected_ = nullptr;
        linkGetRegs_ = nullptr;
        linkSetMulti_ = nullptr;
        linkSetSiocnt_ = nullptr;
        linkReadIo_ = nullptr;
        linkWriteIo_ = nullptr;
    }

    void* handle_ = nullptr;
    bool probed_ = false;
    bool coreInitialized_ = false;
    bool gameLoaded_ = false;
    bool isIsolatedCopy_ = false;
    int slotIndex_ = 0;

    std::string libPath_;
    std::string coreName_;
    std::string coreVersion_;
    std::string validExtensions_;
    bool needFullpath_ = false;
    std::string saveDir_;
    std::string romBase_;
    std::string romPath_;
    std::string lastError_;

    unsigned pixelFormat_ = VBAM_PIX_XRGB8888;
    unsigned width_ = 240;
    unsigned height_ = 160;
    double fps_ = 59.7275;
    double sampleRate_ = 32768.0;

    uint64_t envCalls_ = 0;
    uint64_t unhandledEnvCalls_ = 0;
    uint64_t runCalls_ = 0;
    uint64_t videoFrames_ = 0;
    uint64_t audioFrames_ = 0;

    uint16_t currentKeyMask_ = 0;
    std::vector<uint8_t> romData_;
    std::vector<uint32_t> frameRgba_;
    std::vector<int16_t> pendingAudio_;

    VbamHostLogSink logger_ = nullptr;
    VbamLogPrintfFn logPrintfHook_ = nullptr;
};

} // namespace alphagba
