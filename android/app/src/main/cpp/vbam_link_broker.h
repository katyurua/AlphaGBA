#pragma once
// Extracted from alphagba_core.cpp (VBA-M dual-instance link broker & IPC bridge).
// Included inside the anonymous namespace of alphagba_core.cpp.

struct VbamIpcShared {
    std::mutex mutex;
    std::condition_variable cv;

    bool active = false;
    uint8_t numgbas = 2;
    uint8_t trgbas = 2;
    uint8_t linkflags = 0x03;

    uint16_t linkdata[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    uint16_t linkcmd[4] = {0, 0, 0, 0};
    uint32_t numtransfers = 0;
    int32_t lastlinktime = 0;

    uint32_t slotDataSeq[2] = {0, 0};
    uint32_t slotDoneSeq[2] = {0, 0};

    uint16_t lastLoggedM0 = 0xFFFF;
    uint16_t lastLoggedM1 = 0xFFFF;
    VbamIpcLogFn logFn = nullptr;
};
// 0 = broker (0258 2-thread FIFO lockstep, default), 1 = cableIpc (0304 StartCableIPC/UpdateCableIPC)
std::atomic<int> g_vbamLinkMode{0};
VbamIpcShared g_vbamIpc;

static void vbamIpcLogCallback(int slotId,
                               uint32_t numXfer,
                               uint16_t p1,
                               uint16_t p2,
                               uint16_t siocnt,
                               uint16_t rcnt,
                               int irq) {
    LOGI("[VBA-M IPC] slot=%d xfer#%u P1=0x%04X P2=0x%04X SC=0x%04X RCNT=0x%04X irq=%d f=[%llu,%llu]",
         slotId, numXfer, p1, p2, siocnt, rcnt, irq,
         static_cast<unsigned long long>(g_rt.slots[0].frameCounter.load(std::memory_order_relaxed)),
         static_cast<unsigned long long>(g_rt.slots[1].frameCounter.load(std::memory_order_relaxed)));
}

struct VbamPendingXfer {
    bool active = false;
    int ticksLeft = 0;
    uint16_t m0 = 0xFFFF;
    uint16_t m1 = 0xFFFF;
    uint16_t siocntOut = 0;
    int raiseIrq = 0;
    uint64_t xferNo = 0;
};

struct VbamLinkBroker {
    std::mutex mutex;
    std::condition_variable cv;
    bool active = false;
    bool inMulti[2] = {false, false};
    uint16_t lastSiocnt[2] = {0, 0};
    uint16_t lastRcnt[2] = {0x8000, 0x8000};
    uint16_t cachedSend[2] = {0, 0};
    uint16_t cachedSiocnt[2] = {0, 0};
    uint16_t lastLoggedM0 = 0xFFFF;
    uint16_t lastLoggedM1 = 0xFFFF;
    int lastLoggedIrq0 = -1;
    int lastLoggedIrq1 = -1;
    uint64_t xferCount = 0;
    uint64_t deliveredCount[2] = {0, 0};
    uint64_t postDelivTicks[2] = {0, 0};
    uint64_t cntWrites[2] = {0, 0};
    uint64_t dropCount = 0;
    std::atomic<uint16_t> cachedSendAtomic[2]{{0}, {0}};
    std::atomic<uint16_t> cachedSiocntAtomic[2]{{0}, {0}};
    std::atomic<int> queueSizeAtomic[2]{{0}, {0}};
    std::atomic<uint64_t> postDelivTicksAtomic[2]{{0}, {0}};
    std::atomic<uint64_t> postDelivXferAtomic[2]{{0}, {0}};
    std::atomic<bool> postDelivWaiting[2]{{false}, {false}};
    std::atomic<bool> masterWaiting{false};
    int updateTickAccum[2] = {0, 0};
    std::mutex frameBarrierMutex;
    std::condition_variable frameBarrierCv;
    uint64_t frameDone[2] = {0, 0};
    std::deque<VbamPendingXfer> queue[2];
};
VbamLinkBroker g_vbamBroker;

static uint16_t vbamPinMultiBits(int slotId, uint16_t val, bool bothConnected) {
    val &= static_cast<uint16_t>(~0x003Cu); // clear SD/SI/ID bits
    if (bothConnected) {
        val |= 0x0008u; // SD = 1 (all GBAs ready)
        if (slotId == 1) {
            val |= 0x0004u; // SI = 1 (slave)
            val |= 0x0010u; // ID = 1
        }
    } else if (slotId == 1) {
        val |= 0x0004u | 0x0010u;
    }
    return val;
}

static bool vbamIsMultiMode(uint16_t siocnt, uint16_t rcnt) {
    return ((rcnt & 0x8000u) == 0) && ((siocnt & 0x3000u) == 0x2000u);
}

static void vbamLinkOnSiocntWrite(int slotId, uint16_t value) {
    const int id = (slotId == 1) ? 1 : 0;
    bool logXfer = false;
    bool waitForSlave = false;
    uint16_t m0 = 0xFFFF, m1 = 0xFFFF;
    uint16_t c0Out = 0, c1Out = 0;
    int irq0 = 0, irq1 = 0;
    uint64_t xferNo = 0;

    // Refresh ONLY this slot's own registers (never read the other slot's memory cross-thread).
    uint16_t myRegs[10] = {0};
    if (g_rt.slots[id].vbam.linkGetRegs_) {
        g_rt.slots[id].vbam.linkGetRegs_(myRegs);
    }

    {
        std::unique_lock<std::mutex> lock(g_vbamBroker.mutex);
        if (!g_vbamBroker.active) return;
        g_vbamBroker.cntWrites[id]++;
        g_vbamBroker.cachedSend[id] = myRegs[2];
        g_vbamBroker.cachedSendAtomic[id].store(myRegs[2], std::memory_order_release);

        const bool wasMulti = g_vbamBroker.inMulti[id];
        const bool nowMulti = vbamIsMultiMode(value, g_vbamBroker.lastRcnt[id]);
        g_vbamBroker.inMulti[id] = nowMulti;
        const bool both = g_vbamBroker.inMulti[0] && g_vbamBroker.inMulti[1];

        if (nowMulti != wasMulti) {
            LOGI("[VBA-M Broker] slot=%d %s SIO_MULTI (both=%d SIOCNT=0x%04X RCNT=0x%04X)",
                 id, nowMulti ? "ENTER" : "EXIT", both ? 1 : 0, value, g_vbamBroker.lastRcnt[id]);
        }

        const bool starting = (id == 0 &&
                               nowMulti &&
                               both &&
                               (value & 0x0080u) &&
                               g_vbamBroker.queue[0].empty());
        const uint16_t pinned = vbamPinMultiBits(
            id, starting ? value : static_cast<uint16_t>(value & ~0x0080u), both);
        g_vbamBroker.lastSiocnt[id] = pinned;
        g_vbamBroker.cachedSiocnt[id] = pinned;
        g_vbamBroker.cachedSiocntAtomic[id].store(pinned, std::memory_order_release);

        if (g_rt.slots[id].vbam.linkSetSiocnt_) {
            g_rt.slots[id].vbam.linkSetSiocnt_(pinned);
        }

        if (starting) {
            m0 = myRegs[2];                     // Slot 0 SIOMLT_SEND (fresh on own thread)
            m1 = g_vbamBroker.cachedSendAtomic[1].load(std::memory_order_acquire);
            const uint16_t s1Sc = g_vbamBroker.cachedSiocntAtomic[1].load(std::memory_order_acquire);
            c0Out = vbamPinMultiBits(0, static_cast<uint16_t>(value & ~0x0080u), true);
            c1Out = vbamPinMultiBits(1, static_cast<uint16_t>(s1Sc & ~0x0080u), true);
            irq0 = (c0Out & 0x4000u) ? 1 : 0;
            irq1 = (c1Out & 0x4000u) ? 1 : 0;
            xferNo = ++g_vbamBroker.xferCount;

            // Queue transfer into per-slot FIFOs so NO packet is ever overwritten.
            g_vbamBroker.queue[0].push_back({true, 256, m0, m1, c0Out, irq0, xferNo});
            g_vbamBroker.queue[1].push_back({true, 1,   m0, m1, c1Out, irq1, xferNo});
            g_vbamBroker.postDelivTicks[1] = 0;

            if (g_vbamBroker.queue[1].size() > 64) {
                g_vbamBroker.queue[1].pop_front();
                g_vbamBroker.dropCount++;
            }
            g_vbamBroker.queueSizeAtomic[0].store(static_cast<int>(g_vbamBroker.queue[0].size()), std::memory_order_release);
            g_vbamBroker.queueSizeAtomic[1].store(static_cast<int>(g_vbamBroker.queue[1].size()), std::memory_order_release);

            if (xferNo <= 30 ||
                (xferNo % 200 == 0) ||
                m0 != g_vbamBroker.lastLoggedM0 ||
                m1 != g_vbamBroker.lastLoggedM1 ||
                irq0 != g_vbamBroker.lastLoggedIrq0 ||
                irq1 != g_vbamBroker.lastLoggedIrq1) {
                g_vbamBroker.lastLoggedM0 = m0;
                g_vbamBroker.lastLoggedM1 = m1;
                g_vbamBroker.lastLoggedIrq0 = irq0;
                g_vbamBroker.lastLoggedIrq1 = irq1;
                logXfer = true;
            }

            // Every transfer must publish the slave's next SIOMLT_SEND before the master
            // can start another transfer.  Serial IRQ enable is protocol-dependent, so
            // IRQ state alone is not a reliable indication that slave software is ready.
            waitForSlave = true;
            g_vbamBroker.cv.notify_all();
        }
    }

    if (logXfer) {
        LOGI("[VBA-M Broker] qXfer#%llu P1=0x%04X P2=0x%04X siocnt=[0x%04X,0x%04X] irq=[%d,%d] f=[%llu,%llu]",
             static_cast<unsigned long long>(xferNo), m0, m1, c0Out, c1Out, irq0, irq1,
             static_cast<unsigned long long>(g_rt.slots[0].frameCounter.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(g_rt.slots[1].frameCounter.load(std::memory_order_relaxed)));
    }

    if (waitForSlave) {
        bool waitedOk = false;
        uint64_t timeoutDeliv1 = 0;
        uint64_t timeoutPdXfer = 0;
        uint64_t timeoutPdTicks = 0;
        size_t timeoutQ0 = 0;
        size_t timeoutQ1 = 0;
        {
            std::unique_lock<std::mutex> lock(g_vbamBroker.mutex);
            // Restore 0258 handshake: wait until Slave consumes packet AND runs 4096 ticks (~244us GBA time)
            // so its Serial IRQ handler loads the next SIOMLT_SEND word before Master starts the next transfer.
            {
                std::lock_guard<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
                g_vbamBroker.masterWaiting.store(true, std::memory_order_release);
                g_vbamBroker.frameBarrierCv.notify_all();
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
            waitedOk = g_vbamBroker.cv.wait_until(lock, deadline, [xferNo]() {
                return !g_vbamBroker.active ||
                       !g_rt.slots[1].running.load(std::memory_order_acquire) ||
                       g_rt.slots[1].paused.load(std::memory_order_acquire) ||
                       !g_vbamBroker.inMulti[0] ||
                       !g_vbamBroker.inMulti[1] ||
                       (g_vbamBroker.deliveredCount[1] >= xferNo &&
                        g_vbamBroker.postDelivXferAtomic[1].load(std::memory_order_acquire) >= xferNo &&
                        g_vbamBroker.postDelivTicksAtomic[1].load(std::memory_order_acquire) >= 4096);
            });
            g_vbamBroker.masterWaiting.store(false, std::memory_order_release);
            if (!waitedOk && g_vbamBroker.active) {
                timeoutDeliv1 = g_vbamBroker.deliveredCount[1];
                timeoutPdXfer = g_vbamBroker.postDelivXferAtomic[1].load(std::memory_order_acquire);
                timeoutPdTicks = g_vbamBroker.postDelivTicksAtomic[1].load(std::memory_order_acquire);
                timeoutQ0 = g_vbamBroker.queue[0].size();
                timeoutQ1 = g_vbamBroker.queue[1].size();
            }
        }
        if (!waitedOk) {
            static std::atomic<uint64_t> s_timeoutCount{0};
            const uint64_t tc = ++s_timeoutCount;
            if (tc <= 20 || (tc % 50 == 0)) {
                LOGW("[VBA-M Broker] WAIT_TIMEOUT#%llu xfer=#%llu deliv1=%llu pdXfer=%llu pdTicks=%llu q=[%zu,%zu]",
                     static_cast<unsigned long long>(tc),
                     static_cast<unsigned long long>(xferNo),
                     static_cast<unsigned long long>(timeoutDeliv1),
                     static_cast<unsigned long long>(timeoutPdXfer),
                     static_cast<unsigned long long>(timeoutPdTicks),
                     timeoutQ0, timeoutQ1);
            }
        }

        // Slot 1 publishes its own SIOMLT_SEND/SIOCNT snapshots to the atomics above
        // after the post-delivery window.  Only copy those published values here; never
        // read the other core's g_ioMem directly from the master thread.
        {
            std::lock_guard<std::mutex> refreshLock(g_vbamBroker.mutex);
            if (!g_vbamBroker.active) return;
            g_vbamBroker.cachedSend[1] =
                g_vbamBroker.cachedSendAtomic[1].load(std::memory_order_acquire);
            g_vbamBroker.cachedSiocnt[1] =
                g_vbamBroker.cachedSiocntAtomic[1].load(std::memory_order_acquire);
        }
    }
}

static void vbamLinkOnRcntWrite(int slotId, uint16_t value) {
    const int id = (slotId == 1) ? 1 : 0;
    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
    if (!g_vbamBroker.active) return;
    g_vbamBroker.lastRcnt[id] = value;
    g_vbamBroker.inMulti[id] = vbamIsMultiMode(g_vbamBroker.lastSiocnt[id], value);
    if (g_rt.slots[id].vbam.linkWriteIo_) {
        g_rt.slots[id].vbam.linkWriteIo_(0x134, value);
    }
}

static void vbamLinkOnUpdate(int slotId, int ticks) {
    const int id = (slotId == 1) ? 1 : 0;
    const int stepTicks = (ticks > 0) ? ticks : 1;

    // Lock-free fast path: when this slot has no queued transfer, DO NOT acquire
    // the global mutex on every LinkUpdate() call (keeps full 59.7 FPS).
    if (g_vbamBroker.queueSizeAtomic[id].load(std::memory_order_acquire) == 0) {
        if (id == 1 && g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire)) {
            const uint64_t pt = g_vbamBroker.postDelivTicksAtomic[1].fetch_add(
                static_cast<uint64_t>(stepTicks), std::memory_order_relaxed) + static_cast<uint64_t>(stepTicks);
            if (pt >= 4096) {
                g_vbamBroker.postDelivWaiting[1].store(false, std::memory_order_release);
                if (g_rt.slots[1].vbam.linkReadIo_) {
                    const uint16_t sc = g_rt.slots[1].vbam.linkReadIo_(0x128);
                    const uint16_t snd = g_rt.slots[1].vbam.linkReadIo_(0x12A);
                    g_vbamBroker.cachedSiocntAtomic[1].store(sc, std::memory_order_release);
                    g_vbamBroker.cachedSendAtomic[1].store(snd, std::memory_order_release);
                }
                {
                    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
                    g_vbamBroker.postDelivTicks[1] = pt;
                    g_vbamBroker.cv.notify_all();
                }
            }
            return;
        }
        g_vbamBroker.updateTickAccum[id] += stepTicks;
        if (g_vbamBroker.updateTickAccum[id] >= 512) {
            g_vbamBroker.updateTickAccum[id] = 0;
            if (g_rt.slots[id].vbam.linkReadIo_) {
                const uint16_t sc = g_rt.slots[id].vbam.linkReadIo_(0x128);
                const uint16_t snd = g_rt.slots[id].vbam.linkReadIo_(0x12A);
                g_vbamBroker.cachedSiocntAtomic[id].store(sc, std::memory_order_release);
                g_vbamBroker.cachedSendAtomic[id].store(snd, std::memory_order_release);
            }
        }
        return;
    }
    g_vbamBroker.updateTickAccum[id] = 0;
    uint16_t myRegs[10] = {0};
    if (g_rt.slots[id].vbam.linkGetRegs_) {
        g_rt.slots[id].vbam.linkGetRegs_(myRegs);
    }
    g_vbamBroker.cachedSendAtomic[id].store(myRegs[2], std::memory_order_release);
    g_vbamBroker.cachedSiocntAtomic[id].store(myRegs[0], std::memory_order_release);

    VbamPendingXfer deliver;
    bool shouldDeliver = false;
    {
        std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
        if (!g_vbamBroker.active) return;
        g_vbamBroker.cachedSend[id] = myRegs[2];
        g_vbamBroker.cachedSiocnt[id] = myRegs[0];
        g_vbamBroker.postDelivTicks[id] += static_cast<uint64_t>(stepTicks);
        if (id == 1 && g_vbamBroker.postDelivWaiting[1].load(std::memory_order_acquire)) {
            const uint64_t pt = g_vbamBroker.postDelivTicksAtomic[1].fetch_add(
                static_cast<uint64_t>(stepTicks), std::memory_order_relaxed) + static_cast<uint64_t>(stepTicks);
            if (pt >= 4096) {
                g_vbamBroker.postDelivWaiting[1].store(false, std::memory_order_release);
                g_vbamBroker.cv.notify_all();
            }
        }

        if (!g_vbamBroker.queue[id].empty()) {
            VbamPendingXfer& p = g_vbamBroker.queue[id].front();
            p.ticksLeft -= stepTicks;
            if (p.ticksLeft <= 0) {
                deliver = p;
                g_vbamBroker.queue[id].pop_front();
                g_vbamBroker.queueSizeAtomic[id].store(static_cast<int>(g_vbamBroker.queue[id].size()), std::memory_order_release);
                shouldDeliver = true;
                g_vbamBroker.lastSiocnt[id] = deliver.siocntOut;
                g_vbamBroker.deliveredCount[id]++;
                g_vbamBroker.postDelivTicks[id] = 0;
                g_vbamBroker.postDelivTicksAtomic[id].store(0, std::memory_order_release);
                g_vbamBroker.postDelivXferAtomic[id].store(deliver.xferNo, std::memory_order_release);
                if (id == 1) {
                    g_vbamBroker.postDelivWaiting[1].store(true, std::memory_order_release);
                }
            }
        }
    }

    if (shouldDeliver && g_rt.slots[id].vbam.linkSetMulti_) {
        g_rt.slots[id].vbam.linkSetMulti_(
            deliver.m0, deliver.m1, 0xFFFFu, 0xFFFFu, deliver.siocntOut, deliver.raiseIrq);
        if (deliver.xferNo <= 12 || (deliver.xferNo % 200 == 0)) {
            uint16_t rb[10] = {0};
            if (g_rt.slots[id].vbam.linkGetRegs_) g_rt.slots[id].vbam.linkGetRegs_(rb);
            LOGI("[VBA-M Broker] deliv slot=%d #%llu M=[0x%04X,0x%04X] SC=0x%04X IF=0x%04X IE=0x%04X irq=%d",
                 id, static_cast<unsigned long long>(deliver.xferNo),
                 rb[3], rb[4], rb[0], rb[8], rb[7], deliver.raiseIrq);
        }
    }
}

static void attachVbamLinkBridge() {
    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
    g_vbamBroker.active = false;
    g_vbamBroker.inMulti[0] = g_vbamBroker.inMulti[1] = false;
    g_vbamBroker.cachedSend[0] = g_vbamBroker.cachedSend[1] = 0;
    g_vbamBroker.cachedSiocnt[0] = g_vbamBroker.cachedSiocnt[1] = 0;
    g_vbamBroker.lastLoggedM0 = 0xFFFF;
    g_vbamBroker.lastLoggedM1 = 0xFFFF;
    g_vbamBroker.lastLoggedIrq0 = -1;
    g_vbamBroker.lastLoggedIrq1 = -1;
    g_vbamBroker.xferCount = 0;
    g_vbamBroker.deliveredCount[0] = g_vbamBroker.deliveredCount[1] = 0;
    g_vbamBroker.postDelivTicks[0] = g_vbamBroker.postDelivTicks[1] = 0;
    g_vbamBroker.cntWrites[0] = g_vbamBroker.cntWrites[1] = 0;
    g_vbamBroker.dropCount = 0;
    g_vbamBroker.cachedSendAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.cachedSendAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.cachedSiocntAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.cachedSiocntAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.queueSizeAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.queueSizeAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivTicksAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivTicksAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivXferAtomic[0].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivXferAtomic[1].store(0, std::memory_order_relaxed);
    g_vbamBroker.postDelivWaiting[0].store(false, std::memory_order_relaxed);
    g_vbamBroker.postDelivWaiting[1].store(false, std::memory_order_relaxed);
    g_vbamBroker.masterWaiting.store(false, std::memory_order_relaxed);
    g_vbamBroker.updateTickAccum[0] = g_vbamBroker.updateTickAccum[1] = 0;
    {
        std::lock_guard<std::mutex> flock(g_vbamBroker.frameBarrierMutex);
        g_vbamBroker.frameDone[0] = g_vbamBroker.frameDone[1] = 0;
        g_vbamBroker.frameBarrierCv.notify_all();
    }
    g_vbamBroker.queue[0].clear();
    g_vbamBroker.queue[1].clear();

    if (!g_rt.slots[0].useVbam || !g_rt.slots[1].useVbam) return;
    if (!g_rt.slots[0].vbam.hasLinkBridge() || !g_rt.slots[1].vbam.hasLinkBridge()) {
        LOGW("[VBA-M Broker] vbam_link_* symbols missing in loaded .so (rebuild with scripts/vbam_patches).");
        return;
    }
    if (g_vbamLinkMode.load(std::memory_order_relaxed) == 1 && g_rt.slots[0].vbam.hasIpcBridge() && g_rt.slots[1].vbam.hasIpcBridge()) {
        {
            std::lock_guard<std::mutex> ipcLock(g_vbamIpc.mutex);
            g_vbamIpc.active = true;
            g_vbamIpc.numgbas = 2;
            g_vbamIpc.trgbas = 2;
            g_vbamIpc.linkflags = 0x03;
            for (int i = 0; i < 4; ++i) {
                g_vbamIpc.linkdata[i] = 0xFFFF;
                g_vbamIpc.linkcmd[i] = 0;
            }
            g_vbamIpc.numtransfers = 0;
            g_vbamIpc.lastlinktime = 0;
            g_vbamIpc.slotDataSeq[0] = g_vbamIpc.slotDataSeq[1] = 0;
            g_vbamIpc.slotDoneSeq[0] = g_vbamIpc.slotDoneSeq[1] = 0;
            g_vbamIpc.lastLoggedM0 = 0xFFFF;
            g_vbamIpc.lastLoggedM1 = 0xFFFF;
            g_vbamIpc.logFn = vbamIpcLogCallback;
        }
        g_rt.slots[0].vbam.linkAttachIpc_(0, &g_vbamIpc, vbamIpcLogCallback);
        g_rt.slots[1].vbam.linkAttachIpc_(1, &g_vbamIpc, vbamIpcLogCallback);
        g_vbamBroker.active = true;
        LOGI("[VBA-M IPC] ATTACHED native StartCableIPC/UpdateCableIPC in-process LINKDATA bridge to Slot 0 & Slot 1!");
        return;
    }

    g_rt.slots[0].vbam.linkSetCallbacks_(0, vbamLinkOnSiocntWrite, vbamLinkOnRcntWrite, vbamLinkOnUpdate);
    g_rt.slots[1].vbam.linkSetCallbacks_(1, vbamLinkOnSiocntWrite, vbamLinkOnRcntWrite, vbamLinkOnUpdate);
    g_rt.slots[0].vbam.linkSetConnected_(1);
    g_rt.slots[1].vbam.linkSetConnected_(1);
    g_vbamBroker.active = true;
    LOGI("[VBA-M Broker] ATTACHED legacy vbam_link_* bridge (2-thread FIFO lockstep) to Slot 0 & Slot 1!");
}

static void detachVbamLinkBridge() {
    std::lock_guard<std::mutex> lock(g_vbamBroker.mutex);
    if (!g_vbamBroker.active) return;
    g_vbamBroker.active = false;
    g_vbamBroker.cv.notify_all();
    g_vbamBroker.frameBarrierCv.notify_all();
    {
        std::lock_guard<std::mutex> ipcLock(g_vbamIpc.mutex);
        g_vbamIpc.active = false;
        g_vbamIpc.logFn = nullptr;
        g_vbamIpc.cv.notify_all();
    }
    if (g_rt.slots[0].vbam.hasIpcBridge()) {
        g_rt.slots[0].vbam.linkDetachIpc_();
    } else if (g_rt.slots[0].vbam.hasLinkBridge()) {
        g_rt.slots[0].vbam.linkSetConnected_(0);
        g_rt.slots[0].vbam.linkSetCallbacks_(0, nullptr, nullptr, nullptr);
    }
    if (g_rt.slots[1].vbam.hasIpcBridge()) {
        g_rt.slots[1].vbam.linkDetachIpc_();
    } else if (g_rt.slots[1].vbam.hasLinkBridge()) {
        g_rt.slots[1].vbam.linkSetConnected_(0);
        g_rt.slots[1].vbam.linkSetCallbacks_(1, nullptr, nullptr, nullptr);
    }
    LOGI("[VBA-M Broker] detached (totalXfer=%llu)", static_cast<unsigned long long>(g_vbamBroker.xferCount));
}
