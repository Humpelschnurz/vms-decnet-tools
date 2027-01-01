/*
 * term.c - ein VT52/VT100/VT200 als Modell, siehe term.h.
 *
 * Nach den Handbuechern des VT100 und VT220 (EK-VT100-UG, EK-VT220-RM), dazu
 * die ANSI-Farben. Nicht dabei sind Drucker, ladbare Zeichensaetze (DRCS) und
 * ladbare Tasten (UDK); ihre Folgen werden ueberlesen.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "term.h"

/* ---- Zeichensaetze --------------------------------------------------------- */

enum { CS_ASCII, CS_LINES, CS_MCS, CS_LATIN1, CS_NATIONAL };

/* DEC Special Graphics, ab 0x5f */
static const unsigned short lines[32] = {
	0x0020, 0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0x00b0,
	0x00b1, 0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c,
	0x23ba, 0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534,
	0x252c, 0x2502, 0x2264, 0x2265, 0x03c0, 0x2260, 0x00a3, 0x00b7
};

/* nationale 7-Bit-Saetze: welche Zeichen an die Stelle von natpos treten */
static const char natpos[] = "#@[\\]^_`{|}~";
static const struct { const char *names; unsigned short c[12]; } national[] = {
	{ "A",   { 0xa3, '@', '[', '\\', ']', '^', '_', '`', '{', '|', '}', '~' } },
	{ "4",   { 0xa3, 0xbe, 0x133, 0xbd, '|', '^', '_', '`', 0xa8, 0x192, 0xbc, 0xb4 } },
	{ "C5",  { '#', '@', 0xc4, 0xd6, 0xc5, 0xdc, '_', 0xe9, 0xe4, 0xf6, 0xe5, 0xfc } },
	{ "R",   { 0xa3, 0xe0, 0xb0, 0xe7, 0xa7, '^', '_', '`', 0xe9, 0xf9, 0xe8, 0xa8 } },
	{ "Q9",  { '#', 0xe0, 0xe2, 0xe7, 0xea, 0xee, '_', 0xf4, 0xe9, 0xf9, 0xe8, 0xfb } },
	{ "K",   { '#', 0xa7, 0xc4, 0xd6, 0xdc, '^', '_', '`', 0xe4, 0xf6, 0xfc, 0xdf } },
	{ "Y",   { 0xa3, 0xa7, 0xb0, 0xe7, 0xe9, '^', '_', 0xf9, 0xe0, 0xf2, 0xe8, 0xec } },
	{ "E6`", { '#', 0xc4, 0xc6, 0xd8, 0xc5, 0xdc, '_', 0xe4, 0xe6, 0xf8, 0xe5, 0xfc } },
	{ "Z",   { 0xa3, 0xa7, 0xa1, 0xd1, 0xbf, '^', '_', '`', 0xb0, 0xf1, 0xe7, '~' } },
	{ "H7",  { '#', 0xc9, 0xc4, 0xd6, 0xc5, 0xdc, '_', 0xe9, 0xe4, 0xf6, 0xe5, 0xfc } },
	{ "=",   { 0xf9, 0xe0, 0xe9, 0xe7, 0xea, 0xee, 0xe8, 0xf4, 0xe4, 0xf6, 0xfc, 0xfb } },
};
#define NATIONAL (sizeof national / sizeof national[0])

/* c: 0x20 bis 0x7f, high: kam mit gesetztem achten Bit */
static unsigned glyph(int set, unsigned c, int high)
{
	const char *p;

	if (set == CS_MCS) {
		switch (c | 0x80) {             /* der Rest ist wie Latin-1 */
		case 0xa8: return 0xa4;
		case 0xd7: return 0x152;
		case 0xdd: return 0x178;
		case 0xf7: return 0x153;
		case 0xfd: return 0xff;
		}
		return c | 0x80;
	}
	if (set == CS_LATIN1)
		return c | 0x80;
	if (c == 0x7f || (high && c == ' '))
		return ' ';
	if (set == CS_LINES)
		return c >= 0x5f ? lines[c - 0x5f] : c;
	if (set >= CS_NATIONAL && (p = strchr(natpos, (int)c)) != NULL)
		return national[set - CS_NATIONAL].c[p - natpos];
	return c;
}

