/*
 * sidterm.c - DECnet-Terminal fuer Windows und Linux.
 *
 * Der PC wird selbst ein DECnet-Phase-IV-Endknoten und meldet sich per
 * CTERM (wie SET HOST) an einem VMS-Rechner an. Die VT-Darstellung macht
 * das Terminalfenster, in dem SIDTERM laeuft.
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

#include "plat.h"
#include "keys.h"
#include "sound.h"
#include "decnet/dn.h"
#include "decnet/cterm.h"

#define VERSION   "0.10"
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
static unsigned char mymac[6];
static unsigned long last_tick;
static unsigned maxframe;               /* groesster DECnet-Rahmen, fuer die Pruefung */
static int dead;                        /* Netzwerkkarte weg */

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
static void note_frame(const char *dir, const unsigned char *f, unsigned n, int content)
{
	unsigned i;

	if (!logfile)
		return;
	fprintf(logfile, "%10lu %s %02x-%02x-%02x-%02x-%02x-%02x %u", plat_ms(), dir,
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

/* ---- Umgebung fuer den DECnet-Kern --------------------------------------- */

static void send_frame(void *ctx, const dn_u8 *dst, const dn_u8 *payload, unsigned len)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned n = 14 + len;

	(void)ctx;
	if (n > sizeof f)
		return;
	memcpy(f, dst, 6);
	memcpy(f + 6, mymac, 6);
	f[12] = DN_ETHERTYPE >> 8;
	f[13] = DN_ETHERTYPE & 0xff;
	memcpy(f + 14, payload, len);
	while (n < 60)
		f[n++] = 0;
	if (n > maxframe)
		maxframe = n;
	note_frame("->", f, n, 0);
	if (eth_send(f, n))
		note("Senden misslungen");
}

static void *xalloc(void *ctx, unsigned n) { (void)ctx; return malloc(n); }
static void xfree(void *ctx, void *p) { (void)ctx; free(p); }

static void core_log(void *ctx, int level, const char *msg)
{
	(void)ctx;
	(void)level;
	note("%s", msg);
}

static void net_pump(int ms)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t;
	int n;

	plat_wait(ms);
	while ((n = eth_recv(f, sizeof f)) > 0) {
		if (!memcmp(f + 6, mymac, 6) || (memcmp(f, mymac, 6) && !(f[0] & 1)))
			continue;
		if ((unsigned)n > maxframe)
			maxframe = (unsigned)n;
		note_frame("<-", f, (unsigned)n, 1);
		dn_input(f + 6, f, f + 14, (unsigned)n - 14);
	}
	if (n < 0)
		dead = 1;
	t = plat_ms();
	if (t - last_tick >= 100) {
		dn_tick((unsigned)(t - last_tick));
		last_tick = t;
	}
}

static int net_start(void)
{
	struct dn_env env;
	char name[32];

	snprintf(name, sizeof name, "SIDTERM-%s", dn_ntoa(cfg.addr));
	if (plat_lock(name)) {
		say("Auf diesem PC läuft schon ein SIDTERM mit der Adresse %s. Beide Sitzungen\n"
		    "würden sich gegenseitig trennen. Bitte mit -a eine andere freie Adresse nehmen.\n",
		    dn_ntoa(cfg.addr));
		return -1;
	}
	if (eth_open(cfg.iface))
		return -1;
	dn_node_mac(mymac, cfg.addr);
	memset(&env, 0, sizeof env);
	env.send_frame = send_frame;
	env.alloc = xalloc;
	env.free = xfree;
	env.log = core_log;
	env.loglevel = logfile ? DN_LOG_DEBUG : DN_LOG_ERR;
	dn_init(&env, cfg.addr);
	dn_seed_links((dn_u16)(time(NULL) ^ (plat_ms() << 4)));
	last_tick = plat_ms();
	dn_tick(0);
	return 0;
}

/* ---- Adressen und Einstellungen ------------------------------------------ */

static int parse_addr(const char *s, dn_u16 *out)
{
	unsigned a, n;
	char c;

	if (sscanf(s, "%u.%u%c", &a, &n, &c) != 2 || a < 1 || a > 63 || n < 1 || n > 1023)
		return -1;
	*out = (dn_u16)(a << 10 | n);
	return 0;
}

