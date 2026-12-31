// license:AGPL-3.0-only
// The sound of Atari's TIA (2600, 7800), written for Retro Tracks from what is known of the chip:
// each of its two voices has a counter (AUDF, 1 to 32 steps of the line's half) that moves a five-bit shift register; what that
// shows decides whether the voice's own part moves: a flip-flop, a four-bit or a nine-bit shift register, or the five-bit one.

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include "../../stdtype.h"
#include "../EmuStructs.h"
#include "../SoundDevs.h"
#include "../EmuCores.h"
#include "../snddef.h"
#include "../EmuHelper.h"
#include "homechips.h"

typedef struct _tia_voice
{
	UINT8 control, divider, volume;	// AUDC, AUDF, AUDV
	UINT8 out;
	UINT16 count;
	UINT8 five;			// where the five-bit register is, 0-30
	UINT8 four;			// 0-14
	UINT16 nine;			// 0-510
} tia_voice;

typedef struct _tia_state
{
	DEV_DATA _devData;
	tia_voice voice[2];
	UINT8 four[15], five[31], nine[511];
	double level, before;		// what stands still is no sound
	UINT32 rate;
	UINT8 mute;
} tia_state;

static void tia_poly(UINT8* out, int size, int bits, int tap)
{
	UINT32 r = (1u << bits) - 1;
	int i;
	for (i = 0; i < size; i ++)
	{
		out[i] = r & 1;
		r = (r >> 1) | (((r ^ (r >> tap)) & 1) << (bits - 1));
	}
}

static void tia_reset(void* chip)
{
	tia_state* s = (tia_state*)chip;
	memset(s->voice, 0, sizeof(s->voice));
	s->level = s->before = 0.0;
}

static UINT8 tia_start(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf)
{
	tia_state* s = (tia_state*)calloc(1, sizeof(tia_state));
	if (s == NULL)
		return 0xFF;
	tia_poly(s->four, 15, 4, 1);
	tia_poly(s->five, 31, 5, 2);
	tia_poly(s->nine, 511, 9, 4);
	s->rate = cfg->clock / 114;	// (the picture's clock; two steps in each of its lines)
	tia_reset(s);
	s->_devData.chipInf = s;
	INIT_DEVINF(retDevInf, &s->_devData, s->rate, NULL);
	return 0x00;
}

static void tia_stop(void* chip)
{
	free(chip);
}

static void tia_step(const tia_state* s, tia_voice* v)
{
	const UINT8 c = v->control & 15;
	const UINT16 every = (UINT16)((v->divider & 31) + 1) * ((c & 12) == 12 ? 3 : 1);
	if (c == 0 || c == 11)
	{
		v->out = 1;	// (held up: only its volume is heard)
		return;
	}
	if (++ v->count < every)
		return;
	v->count = 0;
	v->five = (UINT8)((v->five + 1) % 31);
	if ((c & 2) && ((c & 1) ? !s->five[v->five] : (v->five != 0 && v->five != 18)))
		return;
	if (c & 4)
		v->out ^= 1;
	else if (c == 8)
		v->nine = (UINT16)((v->nine + 1) % 511), v->out = s->nine[v->nine];
	else if (c & 8)
		v->out = (c & 2) ? (UINT8)(v->out ^ 1) : s->five[v->five];
	else
		v->four = (UINT8)((v->four + 1) % 15), v->out = s->four[v->four];
}

static void tia_update(void* chip, UINT32 samples, DEV_SMPL** outputs)
{
	tia_state* s = (tia_state*)chip;
	UINT32 i;
	for (i = 0; i < samples; i ++)
	{
		int mix = 0, k;
		for (k = 0; k < 2; k ++)
		{
			tia_step(s, &s->voice[k]);
			if (!((s->mute >> k) & 1) && s->voice[k].out)
				mix += s->voice[k].volume & 15;
		}
		s->level = mix - s->before + s->level * 0.9985;
		s->before = mix;
		outputs[0][i] = outputs[1][i] = (DEV_SMPL)(s->level * 700.0);
	}
}