/* ESC ( ... ESC / mit Schlusszeichen: der Satz, <0 = unbekannt */
static int find_set(char where, char extra, char fin)
{
	unsigned i;

	if (where >= '-' && where <= '/')       /* Saetze mit 96 Zeichen */
		return fin == 'A' ? CS_LATIN1 : -1;
	if (extra)
		return extra == '%' && fin == '5' ? CS_MCS : -1;
	switch (fin) {
	case 'B': case '1': return CS_ASCII;
	case '0': case '2': return CS_LINES;
	case '<': return CS_MCS;
	}
	for (i = 0; i < NATIONAL; i++)
		if (strchr(national[i].names, fin))
			return CS_NATIONAL + (int)i;
	return -1;
}

/* ---- Zeilen ------------------------------------------------------------------- */

static void touch(struct term *t, int y)
{
	t->dirty[y] = 1;
}

void term_dirty(struct term *t)
{
	memset(t->dirty, 1, sizeof t->dirty);
}

/* ein geloeschtes Zeichen behaelt die Hintergrundfarbe des Stifts */
static struct cell blank(const struct term *t)
{
	struct cell c = { ' ', 0, 0, 0 };

	c.attr = t->cur.pen.attr & A_BG;
	c.bg = t->cur.pen.bg;
	return c;
}

static void clear_cells(struct term *t, int y, int from, int to, int selective)
{
	struct cell b = blank(t), *c = t->screen[y]->c;

	for (; from < to; from++)
		if (!selective)
			c[from] = b;
		else if (!(c[from].attr & A_PROT))
			c[from].ch = ' ';
	touch(t, y);
}

static void clear_line(struct term *t, int y)
{
	clear_cells(t, y, 0, TERM_COLS, 0);
	t->screen[y]->size = LINE_NORMAL;
	t->screen[y]->wrapped = 0;
}

/* schiebt l in den Rueckblick und liefert dafuer eine freie Zeile */
static struct line *push(struct term *t, struct line *l)
{
	struct line **slot, *old;

	t->pushed++;
	if (!t->histmax)
		return l;
	slot = &t->hist[(t->pushed - 1) % (unsigned)t->histmax];
	old = *slot;
	if (!old && !(old = malloc(sizeof *old))) {
		t->nhist = 0;                   /* kein Speicher: ohne Rueckblick */
		return l;
	}
	*slot = l;
	if (t->nhist < t->histmax)
		t->nhist++;
	return old;
}

static void scroll_up(struct term *t, int top, int n, int keep)
{
	struct line *l;
	int y;

	if (n > t->bottom - top + 1)
		n = t->bottom - top + 1;
	while (n-- > 0) {
		l = t->screen[top];
		if (keep && !top)
			l = push(t, l);
		for (y = top; y < t->bottom; y++)
			t->screen[y] = t->screen[y + 1];
		t->screen[t->bottom] = l;
		clear_line(t, t->bottom);
	}
	for (y = top; y <= t->bottom; y++)
		touch(t, y);
}

static void scroll_down(struct term *t, int top, int n)
{
	struct line *l;
	int y;

	if (n > t->bottom - top + 1)
		n = t->bottom - top + 1;
	while (n-- > 0) {
		l = t->screen[t->bottom];
		for (y = t->bottom; y > top; y--)
			t->screen[y] = t->screen[y - 1];
		t->screen[top] = l;
		clear_line(t, top);
	}
	for (y = top; y <= t->bottom; y++)
		touch(t, y);
}

static int width(const struct term *t, int y)
{
	return t->screen[y]->size ? t->cols / 2 : t->cols;
}

static void go(struct term *t, int x, int y)
{
	if (y < 0)
		y = 0;
	if (y >= t->rows)
		y = t->rows - 1;
	if (x >= width(t, y))
		x = width(t, y) - 1;
	if (x < 0)
		x = 0;
	t->cur.x = x;
	t->cur.y = y;
	t->cur.wrap = 0;
}

/* absolute Adresse, bei DECOM innerhalb des Rollbereichs; ab 0 */
static void address(struct term *t, int x, int y)
{
	if (t->cur.origin) {
		y += t->top;
		if (y > t->bottom)
			y = t->bottom;
	}
	go(t, x, y);
}

static void up(struct term *t, int n)
{
	int y = t->cur.y, stop = y >= t->top ? t->top : 0;

	go(t, t->cur.x, y - n < stop ? stop : y - n);
}

static void down(struct term *t, int n)
{
	int y = t->cur.y, stop = y <= t->bottom ? t->bottom : t->rows - 1;

	go(t, t->cur.x, y + n > stop ? stop : y + n);
}

