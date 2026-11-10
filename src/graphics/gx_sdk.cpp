// Guest side of the GX: the write-gather pipe, FIFO objects, synchronization
// and EFB access. Command emitters (GXAttr, GXTev, ...) are the game's own SDK
// code; their writes land here through native/gx_fifo.h.
#include "graphics/gx_bridge.hpp"
#include "platform/frame_trace.hpp"
#include "graphics/gx_internal.hpp"

#include "platform/guest_cpu.hpp"
#include "platform/host_allocation.hpp"
#include "platform/video.hpp"

#include "Dolphin/gx.h"
#include "native/gx_fifo.h"
#include "Dolphin/os.h"

#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
P2GxStage p2_gx_stage = {nullptr, nullptr};
}

namespace p2::graphics {
namespace {

constexpr std::size_t chunk_bytes = 64 * 1024;

// The chunk the stage points into while the CPU FIFO is linked to the GPU.
std::vector<std::uint8_t>* chunk = nullptr;
GXFifoObjPriv* cpu_fifo = nullptr;
GXFifoObjPriv* gp_fifo = nullptr;

bool linked() { return cpu_fifo == nullptr || cpu_fifo == gp_fifo; }

void new_chunk() {
    platform::host_allocation_scope host;
    chunk = new std::vector<std::uint8_t>(chunk_bytes);
    p2_gx_stage.cur = chunk->data();
    p2_gx_stage.end = chunk->data() + chunk->size();
}

// Hands the staged bytes of a linked FIFO to the GPU thread.
void flush_stage() {
    if (!linked() || !chunk) return;
    const std::size_t used = std::size_t(p2_gx_stage.cur - chunk->data());
    if (!used) return;
    platform::host_allocation_scope host;
    chunk->resize(used);
    gpu_submit(std::move(*chunk));
    delete chunk;
    new_chunk();
}

// Unlinked CPU FIFO: writes land in its memory as on the console, wrapping at its end.
void target_fifo_memory() {
    p2_gx_stage.cur = static_cast<std::uint8_t*>(cpu_fifo->writePtr);
    p2_gx_stage.end = static_cast<std::uint8_t*>(cpu_fifo->end);
}

void sync_fifo_write_pointer() {
    if (!linked() && cpu_fifo) cpu_fifo->writePtr = p2_gx_stage.cur;
}

GXDrawDoneCallback draw_done_callback = nullptr;
GXDrawSyncCallback draw_sync_callback = nullptr;
volatile BOOL draw_done = FALSE;
OSThreadQueue finish_queue;

void finish_interrupt() {
    draw_done = TRUE;
    if (draw_done_callback) draw_done_callback();
    OSWakeupThread(&finish_queue);
}

void raise_finish() { platform::raise_interrupt(finish_interrupt); }

void raise_token(std::uint16_t token) {
    platform::raise_interrupt([token] {
        if (draw_sync_callback) draw_sync_callback(token);
    });
}

}

void present(const platform::VideoFrame& frame) {
    flush_stage();
    gpu_present(frame.frame_buffer, frame.black);
}

}

using namespace p2::graphics;

