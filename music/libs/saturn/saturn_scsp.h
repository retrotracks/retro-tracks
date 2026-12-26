// The Saturn's sound chip (Yamaha SCSP) for the Saturn music player, gamemusic/saturn_music.cpp. A copy of libvgm's
// MAME SCSP (BSD-3-Clause, ElSemi, R. Belmont, kingshriek) with the parts a sound CPU needs put back: its timers,
// interrupts to the 68000, sound memory DMA, and the master volume. See CHANGES-HERE.txt.
#ifndef SATURN_SCSP_H
#define SATURN_SCSP_H
#include "stdtype.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef void (*satscsp_irq_fn)(void *param, int level);
void *satscsp_create(void);
void satscsp_destroy(void *chip);
UINT8 *satscsp_ram(void *chip);   // 512 KB, in the 68000's byte order
void satscsp_set_irq(void *chip, satscsp_irq_fn cb, void *param);
void satscsp_use_dsp(void *chip, int on);
UINT16 satscsp_r16(void *chip, UINT32 addr);   // addr: 0x000-0xEE3 (the 68000 sees them at 0x100000)
void satscsp_w16(void *chip, UINT32 addr, UINT16 val);
UINT8 satscsp_r8(void *chip, UINT32 addr);
void satscsp_w8(void *chip, UINT32 addr, UINT8 val);
void satscsp_render(void *chip, INT32 *left, INT32 *right, UINT32 samples);   // 44,100 a second; timers run along
int satscsp_slots_playing(void *chip);
#ifdef __cplusplus
}
#endif
#endif