static void index_down(struct term *t)
{
	if (t->cur.y == t->bottom) {
		scroll_up(t, t->top, 1, 1);
		go(t, t->cur.x, t->cur.y);
	} else
		go(t, t->cur.x, t->cur.y + 1);
}

static void index_up(struct term *t)
{
	if (t->cur.y == t->top) {
		scroll_down(t, t->top, 1);
		go(t, t->cur.x, t->cur.y);
	} else
		go(t, t->cur.x, t->cur.y - 1);
}

static void put(struct term *t, unsigned ch)
{
	struct line *l;
	int w;

	if (t->cur.wrap) {
		t->screen[t->cur.y]->wrapped = 1;
		t->cur.x = 0;
		index_down(t);
	}
	l = t->screen[t->cur.y];
	w = width(t, t->cur.y);
	if (t->insert)
		memmove(l->c + t->cur.x + 1, l->c + t->cur.x,
		        (size_t)(w - t->cur.x - 1) * sizeof l->c[0]);
	l->c[t->cur.x] = t->cur.pen;
	l->c[t->cur.x].ch = (unsigned short)ch;
	touch(t, t->cur.y);
	if (t->cur.x < w - 1)
		t->cur.x++;
	else {
		l->wrapped = 0;
		t->cur.wrap = t->autowrap;
	}
}

/* ---- Zuruecksetzen --------------------------------------------------------------- */

static void default_cursor(struct term_cursor *c)
{
	static const struct cell plain = { ' ', 0, 0, 0 };

	memset(c, 0, sizeof *c);
	c->pen = plain;
	c->gr = 2;
	c->g[2] = c->g[3] = CS_MCS;
}

static void soft_reset(struct term *t)
{
	int x = t->cur.x, y = t->cur.y;

	default_cursor(&t->cur);
	default_cursor(&t->saved);
	t->cur.x = x;
	t->cur.y = y;
	t->top = 0;
	t->bottom = t->rows - 1;
	t->visible = 1;
	t->appkeys = t->curkeys = t->insert = 0;
	t->autowrap = 1;
	t->shape = 0;
}

static void clear_screen(struct term *t)
{
	int y;

	for (y = 0; y < t->rows; y++)
		clear_line(t, y);
}

void term_reset(struct term *t)
{
	int i;

	t->cols = t->base_cols;
	t->cur.x = t->cur.y = 0;
	soft_reset(t);
	t->vt52 = t->emu == EMU_VT52;
	t->reverse = t->lnm = 0;
	t->state = t->shift = 0;
	for (i = 0; i < TERM_COLS; i++)
		t->tabs[i] = i && i % 8 == 0;
	clear_screen(t);
	term_dirty(t);
}

static void columns(struct term *t, int cols)
{
	t->cols = cols;
	t->top = 0;
	t->bottom = t->rows - 1;
	clear_screen(t);
	go(t, 0, 0);
	term_dirty(t);
}

int term_init(struct term *t, int rows, int cols, int history)
{
	int i;

	t->rows = rows;
	t->base_cols = cols;
	for (i = 0; i < TERM_ROWS; i++)
		if (!(t->screen[i] = calloc(1, sizeof *t->screen[i])))
			return -1;
	default_cursor(&t->cur);
	for (i = 0; i < TERM_ROWS; i++)
		clear_line(t, i);
	term_reset(t);
	return term_history(t, history);
}

void term_emulation(struct term *t, int emu)
{
	if (emu == t->emu)
		return;
	t->emu = emu;
	t->vt52 = emu == EMU_VT52;
	t->state = 0;
}

void term_resize(struct term *t, int rows, int cols)
{
	int y;

	if (rows != t->rows) {
		t->top = 0;
		t->bottom = t->rows - 1;
		while (t->cur.y >= rows) {      /* die Zeile des Cursors bleibt */
			scroll_up(t, 0, 1, 1);
			t->cur.y--;
		}
		for (y = t->rows; y < rows; y++)
			clear_line(t, y);
		t->rows = rows;
		t->bottom = rows - 1;
		if (t->saved.y >= rows)
			t->saved.y = rows - 1;
	}
	t->base_cols = cols;
	if (cols != t->cols) {
		for (y = 0; y < rows; y++)
			clear_cells(t, y, cols < t->cols ? cols : t->cols, TERM_COLS, 0);
		t->cols = cols;
	}
	go(t, t->cur.x, t->cur.y);
	term_dirty(t);
}

