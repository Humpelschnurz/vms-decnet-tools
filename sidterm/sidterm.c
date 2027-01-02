/*
 * sidterm.c - DECnet-Terminal fuer Windows und Linux.
 *
 * Der PC wird selbst ein DECnet-Phase-IV-Endknoten und meldet sich per
 * CTERM (wie SET HOST) an einem VMS-Rechner an, oder per LAT wie an einem
 * Terminalserver. Die VT-Darstellung macht das Terminalfenster, in dem
 * SIDTERM laeuft, oder ein eigenes Fenster (window_win.c, sidtermw.exe).
 *
 * DECnet-Kern und CTERM: Torsten Buelck, siehe decnet/. Ablauf der
 * Anmeldung nach seinem dntool.c und dnenv.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ipc.h"
#include "net.h"
#include "plat.h"
#include "keys.h"
#include "sound.h"
#include "decnet/cterm.h"
#include "lat/lat.h"

#define VERSION   "0.18"
#define CFGFILE   "sidterm.cfg"
#define LOGFILE   "sidterm.log"
#define MAXHOSTS  32

struct host { char name[16]; dn_u16 addr; };

static struct {
	char iface[256];
	dn_u16 addr;
	struct host hosts[MAXHOSTS];
	int nhosts;
} cfg;

static FILE *logfile;
static int service;                     /* DNETD laeuft, die Karte bleibt ihm */

/* in einem Stueck an die Konsole: Windows zerlegt sonst die Umlaute */
void say(const char *fmt, ...)
{
	char buf[2048];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	con_write(buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
}

/* ---- Protokolldatei ----------------------------------------------------- */

static void note(const char *fmt, ...)
{
	va_list ap;

	if (!logfile)
		return;
	fprintf(logfile, "%10lu ", plat_ms());
	va_start(ap, fmt);
	vfprintf(logfile, fmt, ap);
	va_end(ap);
	fputc('\n', logfile);
	fflush(logfile);
}

/* Gesendetes nur mit Laenge: darin koennen Passwoerter stehen */
static void note_frame(int out, const unsigned char *f, unsigned n)
{
	unsigned i, content = !out;

	if (!logfile)
		return;
	fprintf(logfile, "%10lu %s %02x-%02x-%02x-%02x-%02x-%02x %u", plat_ms(), out ? "->" : "<-",
	        f[content ? 6 : 0], f[content ? 7 : 1], f[content ? 8 : 2],
	        f[content ? 9 : 3], f[content ? 10 : 4], f[content ? 11 : 5], n);
	if (content) {
		fputc(':', logfile);
		for (i = 14; i < n && i < 600; i++)
			fprintf(logfile, " %02x", f[i]);
	}
	fputc('\n', logfile);
	fflush(logfile);
}

static void note_core(const char *msg)
{
	note("%s", msg);
}

/* ---- Adressen und Einstellungen ------------------------------------------ */

static void load_cfg(void)
{
	char line[400], *v;
	FILE *f = fopen(CFGFILE, "r");

	if (!f)
		return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		v = strchr(line, ' ');
		if (line[0] == '#' || !v)
			continue;
		*v++ = 0;
		if (!strcmp(line, "karte"))
			snprintf(cfg.iface, sizeof cfg.iface, "%s", v);
		else if (!strcmp(line, "adresse"))
			parse_addr(v, &cfg.addr);
		else if (!strcmp(line, "rechner") && cfg.nhosts < MAXHOSTS) {
			struct host *h = &cfg.hosts[cfg.nhosts];
			char a[16];

			if (sscanf(v, "%15s %15s", h->name, a) == 2 && !parse_addr(a, &h->addr))
				cfg.nhosts++;
		}
	}
	fclose(f);
}

static int save_cfg(void)
{
	FILE *f = fopen(CFGFILE, "w");
	int i;

	if (!f) {
		say("%s: %s\n", CFGFILE, strerror(errno));
		return -1;
	}
	fprintf(f, "# SIDTERM. More nodes: rechner NAME AREA.NODE\n");
	fprintf(f, "karte %s\nadresse %s\n", cfg.iface, dn_ntoa(cfg.addr));
	for (i = 0; i < cfg.nhosts; i++)
		fprintf(f, "rechner %s %s\n", cfg.hosts[i].name, dn_ntoa(cfg.hosts[i].addr));
	if (fclose(f)) {
		say("%s: %s\n", CFGFILE, strerror(errno));
		return -1;
	}
	return 0;
}

static int find_host(const char *s, dn_u16 *out)
{
	int i;

	for (i = 0; i < cfg.nhosts; i++)
		if (same_name(s, cfg.hosts[i].name)) {
			*out = cfg.hosts[i].addr;
			return 0;
		}
	return parse_addr(s, out);
}

/* die Namen aus DNETD gehen vor */
static int find_node(const char *s, dn_u16 *out)
{
	return service && !net_node(s, out, NULL) ? 0 : find_host(s, out);
}

/* ---- Suche: nur zuhoeren, nichts senden ----------------------------------- */

static dn_u16 heard[256];
static int nheard;
static unsigned long nframes;
static int largest;

static int was_heard(dn_u16 a)
{
	int i;

	for (i = 0; i < nheard; i++)
		if (heard[i] == a)
			return 1;
	return 0;
}

static void scan_frame(const unsigned char *f, unsigned n)
{
	const unsigned char *m = f + 6;
	const char *what = "";
	dn_u16 a;
	unsigned p = 16;

	if (m[0] != 0xaa || m[1] || m[2] != 0x04 || m[3])
		return;
	a = (dn_u16)(m[4] | m[5] << 8);
	if (!a || was_heard(a) || nheard >= (int)(sizeof heard / sizeof heard[0]))
		return;
	heard[nheard++] = a;
	if (n > p && (f[p] & 0x80))
		p += f[p] & 0x7f;
	if (n > p + 10 && (f[p] & 0x0f) == 0x0d)
		what = "endnode";
	else if (n > p + 10 && (f[p] & 0x0f) == 0x0b)
		what = (f[p + 10] & 3) == 1 ? "area router" : "router";
	say("  %-8s %02X-%02X-%02X-%02X-%02X-%02X  %s\n", dn_ntoa(a),
	       m[0], m[1], m[2], m[3], m[4], m[5], what);
}

