#include <cstdint>
#include <cstdio>

#include "core/base/port.h"
#include "core/gba/gba.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaLink.h"

#ifndef UPDATE_REG
#define UPDATE_REG(address, value) WRITE16LE(((uint16_t*)&g_ioMem[address]), value)
#endif

extern int cpuNextEvent;
extern int cpuTotalTicks;

// Exported callback types for AlphaGBA dual-instance VBA-M link bridge.
using VbamLinkWriteFn = void (*)(int slotId, uint16_t value);
using VbamLinkUpdateFn = void (*)(int slotId, int ticks);

// Symbols expected by gb.cpp when compiled without -DNO_LINK.
// (gba_joybus_active is already defined in src/core/gba/gbaGlobals.cpp.)
uint8_t gbSIO_SC = 0;
bool LinkIsWaiting = false;
bool LinkFirstTime = true;
bool EmuReseted = true;

namespace {
LinkMode g_linkMode = LINK_DISCONNECTED;
int g_slotId = 0;
bool g_connected = false;
VbamLinkWriteFn g_siocntWriteCb = nullptr;
VbamLinkWriteFn g_rcntWriteCb = nullptr;
VbamLinkUpdateFn g_linkUpdateCb = nullptr;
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
}
int GetLinkPlayerId() {
    return g_connected ? g_slotId : -1;
}

void StartLink(uint16_t value) {
    if (!g_ioMem) return;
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
    if (g_rcntWriteCb) {
        g_rcntWriteCb(g_slotId, value);
        return;
    }
    UPDATE_REG(COMM_RCNT, value);
}

void LinkUpdate(int ticks) {
    if (g_linkUpdateCb && g_connected) {
        g_linkUpdateCb(g_slotId, ticks);
    }
}

void gbInitLink() {}
uint16_t gbLinkUpdate(uint8_t /*b*/, int /*gbSerialOn*/) { return 0xFFFF; }

extern "C" {

void vbam_link_set_callbacks(int slotId,
                             VbamLinkWriteFn siocntWrite,
                             VbamLinkWriteFn rcntWrite,
                             VbamLinkUpdateFn linkUpdate) {
    g_slotId = (slotId == 1) ? 1 : 0;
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
