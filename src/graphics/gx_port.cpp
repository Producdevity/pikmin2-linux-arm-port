// The GX and VI calls Starlet's gx_fifo leaves to the port (its gx_fifo.md): those that
// write through the decompilation's own __GXData, and VI calls the game makes without
// effect here. The rest of the GX hardware layer is starlet::gx_fifo.
#include "graphics/gx_bridge.hpp"

#include "Dolphin/gx.h"
#include "Dolphin/os.h"
#include "Dolphin/vi.h"
#include "native/gx_fifo.h"

namespace p2::graphics {

// What the SDK's GXFlush does with the game's GX state before the pipe flushes.
void flush_dirty_state() {
    if (gx->dirtyState) __GXSetDirtyState();
}

}

extern "C" {

void GXSetMisc(GXMiscToken token, u32 val) {
    switch (token) {
    case GX_MT_XF_FLUSH:
        gx->vNum = val;
        gx->vNumNot = !gx->vNum;
        gx->bpSentNot = GX_TRUE;
        if (gx->vNum) gx->dirtyState |= GX_DIRTY_VCD;
        break;
    case GX_MT_DL_SAVE_CONTEXT:
        gx->dlSaveContext = (val != 0);
        break;
    case GX_MT_ABORT_WAIT_COPYOUT:
        gx->abtWaitPECopy = (val != 0);
        break;
    default:
        break;
    }
}

void GXSetDrawSync(u16 token) {
    const BOOL enabled = OSDisableInterrupts();
    GX_WRITE_U8(GX_FIFO_CMD_LOAD_BP_REG);
    GX_WRITE_U32(0x48000000u | token);
    GX_WRITE_U8(GX_FIFO_CMD_LOAD_BP_REG);
    GX_WRITE_U32(0x47000000u | token);
    GXFlush();
    OSRestoreInterrupts(enabled);
    gx->bpSentNot = GX_FALSE;
}

void GXPixModeSync() {
    GX_WRITE_U8(GX_FIFO_CMD_LOAD_BP_REG);
    GX_WRITE_U32(gx->peCtrl);
    gx->bpSentNot = GX_FALSE;
}

void GXTexModeSync() {
    GX_WRITE_U8(GX_FIFO_CMD_LOAD_BP_REG);
    GX_WRITE_U32(0x63000000u);
    gx->bpSentNot = GX_FALSE;
}

// Panning and the right eye's frame buffer do not apply to one progressive screen.
void VIConfigurePan(u16, u16, u16, u16) {}
void VISetNextRightFrameBuffer(void*) {}

}
