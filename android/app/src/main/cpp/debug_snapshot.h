#pragma once
// Extracted from alphagba_core.cpp (debug link/runtime JSON snapshot builder).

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