/* ---- Rueckblick -------------------------------------------------------------------- */

const struct line *term_line(const struct term *t, unsigned long number)
{
	unsigned long back;

	if (number >= t->pushed) {
		number -= t->pushed;
		return number < (unsigned long)t->rows ? t->screen[number] : NULL;
	}
	back = t->pushed - number;
	return back <= (unsigned long)t->nhist ? t->hist[number % (unsigned)t->histmax] : NULL;
}

int term_history(struct term *t, int max)
{
	struct line **h = NULL;
	unsigned long n;
	int i, keep = t->nhist < max ? t->nhist : max;

	if (max == t->histmax)
		return 0;
	if (max && !(h = calloc((size_t)max, sizeof *h)))
		return -1;
	for (i = 1; i <= t->nhist; i++) {
		n = t->pushed - (unsigned long)i;
		if (i <= keep) {
			h[n % (unsigned)max] = t->hist[n % (unsigned)t->histmax];
			t->hist[n % (unsigned)t->histmax] = NULL;
		}
	}
	for (i = 0; i < t->histmax; i++)
		free(t->hist[i]);
	free(t->hist);
	t->hist = h;
	t->histmax = max;
	t->nhist = keep;
	return 0;
}

void term_clear_history(struct term *t)
{
	t->nhist = 0;
}

unsigned short *term_text(const struct term *t, int x0, unsigned long n0,
                          int x1, unsigned long n1, int block)
{
	unsigned short *s, *p;
	const struct line *l;
	unsigned long n;
	int a, b, end;

	if (n1 < n0 || n1 - n0 > TERM_HISTORY + TERM_ROWS)
		return NULL;
	p = s = malloc((n1 - n0 + 1) * (TERM_COLS + 2) * sizeof *s + sizeof *s);
	if (!s)
		return NULL;
	for (n = n0; n <= n1; n++) {
		if (!(l = term_line(t, n)))
			continue;
		a = block || n == n0 ? x0 : 0;
		b = block || n == n1 ? x1 : t->cols;
		if (b > TERM_COLS)
			b = TERM_COLS;
		end = b;
		if (!(l->wrapped && !block && n < n1))
			while (end > a && l->c[end - 1].ch == ' ')
				end--;
		for (; a < end; a++)
			*p++ = l->c[a].attr & A_HIDE ? ' ' : l->c[a].ch;
		if (n < n1 && (block || !l->wrapped)) {
			*p++ = '\r';
			*p++ = '\n';
		}
	}
	*p = 0;
	if (p == s) {
		free(s);
		return NULL;
	}
	return s;
}

const char *term_emu_name(int emu)
{
	return emu == EMU_VT52 ? "VT52" : emu == EMU_VT100 ? "VT100" : "VT200";
}

/* ---- Folgen ------------------------------------------------------------------------ */

static void answer(struct term *t, const char *s)
{
	if (t->reply)
		t->reply(t->ctx, s, (int)strlen(s));
}

static int par(const struct term *t, int i, int def)
{
	return i < t->npar && t->par[i] > 0 ? t->par[i] : def;
}

/* 24-Bit-Farbe auf den Farbwuerfel von xterm */
static unsigned char cube(int r, int g, int b)
{
#define STEP(v) ((v) < 48 ? 0 : (v) < 115 ? 1 : ((v) > 255 ? 255 : (v) - 35) / 40)
	return (unsigned char)(16 + 36 * STEP(r) + 6 * STEP(g) + STEP(b));
}

