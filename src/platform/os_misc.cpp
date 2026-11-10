// Remaining SDK services: processor registers, exception context, the IPL ROM
// font, serial (controller port) probing and the Game Boy Advance link.
#include "platform/guest_cpu.hpp"

#include "Dolphin/os.h"
#include "Dolphin/OS/OSFont.h"
#include "Dolphin/OS/OSSerial.h"
#include "Dolphin/gba.h"

#include <cstdio>
#include <cstring>

extern "C" {

// The floating-point exceptions the game enabled; natively none trap.
u32 __OSFpscrEnableBits = 0;

void OSInit() {}

// JUTException reads these to describe the faulting thread; the port's crash
// report comes from its signal handler instead.
static OSContext current_context;
OSContext* OSGetCurrentContext() { return &current_context; }
void OSFillFPUContext(OSContext*) {}
u32 OSGetStackPointer() {
    return static_cast<u32>(reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)));
}

static OSErrorHandler error_handlers[OS_ERROR_MAX];
OSErrorHandler OSSetErrorHandler(OSError error, OSErrorHandler handler) {
    if (error >= OS_ERROR_MAX) return nullptr;
    OSErrorHandler previous = error_handlers[error];
    error_handlers[error] = handler;
    return previous;
}

// Memory protection only traps stray writes on development hardware.
void OSProtectRange(u32, void*, u32, u32) {}
void OSSetSaveRegion(void*, void*) {}

// Hardware implementation registers (write-gather pipe, locked cache) have no
// native counterpart; the values read are the reset defaults.
u32 PPCMfhid2() { return 0; }
void PPCMthid2(u32) {}
u32 PPCMfmsr() { return 0x8000; }  // MSR[EE]
void PPCMtmsr(u32) {}
void PPCMtwpar(u32) {}
void PPCSync() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void LCEnable() {}
void LCDisable() {}

// The game reads controller ports only through PAD; probing reports a standard
// controller on port 1 and nothing elsewhere.
u32 SIProbe(s32 chan) { return chan == 0 ? SI_GC_CONTROLLER : SI_ERROR_NO_RESPONSE; }

// No Game Boy Advance is connected (the e-Reader card screen asks for one).
void GBAInit() {}
int GBAGetStatus(s32, u8*) { return 1; }  // GBA_NOT_READY
int GBAReset(s32, u8*) { return 1; }
int GBARead(s32, u8*, u8*) { return 1; }
int GBAWrite(s32, u8*, u8*) { return 1; }

u16 OSGetFontEncode() { return OS_FONT_ENCODE_ANSI; }

// The IPL ROM's ANSI font is console firmware the port does not have. The
// header describes the ROM font's geometry (24x24 cells, 512x512 I4 sheets) so
// JUTRomFont lays text out as on the console; the sheets are blank. The game
// draws with this font only for disc errors, which cannot occur here.
BOOL OSInitFont(OSFontHeader* font) {
    static bool reported = false;
    if (!reported) {
        reported = true;
        std::printf("p2: IPL ROM font unavailable; disc-error text would draw blank\n");
    }
    std::memset(font, 0, OS_FONT_SIZE_ANSI);
    font->fontType = OS_FONT_ENCODE_ANSI;
    font->firstChar = 0x20;
    font->lastChar = 0xff;
    font->invalChar = 0x20;
    font->ascent = 18;
    font->descent = 6;
    font->width = 24;
    font->leading = 2;
    font->cellWidth = 24;
    font->cellHeight = 24;
    font->sheetFormat = 0;  // GX_TF_I4
    font->sheetColumn = 21;
    font->sheetRow = 21;
    font->sheetWidth = 512;
    font->sheetHeight = 512;
    font->sheetSize = 512 * 512 / 2;
    font->widthTable = sizeof(OSFontHeader);
    font->sheetImage = (sizeof(OSFontHeader) + 224 + 31) & ~31u;
    font->sheetFullSize = font->sheetSize;
    auto* widths = reinterpret_cast<u8*>(font) + font->widthTable;
    std::memset(widths, 12, 224);
    return TRUE;
}

static u32 glyph_index(const char*& string) {
    const unsigned char c = static_cast<unsigned char>(*string);
    if (c) ++string;
    return c < 0x20 ? 0 : c - 0x20;
}

static OSFontHeader* font_header = nullptr;

char* OSGetFontTexture(const char* string, void** image, s32* x, s32* y, s32* width) {
    // JUTRomFont passes the header it gave OSInitFont through its own pointer;
    // the console SDK keeps it internally. Glyphs are blank, so any sheet works.
    static u8 blank_sheet[512 * 512 / 2] __attribute__((aligned(32)));
    const u32 index = glyph_index(string);
    *image = blank_sheet;
    *x = s32(index % 21) * 24;
    *y = s32(index / 21) * 24;
    if (width) *width = 12;
    (void)font_header;
    return const_cast<char*>(string);
}

char* OSGetFontWidth(const char* string, s32* width) {
    glyph_index(string);
    if (width) *width = 12;
    return const_cast<char*>(string);
}

}