/* bis zu seconds lang, oder bis until (0 = niemand) gehoert wurde */
static int scan(int seconds, dn_u16 until)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t0;
	int n = 0;

	if (eth_open(cfg.iface, ETH_DECNET))
		return -1;
	say("Listening for DECnet nodes for up to %d seconds ...\n", seconds);
	nheard = largest = 0;
	nframes = 0;
	t0 = plat_ms();
	while (plat_ms() - t0 < seconds * 1000UL && !plat_stopped() &&
	       !(until && was_heard(until))) {
		plat_wait(200);
		while ((n = eth_recv(f, sizeof f)) > 0) {
			nframes++;
			if (n > largest)
				largest = n;
			scan_frame(f, (unsigned)n);
		}
		if (n < 0)
			break;
	}
	eth_close();
	if (n < 0) {
		say("The network card has stopped responding.\n");
		return -1;
	}
	if (nheard)
		say("%d found, %lu packets, the largest %d bytes.\n", nheard, nframes, largest);
	else
		say("None found, %lu DECnet packets.\n", nframes);
	return 0;
}

/* ---- Einrichtung ---------------------------------------------------------- */

static int ask(const char *q, char *buf, int max)
{
	say("%s", q);
	if (con_line(buf, max))
		return -1;
	buf[strcspn(buf, "\r\n")] = 0;
	return plat_stopped() ? -1 : 0;
}

static int show_cards(struct plat_if *list)
{
	int i, n = eth_list(list, PLAT_MAXIF);

	if (n == 0)
		say("No network card found (missing privileges?).\n");
	for (i = 0; i < n; i++)
		say("  %2d  %s\n", i + 1, list[i].text);
	return n;
}

static int pick_card(const char *s)
{
	static struct plat_if list[PLAT_MAXIF];
	int n, i = atoi(s);
	char c;
	unsigned u;

	if (sscanf(s, "%u%c", &u, &c) != 1) {
		snprintf(cfg.iface, sizeof cfg.iface, "%s", s);
		return 0;
	}
	n = eth_list(list, PLAT_MAXIF);
	if (i < 1 || i > n) {
		say("There is no card %s.\n", s);
		return -1;
	}
	strcpy(cfg.iface, list[i - 1].name);
	return 0;
}

static int setup(void)
{
	static struct plat_if list[PLAT_MAXIF];
	char s[80], name[16];
	dn_u16 host;

	say("SIDTERM setup\n\nNetwork cards:\n");
	if (show_cards(list) <= 0)
		return -1;
	do {
		if (ask("Number of the card in the LAN of the VAX: ", s, sizeof s))
			return -1;
	} while (!*s || pick_card(s));
	say("\n");
	if (scan(45, 0))
		return -1;
	say("\nYour PC needs a free DECnet address of its own in the area of the VAX.\n"
	       "The list above is not complete: DECservers and nodes that are not running\n"
	       "now are missing.\n");
	for (;;) {
		if (ask("Address for this PC: ", s, sizeof s))
			return -1;
		if (parse_addr(s, &cfg.addr))
			say("Please enter AREA.NODE, area 1-63, node 1-1023.\n");
		else if (was_heard(cfg.addr))
			say("That address is taken.\n");
		else
			break;
	}
	for (;;) {
		if (ask("Address of the VAX: ", s, sizeof s))
			return -1;
		if (parse_addr(s, &host))
			say("Please enter AREA.NODE.\n");
		else if (host == cfg.addr)
			say("That is the address of the PC.\n");
		else
			break;
	}
	if (ask("Name of the VAX [VAX]: ", s, sizeof s))
		return -1;
	if (sscanf(s, "%15s", name) != 1)
		strcpy(name, "VAX");
	cfg.nhosts = 1;
	strcpy(cfg.hosts[0].name, name);
	cfg.hosts[0].addr = host;
	if (save_cfg())
		return -1;
	say("Saved in %s.\n\n", CFGFILE);
	return 0;
}

/* ---- Sitzung --------------------------------------------------------------- */

struct msg { struct msg *next; unsigned len; unsigned char data[1]; };

static struct {
	struct dn_link *link;
	int up, gone, reason;
	unsigned maxlen;                /* von MIRROR: laengste Nachricht */
	struct msg *head, *tail;
} ses;

static void on_connected(struct dn_link *l, const dn_u8 *data, unsigned len)
{
	(void)l;
	ses.up = 1;
	ses.maxlen = len >= 2 ? data[0] | data[1] << 8 : 0;
}

static void on_data(struct dn_link *l, const dn_u8 *buf, unsigned len)
{
	struct msg *m = malloc(sizeof *m + len);

	(void)l;
	if (!m)
		return;
	m->next = NULL;
	m->len = len;
	memcpy(m->data, buf, len);
	if (ses.tail)
		ses.tail->next = m;
	else
		ses.head = m;
	ses.tail = m;
}

static void on_disconnect(struct dn_link *l, dn_u16 reason)
{
	(void)l;
	ses.gone = 1;
	ses.reason = reason;
	ses.link = NULL;
}

static struct dn_object handler = {
	0, NULL, NULL, on_data, on_disconnect, NULL, on_connected
};

static const char *reason_text(int r)
{
	switch (r) {
	case 0:  return "rejected by the remote node";
	case 1:  return "no free links at the remote node";
	case 3:  return "the remote node is shutting down";
	case 4:  return "no CTERM there (object 42)";
	case 6:  return "the object is busy";
	case 34: return "access denied";
	case 38: return "no answer";
	case 39: return "not reachable";
	case 41: return "connection lost";
	default: return "aborted";
	}
}

static struct msg *next_msg(void)
{
	struct msg *m = ses.head;

	if (m) {
		ses.head = m->next;
		if (!ses.head)
			ses.tail = NULL;
	}
	return m;
}

/* 0 = verbunden, sonst steht der Grund in ses.reason */
static int link_wait(unsigned long limit)
{
	unsigned long t = plat_ms();

	while (ses.link && !ses.up && !ses.gone && !net_dead && !plat_stopped() &&
	       plat_ms() - t < limit)
		net_pump(50);
	return ses.up && !ses.gone ? 0 : -1;
}