static void sgr(struct term *t)
{
	struct cell *p = &t->cur.pen;
	int i, v;

	for (i = 0; i < (t->npar ? t->npar : 1); i++) {
		v = par(t, i, 0);
		if (v >= 30 && v <= 37) {
			p->fg = (unsigned char)(v - 30);
			p->attr |= A_FG;
		} else if (v >= 40 && v <= 47) {
			p->bg = (unsigned char)(v - 40);
			p->attr |= A_BG;
		} else if (v >= 90 && v <= 97) {
			p->fg = (unsigned char)(v - 82);
			p->attr |= A_FG;
		} else if (v >= 100 && v <= 107) {
			p->bg = (unsigned char)(v - 92);
			p->attr |= A_BG;
		} else if (v == 38 || v == 48) {
			unsigned char c;

			if (par(t, i + 1, 0) == 5 && i + 2 < t->npar) {
				c = (unsigned char)par(t, i + 2, 0);
				i += 2;
			} else if (par(t, i + 1, 0) == 2 && i + 4 < t->npar) {
				c = cube(par(t, i + 2, 0), par(t, i + 3, 0), par(t, i + 4, 0));
				i += 4;
			} else
				return;
			if (v == 38) {
				p->fg = c;
				p->attr |= A_FG;
			} else {
				p->bg = c;
				p->attr |= A_BG;
			}
		} else switch (v) {
		case 0:  p->attr &= A_PROT; break;
		case 1:  p->attr |= A_BOLD; break;
		case 4:  p->attr |= A_UNDER; break;
		case 5:  p->attr |= A_BLINK; break;
		case 7:  p->attr |= A_REV; break;
		case 8:  p->attr |= A_HIDE; break;
		case 22: p->attr &= (unsigned char)~A_BOLD; break;
		case 24: p->attr &= (unsigned char)~A_UNDER; break;
		case 25: p->attr &= (unsigned char)~A_BLINK; break;
		case 27: p->attr &= (unsigned char)~A_REV; break;
		case 28: p->attr &= (unsigned char)~A_HIDE; break;
		case 39: p->attr &= (unsigned char)~A_FG; break;
		case 49: p->attr &= (unsigned char)~A_BG; break;
		}
	}
}

static void mode(struct term *t, int on)
{
	int i;

	for (i = 0; i < t->npar; i++)
		switch (t->par[i] + (t->priv == '?' ? 1000 : 0)) {
		case 4:    t->insert = on; break;
			case 20:   t->lnm = on; break;
		case 1001: t->curkeys = on; break;
		case 1002:
			if (!on) {
				t->vt52 = 1;
				t->cur.g[0] = t->cur.g[1] = CS_ASCII;
				t->cur.gl = 0;
			}
			break;
		case 1003: columns(t, on ? 132 : 80); break;
		case 1005:
			t->reverse = on;
			term_dirty(t);
			break;
		case 1006:
			t->cur.origin = on;
			address(t, 0, 0);
			break;
		case 1007:
			t->autowrap = on;
			if (!on)
				t->cur.wrap = 0;
			break;
		case 1025:
			t->visible = on;
			touch(t, t->cur.y);
			break;
		}
}

static void erase_line(struct term *t, int how, int sel)
{
	int y = t->cur.y, x = t->cur.x;

	if (how == 0)
		clear_cells(t, y, x, TERM_COLS, sel);
	else if (how == 1)
		clear_cells(t, y, 0, x + 1, sel);
	else if (how == 2)
		clear_cells(t, y, 0, TERM_COLS, sel);
	if (how != 1)
		t->screen[y]->wrapped = 0;
	t->cur.wrap = 0;
}

static void erase_screen(struct term *t, int how, int sel)
{
	int y, a = how == 0 ? t->cur.y + 1 : 0, b = how == 1 ? t->cur.y : t->rows;

	if (how < 0 || how > 2)
		return;
	if (how == 0 && !t->cur.x && !sel)
		a--;                            /* die ganze Zeile, auch ihre Groesse */
	else if (how < 2)
		erase_line(t, how, sel);
	for (y = a; y < b; y++)
		if (sel)
			clear_cells(t, y, 0, TERM_COLS, 1);
		else
			clear_line(t, y);
	t->cur.wrap = 0;
}