static void tia_write(void* chip, UINT8 offset, UINT8 data)
{
	tia_state* s = (tia_state*)chip;
	switch (offset)
	{
	case 0x15: case 0x16: s->voice[offset - 0x15].control = data & 15; break;
	case 0x17: case 0x18: s->voice[offset - 0x17].divider = data & 31; break;
	case 0x19: case 0x1A: s->voice[offset - 0x19].volume = data & 15; break;
	}
}

static void tia_mute(void* chip, UINT32 mask)
{
	((tia_state*)chip)->mute = (UINT8)mask;
}

static DEVDEF_RWFUNC tiaFunc[] =
{
	{RWF_REGISTER | RWF_WRITE, DEVRW_A8D8, 0, tia_write},
	{RWF_CHN_MUTE | RWF_WRITE, DEVRW_ALL, 0, tia_mute},
	{0x00, 0x00, 0, NULL}
};

static UINT8 tia_begin(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf);

static DEV_DEF tiaDef =
{
	"TIA", "Retro Tracks", FCC_MAME,
	tia_begin, tia_stop, tia_reset, tia_update,
	NULL, tia_mute, NULL, NULL, NULL, NULL,
	tiaFunc
};

static UINT8 tia_begin(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf)
{
	const UINT8 ret = tia_start(cfg, retDevInf);
	if (!ret)
		retDevInf->devDef = &tiaDef;
	return ret;
}

static const char* tia_name(const DEV_GEN_CFG* devCfg) { return "TIA"; }
static UINT16 tia_channels(const DEV_GEN_CFG* devCfg) { return 2; }
static const char** no_names(const DEV_GEN_CFG* devCfg) { return NULL; }
static const DEVLINK_IDS* no_links(const DEV_GEN_CFG* devCfg) { return NULL; }

const DEV_DECL sndDev_TIA = {DEVID_TIA, tia_name, tia_channels, no_names, no_links, {&tiaDef, NULL}};

// --- The SID of the Commodore 64 (6581), written for Retro Tracks from its data sheet and from what people have measured ---
// Three voices, each a 24-bit counter that is shown as a triangle, a saw, a pulse or noise and shaped by an envelope; any of
// them may go through a filter that sweeps from about 220 Hz to 18 kHz. A step in the volume is heard as well: many games
// played samples that way.

#include <math.h>

#define SID_RING	512	// quarter steps kept for the way down to the player's rate
#define SID_PHASES	32
#define SID_TAPS	96

typedef struct _sid_voice
{
	UINT32 at, step;
	UINT32 noise;
	UINT16 pulse;
	UINT16 shown;		// what the wave stood at last
	UINT8 control, ad, sr;
	UINT8 stage;		// 0 attack, 1 decay and sustain, 2 release
	UINT8 level, asleep;
	UINT16 count;		// 15 bits; meets its goal or goes all the way around
	UINT8 slow;
	UINT8 rose;		// its counter's top bit went up in this step
} sid_voice;

typedef struct _sid_state
{
	DEV_DATA _devData;
	sid_voice voice[3];
	UINT16 cutoff;
	UINT8 routing, volume;
	UINT8 mute;
	double low, band;
	double still;		// what stands still is no sound
	UINT8 begun;		// the volume was set once (that first time is not heard)
	double gather;
	int gathered;
	float ring[SID_RING * 2];
	int put;
	double clock, rate;	// quarter steps a second, samples a second
	double due;		// quarter steps until the next sample
	float taps[SID_PHASES + 1][SID_TAPS];
	float sweep[2048];
} sid_state;

static const UINT16 sid_rates[16] = {9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251};

