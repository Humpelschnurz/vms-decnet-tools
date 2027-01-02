/*
 * window_win.c - SIDTERM im eigenen Fenster (sidtermw.exe), statt con_win.c.
 *
 * Das Fenster hat einen eigenen Faden. So bleibt es bedienbar, waehrend das
 * Programm auf das Netz wartet, und die Verbindung lebt weiter, waehrend
 * jemand das Fenster zieht oder die Einstellungen offen hat. Beide Faeden
 * teilen sich das Terminalmodell (term.c) und die Tasten, geschuetzt durch cs.
 *
 * Gezeichnet wird in ein Bild im Speicher (pic), von dort in das Fenster.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _WIN32_WINNT 0x0A00
#define UNICODE
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/plat.h"
#include "common/keys.h"
#include "term.h"
#include "sprites.h"
#include "window.h"

#define CLASS       L"SIDTERM"
#define HOSTS       10

#define WM_DRAW     (WM_APP + 1)        /* das Modell hat sich geaendert */
#define WM_BELL     (WM_APP + 2)
#define WM_TITLE    (WM_APP + 3)
#define WM_CONNECT  (WM_APP + 4)        /* SendMessage, lParam struct connect */
#define WM_PICKED   (WM_APP + 5)        /* Dialog: Auswahl steht im Feld */
#define TIMER_BLINK 1
#define TIMER_KILL  2

static CRITICAL_SECTION cs;
static HWND win;
static HANDLE key_event, ready;
static volatile LONG stop, draw_posted;
static int raw;                         /* eine Sitzung laeuft */
static wchar_t again[400];              /* Argumente fuer "noch einmal" */

/* ---- Einstellungen ------------------------------------------------------------ */

enum { C_TEXT, C_BACK, C_BOLD, C_CURSOR, COLORS };

static struct settings {
	wchar_t face[LF_FACESIZE];
	int size;                       /* Zehntelpunkt */
	int boldfont;
	COLORREF color[COLORS];
	int emu, cols, rows, history;
	int underline, blink;           /* Cursor */
	int backspace;                  /* 1 = Ruecktaste sendet BS statt DEL */
	int bell;
	int x, y;                       /* Fenster, x = CW_USEDEFAULT: egal */
	char host[HOSTS][40];           /* zuletzt benutzt, LAT mit " (LAT)" */
} set = {
	L"Consolas", 130, 0, { RGB(204, 204, 204), RGB(12, 12, 12), RGB(255, 255, 255), RGB(204, 204, 204) },
	EMU_VT200, 80, 24, 2000, 0, 1, 0, 1, CW_USEDEFAULT, 0, { "" }
};

static const struct { const wchar_t *name; COLORREF color[COLORS]; } scheme[] = {
	{ L"White on black", { RGB(204, 204, 204), RGB(12, 12, 12), RGB(255, 255, 255), RGB(204, 204, 204) } },
	{ L"Green", { RGB(51, 224, 90), RGB(4, 18, 10), RGB(160, 255, 180), RGB(51, 224, 90) } },
	{ L"Amber", { RGB(255, 176, 0), RGB(24, 14, 0), RGB(255, 220, 140), RGB(255, 176, 0) } },
	{ L"Black on white", { RGB(32, 32, 32), RGB(250, 250, 245), RGB(0, 0, 0), RGB(32, 32, 32) } },
	{ L"White on blue", { RGB(214, 222, 240), RGB(16, 32, 96), RGB(255, 255, 255), RGB(255, 224, 96) } },
	{ L"Light blue (C64)", { RGB(160, 160, 255), RGB(64, 64, 200), RGB(255, 255, 255), RGB(160, 160, 255) } },
};
#define SCHEMES ((int)(sizeof scheme / sizeof scheme[0]))

static int clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static int set_path(wchar_t *path, const wchar_t *suffix)
{
	wchar_t dir[MAX_PATH];

	if (SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, dir) != S_OK || wcslen(dir) > MAX_PATH - 40)
		return -1;
	wcscat(dir, L"\\SIDTERM");
	CreateDirectoryW(dir, NULL);
	wsprintfW(path, L"%s\\sidtermw.cfg%s", dir, suffix);
	return 0;
}

static void set_load(struct settings *s)
{
	wchar_t path[MAX_PATH];
	char line[300], *v;
	FILE *f;
	int n, i, hosts = 0;

	if (set_path(path, L"") || !(f = _wfopen(path, L"r")))
		return;
	memset(s->host, 0, sizeof s->host);
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		v = strchr(line, ' ');
		if (line[0] == '#' || !v)
			continue;
		*v++ = 0;
		n = atoi(v);
		if (!strcmp(line, "font"))
			MultiByteToWideChar(CP_UTF8, 0, v, -1, s->face, LF_FACESIZE);
		else if (!strcmp(line, "size"))
			s->size = clamp(n, 40, 1500);
		else if (!strcmp(line, "boldfont"))
			s->boldfont = n != 0;
		else if (!strcmp(line, "emulation")) {
			for (i = 0; i < EMU_COUNT; i++)
				if (!strcmp(v, term_emu_name(i)))
					s->emu = i;
		} else if (!strcmp(line, "columns"))
			s->cols = n == 132 ? 132 : 80;
		else if (!strcmp(line, "lines"))
			s->rows = clamp(n, 10, TERM_ROWS);
		else if (!strcmp(line, "scrollback"))
			s->history = clamp(n, 0, TERM_HISTORY);
		else if (!strcmp(line, "underline"))
			s->underline = n != 0;
		else if (!strcmp(line, "blink"))
			s->blink = n != 0;
		else if (!strcmp(line, "backspace"))
			s->backspace = n != 0;
		else if (!strcmp(line, "bell"))
			s->bell = n != 0;
		else if (!strcmp(line, "position"))
			sscanf(v, "%d %d", &s->x, &s->y);
		else if (!strcmp(line, "host") && hosts < HOSTS)
			snprintf(s->host[hosts++], sizeof s->host[0], "%s", v);
		else if (!strncmp(line, "color", 5) && line[5] >= '0' && line[5] < '0' + COLORS) {
			unsigned c;

			if (sscanf(v, "%6x", &c) == 1)
				s->color[line[5] - '0'] = RGB(c >> 16 & 255, c >> 8 & 255, c & 255);
		}
	}
	fclose(f);
	s->face[LF_FACESIZE - 1] = 0;
}

/* host: zuletzt gewaehlter Rechner oder NULL. Andere Fenster schreiben die
   Liste der Rechner auch, deshalb kommt sie vorher frisch aus der Datei. */
static void set_save(const char *host)
{
	static struct settings file;
	wchar_t path[MAX_PATH], tmp[MAX_PATH];
	char face[LF_FACESIZE * 3];
	FILE *f;
	int i;

	set_load(&file);
	if (host) {
		for (i = 0; i < HOSTS - 1 && _stricmp(file.host[i], host) && file.host[i][0]; i++)
			;
		memmove(file.host[1], file.host[0], (size_t)i * sizeof file.host[0]);
		snprintf(file.host[0], sizeof file.host[0], "%s", host);
	}
	memcpy(set.host, file.host, sizeof set.host);
	if (set_path(path, L"") || set_path(tmp, L".tmp") || !(f = _wfopen(tmp, L"w")))
		return;
	WideCharToMultiByte(CP_UTF8, 0, set.face, -1, face, sizeof face, NULL, NULL);
	fprintf(f, "# SIDTERM window\nfont %s\nsize %d\nboldfont %d\n", face, set.size, set.boldfont);
	for (i = 0; i < COLORS; i++)
		fprintf(f, "color%d %02x%02x%02x\n", i, GetRValue(set.color[i]),
		        GetGValue(set.color[i]), GetBValue(set.color[i]));
	fprintf(f, "emulation %s\ncolumns %d\nlines %d\nscrollback %d\n",
	        term_emu_name(set.emu), set.cols, set.rows, set.history);
	fprintf(f, "underline %d\nblink %d\nbackspace %d\nbell %d\n", set.underline, set.blink,
	        set.backspace, set.bell);
	if (set.x != CW_USEDEFAULT)
		fprintf(f, "position %d %d\n", set.x, set.y);
	for (i = 0; i < HOSTS && set.host[i][0]; i++)
		fprintf(f, "host %s\n", set.host[i]);
	if (!fclose(f))
		MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
}

/* ---- Modell und Tasten ----------------------------------------------------------- */

static struct term term;
static struct sprites spr;
static int view;                        /* so viele Zeilen zurueckgeblaettert */

static struct { char *p; size_t len, pos, size; } keyq;