static int link_open(dn_u16 node, int object)
{
	struct dn_connreq req;

	memset(&ses, 0, sizeof ses);
	memset(&req, 0, sizeof req);
	req.node = node;
	req.objnum = (dn_u8)object;
	req.srcname = "SIDTERM";
	ses.link = net_connect(&req, &handler);
	if (!link_wait(30000))
		return 0;
	if (!ses.gone)
		ses.reason = net_dead ? 41 : 38;
	return -1;
}

static int link_open_lat(const char *name)
{
	memset(&ses, 0, sizeof ses);
	ses.link = net_lat_connect(name, &handler);
	if (!link_wait(3000))
		return 0;
	if (ses.link && !net_dead && !plat_stopped())
		say("Waiting for %s to be announced, this can take a minute ...\n", name);
	if (!link_wait(NET_LATWAIT + 15000))
		return 0;
	if (!ses.gone)
		ses.reason = net_dead ? LAT_R_LOST : LAT_R_NOANSWER;
	return -1;
}

static void link_close(void)
{
	struct msg *m;
	unsigned long t = plat_ms();

	if (ses.link) {
		net_disconnect(ses.link, 0);
		while (!ses.gone && !net_dead && plat_ms() - t < 1000)
			net_pump(50);
	}
	while ((m = next_msg()) != NULL)
		free(m);
}

static int net_write(void *ctx, const unsigned char *buf, long n)
{
	(void)ctx;
	return ses.link ? net_send(ses.link, buf, (unsigned)n) : -1;
}

/* ---- Skript: Anmeldung ohne Tastatur ------------------------------------- */

static struct {
	FILE *f;
	char want[200];                 /* Text, auf den gewartet wird */
	unsigned long since, limit;
	char seen[4096];                /* Ausgabe seit dem letzten Treffer */
	unsigned len;
	int failed;
} script;

static void script_see(char c)
{
	if (script.len == sizeof script.seen) {
		script.len /= 2;
		memmove(script.seen, script.seen + script.len, script.len);
	}
	script.seen[script.len++] = c;
}

/* 1 = gefunden, das Gesehene bis dahin ist verbraucht */
static int script_found(void)
{
	unsigned n = (unsigned)strlen(script.want), i;

	for (i = 0; i + n <= script.len; i++)
		if (!memcmp(script.seen + i, script.want, n)) {
			script.len -= i + n;
			memmove(script.seen, script.seen + i + n, script.len);
			return 1;
		}
	return 0;
}

/* letztes Wort der letzten nicht leeren Zeile einer Datei */
static int read_secret(const char *name, char *buf, unsigned max)
{
	char line[200], *w, *last;
	FILE *f = fopen(name, "r");

	if (!f)
		return -1;
	buf[0] = 0;
	while (fgets(line, sizeof line, f)) {
		last = NULL;
		for (w = strtok(line, " \t\r\n"); w; w = strtok(NULL, " \t\r\n"))
			last = w;
		if (last)
			snprintf(buf, max, "%s", last);
	}
	memset(line, 0, sizeof line);
	fclose(f);
	return buf[0] ? 0 : -1;
}

static void keys_add(const char *k, int n);

/* wie con_read: Zeichen fuer die VAX, 0 = warten, <0 = Skript zu Ende */
static int script_read(char *buf, unsigned max)
{
	char line[200], *arg;

	if (script.want[0]) {
		if (!script_found()) {
			if (plat_ms() - script.since < script.limit)
				return 0;
			say("\nSCRIPT: \"%s\" did not arrive within %lu seconds.\n", script.want,
			    script.limit / 1000);
			script.failed = 1;
			return -1;
		}
		script.want[0] = 0;
	}
	for (;;) {
		if (!fgets(line, sizeof line, script.f))
			return -1;
		line[strcspn(line, "\r\n")] = 0;
		if (!line[0] || line[0] == '#')
			continue;
		arg = strchr(line, ' ');
		if (arg)
			*arg++ = 0;
		else
			arg = line + strlen(line);
		if (!strcmp(line, "warte") && *arg) {
			strcpy(script.want, arg);
			script.since = plat_ms();
			return 0;
		} else if (!strcmp(line, "zeit") && atoi(arg) > 0) {
			script.limit = (unsigned long)atoi(arg) * 1000;
		} else if (!strcmp(line, "sende")) {
			snprintf(buf, max, "%s\r", arg);
			return (int)strlen(buf);
		} else if (!strcmp(line, "geheim") && *arg) {
			if (read_secret(arg, buf, max - 1)) {
				say("\nSCRIPT: Nothing readable in %s.\n", arg);
				script.failed = 1;
				return -1;
			}
			strcat(buf, "\r");
			return (int)strlen(buf);
		} else if (!strcmp(line, "datei") && *arg) {
			FILE *t = fopen(arg, "rb");
			int ch;

			if (!t) {
				say("\nSCRIPT: %s: %s\n", arg, strerror(errno));
				script.failed = 1;
				return -1;
			}
			while ((ch = getc(t)) != EOF)
				if (ch != '\r') {
					char o = ch == '\n' ? '\r' : (char)ch;

					keys_add(&o, 1);
				}
			fclose(t);
		} else if (!strcmp(line, "taste")) {
			unsigned v, n = 0;
			int used;

			while (n < max && sscanf(arg, "%2x%n", &v, &used) == 1) {
				buf[n++] = (char)v;
				arg += used;
			}
			if (n)
				return (int)n;
		} else {
			say("\nSCRIPT: \"%s\" is unknown or incomplete.\n", line);
			script.failed = 1;
			return -1;
		}
	}
}

/* ---- Bildschirm und Tastatur ---------------------------------------------- */

static char out[8192];
static unsigned outlen;

static void out_flush(void)
{
	con_write(out, (long)outlen);
	outlen = 0;
}

/* VMS sammelt die Ausgabe eines laufenden Programms, bis ein Paket voll ist,
   und schickt dann etliche Zeilen auf einmal. Damit das Bild nicht springt,
   verteilt SIDTERM ein solches Paket ueber die Zeit, die das vorige auf sich
   warten liess. Will die VAX eine Eingabe, ist alles sofort zu sehen. */
#define GAP_MIN 80              /* kuerzere Abstaende springen nicht */
#define GAP_MAX 900             /* laengere sind echte Pausen */

static struct {
	char buf[8192];
	unsigned len, pos;
	unsigned long start, span;      /* Beginn und Dauer der Ausgabe */
	unsigned long packet;           /* Ankunft des letzten Pakets */
} slow;

