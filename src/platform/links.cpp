// A controller in port 1 and no Game Boy Advance, which the e-Reader card screen asks for.
#include "Dolphin/gba.h"
#include "Dolphin/OS/OSSerial.h"
#include "Dolphin/os.h"

extern "C" {

u32 SIProbe(s32 chan) { return chan == 0 ? SI_GC_CONTROLLER : SI_ERROR_NO_RESPONSE; }

void GBAInit() {}
int GBAGetStatus(s32, u8*) { return 1; }  // GBA_NOT_READY
int GBAReset(s32, u8*) { return 1; }
int GBARead(s32, u8*, u8*) { return 1; }
int GBAWrite(s32, u8*, u8*) { return 1; }

}
