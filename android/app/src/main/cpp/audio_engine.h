#pragma once
// Extracted from alphagba_core.cpp (OpenSL ES audio engine & mGBA audio pump).
// Included inside the anonymous namespace of alphagba_core.cpp.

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
