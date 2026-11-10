// Draws a colour-cleared frame with one triangle per retrace through the game's
// SDK GX code, copies it to an XFB and shows it, for P2_RUN_SECONDS. A capture
// (P2_CAPTURE_FRAMES) shows whether the whole path works: dark blue background,
// a red-green-blue triangle in the middle.
#include "application/host_app.hpp"

#include "Dolphin/gx.h"
#include "Dolphin/os.h"
#include "Dolphin/vi.h"
#include "Dolphin/mtx.h"

#include <cstdio>

extern const char pikmin2_port_version[];
int pikmin2_main();  // Linked in from the game; unused.

namespace {

u8 fifo[0x40000] __attribute__((aligned(32)));
u8 xfb[2][608 * 448 * 2] __attribute__((aligned(32)));

GXRenderModeObj mode = {VI_TVMODE_NTSC_INT, 608, 448, 448, 27, 16, 666, 448, VI_XFBMODE_DF, 0, 0,
                        {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
                        {0, 0, 21, 22, 21, 0, 0}};

int smoke_main() {
    VIInit();
    VIConfigure(&mode);
    GXInit(fifo, sizeof fifo);
    GXSetViewport(0, 0, 608, 448, 0, 1);
    GXSetScissor(0, 0, 608, 448);
    GXSetDispCopySrc(0, 0, 608, 448);
    GXSetDispCopyDst(608, 448);
    GXSetDispCopyYScale(1.0f);
    GXSetCopyFilter(GX_FALSE, nullptr, GX_FALSE, nullptr);
    GXSetCopyClear(GXColor{0x10, 0x20, 0x60, 0xff}, 0xffffff);
    GXSetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    Mtx44 projection;
    C_MTXOrtho(projection, 0, 448, 0, 608, 0, 1);
    GXSetProjection(projection, GX_ORTHOGRAPHIC);
    Mtx identity;
    PSMTXIdentity(identity);
    GXLoadPosMtxImm(identity, GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);
    GXSetNumChans(1);
    GXSetNumTexGens(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GXSetCullMode(GX_CULL_NONE);
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    for (unsigned frame = 0;; ++frame) {
        GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
        GXPosition3f32(304, 80, 0);
        GXColor4u8(255, 0, 0, 255);
        GXPosition3f32(504, 368, 0);
        GXColor4u8(0, 255, 0, 255);
        GXPosition3f32(104, 368, 0);
        GXColor4u8(0, 0, 255, 255);
        GXEnd();
        void* target = xfb[frame & 1];
        GXCopyDisp(target, GX_TRUE);
        GXDrawDone();
        VISetNextFrameBuffer(target);
        if (frame == 0) VISetBlack(FALSE);
        VIFlush();
        VIWaitForRetrace();
        if (frame % 60 == 0) std::printf("smoke: frame %u\n", frame);
    }
}

}

int main(int argc, char** argv) {
    std::printf("Pikmin 2 GX smoke %s, build %s\n", pikmin2_port_version, p2::application::build_id());
    return p2::application::run(argc, argv, smoke_main);
}