static void redraw(void)
{
	if (win && !InterlockedExchange(&draw_posted, 1))
		PostMessageW(win, WM_DRAW, 0, 0);
}

static void key_push(const char *s, size_t n)
{
	EnterCriticalSection(&cs);
	if (keyq.pos == keyq.len)
		keyq.pos = keyq.len = 0;
	if (keyq.len + n > keyq.size) {
		size_t size = (keyq.len + n) * 2 + 256;
		char *p = realloc(keyq.p, size);

		if (p) {
			keyq.p = p;
			keyq.size = size;
		}
	}
	if (keyq.len + n <= keyq.size) {
		memcpy(keyq.p + keyq.len, s, n);
		keyq.len += n;
		SetEvent(key_event);
	}
	LeaveCriticalSection(&cs);
}

/* getippt: zeigt wieder den aktuellen Bildschirm */
static void key_typed(const char *s, int n)
{
	EnterCriticalSection(&cs);
	if (view) {
		view = 0;
		term_dirty(&term);
		redraw();
	}
	LeaveCriticalSection(&cs);
	key_push(s, (size_t)n);
}

static void on_reply(void *ctx, const char *s, int n)
{
	(void)ctx;
	if (raw)
		key_push(s, (size_t)n);
}

static void on_bell(void *ctx)
{
	(void)ctx;
	PostMessageW(win, WM_BELL, 0, 0);
}

static void on_apc(void *ctx, const char *s, int n)
{
	(void)ctx;
	spr_sequence(&spr, s, (unsigned)n);
}

static char title[100], node[40];

static void on_title(void *ctx, const char *s)
{
	(void)ctx;
	snprintf(title, sizeof title, "%s", s);
	PostMessageW(win, WM_TITLE, 0, 0);
}

/* ---- Zeichnen ------------------------------------------------------------------------ */

static struct {
	HDC dc;
	HBITMAP bmp;
	unsigned *bits;
	HDC dc2;                        /* dasselbe mit Sprites */
	HBITMAP bmp2;
	unsigned *bits2;
	int w, h;                       /* des Bildes */
	int cw, ch;                     /* einer Zelle */
	int ox, oy;                     /* Lage im Fenster */
	int px;                         /* Schriftgroesse */
	int narrow;                     /* 132 Spalten, wo 80 vorgesehen sind */
	int cols, rows;
	HFONT font[2][3];               /* fett; normal, breit, breit und hoch */
	HBRUSH half;                    /* Punktmuster */
} pic;

static struct {
	int on, block, dragging;
	int x0, x1;                     /* Spaltengrenzen */
	unsigned long n0, n1;           /* laufende Zeilennummern */
} sel;

static int blink_on = 1, focused, cursor_row = -1;
static int dpi = 96;

static HFONT make_font(int px, int w, int bold)
{
	return CreateFontW(-px, w, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
	                   OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
	                   FIXED_PITCH | FF_MODERN, set.face);
}

static void metrics(int px, int *cw, int *ch)
{
	HFONT f = make_font(px, 0, 0), old = SelectObject(pic.dc, f);
	TEXTMETRICW tm;
	SIZE s;

	GetTextMetricsW(pic.dc, &tm);
	GetTextExtentPoint32W(pic.dc, L"0000000000", 10, &s);
	*cw = clamp((int)(s.cx + 5) / 10, 1, 500);
	*ch = clamp((int)tm.tmHeight, 1, 500);
	SelectObject(pic.dc, old);
	DeleteObject(f);
}

static HFONT font(int bold, int size)
{
	int kind = size == LINE_NORMAL ? 0 : size == LINE_WIDE ? 1 : 2;
	HFONT *f = &pic.font[bold && set.boldfont][kind];

	if (!*f)
		*f = make_font(kind == 2 ? pic.px * 2 : pic.px,
		               kind == 1 ? pic.cw * 2 : kind == 0 && pic.narrow ? pic.cw : 0,
		               bold && set.boldfont);
	return *f;
}

static void drop_fonts(void)
{
	int i;

	SelectObject(pic.dc, GetStockObject(SYSTEM_FONT));
	for (i = 0; i < 6; i++) {
		if (pic.font[i / 3][i % 3])
			DeleteObject(pic.font[i / 3][i % 3]);
		pic.font[i / 3][i % 3] = NULL;
	}
}

static COLORREF palette(int c)
{
	static const COLORREF base[16] = {
		RGB(0, 0, 0), RGB(205, 49, 49), RGB(30, 180, 90), RGB(200, 160, 30),
		RGB(60, 110, 220), RGB(190, 70, 190), RGB(40, 170, 200), RGB(205, 205, 205),
		RGB(110, 110, 110), RGB(255, 95, 95), RGB(80, 240, 130), RGB(255, 225, 90),
		RGB(110, 160, 255), RGB(240, 120, 240), RGB(100, 225, 245), RGB(255, 255, 255)
	};
	static const unsigned char step[6] = { 0, 95, 135, 175, 215, 255 };

	if (c < 16)
		return base[c];
	if (c >= 232)
		return RGB(8 + (c - 232) * 10, 8 + (c - 232) * 10, 8 + (c - 232) * 10);
	c -= 16;
	return RGB(step[c / 36], step[c / 6 % 6], step[c % 6]);
}

static void fill(int x, int y, int w, int h, COLORREF c)
{
	RECT r = { x, y, x + w, y + h };

	SetBkColor(pic.dc, c);
	ExtTextOutW(pic.dc, 0, 0, ETO_OPAQUE, &r, NULL, 0, NULL);
}

/* Rahmen, Messlinien und Punktmuster selbst zeichnen: So schliessen sie in
   jeder Schrift lueckenlos an. 0 = kein solches Zeichen */
static int draw_box(unsigned ch, int x, int y, int w, int h, COLORREF fg, COLORREF bg)
{
	enum { L = 1, R = 2, U = 4, D = 8 };
	int arms, t = clamp(pic.ch / 14, 1, 20);
	int mx = x + (w - t) / 2, my = y + (h - t) / 2;

	switch (ch) {
	case 0x2500: arms = L | R; break;
	case 0x2502: arms = U | D; break;
	case 0x250c: arms = R | D; break;
	case 0x2510: arms = L | D; break;
	case 0x2514: arms = R | U; break;
	case 0x2518: arms = L | U; break;
	case 0x251c: arms = U | D | R; break;
	case 0x2524: arms = U | D | L; break;
	case 0x252c: arms = L | R | D; break;
	case 0x2534: arms = L | R | U; break;
	case 0x253c: arms = L | R | U | D; break;
	case 0x23ba: fill(x, y + h / 10, w, t, fg); return 1;
	case 0x23bb: fill(x, y + h * 3 / 10, w, t, fg); return 1;
	case 0x23bc: fill(x, y + h * 7 / 10, w, t, fg); return 1;
	case 0x23bd: fill(x, y + h * 9 / 10, w, t, fg); return 1;
	case 0x2592:
		SetTextColor(pic.dc, bg);
		SetBkColor(pic.dc, fg);
		SelectObject(pic.dc, pic.half);
		PatBlt(pic.dc, x, y, w, h, PATCOPY);
		return 1;
	default:
		return 0;
	}
	if (arms & L)
		fill(x, my, mx - x + t, t, fg);
	if (arms & R)
		fill(mx, my, x + w - mx, t, fg);
	if (arms & U)
		fill(mx, y, t, my - y + t, fg);
	if (arms & D)
		fill(mx, my, t, y + h - my, fg);
	return 1;
}

static int selected(int x, unsigned long n)
{
	unsigned long a = sel.n0, b = sel.n1;
	int xa = sel.x0, xb = sel.x1;

	if (!sel.on)
		return 0;
	if (a > b || (a == b && xa > xb)) {
		a = sel.n1, b = sel.n0;
		xa = sel.x1, xb = sel.x0;
	}
	if (n < a || n > b)
		return 0;
	if (sel.block)
		return x >= (xa < xb ? xa : xb) && x < (xa < xb ? xb : xa);
	return (n > a || x >= xa) && (n < b || x < xb);
}

struct look { COLORREF fg, bg; int bold, under; };

static struct look look(const struct cell *c, int marked)
{
	struct look k;
	COLORREF x;

	k.bold = (c->attr & A_BOLD) != 0;
	k.under = (c->attr & A_UNDER) != 0;
	k.fg = c->attr & A_FG ? palette(c->fg < 8 && k.bold ? c->fg + 8 : c->fg) :
	       set.color[k.bold ? C_BOLD : C_TEXT];
	k.bg = c->attr & A_BG ? palette(c->bg) : set.color[C_BACK];
	if (((c->attr & A_REV) != 0) ^ marked ^ term.reverse) {
		x = k.fg;
		k.fg = k.bg;
		k.bg = x;
	}
	if ((c->attr & A_HIDE) || ((c->attr & A_BLINK) && !blink_on))
		k.fg = k.bg, k.under = 0;
	return k;
}

