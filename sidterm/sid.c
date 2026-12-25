/*
 * sid.c - Nachbildung des Tonchips SID 6581
 *
 * Eigene Umsetzung nach dem Datenblatt: drei Stimmen mit Dreieck,
 * Saegezahn, Puls und Rauschen, Synchronisation, Ringmodulation,
 * Huellkurven, Filter und Lautstaerke. Die Eigenheiten einzelner Chips
 * (verzerrendes Filter, gemischte Wellenformen) sind nur angenaehert.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <math.h>
#include <string.h>

#include "sid.h"

#define OVER 4                  /* Schritte je Abtastwert */

enum { GATE = 1, SYNC = 2, RING = 4, TEST = 8, TRI = 16, SAW = 32, PULSE = 64, NOISE = 128 };

/* Takte je Stufe der Huellkurve; Anstieg 0-255, Abfall dreimal so lang */
static const unsigned periods[16] = {
	9, 32, 63, 95, 149, 220, 267, 313, 392, 977, 1954, 3126, 3907, 11720, 19532, 31251
};

static void set_filter(struct sid *s)
{
	unsigned fc = (s->reg[21] & 7u) | (unsigned)s->reg[22] << 3;
	double hz = 30 + fc * 5.8;      /* 30 Hz bis 12 kHz nach Datenblatt */

	s->f = 2 * sin(3.14159265358979 * hz / (SID_RATE * (double)OVER));
	s->damp = 1.4 - (s->reg[23] >> 4) * 0.075;      /* 1/Guete */
}

void sid_reset(struct sid *s)
{
	double dc = s->dc;
	int i;

	memset(s, 0, sizeof *s);
	s->dc = dc;
	for (i = 0; i < 3; i++) {
		s->v[i].noise = 0x7ffff8;
		s->v[i].state = SID_RELEASE;
		s->v[i].hold = 1;
	}
	set_filter(s);
}

void sid_write(struct sid *s, unsigned reg, unsigned val)
{
	struct sid_voice *v;

	if (reg >= SID_REGS)
		return;
	val &= 0xff;
	s->reg[reg] = (unsigned char)val;
	if (reg >= 21) {
		set_filter(s);
		return;
	}
	v = &s->v[reg / 7];
	switch (reg % 7) {
	case 0: v->freq = (v->freq & 0xff00) | val; break;
	case 1: v->freq = (v->freq & 0x00ff) | val << 8; break;
	case 2: v->pw = (v->pw & 0xf00) | val; break;
	case 3: v->pw = (v->pw & 0x0ff) | (val & 15) << 8; break;
	case 4:
		if ((val & GATE) && !(v->ctrl & GATE)) {
			v->state = SID_ATTACK;
			v->hold = 0;
			v->rate = 0;            /* der Chip verzoegert hier manchmal */
		} else if (!(val & GATE) && (v->ctrl & GATE))
			v->state = SID_RELEASE;
		if (val & TEST) {
			v->acc = 0;
			v->noise = 0x7ffff8;
		}
		v->ctrl = (unsigned char)val;
		break;
	case 5: v->ad = (unsigned char)val; break;
	case 6: v->sr = (unsigned char)val; break;
	}
}

static unsigned expo_period(unsigned level)
{
	return level > 93 ? 1 : level > 54 ? 2 : level > 26 ? 4 :
	       level > 14 ? 8 : level > 6 ? 16 : 30;
}

static void envelope(struct sid_voice *v, unsigned clocks)
{
	unsigned n;

	if (v->hold)
		return;
	v->rate += clocks;
	for (;;) {
		n = v->state == SID_ATTACK ? v->ad >> 4 :
		    v->state == SID_DECAY ? v->ad & 15 : v->sr & 15;
		if (v->rate < periods[n])
			return;
		v->rate -= periods[n];
		if (v->state == SID_ATTACK) {
			v->expo = 0;
			if (v->level < 255)
				v->level++;
			if (v->level == 255)
				v->state = SID_DECAY;
			continue;
		}
		if (++v->expo < expo_period(v->level))
			continue;
		v->expo = 0;
		if (v->state == SID_DECAY && v->level <= (v->sr >> 4) * 17u)
			continue;               /* Haltepegel */
		if (v->level)
			v->level--;
		if (!v->level && v->state == SID_RELEASE) {
			v->hold = 1;
			return;
		}
	}
}

