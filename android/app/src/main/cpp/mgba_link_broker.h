#pragma once
// Extracted from alphagba_core.cpp (mGBA Middleman, Lockstep & LAN SIO drivers).
// Included inside the anonymous namespace of alphagba_core.cpp.

// 自适应虚拟联机中间人（LinkBroker）：
// 两个 GBA 实例不直接互相访问或阻塞，各自通过独立的 GBASIODriver 与中间人通信；
// 中间人内部完成数据交换与状态自适应，彻底避免跨线程 mTiming 竞争与死锁。
struct LinkPacket {
    uint16_t p0 = 0xFFFF;
    uint16_t p1 = 0xFFFF;
    uint64_t seq = 0;
};

struct LinkBroker {
    std::mutex mutex;
    std::condition_variable cv;
    bool active = false;
    bool masterWaiting = false;
    bool masterTransferInFlight = false;
    uint32_t finishCycle0 = 0;
    bool connected[2] = {false, false};
    bool irqEnabled[2] = {false, false};
    uint16_t txWord[2] = {0xFFFF, 0xFFFF};
    uint16_t lastPacket[2] = {0xFFFF, 0xFFFF};
    std::deque<LinkPacket> slaveQueue;
    uint64_t packetSeq = 0;
    uint64_t slaveAckSeq = 0;
    uint64_t xferCount = 0;
    uint64_t masterDoneCount = 0;
    uint64_t slaveDeliverCount = 0;
    uint64_t queueDropCount = 0;
    uint64_t txWriteCount[2] = {0, 0};
    uint64_t cntWriteCount[2] = {0, 0};
    uint64_t otherRegWriteCount[2] = {0, 0};
    uint16_t lastLoggedTxWord[2] = {0xFFFF, 0xFFFF};
    uint16_t lastLoggedSiocntWrite[2] = {0xFFFF, 0xFFFF};
};

struct MiddlemanNode {
    struct GBASIODriver d{};
    struct mTimingEvent event{};
    int slotIndex = 0;
    uint64_t lastSeenSeq = 0;
    uint64_t pendingAckSeq = 0;
    bool eventScheduled = false;
    bool transferPending = false;
    uint16_t lastObservedRcnt = 0xFFFF;
    uint16_t lastObservedSiocnt = 0xFFFF;
    uint16_t lastObservedIe = 0xFFFF;
    int stateChangeLogs = 0;
};

struct LockstepCoordinator {
    LinkBroker broker;
    MiddlemanNode gbaNodes[2]{};
    bool isGba = true;
    bool active = false;
    std::atomic<bool> aborted{false};
    int64_t cycleSkew = 0;
    uint32_t stepStart[2] = {0, 0};
    int activeStepSlot = -1;

    // GB/GBC 兼容保留
    std::mutex mutex;
    std::condition_variable cv;
    int64_t totalCycles[2] = {0, 0};
    int waitingCount = 0;
    uint64_t signalSeq = 0;
    struct GBSIOLockstep gb{};
    struct GBSIOLockstepNode gbNodes[2]{};
    bool nodeAttached[2] = {false, false};
};

LockstepCoordinator g_lockstep;


template <typename Arg2, typename Arg3>
void callRaiseIrq(void (*fn)(struct GBA*, Arg2, Arg3), struct GBA* gba, uint32_t bit) {
    fn(gba, static_cast<Arg2>(bit), 0);
}


inline void pinMultiStatusBits(struct GBA* gba, int slotIdx, bool bothConnected) {
    if (!gba || gba->sio.mode != SIO_MULTI) return;
    uint16_t cnt = gba->memory.io[0x128 >> 1];
    cnt = (cnt & ~0x0030u) | static_cast<uint16_t>((slotIdx & 3) << 4);
    if (slotIdx > 0) cnt |= 0x0004u; else cnt &= ~0x0004u;
    if (bothConnected) cnt |= 0x0008u; else cnt &= ~0x0008u;
    gba->memory.io[0x128 >> 1] = cnt;
}

inline MiddlemanNode* nodeFromDriver(struct GBASIODriver* driver) {
    return reinterpret_cast<MiddlemanNode*>(driver);
}