extern "C" {

void p2_gx_reserve(unsigned bytes) {
    p2::platform::checkpoint();
    if (linked()) {
        if (!chunk) new_chunk();
        if (std::size_t(p2_gx_stage.end - p2_gx_stage.cur) < bytes) flush_stage();
        return;
    }
    // The console's FIFO wraps from its end to its base once the GPU has read
    // past; an unlinked FIFO's reader is behind the CPU, so a wrap overwrites
    // commands the game has not yet run, as it would on the console.
    if (std::size_t(p2_gx_stage.end - p2_gx_stage.cur) < bytes) {
        std::fprintf(stderr, "p2: gx: CPU FIFO at %p wrapped\n", cpu_fifo->base);
        p2_gx_stage.cur = static_cast<std::uint8_t*>(cpu_fifo->base);
    }
}

// Registrations travel with the command stream, so draws before and after see
// the array as the game meant at that point.
void p2_gx_host_order_array(const void* base, unsigned long bytes) {
    flush_stage();
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    gpu_post([address, bytes] { gpu_host_order_array(address, bytes); });
}

void p2_gx_release_array(const void* base) {
    flush_stage();
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    gpu_post([address] { gpu_release_array(address); });
}

void GXInitFifoBase(GXFifoObj* fifo, void* base, u32 size) {
    auto* f = reinterpret_cast<GXFifoObjPriv*>(fifo);
    f->base = base;
    f->end = static_cast<u8*>(base) + size - 4;
    f->size = size;
    f->rwDistance = 0;
    GXInitFifoLimits(fifo, size - 0x4000, (size >> 1) & ~31u);
    GXInitFifoPtrs(fifo, base, base);
}

void GXInitFifoPtrs(GXFifoObj* fifo, void* readPtr, void* writePtr) {
    auto* f = reinterpret_cast<GXFifoObjPriv*>(fifo);
    f->readPtr = readPtr;
    f->writePtr = writePtr;
    f->rwDistance = s32(static_cast<u8*>(writePtr) - static_cast<u8*>(readPtr));
    if (f->rwDistance < 0) f->rwDistance += s32(f->size);
    if (f == cpu_fifo && !linked()) target_fifo_memory();
}

void GXInitFifoLimits(GXFifoObj* fifo, u32 highWatermark, u32 lowWatermark) {
    auto* f = reinterpret_cast<GXFifoObjPriv*>(fifo);
    f->highWatermark = highWatermark;
    f->lowWatermark = lowWatermark;
}

void GXSetCPUFifo(GXFifoObj* fifo) {
    flush_stage();
    sync_fifo_write_pointer();
    cpu_fifo = reinterpret_cast<GXFifoObjPriv*>(fifo);
    if (linked()) {
        if (!chunk) new_chunk();
        p2_gx_stage.cur = chunk->data();
        p2_gx_stage.end = chunk->data() + chunk->size();
    } else {
        target_fifo_memory();
    }
}

void GXSetGPFifo(GXFifoObj* fifo) {
    flush_stage();
    sync_fifo_write_pointer();
    auto* f = reinterpret_cast<GXFifoObjPriv*>(fifo);
    // A FIFO the CPU filled on its own: the GPU now runs what lies between its
    // read and write pointers.
    if (f != cpu_fifo && f->writePtr != f->readPtr) {
        auto* read = static_cast<std::uint8_t*>(f->readPtr);
        auto* write = static_cast<std::uint8_t*>(f->writePtr);
        p2::platform::host_allocation_scope host;
        std::vector<std::uint8_t> bytes;
        if (write >= read) {
            bytes.assign(read, write);
        } else {
            bytes.assign(read, static_cast<std::uint8_t*>(f->end));
            bytes.insert(bytes.end(), static_cast<std::uint8_t*>(f->base), write);
        }
        gpu_submit(std::move(bytes));
        f->readPtr = f->writePtr;
        f->rwDistance = 0;
    }
    gp_fifo = f;
    if (linked() && cpu_fifo) {
        if (!chunk) new_chunk();
        p2_gx_stage.cur = chunk->data();
        p2_gx_stage.end = chunk->data() + chunk->size();
    }
}

void GXSaveCPUFifo(GXFifoObj* fifo) {
    flush_stage();
    sync_fifo_write_pointer();
    (void)fifo;
}

void GXSaveGPFifo(GXFifoObj*) { flush_stage(); }

GXFifoObj* GXGetCPUFifo() { return reinterpret_cast<GXFifoObj*>(cpu_fifo); }
GXFifoObj* GXGetGPFifo() { return reinterpret_cast<GXFifoObj*>(gp_fifo); }

void GXGetFifoPtrs(GXFifoObj* fifo, void** readPtr, void** writePtr) {
    auto* f = reinterpret_cast<GXFifoObjPriv*>(fifo);
    if (f == cpu_fifo) sync_fifo_write_pointer();
    *readPtr = f->readPtr;
    *writePtr = f->writePtr;
}

void* GXGetFifoBase(GXFifoObj* fifo) { return reinterpret_cast<GXFifoObjPriv*>(fifo)->base; }
u32 GXGetFifoSize(GXFifoObj* fifo) { return reinterpret_cast<GXFifoObjPriv*>(fifo)->size; }

void GXGetFifoLimits(GXFifoObj* fifo, u32* hi, u32* lo) {
    auto* f = reinterpret_cast<GXFifoObjPriv*>(fifo);
    *hi = f->highWatermark;
    *lo = f->lowWatermark;
}

// A status read, as on the console: it does not wait. JFW's GP-hang watchdog
// calls it from an alarm; waiting there for the GPU thread would hold back every
// other interrupt (audio DMA, DSP mails). The FIFO never reaches its watermarks.
void GXGetGPStatus(GXBool* overhi, GXBool* underlow, GXBool* readIdle, GXBool* cmdIdle, GXBool* brkpt) {
    flush_stage();
    const GXBool idle = gpu_idle() ? GX_TRUE : GX_FALSE;
    *overhi = GX_FALSE;
    *underlow = GX_TRUE;
    *readIdle = idle;
    *cmdIdle = idle;
    *brkpt = GX_FALSE;
}

GXBreakPtCallback GXSetBreakPtCallback(GXBreakPtCallback cb) { return cb; }
void GXEnableBreakPt(void*) { OSPanic(__FILE__, __LINE__, "GX breakpoints are not supported"); }
void GXDisableBreakPt() {}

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

void GXFlush() {
    if (gx->dirtyState) __GXSetDirtyState();
    for (int i = 0; i < 8; ++i) GX_WRITE_U32(0);
    flush_stage();
}

void GXResetWriteGatherPipe() {}

// The GPU thread cannot hang and finishes queued work on its own; JFW's watchdog
// aborts from an alarm, where waiting would hold back every other interrupt.
void GXAbortFrame() { flush_stage(); }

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

void GXSetDrawDone() {
    p2::platform::frame_event('d');
    const BOOL enabled = OSDisableInterrupts();
    GX_WRITE_U8(GX_FIFO_CMD_LOAD_BP_REG);
    GX_WRITE_U32(0x45000002u);
    GXFlush();
    draw_done = FALSE;
    OSRestoreInterrupts(enabled);
}

void GXWaitDrawDone() {
    const BOOL enabled = OSDisableInterrupts();
    while (!draw_done) OSSleepThread(&finish_queue);
    OSRestoreInterrupts(enabled);
    p2::platform::frame_event('e');
}

void GXDrawDone() {
    GXSetDrawDone();
    GXWaitDrawDone();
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

void GXPeekZ(u16 x, u16 y, u32* z) {
    flush_stage();
    gpu_call([x, y, z] { *z = gpu_peek_depth(x, y); });
}

void GXPeekARGB(u16 x, u16 y, u32* color) {
    flush_stage();
    gpu_call([x, y, color] { *color = gpu_peek_color(x, y); });
}

GXDrawSyncCallback GXSetDrawSyncCallback(GXDrawSyncCallback callback) {
    const BOOL enabled = OSDisableInterrupts();
    GXDrawSyncCallback previous = draw_sync_callback;
    draw_sync_callback = callback;
    OSRestoreInterrupts(enabled);
    return previous;
}

GXDrawDoneCallback GXSetDrawDoneCallback(GXDrawDoneCallback callback) {
    const BOOL enabled = OSDisableInterrupts();
    GXDrawDoneCallback previous = draw_done_callback;
    draw_done_callback = callback;
    OSRestoreInterrupts(enabled);
    return previous;
}

void __GXFifoInit() {}

void __GXAbort() {
    flush_stage();
    gpu_drain();
}

// EFB pokes (CPU writes into the EFB) configure the pixel engine's CPU access
// path. The modes are kept; the writes themselves are not supported.
static struct {
    GXCompare alpha_compare = GX_ALWAYS;
    u8 alpha_threshold = 0;
    GXAlphaReadMode alpha_read = GX_READ_FF;
    GXBool alpha_update = GX_TRUE, color_update = GX_TRUE, dither = GX_FALSE;
} poke;
void GXPokeAlphaMode(GXCompare func, u8 threshold) {
    poke.alpha_compare = func;
    poke.alpha_threshold = threshold;
}
void GXPokeAlphaRead(GXAlphaReadMode mode) { poke.alpha_read = mode; }
void GXPokeAlphaUpdate(GXBool doUpdate) { poke.alpha_update = doUpdate; }
void GXPokeBlendMode(GXBlendMode, GXBlendFactor, GXBlendFactor, GXLogicOp) {}
void GXPokeColorUpdate(GXBool doUpdate) { poke.color_update = doUpdate; }
void GXPokeDither(GXBool doDither) { poke.dither = doDither; }
void GXPokeDstAlpha(GXBool, u8) {}
void GXPokeZMode(GXBool, GXCompare, GXBool) {}

void __GXPEInit() {
    OSInitThreadQueue(&finish_queue);
    GpuEvents events;
    events.draw_done = raise_finish;
    events.token = raise_token;
    set_gpu_events(events);
}

}

static_assert(sizeof(GXTexObj) >= sizeof(GXTexObjPriv), "GXTexObj must hold the SDK's private texture object");
static_assert(sizeof(GXTlutObj) >= sizeof(GXTlutObjPriv), "GXTlutObj must hold the SDK's private TLUT object");
static_assert(sizeof(GXLightObj) >= sizeof(GXLightObjPriv), "GXLightObj must hold the SDK's private light object");
static_assert(sizeof(GXTexRegion) >= sizeof(GXTexRegionPriv), "GXTexRegion must hold the SDK's private region");
