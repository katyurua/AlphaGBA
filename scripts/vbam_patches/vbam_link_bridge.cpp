#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>

#include "core/base/port.h"
#include "core/gba/gba.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaLink.h"

#ifndef UPDATE_REG
#define UPDATE_REG(address, value) WRITE16LE(((uint16_t*)&g_ioMem[address]), value)
#endif

extern int cpuNextEvent;
extern int cpuTotalTicks;

// Symbols expected by gb.cpp when compiled without -DNO_LINK.
// (gba_joybus_active is already defined in src/core/gba/gbaGlobals.cpp.)
uint8_t gbSIO_SC = 0;
bool LinkIsWaiting = false;
bool LinkFirstTime = true;
bool EmuReseted = true;

// Exported callback types for legacy VbamLinkBroker fallback.
using VbamLinkWriteFn = void (*)(int slotId, uint16_t value);
using VbamLinkUpdateFn = void (*)(int slotId, int ticks);
using VbamIpcLogFn = void (*)(int slotId,
                              uint32_t numXfer,
                              uint16_t p1,
                              uint16_t p2,
                              uint16_t siocnt,
                              uint16_t rcnt,
                              int irq);

// In-process replacement for upstream VBA-M's LINKDATA shared memory (gbaLink.cpp).
// Must be ABI-identical across libvbam_libretro.so, libvbam_libretro_slot1.so, and alphagba_core.cpp.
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

    // Per-transfer synchronization counters (replaces OS sem_t / WaitForSingleObject).
    uint32_t slotDataSeq[2] = {0, 0};
    uint32_t slotDoneSeq[2] = {0, 0};

    // Smart change-based logger state.
    uint16_t lastLoggedM0 = 0xFFFF;
    uint16_t lastLoggedM1 = 0xFFFF;
    VbamIpcLogFn logFn = nullptr;
};