void middlemanProcessEvent(struct mTiming* /*timing*/, void* context, uint32_t cyclesLate) {
    auto* node = static_cast<MiddlemanNode*>(context);
    if (!node || !node->d.p || !node->d.p->p) return;
    struct GBA* gba = node->d.p->p;
    const int idx = node->slotIndex;
    node->eventScheduled = false;

    if (!g_lockstep.broker.active) return;
    if (node->d.p->mode != SIO_MULTI) return;

    uint16_t* io = gba->memory.io;
    const uint16_t siocnt = io[0x128 >> 1];
    const uint16_t rcnt = io[0x134 >> 1];
    const uint16_t ie = io[0x200 >> 1];
    const uint16_t irqFlags = io[0x202 >> 1];
    const uint16_t ime = io[0x208 >> 1];
    const uint16_t sendReg = io[0x12A >> 1];

    if (node->stateChangeLogs < 40 &&
        (rcnt != node->lastObservedRcnt ||
         siocnt != node->lastObservedSiocnt ||
         (ie & 0x0080u) != (node->lastObservedIe & 0x0080u))) {
        ++node->stateChangeLogs;
        LOGD("Middleman Slot %d state change: SIOCNT=0x%04X->0x%04X RCNT=0x%04X->0x%04X SEND=0x%04X IE=0x%04X IME=%u (late=%u)",
             idx,
             node->lastObservedSiocnt, siocnt,
             node->lastObservedRcnt, rcnt,
             sendReg, ie, ime & 1u, cyclesLate);
        node->lastObservedRcnt = rcnt;
        node->lastObservedSiocnt = siocnt;
        node->lastObservedIe = ie;
    }

    bool raiseIrq0 = false;
    bool raiseIrq1 = false;
    struct GBA* gba1Target = nullptr;
    bool logMasterDone = false;
    uint16_t p0 = 0xFFFF;
    uint16_t p1 = 0xFFFF;
    uint16_t nextCnt = siocnt;
    uint64_t doneNum = 0;
    bool bothConnected = false;

    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        g_lockstep.broker.txWord[idx] = sendReg;
        g_lockstep.broker.irqEnabled[idx] = (siocnt & 0x4000u) != 0;
        bothConnected = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];

        if (idx == 0 && node->transferPending) {
            // 同步双端直投：在 Master 传输完成时刻直接采样双方最新的 REG_SIOMLT_SEND (0x12A)
            // 同时写入 Slot 0 与 Slot 1，彻底避免跨板 mTimingSchedule 损坏队列及 slaveQueue 溢出丢包。
            node->transferPending = false;
            g_lockstep.broker.masterTransferInFlight = false;

            g_lockstep.broker.txWord[0] = sendReg;
            struct GBA* gba1 = nullptr;
            if (g_rt.slots[1].core &&
                g_rt.slots[1].core->platform(g_rt.slots[1].core) == mPLATFORM_GBA) {
                gba1 = static_cast<struct GBA*>(g_rt.slots[1].core->board);
            }
            if (gba1 && g_lockstep.broker.connected[1]) {
                g_lockstep.broker.txWord[1] = gba1->memory.io[0x12A >> 1];
            }

            p0 = g_lockstep.broker.connected[0] ? g_lockstep.broker.txWord[0] : 0xFFFF;
            p1 = g_lockstep.broker.connected[1] ? g_lockstep.broker.txWord[1] : 0xFFFF;
            g_lockstep.broker.lastPacket[0] = p0;
            g_lockstep.broker.lastPacket[1] = p1;
            const uint64_t seq = ++g_lockstep.broker.packetSeq;
            g_lockstep.broker.slaveAckSeq = seq;
            node->lastSeenSeq = seq;

            // 写入 Master (Slot 0)
            io[0x120 >> 1] = p0;
            io[0x122 >> 1] = p1;
            io[0x124 >> 1] = 0xFFFF;
            io[0x126 >> 1] = 0xFFFF;
            nextCnt = siocnt & ~0x0080u; // 清除 START 位
            nextCnt &= ~0x0030u;         // ID=0 (P1)
            nextCnt &= ~0x0004u;         // SI=0 (Master)
            if (bothConnected) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
            node->lastObservedSiocnt = nextCnt;
            if (nextCnt & 0x4000u) raiseIrq0 = true;

            // 同步写入 Slave (Slot 1) —— 仅当 Slot 1 确实处于 SIO_MULTI 模式
            if (bothConnected && gba1 && gba1->sio.mode == SIO_MULTI) {
                uint16_t* io1 = gba1->memory.io;
                io1[0x120 >> 1] = p0;
                io1[0x122 >> 1] = p1;
                io1[0x124 >> 1] = 0xFFFF;
                io1[0x126 >> 1] = 0xFFFF;
                uint16_t cnt1 = io1[0x128 >> 1];
                cnt1 &= ~0x0080u;                            // 清除 START/BUSY
                cnt1 = (cnt1 & ~0x0030u) | (1u << 4);        // ID=1 (P2)
                cnt1 |= 0x0004u;                             // SI=1 (Slave)
                cnt1 |= 0x0008u;                             // SD=1 (已连接)
                io1[0x128 >> 1] = cnt1;
                g_lockstep.gbaNodes[1].lastObservedSiocnt = cnt1;
                g_lockstep.gbaNodes[1].lastSeenSeq = seq;
                g_lockstep.gbaNodes[1].pendingAckSeq = seq;
                if (cnt1 & 0x4000u) {
                    raiseIrq1 = true;
                    gba1Target = gba1;
                }
                ++g_lockstep.broker.slaveDeliverCount;
            }

            doneNum = ++g_lockstep.broker.masterDoneCount;
            if (doneNum <= 25 || (doneNum % 500) == 0) {
                logMasterDone = true;
            }
        } else {
            // 维持连接状态位（SD/SI/ID），不强制触发中断
            nextCnt = (siocnt & ~0x0030u) | static_cast<uint16_t>((idx & 3) << 4);
            if (idx > 0) nextCnt |= 0x0004u; else nextCnt &= ~0x0004u;
            if (bothConnected) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
            node->lastObservedSiocnt = nextCnt;
        }
    }

    if (logMasterDone) {
        LOGI("Middleman sync done #%llu: MULTI=[0x%04X,0x%04X] SIOCNT=0x%04X->0x%04X irq0=%d irq1=%d (IE=0x%04X IF=0x%04X IME=%u)",
             static_cast<unsigned long long>(doneNum),
             p0, p1, siocnt, nextCnt, raiseIrq0 ? 1 : 0, raiseIrq1 ? 1 : 0, ie, irqFlags, ime & 1u);
    }

    // 在锁外触发双端 SIO 中断，避免任何重入死锁
    if (raiseIrq0) {
        callRaiseIrq(&GBARaiseIRQ, gba, static_cast<uint32_t>(GBA_IRQ_SIO));
    }
    if (raiseIrq1 && gba1Target) {
        callRaiseIrq(&GBARaiseIRQ, gba1Target, static_cast<uint32_t>(GBA_IRQ_SIO));
    }
}