static void sid_reset(void* chip)
{
	sid_state* s = (sid_state*)chip;
	int v;
	memset(s->voice, 0, sizeof(s->voice));
	for (v = 0; v < 3; v ++)
		s->voice[v].noise = 0x7FFFF8, s->voice[v].stage = 2, s->voice[v].asleep = 1;
	s->cutoff = 0;
	s->routing = s->volume = s->begun = 0;
	s->low = s->band = s->still = s->gather = 0.0;
	s->gathered = 0;
	memset(s->ring, 0, sizeof(s->ring));
	s->put = 0;
	s->due = SID_TAPS;
}

static UINT8 sid_start(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf)
{
	static const double PI = 3.14159265358979323846;
	sid_state* s = (sid_state*)calloc(1, sizeof(sid_state));
	UINT32 rate = cfg->smplRate;
	int p, i;
	if (s == NULL)
		return 0xFF;
	if (rate < 22050 || rate > 96000)
		rate = 44100;
	s->clock = cfg->clock / 4.0;
	s->rate = rate;
	for (p = 0; p <= SID_PHASES; p ++)
	{
		const double edge = (rate < 44100 ? rate * 0.45 : 20000.0) / s->clock;	// (of the quarter steps' rate)
		double sum = 0.0;
		for (i = 0; i < SID_TAPS; i ++)
		{
			const double x = i - (SID_TAPS / 2 - 1) - (double)p / SID_PHASES;
			const double w = 0.42 + 0.5 * cos(2 * PI * x / SID_TAPS) + 0.08 * cos(4 * PI * x / SID_TAPS);
			const double y = x == 0.0 ? 2 * edge : sin(2 * PI * edge * x) / (PI * x);
			s->taps[p][i] = (float)(y * w);
			sum += y * w;
		}
		for (i = 0; i < SID_TAPS; i ++)
			s->taps[p][i] = (float)(s->taps[p][i] / sum);
	}
	for (i = 0; i < 2048; i ++)
	{
		const double hertz = 200.0 + 18000.0 / (1.0 + exp((1180.0 - i) / 190.0));
		s->sweep[i] = (float)(2 * sin(PI * hertz / s->clock));
	}
	sid_reset(s);
	s->_devData.chipInf = s;
	INIT_DEVINF(retDevInf, &s->_devData, rate, NULL);
	return 0x00;
}

static void sid_stop(void* chip)
{
	free(chip);
}

static void sid_envelope(sid_voice* v)
{
	const UINT8 pace = v->stage == 0 ? v->ad >> 4 : v->stage == 1 ? v->ad & 15 : v->sr & 15;
	UINT8 every = 1;
	v->count = (UINT16)((v->count + 1) & 0x7FFF);
	if (v->count != sid_rates[pace])
		return;
	v->count = 0;
	if (v->stage)
	{
		// (Falling, it gets slower and slower.)
		every = v->level > 93 ? 1 : v->level > 54 ? 2 : v->level > 26 ? 4 : v->level > 14 ? 8 : v->level > 6 ? 16 : 30;
		if (++ v->slow < every)
			return;
	}
	v->slow = 0;
	if (v->asleep)
		return;
	if (v->stage == 0)
	{
		if (++ v->level == 0xFF)
			v->stage = 1;
	}
	else if (v->stage == 2 || v->level != (v->sr >> 4) * 17)
	{
		if (v->level && -- v->level == 0)
			v->asleep = 1;
	}
}

static UINT16 sid_wave(sid_voice* v, const sid_voice* before)
{
	const UINT8 kind = v->control >> 4;
	UINT16 out = 0xFFF;
	if (!kind)
		return v->shown;	// (nothing chosen: it stays where it was)
	if (kind & 1)
	{
		const UINT32 top = (v->at ^ ((v->control & 4) ? before->at : 0)) & 0x800000;
		out &= (UINT16)(((top ? ~v->at : v->at) >> 11) & 0xFFE);
	}
	if (kind & 2)
		out &= (UINT16)(v->at >> 12);
	if (kind & 4)
		out &= ((v->control & 8) || (v->at >> 12) >= v->pulse) ? 0xFFF : 0;
	if (kind & 8)
	{
		const UINT32 n = v->noise;
		out &= (UINT16)(((n >> 9) & 0x800) | ((n >> 8) & 0x400) | ((n >> 5) & 0x200) | ((n >> 3) & 0x100) | ((n >> 2) & 0x80) | ((n << 1) & 0x40) | ((n << 3) & 0x20) | ((n << 4) & 0x10));
	}
	if ((kind & 3) && (kind & (kind - 1)))
		out &= (UINT16)(out << 1);	// (two at once pull each other down)
	return v->shown = out;
}