static int same_name(const char *a, const char *b)
{
	for (; *a && *b; a++, b++)
		if ((*a >= 'a' && *a <= 'z' ? *a - 32 : *a) != (*b >= 'a' && *b <= 'z' ? *b - 32 : *b))
			return 0;
	return *a == *b;
}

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
	fprintf(f, "# SIDTERM. Weitere Rechner: rechner NAME BEREICH.KNOTEN\n");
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
		what = "Endknoten";
	else if (n > p + 10 && (f[p] & 0x0f) == 0x0b)
		what = (f[p + 10] & 3) == 1 ? "Bereichsrouter" : "Router";
	say("  %-8s %02X-%02X-%02X-%02X-%02X-%02X  %s\n", dn_ntoa(a),
	       m[0], m[1], m[2], m[3], m[4], m[5], what);
}

/* bis zu seconds lang, oder bis until (0 = niemand) gehoert wurde */
static int scan(int seconds, dn_u16 until)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t0;
	int n = 0;

	if (eth_open(cfg.iface))
		return -1;
	say("Lausche bis zu %d Sekunden auf DECnet-Rechner ...\n", seconds);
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
		say("Die Netzwerkkarte antwortet nicht mehr.\n");
		return -1;
	}
	if (nheard)
		say("%d gefunden, %lu Pakete, das größte mit %d Byte.\n", nheard, nframes, largest);
	else
		say("Keinen gefunden, %lu DECnet-Pakete.\n", nframes);
	return 0;
}

/* ---- Einrichtung ---------------------------------------------------------- */

static int ask(const char *q, char *buf, int max)
{
	say("%s", q);
	if (!fgets(buf, max, stdin))
		return -1;
	buf[strcspn(buf, "\r\n")] = 0;
	return plat_stopped() ? -1 : 0;
}