bool middlemanInit(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    node->transferPending = false;
    node->eventScheduled = false;
    uint16_t siocnt = 0, rcnt = 0;
    int mode = -1;
    if (driver->p && driver->p->p) {
        mode = static_cast<int>(driver->p->mode);
        siocnt = driver->p->p->memory.io[0x128 >> 1];
        rcnt = driver->p->p->memory.io[0x134 >> 1];
    }
    LOGI("Middleman init Slot %d (sioMode=%d SIOCNT=0x%04X RCNT=0x%04X)",
         node->slotIndex, mode, siocnt, rcnt);
    return true;
}

void middlemanDeinit(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    const bool wasScheduled = node->eventScheduled;
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    LOGI("Middleman deinit Slot %d (wasScheduled=%d)", node->slotIndex, wasScheduled ? 1 : 0);
}

bool middlemanLoad(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    const int idx = node->slotIndex;
    bool both = false;
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        g_lockstep.broker.connected[idx] = true;
        node->lastSeenSeq = g_lockstep.broker.packetSeq;
        both = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];
    }
    uint16_t siocnt = 0, rcnt = 0, sendReg = 0, ie = 0, ime = 0;
    if (driver->p && driver->p->p) {
        const uint16_t* io = driver->p->p->memory.io;
        siocnt = io[0x128 >> 1];
        rcnt = io[0x134 >> 1];
        sendReg = io[0x12A >> 1];
        ie = io[0x200 >> 1];
        ime = io[0x208 >> 1];
        node->lastObservedSiocnt = siocnt;
        node->lastObservedRcnt = rcnt;
        node->lastObservedIe = ie;
        if (both) {
            for (int s = 0; s < 2; ++s) {
                if (g_rt.slots[s].core) {
                    auto* g = static_cast<struct GBA*>(g_rt.slots[s].core->board);
                    if (g) {
                        uint16_t cnt = g->memory.io[0x128 >> 1];
                        cnt = (cnt & ~0x0030u) | static_cast<uint16_t>((s & 3) << 4);
                        if (s > 0) cnt |= 0x0004u; else cnt &= ~0x0004u;
                        cnt |= 0x0008u; // SD=1
                        g->memory.io[0x128 >> 1] = cnt;
                    }
                }
            }
        }
        if (node->eventScheduled) {
            mTimingDeschedule(&driver->p->p->timing, &node->event);
        }
        node->eventScheduled = true;
        mTimingSchedule(&driver->p->p->timing, &node->event, 1024);
    }
    LOGI("Middleman: Slot %d entered SIO_MULTI (bothConnected=%d SIOCNT=0x%04X RCNT=0x%04X SEND=0x%04X IE=0x%04X IME=%u)",
         idx, both ? 1 : 0, siocnt, rcnt, sendReg, ie, ime & 1u);
    return true;
}

bool middlemanUnload(struct GBASIODriver* driver) {
    auto* node = nodeFromDriver(driver);
    const int idx = node->slotIndex;
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        g_lockstep.broker.connected[idx] = false;
        g_lockstep.broker.irqEnabled[idx] = false;
        g_lockstep.broker.txWord[idx] = 0xFFFF;
        g_lockstep.broker.cv.notify_all();
    }
    node->transferPending = false;
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    uint16_t siocnt = 0, rcnt = 0;
    int mode = -1;
    if (driver->p && driver->p->p) {
        mode = static_cast<int>(driver->p->mode);
        siocnt = driver->p->p->memory.io[0x128 >> 1];
        rcnt = driver->p->p->memory.io[0x134 >> 1];
    }
    LOGI("Middleman: Slot %d exited SIO_MULTI (nextMode=%d SIOCNT=0x%04X RCNT=0x%04X)",
         idx, mode, siocnt, rcnt);
    return true;
}

