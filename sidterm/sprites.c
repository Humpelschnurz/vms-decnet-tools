/*
 * sprites.c - Sprites, die ein VMS-Programm mitten im Terminalstrom schickt.
 *
 *   ESC _ V @TTTT <Gruppen> ESC \
 *   ESC _ V R ESC \              alle Sprites weg, alles auf 0
 *
 * TTTT ist dieselbe Uhr wie beim Ton (sound.c). Gruppen, alles hexadezimal:
 *   RRWW            Register RR (00 bis 2E) des VIC-II = WW
 *   MBB und 126 Ziffern     Muster BB: 21 Zeilen zu 3 Byte
 *   PnBB            Sprite n (0 bis 7) zeigt Muster BB
 *
 * Der Textschirm von 80 x 25 Stellen entspricht dem Bild des VIC-II von
 * 320 x 200 Punkten, links oben ist (24, 50). Eine Stelle ist also 4 Punkte
 * breit und 8 hoch, was bei den ueblichen Schriften fast quadratisch ist.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <string.h>

#include "sprites.h"

#define R_MSB    16
#define R_ENABLE 21
#define R_TALL   23
#define R_BEHIND 27
#define R_MULTI  28
#define R_WIDE   29
#define R_COLOR  37             /* zwei gemeinsame, dann je Sprite eine */

#define LEFT 24
#define TOP  50
#define WIDTH  320
#define HEIGHT 200

void spr_reset(struct sprites *s)
{
	memset(s, 0, sizeof *s);
}

int spr_visible(const struct sprites *s)
{
	return s->reg[R_ENABLE] != 0;
}

/* n Hexziffern; <0 = keine */
static int hex(const char *p, unsigned n)
{
	int v = 0;

	for (; n; n--, p++)
		if (*p >= '0' && *p <= '9')
			v = v << 4 | (*p - '0');
		else if (*p >= 'A' && *p <= 'F')
			v = v << 4 | (*p - 'A' + 10);
		else
			return -1;
	return v;
}

int spr_sequence(struct sprites *s, const char *p, unsigned n)
{
	unsigned i = 1, k;
	int v, b;

	if (!n || p[0] != 'V')
		return 0;
	if (n == 2 && p[1] == 'R') {
		spr_reset(s);
		return 1;
	}
	while (i < n) {
		if (p[i] == '@' && i + 5 <= n) {
			i += 5;
		} else if (p[i] == 'P' && i + 4 <= n && (v = hex(p + i + 1, 3)) >= 0 && v < 0x800) {
			s->ptr[v >> 8] = (unsigned char)v;
			i += 4;
		} else if (p[i] == 'M' && i + 129 <= n && (b = hex(p + i + 1, 2)) >= 0) {
			for (k = 0; k < 63; k++)
				if ((v = hex(p + i + 3 + 2 * k, 2)) >= 0)
					s->mem[b][k] = (unsigned char)v;
			i += 129;
		} else if (i + 4 <= n && (v = hex(p + i, 4)) >= 0) {
			if (v >> 8 < SPR_REGS)
				s->reg[v >> 8] = (unsigned char)v;
			i += 4;
		} else
			break;                  /* unbekannt: Rest ueberlesen */
	}
	return 1;
}

static const unsigned colors[16] = {
	0x000000, 0xffffff, 0x9f4e44, 0x6abfc6, 0xa057a3, 0x5cab5e, 0x50459b, 0xc9d487,
	0xa1683c, 0x6d5412, 0xcb7e75, 0x626262, 0x898989, 0x9ae29b, 0x887ecb, 0xadadad
};

/* n Punkte des VIC-II in Bildpunkten, gerundet */
static int scale(int n, int cell, int dots)
{
	n = n * cell * 2 + dots;
	return n >= 0 ? n / (2 * dots) : -((2 * dots - 1 - n) / (2 * dots));
}

static int lower(int a, int b)
{
	return a < b ? a : b;
}

static void draw(const struct sprites *s, int i, const struct spr_image *im)
{
	int bit = 1 << i, x = s->reg[2 * i] + (s->reg[R_MSB] & bit ? 256 : 0);
	int wide = s->reg[R_WIDE] & bit ? 2 : 1, tall = s->reg[R_TALL] & bit ? 2 : 1;
	int x0, y0, x1, y1, px, py, sx, sy, c;
	unsigned own = colors[s->reg[R_COLOR + 2 + i] & 15], rgb;
	const unsigned char *m;
	long at;

	if (x >= 480)
		x -= 504;               /* so viele Punkte hat eine Rasterzeile */
	/* jedes Sprite hat sein eigenes Raster: seine Form bleibt beim Bewegen
	   gleich, auch wenn ein Punkt keine ganze Zahl von Bildpunkten ist */
	x0 = scale(x - LEFT, im->cw, 4);
	y0 = scale(s->reg[2 * i + 1] - TOP, im->ch, 8) + im->oy;
	x1 = lower(lower(x0 + 24 * wide * im->cw / 4, WIDTH / 4 * im->cw), im->w);
	y1 = lower(lower(y0 + 21 * tall * im->ch / 8, im->oy + HEIGHT / 8 * im->ch), im->h);
	for (py = y0 < im->oy ? im->oy : y0; py < y1; py++) {
		sy = (py - y0) * 8 / im->ch / tall;
		if (sy > 20)
			sy = 20;
		m = s->mem[s->ptr[i]] + 3 * sy;
		for (px = x0 < 0 ? 0 : x0; px < x1; px++) {
			sx = (px - x0) * 4 / im->cw / wide;
			if (sx > 23)
				sx = 23;
			if (s->reg[R_MULTI] & bit) {
				sx &= ~1;
				c = m[sx / 8] >> (6 - sx % 8) & 3;
				rgb = c == 2 ? own : colors[s->reg[c == 1 ? R_COLOR : R_COLOR + 1] & 15];
			} else {
				c = m[sx / 8] >> (7 - sx % 8) & 1;
				rgb = own;
			}
			if (!c)
				continue;
			at = (long)py * im->w + px;
			/* hinter dem Text: wie beim VIC-II verdeckt der Text dann auch
			   die Sprites, die hinter diesem liegen */
			if ((s->reg[R_BEHIND] & bit) && (im->from[at] & 0xffffff) != im->back)
				rgb = im->from[at];
			im->to[at] = rgb;
		}
	}
}

/* Sprite 0 liegt vorn */
void spr_draw(const struct sprites *s, const struct spr_image *im)
{
	int i;

	for (i = 7; i >= 0; i--)
		if (s->reg[R_ENABLE] >> i & 1)
			draw(s, i, im);
}