namespace {

// Upstream VBA-M v2.2.3 timing tables (16.78 MHz clock ticks) from src/core/gba/gbaLink.cpp.
static const int kTrTimeData[4][4] = {
    // 9600, 38400, 57600, 115200
    { 34080,  8520,  5680,  2840 },
    { 65536, 16384, 10923,  5461 },
    { 99609, 24903, 16602,  8301 },
    {133692, 33423, 22282, 11141 }
};

static const int kTrTimeEnd[3][4] = {
    // 9600, 38400, 57600, 115200
    { 72527, 18132, 12088,  6044 },
    {106608, 26652, 17768,  8884 },
    {133692, 33423, 22282, 11141 }
};

LinkMode g_linkMode = LINK_DISCONNECTED;
int g_slotId = 0;
bool g_connected = false;

// Legacy callbacks (kept for backwards compatibility)
VbamLinkWriteFn g_siocntWriteCb = nullptr;
VbamLinkWriteFn g_rcntWriteCb = nullptr;
VbamLinkUpdateFn g_linkUpdateCb = nullptr;

// Native StartCableIPC / UpdateCableIPC state (per isolated .so instance)
VbamIpcShared* g_ipc = nullptr;
uint16_t g_linkid = 0;
uint8_t g_tspeed = 3;
int g_transferDirection = 0;
uint32_t g_numTransfers = 0;
int32_t g_linkTime = 0;

static int getSioModeLocal(uint16_t value, uint16_t rcnt) {
    if (rcnt & 0x8000u) {
        return (rcnt & 0x4000u) ? 4 /*JOYBUS*/ : 3 /*GPIO*/;
    }
    return (value >> 12) & 3; // 0=NORMAL8, 1=NORMAL32, 2=MULTIPLAYER, 3=UART
}

// Adapted directly from upstream VBA-M v2.2.3 StartCableIPC().
static void startCableIpcLocal(uint16_t value) {
    if (!g_ioMem || !g_ipc) return;

    const uint16_t rcnt = READ16LE(&g_ioMem[COMM_RCNT]);
    const int mode = getSioModeLocal(value, rcnt);
    if (mode != 2 /*MULTIPLAYER*/) {
        UPDATE_REG(COMM_SIOCNT, value);
        return;
    }

    const bool start = (value & 0x0080u) && (g_linkid == 0) && (g_transferDirection == 0);
    // Clear start, seqno, si (RO on slave, start = pulse on master)
    value &= 0xFF4Bu;
    if (g_linkid) {
        if (!g_transferDirection) {
            value |= 0x0004u;
        } else {
            value |= READ16LE(&g_ioMem[COMM_SIOCNT]) & 0x0004u;
        }
    }

    if (start) {
        std::unique_lock<std::mutex> lock(g_ipc->mutex);
        if (g_ipc->active && g_ipc->numgbas > 1) {
            // Wait for Slave to complete the previous transfer before overwriting linkdata[0]
            // or advancing numtransfers (prevents dropped/stale packets seen at link start).
            const uint32_t prevXfer = g_ipc->numtransfers;
            if (prevXfer > 0) {
                const auto prevDeadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
                g_ipc->cv.wait_until(lock, prevDeadline, [prevXfer]() {
                    return !g_ipc->active || g_ipc->slotDoneSeq[1] >= prevXfer;
                });
                if (!g_ipc->active) {
                    value |= 0x0040u;
                    UPDATE_REG(COMM_SIOCNT, value);
                    return;
                }
            }

            g_ipc->trgbas = g_ipc->numgbas;
            g_ipc->linkcmd[0] = static_cast<uint16_t>(('M' << 8) + (value & 3u));
            g_ipc->linkdata[0] = READ16LE(&g_ioMem[COMM_SIOMLT_SEND]);

            g_numTransfers = g_ipc->numtransfers;
            g_ipc->lastlinktime = (g_numTransfers != 0) ? g_linkTime : 0;
            g_numTransfers++;
            if (g_numTransfers == 0) g_numTransfers = 2;
            g_ipc->numtransfers = g_numTransfers;
            g_ipc->slotDataSeq[0] = g_numTransfers;

            g_transferDirection = 1;
            g_linkTime = 0;
            g_tspeed = static_cast<uint8_t>(value & 3u);

            WRITE32LE(&g_ioMem[COMM_SIOMULTI0], 0xFFFFFFFFu);
            WRITE32LE(&g_ioMem[COMM_SIOMULTI2], 0xFFFFFFFFu);
            value &= static_cast<uint16_t>(~0x0040u); // clear error bit
            g_ipc->cv.notify_all();
        } else {
            value |= 0x0040u; // comm error
        }
    }

    value |= static_cast<uint16_t>((g_transferDirection != 0) << 7);
    value |= static_cast<uint16_t>((g_linkid && !g_transferDirection) ? 0x000Cu : 0x0008u);
    value |= static_cast<uint16_t>(g_linkid << 4);
    UPDATE_REG(COMM_SIOCNT, value);

    if (g_linkid) {
        UPDATE_REG(COMM_RCNT, g_transferDirection ? 6 : 7);
    } else {
        UPDATE_REG(COMM_RCNT, g_transferDirection ? 2 : 3);
    }
}

// Adapted directly from upstream VBA-M v2.2.3 UpdateCableIPC().
static void updateCableIpcLocal(int ticks) {
    if (!g_ioMem || !g_ipc) return;
    if (ticks > 0) {
        g_linkTime += ticks;
    }

    const uint16_t rcnt = READ16LE(&g_ioMem[COMM_RCNT]);
    if ((rcnt >> 14) == 3) {
        return; // GPIO/JOYBUS mode
    }

    // Slave startup: detect change in numtransfers and sync clock with master.
    if (g_linkid != 0 && g_transferDirection == 0) {
        std::lock_guard<std::mutex> lock(g_ipc->mutex);
        if (!g_ipc->active) return;
        if (g_ipc->numtransfers != g_numTransfers && g_ipc->numtransfers != 0) {
            g_numTransfers = g_ipc->numtransfers;
            if (g_numTransfers == 1) {
                g_linkTime = 0;
            } else {
                g_linkTime = 0; // Keep slave aligned cleanly with in-process master start.
            }
            g_tspeed = static_cast<uint8_t>(g_ipc->linkcmd[0] & 3u);
            g_transferDirection = 1;

            WRITE32LE(&g_ioMem[COMM_SIOMULTI0], 0xFFFFFFFFu);
            WRITE32LE(&g_ioMem[COMM_SIOMULTI2], 0xFFFFFFFFu);
            const uint16_t cur = READ16LE(&g_ioMem[COMM_SIOCNT]);
            UPDATE_REG(COMM_SIOCNT, static_cast<uint16_t>((cur & ~0x0040u) | 0x0080u));
        }
    }

    if (g_transferDirection == 0) {
        return;
    }

    // Step through each player's send window (1..trgbas).
    while (g_transferDirection <= g_ipc->trgbas &&
           g_linkTime >= kTrTimeData[g_transferDirection - 1][g_tspeed]) {
        const int srcIdx = g_transferDirection - 1;
        uint16_t word = 0xFFFFu;

        if (srcIdx == 0) {
            std::lock_guard<std::mutex> lock(g_ipc->mutex);
            word = g_ipc->linkdata[0];
        } else if (g_linkid == static_cast<uint16_t>(srcIdx)) {
            // This slot is the sender for srcIdx: publish our SIOMLT_SEND word.
            word = READ16LE(&g_ioMem[COMM_SIOMLT_SEND]);
            UPDATE_REG(COMM_SIOCNT, READ16LE(&g_ioMem[COMM_SIOCNT]) & ~0x0004u); // SI low
            UPDATE_REG(COMM_RCNT, 10);
            {
                std::lock_guard<std::mutex> lock(g_ipc->mutex);
                g_ipc->linkdata[srcIdx] = word;
                g_ipc->slotDataSeq[srcIdx] = g_numTransfers;
                g_ipc->cv.notify_all();
            }
        } else {
            // Master (or another player) waits briefly for slave's published word.
            std::unique_lock<std::mutex> lock(g_ipc->mutex);
            const uint32_t targetSeq = g_numTransfers;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
            g_ipc->cv.wait_until(lock, deadline, [targetSeq, srcIdx]() {
                return !g_ipc->active || g_ipc->slotDataSeq[srcIdx] >= targetSeq;
            });
            word = g_ipc->linkdata[srcIdx];
        }

        // Store received word into SIOMULTI0 + 2*srcIdx.
        UPDATE_REG(static_cast<uint16_t>(COMM_SIOMULTI0 + (srcIdx << 1)), word);

        if (g_linkid == static_cast<uint16_t>(srcIdx)) {
            UPDATE_REG(COMM_RCNT, 0x22);
        }

        // Advance cleanly to the next slot (fixes upstream's `!transfer_direction` typo).
        g_transferDirection++;
    }

    // Complete transfer at trtimeend[trgbas - 2][tspeed] (6044 ticks at 115200 baud for 2 players).
    const int endIdx = (g_ipc->trgbas >= 2) ? (g_ipc->trgbas - 2) : 0;
    if (g_transferDirection > g_ipc->trgbas &&
        g_linkTime >= kTrTimeEnd[endIdx][g_tspeed]) {
        g_linkTime -= kTrTimeEnd[endIdx][g_tspeed];
        g_transferDirection = 0;

        uint16_t value = READ16LE(&g_ioMem[COMM_SIOCNT]);
        if (g_linkid) {
            value |= 0x0004u; // SI high on slave after xfer
        }
        value = static_cast<uint16_t>((value & 0xFF0Fu) | 0x0008u | (g_linkid << 4));
        UPDATE_REG(COMM_SIOCNT, value);
        UPDATE_REG(COMM_RCNT, g_linkid ? 15 : 11);

        const int irq = (value & 0x4000u) ? 1 : 0;
        if (irq) {
            IF |= 0x80;
            UPDATE_REG(0x202, IF);
            cpuNextEvent = cpuTotalTicks;
        }

        // Notify peer & log changes.
        VbamIpcLogFn logFn = nullptr;
        uint16_t m0 = 0, m1 = 0;
        bool shouldLog = false;
        {
            std::lock_guard<std::mutex> lock(g_ipc->mutex);
            g_ipc->slotDoneSeq[g_linkid] = g_numTransfers;
            m0 = g_ipc->linkdata[0];
            m1 = g_ipc->linkdata[1];
            logFn = g_ipc->logFn;
            if (logFn && (g_numTransfers <= 30 ||
                          (g_numTransfers % 200 == 0) ||
                          m0 != g_ipc->lastLoggedM0 ||
                          m1 != g_ipc->lastLoggedM1)) {
                g_ipc->lastLoggedM0 = m0;
                g_ipc->lastLoggedM1 = m1;
                shouldLog = true;
            }
            g_ipc->cv.notify_all();
        }
        if (shouldLog && logFn) {
            logFn(g_slotId, g_numTransfers, m0, m1, value, READ16LE(&g_ioMem[COMM_RCNT]), irq);
        }
    }
}

}  // namespace

