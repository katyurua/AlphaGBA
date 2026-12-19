#pragma once
// LAN GBA SIO link driver (mGBA dual-instance link broker/lockstep removed).
// Included inside the anonymous namespace of alphagba_core.cpp.

template <typename Arg2, typename Arg3>
void callRaiseIrq(void (*fn)(struct GBA*, Arg2, Arg3), struct GBA* gba, uint32_t bit) {
    fn(gba, static_cast<Arg2>(bit), 0);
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