static void oscillator(struct sid_voice *v, unsigned clocks)
{
	unsigned old = v->acc, next;

	v->synced = 0;
	if (v->ctrl & TEST)
		return;
	next = old + v->freq * clocks;
	v->acc = next & 0xffffff;
	v->synced = !(old & 0x800000) && (v->acc & 0x800000);
	/* Rauschen: ein Schritt je Wechsel von Bit 19 auf 1 */
	for (next = (next + 0x80000) >> 20, old = (old + 0x80000) >> 20; old != next; old++)
		v->noise = (v->noise << 1 | ((v->noise >> 22 ^ v->noise >> 17) & 1)) & 0x7fffff;
}

/* 12 Bit */
static unsigned wave(const struct sid_voice *v, const struct sid_voice *from)
{
	unsigned w = 0xfff, a, n = v->noise;

	if (!(v->ctrl & 0xf0))
		return 0x800;
	if (v->ctrl & TRI) {
		a = v->acc;
		if ((v->ctrl & RING ? a ^ from->acc : a) & 0x800000)
			a = ~a;
		w &= a >> 11 & 0xfff;
	}
	if (v->ctrl & SAW)
		w &= v->acc >> 12;
	if (v->ctrl & PULSE)
		w &= (v->ctrl & TEST) || (v->acc >> 12) >= v->pw ? 0xfff : 0;
	if (v->ctrl & NOISE)
		w &= (n >> 20 & 1) << 11 | (n >> 18 & 1) << 10 | (n >> 14 & 1) << 9 |
		     (n >> 11 & 1) << 8 | (n >> 9 & 1) << 7 | (n >> 5 & 1) << 6 |
		     (n >> 2 & 1) << 5 | (n & 1) << 4;
	return w;
}

void sid_render(struct sid *s, short *out, unsigned n)
{
	unsigned mode = s->reg[24], route = s->reg[23];
	unsigned o, i, clocks;
	double sum, direct, in, x, high;

	for (; n; n--) {
		sum = 0;
		for (o = 0; o < OVER; o++) {
			s->clocks += SID_CLOCK;
			clocks = s->clocks / (SID_RATE * OVER);
			s->clocks %= SID_RATE * OVER;
			for (i = 0; i < 3; i++) {
				envelope(&s->v[i], clocks);
				oscillator(&s->v[i], clocks);
			}
			for (i = 0; i < 3; i++)
				if ((s->v[i].ctrl & SYNC) && s->v[(i + 2) % 3].synced)
					s->v[i].acc = 0;
			direct = in = 0;
			for (i = 0; i < 3; i++) {
				x = ((int)wave(&s->v[i], &s->v[(i + 2) % 3]) - 0x800) *
				    (double)s->v[i].level;
				if (route >> i & 1)
					in += x;
				else if (i != 2 || !(mode & 0x80))
					direct += x;
			}
			high = in - s->low - s->damp * s->band;
			s->band += s->f * high;
			s->low += s->f * s->band;
			if (mode & 0x10)
				direct += s->low;
			if (mode & 0x20)
				direct += s->band;
			if (mode & 0x40)
				direct += high;
			sum += direct;
		}
		/* drei volle Stimmen: 3 * 2048 * 255 */
		x = sum / OVER * (mode & 15) / 15 * (28000.0 / (3 * 2048 * 255.0));
		s->dc += (x - s->dc) * 0.0007;          /* Hochpass, etwa 5 Hz */
		x -= s->dc;
		*out++ = (short)(x > 32767 ? 32767 : x < -32767 ? -32767 : x);
	}
}
