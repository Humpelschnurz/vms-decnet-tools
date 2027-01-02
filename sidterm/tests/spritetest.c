/*
 * spritetest.c - prueft die Sprites (sprites.c) und ihren Weg durch das
 * Terminalmodell, ohne Fenster.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../sprites.h"
#include "../term.h"

#define CW 8
#define CH 16
#define W (80 * CW)
#define H (24 * CH)
#define BACK 0x0c0c0c
#define TEXT 0xcccccc

static struct term t;
static struct sprites s;
static unsigned from[W * H], to[W * H];
static int bad;

static void apc(void *ctx, const char *p, int n) { (void)ctx; spr_sequence(&s, p, (unsigned)n); }
static void w(const char *p) { term_write(&t, p, (long)strlen(p)); }

static void ok(const char *name, int good)
{
	printf("%s %s\n", good ? "ok  " : "FEHL", name);
	bad |= !good;
}

/* Muster b, jede Zeile gleich */
static void block(int b, const char *row)
{
	char m[200];
	int i, n = sprintf(m, "\033_V@0000M%02X", b);

	for (i = 0; i < 21; i++)
		n += sprintf(m + n, "%s", row);
	strcpy(m + n, "\033\\");
	w(m);
}

static void picture(int oy)
{
	struct spr_image im = { from, to, W, H, CW, CH, oy, BACK };
	int i;

	for (i = 0; i < W * H; i++)
		from[i] = BACK;
	/* ein Textbalken ueber die Punkte 40 bis 47 */
	for (i = 0; i < H; i++)
		from[i * W + 40] = from[i * W + 47] = TEXT;
	memcpy(to, from, sizeof to);
	spr_draw(&s, &im);
}

/* Farbe an der Stelle (x, y) des VIC-II */
static unsigned at(int x, int y) { return to[(y - 50) * 2 * W + (x - 24) * 2]; }

static long painted(void)
{
	long n = 0, i;

	for (i = 0; i < W * H; i++)
		n += to[i] != from[i];
	return n;
}

int main(void)
{
	static const char z[] = "VVV@0123456789ABCDEFMPR";
	char m[200];
	int i, k, n;

	t.emu = EMU_VT200;
	if (term_init(&t, 24, 80, 0))
		return 1;
	t.apc = apc;
	w("A\033_V@000000180132");
	ok("unvollstaendige Folge wirkt nicht", !s.reg[0] && t.cur.x == 1);
	w("\033\\B");
	ok("Folge nicht im Text", t.cur.x == 2 && s.reg[0] == 0x18 && s.reg[1] == 0x32);
	w("\033_VR\033\\");
	block(13, "FFFFFF");
	w("\033_V@00100018013227012802P00D1501\033\\");
	ok("Register", s.reg[0] == 0x18 && s.reg[1] == 0x32 && s.ptr[0] == 13 && spr_visible(&s));
	picture(0);
	ok("volles Sprite links oben", at(24, 50) == 0xffffff && at(47, 70) == 0xffffff &&
	   at(48, 50) == BACK && at(24, 71) == BACK && painted() == 48 * 42);
	w("\033_V@00101D011701\033\\");
	picture(0);
	ok("doppelt breit und hoch", painted() == 96 * 84);
	w("\033_V@00101D00170000000100\033\\");
	picture(0);
	ok("bei (0, 0) unsichtbar", painted() == 0);
	w("\033_V@0010000C0132\033\\");
	picture(0);
	ok("links abgeschnitten", painted() == 24 * 42);
	w("\033_V@00101D0100F41001\033\\");
	picture(0);
	ok("ueber den linken Rand", at(24, 50) == 0xffffff && at(43, 50) == 0xffffff && at(45, 50) == BACK);
	w("\033_V@00101D0010010050\033\\");
	picture(0);
	ok("rechts abgeschnitten, neuntes Bit", at(336, 50) == 0xffffff && painted() == 16 * 42);
	picture(3 * CH);
	ok("zurueckgeblaettert", at(336, 50) == BACK && at(336, 74) == 0xffffff);

	/* hinter dem Text, und was der Text dann noch verdeckt */
	w("\033_V@0010100000180132021803321503P10D1B01\033\\");
	picture(0);
	ok("hinter dem Text", to[40] == TEXT && to[41] == 0xffffff && to[47] == TEXT);
	w("\033_V@00101B02\033\\");
	picture(0);
	ok("Sprite 0 vorn", to[40] == 0xffffff);

	block(14, "1B1B1B");            /* 00 01 10 11 */
	w("\033_V@00101B0015011C01250526062701P00E\033\\");
	picture(0);
	ok("mehrfarbig", at(24, 50) == BACK && at(26, 50) == 0x5cab5e && at(28, 50) == 0xffffff &&
	   at(30, 50) == 0x50459b && at(27, 50) == at(26, 50));
	w("\033_VR\033\\");
	ok("alles weg", !spr_visible(&s) && !s.ptr[0] && !s.mem[13][0]);

	srand(1);
	for (i = 0; i < 3000; i++) {
		n = rand() % 190;
		m[0] = 'V';
		for (k = 1; k < n; k++)
			m[k] = z[rand() % (int)(sizeof z - 1)];
		spr_sequence(&s, m, (unsigned)n);
		for (k = 0; k < SPR_REGS; k++)
			s.reg[k] = (unsigned char)rand();
		if (i % 10 == 0)
			picture(rand() % 30 * CH);
	}
	ok("Zufallsfolgen", 1);
	return bad;
}