static void slow_flush(void)
{
	con_write(slow.buf + slow.pos, (long)(slow.len - slow.pos));
	slow.len = slow.pos = 0;
}

/* gibt aus, was bis jetzt faellig ist */
static void slow_step(void)
{
	unsigned long t = plat_ms() - slow.start;
	unsigned to;

	if (slow.pos == slow.len)
		return;
	if (t >= slow.span) {
		slow_flush();
		return;
	}
	to = (unsigned)(slow.len * t / slow.span);
	while (to < slow.len && (slow.buf[to] & 0xc0) == 0x80)
		to++;                   /* UTF-8-Zeichen nicht zerteilen */
	if (to > slow.pos) {
		con_write(slow.buf + slow.pos, (long)(to - slow.pos));
		slow.pos = to;
	}
}

/* nach jedem Empfang: out ist die neue Ausgabe */
static void slow_packet(int reading)
{
	unsigned long now = plat_ms(), gap = now - slow.packet;
	int more = slow.pos < slow.len && gap < GAP_MIN;

	slow.packet = now;
	if (!more)
		slow_flush();
	if (reading || slow.len + outlen > sizeof slow.buf ||
	    (!more && (gap < GAP_MIN || gap > GAP_MAX || outlen < 80))) {
		slow_flush();
		out_flush();
		return;
	}
	memcpy(slow.buf + slow.len, out, outlen);
	slow.len += outlen;
	outlen = 0;
	if (!more) {
		slow.start = now;
		slow.span = gap - gap / 10;
	}
}

/* Kommen Toene im Strom, wartet der Text auf den Ton, vor dem er steht:
   Was hinter einer Zeitmarke kam, erscheint erst mit ihr. */
#define MARKS 1024

static unsigned nheld;                  /* Zeichen in held, siehe unten */

static struct {
	char buf[32768];
	unsigned len, pos;
	struct { unsigned long due; unsigned pos; } mark[MARKS];
	unsigned nmarks, next;
} hold;

static void hold_flush(void)
{
	con_write(hold.buf + hold.pos, (long)(hold.len - hold.pos));
	hold.len = hold.pos = hold.nmarks = hold.next = 0;
}

static void hold_text(void)
{
	if (hold.len + outlen > sizeof hold.buf)
		hold_flush();
	memcpy(hold.buf + hold.len, out, outlen);
	hold.len += outlen;
	outlen = 0;
}

/* gibt aus, was bis jetzt an der Reihe ist */
static void hold_step(void)
{
	unsigned long now = plat_ms();
	unsigned to;

	while (hold.next < hold.nmarks && (long)(hold.mark[hold.next].due - now) <= 0)
		hold.next++;
	if (hold.next == hold.nmarks) {
		hold_flush();
		return;
	}
	to = hold.mark[hold.next].pos;
	if (to > hold.pos) {
		con_write(hold.buf + hold.pos, (long)(to - hold.pos));
		hold.pos = to;
	}
}

static int holding(void)
{
	return hold.next < hold.nmarks;
}

/* alles bisher Empfangene ausgeben oder hinter die Marken stellen */
static void show(void)
{
	if (holding()) {
		hold_text();
		hold_step();
	} else {
		slow_flush();
		out_flush();
	}
}

/* Was jetzt noch kommt, gehoert zu einer spaeteren Zeit */
static void mark_due(void)
{
	if (hold.nmarks < MARKS && (long)(sound_due() - plat_ms()) > 0) {
		hold.mark[hold.nmarks].due = sound_due();
		hold.mark[hold.nmarks++].pos = hold.len;
	}
}

/* Sprites zeichnet das Fenster. Es bekommt die Folge zu ihrer Zeit und in der
   Reihenfolge des Textes. */
static void sprite_sequence(const char *s, unsigned n)
{
	if (n > 1 && s[1] == '@') {
		sound_time(s + 1, n - 1);
		mark_due();
	}
	if (!con_sprites())
		return;
	if (outlen + n + 4 > sizeof out)
		show();
	memcpy(out + outlen, "\033_", 2);
	memcpy(out + outlen + 2, s, n);
	memcpy(out + outlen + 2 + n, "\033\\", 2);
	outlen += n + 4;
}

/* APC-Folgen, ESC _ ... ESC \, sind nie Text. Die mit S sind Toene, die mit V
   Sprites. */
static int is_apc(char ch)
{
	static char buf[600];
	static unsigned n;
	static int state;               /* 1 nach ESC, 2 in der Folge, 3 ESC darin */

	switch (state) {
	case 0:
		if (ch == 033)
			state = 1;
		return 0;               /* das ESC haelt is_question zurueck */
	case 1:
		state = ch == '_' ? 2 : ch == 033;
		n = 0;
		if (state == 2)
			nheld = 0;
		return state == 2;
	case 2:
		if (ch == 033)
			state = 3;
		else if (n == sizeof buf)
			state = 0;      /* kein Ende: war wohl Muell */
		else if ((unsigned char)ch >= ' ')
			buf[n++] = ch;
		return 1;
	}
	state = 0;
	if (ch == '\\') {
		note("%s: %.*s", n && buf[0] == 'V' ? "sprites" : "ton", (int)n, buf);
		show();
		if (n && buf[0] == 'V') {
			sprite_sequence(buf, n);
		} else {
			sound_sequence(buf, n);
			if (n && buf[0] == 'S')
				mark_due();
		}
	}
	return 1;
}

/* Terminaltyp: -t, sonst die Einstellung des Fensters */
static const char *opt_type;
static int vt52;                        /* gerade im VT52-Modus */

static const char *term_type(void)
{
	static const char *last;
	const char *t = opt_type ? opt_type : con_type();

	if (!t)
		t = "VT200";
	if (t != last)                          /* gerade erst eingestellt */
		vt52 = !strcmp(t, "VT52");
	last = t;
	return t;
}

/* "Was bist du?" (ESC [c, ESC [0c, ESC Z) beantwortet SIDTERM selbst, passend
   zum gemeldeten Terminaltyp. Fenster antworten sonst mit Kennungen, die
   VMS 5.5 nicht kennt, und im Skriptbetrieb antwortet niemand. */
