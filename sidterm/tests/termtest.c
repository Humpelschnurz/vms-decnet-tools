/*
 * termtest.c - prueft das Terminalmodell (term.c) ohne Fenster.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../term.h"

static struct term t;
static char got[400];
static int bad, bells;

static void reply(void *ctx, const char *s, int n) { (void)ctx; strncat(got, s, (size_t)n); }
static void title(void *ctx, const char *s) { (void)ctx; strcpy(got, s); }
static void bell(void *ctx) { (void)ctx; bells++; }

static void w(const char *s) { term_write(&t, s, (long)strlen(s)); }

static void fresh(const char *s)
{
	got[0] = 0;
	t.emu = EMU_VT200;
	t.base_cols = 80;
	term_reset(&t);
	w(s);
}

static void ok(const char *name, int good)
{
	printf("%s %s\n", good ? "ok  " : "FEHL", name);
	bad |= !good;
}

/* Zeile y als Latin-1 ohne Leerzeichen am Ende, alles darueber als ~ */
static const char *row(int y)
{
	static char s[4][TERM_COLS + 1];
	static int k;
	int x, n = 0;

	k = (k + 1) % 4;
	for (x = 0; x < t.cols; x++) {
		s[k][x] = t.screen[y]->c[x].ch > 0xff ? '~' : (char)t.screen[y]->c[x].ch;
		if (s[k][x] != ' ')
			n = x + 1;
	}
	s[k][n] = 0;
	return s[k];
}

static int is(int y, const char *s) { return !strcmp(row(y), s); }
static int at(int x, int y) { return t.cur.x == x && t.cur.y == y; }
static unsigned ch(int x, int y) { return t.screen[y]->c[x].ch; }
static int attr(int x, int y) { return t.screen[y]->c[x].attr; }

static char *ascii(unsigned short *u)
{
	static char s[2000];
	int i;

	for (i = 0; u && u[i]; i++)
		s[i] = (char)u[i];
	s[i] = 0;
	free(u);
	return s;
}