/* wo der Cursor gerade zu sehen ist, als Zeile des Fensters, -1 = nirgends */
static int cursor_at(void)
{
	int y = term.cur.y + view, blinks = term.shape ? term.shape & 1 : set.blink;

	if (!term.visible || stop || y >= term.rows || (focused && blinks && !blink_on))
		return -1;
	return y;
}

/* Zeile y des Fensters in das Bild; enthaelt sie Blinkendes, 1 */
static int draw_row(int y, int cursor)
{
	static wchar_t text[TERM_COLS];
	static INT dx[TERM_COLS];
	unsigned long n = term.pushed - (unsigned long)view + (unsigned long)y;
	const struct line *l = term_line(&term, n);
	int wide, w, h = pic.ch, cols, x, e, top = y * pic.ch, blinking = 0;
	int under = term.shape ? term.shape >= 3 : set.underline, cx = -1, t;
	struct look k, m;
	RECT r;

	if (!l) {
		fill(0, top, pic.w, h, set.color[C_BACK]);
		return 0;
	}
	wide = l->size != LINE_NORMAL;
	w = wide ? pic.cw * 2 : pic.cw;
	cols = wide ? term.cols / 2 : term.cols;
	if (cursor)
		cx = term.cur.x;
	for (x = 0; x < cols; x = e) {
		blinking |= l->c[x].attr & A_BLINK;
		k = look(&l->c[x], selected(x, n));
		if (x == cx && !under && focused) {
			k.bg = set.color[C_CURSOR];
			k.fg = set.color[C_BACK];
		}
		for (e = x; e < cols; e++) {
			if (e > x) {
				if (e == cx || x == cx)
					break;
				m = look(&l->c[e], selected(e, n));
				if (m.fg != k.fg || m.bg != k.bg || m.bold != k.bold || m.under != k.under)
					break;
				blinking |= l->c[e].attr & A_BLINK;
			}
			text[e - x] = l->c[e].ch;
			dx[e - x] = w;
		}
		fill(x * w, top, (e - x) * w, h, k.bg);
		for (t = x; t < e; t++)
			if (text[t - x] >= 0x2300 && text[t - x] < 0x2600 &&
			    draw_box(text[t - x], t * w, top, w, h, k.fg, k.bg))
				text[t - x] = ' ';
		r.left = x * w;
		r.top = top;
		r.right = e * w;
		r.bottom = top + h;
		SelectObject(pic.dc, font(k.bold, l->size));
		SetTextColor(pic.dc, k.fg);
		SetBkMode(pic.dc, TRANSPARENT);
		ExtTextOutW(pic.dc, r.left, l->size == LINE_BOTTOM ? top - h : top, ETO_CLIPPED, &r,
		            text, (UINT)(e - x), dx);
		t = clamp(pic.ch / 14, 1, 20);
		if (k.under && l->size != LINE_TOP)
			fill(r.left, top + h - t - h / 20, r.right - r.left, t, k.fg);
	}
	if (cx >= 0 && !focused) {
		HBRUSH b = CreateSolidBrush(set.color[C_CURSOR]);

		SetRect(&r, cx * w, top, cx * w + w, top + h);
		FrameRect(pic.dc, &r, b);
		DeleteObject(b);
	} else if (cx >= 0 && under)
		fill(cx * w, top + h - clamp(h / 8, 2, 50), w, clamp(h / 8, 2, 50), set.color[C_CURSOR]);
	return blinking != 0;
}

static unsigned char blinking[TERM_ROWS];

static unsigned rgb(COLORREF c)
{
	return (unsigned)GetRValue(c) << 16 | (unsigned)GetGValue(c) << 8 | GetBValue(c);
}

/* Text und Sprites zusammen in das zweite Bild, 0 = es gibt keine Sprites */
static int draw_sprites(void)
{
	struct spr_image im;

	if (!spr_visible(&spr) || !pic.bits || !pic.bits2)
		return 0;
	memcpy(pic.bits2, pic.bits, (size_t)pic.w * (size_t)pic.h * 4);
	im.from = pic.bits;
	im.to = pic.bits2;
	im.w = pic.w;
	im.h = pic.h;
	im.cw = pic.cw;
	im.ch = pic.ch;
	im.oy = view * pic.ch;
	im.back = rgb(set.color[term.reverse ? C_TEXT : C_BACK]);
	spr_draw(&spr, &im);
	return 1;
}

static void paint(void)
{
	PAINTSTRUCT ps;
	HDC dc;
	HBRUSH b;
	RECT r;
	int y, cur, both = 0;

	EnterCriticalSection(&cs);
	if (pic.bmp && pic.rows == term.rows && pic.cols == term.cols) {
		cur = cursor_at();
		if (cursor_row >= 0 && cursor_row < term.rows)
			term.dirty[cursor_row] = 1;
		if (cur >= 0)
			term.dirty[cur] = 1;
		if (view)
			term_dirty(&term);
		cursor_row = cur;
		for (y = 0; y < term.rows; y++)
			if (term.dirty[y]) {
				blinking[y] = (unsigned char)draw_row(y, y == cur);
				term.dirty[y] = 0;
			}
		GdiFlush();
		both = draw_sprites();
	}
	LeaveCriticalSection(&cs);
	dc = BeginPaint(win, &ps);
	BitBlt(dc, pic.ox, pic.oy, pic.w, pic.h, both ? pic.dc2 : pic.dc, 0, 0, SRCCOPY);
	ExcludeClipRect(dc, pic.ox, pic.oy, pic.ox + pic.w, pic.oy + pic.h);
	GetClientRect(win, &r);
	b = CreateSolidBrush(set.color[term.reverse ? C_TEXT : C_BACK]);
	FillRect(dc, &r, b);
	DeleteObject(b);
	EndPaint(win, &ps);
}

/* ---- Groesse ------------------------------------------------------------------------------ */

static int margin(void)
{
	return MulDiv(4, dpi, 96);
}

static int px_of(int size)
{
	return clamp(MulDiv(size, dpi, 720), 4, 400);
}

/* richtet das Bild nach der Groesse des Fensters ein */
static void layout(void)
{
	BITMAPINFO bi;
	HBITMAP bmp;
	void *bits;
	RECT r;
	int w, h, px, cw, ch, cw2, ch2;

	GetClientRect(win, &r);
	w = r.right - 2 * margin();
	h = r.bottom - 2 * margin();
	if (IsIconic(win) || r.right <= 0 || w < 80 || h < 20)
		return;
	EnterCriticalSection(&cs);
	/* die eingestellte Schrift, wenn das Fenster dafuer gemacht ist, sonst
	   die groesste, die hineinpasst */
	px = px_of(set.size);
	metrics(px, &cw, &ch);
	if (cw * set.cols != w || ch * term.rows != h) {
		while (px > 4 && (cw * set.cols > w || ch * term.rows > h))
			metrics(--px, &cw, &ch);
		for (;;) {
			metrics(px + 1, &cw2, &ch2);
			if (cw2 * set.cols > w || ch2 * term.rows > h || px >= 400)
				break;
			px++, cw = cw2, ch = ch2;
		}
		set.size = MulDiv(px, 720, dpi);
	}
	drop_fonts();
	pic.px = px;
	pic.narrow = term.cols > set.cols;
	pic.cw = pic.narrow ? clamp(w / term.cols, 1, cw) : cw;
	pic.ch = ch;
	pic.cols = term.cols;
	pic.rows = term.rows;
	pic.w = pic.cw * pic.cols;
	pic.h = pic.ch * pic.rows;
	pic.ox = (r.right - pic.w) / 2;
	pic.oy = (r.bottom - pic.h) / 2;
	memset(&bi, 0, sizeof bi);
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = pic.w;
	bi.bmiHeader.biHeight = -pic.h;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bmp = CreateDIBSection(pic.dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	if (bmp) {
		SelectObject(pic.dc, bmp);
		if (pic.bmp)
			DeleteObject(pic.bmp);
		pic.bmp = bmp;
		pic.bits = bits;
	}
	bmp = bmp ? CreateDIBSection(pic.dc2, &bi, DIB_RGB_COLORS, &bits, NULL, 0) : NULL;
	pic.bits2 = NULL;
	if (bmp) {
		SelectObject(pic.dc2, bmp);
		if (pic.bmp2)
			DeleteObject(pic.bmp2);
		pic.bmp2 = bmp;
		pic.bits2 = bits;
	}
	term_dirty(&term);
	LeaveCriticalSection(&cs);
	InvalidateRect(win, NULL, FALSE);
}

static int full;                        /* Vollbild */

/* macht das Fenster passend zu Schrift, Zeilen und Spalten */
static void fit_window(void)
{
	MONITORINFO mi = { sizeof mi, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, 0 };
	RECT r = { 0, 0, 0, 0 }, now;
	int cw, ch, w, h;

	if (full || IsZoomed(win)) {
		layout();
		return;
	}
	metrics(px_of(set.size), &cw, &ch);
	r.right = cw * set.cols + 2 * margin() + GetSystemMetricsForDpi(SM_CXVSCROLL, (UINT)dpi);
	r.bottom = ch * set.rows + 2 * margin();
	AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, TRUE, 0, (UINT)dpi);
	w = r.right - r.left;
	h = r.bottom - r.top;
	GetWindowRect(win, &now);
	GetMonitorInfoW(MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST), &mi);
	w = clamp(w, 200, mi.rcWork.right - mi.rcWork.left);
	h = clamp(h, 100, mi.rcWork.bottom - mi.rcWork.top);
	now.left = clamp(now.left, mi.rcWork.left - 8, mi.rcWork.right - w + 8);
	now.top = clamp(now.top, mi.rcWork.top, mi.rcWork.bottom - h + 8);
	SetWindowPos(win, NULL, now.left, now.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
	layout();
}