static void sid_step(sid_state* s, double* through, double* past)
{
	int k;
	*through = *past = 0.0;
	for (k = 0; k < 3; k ++)
	{
		sid_voice* v = &s->voice[k];
		const UINT32 was = v->at;
		sid_envelope(v);
		v->rose = 0;
		if (v->control & 8)
		{
			v->at = 0;
			v->noise = 0x7FFFF8;
			continue;
		}
		v->at = (v->at + v->step) & 0xFFFFFF;
		v->rose = !(was & 0x800000) && (v->at & 0x800000);
		if (!(was & 0x080000) && (v->at & 0x080000))
			v->noise = ((v->noise << 1) | (((v->noise >> 22) ^ (v->noise >> 17)) & 1)) & 0x7FFFFF;
	}
	for (k = 0; k < 3; k ++)
		if ((s->voice[k].control & 2) && s->voice[(k + 2) % 3].rose)
			s->voice[k].at = 0;
	for (k = 0; k < 3; k ++)
	{
		const double x = ((int)sid_wave(&s->voice[k], &s->voice[(k + 2) % 3]) - 0x800) * s->voice[k].level / 255.0;
		if ((s->mute >> k) & 1)
			continue;
		if ((s->routing >> k) & 1)
			*through += x;
		else if (k < 2 || !(s->volume & 0x80))
			*past += x;
	}
}

static void sid_quarter(sid_state* s)
{
	const double sharp = 1.0 / (0.707 + (s->routing >> 4) / 15.0), w = s->sweep[s->cutoff & 0x7FF];
	double through = 0.0, past = 0.0, high, out;
	int i;
	for (i = 0; i < 4; i ++)
	{
		double a, b;
		sid_step(s, &a, &b);
		through += a, past += b;
	}
	through /= 4, past /= 4;
	s->low += w * s->band;
	high = through - s->low - sharp * s->band;
	s->band += w * high;
	out = past;
	if (s->volume & 0x10) out += s->low;
	if (s->volume & 0x20) out += s->band;
	if (s->volume & 0x40) out += high;
	// (The voices do not swing around nothing: that is why a step of the volume is heard.)
	out = (out + 2400.0) * (s->volume & 15) / 15.0;
	if (!s->begun && (s->volume & 15))
		s->begun = 1, s->still = out;
	s->still += (out - s->still) * (100.0 / s->clock);	// (16 Hz)
	out -= s->still;
	s->ring[s->put] = s->ring[s->put + SID_RING] = (float)out;
	s->put = (s->put + 1) & (SID_RING - 1);
}

static void sid_update(void* chip, UINT32 samples, DEV_SMPL** outputs)
{
	sid_state* s = (sid_state*)chip;
	UINT32 n;
	for (n = 0; n < samples; n ++)
	{
		double part, sum = 0.0;
		const float *x, *a, *b;
		int phase, i;
		while (s->due >= 1.0)
			sid_quarter(s), s->due -= 1.0;
		part = s->due * SID_PHASES;
		phase = (int)part;
		part -= phase;
		x = s->ring + ((s->put - SID_TAPS) & (SID_RING - 1));
		a = s->taps[phase], b = s->taps[phase + 1];
		for (i = 0; i < SID_TAPS; i ++)
			sum += x[i] * (a[i] + (b[i] - a[i]) * part);
		s->due += s->clock / s->rate;
		sum *= 1.5;
		outputs[0][n] = outputs[1][n] = (DEV_SMPL)sum;
	}
}

