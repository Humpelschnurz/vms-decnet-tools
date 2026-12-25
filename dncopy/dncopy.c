/*
 * dncopy.c - kopiert Dateien per DECnet zwischen diesem Rechner und einer
 * VAX, wie COPY auf VMS. Drueben arbeitet FAL (Objekt 17).
 *
 * DECnet-Kern und DAP: Torsten Buelck, siehe decnet/. Netzteil und
 * Einstellungen aus SIDTERM.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
int _dowildcard = -1;                   /* *.BAS wie in jeder Unix-Shell */
#else
#include <termios.h>
#endif

#include "plat.h"
#include "decnet/dn.h"
#include "decnet/dap.h"

#define VERSION  "0.3"
#define CFGFILE  "dncopy.cfg"
#define MAXHOSTS 32
#define RECSIZE  512                    /* Saetze binaerer Dateien */

struct host { char name[16]; dn_u16 addr; };

static struct {
	char iface[256];
	dn_u16 addr;
	char user[40], secret[300];     /* Benutzer, Datei mit dem Passwort */
	struct host hosts[MAXHOSTS];
	int nhosts;
} cfg;

static char cfgname[600] = CFGFILE;
static char password[40];
static int force, mode;                 /* -f; 't', 'b' oder 0 = selbst erkennen */
static FILE *logfile;
static unsigned char mymac[6];
static unsigned long last_tick;
static int dead;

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

static void note(const char *msg)
{
	if (!logfile)
		return;
	fprintf(logfile, "%10lu %s\n", plat_ms(), msg);
	fflush(logfile);
}

/* ---- Netz ------------------------------------------------------------------ */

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
	if (eth_send(f, n))
		note("Senden misslungen");
}

static void *xalloc(void *ctx, unsigned n) { (void)ctx; return malloc(n); }
static void xfree(void *ctx, void *p) { (void)ctx; free(p); }
static void core_log(void *ctx, int level, const char *msg) { (void)ctx; (void)level; note(msg); }
static void dap_log(void *ctx, const char *msg) { (void)ctx; note(msg); }