static void zoom(int dir)
{
	int px = px_of(set.size);

	px = clamp(px + dir * (px / 16 + 1), 6, 200);
	set.size = MulDiv(px, 720, dpi);
	if (!full && !IsZoomed(win))
		fit_window();
	set_save(NULL);
}

static void full_screen(void)
{
	static WINDOWPLACEMENT old = { sizeof old, 0, 0, { 0, 0 }, { 0, 0 }, { 0, 0, 0, 0 } };
	static HMENU menu;
	static int size;
	LONG style = GetWindowLongW(win, GWL_STYLE);
	MONITORINFO mi = { sizeof mi, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, 0 };

	if (!full) {
		GetWindowPlacement(win, &old);
		GetMonitorInfoW(MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST), &mi);
		menu = GetMenu(win);
		size = set.size;
		full = 1;
		SetMenu(win, NULL);
		SetWindowLongW(win, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW & ~WS_VSCROLL);
		SetWindowPos(win, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
		             mi.rcMonitor.right - mi.rcMonitor.left,
		             mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
	} else {
		SetWindowLongW(win, GWL_STYLE, style | WS_OVERLAPPEDWINDOW | WS_VSCROLL);
		SetMenu(win, menu);
		set.size = size;
		SetWindowPlacement(win, &old);
		SetWindowPos(win, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
		             SWP_FRAMECHANGED);
		full = 0;
		layout();
	}
}

static void scroll_bar(void)
{
	static int max = -1, page, pos;
	SCROLLINFO si = { sizeof si, SIF_ALL | SIF_DISABLENOSCROLL, 0, 0, 0, 0, 0 };

	EnterCriticalSection(&cs);
	si.nMax = term.nhist + term.rows - 1;
	si.nPage = (UINT)term.rows;
	si.nPos = term.nhist - view;
	LeaveCriticalSection(&cs);
	if (full || (si.nMax == max && (int)si.nPage == page && si.nPos == pos))
		return;
	max = si.nMax;
	page = (int)si.nPage;
	pos = si.nPos;
	SetScrollInfo(win, SB_VERT, &si, TRUE);
}

static void scroll_to(int lines)
{
	EnterCriticalSection(&cs);
	view = clamp(lines, 0, term.nhist);
	term_dirty(&term);
	LeaveCriticalSection(&cs);
	redraw();
}

/* ---- Zwischenablage ------------------------------------------------------------------------- */

static void copy(void)
{
	unsigned short *s = NULL;
	HGLOBAL g;
	size_t n;

	EnterCriticalSection(&cs);
	if (sel.on) {
		int back = sel.n0 > sel.n1 || (sel.n0 == sel.n1 && sel.x0 > sel.x1);
		int xa = back ? sel.x1 : sel.x0, xb = back ? sel.x0 : sel.x1;

		if (sel.block && xa > xb) {
			int x = xa;

			xa = xb;
			xb = x;
		}
		s = term_text(&term, xa, back ? sel.n1 : sel.n0, xb, back ? sel.n0 : sel.n1, sel.block);
		sel.on = 0;
		term_dirty(&term);
	}
	LeaveCriticalSection(&cs);
	redraw();
	if (!s)
		return;
	n = (wcslen(s) + 1) * sizeof *s;
	g = GlobalAlloc(GMEM_MOVEABLE, n);
	if (g && OpenClipboard(win)) {
		memcpy(GlobalLock(g), s, n);
		GlobalUnlock(g);
		EmptyClipboard();
		if (SetClipboardData(CF_UNICODETEXT, g))
			g = NULL;
		CloseClipboard();
	}
	if (g)
		GlobalFree(g);
	free(s);
}

/* Text als Tasten. Steuerzeichen bleiben draussen, sonst koennte kopierter
   Text Befehle ausloesen, die man nicht sieht. */
static void paste(void)
{
	static const struct { wchar_t from; char to; } like[] = {
		{ 0x2018, '\'' }, { 0x2019, '\'' }, { 0x201a, '\'' }, { 0x201c, '"' }, { 0x201d, '"' },
		{ 0x201e, '"' }, { 0x2010, '-' }, { 0x2011, '-' }, { 0x2013, '-' }, { 0x2014, '-' },
		{ 0x2026, '.' }, { 0xa0, ' ' }
	};
	const wchar_t *s;
	HGLOBAL g;
	char *buf;
	size_t n = 0, i;
	int after_cr = 0;

	if (!OpenClipboard(win))
		return;
	g = GetClipboardData(CF_UNICODETEXT);
	s = g ? GlobalLock(g) : NULL;
	buf = s ? malloc(wcslen(s) + 1) : NULL;
	for (; buf && *s; s++) {
		wchar_t c = *s;

		for (i = 0; i < sizeof like / sizeof like[0]; i++)
			if (c == like[i].from)
				c = (wchar_t)like[i].to;
		if (c == '\n')                  /* CR LF ist schon mit CR erledigt */
			c = after_cr ? 0 : '\r';
		after_cr = *s == '\r';
		if (c >= 0x2500 && c <= 0x253c)
			c = c == 0x2500 ? '-' : c == 0x2502 ? '|' : '+';
		if (c == '\r' || c == '\t' || (c >= ' ' && c < 0x7f) || (c > 0xa0 && c <= 0xff))
			buf[n++] = (char)c;
		else if (c > 0xff)
			buf[n++] = '?';
	}
	if (g)
		GlobalUnlock(g);
	CloseClipboard();
	if (n)
		key_typed(buf, (int)n);
	free(buf);
}

/* ---- Maus ------------------------------------------------------------------------------------- */

static void mouse_cell(LPARAM lp, int edge, int *x, unsigned long *n)
{
	int mx = GET_X_LPARAM(lp) - pic.ox, my = GET_Y_LPARAM(lp) - pic.oy, y, w = pic.cw;
	const struct line *l;

	y = clamp(my < 0 ? 0 : my / pic.ch, 0, term.rows - 1);
	*n = term.pushed - (unsigned long)view + (unsigned long)y;
	l = term_line(&term, *n);
	if (l && l->size)
		w *= 2;
	*x = clamp((mx + (edge ? w / 2 : 0)) / w, 0, term.cols);
}

static void mouse(UINT msg, WPARAM wp, LPARAM lp)
{
	const struct line *l;
	unsigned long n;
	int x;

	if (!pic.cw)
		return;
	EnterCriticalSection(&cs);
	switch (msg) {
	case WM_LBUTTONDOWN:
		SetCapture(win);
		sel.dragging = 1;
		sel.on = 0;
		sel.block = GetKeyState(VK_MENU) < 0;
		mouse_cell(lp, 1, &sel.x0, &sel.n0);
		break;
	case WM_MOUSEMOVE:
		if (!sel.dragging || !(wp & MK_LBUTTON))
			goto out;
		if (GET_Y_LPARAM(lp) < 0)
			view = clamp(view + 1, 0, term.nhist);
		else if (GET_Y_LPARAM(lp) > pic.oy + pic.h)
			view = clamp(view - 1, 0, term.nhist);
		mouse_cell(lp, 1, &sel.x1, &sel.n1);
		sel.on = sel.x0 != sel.x1 || sel.n0 != sel.n1;
		break;
	case WM_LBUTTONDBLCLK:                  /* ein Wort */
		mouse_cell(lp, 0, &x, &n);
		l = term_line(&term, n);
		if (!l || x >= term.cols || l->c[x].ch == ' ')
			break;
		sel.n0 = sel.n1 = n;
		sel.x0 = sel.x1 = x;
		while (sel.x0 > 0 && l->c[sel.x0 - 1].ch != ' ')
			sel.x0--;
		while (sel.x1 < term.cols && l->c[sel.x1].ch != ' ')
			sel.x1++;
		sel.on = 1;
		sel.block = 0;
		break;
	}
	term_dirty(&term);
out:
	LeaveCriticalSection(&cs);
	redraw();
}