uint16_t middlemanWriteRegister(struct GBASIODriver* driver, uint32_t address, uint16_t value) {
    auto* node = nodeFromDriver(driver);
    const int idx = node->slotIndex;
    if (!driver->p || !driver->p->p) return value;
    if (driver->p->mode != SIO_MULTI) return value;
    struct GBA* gba = driver->p->p;
    const uint16_t ie = gba->memory.io[0x200 >> 1];
    const uint16_t ime = gba->memory.io[0x208 >> 1];

    if (address == 0x12A) { // REG_SIOMLT_SEND
        uint16_t prev = 0xFFFF;
        uint64_t cnt = 0;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            prev = g_lockstep.broker.txWord[idx];
            g_lockstep.broker.txWord[idx] = value;
            cnt = ++g_lockstep.broker.txWriteCount[idx];
            changed = (value != g_lockstep.broker.lastLoggedTxWord[idx]);
            if (changed || cnt <= 15) {
                g_lockstep.broker.lastLoggedTxWord[idx] = value;
            }
        }
        static std::atomic<int> txChangeLogs{0};
        if (cnt <= 15 || (changed && txChangeLogs.fetch_add(1, std::memory_order_relaxed) < 200)) {
            LOGD("Middleman Slot %d write REG_SIOMLT_SEND (#%llu): 0x%04X -> 0x%04X",
                 idx, static_cast<unsigned long long>(cnt), prev, value);
        }
        return value;
    }

    if (address == 0x128) { // REG_SIOCNT
        const bool startBit = (value & 0x0080u) != 0;
        uint64_t xferNum = 0;
        uint64_t droppedSeq = 0;
        bool didDrop = false;
        uint16_t p0 = 0xFFFF;
        uint16_t p1 = 0xFFFF;
        size_t qSize = 0;
        bool both = false;
        uint64_t cntWrites = 0;
        bool cntChanged = false;

        if (startBit && idx == 0) {
            {
                std::lock_guard<std::mutex> lock(g_lockstep.mutex);
                g_lockstep.broker.txWord[0] = gba->memory.io[0x12A >> 1];
                p0 = g_lockstep.broker.connected[0] ? g_lockstep.broker.txWord[0] : 0xFFFF;
                p1 = g_lockstep.broker.connected[1] ? g_lockstep.broker.txWord[1] : 0xFFFF;
                qSize = 0;
                xferNum = ++g_lockstep.broker.xferCount;
                g_lockstep.broker.masterTransferInFlight = true;
            }
            static constexpr int32_t kBaudCycles[4] = {27962, 7000, 4660, 1800};
            const int32_t xferCycles = kBaudCycles[value & 3u];
            node->transferPending = true;
            if (node->eventScheduled) {
                mTimingDeschedule(&gba->timing, &node->event);
            }
            node->eventScheduled = true;
            mTimingSchedule(&gba->timing, &node->event, xferCycles);
            g_lockstep.broker.finishCycle0 = mTimingCurrentTime(&gba->timing) + static_cast<uint32_t>(xferCycles);
        }

        uint16_t out = value;
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            both = g_lockstep.broker.connected[0] && g_lockstep.broker.connected[1];
            out = (out & ~0x0030u) | static_cast<uint16_t>((idx & 3) << 4);
            if (idx > 0) out |= 0x0004u; else out &= ~0x0004u;
            if (both) out |= 0x0008u; else out &= ~0x0008u;
            cntWrites = ++g_lockstep.broker.cntWriteCount[idx];
            cntChanged = (value != g_lockstep.broker.lastLoggedSiocntWrite[idx]);
            if (cntChanged || cntWrites <= 20) {
                g_lockstep.broker.lastLoggedSiocntWrite[idx] = value;
            }
            qSize = g_lockstep.broker.slaveQueue.size();
        }

        if (didDrop) {
            LOGW("Middleman slaveQueue overflow (>32), dropped seq=%llu",
                 static_cast<unsigned long long>(droppedSeq));
        }

        if (startBit) {
            static std::atomic<int> nzXferLogs{0};
            static std::atomic<int> pktChangeLogs{0};
            static uint16_t prevLoggedP0 = 0xFFFF;
            static uint16_t prevLoggedP1 = 0xFFFF;
            const bool nz = (p0 != 0 && p0 != 0xFFFF) || (p1 != 0 && p1 != 0xFFFF);
            const bool pktChanged = (p0 != prevLoggedP0 || p1 != prevLoggedP1);
            if (pktChanged) {
                prevLoggedP0 = p0;
                prevLoggedP1 = p1;
            }
            if (xferNum <= 25 || (xferNum % 500) == 0 ||
                (nz && nzXferLogs.fetch_add(1, std::memory_order_relaxed) < 15) ||
                (pktChanged && pktChangeLogs.fetch_add(1, std::memory_order_relaxed) < 200)) {
                LOGI("Middleman xfer#%llu by Slot %d: P1=0x%04X P2=0x%04X (conn=%d,%d q=%zu SIOCNT=0x%04X->0x%04X baud=%u irqEn=%d IE=0x%04X IME=%u)",
                     static_cast<unsigned long long>(xferNum),
                     idx,
                     p0,
                     p1,
                     g_lockstep.broker.connected[0] ? 1 : 0,
                     g_lockstep.broker.connected[1] ? 1 : 0,
                     qSize,
                     value,
                     out,
                     value & 3u,
                     (value & 0x4000u) ? 1 : 0,
                     ie,
                     ime & 1u);
            }
        } else if (cntWrites <= 20 || (cntChanged && cntWrites <= 60)) {
            LOGD("Middleman Slot %d write REG_SIOCNT (#%llu): in=0x%04X->out=0x%04X (baud=%u SI=%d SD=%d ID=%u IRQ=%d both=%d)",
                 idx,
                 static_cast<unsigned long long>(cntWrites),
                 value,
                 out,
                 value & 3u,
                 (out & 0x0004u) ? 1 : 0,
                 (out & 0x0008u) ? 1 : 0,
                 (out >> 4) & 3u,
                 (out & 0x4000u) ? 1 : 0,
                 both ? 1 : 0);
        }
        gba->memory.io[0x128 >> 1] = out;
        return out;
    }

    uint64_t otherCount = 0;
    {
        std::lock_guard<std::mutex> lock(g_lockstep.mutex);
        otherCount = ++g_lockstep.broker.otherRegWriteCount[idx];
    }
    if (otherCount <= 30) {
        LOGD("Middleman Slot %d write other SIO reg 0x%03X = 0x%04X", idx, address, value);
    }
    return value;
}

template <uint16_t (*Impl)(struct GBASIODriver*, uint32_t, uint16_t), typename R, typename... Args>
struct WriteRegAdapter {
    static R call(Args... args) {
        auto tup = std::tuple<Args...>(args...);
        return static_cast<R>(Impl(std::get<0>(tup), std::get<1>(tup), std::get<2>(tup)));
    }
};
template <uint16_t (*Impl)(struct GBASIODriver*, uint32_t, uint16_t), typename R, typename... Args>
constexpr auto makeWriteRegFn(R (*)(Args...)) -> R (*)(Args...) {
    return &WriteRegAdapter<Impl, R, Args...>::call;
}

