#ifndef __HOMECHIPS_H__
#define __HOMECHIPS_H__

// Sound chips of Atari's and Commodore's machines that the VGM format has no place for. Added for Retro Tracks: their clocks
// stand at 0x100 and up in a file's head, their registers are written with commands of their own (vgmplayer_cmdhandler.cpp).

#include "../EmuStructs.h"

extern const DEV_DECL sndDev_TIA;	// Atari 2600, 7800: registers 0x15-0x1A
extern const DEV_DECL sndDev_SID;	// Commodore 64: registers 0x00-0x18
extern const DEV_DECL sndDev_VIC20;	// Commodore VIC-20: registers 0x0A-0x0E

#endif	// __HOMECHIPS_H__