/* ---- Tastatur -------------------------------------------------------------------------------- */

static int down(int vk)
{
	return GetKeyState(vk) < 0;
}

static int key_modes(void)
{
	int m = 0;

	EnterCriticalSection(&cs);
	if (term.appkeys)
		m |= KM_KEYPAD;
	if (term.curkeys)
		m |= KM_CURSOR;
	if (term.vt52)
		m |= KM_VT52;
	else if (term.emu != EMU_VT200)
		m |= KM_VT100;
	LeaveCriticalSection(&cs);
	return m;
}

/* 1 = erledigt, sonst kommt das Zeichen mit WM_CHAR */
static int key_down(unsigned vk, LPARAM lp)
{
	unsigned long state = 0;
	char out[16];
	int n, ctrl = down(VK_CONTROL), shift = down(VK_SHIFT), alt = down(VK_MENU), rep = LOWORD(lp);

	if (ctrl && shift && !alt && (vk == 'C' || vk == 'V')) {
		vk == 'C' ? copy() : paste();
		return 1;
	}
	if (ctrl && !alt && (vk == VK_OEM_PLUS || (vk == VK_OEM_MINUS && !shift))) {
		zoom(vk == VK_OEM_PLUS ? 1 : -1);
		return 1;
	}
	if (shift && !ctrl && !alt && (vk == VK_PRIOR || vk == VK_NEXT) && (lp & 1 << 24)) {
		scroll_to(view + (vk == VK_PRIOR ? 1 : -1) * (term.rows - 1));
		return 1;
	}
	if (down(VK_RMENU))
		state |= 1;
	if (down(VK_LMENU))
		state |= 2;
	if (ctrl)
		state |= 8;
	if (shift)
		state |= 0x10;
	if (lp & 1 << 24)
		state |= 0x100;
	n = key_vt(vk, 0, state, key_modes(), out);
	if (!n)
		return 0;
	if (vk == VK_BACK && set.backspace)
		out[0] = (char)(out[0] == 0x7f ? 8 : 0x7f);
	for (; rep > 0; rep--)
		key_typed(out, n);
	return 1;
}

/* ---- Dialoge ---------------------------------------------------------------------------------- */

static int CALLBACK add_font(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp)
{
	(void)tm;
	if ((type & TRUETYPE_FONTTYPE || !(type & RASTER_FONTTYPE)) && lf->lfFaceName[0] != '@' &&
	    SendMessageW((HWND)lp, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)lf->lfFaceName) < 0)
		SendMessageW((HWND)lp, CB_ADDSTRING, 0, (LPARAM)lf->lfFaceName);
	return 1;
}

/* EnumFontFamiliesEx nennt alle Schriften; nur die mit fester Breite nehmen */
static int CALLBACK fixed_font(const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp)
{
	return (lf->lfPitchAndFamily & 3) == FIXED_PITCH ? add_font(lf, tm, type, lp) : 1;
}

static void combo(HWND d, int id, const wchar_t *const *s, int n, int pick)
{
	int i;

	for (i = 0; i < n; i++)
		SendDlgItemMessageW(d, id, CB_ADDSTRING, 0, (LPARAM)s[i]);
	SendDlgItemMessageW(d, id, CB_SETCURSEL, (WPARAM)pick, 0);
}

static int picked(HWND d, int id)
{
	return (int)SendDlgItemMessageW(d, id, CB_GETCURSEL, 0, 0);
}

static struct settings edit, before;    /* im Dialog, und vor seinem Beginn */

static void show_scheme(HWND d)
{
	int i;

	for (i = 0; i < SCHEMES && memcmp(scheme[i].color, edit.color, sizeof edit.color); i++)
		;
	SendDlgItemMessageW(d, IDC_SCHEME, CB_SETCURSEL, (WPARAM)i, 0);
	for (i = 0; i < COLORS; i++)
		InvalidateRect(GetDlgItem(d, IDC_COLOR0 + i), NULL, FALSE);
}

static void settings_init(HWND d)
{
	static const wchar_t *const sizes[] = { L"8", L"9", L"10", L"11", L"12", L"13", L"14", L"16",
	                                        L"18", L"20", L"24", L"28", L"32" };
	static const wchar_t *const emus[] = { L"VT52", L"VT100", L"VT200 (VT220)" };
	static const wchar_t *const cols[] = { L"80", L"132" };
	static const wchar_t *const rows[] = { L"24", L"25", L"36", L"48", L"60" };
	static const wchar_t *const hist[] = { L"0", L"500", L"2000", L"5000", L"20000" };
	static const wchar_t *const shapes[] = { L"Block", L"Line" };
	static const wchar_t *const bs[] = { L"DEL", L"BS" };
	const wchar_t *names[SCHEMES + 1];
	LOGFONTW lf;
	wchar_t s[40];
	HDC dc = GetDC(d);
	int i;

	memset(&lf, 0, sizeof lf);
	lf.lfCharSet = ANSI_CHARSET;
	EnumFontFamiliesExW(dc, &lf, fixed_font, (LPARAM)GetDlgItem(d, IDC_FACE), 0);
	ReleaseDC(d, dc);
	if (SendDlgItemMessageW(d, IDC_FACE, CB_SELECTSTRING, (WPARAM)-1, (LPARAM)set.face) < 0)
		SendDlgItemMessageW(d, IDC_FACE, CB_SETCURSEL, 0, 0);
	combo(d, IDC_POINTS, sizes, sizeof sizes / sizeof sizes[0], -1);
	wsprintfW(s, set.size % 10 ? L"%d.%d" : L"%d", set.size / 10, set.size % 10);
	SetDlgItemTextW(d, IDC_POINTS, s);
	CheckDlgButton(d, IDC_BOLDFONT, (UINT)set.boldfont);
	for (i = 0; i < SCHEMES; i++)
		names[i] = scheme[i].name;
	names[i] = L"Own colours";
	combo(d, IDC_SCHEME, names, SCHEMES + 1, 0);
	show_scheme(d);
	combo(d, IDC_EMU, emus, EMU_COUNT, set.emu);
	combo(d, IDC_COLS, cols, 2, set.cols == 132);
	combo(d, IDC_ROWS, rows, sizeof rows / sizeof rows[0], -1);
	SetDlgItemInt(d, IDC_ROWS, (UINT)set.rows, FALSE);
	combo(d, IDC_HISTORY, hist, sizeof hist / sizeof hist[0], -1);
	SetDlgItemInt(d, IDC_HISTORY, (UINT)set.history, FALSE);
	combo(d, IDC_SHAPE, shapes, 2, set.underline);
	CheckDlgButton(d, IDC_BLINK, (UINT)set.blink);
	combo(d, IDC_BACKSPACE, bs, 2, set.backspace);
	CheckDlgButton(d, IDC_BELL, (UINT)set.bell);
}

/* liest den Dialog nach edit; wer: Steuerelement, dessen Auswahl noch nicht im
   Textfeld steht */