static char held[4];                    /* Anfang einer moeglichen Frage */
static const char *asked[8];            /* Antworten, die noch zu schicken sind */
static unsigned nasked;

static void ask_me(void)
{
	const char *t = term_type();

	if (nasked < sizeof asked / sizeof asked[0])
		asked[nasked++] = vt52 ? "\033/Z" : !strcmp(t, "VT52") || !strcmp(t, "VT100") ?
		                  "\033[?1;2c" : "\033[?62;1;6c";
}

static int is_question(char ch)
{
	static const char *const q[] = { "\033[c", "\033[0c", "\033Z" };
	unsigned i;

	held[nheld++] = ch;
	for (i = 0; i < 3; i++)
		if (strlen(q[i]) >= nheld && !memcmp(q[i], held, nheld)) {
			if (strlen(q[i]) == nheld) {
				ask_me();
				nheld = 0;
			}
			return 1;
		}
	return 0;
}

static void put_char(char ch);

/* Verfolgt ESC =, ESC >, ESC [?1h und ESC [?1l fuer die Tasten */
static void mode_see(char ch)
{
	static char seq[24];
	static unsigned n;
	static int modes;
	int old = modes;
	char *p;

	if (ch == 033 || ch == (char)0x9b) {
		seq[0] = '[';
		n = ch == 033 ? 1 : 2;          /* 1: nach ESC, sonst in der Folge */
		return;
	}
	if (!n)
		return;
	if (n == 1) {
		if (ch == '[') {
			n = 2;
			return;
		}
		if (ch == '=')
			modes |= KM_KEYPAD;
		else if (ch == '>')
			modes &= ~KM_KEYPAD;
		else if (ch == '<')
			vt52 = 0;
		else if (ch == 'c') {
			modes = 0;
			vt52 = !strcmp(term_type(), "VT52");
		}
		n = 0;
	} else {
		if (n < sizeof seq)
			seq[n - 1] = ch;
		n++;
		if (ch < 0x40 || ch > 0x7e)
			return;
		if (n <= sizeof seq) {
			seq[n - 1] = 0;
			if (seq[1] == '?' && (ch == 'h' || ch == 'l')) {
				for (p = seq + 2; *p; p++)
					if (*p == '1' && (p[-1] == '?' || p[-1] == ';') &&
					    (p[1] == ';' || p[1] == ch))
						modes = ch == 'h' ? modes | KM_CURSOR :
						        modes & ~KM_CURSOR;
				if (ch == 'l' && !strcmp(seq, "[?2l"))
					vt52 = 1;
			} else if (ch == 'p' && (seq[n - 3] == '!' || seq[n - 3] == '"'))
				modes = 0;              /* Zuruecksetzen, Betriebsart */
		}
		n = 0;
	}
	if (modes != old)
		con_modes(modes);
}

static void term_write(void *ctx, const char *buf, long n)
{
	unsigned i, k;

	(void)ctx;
	for (; n > 0; n--, buf++) {
		if (is_apc(*buf) || is_question(*buf))
			continue;
		/* keine Frage: ausgeben, das letzte Zeichen kann eine neue beginnen */
		k = nheld - 1;
		nheld = 0;
		for (i = 0; i < k; i++)
			put_char(held[i]);
		if (*buf == 033 && k)
			is_question(*buf);
		else
			put_char(*buf);
	}
}

/* VMS schickt ISO 8859-1 (DEC MCS); ein UTF-8-Fenster braucht es umgesetzt,
   die 8-Bit-Steuerzeichen (CSI usw.) als ESC-Folge */
static void put_char(char ch)
{
	unsigned char c = (unsigned char)ch;

	if (outlen > sizeof out - 4)
		show();
	mode_see(ch);
	if (script.f)
		script_see((char)c);
	if (c < 0x80 || !con_utf8())
		out[outlen++] = (char)c;
	else if (c < 0xa0) {
		out[outlen++] = 033;
		out[outlen++] = (char)(c - 0x40);
	} else {
		out[outlen++] = (char)(0xc0 | c >> 6);
		out[outlen++] = (char)(0x80 | (c & 0x3f));
	}
}

static void cterm_log(void *ctx, const char *msg)
{
	(void)ctx;
	note("cterm: %s", msg);
}

/* Trennzeichen: Strg-] oder Strg-F12 (auf deutschen Tastaturen leichter).
   Stelle im Puffer oder -1. */
static int find_quit(const char *k, int n)
{
	static const char f12[] = "\033[24;5~";
	int i;

	for (i = 0; i < n; i++)
		if (k[i] == 0x1d ||
		    (n - i >= (int)sizeof f12 - 1 && !memcmp(k + i, f12, sizeof f12 - 1)))
			return i;
	return -1;
}

/* Tasten, die die VAX noch nicht haben will: beim Einfuegen langer Texte
   kommt mehr, als zwischen zwei Leseanforderungen passt */
static struct {
	char *p;
	size_t len, pos, size;
} keys;

static void keys_add(const char *k, int n)
{
	if (keys.pos == keys.len)
		keys.pos = keys.len = 0;
	if (keys.len + (size_t)n > keys.size) {
		size_t size = keys.size * 2 + 4096;
		char *p = realloc(keys.p, size);

		if (!p)
			return;
		keys.p = p;
		keys.size = size;
	}
	memcpy(keys.p + keys.len, k, (size_t)n);
	keys.len += (size_t)n;
}

static void keys_feed(struct cterm *c)
{
	while (keys.pos < keys.len &&
	       (c->read_pending || c->ahead_len < sizeof c->ahead / 2))
		cterm_keys(c, keys.p + keys.pos++, 1);
}

/* ---- LAT ------------------------------------------------------------------- */

static int lat_held;                    /* die VAX hat mit XOFF angehalten */
static unsigned long lat_heldat;

/* Der Eingabepuffer von VMS fasst 78 Zeichen, und ohne SET TERMINAL/HOSTSYNC
   gehen weitere verloren, ohne dass XOFF kommt. Langer Text geht deshalb in
   Stuecken hinaus, das naechste erst nach dem Echo des vorigen. */
#define PIECE     40
#define TYPED     20            /* so wenig passt immer noch dazu */
#define NOECHO_MS 2000          /* ohne Echo (Passwort) geht es dann weiter */

static struct {
	char want[PIECE];               /* erwartetes Echo ohne Leerraum */
	unsigned len, seen;
	int esc;                        /* in einer Steuerfolge */
	unsigned long since;
} echoed;