int main(void)
{
	char s[200];
	int i;

	t.reply = reply;
	t.title = title;
	t.bell = bell;
	t.emu = EMU_VT200;
	if (term_init(&t, 24, 80, 100))
		return 1;

	fresh("abc\r\ndef\bX\tT");
	ok("Text, BS, TAB", is(0, "abc") && is(1, "deX     T") && at(9, 1));
	fresh("");
	for (i = 0; i < 80; i++)
		w("x");
	ok("letzte Spalte wartet", at(79, 0) && t.cur.wrap);
	w("y");
	ok("Umbruch", at(1, 1) && is(1, "y") && t.screen[0]->wrapped);
	fresh("\033[?7l\033[1;80HAB");
	ok("ohne Umbruch", at(79, 0) && ch(79, 0) == 'B');
	fresh("\033[5;10Hx\033[2A\033[3Cy\033[Hz\033[99;99H");
	ok("Adressen", ch(9, 4) == 'x' && ch(13, 2) == 'y' && ch(0, 0) == 'z' && at(79, 23));
	fresh("\033[3;5r\033[3;1Ha\r\nb\r\nc\r\nd\033[10;1Hunten");
	ok("Rollbereich", is(2, "b") && is(3, "c") && is(4, "d") && is(9, "unten"));
	w("\033[3;1H\033M");
	ok("rueckwaerts rollen", is(2, "") && is(3, "b") && is(4, "c"));
	fresh("\033[3;5r\033[?6h\033[1;1Hx\033[9;1Hy\033[6n");
	ok("DECOM", is(2, "x") && is(4, "y") && !strcmp(got, "\033[3;2R"));
	fresh("\033[3;5r\033[2;1H\033[9B");
	ok("nach unten bis zum Rand", at(0, 4));
	fresh("abcdef\033[1;3H\033[2@\033[1;1H\033[P");
	ok("ICH, DCH", is(0, "b  cdef"));
	fresh("abcdef\033[1;3H\033[2X\033[4hZ");
	ok("ECH, Einfuegen", is(0, "abZ  ef"));
	fresh("1\r\n2\r\n3\033[2;1H\033[L\033[Mneu\033[2;1H\033[L");
	ok("IL, DL", is(1, "") && is(2, "neu") && is(3, "3"));
	fresh("abc\033[1\"qDEF\033[0\"q\033[1;1H\033[?0K");
	ok("DECSCA", is(0, "   DEF"));
	fresh("a\r\nb\r\nc\033[2;1H\033[J");
	ok("ED 0", is(0, "a") && is(1, "") && is(2, ""));
	fresh("aaa\r\nbbb\r\nccc\033[2;2H\033[1J");
	ok("ED 1", is(0, "") && is(1, "  b") && is(2, "ccc"));
	fresh("\033[1;4;31mA\033[22;39mB\033[mC\033[38;5;200;7mD");
	ok("SGR", attr(0, 0) == (A_BOLD | A_UNDER | A_FG) && t.screen[0]->c[0].fg == 1 &&
	   attr(1, 0) == A_UNDER && !attr(2, 0) && t.screen[0]->c[3].fg == 200 &&
	   attr(3, 0) == (A_FG | A_REV));
	fresh("\033(0lqk\033(Bq\016x\033)0x\017x");
	ok("Rahmen", ch(0, 0) == 0x250c && ch(1, 0) == 0x2500 && ch(2, 0) == 0x2510 &&
	   ch(3, 0) == 'q' && ch(4, 0) == 'x' && ch(5, 0) == 0x2502 && ch(6, 0) == 'x');
	fresh("\344\366\374\337 \327 \033.A\327 \033(K{|}~[\033(B{");
	ok("Umlaute", !memcmp(row(0), "\344\366\374\337 ~ \327 \344\366\374\337\304{", 15) &&
	   ch(5, 0) == 0x152);
	fresh("\033*0a\033Nqb\217q");
	ok("SS2, SS3", ch(1, 0) == 0x2500 && ch(2, 0) == 'b' && ch(3, 0) == 0xf1);
	fresh("a\2335Cb\2332;2Hc\205d");
	ok("8-Bit-Steuerzeichen", is(0, "a     b") && is(1, " c") && is(2, "d"));
	fresh("\033#6ABC\033[99C");
	ok("doppelt breit", t.screen[0]->size == LINE_WIDE && at(39, 0));
	fresh("\033#8");
	ok("DECALN", ch(0, 0) == 'E' && ch(79, 23) == 'E' && at(0, 0));
	fresh("\033[5;5H\0337\033[1;31m\033[H\0338x");
	ok("DECSC, DECRC", ch(4, 4) == 'x' && !attr(4, 4));
	fresh("x\033[?3h");
	ok("132 Spalten", t.cols == 132 && is(0, "") && at(0, 0));
	w("\033[1;132HZ\033[?3l");
	ok("80 Spalten", t.cols == 80 && is(0, ""));
	fresh("a\033_S@00010001\033\\b\033P1;2|geheim\033\\c\033]0;INFECT\033\\d");
	ok("APC, DCS, Titel", is(0, "abcd") && !strcmp(got, "INFECT"));
	fresh("a\033[3\030b\033[2\rC;9Hx");
	ok("CAN, CR in der Folge", is(0, "ab") && ch(0, 0) == 'a' && is(1, "") && ch(8, 0) != 'x' ?
	   1 : ch(1, 0) == 'b');
	fresh("\033[5n\033[?15n\033[>c\033[>1c");
	ok("Auskuenfte", !strcmp(got, "\033[0n\033[?13n\033[>1;10;0c"));
	fresh("\033[3g\033[1;5H\033H\r\tx");
	ok("Tabulatoren", ch(4, 0) == 'x');
	bells = 0;
	fresh("\007\033]2;a\007");
	ok("Klingel", bells == 1);

	fresh("\033[?2l\033Y%*x\033FaG\033G\033Az\033<\033[1;1Hy");
	ok("VT52", ch(10, 5) == 'x' && ch(11, 5) == 0x2592 && ch(13, 4) == 'z' && ch(0, 0) == 'y' &&
	   !t.vt52);

	fresh("");
	t.newline = 1;
	w("a\nb");
	t.newline = 0;
	w("\nc");
	ok("eigene Meldungen", is(1, "b") && is(2, " c"));

	/* Rueckblick */
	fresh("");
	term_clear_history(&t);
	for (i = 0; i < 300; i++) {
		sprintf(s, "zeile %d\r\n", i);
		w(s);
	}
	ok("Rueckblick voll", t.nhist == 100 && is(22, "zeile 299"));
	ok("aelteste Zeile", term_line(&t, t.pushed - 100) && !term_line(&t, t.pushed - 101) &&
	   !strcmp(ascii(term_text(&t, 0, t.pushed - 100, 80, t.pushed - 100, 0)), "zeile 177"));
	term_history(&t, 40);
	ok("Rueckblick kleiner", t.nhist == 40 &&
	   !strcmp(ascii(term_text(&t, 0, t.pushed - 1, 80, t.pushed, 0)), "zeile 276\r\nzeile 277"));
	term_history(&t, 500);
	w("x\r\ny\r\n");
	ok("Rueckblick groesser", t.nhist == 42 &&
	   !strcmp(ascii(term_text(&t, 6, t.pushed - 42, 9, t.pushed - 41, 1)), "237\r\n238"));
	term_resize(&t, 30, 80);
	ok("mehr Zeilen", t.rows == 30 && is(23, "") && t.bottom == 29);
	term_resize(&t, 10, 80);
	ok("weniger Zeilen", t.cur.y == 9 && is(8, "y"));
	term_resize(&t, 24, 80);
	fresh("");
	for (i = 0; i < 90; i++)
		w("x");
	ok("umbrochene Zeile ist eine", strlen(ascii(term_text(&t, 0, t.pushed, 80, t.pushed + 1, 0))) == 90);

	/* Zufall: nichts darf den Speicher verletzen (mit -fsanitize bauen) */
	srand(1);
	fresh("");
	for (i = 0; i < 3000000; i++) {
		static const char z[] = "\033\033\033[[[[;;;?0123456789ABCDEFGHJKLMPSTXYZ@abcdefghlmnqr#68()*\r\n\b\t\016\017 \"!p<=>xyz\233\204\205\220\234\\]";
		char c = z[rand() % (int)(sizeof z - 1)];

		if (rand() % 50 == 0)
			c = (char)rand();
		term_write(&t, &c, 1);
		if (rand() % 20000 == 0)
			term_resize(&t, 1 + rand() % TERM_ROWS, rand() % 2 ? 80 : 132);
		if (rand() % 20000 == 0)
			term_emulation(&t, rand() % EMU_COUNT);
		if (t.cur.x < 0 || t.cur.x >= t.cols || t.cur.y < 0 || t.cur.y >= t.rows ||
		    t.top > t.bottom || t.bottom >= t.rows) {
			ok("Cursor bleibt im Bild", 0);
			return 1;
		}
	}
	ok("Zufallsfolgen", 1);
	return bad;
}