static void csi(struct term *t, char fin)
{
	struct cell *c = t->screen[t->cur.y]->c;
	int n = par(t, 0, 1), x = t->cur.x, y = t->cur.y, w = width(t, y);
	char s[40];

	if (n > 9999)
		n = 9999;
	if (t->ninter) {
		if (t->ninter > 1)
			return;
		if (t->inter[0] == '!' && fin == 'p')
			soft_reset(t);
		else if (t->inter[0] == '"' && fin == 'p')
			soft_reset(t);          /* DECSCL */
		else if (t->inter[0] == '"' && fin == 'q') {
			if (par(t, 0, 0) == 1)
				t->cur.pen.attr |= A_PROT;
			else
				t->cur.pen.attr &= (unsigned char)~A_PROT;
		} else if (t->inter[0] == ' ' && fin == 'q') {
			t->shape = par(t, 0, 0) <= 6 ? par(t, 0, 0) : 0;
			touch(t, y);
		}
		return;
	}
	if (t->priv) {
		if (t->priv == '?')
			switch (fin) {
			case 'h': mode(t, 1); break;
			case 'l': mode(t, 0); break;
			case 'J': erase_screen(t, par(t, 0, 0), 1); break;
			case 'K': erase_line(t, par(t, 0, 0), 1); break;
			case 'n':
				switch (par(t, 0, 0)) {
				case 15: answer(t, "\033[?13n"); break;         /* kein Drucker */
				case 25: answer(t, "\033[?21n"); break;         /* UDK gesperrt */
				case 26: answer(t, "\033[?27;1n"); break;       /* Tastatur */
				}
				break;
			}
		else if (t->priv == '>' && fin == 'c' && !par(t, 0, 0) && t->emu == EMU_VT200)
			answer(t, "\033[>1;10;0c");
		return;
	}
	switch (fin) {
	case 'A': up(t, n); break;
	case 'B': case 'e': down(t, n); break;
	case 'C': case 'a': go(t, x + n, y); break;
	case 'D': go(t, x - n, y); break;
	case 'E': down(t, n); go(t, 0, t->cur.y); break;
	case 'F': up(t, n); go(t, 0, t->cur.y); break;
	case 'G': case '`': go(t, n - 1, y); break;
	case 'd': address(t, x, n - 1); break;
	case 'H': case 'f': address(t, par(t, 1, 1) - 1, n - 1); break;
	case 'J': erase_screen(t, par(t, 0, 0), 0); break;
	case 'K': erase_line(t, par(t, 0, 0), 0); break;
	case 'L': case 'M':
		if (y < t->top || y > t->bottom)
			break;
		if (fin == 'L')
			scroll_down(t, y, n);
		else
			scroll_up(t, y, n, 0);
		go(t, 0, y);
		break;
	case 'S': scroll_up(t, t->top, n, 0); break;
	case 'T':
		if (t->npar <= 1)
			scroll_down(t, t->top, n);
		break;
	case '@': case 'P':
		if (n > w - x)
			n = w - x;
		if (fin == '@') {
			memmove(c + x + n, c + x, (size_t)(w - x - n) * sizeof *c);
			clear_cells(t, y, x, x + n, 0);
		} else {
			memmove(c + x, c + x + n, (size_t)(w - x - n) * sizeof *c);
			clear_cells(t, y, w - n, w, 0);
		}
		t->cur.wrap = 0;
		break;
	case 'X':
		clear_cells(t, y, x, x + n > w ? w : x + n, 0);
		t->cur.wrap = 0;
		break;
	case 'g':
		if (!par(t, 0, 0))
			t->tabs[x] = 0;
		else if (par(t, 0, 0) == 3)
			memset(t->tabs, 0, sizeof t->tabs);
		break;
	case 'h': mode(t, 1); break;
	case 'l': mode(t, 0); break;
	case 'm': sgr(t); break;
	case 'n':
		if (par(t, 0, 0) == 5)
			answer(t, "\033[0n");
		else if (par(t, 0, 0) == 6) {
			sprintf(s, "\033[%d;%dR", y + 1 - (t->cur.origin ? t->top : 0), x + 1);
			answer(t, s);
		}
		break;
	case 'r': {
		int a = n - 1, b = par(t, 1, t->rows) - 1;

		if (b >= t->rows)
			b = t->rows - 1;
		if (a >= b)
			break;
		t->top = a;
		t->bottom = b;
		address(t, 0, 0);
		break;
	}
	case 'x':                               /* DECREQTPARM */
		if (par(t, 0, 0) < 2) {
			sprintf(s, "\033[%d;1;1;128;128;1;0x", par(t, 0, 0) + 2);
			answer(t, s);
		}
		break;
	}
}

static void set_size(struct term *t, int size)
{
	t->screen[t->cur.y]->size = (unsigned char)size;
	touch(t, t->cur.y);
	if (t->cur.x >= width(t, t->cur.y))
		go(t, t->cur.x, t->cur.y);
}

static void tab(struct term *t)
{
	int x = t->cur.x, w = width(t, t->cur.y);

	while (x < w - 1 && !t->tabs[++x])
		;
	/* ein wartender Umbruch bleibt am VT200 bestehen */
	t->cur.x = x;
}

enum { S_TEXT, S_ESC, S_INTER, S_CSI, S_SKIP, S_SKIP_ESC, S_OSC, S_OSC_ESC, S_Y1, S_Y2 };