static void echo_want(const char *p, unsigned n)
{
	echoed.len = echoed.seen = 0;
	echoed.since = plat_ms();
	for (; n; n--, p++)
		if ((unsigned char)*p > ' ' || *p == '\r')
			echoed.want[echoed.len++] = *p;
}

/* Steuerfolgen, Leerraum und Zeilenumbrueche im Echo zaehlen nicht */
static void echo_see(char ch)
{
	unsigned char c = (unsigned char)ch;

	if (c == 033) {
		echoed.esc = 1;
		return;
	}
	if (echoed.esc) {
		if (echoed.esc == 1)
			echoed.esc = ch == '[' ? 2 : 0;
		else if (c >= 0x40)
			echoed.esc = 0;
		return;
	}
	if (echoed.seen == echoed.len || (c <= ' ' && ch != echoed.want[echoed.seen]))
		return;
	if (ch != echoed.want[echoed.seen])
		echoed.seen = 0;
	if (ch == echoed.want[echoed.seen])
		echoed.seen++;
}

/* Der Rechner liefert den fertigen Bildschirminhalt. XOFF und XON gelten dem
   Terminalserver, also uns: Sein Eingabepuffer ist voll. */
static void lat_net(const unsigned char *p, unsigned n)
{
	for (; n; n--, p++)
		if (*p == 0x13) {
			lat_held = 1;
			lat_heldat = plat_ms();
		} else if (*p == 0x11) {
			lat_held = 0;
		} else {
			echo_see((char)*p);
			term_write(NULL, (const char *)p, 1);
		}
}

static void lat_feed(void)
{
	size_t n = keys.len - keys.pos, i;
	const char *p = keys.p + keys.pos;

	/* ein verlorenes XON soll die Tastatur nicht fuer immer sperren */
	if (lat_held && plat_ms() - lat_heldat > 10000)
		lat_held = 0;
	if (!n || lat_held || !ses.link || net_pending(ses.link))
		return;
	if (n > TYPED) {
		if (echoed.seen < echoed.len && plat_ms() - echoed.since < NOECHO_MS)
			return;
		if (n > PIECE)
			n = PIECE;
		for (i = 0; i < n; i++)
			if (p[i] == '\r')
				n = i + 1;
		echo_want(p, (unsigned)n);
	}
	if (!net_send(ses.link, (const unsigned char *)p, (unsigned)n))
		keys.pos += n;
}

static void lat_print(const char *s)
{
	say("%s\n", s);
}

/* alle bekannten Dienste */
static int lat_known(void)
{
	char s[200];
	int i;

	if (service)
		return net_admin(IPC_COMMAND, "SHOW KNOWN SERVICES", 19, lat_print);
	say("\nService           Node           Rating  Identification\n\n");
	for (i = 0; net_lat_line(i, s, sizeof s); i++)
		say("%s\n", s);
	say("\n%d service%s\n", i, i == 1 ? "" : "s");
	return i ? 0 : 1;
}

static int lat_list(void)
{
	unsigned long t = plat_ms();
	int rc;

	if (net_lat_start(cfg.iface))
		return 1;
	if (!service) {
		say("Listening for LAT services for 65 seconds, Ctrl-C to stop ...\n");
		while (!net_dead && !plat_stopped() && plat_ms() - t < 65000)
			net_pump(100);
	}
	rc = lat_known();
	net_stop();
	return rc != 0;
}

/* lat: Name des LAT-Dienstes, NULL = CTERM zu node. name: fuer den Fenstertitel */
static int login(dn_u16 node, const char *lat, const char *name)
{
	struct cterm c;
	struct msg *m;
	unsigned long t, last;
	unsigned i;
	int rc = 0, quit = 0;

	if (lat ? net_lat_start(cfg.iface) : net_start(cfg.iface, cfg.addr))
		return 1;
	if (lat) {
		say("LAT%s, connecting to %s ... Ctrl-C to cancel\n", service ? " via DNETD" : "", lat);
		if (link_open_lat(lat)) {
			if (!plat_stopped()) {
				say("No connection to %s: %s (%d).\n", lat, lat_reason_text(ses.reason),
				    ses.reason);
				if (ses.reason == LAT_R_NOSVC && !net_dead)
					lat_known();
			}
			rc = 1;
			goto done;
		}
		memset(&c, 0, sizeof c);
		goto connected;
	}
	if (node == net_addr()) {
		net_stop();
		say("The PC and the remote node have the same address.\n");
		return 1;
	}
	say("%s%s, connecting to %s ... Ctrl-C to cancel\n", dn_ntoa(net_addr()),
	    service ? " via DNETD" : "", dn_ntoa(node));

	if (link_open(node, CTERM_OBJECT)) {
		if (!plat_stopped())
			say("No connection to %s: %s (%d).\n", dn_ntoa(node), reason_text(ses.reason),
			    ses.reason);
		rc = 1;
		goto done;
	}

	memset(&c, 0, sizeof c);
	c.net_write = net_write;
	c.term_write = term_write;
	c.log = cterm_log;
	c.verbose = logfile != NULL;
	strcpy(c.revision, "SIDTERM");
	snprintf(c.termtype, sizeof c.termtype, "%s", term_type());
	con_size(&c.width, &c.height);
	cterm_init(&c);

connected:
	con_title(name);
	say("Connected. Disconnect with Ctrl-F12 or Ctrl-].\n");
	script.limit = 30000;
	if (!script.f && con_raw()) {
		say("This is not a terminal window.\n");
		rc = 1;
		goto done;
	}
	last = plat_ms();
	while (!quit && !plat_stopped()) {
		char kb[256];
		int k, q, got = 0;

		net_pump(holding() || slow.pos < slow.len ? 5 : 20);
		while (!c.unbound && (m = next_msg()) != NULL) {
			if (lat)
				lat_net(m->data, m->len);
			else
				cterm_net(&c, m->data, (long)m->len);
			got = 1;
			free(m);
		}
		if (sound_active())
			show();
		else if (got)
			slow_packet(lat || c.read_pending);     /* LAT buendelt nicht */
		else
			slow_step();
		if (c.unbound || ses.gone || net_dead)
			break;
		for (i = 0; i < nasked; i++)
			if (lat)
				keys_add(asked[i], (int)strlen(asked[i]));
			else
				cterm_keys(&c, asked[i], (long)strlen(asked[i]));
		nasked = 0;
		while ((k = script.f ? script_read(kb, sizeof kb) : con_read(kb, sizeof kb)) > 0) {
			q = script.f ? -1 : find_quit(kb, k);
			if (q >= 0) {
				quit = 1;
				break;
			}
			/* Strg-C und Strg-Y warten nicht hinter eingefuegtem Text */
			if (k == 1 && (kb[0] == 3 || kb[0] == 25))
				keys.pos = keys.len;
			if (k == 1 && kb[0] == 25)
				sound_silence();
			note("%d characters from the keyboard", k);
			slow_flush();
			keys_add(kb, k);
			if (script.f)
				break;
		}
		if (k < 0 || quit)
			break;
		if (lat) {
			lat_feed();
		} else {
			keys_feed(&c);
			t = plat_ms();
			cterm_tick(&c, (long)(t - last));
			last = t;
		}
		if (outlen)
			show();         /* Reihenfolge wahren */
	}
	show();
	hold_flush();
	sound_close();
	con_restore();
	if (net_dead)
		say(service ? "\nDNETD was stopped.\n" : "\nThe network card has stopped responding.\n");
	else if (c.unbound || !ses.gone || ses.reason == 0 || (lat && ses.reason == LAT_R_USER))
		say("\nSession ended.\n");
	else {
		say("\nSession ended: %s (%d).\n",
		    lat ? lat_reason_text(ses.reason) : reason_text(ses.reason), ses.reason);
		rc = 1;
	}
	if (script.failed)
		rc = 3;
done:
	link_close();
	net_stop();
	return rc;
}