LinkMode GetLinkMode() {
    return g_linkMode;
}

ConnectionState InitLink(LinkMode mode) {
    g_linkMode = mode;
    return LINK_OK;
}

ConnectionState ConnectLinkUpdate(char* const /*message*/, size_t /*size*/) {
    return LINK_OK;
}

void EnableLinkServer(bool /*enable*/, int /*numSlaves*/) {}
void EnableSpeedHacks(bool /*enable*/) {}
bool SetLinkServerHost(const char* /*host*/) { return false; }
bool GetLinkServerHost(char* const /*host*/, size_t /*size*/) { return false; }
void SetLinkTimeout(int /*value*/) {}
void CheckLinkConnection() {}
void CloseLink() {
    g_linkMode = LINK_DISCONNECTED;
    g_connected = false;
    g_transferDirection = 0;
}
int GetLinkPlayerId() {
    return g_connected ? g_slotId : -1;
}

void StartLink(uint16_t value) {
    if (!g_ioMem) return;
    if (g_ipc && g_connected) {
        startCableIpcLocal(value);
        return;
    }
    if (g_siocntWriteCb) {
        g_siocntWriteCb(g_slotId, value);
        return;
    }
    // Default standalone behavior (matches NO_LINK path in gba.cpp)
    if (value & 0x80) {
        value &= 0xFF7Fu;
        if ((value & 1) && (value & 0x4000)) {
            UPDATE_REG(COMM_SIOCNT, 0xFF);
            IF |= 0x80;
            UPDATE_REG(0x202, IF);
            value &= 0x7F7Fu;
        }
    }
    UPDATE_REG(COMM_SIOCNT, value);
}

