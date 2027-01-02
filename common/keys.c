/*
 * keys.c - Windows-Tasten als VT200-Tasten. Ohne windows.h, damit es sich
 * ueberall pruefen laesst.
 *
 * Der Ziffernblock liegt wie am VT200:
 *   Num / * -    PF1 (GOLD) PF2 PF3 PF4
 *   7 8 9 +      7 8 9 Komma, mit Umschalt oder Strg: Minus
 * Num schaltet unter Windows immer auch NumLock um. Deshalb liefert der
 * Block in beiden Stellungen dasselbe.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "keys.h"

#define ST_ALTGR  0x0001
#define ST_ALT    0x0002
#define ST_CTRL   0x000c        /* rechts, links */
#define ST_SHIFT  0x0010
#define ST_EXT    0x0100        /* nicht vom Ziffernblock (Enter, /: doch) */

/* Ziffernblock: Zeichen, das die Taste traegt, 0 = andere Taste */
static char keypad(unsigned vk, int ext)
{
	static const struct { unsigned char vk; char c; } nav[] = {
		{ 0x2d, '0' }, { 0x23, '1' }, { 0x28, '2' }, { 0x22, '3' }, { 0x25, '4' },
		{ 0x0c, '5' }, { 0x27, '6' }, { 0x24, '7' }, { 0x26, '8' }, { 0x21, '9' },
		{ 0x2e, '.' }
	};
	unsigned i;

	if (vk >= 0x60 && vk <= 0x69)
		return (char)('0' + vk - 0x60);
	switch (vk) {
	case 0x6a: return '*';
	case 0x6b: return '+';
	case 0x6c: return ',';
	case 0x6d: return '-';
	case 0x6e: return '.';
	case 0x6f: return '/';
	case 0x0d: return ext ? '\r' : 0;
	}
	if (!ext)
		for (i = 0; i < sizeof nav / sizeof nav[0]; i++)
			if (nav[i].vk == vk)
				return nav[i].c;
	return 0;
}

static int ss3(char *out, char c)
{
	out[0] = 033;
	out[1] = 'O';
	out[2] = c;
	return 3;
}

static int vt200(unsigned vk, unsigned ch, unsigned long state, int modes, char *out)
{
	/* F1 bis F20: PF1 bis PF4, dann ESC [ n ~ */
	static const unsigned char fkey[] = {
		0, 0, 0, 0, 15, 17, 18, 19, 20, 21, 23, 24, 25, 26, 28, 29, 31, 32, 33, 34
	};
	int ctrl = (state & ST_CTRL) != 0, shift = (state & ST_SHIFT) != 0;
	int alt = (state & (ST_ALT | ST_ALTGR)) != 0;
	char c, k;

	if (vk == 0x90)                         /* NumLock = GOLD */
		return ss3(out, 'P');
	c = keypad(vk, (state & ST_EXT) != 0);
	if (c) {
		if (alt && !ctrl)
			return 0;               /* Alt+Ziffern: Zeichen kommt spaeter */
		if (!(modes & KM_KEYPAD)) {
			out[0] = c;
			return 1;
		}
		switch (c) {
		case '/': k = 'Q'; break;
		case '*': k = 'R'; break;
		case '-': k = 'S'; break;
		case '+': k = shift || ctrl ? 'm' : 'l'; break;
		case ',': k = 'l'; break;
		case '.': k = 'n'; break;
		case '\r': k = 'M'; break;
		default: k = (char)(c - '0' + 'p'); break;
		}
		return ss3(out, k);
	}
	if (vk >= 0x25 && vk <= 0x28) {         /* links, hoch, rechts, runter */
		out[0] = 033;
		out[1] = modes & KM_CURSOR ? 'O' : '[';
		out[2] = "DACB"[vk - 0x25];
		return 3;
	}
	switch (vk) {
	case 0x24: return sprintf(out, "\033[1~");      /* Pos1: Suchen */
	case 0x2d: return sprintf(out, "\033[2~");      /* Einfg */
	case 0x2e: return sprintf(out, "\033[3~");      /* Entf */
	case 0x23: return sprintf(out, "\033[4~");      /* Ende: Auswahl */
	case 0x21: return sprintf(out, "\033[5~");
	case 0x22: return sprintf(out, "\033[6~");
	case 0x08:                              /* VMS loescht mit DEL */
		out[0] = ctrl ? 0x08 : 0x7f;
		return 1;
	}
	if (vk >= 0x70 && vk <= 0x7b) {         /* F1 bis F12 */
		unsigned n = vk - 0x70;

		if (ctrl)                       /* Strg-F12 trennt */
			return n == 11 ? sprintf(out, "\033[24;5~") : 0;
		if (alt)
			return 0;
		if (shift)
			n += 10;                /* Umschalt-F1 = F11 */
		if (n < 4)
			return ss3(out, (char)('P' + n));
		return n < sizeof fkey ? sprintf(out, "\033[%u~", fkey[n]) : 0;
	}
	if (vk == 0x20 && ctrl && !alt) {
		out[0] = 0;
		return 1;
	}
	if (!ch || ch > 0xff)                   /* sonst kennt es das VT200 nicht */
		return 0;
	out[0] = (char)ch;
	return 1;
}

int key_vt(unsigned vk, unsigned ch, unsigned long state, int modes, char *out)
{
	int n = vt200(vk, ch, state, modes, out);

	if (!(modes & (KM_VT52 | KM_VT100)) || n < 3 || n == 7)         /* 7: Strg-F12 */
		return n;
	if (out[1] == '[' && out[n - 1] == '~') {
		/* F11 bis F13 sind dort ESC, BS und LF, mehr Tasten gab es nicht */
		out[0] = !memcmp(out + 2, "23", 2) ? 033 : !memcmp(out + 2, "24", 2) ? '\b' :
		         !memcmp(out + 2, "25", 2) ? '\n' : 0;
		return out[0] != 0;
	}
	if (modes & KM_VT52) {
		if (out[1] == 'O' && !(out[2] >= 'A' && out[2] <= 'D') &&
		    !(out[2] >= 'P' && out[2] <= 'S')) {
			out[1] = '?';           /* Ziffernblock */
			return 3;
		}
		out[1] = out[2];                /* Pfeile, PF1 bis PF4 */
		return 2;
	}
	return n;
}