static void esc(struct term *t, char ch)
{
	int set;

	t->state = S_TEXT;
	if (t->ninter) {
		if (t->inter[0] == '#')
			switch (ch) {
			case '3': set_size(t, LINE_TOP); break;
			case '4': set_size(t, LINE_BOTTOM); break;
			case '5': set_size(t, LINE_NORMAL); break;
			case '6': set_size(t, LINE_WIDE); break;
			case '8': {
				int x, y;

				t->top = 0;
				t->bottom = t->rows - 1;
				for (y = 0; y < t->rows; y++) {
					clear_line(t, y);
					for (x = 0; x < t->cols; x++)
						t->screen[y]->c[x].ch = 'E';
				}
				go(t, 0, 0);
				break;
			}
			}
		else if (strchr("()*+-./", t->inter[0])) {
			static const char where[] = "(-)-*.+/";

			set = find_set(t->inter[0], t->ninter > 1 ? t->inter[1] : 0, ch);
			if (set >= 0 && t->inter[0] != '-')
				t->cur.g[(strchr(where, t->inter[0]) - where) / 2] = (unsigned char)set;
			else if (set >= 0)
				t->cur.g[1] = (unsigned char)set;
		}
		return;
	}
	switch (ch) {
	case '[':
		t->state = S_CSI;
		t->npar = t->priv = 0;
		break;
	case 'P': case 'X': case '^': case '_':
		t->state = S_SKIP;
		t->napc = ch == '_' ? 0 : -1;
		break;
	case ']':
		t->state = S_OSC;
		t->nosc = 0;
		break;
	case 'D': index_down(t); break;
	case 'E': index_down(t); go(t, 0, t->cur.y); break;
	case 'M': index_up(t); break;
	case 'H': t->tabs[t->cur.x] = 1; break;
	case 'N': t->shift = 2; break;
	case 'O': t->shift = 3; break;
	case '7':
		t->saved = t->cur;
		break;
	case '8':
		touch(t, t->cur.y);
		t->cur = t->saved;
		set = t->cur.wrap;
		go(t, t->cur.x, t->cur.y);
		t->cur.wrap = set;
		break;
	case '=': t->appkeys = 1; break;
	case '>': t->appkeys = 0; break;
	case 'c': term_reset(t); break;
	case 'n': t->cur.gl = 2; break;
	case 'o': t->cur.gl = 3; break;
	case '~': t->cur.gr = 1; break;
	case '}': t->cur.gr = 2; break;
	case '|': t->cur.gr = 3; break;
	}
}

static void esc52(struct term *t, char ch)
{
	t->state = S_TEXT;
	switch (ch) {
	case 'A': go(t, t->cur.x, t->cur.y - 1); break;
	case 'B': go(t, t->cur.x, t->cur.y + 1); break;
	case 'C': go(t, t->cur.x + 1, t->cur.y); break;
	case 'D': go(t, t->cur.x - 1, t->cur.y); break;
	case 'F': t->cur.g[0] = CS_LINES; break;
	case 'G': t->cur.g[0] = CS_ASCII; break;
	case 'H': go(t, 0, 0); break;
	case 'I': index_up(t); break;
	case 'J': erase_screen(t, 0, 0); break;
	case 'K': erase_line(t, 0, 0); break;
	case 'Y': t->state = S_Y1; break;
	case '=': t->appkeys = 1; break;
	case '>': t->appkeys = 0; break;
	case '<':
		t->vt52 = 0;
		t->cur.g[0] = CS_ASCII;
		break;
	}
}

static void control(struct term *t, unsigned c)
{
	switch (c) {
	case 7:
		if (t->bell)
			t->bell(t->ctx);
		break;
	case 8:  go(t, t->cur.x - 1, t->cur.y); break;
	case 9:  tab(t); break;
	case 10: case 11: case 12:
		index_down(t);
		if (t->lnm || t->newline)
			go(t, 0, t->cur.y);
		break;
	case 13: go(t, 0, t->cur.y); break;
	case 14: t->cur.gl = 1; break;
	case 15: t->cur.gl = 0; break;
	}
}

static void text(struct term *t, unsigned c)
{
	int set = c & 0x80 ? t->cur.gr : t->cur.gl;

	if (t->shift) {
		set = t->shift;
		t->shift = 0;
	}
	if (c == 0x7f)
		return;
	if (c == ' ')
		put(t, ' ');
	else
		put(t, glyph(t->cur.g[set], c & 0x7f, (c & 0x80) != 0));
}