void StartGPLink(uint16_t value) {
    if (!g_ioMem) return;
    if (g_ipc && g_connected) {
        UPDATE_REG(COMM_RCNT, value);
        return;
    }
    if (g_rcntWriteCb) {
        g_rcntWriteCb(g_slotId, value);
        return;
    }
    UPDATE_REG(COMM_RCNT, value);
}

void LinkUpdate(int ticks) {
    if (!g_connected) return;
    if (g_ipc) {
        updateCableIpcLocal(ticks);
        return;
    }
    if (g_linkUpdateCb) {
        g_linkUpdateCb(g_slotId, ticks);
    }
}

void gbInitLink() {}
uint16_t gbLinkUpdate(uint8_t /*b*/, int /*gbSerialOn*/) { return 0xFFFF; }

extern "C" {

void vbam_link_attach_ipc(int slotId, void* sharedPtr, VbamIpcLogFn logFn) {
    g_slotId = (slotId == 1) ? 1 : 0;
    g_linkid = static_cast<uint16_t>(g_slotId);
    g_ipc = static_cast<VbamIpcShared*>(sharedPtr);
    if (g_ipc) {
        std::lock_guard<std::mutex> lock(g_ipc->mutex);
        g_ipc->logFn = logFn;
        g_ipc->active = true;
    }
    g_tspeed = 3;
    g_transferDirection = 0;
    g_numTransfers = 0;
    g_linkTime = 0;
    g_connected = (g_ipc != nullptr);
    g_linkMode = g_connected ? LINK_CABLE_IPC : LINK_DISCONNECTED;
}

void vbam_link_detach_ipc() {
    if (g_ipc) {
        std::lock_guard<std::mutex> lock(g_ipc->mutex);
        g_ipc->active = false;
        g_ipc->cv.notify_all();
    }
    g_ipc = nullptr;
    g_connected = false;
    g_transferDirection = 0;
    g_linkMode = LINK_DISCONNECTED;
}

void vbam_link_set_callbacks(int slotId,
                             VbamLinkWriteFn siocntWrite,
                             VbamLinkWriteFn rcntWrite,
                             VbamLinkUpdateFn linkUpdate) {
    g_slotId = (slotId == 1) ? 1 : 0;
    g_linkid = static_cast<uint16_t>(g_slotId);
    g_siocntWriteCb = siocntWrite;
    g_rcntWriteCb = rcntWrite;
    g_linkUpdateCb = linkUpdate;
}

void vbam_link_set_connected(int connected) {
    g_connected = (connected != 0);
    g_linkMode = g_connected ? LINK_CABLE_IPC : LINK_DISCONNECTED;
}

// Writes 10 registers: [SIOCNT, RCNT, SEND, M0, M1, M2, M3, IE, IF, IME]
void vbam_link_get_regs(uint16_t* outRegs) {
    if (!outRegs) return;
    if (!g_ioMem) {
        for (int i = 0; i < 10; ++i) outRegs[i] = 0;
        return;
    }
    outRegs[0] = READ16LE(&g_ioMem[COMM_SIOCNT]);
    outRegs[1] = READ16LE(&g_ioMem[COMM_RCNT]);
    outRegs[2] = READ16LE(&g_ioMem[COMM_SIOMLT_SEND]);
    outRegs[3] = READ16LE(&g_ioMem[COMM_SIOMULTI0]);
    outRegs[4] = READ16LE(&g_ioMem[COMM_SIOMULTI1]);
    outRegs[5] = READ16LE(&g_ioMem[COMM_SIOMULTI2]);
    outRegs[6] = READ16LE(&g_ioMem[COMM_SIOMULTI3]);
    outRegs[7] = READ16LE(&g_ioMem[0x200]);
    outRegs[8] = READ16LE(&g_ioMem[0x202]);
    outRegs[9] = READ16LE(&g_ioMem[0x208]) & 1u;
}

void vbam_link_set_multi(uint16_t m0,
                         uint16_t m1,
                         uint16_t m2,
                         uint16_t m3,
                         uint16_t siocnt,
                         int raiseIrq) {
    if (!g_ioMem) return;
    UPDATE_REG(COMM_SIOMULTI0, m0);
    UPDATE_REG(COMM_SIOMULTI1, m1);
    UPDATE_REG(COMM_SIOMULTI2, m2);
    UPDATE_REG(COMM_SIOMULTI3, m3);
    UPDATE_REG(COMM_SIOCNT, siocnt);
    if (raiseIrq) {
        IF |= 0x80;
        UPDATE_REG(0x202, IF);
        cpuNextEvent = cpuTotalTicks;
    }
}

void vbam_link_set_siocnt(uint16_t siocnt) {
    if (!g_ioMem) return;
    UPDATE_REG(COMM_SIOCNT, siocnt);
}

uint16_t vbam_link_read_io(uint16_t offset) {
    if (!g_ioMem || offset >= 0x3FE) return 0;
    return READ16LE(&g_ioMem[offset]);
}

void vbam_link_write_io(uint16_t offset, uint16_t value) {
    if (!g_ioMem || offset >= 0x3FE) return;
    UPDATE_REG(offset, value);
}

}  // extern "C"