static void settings_read(HWND d, int who)
{
	wchar_t s[LF_FACESIZE] = L"", *p;
	int v;
	BOOL ok;

	v = picked(d, IDC_FACE);
	if (v >= 0 && SendDlgItemMessageW(d, IDC_FACE, CB_GETLBTEXTLEN, (WPARAM)v, 0) < LF_FACESIZE)
		SendDlgItemMessageW(d, IDC_FACE, CB_GETLBTEXT, (WPARAM)v, (LPARAM)edit.face);
	if (who == IDC_POINTS && picked(d, IDC_POINTS) >= 0)
		SendDlgItemMessageW(d, IDC_POINTS, CB_GETLBTEXT, (WPARAM)picked(d, IDC_POINTS), (LPARAM)s);
	else
		GetDlgItemTextW(d, IDC_POINTS, s, LF_FACESIZE);
	v = (int)wcstol(s, &p, 10) * 10;
	if (*p == '.' || *p == ',')
		v += p[1] >= '0' && p[1] <= '9' ? p[1] - '0' : 0;
	if (v >= 40 && v <= 1500)
		edit.size = v;
	edit.boldfont = IsDlgButtonChecked(d, IDC_BOLDFONT) == BST_CHECKED;
	edit.emu = clamp(picked(d, IDC_EMU), 0, EMU_COUNT - 1);
	edit.cols = picked(d, IDC_COLS) == 1 ? 132 : 80;
	v = (int)GetDlgItemInt(d, IDC_ROWS, &ok, FALSE);
	if (ok)
		edit.rows = clamp(v, 10, TERM_ROWS);
	v = (int)GetDlgItemInt(d, IDC_HISTORY, &ok, FALSE);
	if (ok)
		edit.history = clamp(v, 0, TERM_HISTORY);
	edit.underline = picked(d, IDC_SHAPE) == 1;
	edit.blink = IsDlgButtonChecked(d, IDC_BLINK) == BST_CHECKED;
	edit.backspace = picked(d, IDC_BACKSPACE) == 1;
	edit.bell = IsDlgButtonChecked(d, IDC_BELL) == BST_CHECKED;
}

/* all: auch, was den Bildschirminhalt betrifft, sonst nur das Aussehen */
static void settings_use(const struct settings *s, int all)
{
	int resize, emu, cols, rows, hist;

	EnterCriticalSection(&cs);
	resize = wcscmp(s->face, set.face) || s->size != set.size;
	wcscpy(set.face, s->face);
	set.size = s->size;
	set.boldfont = s->boldfont;
	memcpy(set.color, s->color, sizeof set.color);
	set.underline = s->underline;
	set.blink = s->blink;
	if (all) {
		emu = s->emu, cols = s->cols, rows = s->rows, hist = s->history;
		if (emu != set.emu)
			term_emulation(&term, emu);
		if (rows != set.rows || cols != set.cols) {
			term_resize(&term, rows, cols);
			resize = 1;
		}
		term_history(&term, hist);
		view = clamp(view, 0, term.nhist);
		set.emu = emu, set.cols = cols, set.rows = rows, set.history = hist;
		set.backspace = s->backspace;
		set.bell = s->bell;
	}
	drop_fonts();
	term_dirty(&term);
	LeaveCriticalSection(&cs);
	if (resize)
		fit_window();
	InvalidateRect(win, NULL, FALSE);
	redraw();
}

static INT_PTR CALLBACK settings_proc(HWND d, UINT msg, WPARAM wp, LPARAM lp)
{
	static COLORREF custom[16];
	static int filling;
	int id = LOWORD(wp), code = HIWORD(wp);

	switch (msg) {
	case WM_INITDIALOG:
		edit = before = set;
		filling = 1;
		settings_init(d);
		filling = 0;
		return TRUE;
	case WM_DRAWITEM: {
		DRAWITEMSTRUCT *di = (DRAWITEMSTRUCT *)lp;
		HBRUSH b = CreateSolidBrush(edit.color[clamp((int)wp - IDC_COLOR0, 0, COLORS - 1)]);
		RECT r = di->rcItem;

		FillRect(di->hDC, &r, b);
		DeleteObject(b);
		FrameRect(di->hDC, &r, GetSysColorBrush(COLOR_WINDOWTEXT));
		if (di->itemState & ODS_FOCUS) {
			InflateRect(&r, -2, -2);
			DrawFocusRect(di->hDC, &r);
		}
		return TRUE;
	}
	case WM_COMMAND:
		if (filling)
			return FALSE;
		if (id >= IDC_COLOR0 && id < IDC_COLOR0 + COLORS && code == BN_CLICKED) {
			CHOOSECOLORW cc;

			memset(&cc, 0, sizeof cc);
			cc.lStructSize = sizeof cc;
			cc.hwndOwner = d;
			cc.rgbResult = edit.color[id - IDC_COLOR0];
			cc.lpCustColors = custom;
			cc.Flags = CC_RGBINIT | CC_FULLOPEN;
			if (ChooseColorW(&cc)) {
				edit.color[id - IDC_COLOR0] = cc.rgbResult;
				show_scheme(d);
				settings_use(&edit, 0);
			}
			return TRUE;
		}
		switch (id) {
		case IDC_SCHEME:
			if (code == CBN_SELCHANGE && picked(d, IDC_SCHEME) < SCHEMES) {
				memcpy(edit.color, scheme[picked(d, IDC_SCHEME)].color, sizeof edit.color);
				show_scheme(d);
				settings_use(&edit, 0);
			}
			return TRUE;
		case IDC_FACE: case IDC_POINTS: case IDC_SHAPE: case IDC_BOLDFONT: case IDC_BLINK:
			if (code == CBN_SELCHANGE || (code == BN_CLICKED &&
			    (id == IDC_BOLDFONT || id == IDC_BLINK))) {
				settings_read(d, id);
				settings_use(&edit, 0);
			}
			return TRUE;
		case IDOK: case IDC_APPLY:
			settings_read(d, 0);
			settings_use(&edit, 1);
			set_save(NULL);
			before = set;
			if (id == IDOK)
				EndDialog(d, 1);
			else {
				filling = 1;
				SetDlgItemInt(d, IDC_ROWS, (UINT)set.rows, FALSE);
				SetDlgItemInt(d, IDC_HISTORY, (UINT)set.history, FALSE);
				filling = 0;
			}
			return TRUE;
		case IDCANCEL:
			settings_use(&before, 0);
			EndDialog(d, 0);
			return TRUE;
		}
	}
	return FALSE;
}

struct connect { char *name; int max, lat, rc; };

/* "NAME (LAT)" aus der Liste in Name und Art zerlegen */
static int split_host(char *s)
{
	size_t n = strlen(s);

	if (n > 6 && !strcmp(s + n - 6, " (LAT)")) {
		s[n - 6] = 0;
		return 1;
	}
	return 0;
}

static void show_host(HWND d, const char *host)
{
	char s[60];
	int lat;

	snprintf(s, sizeof s, "%s", host);
	lat = split_host(s);
	SetDlgItemTextA(d, IDC_NAME, s);
	CheckRadioButton(d, IDC_LAT, IDC_DECNET, lat ? IDC_LAT : IDC_DECNET);
}

static INT_PTR CALLBACK connect_proc(HWND d, UINT msg, WPARAM wp, LPARAM lp)
{
	static struct connect *c;
	char s[60], *p;
	int i;

	switch (msg) {
	case WM_INITDIALOG:
		c = (struct connect *)lp;
		set_load(&before);
		memcpy(set.host, before.host, sizeof set.host);
		for (i = 0; i < HOSTS && set.host[i][0]; i++)
			SendDlgItemMessageA(d, IDC_NAME, CB_ADDSTRING, 0, (LPARAM)set.host[i]);
		show_host(d, set.host[0][0] ? set.host[0] : c->name);
		SendDlgItemMessageW(d, IDC_NAME, CB_LIMITTEXT, 32, 0);
		return TRUE;
	case WM_PICKED:
		show_host(d, set.host[clamp(picked(d, IDC_NAME), 0, HOSTS - 1)]);
		return TRUE;
	case WM_COMMAND:
		if (LOWORD(wp) == IDC_NAME && HIWORD(wp) == CBN_SELCHANGE)
			PostMessageW(d, WM_PICKED, 0, 0);
		else if (LOWORD(wp) == IDCANCEL)
			EndDialog(d, 0);
		else if (LOWORD(wp) == IDOK) {
			GetDlgItemTextA(d, IDC_NAME, s, sizeof s);
			p = s + strspn(s, " ");
			p[strcspn(p, " \"")] = 0;
			if (!*p || *p == '-' || *p == '/') {
				MessageBeep(MB_ICONWARNING);
				SetFocus(GetDlgItem(d, IDC_NAME));
				return TRUE;
			}
			c->lat = IsDlgButtonChecked(d, IDC_LAT) == BST_CHECKED;
			snprintf(c->name, (size_t)c->max, "%s", p);
			snprintf(s, sizeof s, "%.32s%s", c->name, c->lat ? " (LAT)" : "");
			set_save(s);
			EndDialog(d, 1);
		} else
			return FALSE;
		return TRUE;
	}
	return FALSE;
}

static void args_of(const struct connect *c, wchar_t *out)
{
	wsprintfW(out, c->lat ? L"/LAT %S" : L"%S", c->name);
}

static int ask_host(struct connect *c)
{
	return DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_CONNECT), win,
	                       connect_proc, (LPARAM)c) == 1 ? 0 : -1;
}

/* startet das Programm noch einmal. after: erst, wenn dieses hier zu Ende
   ist, denn ohne DNETD gehoert ihm noch die DECnet-Adresse */