static void sid_write(void* chip, UINT8 offset, UINT8 data)
{
	sid_state* s = (sid_state*)chip;
	if (offset < 0x15)
	{
		sid_voice* v = &s->voice[offset / 7];
		switch (offset % 7)
		{
		case 0: v->step = (v->step & 0xFF00) | data; break;
		case 1: v->step = (v->step & 0x00FF) | ((UINT32)data << 8); break;
		case 2: v->pulse = (UINT16)((v->pulse & 0xF00) | data); break;
		case 3: v->pulse = (UINT16)((v->pulse & 0x0FF) | ((data & 15) << 8)); break;
		case 4:
			if ((data & 1) && !(v->control & 1))
				v->stage = 0, v->asleep = 0;
			else if (!(data & 1) && (v->control & 1))
				v->stage = 2;
			v->control = data;
			break;
		case 5: v->ad = data; break;
		case 6: v->sr = data; break;
		}
		return;
	}
	switch (offset)
	{
	case 0x15: s->cutoff = (UINT16)((s->cutoff & 0x7F8) | (data & 7)); break;
	case 0x16: s->cutoff = (UINT16)((s->cutoff & 7) | (data << 3)); break;
	case 0x17: s->routing = data; break;
	case 0x18: s->volume = data; break;
	}
}

static void sid_mute(void* chip, UINT32 mask)
{
	((sid_state*)chip)->mute = (UINT8)mask;
}

static DEVDEF_RWFUNC sidFunc[] =
{
	{RWF_REGISTER | RWF_WRITE, DEVRW_A8D8, 0, sid_write},
	{RWF_CHN_MUTE | RWF_WRITE, DEVRW_ALL, 0, sid_mute},
	{0x00, 0x00, 0, NULL}
};

static UINT8 sid_begin(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf);

static DEV_DEF sidDef =
{
	"SID", "Retro Tracks", FCC_MAME,
	sid_begin, sid_stop, sid_reset, sid_update,
	NULL, sid_mute, NULL, NULL, NULL, NULL,
	sidFunc
};

static UINT8 sid_begin(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf)
{
	const UINT8 ret = sid_start(cfg, retDevInf);
	if (!ret)
		retDevInf->devDef = &sidDef;
	return ret;
}

static const char* sid_name(const DEV_GEN_CFG* devCfg) { return "SID"; }
static UINT16 sid_channels(const DEV_GEN_CFG* devCfg) { return 3; }

const DEV_DECL sndDev_SID = {DEVID_SID, sid_name, sid_channels, no_names, no_links, {&sidDef, NULL}};

// --- The picture chip of the VIC-20 (6560, 6561), written for Retro Tracks from its data sheet and from what people have measured ---
// Three voices, each an eight-step shift register that is fed with the opposite of what falls out of it, a sixteenth, an eighth
// and a quarter of the processor's clock over their number, and one that is moved on by a noise register; one loudness for all of them. What
// falls out of the register while its voice is off stays silent, so a voice that is switched on again quickly sounds different.

typedef struct _vic_state
{
	DEV_DATA _devData;
	UINT8 reg[4], shift[4];		// 900A-900D
	int count[4];			// in halves of the processor's clock
	UINT16 noise;
	UINT8 volume, mute;
	double level, before, soft, step;
} vic_state;

#define VIC_STEPS	8		// (two clocks each: a sample is sixteen)

static void vic_reset(void* chip)
{
	vic_state* s = (vic_state*)chip;
	memset(s->reg, 0, sizeof(s->reg));
	memset(s->shift, 0, sizeof(s->shift));
	memset(s->count, 0, sizeof(s->count));
	s->noise = 0xFFFF;
	s->volume = 0;
	s->level = s->before = s->soft = 0.0;
}