template <bool (*Impl)(struct GBASIODriver*), typename R, typename... Args>
struct DriverBoolAdapter {
    static R call(Args... args) {
        auto tup = std::tuple<Args...>(args...);
        bool ok = Impl(std::get<0>(tup));
        if constexpr (!std::is_void_v<R>) {
            return static_cast<R>(ok);
        }
    }
};
template <bool (*Impl)(struct GBASIODriver*), typename R, typename... Args>
constexpr auto makeDriverFn(R (*)(Args...)) -> R (*)(Args...) {
    return &DriverBoolAdapter<Impl, R, Args...>::call;
}

// GB/GBC Lockstep 回调保留
inline bool bothSlotsActive() {
    return !g_lockstep.aborted.load(std::memory_order_acquire) &&
           g_rt.slots[0].running.load(std::memory_order_acquire) &&
           g_rt.slots[1].running.load(std::memory_order_acquire) &&
           !g_rt.slots[0].paused.load(std::memory_order_acquire) &&
           !g_rt.slots[1].paused.load(std::memory_order_acquire);
}

bool lockstepSignal(struct mLockstep* /*lockstep*/, unsigned /*mask*/) {
    std::lock_guard<std::mutex> lock(g_lockstep.mutex);
    ++g_lockstep.signalSeq;
    g_lockstep.cv.notify_all();
    return !g_lockstep.aborted.load(std::memory_order_acquire);
}

bool lockstepWait(struct mLockstep* /*lockstep*/, unsigned /*mask*/) {
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    const uint64_t startSeq = g_lockstep.signalSeq;
    ++g_lockstep.waitingCount;
    g_lockstep.cv.notify_all();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (bothSlotsActive() &&
           g_lockstep.signalSeq == startSeq &&
           std::chrono::steady_clock::now() < deadline) {
        g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
    }
    --g_lockstep.waitingCount;
    return !g_lockstep.aborted.load(std::memory_order_acquire);
}

void lockstepAddCycles(struct mLockstep* lockstep, int id, int32_t cycles) {
    if (id < 0 || id >= 2) return;
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    g_lockstep.totalCycles[id] += cycles;
    g_lockstep.cv.notify_all();
    if (lockstep && lockstep->attached > 1) {
        const int other = 1 - id;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
        while (bothSlotsActive() &&
               g_lockstep.waitingCount == 0 &&
               (g_lockstep.totalCycles[id] - g_lockstep.totalCycles[other]) > 140000 &&
               std::chrono::steady_clock::now() < deadline) {
            g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
        }
    }
}

int32_t lockstepUseCycles(struct mLockstep* lockstep, int id, int32_t cycles) {
    if (id < 0 || id >= 2) return cycles;
    std::unique_lock<std::mutex> lock(g_lockstep.mutex);
    if (lockstep && lockstep->attached > 1) {
        const int other = 1 - id;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
        while (bothSlotsActive() &&
               g_lockstep.waitingCount == 0 &&
               (g_lockstep.totalCycles[id] + cycles) > g_lockstep.totalCycles[other] &&
               std::chrono::steady_clock::now() < deadline) {
            g_lockstep.cv.wait_for(lock, std::chrono::milliseconds(1));
        }
    }
    g_lockstep.totalCycles[id] += cycles;
    g_lockstep.cv.notify_all();
    return cycles;
}

void onLockstepUnload(struct mLockstep* /*lockstep*/) {
    std::lock_guard<std::mutex> lock(g_lockstep.mutex);
    g_lockstep.cv.notify_all();
}

template <typename R, typename... Args>
struct UnloadAdapter {
    static R call(Args... args) {
        auto* lockstep = std::get<0>(std::tuple<Args...>(args...));
        onLockstepUnload(lockstep);
        if constexpr (!std::is_void_v<R>) {
            return 0;
        }
    }
};
template <typename R, typename... Args>
constexpr auto makeUnloadFn(R (*)(Args...)) -> R (*)(Args...) {
    return &UnloadAdapter<R, Args...>::call;
}

void bindLockstepCallbacks(struct mLockstep* ls) {
    ls->signal = lockstepSignal;
    ls->wait = lockstepWait;
    ls->addCycles = lockstepAddCycles;
    ls->useCycles = lockstepUseCycles;
    ls->unload = makeUnloadFn(static_cast<decltype(ls->unload)>(nullptr));
}

void detachDualLockstep() {
    g_lockstep.aborted.store(true, std::memory_order_release);
    g_lockstep.cv.notify_all();
    if (!g_lockstep.active) return;

    if (g_lockstep.isGba) {
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            g_lockstep.broker.active = false;
            g_lockstep.broker.masterWaiting = false;
            g_lockstep.broker.masterTransferInFlight = false;
            g_lockstep.broker.finishCycle0 = 0;
            g_lockstep.cycleSkew = 0;
            g_lockstep.activeStepSlot = -1;
            g_lockstep.broker.connected[0] = false;
            g_lockstep.broker.connected[1] = false;
            g_lockstep.broker.irqEnabled[0] = false;
            g_lockstep.broker.irqEnabled[1] = false;
            g_lockstep.broker.cv.notify_all();
        }
        for (int i = 0; i < 2; ++i) {
            if (g_rt.slots[i].core && g_rt.slots[i].core->platform(g_rt.slots[i].core) == mPLATFORM_GBA) {
                auto* gba = static_cast<struct GBA*>(g_rt.slots[i].core->board);
                if (gba) {
                    if (g_lockstep.gbaNodes[i].eventScheduled) {
                        mTimingDeschedule(&gba->timing, &g_lockstep.gbaNodes[i].event);
                        g_lockstep.gbaNodes[i].eventScheduled = false;
                    }
                    g_lockstep.gbaNodes[i].transferPending = false;
                    GBASIOSetDriver(&gba->sio, nullptr, SIO_MULTI);
                }
            }
        }
        LOGI("GBA Middleman detached (totalXfer=%llu seq=%llu masterDone=%llu slaveDeliver=%llu qRem=%zu qDrop=%llu)",
             static_cast<unsigned long long>(g_lockstep.broker.xferCount),
             static_cast<unsigned long long>(g_lockstep.broker.packetSeq),
             static_cast<unsigned long long>(g_lockstep.broker.masterDoneCount),
             static_cast<unsigned long long>(g_lockstep.broker.slaveDeliverCount),
             g_lockstep.broker.slaveQueue.size(),
             static_cast<unsigned long long>(g_lockstep.broker.queueDropCount));
    } else {
        for (int i = 0; i < 2; ++i) {
            if (g_rt.slots[i].core && g_rt.slots[i].core->platform(g_rt.slots[i].core) == mPLATFORM_GB) {
                auto* gb = static_cast<struct GB*>(g_rt.slots[i].core->board);
                if (gb) GBSIOSetDriver(&gb->sio, nullptr);
            }
            if (g_lockstep.nodeAttached[i]) {
                GBSIOLockstepDetachNode(&g_lockstep.gb, &g_lockstep.gbNodes[i]);
                g_lockstep.nodeAttached[i] = false;
            }
        }
        LOGI("GB/GBC lockstep detached");
    }
    g_lockstep.active = false;
}


