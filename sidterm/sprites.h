/*
 * sprites.h - acht Sprites wie beim VIC-II, aus dem Terminalstrom
 *
 * Format der Steuerfolgen (ESC _ V ... ESC \) siehe sprites.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SPRITES_H
#define SPRITES_H

#define SPR_REGS 47

struct sprites {
	unsigned char reg[SPR_REGS];            /* wie ab $D000 beim C64 */
	unsigned char ptr[8];                   /* Muster je Sprite */
	unsigned char mem[256][63];
};

void spr_reset(struct sprites *s);
/* Inhalt einer Folge hinter ESC _ ; 1 = es war eine fuer Sprites */
int  spr_sequence(struct sprites *s, const char *p, unsigned n);
int  spr_visible(const struct sprites *s);      /* ist eines eingeschaltet? */

/* Bild aus 32-Bit-Punkten 0xRRGGBB, w je Zeile */
struct spr_image {
	const unsigned *from;                   /* Text ohne Sprites */
	unsigned *to;                           /* schon eine Kopie davon */
	int w, h;
	int cw, ch;                             /* einer Textstelle */
	int oy;                                 /* hier beginnt der Schirm */
	unsigned back;                          /* Farbe des Hintergrunds */
};
void spr_draw(const struct sprites *s, const struct spr_image *im);

#endif