/* ESC ] nummer ; text: 0 und 2 (xterm), 21 (DECterm) setzen den Titel */
static void osc(struct term *t)
{
	char *s;
	int n;

	t->osc[t->nosc] = 0;
	n = atoi(t->osc);
	s = strchr(t->osc, ';');
	if (s && t->title && (n == 0 || n == 2 || n == 21))
		t->title(t->ctx, s + 1);
}

static void feed(struct term *t, unsigned char c)
{
	/* 8-Bit-Steuerzeichen sind kurz fuer ESC und c - 0x40 */
	if (c >= 0x80 && c < 0xa0) {
		if (c == 0x9c) {
			if (t->state == S_OSC)
				osc(t);
			t->state = S_TEXT;
			return;
		}
		if (t->state == S_OSC || t->state == S_SKIP)
			return;
		if (!t->vt52) {
			t->ninter = 0;
			esc(t, (char)(c - 0x40));
		}
		return;
	}
	if (c == 0x18 || c == 0x1a) {
		t->state = S_TEXT;
		return;
	}
	if (c == 033 && t->state != S_SKIP && t->state != S_OSC) {
		t->state = S_ESC;
		t->ninter = 0;
		return;
	}
	if (c < ' ' && t->state != S_SKIP && t->state != S_OSC) {
		control(t, c);                  /* auch mitten in einer Folge */
		return;
	}
	switch (t->state) {
	case S_TEXT:
		text(t, c);
		break;
	case S_ESC:
		if (t->vt52) {
			esc52(t, (char)c);
			break;
		}
		/* fall through */
	case S_INTER:
		if (c < 0x30) {
			if (t->ninter < 3)
				t->inter[t->ninter++] = (char)c;
			t->state = S_INTER;
		} else
			esc(t, (char)c);
		break;
	case S_CSI:
		if (c >= '0' && c <= '9') {
			if (!t->npar)
				t->par[t->npar++] = 0;
			if (t->par[t->npar - 1] < 10000)
				t->par[t->npar - 1] = t->par[t->npar - 1] * 10 + c - '0';
		} else if (c == ';' || c == ':') {
			if (!t->npar)
				t->par[t->npar++] = 0;
			if (t->npar < 16)
				t->par[t->npar++] = 0;
			else
				t->par[15] = 0;         /* zu viele: der letzte verfaellt */
		} else if (c >= '<' && c <= '?') {
			t->priv = c;
		} else if (c < 0x30) {
			if (t->ninter < 3)
				t->inter[t->ninter++] = (char)c;
		} else {
			t->state = S_TEXT;
			if (c < 0x7f)
				csi(t, (char)c);
		}
		break;
	case S_SKIP:
		if (c == 033)
			t->state = S_SKIP_ESC;
		else if (t->napc == (int)sizeof t->apcbuf)
			t->napc = -1;           /* zu lang */
		else if (t->napc >= 0)
			t->apcbuf[t->napc++] = (char)c;
		break;
	case S_OSC:
		if (c == 033 || c == 7) {
			osc(t);
			t->state = c == 7 ? S_TEXT : S_OSC_ESC;
		} else if (c >= ' ' && t->nosc < (int)sizeof t->osc - 1)
			t->osc[t->nosc++] = (char)c;
		break;
	case S_SKIP_ESC:
		if (c == '\\' && t->napc > 0 && t->apc)
			t->apc(t->ctx, t->apcbuf, t->napc);
		/* fall through */
	case S_OSC_ESC:                         /* ESC \ oder der Beginn einer neuen */
		t->state = S_ESC;
		t->ninter = 0;
		if (c == '\\')
			t->state = S_TEXT;
		else
			feed(t, c);
		break;
	case S_Y1:
		t->y52 = c - ' ';
		t->state = S_Y2;
		break;
	case S_Y2:
		go(t, c - ' ', t->y52 < t->rows ? t->y52 : t->cur.y);
		t->state = S_TEXT;
		break;
	}
}

void term_write(struct term *t, const char *buf, long n)
{
	int x = t->cur.x, y = t->cur.y;

	for (; n > 0; n--, buf++)
		feed(t, (unsigned char)*buf);
	if (x != t->cur.x || y != t->cur.y) {   /* der Cursor ist gewandert */
		if (y < t->rows)
			touch(t, y);
		touch(t, t->cur.y);
	}
}