// ============================================================
// 跨设备局域网联机（LAN Link Play - GBA SIO_MULTI）
// Host (role=0, Master, ID=0, SI=0) <-> Client (role=1, Slave, ID=1, SI=1)
// ============================================================
struct LanLinkNode {
    struct GBASIODriver d{};
    struct mTimingEvent event{};
    bool eventScheduled = false;
    bool transferPending = false;
    int role = 0; // 0=Host(Master), 1=Client(Slave)
};

struct LanLinkRuntime {
    alphagba::LanLinkTransport transport;
    LanLinkNode node{};
    std::atomic<bool> active{false};
    int role = 0;
};

LanLinkRuntime g_lan;

inline LanLinkNode* lanNodeFromDriver(struct GBASIODriver* driver) {
    return reinterpret_cast<LanLinkNode*>(driver);
}

void lanProcessEvent(struct mTiming* timing, void* context, uint32_t /*cyclesLate*/) {
    auto* node = static_cast<LanLinkNode*>(context);
    if (!node || !node->d.p || !node->d.p->p) return;
    struct GBA* gba = node->d.p->p;
    node->eventScheduled = false;

    if (!g_lan.active.load(std::memory_order_acquire)) return;

    uint16_t* io = gba->memory.io;
    const uint16_t siocnt = io[0x128 >> 1];
    const uint16_t sendReg = io[0x12A >> 1];
    const bool isHost = (node->role == 0);
    const bool peerConn = g_lan.transport.isConnected() && g_lan.transport.isPeerInMulti();
    const bool tcpConn = g_lan.transport.isConnected();

    g_lan.transport.setLocalTxWord(sendReg, !isHost);

    bool raiseIrq = false;
    uint16_t nextCnt = siocnt;

    if (isHost) {
        if (node->transferPending) {
            node->transferPending = false;
            const uint16_t p0 = sendReg;
            const uint16_t p1 = tcpConn ? g_lan.transport.getRemoteTxWord() : 0xFFFF;
            io[0x120 >> 1] = p0;
            io[0x122 >> 1] = p1;
            io[0x124 >> 1] = 0xFFFF;
            io[0x126 >> 1] = 0xFFFF;

            nextCnt = siocnt & ~0x0080u; // clear START
            nextCnt &= ~0x0030u;         // ID=0
            nextCnt &= ~0x0004u;         // SI=0 (Master)
            if (peerConn) {
                nextCnt |= 0x0008u;      // SD=1
                g_lan.transport.sendMultiPacket(p0, p1);
            } else {
                nextCnt &= ~0x0008u;
            }
            io[0x128 >> 1] = nextCnt;
            if (nextCnt & 0x4000u) raiseIrq = true;
        } else {
            nextCnt = (siocnt & ~0x0030u) & ~0x0004u;
            if (peerConn) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
        }
    } else {
        alphagba::LanPacket pkt{};
        if (g_lan.transport.popRxPacket(pkt)) {
            io[0x120 >> 1] = pkt.p0;
            io[0x122 >> 1] = pkt.p1;
            io[0x124 >> 1] = 0xFFFF;
            io[0x126 >> 1] = 0xFFFF;

            nextCnt = siocnt & ~0x0080u; // clear START/BUSY
            nextCnt = (nextCnt & ~0x0030u) | (1u << 4); // ID=1
            nextCnt |= 0x0004u;          // SI=1 (Slave)
            if (tcpConn) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
            if (nextCnt & 0x4000u) raiseIrq = true;
        } else {
            nextCnt = (siocnt & ~0x0030u) | (1u << 4);
            nextCnt |= 0x0004u;
            if (peerConn) nextCnt |= 0x0008u; else nextCnt &= ~0x0008u;
            io[0x128 >> 1] = nextCnt;
        }
    }

    if (raiseIrq) {
        callRaiseIrq(&GBARaiseIRQ, gba, static_cast<uint32_t>(GBA_IRQ_SIO));
    }

    // Host idles until next START write; Client polls rxQueue while active in SIO_MULTI
    if (!isHost && g_lan.active.load(std::memory_order_acquire)) {
        const int32_t delay = g_lan.transport.hasRxPacket() ? 512 : 4096;
        if (!node->eventScheduled) {
            node->eventScheduled = true;
            mTimingSchedule(timing, &node->event, delay);
        }
    }
}