/* ---- Pruefung: woran scheitert es? ------------------------------------------ */

#define MIRROR_OBJECT 25
#define ROUNDS        10

/* schickt n Byte an MIRROR und wartet auf das Echo: ms, <0 = keines */
static long echo(unsigned n)
{
	static unsigned char buf[2048];
	unsigned long t = plat_ms();
	struct msg *m = NULL;
	unsigned i;
	int ok;

	buf[0] = 0;
	for (i = 1; i < n; i++)
		buf[i] = (unsigned char)(i * 7);
	if (net_write(NULL, buf, (long)n))
		return -1;
	while (!(m = next_msg()) && !ses.gone && !net_dead && !plat_stopped() &&
	       plat_ms() - t < 15000)
		net_pump(20);
	if (!m)
		return -1;
	ok = m->len == n && m->data[0] == 1 && !memcmp(m->data + 1, buf + 1, n - 1);
	free(m);
	return ok ? (long)(plat_ms() - t) : -1;
}

static int probe(dn_u16 node)
{
	static const unsigned sizes[] = { 40, 200, 500, 1000, 1400 };
	unsigned char mac[6];
	unsigned i, lost = 0, slow = 0;
	int hears = 0, silent;

	dn_node_mac(mac, service ? net_addr() : cfg.addr);
	say("1. Can %s be heard?\n", dn_ntoa(node));
	if (service) {
		dn_u16 a;

		net_node(dn_ntoa(node), &a, &hears);
		say(hears ? "Yes, DNETD hears it.\n" : "DNETD does not hear it at the moment.\n");
	} else if (scan(60, node) || plat_stopped()) {
		return 1;
	} else {
		hears = was_heard(node);
	}
	if (!service && was_heard(cfg.addr)) {
		say("\nRESULT: Address %s is already taken. Please use another one.\n",
		    dn_ntoa(cfg.addr));
		return 1;
	}

	say("\n2. Does %s answer? (PC sends as %s, %02X-%02X-%02X-%02X-%02X-%02X)\n", dn_ntoa(node),
	    dn_ntoa(service ? net_addr() : cfg.addr), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	if (net_start(cfg.iface, cfg.addr))
		return 1;
	if (link_open(node, MIRROR_OBJECT)) {
		/* 38 und 39 meldet der DECnet-Kern selbst, wenn nichts zurueckkommt */
		silent = !ses.gone || ses.reason == 38 || ses.reason == 39;
		if (!silent) {
			say("Yes, but it rejects the echo test: %s (%d).\n", reason_text(ses.reason),
			    ses.reason);
			say("\nRESULT: DECnet works in both directions. Large packets could not be\n"
			    "tested. Logging in may work all the same.\n");
		} else if (hears)
			say("No.\n\nRESULT: The PC hears the VAX but gets no answer. Probably a device\n"
			    "in between (WLAN, VPN bridge, switch with port security) blocks the\n"
			    "DECnet MAC address of the PC.\n");
		else if (service)
			say("No.\n\nRESULT: Neither hello nor answer. To see which nodes DNETD hears, use\n"
			    "ncp SHOW ADJACENT NODES. If there are none, it is probably the wrong card.\n");
		else if (nframes)
			say("No.\n\nRESULT: DECnet from other nodes arrives, but not from %s.\n"
			    "Is the address right, and is DECnet running there?\n", dn_ntoa(node));
		else
			say("No.\n\nRESULT: There is no DECnet at all on this card. Either it is the\n"
			    "wrong card, or a device in between forwards only IP.\n");
		link_close();
		net_stop();
		return silent;
	}
	say("Yes.\n\n3. Do large packets get through? %d echoes each:\n", ROUNDS);
	for (i = 0; i < sizeof sizes / sizeof sizes[0] && !lost && !plat_stopped(); i++) {
		long ms, min = -1, max = 0;
		unsigned r;

		if (ses.maxlen && sizes[i] > ses.maxlen)
			break;
		net_maxframe = 0;
		for (r = 0; r < ROUNDS && !lost && !plat_stopped(); r++) {
			ms = echo(sizes[i]);
			if (ms < 0) {
				lost = sizes[i];
				break;
			}
			if (min < 0 || ms < min)
				min = ms;
			if (ms > max)
				max = ms;
			if (ms > 400)           /* so spaet kommt nur eine Wiederholung */
				slow++;
		}
		if (lost)
			say("  %4u bytes: no echo\n", sizes[i]);
		else if (service)
			say("  %4u bytes: %ld to %ld ms\n", sizes[i], min, max);
		else
			say("  %4u bytes: %ld to %ld ms, largest frame %u bytes\n", sizes[i], min, max,
			    net_maxframe);
	}
	if (!plat_stopped()) {
		if (lost)
			say("\nRESULT: DECnet works, but messages of %u bytes get lost. This points to\n"
			    "a packet size (MTU) that is too small or a badly disturbed path.\n",
			    lost);
		else if (slow)
			say("\nRESULT: DECnet works, but %u echoes took unusually long.\n"
			    "Packets are probably being lost on the way.\n", slow);
		else
			say("\nRESULT: DECnet to the VAX works perfectly.\n");
	}
	link_close();
	net_stop();
	return lost != 0;
}

/* ---- Aufruf ------------------------------------------------------------------ */

static int usage(void)
{
	say("SIDTERM " VERSION ", DECnet terminal\n\n"
	       "  sidterm                  connect to the first node in the settings,\n"
	       "                           set up on the first run\n"
	       "  sidterm NAME             or AREA.NODE: connect to this node\n"
	       "  sidterm /LAT SERVICE     connect by LAT, like a terminal server (or -l)\n"
	       "  sidterm /LAT             list the LAT services\n"
	       "  sidterm -e               set up again\n"
	       "  sidterm -k               list the network cards\n"
	       "  sidterm -s [SECONDS]     search for DECnet nodes (listens only)\n"
	       "  sidterm -p [NAME]        check the path and say what is wrong\n\n"
	       "Options before that:\n"
	       "  -a AREA.NODE             address of this PC (then without the DNETD service)\n"
	       "  -i CARD                  number from -k or name (likewise)\n"
	       "  -t TYPE                  reported terminal type, default VT200\n"
	       "  -x FILE                  script instead of keyboard, see README.TXT\n"
	       "  -q                       without sound\n"
	       "  -w FILE                  also record the sound as a WAV file\n"
	       "  -v                       write a log to " LOGFILE "\n");
	return 2;
}

static int run(int argc, char **argv)
{
	static struct plat_if list[PLAT_MAXIF];
	dn_u16 node;
	const char *wavfile = NULL;
	int i, check = 0, mute = 0, own = 0, lat = 0, fresh = 0;

	for (i = 1; i < argc && argv[i][0] == '-'; i++) {
		const char *arg = i + 1 < argc ? argv[i + 1] : NULL;

		if (!argv[i][1] || argv[i][2])
			return usage();
		switch (argv[i][1]) {
		case 'k':
			return show_cards(list) <= 0;
		case 'e':
			return setup() != 0;
		case 's':
			if (!cfg.iface[0]) {
				say("Please give the card first: sidterm -i CARD -s\n");
				return 1;
			}
			return scan(arg && atoi(arg) > 0 ? atoi(arg) : 45, 0) != 0;
		case 'l':
			lat = 1;
			break;
		case 'p':
			check = 1;
			break;
		case 'v':
			logfile = fopen(LOGFILE, "w");
			if (!logfile)
				say("%s: %s\n", LOGFILE, strerror(errno));
			break;
		case 'a':
			if (!arg || parse_addr(arg, &cfg.addr))
				return usage();
			own = 1;
			i++;
			break;
		case 'i':
			if (!arg || pick_card(arg))
				return arg ? 1 : usage();
			own = 1;
			i++;
			break;
		case 'x':
			if (!arg)
				return usage();
			script.f = fopen(arg, "r");
			if (!script.f) {
				say("%s: %s\n", arg, strerror(errno));
				return 1;
			}
			i++;
			break;
		case 'q':
			mute = 1;
			break;
		case 'w':
			if (!arg)
				return usage();
			wavfile = arg;
			i++;
			break;
		case 't':
			if (!arg)
				return usage();
			opt_type = arg;
			i++;
			break;
		default:
			return usage();
		}
	}
	if (i < argc && same_name(argv[i], "/LAT")) {
		lat = 1;
		i++;
	}
	if (argc - i > 1 || (lat && check))
		return usage();
	if (logfile) {
		net_note = note_core;
		net_frame = note_frame;
	}
	/* wer Adresse oder Karte angibt, will sie auch benutzen */
	service = !own && net_service("SIDTERM");
	if (lat) {
		if (!service && !cfg.iface[0]) {
			say("Which network card? Please use sidterm -i CARD /LAT, with a number from here:\n");
			show_cards(list);
			return 1;
		}
		if (i == argc)
			return lat_list();
		if (strlen(argv[i]) > LAT_NAMELEN) {
			say("%s is too long for a LAT service.\n", argv[i]);
			return 1;
		}
		if (sound_open(mute, wavfile)) {
			say("%s: %s\n", wavfile, strerror(errno));
			return 1;
		}
		return login(0, argv[i], argv[i]);
	}
	if (service && i == argc && !cfg.nhosts) {
		say("Please name a node: sidterm NAME. To see the known ones: ncp SHOW KNOWN NODES\n");
		return 1;
	}
	if (!service && (!cfg.iface[0] || !cfg.addr || (i == argc && !cfg.nhosts))) {
		if (setup())
			return 1;
		fresh = 1;
	}
	/* wer eben erst eingerichtet hat, meint den Rechner von dort */
	if (i == argc || (fresh && find_node(argv[i], &node)))
		node = cfg.hosts[0].addr;
	else if (find_node(argv[i], &node)) {
		say("Unknown node %s.\n", argv[i]);
		return 1;
	}
	if (check)
		return probe(node);
	if (sound_open(mute, wavfile)) {
		say("%s: %s\n", wavfile, strerror(errno));
		return 1;
	}
	return login(node, NULL, i < argc ? argv[i] : cfg.hosts[0].name);
}

int main(int argc, char **argv)
{
	char name[40], *by_name[] = { argv[0], name, NULL }, *by_lat[] = { argv[0], "/LAT", name, NULL };
	int rc, lat = 0;

	con_init();
	load_cfg();
	snprintf(name, sizeof name, "%s", cfg.nhosts ? cfg.hosts[0].name : "");
	rc = argc == 1 ? con_connect(name, sizeof name, &lat) : 1;
	if (rc < 0)
		return 0;
	if (!rc)
		rc = lat ? run(3, by_lat) : run(2, by_name);
	else
		rc = run(argc, argv);
	if (logfile)
		fclose(logfile);
	if (!script.f)
		con_pause();
	return rc;
}
