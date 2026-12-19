#pragma once

#include <dlfcn.h>
#include <cstdint>
#include <string>

namespace alphagba {

// Minimal libretro C ABI declarations for dynamic VBA-M loading (libvbam_libretro.so).
struct VbamSystemInfo {
    const char* library_name;
    const char* library_version;
    const char* valid_extensions;
    bool need_fullpath;
    bool block_extract;
};

struct VbamGameInfo {
    const char* path;
    const void* data;
    size_t size;
    const char* meta;
};

using VbamVideoRefreshFn = void (*)(const void* data, unsigned width, unsigned height, size_t pitch);
using VbamAudioSampleFn = void (*)(int16_t left, int16_t right);
using VbamAudioSampleBatchFn = size_t (*)(const int16_t* data, size_t frames);
using VbamInputPollFn = void (*)(void);
using VbamInputStateFn = int16_t (*)(unsigned port, unsigned device, unsigned index, unsigned id);
using VbamEnvFn = bool (*)(unsigned cmd, void* data);

// Dynamically loads libvbam_libretro.so when bundled in jniLibs.
// Safe to call when the library is absent: returns false with a descriptive error.
class VbamHost {
public:
    ~VbamHost() { unload(); }

    bool ensureLoaded() {
        if (handle_) return true;
        if (probed_) return false;
        probed_ = true;

        static constexpr const char* kCandidates[] = {
            "libvbam_libretro.so",
            "libvbam_libretro_android.so",
            "vbam_libretro_android.so",
        };
        for (const char* name : kCandidates) {
            void* h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (h) {
                handle_ = h;
                if (!bindSymbols()) {
                    ::dlclose(handle_);
                    handle_ = nullptr;
                    return false;
                }
                lastError_.clear();
                return true;
            }
        }
        const char* err = ::dlerror();
        lastError_ = err ? std::string(err) : "libvbam_libretro.so not found in APK";
        return false;
    }

    bool isLoaded() const { return handle_ != nullptr; }
    const std::string& lastError() const { return lastError_; }

    void unload() {
        if (handle_) {
            if (deinit_) deinit_();
            ::dlclose(handle_);
            handle_ = nullptr;
        }
        resetSymbols();
    }

    void (*init_)(void) = nullptr;
    void (*deinit_)(void) = nullptr;
    void (*reset_)(void) = nullptr;
    void (*run_)(void) = nullptr;
    void (*getSystemInfo_)(VbamSystemInfo*) = nullptr;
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

private:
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

    bool bindSymbols() {
        return loadSym("retro_init", init_) &&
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
    }

    void resetSymbols() {
        init_ = nullptr;
        deinit_ = nullptr;
        reset_ = nullptr;
        run_ = nullptr;
        getSystemInfo_ = nullptr;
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
    }

    void* handle_ = nullptr;
    bool probed_ = false;
    std::string lastError_;
};

} // namespace alphagba