static void net_pump(int ms)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t;
	int n;

	if (ms)
		plat_wait(ms);
	while ((n = eth_recv(f, sizeof f)) > 0) {
		if (!memcmp(f + 6, mymac, 6) || (memcmp(f, mymac, 6) && !(f[0] & 1)))
			continue;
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

	/* derselbe Name wie bei SIDTERM: eine Adresse darf nur einmal laufen */
	snprintf(name, sizeof name, "SIDTERM-%s", dn_ntoa(cfg.addr));
	if (plat_lock(name)) {
		say("Die Adresse %s ist auf diesem PC schon in Gebrauch (SIDTERM oder DNCOPY).\n"
		    "Bitte warten oder mit -a eine andere freie Adresse nehmen.\n", dn_ntoa(cfg.addr));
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

/* ---- Verbindung zu FAL ------------------------------------------------------ */

struct msg { struct msg *next; unsigned len; unsigned char data[1]; };

static struct {
	struct dn_link *link;
	int up, gone, reason;
	struct msg *head, *tail;
	unsigned char out[DN_SEGSIZE];  /* gesammelte DATA-Nachrichten */
	unsigned outlen, outmax;
	struct dap dap;
} ses;

static void on_connected(struct dn_link *l, const dn_u8 *data, unsigned len)
{
	(void)l; (void)data; (void)len;
	ses.up = 1;
}

static void on_data(struct dn_link *l, const dn_u8 *buf, unsigned len)
{
	struct msg *m = malloc(sizeof *m + len);

	(void)l;
	if (!m) {
		say("Zu wenig Speicher.\n");
		exit(1);
	}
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
	case 1:  return "dort sind keine Verbindungen mehr frei";
	case 3:  return "der Rechner fährt herunter";
	case 4:  return "dort gibt es kein FAL (Objekt 17)";
	case 6:  return "das Objekt ist ausgelastet";
	case 34: return "Zugriff verweigert, Benutzer oder Passwort stimmen nicht";
	case 36: return "Konto ungültig";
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

static long link_read(void *ctx, unsigned char *buf, long max, long timeout)
{
	unsigned long t = plat_ms();
	struct msg *m;
	long n;

	(void)ctx;
	while (!ses.head) {
		if (ses.gone || dead || plat_stopped())
			return -1;
		if ((long)(plat_ms() - t) >= timeout)
			return 0;
		net_pump(20);
	}
	m = next_msg();
	n = (long)m->len < max ? (long)m->len : max;
	memcpy(buf, m->data, (size_t)n);
	free(m);
	return n;
}

static int link_put(const unsigned char *buf, unsigned n)
{
	/* nicht die ganze Datei in die Warteschlange legen */
	while (ses.link && dn_pending(ses.link) >= 12 && !dead && !plat_stopped())
		net_pump(20);
	if (!ses.link || dead || plat_stopped())
		return -1;
	return dn_send(ses.link, buf, n);
}

static int link_flush(void)
{
	unsigned n = ses.outlen;

	ses.outlen = 0;
	return n ? link_put(ses.out, n) : 0;
}

/* Viele kurze Saetze passen in ein Paket, wenn FAL das kann (SYSCAP 18) */
static int link_write(void *ctx, const unsigned char *buf, long n)
{
	(void)ctx;
	if (buf[0] != 8 || (unsigned)n > ses.outmax)            /* 8 = DATA */
		return link_flush() || link_put(buf, (unsigned)n) ? -1 : 0;
	if (ses.outlen + (unsigned)n > ses.outmax && link_flush())
		return -1;
	memcpy(ses.out + ses.outlen, buf, (size_t)n);
	ses.outlen += (unsigned)n;
	return 0;
}

static void link_close(void)
{
	unsigned long t = plat_ms();
	struct msg *m;

	if (ses.link) {
		dn_disconnect(ses.link, 0, NULL, 0);
		while (!ses.gone && !dead && plat_ms() - t < 1000)
			net_pump(20);
	}
	while ((m = next_msg()) != NULL)
		free(m);
	memset(&ses, 0, sizeof ses);
}

/* 0 = FAL ist bereit; besteht die Verbindung schon, bleibt sie */
static int link_open(dn_u16 node)
{
	struct dn_connreq req;
	unsigned long t = plat_ms();

	if (ses.link && ses.up)
		return 0;
	link_close();
	memset(&req, 0, sizeof req);
	req.node = node;
	req.objnum = DAP_OBJECT;
	req.srcname = "DNCOPY";
	req.user = cfg.user;
	req.password = password;
	ses.link = dn_connect(&req, &handler);
	while (ses.link && !ses.up && !ses.gone && !dead && !plat_stopped() &&
	       plat_ms() - t < 60000)
		net_pump(20);
	if (!ses.up || ses.gone) {
		if (!plat_stopped())
			say("Keine Verbindung zu %s: %s.\n", dn_ntoa(node),
			    reason_text(ses.gone ? ses.reason : 38));
		link_close();
		return -1;
	}
	ses.dap.read = link_read;
	ses.dap.write = link_write;
	ses.dap.log = dap_log;
	ses.dap.verbose = logfile != NULL;
	if (dap_config(&ses.dap, 1)) {
		say("FAL auf %s: %s\n", dn_ntoa(node), ses.dap.error);
		link_close();
		return -1;
	}
	if (ses.dap.syscap & 1UL << 18) {
		ses.outmax = ses.dap.bufsiz && ses.dap.bufsiz < sizeof ses.out ?
		             ses.dap.bufsiz : sizeof ses.out;
	}
	return 0;
}

/* Meldung zum letzten Fehler; danach ist die Verbindung nicht mehr sauber */
static void dap_failed(const char *what)
{
	static const struct { int code; const char *text; } t[] = {
		{ 0040, "Verzeichnis nicht gefunden" }, { 0062, "Datei nicht gefunden" },
		{ 0060, "ist gesperrt" }, { 0125, "keine Berechtigung" },
		{ 0227, "Name für VMS ungültig" }, { 0, NULL }
	};
	const char *text = ses.dap.error;
	int i, mac = ses.dap.status >> 12 & 15;

	if (plat_stopped())
		text = "abgebrochen";
	else if (ses.gone)
		text = reason_text(ses.reason);
	else if (mac >= 4 && mac <= 7)
		for (i = 0; t[i].text; i++)
			if ((ses.dap.status & 0xfff) == t[i].code)
				text = t[i].text;
	if (text == ses.dap.error && ses.dap.status) {
		text = "die VAX meldet einen Fehler";
	}
	if (text != ses.dap.error && ses.dap.status)
		say("%s: %s (DAP %04x)\n", what, text, ses.dap.status);
	else
		say("%s: %s\n", what, text);
	link_close();
}

/* ---- Einstellungen ----------------------------------------------------------- */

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
		if (toupper((unsigned char)*a) != toupper((unsigned char)*b))
			return 0;
	return *a == *b;
}

/* neben dem Programm, damit es aus jedem Verzeichnis laeuft */
static void find_cfg(void)
{
	char dir[500], *p, *q;
	int n;
#ifdef _WIN32
	n = (int)GetModuleFileNameA(NULL, dir, sizeof dir);
#else
	n = (int)readlink("/proc/self/exe", dir, sizeof dir);
#endif
	if (n <= 0 || n >= (int)sizeof dir)
		return;
	dir[n] = 0;
	p = strrchr(dir, '/');
	q = strrchr(dir, '\\');
	if (q > p)
		p = q;
	if (p) {
		p[1] = 0;
		snprintf(cfgname, sizeof cfgname, "%s%s", dir, CFGFILE);
	}
}

static void load_cfg(void)
{
	char line[400], *v;
	FILE *f = fopen(cfgname, "r");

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
		else if (!strcmp(line, "benutzer"))
			snprintf(cfg.user, sizeof cfg.user, "%s", v);
		else if (!strcmp(line, "passwortdatei"))
			snprintf(cfg.secret, sizeof cfg.secret, "%s", v);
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
	FILE *f = fopen(cfgname, "w");
	int i, bad;

	if (f) {
		fprintf(f, "# DNCOPY. Weitere Rechner: rechner NAME BEREICH.KNOTEN\n");
		fprintf(f, "karte %s\nadresse %s\n", cfg.iface, dn_ntoa(cfg.addr));
		if (cfg.user[0])
			fprintf(f, "benutzer %s\n", cfg.user);
		if (cfg.secret[0])
			fprintf(f, "passwortdatei %s\n", cfg.secret);
		for (i = 0; i < cfg.nhosts; i++)
			fprintf(f, "rechner %s %s\n", cfg.hosts[i].name, dn_ntoa(cfg.hosts[i].addr));
		bad = ferror(f);
		if (!fclose(f) && !bad)
			return 0;
	}
	say("%s: %s\n", cfgname, strerror(errno));
	return -1;
}

static int ask(const char *q, char *buf, int max)
{
	say("%s", q);
	if (!fgets(buf, max, stdin))
		return -1;
	buf[strcspn(buf, "\r\n")] = 0;
	return plat_stopped() ? -1 : 0;
}

static int ask_hidden(const char *q, char *buf, int max)
{
	int r;
#ifdef _WIN32
	HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
	DWORD m;
	int con = GetConsoleMode(h, &m);

	if (con)
		SetConsoleMode(h, m & ~(DWORD)ENABLE_ECHO_INPUT);
	r = ask(q, buf, max);
	if (con)
		SetConsoleMode(h, m);
#else
	struct termios t, n;
	int con = tcgetattr(0, &t) == 0;

	if (con) {
		n = t;
		n.c_lflag &= ~(tcflag_t)ECHO;
		tcsetattr(0, TCSAFLUSH, &n);
	}
	r = ask(q, buf, max);
	if (con)
		tcsetattr(0, TCSAFLUSH, &t);
#endif
	say("\n");
	return r;
}

/* letztes Wort der letzten nicht leeren Zeile, wie in SIDTERM */
static int read_secret(void)
{
	char line[200], *w, *last;
	FILE *f = fopen(cfg.secret, "r");

	if (!f) {
		say("%s: %s\n", cfg.secret, strerror(errno));
		return -1;
	}
	while (fgets(line, sizeof line, f)) {
		last = NULL;
		for (w = strtok(line, " \t\r\n"); w; w = strtok(NULL, " \t\r\n"))
			last = w;
		if (last)
			snprintf(password, sizeof password, "%s", last);
	}
	memset(line, 0, sizeof line);
	fclose(f);
	if (!password[0])
		say("In %s steht kein Passwort.\n", cfg.secret);
	return password[0] ? 0 : -1;
}

static int show_cards(void)
{
	static struct plat_if list[PLAT_MAXIF];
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
	unsigned u;
	char c;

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
	char s[80];
	struct host *h = &cfg.hosts[0];

	say("DNCOPY einrichten\n\nNetzwerkkarten:\n");
	if (show_cards() <= 0)
		return -1;
	do {
		if (ask("Nummer der Karte im LAN der VAX: ", s, sizeof s))
			return -1;
	} while (!*s || pick_card(s));
	say("DNCOPY braucht eine eigene DECnet-Adresse, nicht die von SIDTERM.\n");
	do {
		if (ask("Freie Adresse für DNCOPY (BEREICH.KNOTEN): ", s, sizeof s))
			return -1;
	} while (parse_addr(s, &cfg.addr));
	do {
		if (ask("Adresse der VAX (BEREICH.KNOTEN): ", s, sizeof s))
			return -1;
	} while (parse_addr(s, &h->addr) || h->addr == cfg.addr);
	do {
		if (ask("Name der VAX: ", s, sizeof s))
			return -1;
	} while (sscanf(s, "%15s", h->name) != 1);
	cfg.nhosts = 1;
	if (ask("Benutzer auf der VAX (leer = jedes Mal fragen): ", cfg.user, sizeof cfg.user) ||
	    save_cfg())
		return -1;
	say("Gespeichert in %s.\n", cfgname);
	return 0;
}

/* RECHNER::DATEI: Adresse nach node, Zeiger auf DATEI; NULL = Datei hier */
static const char *remote(const char *s, dn_u16 *node)
{
	const char *p = strstr(s, "::");
	char name[40];
	int i;

	if (!p)
		return NULL;
	*node = 0;
	if (p - s < (long)sizeof name) {
		memcpy(name, s, (size_t)(p - s));
		name[p - s] = 0;
		for (i = 0; i < cfg.nhosts; i++)
			if (same_name(name, cfg.hosts[i].name))
				*node = cfg.hosts[i].addr;
		if (!*node)
			parse_addr(name, node);
	}
	if (!*node)
		say("Den Rechner in %s kenne ich nicht. Bekannte stehen in %s,\n"
		    "eine Adresse wie 1.1:: geht auch.\n", s, cfgname);
	return p + 2;
}

/* ---- Verzeichnis der VAX -------------------------------------------------------- */

struct entry { struct entry *next; struct dap_dirent d; };

struct listing { struct entry *head, **tail; int n; };

static int add_entry(void *ud, const struct dap_dirent *d)
{
	struct listing *l = ud;
	struct entry *e = malloc(sizeof *e);

	if (!e)
		return -1;
	e->next = NULL;
	e->d = *d;
	*l->tail = e;
	l->tail = &e->next;
	l->n++;
	return 0;
}

static int get_listing(dn_u16 node, const char *spec, struct listing *l)
{
	l->head = NULL;
	l->tail = &l->head;
	l->n = 0;
	if (link_open(node))
		return -1;
	if (dap_directory(&ses.dap, spec, add_entry, l)) {
		dap_failed(spec);
		return -1;
	}
	return 0;
}

static void free_listing(struct listing *l)
{
	struct entry *e;

	while ((e = l->head) != NULL) {
		l->head = e->next;
		free(e);
	}
}

static int directory(dn_u16 node, const char *spec)
{
	static const char *const rfm[] = { "UDF", "FIX", "VAR", "VFC", "STM", "STMLF", "STMCR" };
	struct listing l;
	struct entry *e;
	const char *dir = "";
	char s[300];
	size_t k = strlen(spec);
	int rc;

	snprintf(s, sizeof s, "%s%s", spec, !k || strchr("]>:", spec[k - 1]) ? "*.*;*" : "");
	rc = get_listing(node, s, &l);

	for (e = l.head; e; e = e->next) {
		if (strcmp(dir, e->d.directory))
			say("\nVerzeichnis %s%s\n\n", e->d.volume, e->d.directory);
		dir = e->d.directory;
		say("%-32s %9ld  %-5s  %s\n", e->d.name, e->d.bytes,
		    e->d.rfm >= 0 && e->d.rfm <= 6 ? rfm[e->d.rfm] : "?", e->d.created);
	}
	if (!rc)
		say("\n%d Datei%s\n", l.n, l.n == 1 ? "" : "en");
	free_listing(&l);
	return rc;
}

/* ---- Fortschritt ------------------------------------------------------------------- */

static struct { unsigned long start, drawn; int shown; } prog;

static void prog_start(void)
{
	prog.start = prog.drawn = plat_ms();
	prog.shown = 0;
}

static void prog_step(long done, long total)
{
	unsigned long t = plat_ms();

	if (t - prog.drawn < 300 || !isatty(1))
		return;
	prog.drawn = t;
	prog.shown = 1;
	if (total > 0)
		say("\r%ld von %ld Byte ", done, total < done ? done : total);
	else
		say("\r%ld Byte ", done);
}

static void prog_clear(void)
{
	if (prog.shown)
		say("\r%-40s\r", "");
	prog.shown = 0;
}

static void prog_done(const char *from, const char *to, long bytes, const char *kind)
{
	unsigned long t = plat_ms() - prog.start;

	prog_clear();
	say("%s -> %s: %ld Byte, %s, %lu,%lu s", from, to, bytes, kind, t / 1000, t % 1000 / 100);
	if (t >= 100 && bytes >= 10240)
		say(", %ld KB/s", (long)((double)bytes / 1.024 / (double)t));
	say("\n");
}

/* ---- VAX -> hier ------------------------------------------------------------------- */

static int is_dir(const char *s)
{
	struct stat st;

	return stat(s, &st) == 0 && S_ISDIR(st.st_mode);
}

/* NAME.TYP;3 -> NAME.TYP, im Verzeichnis dir */
static int local_name(char *out, unsigned max, const char *dir, const char *name)
{
	size_t d = strlen(dir), n = strcspn(name, ";");

	if (n && name[n - 1] == '.')
		n--;                    /* ohne Typ: Windows mag keinen Punkt am Ende */
	if (!n || strcspn(name, "/\\:") < n ||
	    snprintf(out, max, "%s%s%.*s", dir, d && !strchr("/\\:", dir[d - 1]) ? "/" : "",
	             (int)n, name) >= (int)max) {
		say("%s: Name hier nicht brauchbar.\n", name);
		return -1;
	}
	return 0;
}

static int fetch(dn_u16 node, const struct dap_dirent *e, const char *to)
{
	char spec[400], part[700];
	const unsigned char *p;
	struct dap_file f;
	struct stat st;
	long n, bytes = 0, left;
	int r = -1, bad = 0, block;
	FILE *o;

	snprintf(spec, sizeof spec, "%s%s%s", e->volume, e->directory, e->name);
	if (!force && stat(to, &st) == 0) {
		say("%s gibt es hier schon, mit -f wird es ersetzt.\n", to);
		return -1;
	}
	if (link_open(node))
		return -1;
	/* Saetze braucht nur Text; alles andere kommt blockweise und damit
	   Byte fuer Byte. VAR und VFC haben Laengenfelder in den Bloecken. */
	if (mode == 'b')
		block = e->rfm != 2 && e->rfm != 3;
	else
		block = e->rfm == 0 || e->rfm > 3 || (e->rfm == 1 && !(e->rat & 7));
	if (block && e->bytes < 0)
		block = 0;
	prog_start();
	if (dap_open_read(&ses.dap, spec, block, &f)) {
		dap_failed(spec);
		return -1;
	}
	if (mode == 'b')
		f.text = 0;
	else if (mode == 't' && !block)
		f.text = 1;
	snprintf(part, sizeof part, "%s.teil", to);
	o = fopen(part, "wb");
	if (!o) {
		say("%s: %s\n", part, strerror(errno));
		link_close();
		return -1;
	}
	left = block ? e->bytes : 0;
	while ((r = dap_read_record(&ses.dap, &p, &n)) > 0) {
		if (block) {
			if (n > left)
				n = left;
			left -= n;
		} else if (f.text && f.fsz) {
			/* Steuerbytes der VFC-Saetze gehoeren nicht zum Text */
			int k = f.fsz < n ? f.fsz : (int)n;

			p += k;
			n -= k;
		}
		if (n && fwrite(p, 1, (size_t)n, o) != (size_t)n)
			bad = 1;
		bytes += n;
		if (f.text) {
#ifdef _WIN32
			if (fwrite("\r\n", 1, 2, o) != 2)
				bad = 1;
			bytes += 2;
#else
			if (putc('\n', o) == EOF)
				bad = 1;
			bytes++;
#endif
		}
		if (bad)
			break;
		prog_step(bytes, f.size);
	}
	if (fclose(o))
		bad = 1;
	prog_clear();
	if (bad) {
		say("%s: Schreiben misslungen, %s\n", part, strerror(errno));
		link_close();
	} else if (r) {
		dap_failed(spec);
	} else if (left) {
		say("%s: %ld Byte fehlen.\n", spec, left);
		link_close();
		bad = 1;
	} else if (dap_close_file(&ses.dap)) {
		link_close();           /* die Datei ist schon vollstaendig */
	}
	if (bad || r) {
		remove(part);
		return -1;
	}
#ifdef _WIN32
	if (!MoveFileExA(part, to, MOVEFILE_REPLACE_EXISTING)) {
#else
	if (rename(part, to)) {
#endif
		say("%s ließ sich nicht in %s umbenennen.\n", part, to);
		return -1;
	}
	prog_done(spec, to, bytes, f.text ? "Text" : "binär");
	return 0;
}

/* Zahl der Dateien, die misslangen */
static int fetch_all(dn_u16 node, const char *spec, const char *to)
{
	char s[300], name[600];
	struct listing l;
	struct entry *e;
	int failed = 0, dir = is_dir(to);

	/* ohne Versionsangabe nur die neueste, wie COPY */
	snprintf(s, sizeof s, "%s%s", spec, strchr(spec, ';') ? "" : ";0");
	if (get_listing(node, s, &l)) {
		free_listing(&l);
		return 1;
	}
	if (!l.n) {
		say("%s: keine Datei gefunden.\n", spec);
		return 1;
	}
	if (l.n > 1 && !dir) {
		say("%d Dateien passen, also muss %s ein Verzeichnis sein.\n", l.n, to);
		free_listing(&l);
		return 1;
	}
	for (e = l.head; e && !plat_stopped(); e = e->next) {
		if (dir) {
			if (local_name(name, sizeof name, to, e->d.name)) {
				failed++;
				continue;
			}
		} else {
			snprintf(name, sizeof name, "%s", to);
		}
		if (fetch(node, &e->d, name))
			failed++;
	}
	if (l.n > 1)
		say("%d von %d Dateien kopiert.\n", l.n - failed, l.n);
	free_listing(&l);
	return failed;
}

/* ---- hier -> VAX ------------------------------------------------------------------- */

/* Text: keine Steuerzeichen ausser den ueblichen, keine ueberlangen Zeilen */
static int looks_text(const unsigned char *b, long n)
{
	long i, line = 0;

	for (i = 0; i < n; i++) {
		if (b[i] == '\n') {
			line = 0;
			continue;
		}
		if ((b[i] < 32 && !strchr("\a\b\t\f\r\033", b[i])) || b[i] == 0 || b[i] == 127)
			return 0;
		if (++line > DAP_MAXREC)
			return 0;
	}
	return 1;
}

static unsigned char *load(const char *name, long *size)
{
	FILE *f = is_dir(name) ? NULL : fopen(name, "rb");
	unsigned char *b = NULL, *q;
	long n = 0, max = 0, k;

	if (!f) {
		say("%s: %s\n", name, is_dir(name) ? "ist ein Verzeichnis" : strerror(errno));
		return NULL;
	}
	do {
		if (n == max) {
			max = max ? max * 2 : 65536;
			q = realloc(b, (size_t)max);
			if (!q) {
				say("%s: zu wenig Speicher\n", name);
				free(b);
				fclose(f);
				return NULL;
			}
			b = q;
		}
		k = (long)fread(b + n, 1, (size_t)(max - n), f);
		n += k;
	} while (k > 0);
	if (ferror(f)) {
		say("%s: %s\n", name, strerror(errno));
		free(b);
		b = NULL;
	}
	fclose(f);
	*size = n;
	return b;
}

/* Dateiname fuer VMS 5.5: hoechstens ein Punkt, 39 + 39 Zeichen */
static void vms_name(char *out, const char *path)
{
	const char *p, *dot;
	int n = 0;

	for (p = path; *path; path++)
		if (*path == '/' || *path == '\\' || *path == ':')
			p = path + 1;
	dot = strrchr(p, '.');
	for (; *p; p++) {
		if (p == dot) {
			*out++ = '.';
			n = 0;
		} else if (n < 39) {
			*out++ = isalnum((unsigned char)*p) || *p == '$' || *p == '_' || *p == '-' ?
			         (char)toupper((unsigned char)*p) : '_';
			n++;
		}
	}
	if (!dot)
		*out++ = '.';
	*out = 0;
}

static int store(dn_u16 node, const char *from, const char *to)
{
	unsigned char rec[RECSIZE], *b;
	char spec[400], base[90], name[260];
	size_t k = strlen(to);
	long size, i, n;
	int text, r = 0;

	base[0] = 0;
	if (!k || strchr("]>:", to[k - 1]))
		vms_name(base, from);
	if (snprintf(spec, sizeof spec, "%s%s", to, base) > 255) {
		say("%s: Name zu lang\n", to);
		return -1;
	}
	b = load(from, &size);
	if (!b)
		return -1;
	text = mode ? mode == 't' : looks_text(b, size);
	if (link_open(node)) {
		free(b);
		return -1;
	}
	prog_start();
	if (dap_open_write(&ses.dap, spec, text, name, sizeof name)) {
		dap_failed(spec);
		free(b);
		return -1;
	}
	/* meldet FAL unterwegs etwas, ist es ein Fehler: dap_close_write liest ihn */
	for (i = 0; i < size && !r && !ses.head; i += n) {
		if (text) {
			unsigned char *e = memchr(b + i, '\n', (size_t)(size - i));
			long len;

			n = e ? e - (b + i) + 1 : size - i;
			len = e ? n - 1 : n;
			if (len && b[i + len - 1] == '\r')
				len--;
			r = dap_write_record(&ses.dap, b + i, len);
		} else {
			n = size - i < RECSIZE ? size - i : RECSIZE;
			memset(rec, 0, sizeof rec);
			memcpy(rec, b + i, (size_t)n);
			r = dap_write_record(&ses.dap, rec, RECSIZE);
		}
		prog_step(i, size);
	}
	if (!r)
		r = dap_close_write(&ses.dap);
	prog_clear();
	free(b);
	if (r) {
		dap_failed(spec);
		return -1;
	}
	if (i < size) {
		say("%s: vorzeitig beendet\n", spec);
		link_close();
		return -1;
	}
	prog_done(from, name[0] ? name : spec, size, text ? "Text" : "binär");
	return 0;
}

/* ---- Aufruf -------------------------------------------------------------------------- */

static int usage(void)
{
	say("DNCOPY " VERSION " - kopiert Dateien per DECnet\n\n"
	    "  dncopy [Optionen] QUELLE [QUELLE ...] ZIEL\n"
	    "  dncopy [Optionen] -d RECHNER::[VERZEICHNIS]*.*     Verzeichnis zeigen\n"
	    "  dncopy -e                                          einrichten\n\n"
	    "Dateien auf der VAX heißen RECHNER::DATEI, zum Beispiel\n"
	    "  dncopy VAX::MANDEL.BAS .\n"
	    "  dncopy *.BAS VAX::[SMITH.BASIC]\n\n"
	    "  -u NAME     Benutzer auf der VAX\n"
	    "  -w DATEI    Passwort aus dieser Datei, sonst fragt DNCOPY danach\n"
	    "  -t / -b     als Text / binär behandeln, sonst erkennt DNCOPY es selbst\n"
	    "  -f          vorhandene Dateien auf diesem PC ersetzen\n"
	    "  -a B.K      eigene DECnet-Adresse     -i KARTE   Netzwerkkarte\n"
	    "  -k          Karten zeigen             -v DATEI   Protokoll schreiben\n");
	return 2;
}

static int run(int argc, char **argv)
{
	int c, dir = 0, i, nsrc, failed = 0;
	const char *to = NULL, *spec;
	dn_u16 dst = 0, src = 0;

	find_cfg();
	load_cfg();
	while ((c = getopt(argc, argv, "du:w:tbfa:i:kev:h")) != -1) {
		switch (c) {
		case 'd': dir = 1; break;
		case 'u':
			snprintf(cfg.user, sizeof cfg.user, "%s", optarg);
			cfg.secret[0] = 0;      /* gehoert zum anderen Benutzer */
			break;
		case 'w': break;                /* nach -u, siehe unten */
		case 't': case 'b': mode = c; break;
		case 'f': force = 1; break;
		case 'a':
			if (parse_addr(optarg, &cfg.addr)) {
				say("%s ist keine DECnet-Adresse.\n", optarg);
				return 2;
			}
			break;
		case 'i':
			if (pick_card(optarg))
				return 2;
			break;
		case 'k': return show_cards() > 0 ? 0 : 1;
		case 'e': return setup() ? 1 : 0;
		case 'v':
			logfile = fopen(optarg, "w");
			if (!logfile) {
				say("%s: %s\n", optarg, strerror(errno));
				return 2;
			}
			break;
		default: return usage();
		}
		if (c == 'w')
			to = optarg;
	}
	if (to)
		snprintf(cfg.secret, sizeof cfg.secret, "%s", to);
	argc -= optind;
	argv += optind;
	if (argc < (dir ? 1 : 2) || (dir && argc > 1))
		return usage();
	if (!cfg.iface[0] || !cfg.addr) {
		say("DNCOPY ist noch nicht eingerichtet: dncopy -e\n");
		return 2;
	}
	nsrc = dir ? 1 : argc - 1;
	to = dir ? NULL : remote(argv[argc - 1], &dst);
	if (to && !dst)
		return 2;
	for (i = 0; i < nsrc; i++) {
		spec = remote(argv[i], &src);
		if (spec && !src)
			return 2;
		if (dir ? !spec : !spec == !to) {
			say(dir ? "Bitte RECHNER::VERZEICHNIS angeben.\n" :
			    "Genau eine Seite muss auf der VAX liegen (RECHNER::DATEI).\n");
			return 2;
		}
	}
	if (nsrc > 1 && to && *to && !strchr("]>:", to[strlen(to) - 1])) {
		say("Bei mehreren Dateien muss das Ziel ein Verzeichnis sein, etwa VAX::[BASIC].\n");
		return 2;
	}
	if (nsrc > 1 && !to && !is_dir(argv[argc - 1])) {
		say("%s ist kein Verzeichnis.\n", argv[argc - 1]);
		return 2;
	}
	if (!cfg.user[0] && ask("Benutzer auf der VAX: ", cfg.user, sizeof cfg.user))
		return 1;
	if (cfg.secret[0]) {
		if (read_secret())
			return 1;
	} else if (cfg.user[0]) {
		char q[80];

		snprintf(q, sizeof q, "Passwort für %s: ", cfg.user);
		if (ask_hidden(q, password, sizeof password))
			return 1;
	}
	if (net_start())
		return 1;
	for (i = 0; i < nsrc && !plat_stopped() && !dead; i++) {
		dn_u16 node = dst;

		spec = remote(argv[i], &node);
		if (dir)
			failed += directory(node, spec) != 0;
		else if (spec)
			failed += fetch_all(node, spec, argv[argc - 1]);
		else
			failed += store(node, argv[i], to) != 0;
	}
	link_close();
	dn_shutdown();
	eth_close();
	memset(password, 0, sizeof password);
	return failed || i < nsrc || plat_stopped() ? 1 : 0;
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