static UINT8 vic_start(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf)
{
	vic_state* s = (vic_state*)calloc(1, sizeof(vic_state));
	const UINT32 rate = cfg->clock / (2 * VIC_STEPS);
	if (s == NULL)
		return 0xFF;
	s->step = 1.0 / (1.0 + rate * 0.0001);	// (a resistor of 1 kOhm and a capacitor of 100 nF at the way out)
	vic_reset(s);
	s->_devData.chipInf = s;
	INIT_DEVINF(retDevInf, &s->_devData, rate, NULL);
	return 0x00;
}

static void vic_stop(void* chip)
{
	free(chip);
}

static void vic_step(vic_state* s, int k)
{
	const UINT8 on = s->reg[k] >> 7;
	int steps = 127 - (s->reg[k] & 127);
	if (-- s->count[k] > 0)
		return;
	s->count[k] = (steps ? steps : 128) << (3 - k);
	if (k == 3)
	{
		const UINT16 r = s->noise;
		const UINT8 fed = ((r >> 3) ^ (r >> 12) ^ (r >> 14) ^ (r >> 15)) & 1;
		s->noise = (UINT16)((r << 1) | (on ? fed : 1));	// (while it is off it fills with ones)
		if ((r & 1) || !(s->noise & 1))	// (only when a one follows a nought)
			return;
	}
	s->shift[k] = (UINT8)((s->shift[k] << 1) | (!(s->shift[k] >> 7) & on));
}

static void vic_update(void* chip, UINT32 samples, DEV_SMPL** outputs)
{
	vic_state* s = (vic_state*)chip;
	UINT32 i;
	for (i = 0; i < samples; i ++)
	{
		int sum = 0, n, k;
		double now;
		for (n = 0; n < VIC_STEPS; n ++)
		{
			for (k = 0; k < 4; k ++)
			{
				vic_step(s, k);
				if (!((s->mute >> k) & 1))
					sum += s->shift[k] & 1;
			}
		}
		now = (double)sum * s->volume / VIC_STEPS;
		s->soft += (now - s->soft) * s->step;
		s->level = s->soft - s->before + s->level * 0.9995;	// (what stands still is no sound)
		s->before = s->soft;
		outputs[0][i] = outputs[1][i] = (DEV_SMPL)(s->level * 420.0);
	}
}

static void vic_write(void* chip, UINT8 offset, UINT8 data)
{
	vic_state* s = (vic_state*)chip;
	if (offset >= 0x0A && offset <= 0x0D)
		s->reg[offset - 0x0A] = data;
	else if (offset == 0x0E)
		s->volume = data & 15;
}

static void vic_mute(void* chip, UINT32 mask)
{
	((vic_state*)chip)->mute = (UINT8)mask;
}

static DEVDEF_RWFUNC vicFunc[] =
{
	{RWF_REGISTER | RWF_WRITE, DEVRW_A8D8, 0, vic_write},
	{RWF_CHN_MUTE | RWF_WRITE, DEVRW_ALL, 0, vic_mute},
	{0x00, 0x00, 0, NULL}
};

static UINT8 vic_begin(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf);

static DEV_DEF vicDef =
{
	"VIC-20", "Retro Tracks", FCC_MAME,
	vic_begin, vic_stop, vic_reset, vic_update,
	NULL, vic_mute, NULL, NULL, NULL, NULL,
	vicFunc
};

static UINT8 vic_begin(const DEV_GEN_CFG* cfg, DEV_INFO* retDevInf)
{
	const UINT8 ret = vic_start(cfg, retDevInf);
	if (!ret)
		retDevInf->devDef = &vicDef;
	return ret;
}

static const char* vic_name(const DEV_GEN_CFG* devCfg) { return "VIC-20"; }
static UINT16 vic_channels(const DEV_GEN_CFG* devCfg) { return 4; }

const DEV_DECL sndDev_VIC20 = {DEVID_VIC20, vic_name, vic_channels, no_names, no_links, {&vicDef, NULL}};