static int show_cards(struct plat_if *list)
{
	int i, n = eth_list(list, PLAT_MAXIF);

	if (n == 0)
		say("Keine Netzwerkkarte gefunden (fehlen Rechte?).\n");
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
		say("Karte %s gibt es nicht.\n", s);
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

	say("SIDTERM einrichten\n\nNetzwerkkarten:\n");
	if (show_cards(list) <= 0)
		return -1;
	do {
		if (ask("Nummer der Karte im LAN der VAX: ", s, sizeof s))
			return -1;
	} while (!*s || pick_card(s));
	say("\n");
	if (scan(45, 0))
		return -1;
	say("\nDein PC braucht eine eigene, freie DECnet-Adresse im Bereich der VAX.\n"
	       "Die Liste oben ist nicht vollständig: DECserver und Rechner, die gerade\n"
	       "nicht laufen, fehlen darin.\n");
	for (;;) {
		if (ask("Adresse für diesen PC: ", s, sizeof s))
			return -1;
		if (parse_addr(s, &cfg.addr))
			say("Bitte als BEREICH.KNOTEN angeben, Bereich 1-63, Knoten 1-1023.\n");
		else if (was_heard(cfg.addr))
			say("Die Adresse ist vergeben.\n");
		else
			break;
	}
	for (;;) {
		if (ask("Adresse der VAX: ", s, sizeof s))
			return -1;
		if (parse_addr(s, &host))
			say("Bitte als BEREICH.KNOTEN angeben.\n");
		else if (host == cfg.addr)
			say("Das ist die Adresse des PCs.\n");
		else
			break;
	}
	if (ask("Name der VAX [VAX]: ", s, sizeof s))
		return -1;
	if (sscanf(s, "%15s", name) != 1)
		strcpy(name, "VAX");
	cfg.nhosts = 1;
	strcpy(cfg.hosts[0].name, name);
	cfg.hosts[0].addr = host;
	if (save_cfg())
		return -1;
	say("Gespeichert in %s.\n\n", CFGFILE);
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
	case 0:  return "von der Gegenstelle abgelehnt";
	case 1:  return "dort sind keine Verbindungen mehr frei";
	case 3:  return "der Rechner fährt herunter";
	case 4:  return "dort gibt es kein CTERM (Objekt 42)";
	case 6:  return "das Objekt ist ausgelastet";
	case 34: return "Zugriff verweigert";
	case 38: return "keine Antwort";
	case 39: return "nicht erreichbar";
	case 41: return "Verbindung verloren";
	default: return "abgebrochen";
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
static int link_open(dn_u16 node, int object)
{
	struct dn_connreq req;
	unsigned long t = plat_ms();

	memset(&ses, 0, sizeof ses);
	memset(&req, 0, sizeof req);
	req.node = node;
	req.objnum = (dn_u8)object;
	req.srcname = "SIDTERM";
	ses.link = dn_connect(&req, &handler);
	while (ses.link && !ses.up && !ses.gone && !dead && !plat_stopped() &&
	       plat_ms() - t < 30000)
		net_pump(50);
	if (ses.up && !ses.gone)
		return 0;
	if (!ses.gone)
		ses.reason = dead ? 41 : 38;
	return -1;
}

static void link_close(void)
{
	struct msg *m;
	unsigned long t = plat_ms();

	if (ses.link) {
		dn_disconnect(ses.link, 0, NULL, 0);
		while (!ses.gone && !dead && plat_ms() - t < 1000)
			net_pump(50);
	}
	while ((m = next_msg()) != NULL)
		free(m);
}

static int net_write(void *ctx, const unsigned char *buf, long n)
{
	(void)ctx;
	return ses.link ? dn_send(ses.link, buf, (unsigned)n) : -1;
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
			say("\nSKRIPT: \"%s\" kam nicht innerhalb von %lu Sekunden.\n", script.want,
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
				say("\nSKRIPT: In %s steht nichts Lesbares.\n", arg);
				script.failed = 1;
				return -1;
			}
			strcat(buf, "\r");
			return (int)strlen(buf);
		} else if (!strcmp(line, "datei") && *arg) {
			FILE *t = fopen(arg, "rb");
			int ch;

			if (!t) {
				say("\nSKRIPT: %s: %s\n", arg, strerror(errno));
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
			say("\nSKRIPT: \"%s\" ist unbekannt oder unvollständig.\n", line);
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

/* APC-Folgen, ESC _ ... ESC \, sind nie Text. Die mit S sind Toene. */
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
		note("ton: %.*s", (int)n, buf);
		show();
		sound_sequence(buf, n);
		if (n && buf[0] == 'S' && hold.nmarks < MARKS &&
		    (long)(sound_due() - plat_ms()) > 0) {
			hold.mark[hold.nmarks].due = sound_due();
			hold.mark[hold.nmarks++].pos = hold.len;
		}
	}
	return 1;
}

/* "Was bist du?" (ESC [c, ESC [0c, ESC Z) beantwortet SIDTERM selbst, passend
   zum gemeldeten Terminaltyp. Fenster antworten sonst mit Kennungen, die
   VMS 5.5 nicht kennt, und im Skriptbetrieb antwortet niemand. */
static char held[4];                    /* Anfang einer moeglichen Frage */
static int asked;

static int is_question(char ch)
{
	static const char *const q[] = { "\033[c", "\033[0c", "\033Z" };
	unsigned i;

	held[nheld++] = ch;
	for (i = 0; i < 3; i++)
		if (strlen(q[i]) >= nheld && !memcmp(q[i], held, nheld)) {
			if (strlen(q[i]) == nheld) {
				asked++;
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
		else if (ch == 'c')
			modes = 0;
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

static int login(dn_u16 node, const char *termtype)
{
	struct cterm c;
	struct msg *m;
	unsigned long t, last;
	int rc = 0, quit = 0;

	if (node == cfg.addr) {
		say("Der PC und der Zielrechner haben dieselbe Adresse.\n");
		return 1;
	}
	if (net_start())
		return 1;
	say("%s, Verbindung zu %s ... Abbruch mit Strg-C\n", dn_ntoa(cfg.addr), dn_ntoa(node));

	if (link_open(node, CTERM_OBJECT)) {
		if (!plat_stopped())
			say("Keine Verbindung zu %s: %s (%d).\n", dn_ntoa(node), reason_text(ses.reason),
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
	snprintf(c.termtype, sizeof c.termtype, "%s", termtype);
	con_size(&c.width, &c.height);
	cterm_init(&c);

	say("Verbunden. Trennen mit Strg-F12 oder Strg-].\n");
	script.limit = 30000;
	if (!script.f && con_raw()) {
		say("Hier ist kein Terminalfenster.\n");
		rc = 1;
		goto done;
	}
	last = plat_ms();
	while (!quit && !plat_stopped()) {
		char kb[256];
		int k, q, got = 0;

		net_pump(holding() || slow.pos < slow.len ? 5 : 20);
		while (!c.unbound && (m = next_msg()) != NULL) {
			cterm_net(&c, m->data, (long)m->len);
			got = 1;
			free(m);
		}
		if (sound_active())
			show();
		else if (got)
			slow_packet(c.read_pending);
		else
			slow_step();
		if (c.unbound || ses.gone || dead)
			break;
		for (; asked; asked--) {
			const char *id = strcmp(c.termtype, "VT100") ? "\033[?62;1;6c" : "\033[?1;2c";

			cterm_keys(&c, id, (long)strlen(id));
		}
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
			note("%d Zeichen von der Tastatur", k);
			slow_flush();
			keys_add(kb, k);
			if (script.f)
				break;
		}
		if (k < 0 || quit)
			break;
		keys_feed(&c);
		t = plat_ms();
		cterm_tick(&c, (long)(t - last));
		last = t;
		if (outlen)
			show();         /* Reihenfolge wahren */
	}
	show();
	hold_flush();
	sound_close();
	con_restore();
	if (dead)
		say("\nDie Netzwerkkarte antwortet nicht mehr.\n");
	else if (c.unbound || !ses.gone || ses.reason == 0)
		say("\nSitzung beendet.\n");
	else {
		say("\nSitzung beendet: %s (%d).\n", reason_text(ses.reason), ses.reason);
		rc = 1;
	}
	if (script.failed)
		rc = 3;
done:
	link_close();
	dn_shutdown();
	eth_close();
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
	while (!(m = next_msg()) && !ses.gone && !dead && !plat_stopped() &&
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
	int hears, silent;

	dn_node_mac(mac, cfg.addr);
	say("1. Ist %s zu hören?\n", dn_ntoa(node));
	if (scan(60, node))
		return 1;
	if (plat_stopped())
		return 1;
	hears = was_heard(node);
	if (was_heard(cfg.addr)) {
		say("\nERGEBNIS: Die Adresse %s ist schon vergeben. Bitte eine andere nehmen.\n",
		    dn_ntoa(cfg.addr));
		return 1;
	}

	say("\n2. Antwortet %s? (PC sendet als %s, %02X-%02X-%02X-%02X-%02X-%02X)\n", dn_ntoa(node),
	    dn_ntoa(cfg.addr), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	if (net_start())
		return 1;
	if (link_open(node, MIRROR_OBJECT)) {
		/* 38 und 39 meldet der DECnet-Kern selbst, wenn nichts zurueckkommt */
		silent = !ses.gone || ses.reason == 38 || ses.reason == 39;
		if (!silent) {
			say("Ja, lehnt den Echo-Test aber ab: %s (%d).\n", reason_text(ses.reason),
			    ses.reason);
			say("\nERGEBNIS: DECnet geht in beide Richtungen. Große Pakete ließen sich\n"
			    "nicht prüfen. Die Anmeldung kann trotzdem klappen.\n");
		} else if (hears)
			say("Nein.\n\nERGEBNIS: Der PC hört die VAX, bekommt aber keine Antwort. Vermutlich\n"
			    "lässt ein Gerät dazwischen (WLAN, VPN-Bridge, Switch mit Portschutz) die\n"
			    "DECnet-MAC-Adresse des PCs nicht durch.\n");
		else if (nframes)
			say("Nein.\n\nERGEBNIS: DECnet anderer Rechner kommt an, %s aber nicht.\n"
			    "Stimmt die Adresse, und läuft dort DECnet?\n", dn_ntoa(node));
		else
			say("Nein.\n\nERGEBNIS: Auf dieser Karte ist gar kein DECnet zu hören. Entweder ist es\n"
			    "die falsche Karte, oder ein Gerät dazwischen leitet nur IP weiter.\n");
		link_close();
		dn_shutdown();
		eth_close();
		return silent;
	}
	say("Ja.\n\n3. Kommen auch große Pakete durch? Je %d Echos:\n", ROUNDS);
	for (i = 0; i < sizeof sizes / sizeof sizes[0] && !lost && !plat_stopped(); i++) {
		long ms, min = -1, max = 0;
		unsigned r;

		if (ses.maxlen && sizes[i] > ses.maxlen)
			break;
		maxframe = 0;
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
			say("  %4u Byte: kein Echo\n", sizes[i]);
		else
			say("  %4u Byte: %ld bis %ld ms, größter Rahmen %u Byte\n", sizes[i], min, max,
			    maxframe);
	}
	if (!plat_stopped()) {
		if (lost)
			say("\nERGEBNIS: DECnet geht, Nachrichten mit %u Byte gehen aber verloren. Das spricht\n"
			    "für eine zu kleine Paketgröße (MTU) oder starke Störungen auf der Strecke.\n",
			    lost);
		else if (slow)
			say("\nERGEBNIS: DECnet geht, aber %u Echos brauchten auffällig lange.\n"
			    "Auf der Strecke gehen vermutlich Pakete verloren.\n", slow);
		else
			say("\nERGEBNIS: DECnet zur VAX geht einwandfrei.\n");
	}
	link_close();
	dn_shutdown();
	eth_close();
	return lost != 0;
}

/* ---- Aufruf ------------------------------------------------------------------ */

static int usage(void)
{
	say("SIDTERM " VERSION ", DECnet-Terminal\n\n"
	       "  sidterm                  verbindet mit dem ersten eingetragenen Rechner,\n"
	       "                           beim ersten Mal wird eingerichtet\n"
	       "  sidterm NAME             oder BEREICH.KNOTEN: verbindet mit diesem Rechner\n"
	       "  sidterm -e               neu einrichten\n"
	       "  sidterm -k               Netzwerkkarten zeigen\n"
	       "  sidterm -s [SEKUNDEN]    DECnet-Rechner im Netz suchen (nur zuhören)\n"
	       "  sidterm -p [NAME]        prüft die Strecke und sagt, woran es scheitert\n\n"
	       "Davor sind möglich:\n"
	       "  -a BEREICH.KNOTEN        Adresse dieses PCs\n"
	       "  -i KARTE                 Nummer aus -k oder Name\n"
	       "  -t TYP                   gemeldeter Terminaltyp, sonst VT200\n"
	       "  -x DATEI                 Skript statt Tastatur, siehe LIESMICH.TXT\n"
	       "  -q                       ohne Ton\n"
	       "  -w DATEI                 Ton zusätzlich als WAV-Datei aufnehmen\n"
	       "  -v                       Ablauf in " LOGFILE " mitschreiben\n");
	return 2;
}

static int run(int argc, char **argv)
{
	static struct plat_if list[PLAT_MAXIF];
	const char *termtype = "VT200";
	dn_u16 node;
	const char *wavfile = NULL;
	int i, check = 0, mute = 0;

	load_cfg();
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
				say("Erst die Karte angeben: sidterm -i KARTE -s\n");
				return 1;
			}
			return scan(arg && atoi(arg) > 0 ? atoi(arg) : 45, 0) != 0;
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
			i++;
			break;
		case 'i':
			if (!arg || pick_card(arg))
				return arg ? 1 : usage();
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
			termtype = arg;
			i++;
			break;
		default:
			return usage();
		}
	}
	if (argc - i > 1)
		return usage();
	if ((!cfg.iface[0] || !cfg.addr || (i == argc && !cfg.nhosts)) && setup())
		return 1;
	if (i == argc)
		node = cfg.hosts[0].addr;
	else if (find_host(argv[i], &node)) {
		say("Rechner %s ist nicht eingetragen.\n", argv[i]);
		return 1;
	}
	if (check)
		return probe(node);
	if (sound_open(mute, wavfile)) {
		say("%s: %s\n", wavfile, strerror(errno));
		return 1;
	}
	return login(node, termtype);
}

int main(int argc, char **argv)
{
	int rc;

	con_init();
	rc = run(argc, argv);
	if (logfile)
		fclose(logfile);
	con_pause();
	return rc;
}