static int launch(const wchar_t *args, int after)
{
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	wchar_t exe[MAX_PATH], cmd[MAX_PATH + 420], pid[20];

	if (!GetModuleFileNameW(NULL, exe, MAX_PATH))
		return -1;
	wsprintfW(cmd, L"\"%s\" %s", exe, args);
	wsprintfW(pid, L"%u", GetCurrentProcessId());
	SetEnvironmentVariableW(L"SIDTERM_AFTER", after ? pid : NULL);
	memset(&si, 0, sizeof si);
	si.cb = sizeof si;
	if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
		return -1;
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return 0;
}

static void command(int id)
{
	struct connect c;
	wchar_t args[80];
	char name[40];

	switch (id) {
	case IDM_NEW:
		name[0] = 0;
		memset(&c, 0, sizeof c);
		c.name = name;
		c.max = sizeof name;
		if (!ask_host(&c)) {
			args_of(&c, args);
			launch(args, 0);
		}
		break;
	case IDM_DISCONNECT:
		if (raw)
			key_typed("\035", 1);
		break;
	case IDM_EXIT: PostMessageW(win, WM_CLOSE, 0, 0); break;
	case IDM_COPY: copy(); break;
	case IDM_PASTE: paste(); break;
	case IDM_SELECTALL:
		EnterCriticalSection(&cs);
		sel.on = 1;
		sel.block = sel.x0 = 0;
		sel.n0 = term.pushed - (unsigned long)term.nhist;
		sel.n1 = term.pushed + (unsigned long)term.cur.y;
		sel.x1 = term.cols;
		term_dirty(&term);
		LeaveCriticalSection(&cs);
		redraw();
		break;
	case IDM_CLEARHIST:
		EnterCriticalSection(&cs);
		term_clear_history(&term);
		sel.on = view = 0;
		term_dirty(&term);
		LeaveCriticalSection(&cs);
		redraw();
		break;
	case IDM_RESET:
		EnterCriticalSection(&cs);
		term_reset(&term);
		spr_reset(&spr);
		LeaveCriticalSection(&cs);
		redraw();
		break;
	case IDM_LARGER: zoom(1); break;
	case IDM_SMALLER: zoom(-1); break;
	case IDM_FULL: full_screen(); break;
	case IDM_SETTINGS:
		DialogBoxW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_SETTINGS), win, settings_proc);
		break;
	case IDM_KEYS:
		MessageBoxW(win,
			L"Num / * -\tPF1 (GOLD) PF2 PF3 PF4, also F1 to F4\n"
			L"+ (keypad)\tcomma, with Shift or Ctrl minus\n"
			L"F5 to F12\tF5 to F12\n"
			L"Shift+F1 to F10\tF11 to F20\n"
			L"Ins Del Home End\tInsert Remove Find Select\n"
			L"Page up, down\tPrev, Next\n\n"
			L"Shift+Page up, down\tscroll back, also the mouse wheel\n"
			L"Ctrl+mouse wheel\tfont size\n"
			L"Left mouse button\tmark text, with Alt a rectangle\n"
			L"Right mouse button\tcopy marked text, otherwise paste\n"
			L"Alt+Enter\tfull screen and back\n"
			L"Ctrl+F12 or Ctrl+]\tdisconnect\n\n"
			L"Ctrl+C, Ctrl+Y and Ctrl+Z go to VMS.", L"Keys", MB_OK);
		break;
	case IDM_ABOUT:
		MessageBoxW(win,
			L"SIDTERM, DECnet and LAT terminal with SID sound\n\n"
			L"https://github.com/Humpelschnurz/vms-decnet-tools\n"
			L"GNU General Public License, version 2 or later\n\n"
			L"DECnet, CTERM and LAT: Torsten B\u00fclck, amiga-decnet", L"About SIDTERM", MB_OK);
		break;
	}
}

/* ---- Fenster ------------------------------------------------------------------------------------ */

static void quit(void)
{
	InterlockedExchange(&stop, 1);
	SetEvent(key_event);
	ShowWindow(win, SW_HIDE);
	SetTimer(win, TIMER_KILL, 5000, NULL);  /* falls das Programm haengt */
}

static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
	static int wheel;
	char c;
	int i, n;

	switch (msg) {
	case WM_CREATE: {
		static const WORD dots[8] = { 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa };
		HBITMAP b = CreateBitmap(8, 8, 1, 1, dots);
		HDC dc = GetDC(w);

		win = w;
		dpi = (int)GetDpiForWindow(w);
		pic.dc = CreateCompatibleDC(dc);
		pic.dc2 = CreateCompatibleDC(dc);
		ReleaseDC(w, dc);
		pic.half = CreatePatternBrush(b);
		DeleteObject(b);
		SetTimer(w, TIMER_BLINK, 530, NULL);
		return 0;
	}
	case WM_PAINT:
		paint();
		return 0;
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		if (wp != SIZE_MINIMIZED)
			layout();
		return 0;
	case WM_GETMINMAXINFO:
		((MINMAXINFO *)lp)->ptMinTrackSize.x = 260;
		((MINMAXINFO *)lp)->ptMinTrackSize.y = 160;
		return 0;
	case WM_DPICHANGED: {
		const RECT *r = (const RECT *)lp;

		dpi = LOWORD(wp);
		SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
		             SWP_NOZORDER | SWP_NOACTIVATE);
		layout();
		return 0;
	}
	case WM_EXITSIZEMOVE:
		if (!full && !IsZoomed(w) && !IsIconic(w)) {
			RECT r;

			GetWindowRect(w, &r);
			set.x = r.left;
			set.y = r.top;
			set_save(NULL);
		}
		return 0;
	case WM_DRAW:
		InterlockedExchange(&draw_posted, 0);
		if (term.cols != pic.cols || term.rows != pic.rows)
			layout();
		scroll_bar();
		InvalidateRect(w, NULL, FALSE);
		return 0;
	case WM_TIMER:
		if (wp == TIMER_KILL)
			ExitProcess(1);
		blink_on = !blink_on;
		EnterCriticalSection(&cs);
		for (i = n = 0; i < term.rows; i++)
			if (blinking[i])
				term.dirty[i] = 1, n = 1;
		i = focused && (term.shape ? term.shape & 1 : set.blink);
		LeaveCriticalSection(&cs);
		if (n || i)
			InvalidateRect(w, NULL, FALSE);
		return 0;
	case WM_SETFOCUS: case WM_KILLFOCUS:
		focused = msg == WM_SETFOCUS;
		blink_on = 1;
		InvalidateRect(w, NULL, FALSE);
		return 0;
	case WM_BELL:
		if (set.bell)
			MessageBeep(MB_OK);
		return 0;
	case WM_TITLE: {
		char s[160];

		EnterCriticalSection(&cs);
		if (title[0] && node[0])
			snprintf(s, sizeof s, "%s: %s - SIDTERM", node, title);
		else
			snprintf(s, sizeof s, "%s%sSIDTERM", title[0] ? title : node,
			         title[0] || node[0] ? " - " : "");
		LeaveCriticalSection(&cs);
		SetWindowTextA(w, s);
		return 0;
	}
	case WM_CONNECT:
		((struct connect *)lp)->rc = ask_host((struct connect *)lp);
		return 0;

	case WM_KEYDOWN: case WM_SYSKEYDOWN:
		if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) {
			if (!(lp & 1 << 30))
				full_screen();
			return 0;
		}
		/* Alt mit einer Taste gehoert Windows, F10 allein uns */
		if (msg == WM_SYSKEYDOWN && wp != VK_F10)
			break;
		if (key_down((unsigned)wp, lp)) {
			MSG m;

			/* das Zeichen dazu, das TranslateMessage schon eingereiht hat */
			while (PeekMessageW(&m, w, WM_CHAR, WM_CHAR, PM_REMOVE))
				;
			return 0;
		}
		if (msg == WM_SYSKEYDOWN)
			return 0;
		break;
	case WM_CHAR:
		if (wp > 0xff)
			return 0;
		c = (char)wp;
		for (i = LOWORD(lp); i > 0; i--)
			key_typed(&c, 1);
		return 0;
	case WM_SYSCHAR:
		if (wp == VK_RETURN)
			return 0;
		break;
	case WM_SYSCOMMAND:
		if ((wp & 0xfff0) == SC_KEYMENU && !lp)
			return 0;                       /* Alt allein oeffnet kein Menue */
		break;
	case WM_COMMAND:
		command(LOWORD(wp));
		return 0;

	case WM_LBUTTONDOWN: case WM_MOUSEMOVE: case WM_LBUTTONDBLCLK:
		mouse(msg, wp, lp);
		return 0;
	case WM_LBUTTONUP:
		sel.dragging = 0;
		ReleaseCapture();
		return 0;
	case WM_RBUTTONUP:
		sel.on ? copy() : paste();
		return 0;
	case WM_MOUSEWHEEL:
		wheel += GET_WHEEL_DELTA_WPARAM(wp);
		n = wheel / WHEEL_DELTA;
		wheel -= n * WHEEL_DELTA;
		if (n && LOWORD(wp) & MK_CONTROL)
			zoom(n > 0 ? 1 : -1);
		else if (n)
			scroll_to(view + 3 * n);
		return 0;
	case WM_VSCROLL: {
		SCROLLINFO si = { sizeof si, SIF_TRACKPOS, 0, 0, 0, 0, 0 };

		switch (LOWORD(wp)) {
		case SB_LINEUP: scroll_to(view + 1); break;
		case SB_LINEDOWN: scroll_to(view - 1); break;
		case SB_PAGEUP: scroll_to(view + term.rows - 1); break;
		case SB_PAGEDOWN: scroll_to(view - term.rows + 1); break;
		case SB_THUMBTRACK: case SB_THUMBPOSITION:
			GetScrollInfo(w, SB_VERT, &si);
			scroll_to(term.nhist - si.nTrackPos);
			break;
		}
		return 0;
	}
	case WM_CLOSE:
		if (raw && MessageBoxW(w, L"The session is still running. Disconnect and close?",
		                       L"SIDTERM", MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
			return 0;
		quit();
		return 0;
	case WM_ENDSESSION:
		if (wp) {
			quit();
			Sleep(1500);            /* Zeit, um die Verbindung abzubauen */
		}
		return 0;
	}
	return DefWindowProcW(w, msg, wp, lp);
}

