/*
 * sid.h - Nachbildung des Tonchips SID 6581 der CBM 500/600/700
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SID_H
#define SID_H

#define SID_REGS  25
#define SID_CLOCK 1000000       /* Takt in Hz wie CBM 600/700 */
#define SID_RATE  44100         /* Abtastwerte je Sekunde */

struct sid_voice {
	unsigned freq, pw;              /* 16 und 12 Bit */
	unsigned char ctrl, ad, sr;
	unsigned acc;                   /* 24 Bit */
	unsigned noise;                 /* Schieberegister, 23 Bit */
	int synced;                     /* Ueberlauf in diesem Schritt */
	enum { SID_ATTACK, SID_DECAY, SID_RELEASE } state;
	unsigned level;                 /* Huellkurve 0 bis 255 */
	unsigned rate, expo;            /* Zaehler */
	int hold;                       /* Huellkurve steht auf 0 */
};

struct sid {
	unsigned char reg[SID_REGS];
	struct sid_voice v[3];
	double low, band, f, damp;      /* Filter */
	double dc;                      /* gegen Knacken: Gleichanteil */
	unsigned clocks;                /* Bruchteile der Takte je Schritt */
};

void sid_reset(struct sid *s);
void sid_write(struct sid *s, unsigned reg, unsigned val);
void sid_render(struct sid *s, short *out, unsigned n);

#endif
