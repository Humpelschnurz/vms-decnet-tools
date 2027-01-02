/*
 * term.h - ein VT52/VT100/VT200 als Modell: Zeichen hinein, Bildschirminhalt
 * heraus. Ohne Betriebssystem, das Zeichnen macht window_win.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef TERM_H
#define TERM_H

#define TERM_COLS    132                /* hoechstens */
#define TERM_ROWS    72
#define TERM_HISTORY 20000              /* Zeilen Rueckblick, hoechstens */

enum { EMU_VT52, EMU_VT100, EMU_VT200, EMU_COUNT };

/* struct cell, attr */
#define A_BOLD   0x01
#define A_UNDER  0x02
#define A_BLINK  0x04
#define A_REV    0x08
#define A_HIDE   0x10
#define A_FG     0x20                   /* fg gilt, sonst Farbe des Fensters */
#define A_BG     0x40
#define A_PROT   0x80                   /* vor selektivem Loeschen geschuetzt */

/* struct line, size */
enum { LINE_NORMAL, LINE_WIDE, LINE_TOP, LINE_BOTTOM };

struct cell {
	unsigned short ch;              /* Unicode */
	unsigned char attr;
	unsigned char fg, bg;           /* 0 bis 255 wie bei xterm */
};

struct line {
	unsigned char size;             /* doppelt breit, doppelt hoch */
	unsigned char wrapped;          /* geht in der naechsten Zeile weiter */
	struct cell c[TERM_COLS];
};

struct term_cursor {
	int x, y, wrap;                 /* wrap: naechstes Zeichen beginnt eine Zeile */
	struct cell pen;
	unsigned char g[4], gl, gr;
	int origin;
};

struct term {
	/* duerfen NULL sein */
	void (*reply)(void *ctx, const char *s, int n);         /* an den Rechner */
	void (*bell)(void *ctx);
	void (*title)(void *ctx, const char *s);
	void (*apc)(void *ctx, const char *s, int n);           /* ESC _ ... ESC \ */
	void *ctx;

	int rows, cols;                 /* was der Rechner gerade sieht */
	int base_cols;                  /* aus den Einstellungen, 80 oder 132 */
	int emu;                        /* EMU_... aus den Einstellungen */
	int newline;                    /* LF auch als CR: eigene Meldungen */

	/* Zustand, nur lesen */
	struct line *screen[TERM_ROWS];
	unsigned char dirty[TERM_ROWS]; /* setzt term, loescht der Zeichner */
	struct term_cursor cur, saved;
	int top, bottom;                /* Rollbereich, beide einschliesslich */
	int vt52, appkeys, curkeys, visible, reverse, autowrap, insert, lnm;
	int shape;                      /* DECSCUSR, 0 = Einstellung */
	unsigned char tabs[TERM_COLS];

	struct line **hist;             /* Ring */
	int histmax, nhist;
	unsigned long pushed;           /* je in den Rueckblick geschobene Zeilen */

	/* Zerleger */
	int state, shift;
	char inter[4];
	int ninter, priv;
	int par[16], npar;
	char osc[80];
	int nosc, y52;
	char apcbuf[600];
	int napc;                       /* -1 = keine Folge dieser Art */
};

int  term_init(struct term *t, int rows, int cols, int history);        /* 0 = gut */
void term_reset(struct term *t);                /* wie aus- und eingeschaltet */
void term_write(struct term *t, const char *buf, long n);
void term_emulation(struct term *t, int emu);
void term_resize(struct term *t, int rows, int cols);
int  term_history(struct term *t, int lines);   /* Groesse aendern, 0 = gut */
void term_clear_history(struct term *t);
void term_dirty(struct term *t);                /* alles neu zeichnen */
/* Zeile nach laufender Nummer: pushed + y ist Bildschirmzeile y, davor liegt
   der Rueckblick. NULL = gibt es nicht (mehr) */
const struct line *term_line(const struct term *t, unsigned long number);
/* Text von (x0, n0) bis vor (x1, n1) als UTF-16 mit CR LF, block: Rechteck.
   malloc, NULL = nichts */
unsigned short *term_text(const struct term *t, int x0, unsigned long n0,
                          int x1, unsigned long n1, int block);
const char *term_emu_name(int emu);             /* wie CTERM es meldet */

#endif