static DWORD WINAPI ui(LPVOID arg)
{
	HINSTANCE inst = GetModuleHandleW(NULL);
	WNDCLASSEXW wc;
	MSG m;
	POINT p;

	(void)arg;
	memset(&wc, 0, sizeof wc);
	wc.cbSize = sizeof wc;
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = proc;
	wc.hInstance = inst;
	wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_MAIN));
	wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
	wc.lpszMenuName = MAKEINTRESOURCEW(IDR_MENU);
	wc.lpszClassName = CLASS;
	RegisterClassExW(&wc);

	/* nicht genau ueber ein anderes Fenster, nicht neben den Bildschirm */
	p.x = set.x;
	p.y = set.y;
	if (set.x != CW_USEDEFAULT) {
		HWND other = NULL;
		RECT r;

		while ((other = FindWindowExW(NULL, other, CLASS, NULL)) != NULL)
			if (IsWindowVisible(other) && GetWindowRect(other, &r) && r.left == p.x && r.top == p.y) {
				p.x += 30;
				p.y += 30;
				other = NULL;
			}
		r.left = p.x + 20, r.top = p.y + 5, r.right = r.left + 100, r.bottom = r.top + 20;
		if (!MonitorFromRect(&r, MONITOR_DEFAULTTONULL))
			p.x = CW_USEDEFAULT;
	}
	CreateWindowExW(0, CLASS, L"SIDTERM", WS_OVERLAPPEDWINDOW | WS_VSCROLL, p.x, p.y, 700, 500,
	                NULL, NULL, inst, NULL);
	if (win) {
		fit_window();
		scroll_bar();
		ShowWindow(win, SW_SHOWNORMAL);
		SetForegroundWindow(win);
	}
	SetEvent(ready);
	while (win && GetMessageW(&m, NULL, 0, 0) > 0) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	return 0;
}

/* ---- was SIDTERM braucht (plat.h) ------------------------------------------------------------------ */

void con_init(void)
{
	wchar_t pid[20];
	HANDLE h;

	/* der Vorgaenger gibt erst beim Ende die DECnet-Adresse frei */
	if (GetEnvironmentVariableW(L"SIDTERM_AFTER", pid, 20)) {
		h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)_wtoi(pid));
		if (h) {
			WaitForSingleObject(h, 8000);
			CloseHandle(h);
		}
		SetEnvironmentVariableW(L"SIDTERM_AFTER", NULL);
	}
	InitializeCriticalSection(&cs);
	key_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	ready = CreateEventW(NULL, TRUE, FALSE, NULL);
	set_load(&set);
	term.reply = on_reply;
	term.bell = on_bell;
	term.title = on_title;
	term.apc = on_apc;
	term.emu = set.emu;
	term.newline = 1;
	if (term_init(&term, set.rows, set.cols, set.history) ||
	    !CreateThread(NULL, 0, ui, NULL, 0, NULL))
		ExitProcess(1);
	WaitForSingleObject(ready, INFINITE);
	if (!win)
		ExitProcess(1);
}

int con_utf8(void)
{
	return 0;                               /* term.c nimmt die Zeichen der VAX */
}

int con_raw(void)
{
	EnterCriticalSection(&cs);
	raw = 1;
	term.newline = 0;
	LeaveCriticalSection(&cs);
	return 0;
}

void con_restore(void)
{
	EnterCriticalSection(&cs);
	raw = 0;
	term.newline = 1;
	spr_reset(&spr);
	LeaveCriticalSection(&cs);
}

void con_size(int *width, int *height)
{
	*width = set.cols;
	*height = set.rows;
}

void con_modes(int modes)
{
	(void)modes;                            /* weiss das Modell selbst */
}

const char *con_type(void)
{
	return term_emu_name(set.emu);
}

int con_sprites(void)
{
	return 1;
}

void *con_event(void)
{
	return raw ? key_event : NULL;
}

int con_read(char *buf, int max)
{
	size_t n;

	EnterCriticalSection(&cs);
	n = keyq.len - keyq.pos;
	if (n > (size_t)max)
		n = (size_t)max;
	memcpy(buf, keyq.p + keyq.pos, n);
	keyq.pos += n;
	if (keyq.pos == keyq.len)
		ResetEvent(key_event);
	LeaveCriticalSection(&cs);
	return (int)n;
}

void con_write(const char *buf, long n)
{
	unsigned long before_n;

	if (n <= 0)
		return;
	EnterCriticalSection(&cs);
	before_n = term.pushed;
	term_write(&term, buf, n);
	if (view)                               /* wer zurueckblaettert, bleibt dort */
		view = clamp(view + (int)(term.pushed - before_n), 0, term.nhist);
	LeaveCriticalSection(&cs);
	redraw();
}

/* wartet auf eine Taste: das Zeichen, <0 = Fenster geschlossen */
static int con_key(void)
{
	char c;

	while (!stop) {
		if (con_read(&c, 1) == 1)
			return (unsigned char)c;
		WaitForSingleObject(key_event, 200);
	}
	return -1;
}

int con_line(char *buf, int max)
{
	int n = 0, c;

	for (;;) {
		c = con_key();
		if (c < 0 || c == 3)
			return -1;
		if (c == '\r') {
			con_write("\n", 1);
			buf[n] = 0;
			return 0;
		}
		if ((c == 8 || c == 0x7f) && n) {
			n--;
			con_write("\b \b", 3);
		} else if (c >= ' ' && c != 0x7f && n < max - 1) {
			buf[n++] = (char)c;
			con_write(buf + n - 1, 1);
		}
	}
}

void con_title(const char *name)
{
	EnterCriticalSection(&cs);
	title[0] = 0;
	snprintf(node, sizeof node, "%s", name ? name : "");
	LeaveCriticalSection(&cs);
	PostMessageW(win, WM_TITLE, 0, 0);
}

int con_connect(char *name, int max, int *lat)
{
	struct connect c = { name, max, 0, -1 };

	SendMessageW(win, WM_CONNECT, 0, (LPARAM)&c);
	if (c.rc)
		return -1;
	*lat = c.lat;
	args_of(&c, again);
	return 0;
}

/* am Ende: das Fenster mit den Meldungen bleibt stehen */
void con_pause(void)
{
	static const char text[] = "\nPress Enter to connect again or Esc to close.";
	const wchar_t *args = again;
	int c;

	if (stop)
		return;
	con_write(text, sizeof text - 1);
	do
		c = con_key();
	while (c >= 0 && c != '\r' && c != 033);
	if (c != '\r')
		return;
	if (!again[0]) {                        /* dieselben Argumente wie dieses Mal */
		args = GetCommandLineW();
		if (*args == '"') {
			args = wcschr(args + 1, '"');
			args = args ? args + 1 : L"";
		} else
			args += wcscspn(args, L" \t");
	}
	if (wcslen(args) < 400)
		launch(args, 1);
}

int plat_stopped(void)
{
	return stop != 0;
}