bool lanInit(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    node->transferPending = false;
    node->eventScheduled = false;
    LOGI("LAN SIO driver init (role=%d)", node->role);
    return true;
}

void lanDeinit(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    LOGI("LAN SIO driver deinit (role=%d)", node->role);
}

bool lanLoad(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    g_lan.transport.setLocalInMulti(true);
    if (driver->p && driver->p->p) {
        if (node->eventScheduled) {
            mTimingDeschedule(&driver->p->p->timing, &node->event);
        }
        node->eventScheduled = true;
        mTimingSchedule(&driver->p->p->timing, &node->event, 1024);
    }
    LOGI("LAN: entered SIO_MULTI (role=%d connected=%d)",
         node->role, g_lan.transport.isConnected() ? 1 : 0);
    return true;
}

bool lanUnload(struct GBASIODriver* driver) {
    auto* node = lanNodeFromDriver(driver);
    g_lan.transport.setLocalInMulti(false);
    node->transferPending = false;
    if (node->eventScheduled && driver->p && driver->p->p) {
        mTimingDeschedule(&driver->p->p->timing, &node->event);
        node->eventScheduled = false;
    }
    LOGI("LAN: exited SIO_MULTI (role=%d)", node->role);
    return true;
}

uint16_t lanWriteRegister(struct GBASIODriver* driver, uint32_t address, uint16_t value) {
    auto* node = lanNodeFromDriver(driver);
    if (!driver->p || !driver->p->p) return value;
    struct GBA* gba = driver->p->p;
    const bool isHost = (node->role == 0);

    if (address == 0x12A) { // REG_SIOMLT_SEND
        g_lan.transport.setLocalTxWord(value, !isHost);
        return value;
    }

    if (address == 0x128) { // REG_SIOCNT
        const bool startBit = (value & 0x0080u) != 0;
        const bool peerConn = g_lan.transport.isConnected() && g_lan.transport.isPeerInMulti();

        if (isHost && startBit) {
            g_lan.transport.setLocalTxWord(gba->memory.io[0x12A >> 1], false);
            static constexpr int32_t kBaudCycles[4] = {27962, 7000, 4660, 1800};
            const int32_t xferCycles = kBaudCycles[value & 3u];
            node->transferPending = true;
            if (node->eventScheduled) {
                mTimingDeschedule(&gba->timing, &node->event);
            }
            node->eventScheduled = true;
            mTimingSchedule(&gba->timing, &node->event, xferCycles);
        }

        uint16_t out = value;
        out = (out & ~0x0030u) | static_cast<uint16_t>((node->role & 3) << 4);
        if (isHost) out &= ~0x0004u; else out |= 0x0004u;
        if (peerConn) out |= 0x0008u; else out &= ~0x0008u;
        gba->memory.io[0x128 >> 1] = out;
        return out;
    }

    return value;
}

void detachLanLink() {
    g_lan.transport.stop();
    if (g_lan.active.exchange(false, std::memory_order_acq_rel)) {
        if (g_rt.slots[0].core && g_rt.slots[0].core->platform(g_rt.slots[0].core) == mPLATFORM_GBA) {
            std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
            auto* gba = static_cast<struct GBA*>(g_rt.slots[0].core->board);
            if (gba) {
                if (g_lan.node.eventScheduled) {
                    mTimingDeschedule(&gba->timing, &g_lan.node.event);
                    g_lan.node.eventScheduled = false;
                }
                GBASIOSetDriver(&gba->sio, nullptr, SIO_MULTI);
            }
        }
        LOGI("LAN link detached");
    }
}

bool attachLanLink(int role) {
    detachDualLockstep();
    std::lock_guard<std::mutex> lock(g_rt.slots[0].coreMutex);
    if (!g_rt.slots[0].core || g_rt.slots[0].core->platform(g_rt.slots[0].core) != mPLATFORM_GBA) {
        LOGW("LAN link requires a running GBA ROM in slot 0");
        return false;
    }
    auto* gba = static_cast<struct GBA*>(g_rt.slots[0].core->board);
    if (!gba) return false;

    auto& node = g_lan.node;
    std::memset(&node, 0, sizeof(node));
    node.role = role;
    node.d.init = makeDriverFn<lanInit>(static_cast<decltype(node.d.init)>(nullptr));
    node.d.deinit = lanDeinit;
    node.d.load = makeDriverFn<lanLoad>(static_cast<decltype(node.d.load)>(nullptr));
    node.d.unload = makeDriverFn<lanUnload>(static_cast<decltype(node.d.unload)>(nullptr));
    node.d.writeRegister = makeWriteRegFn<lanWriteRegister>(static_cast<decltype(node.d.writeRegister)>(nullptr));
    node.event.name = "AlphaGBA LanLink";
    node.event.callback = lanProcessEvent;
    node.event.context = &node;
    node.event.priority = 0x30;

    g_lan.role = role;
    g_lan.active.store(true, std::memory_order_release);
    GBASIOSetDriver(&gba->sio, &node.d, SIO_MULTI);
    LOGI("LAN link attached to slot 0 (role=%d)", role);
    return true;
}

void attachDualLockstep() {
    detachLanLink();
    detachDualLockstep();
    resolveCoreBackend(false);
    struct mCore* c0 = g_rt.slots[0].core;
    struct mCore* c1 = g_rt.slots[1].core;
    if (!c0 || !c1) return;

    const auto p0 = c0->platform(c0);
    const auto p1 = c1->platform(c1);
    if (p0 != p1) {
        LOGW("Dual-screen link skipped: mismatched platforms (%d vs %d)",
             static_cast<int>(p0), static_cast<int>(p1));
        return;
    }

    g_lockstep.aborted.store(false, std::memory_order_release);

    if (p0 == mPLATFORM_GBA) {
        g_lockstep.isGba = true;
        {
            std::lock_guard<std::mutex> lock(g_lockstep.mutex);
            g_lockstep.broker.active = true;
            g_lockstep.broker.masterWaiting = false;
            g_lockstep.broker.masterTransferInFlight = false;
            g_lockstep.broker.finishCycle0 = 0;
            g_lockstep.cycleSkew = 0;
            g_lockstep.activeStepSlot = -1;
            g_lockstep.broker.connected[0] = false;
            g_lockstep.broker.connected[1] = false;
            g_lockstep.broker.irqEnabled[0] = false;
            g_lockstep.broker.irqEnabled[1] = false;
            g_lockstep.broker.txWord[0] = 0xFFFF;
            g_lockstep.broker.txWord[1] = 0xFFFF;
            g_lockstep.broker.lastPacket[0] = 0xFFFF;
            g_lockstep.broker.lastPacket[1] = 0xFFFF;
            g_lockstep.broker.slaveQueue.clear();
            g_lockstep.broker.packetSeq = 0;
            g_lockstep.broker.slaveAckSeq = 0;
            g_lockstep.broker.xferCount = 0;
            g_lockstep.broker.masterDoneCount = 0;
            g_lockstep.broker.slaveDeliverCount = 0;
            g_lockstep.broker.queueDropCount = 0;
            g_lockstep.broker.txWriteCount[0] = 0;
            g_lockstep.broker.txWriteCount[1] = 0;
            g_lockstep.broker.cntWriteCount[0] = 0;
            g_lockstep.broker.cntWriteCount[1] = 0;
            g_lockstep.broker.otherRegWriteCount[0] = 0;
            g_lockstep.broker.otherRegWriteCount[1] = 0;
            g_lockstep.broker.lastLoggedTxWord[0] = 0xFFFF;
            g_lockstep.broker.lastLoggedTxWord[1] = 0xFFFF;
            g_lockstep.broker.lastLoggedSiocntWrite[0] = 0xFFFF;
            g_lockstep.broker.lastLoggedSiocntWrite[1] = 0xFFFF;
        }
        for (int i = 0; i < 2; ++i) {
            auto& node = g_lockstep.gbaNodes[i];
            std::memset(&node, 0, sizeof(node));
            node.slotIndex = i;
            node.d.init = makeDriverFn<middlemanInit>(static_cast<decltype(node.d.init)>(nullptr));
            node.d.deinit = middlemanDeinit;
            node.d.load = makeDriverFn<middlemanLoad>(static_cast<decltype(node.d.load)>(nullptr));
            node.d.unload = makeDriverFn<middlemanUnload>(static_cast<decltype(node.d.unload)>(nullptr));
            node.d.writeRegister = makeWriteRegFn<middlemanWriteRegister>(static_cast<decltype(node.d.writeRegister)>(nullptr));
            node.event.name = "AlphaGBA LinkBroker";
            node.event.callback = middlemanProcessEvent;
            node.event.context = &node;
            node.event.priority = 0x30;

            auto* gba = static_cast<struct GBA*>(g_rt.slots[i].core->board);
            if (gba) GBASIOSetDriver(&gba->sio, &node.d, SIO_MULTI);
        }
        g_lockstep.active = true;
        auto* gba0 = static_cast<struct GBA*>(c0->board);
        auto* gba1 = static_cast<struct GBA*>(c1->board);
        LOGI("GBA Middleman (LinkBroker) attached: slot0(mode=%d SIOCNT=0x%04X RCNT=0x%04X IE=0x%04X) slot1(mode=%d SIOCNT=0x%04X RCNT=0x%04X IE=0x%04X)",
             gba0 ? static_cast<int>(gba0->sio.mode) : -1,
             gba0 ? gba0->memory.io[0x128 >> 1] : 0,
             gba0 ? gba0->memory.io[0x134 >> 1] : 0,
             gba0 ? gba0->memory.io[0x200 >> 1] : 0,
             gba1 ? static_cast<int>(gba1->sio.mode) : -1,
             gba1 ? gba1->memory.io[0x128 >> 1] : 0,
             gba1 ? gba1->memory.io[0x134 >> 1] : 0,
             gba1 ? gba1->memory.io[0x200 >> 1] : 0);
    } else if (p0 == mPLATFORM_GB) {
        g_lockstep.isGba = false;
        g_lockstep.totalCycles[0] = 0;
        g_lockstep.totalCycles[1] = 0;
        g_lockstep.waitingCount = 0;
        g_lockstep.signalSeq = 0;
        std::memset(&g_lockstep.gb, 0, sizeof(g_lockstep.gb));
        std::memset(g_lockstep.gbNodes, 0, sizeof(g_lockstep.gbNodes));
        GBSIOLockstepInit(&g_lockstep.gb);
        bindLockstepCallbacks(&g_lockstep.gb.d);
        for (int i = 0; i < 2; ++i) {
            GBSIOLockstepNodeCreate(&g_lockstep.gbNodes[i]);
            GBSIOLockstepAttachNode(&g_lockstep.gb, &g_lockstep.gbNodes[i]);
            g_lockstep.nodeAttached[i] = true;
            auto* gb = static_cast<struct GB*>(g_rt.slots[i].core->board);
            if (gb) GBSIOSetDriver(&gb->sio, &g_lockstep.gbNodes[i].d);
        }
        g_lockstep.active = true;
        LOGI("GB/GBC Lockstep link-cable attached for 2 instances");
    }
}
