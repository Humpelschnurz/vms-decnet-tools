/*
 * dnetd.c - residentes DECnet: haelt die eine DECnet-Adresse dieses Rechners
 * und stellt SIDTERM, DNCOPY und NCP die Verbindungen her.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "net.h"
#include "lat/lat.h"
#include "plat.h"
#include "dnetd.h"

#define MAXADJ     1024
#define RETRY_MS   5000UL               /* Netzwerkkarte erneut oeffnen */
#define SILENCE_MS 60000UL              /* so lange nichts gehoert: Karte neu oeffnen */
#define LINK_MS    2000UL               /* so oft nach dem Kabel sehen */
#define SLEPT_MS   10000UL              /* so lange nicht gelaufen: der Rechner schlief */
#define MAXLOG     500000L              /* beim Start, dann wird dnetd.log zu dnetd.old */
#define MAXQUEUE   (8UL << 20)          /* so viel darf ein Programm liegen lassen */
#define MAXUNACKED 64                   /* Segmente, danach muss es warten */

struct client *clients;
struct adjacent adj[MAXADJ];
int nadj, card_ok, lat_ok;
unsigned long frames_in, frames_out, last_heard;

static unsigned char mymac[6];          /* DECnet */
static unsigned char cardmac[6];        /* LAT */
static unsigned long lat_since, lat_last;
static int running;                     /* dn_init ist gelaufen */
static unsigned long last_tick, last_try, last_poll, last_link, opened;
static int linked;                      /* wie eth_link */
static int told;                        /* Fehler der Karte steht schon im Protokoll */
static int deaf;                        /* Stille steht schon im Protokoll */
static int quiet;
static FILE *logfile;                   /* NULL = Bildschirm */
static volatile int service_stop;

void say(const char *fmt, ...)
{
	char buf[1024], when[32];
	time_t t = time(NULL);
	va_list ap;

	if (quiet)
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (logfile) {
		strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S ", localtime(&t));
		fputs(when, logfile);
		fputs(buf, logfile);
		fflush(logfile);
	} else {
		con_write(buf, (long)strlen(buf));
	}
}

/* ---- Netzwerkkarte ----------------------------------------------------------- */

static void send_type(int type, const unsigned char *from, const dn_u8 *dst,
                      const dn_u8 *payload, unsigned len)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned n = 14 + len;

	if (!card_ok || n > sizeof f)
		return;
	memcpy(f, dst, 6);
	memcpy(f + 6, from, 6);
	f[12] = (unsigned char)(type >> 8);
	f[13] = (unsigned char)type;
	memcpy(f + 14, payload, len);
	while (n < 60)
		f[n++] = 0;
	if (!eth_send(f, n) && type == DN_ETHERTYPE)
		frames_out++;
}

static void send_frame(void *ctx, const dn_u8 *dst, const dn_u8 *payload, unsigned len)
{
	(void)ctx;
	send_type(DN_ETHERTYPE, mymac, dst, payload, len);
}

static void *xalloc(void *ctx, unsigned n) { (void)ctx; return malloc(n); }
static void xfree(void *ctx, void *p) { (void)ctx; free(p); }
static void core_log(void *ctx, int level, const char *msg)
{
	(void)ctx;
	(void)level;
	say("%s\n", msg);
}

static void lat_begin(void);

/* die Sperren bleiben bis zum Ende, auch wenn die Adresse wechselt */
static int lock_addr(dn_u16 addr)
{
	static dn_u16 mine[64];
	static int n;
	char name[32];
	int i;

	for (i = 0; i < n; i++)
		if (mine[i] == addr)
			return 0;
	snprintf(name, sizeof name, "SIDTERM-%s", dn_ntoa(addr));
	if (plat_lock(name))
		return -1;
	if (n < 64)
		mine[n++] = addr;
	return 0;
}

static void card_open(void)
{
	last_try = plat_ms();
	if (!cfg.iface[0] || !cfg.addr)
		return;
	quiet = told;
	if (lock_addr(cfg.addr))
		say("A program on this PC uses %s itself. Please close it.\n", dn_ntoa(cfg.addr));
	else if (!eth_open(cfg.iface, ETH_DECNET | ETH_LAT))
		card_ok = 1;
	quiet = 0;
	told = !card_ok;
	if (!card_ok)
		return;
	opened = plat_ms();
	last_heard = 0;
	if (!deaf)
		say("Line is on, DECnet address %s\n", dn_ntoa(cfg.addr));
	lat_begin();
}

void net_restart(void)
{
	struct dn_env env;

	if (running)
		dn_shutdown();
	if (lat_ok)
		lat_shutdown();
	lat_ok = 0;
	if (card_ok)
		eth_close();
	running = card_ok = told = deaf = nadj = 0;
	linked = -1;
	frames_in = frames_out = 0;
	if (!cfg.addr)
		return;
	dn_node_mac(mymac, cfg.addr);
	memset(&env, 0, sizeof env);
	env.send_frame = send_frame;
	env.alloc = xalloc;
	env.free = xfree;
	env.log = core_log;
	env.loglevel = DN_LOG_INFO;
	dn_init(&env, cfg.addr);
	dn_seed_links((dn_u16)(time(NULL) ^ (plat_ms() << 4)));
	running = 1;
	last_tick = last_poll = plat_ms();
	card_open();
}

struct adjacent *adj_find(dn_u16 addr)
{
	int i;

	for (i = 0; i < nadj; i++)
		if (adj[i].addr == addr)
			return &adj[i];
	return NULL;
}

/* Hellos: Art 0x0b Router, 0x0d Endknoten */
static void hear(const unsigned char *f, unsigned n)
{
	const unsigned char *m = f + 16;
	struct adjacent *a;
	unsigned len, pad, timer;
	dn_u16 addr;

	if (n < 17)
		return;
	len = f[14] | f[15] << 8;
	if (len > n - 16)
		return;
	if (m[0] & 0x80) {
		pad = m[0] & 0x7f;
		if (pad >= len)
			return;
		m += pad;
		len -= pad;
	}
	if (m[0] == 0x0b && len >= 17)
		timer = 15;
	else if (m[0] == 0x0d && len >= 30)
		timer = 28;
	else
		return;
	if (m[4] != 0xaa || m[5] || m[6] != 0x04 || m[7])
		return;
	addr = (dn_u16)(m[8] | m[9] << 8);
	if (!addr || addr == cfg.addr)
		return;
	a = adj_find(addr);
	if (!a) {
		if (nadj == MAXADJ)
			return;
		a = &adj[nadj++];
		a->addr = addr;
	}
	a->type = m[10] & 3;
	a->prio = m[0] == 0x0b ? m[13] : 0;
	a->timer = m[timer] | m[timer + 1] << 8;
	a->seen = plat_ms();
}

static void forget(void)
{
	unsigned long now = plat_ms();
	int i;

	for (i = 0; i < nadj; )
		if (now - adj[i].seen > 3000UL * (adj[i].timer ? adj[i].timer : 15))
			adj[i] = adj[--nadj];
		else
			i++;
}

/* Nach Ruhezustand oder Netzwechsel kann der Zugang zur Karte tot sein, ohne
   dass Npcap einen Fehler meldet: es kommt nur nichts mehr. Setzt der Treiber
   die Karte zurueck, waehrend sie offen ist, etwa nach dem Einschalten, ist
   der Empfang fremder Adressen (promiscuous) wieder aus. Daher neu oeffnen,
   sobald das Kabel Verbindung bekommt. Hellos kommen alle 15 Sekunden, lange
   Stille ist also auch verdaechtig. Verbindungen bleiben. */
static void card_check(unsigned long t)
{
	int slept = t - last_poll > SLEPT_MS, came = 0, now;

	last_poll = t;
	if (cfg.iface[0] && (linked < 0 || t - last_link >= LINK_MS)) {
		last_link = t;
		now = eth_link(cfg.iface);
		if (!now && linked)
			say("The network card has no link (cable, switch).\n");
		came = now == 1 && !linked;
		linked = now;
	}
	if (came)
		say("The network card has a link again%s.\n", card_ok ? ", reopening the line" : "");
	if (!card_ok || (!slept && !came && t - (last_heard ? last_heard : opened) < SILENCE_MS))
		return;
	if (slept)
		say("The computer was asleep, reopening the line.\n");
	else if (!came && !deaf)
		say("Nothing heard for %lu seconds, reopening the line until something is.\n",
		    SILENCE_MS / 1000);
	deaf = !slept && !came;
	eth_close();
	card_ok = 0;
	card_open();
}

static void net_poll(void)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t = plat_ms();
	int n = 0, i;

	if (!running)
		return;
	card_check(t);
	/* hoechstens so viele am Stueck, damit die Programme drankommen */
	for (i = 0; card_ok && i < 200 && (n = eth_recv(f, sizeof f)) > 0; i++) {
		/* Npcap liefert auch, was wir selbst senden; das zaehlt nicht */
		if (memcmp(f + 6, mymac, 6) && memcmp(f + 6, cardmac, 6)) {
			last_heard = t ? t : 1;
			if (deaf) {
				deaf = 0;
				say("The line is working again.\n");
			}
		}
		if (f[13] == (LAT_ETHERTYPE & 0xff)) {
			if (lat_ok && ((f[0] & 1) || !memcmp(f, cardmac, 6)))
				lat_input(f + 6, f, f + 14, (unsigned)n - 14);
			continue;
		}
		if (!memcmp(f + 6, mymac, 6))
			continue;
		hear(f, (unsigned)n);
		if (memcmp(f, mymac, 6) && !(f[0] & 1))
			continue;
		frames_in++;
		dn_input(f + 6, f, f + 14, (unsigned)n - 14);
	}
	if (n < 0) {
		say("The network card has stopped responding.\n");
		eth_close();
		card_ok = 0;
		last_try = t;
	}
	if (!card_ok && t - last_try >= RETRY_MS)
		card_open();
	if (t - last_tick >= 100) {
		dn_tick((unsigned)(t - last_tick));
		last_tick = t;
		forget();
	}
}

/* ---- LAT ------------------------------------------------------------------------ */

static void tell_gone(struct client *c, dn_u16 reason);

static void lat_frame(void *ctx, const unsigned char *dst, const unsigned char *payload,
                      unsigned len)
{
	(void)ctx;
	send_type(LAT_ETHERTYPE, cardmac, dst, payload, len);
}

static struct client *lat_client(int sid)
{
	struct client *c;

	for (c = clients; c && c->lat != sid + 1; c = c->next)
		;
	return c;
}

static void lat_data(void *ctx, int sid, const unsigned char *buf, unsigned len)
{
	struct client *c = lat_client(sid);

	(void)ctx;
	if (c)
		ipc_put(c->ipc, IPC_DATA, buf, len);
}

static void lat_event(void *ctx, int sid, int ev, int reason)
{
	struct client *c = lat_client(sid);

	(void)ctx;
	if (!c)
		return;
	if (ev == LAT_EV_DOWN) {
		tell_gone(c, (dn_u16)reason);
	} else {
		c->up = 1;
		ipc_put(c->ipc, IPC_CONNECTED, NULL, 0);
	}
}

static void lat_log(void *ctx, const char *msg)
{
	(void)ctx;
	say("LAT: %s\n", msg);
}

/* nach dem Oeffnen der Karte; war sie nur kurz weg, geht alles weiter */
static void lat_begin(void)
{
	struct node *own = node_by_addr(cfg.addr);
	unsigned char mac[6];
	struct lat_env env;

	if (eth_mac(cfg.iface, mac)) {
		say("No LAT, the address of the network card cannot be read.\n");
		return;
	}
	if (lat_ok && !memcmp(mac, cardmac, 6))
		return;
	if (lat_ok)
		lat_shutdown();
	memcpy(cardmac, mac, 6);
	memset(&env, 0, sizeof env);
	env.send_frame = lat_frame;
	env.data = lat_data;
	env.event = lat_event;
	env.log = lat_log;
	memcpy(env.mac, mac, 6);
	if (own)
		snprintf(env.node, sizeof env.node, "%s", own->name);
	else
		net_lat_name(env.node, mac);
	strcpy(env.ident, "DNETD");
	lat_init(&env, (unsigned)time(NULL) ^ (unsigned)(plat_ms() << 4));
	lat_ok = 1;
	lat_since = lat_last = plat_ms();
}

/* wer auf einen Dienst wartet, bekommt ihn, sobald er angesagt ist */
static void lat_try(struct client *c)
{
	static unsigned count;
	char port[LAT_NAMELEN + 1];
	int sid;

	if (!c->service[0] || c->lat)
		return;
	if (lat_ok && lat_find_service(c->service)) {
		snprintf(port, sizeof port, "%.10s_%u", c->program, ++count % 10000);
		sid = lat_connect(c->service, port);
		if (sid < 0)
			tell_gone(c, (dn_u16)-sid);
		else
			c->lat = sid + 1;
	} else if (!lat_ok || plat_ms() - lat_since >= NET_LATWAIT) {
		tell_gone(c, LAT_R_NOSVC);
	}
}

static void lat_poll(void)
{
	unsigned long t = plat_ms();

	if (lat_ok && t - lat_last >= 10) {
		lat_tick((unsigned)(t - lat_last));
		lat_last = t;
	}
}

/* ---- Verbindungen der Programme ------------------------------------------------ */

static void tell_gone(struct client *c, dn_u16 reason)
{
	unsigned char m[2];

	m[0] = (unsigned char)reason;
	m[1] = (unsigned char)(reason >> 8);
	c->link = NULL;
	c->lat = 0;
	c->service[0] = 0;
	c->up = 0;
	ipc_put(c->ipc, IPC_GONE, m, 2);
}

static void on_connected(struct dn_link *l, const dn_u8 *data, unsigned len)
{
	struct client *c = dn_get_user(l);

	if (c) {
		c->up = 1;
		ipc_put(c->ipc, IPC_CONNECTED, data, len);
	}
}

static void on_data(struct dn_link *l, const dn_u8 *buf, unsigned len)
{
	struct client *c = dn_get_user(l);

	if (c && len <= IPC_MAXMSG)
		ipc_put(c->ipc, IPC_DATA, buf, len);
}

static void on_disconnect(struct dn_link *l, dn_u16 reason)
{
	struct client *c = dn_get_user(l);

	if (c)
		tell_gone(c, reason);
}

static struct dn_object handler = {
	0, NULL, NULL, on_data, on_disconnect, NULL, on_connected
};

static void drop_link(struct client *c)
{
	struct dn_link *l = c->link;
	int sid = c->lat - 1;

	c->lat = 0;
	c->service[0] = 0;
	if (sid >= 0)
		lat_disconnect(sid);
	if (!l)
		return;
	c->link = NULL;
	c->up = 0;
	dn_set_user(l, NULL);           /* das Ende geht das Programm nichts mehr an */
	dn_disconnect(l, 0, NULL, 0);
}

static void do_connect(struct client *c, const unsigned char *p, unsigned len)
{
	char text[5][40];
	struct dn_connreq req;
	unsigned pos = 3, i, n;

	drop_link(c);
	if (len < 3)
		goto bad;
	for (i = 0; i < 5; i++) {
		if (pos >= len || p[pos] > 39 || pos + 1 + p[pos] > len)
			goto bad;
		n = p[pos++];
		memcpy(text[i], p + pos, n);
		text[i][n] = 0;
		pos += n;
	}
	if (pos >= len || p[pos] > 16 || pos + 1 + p[pos] > len)
		goto bad;
	if (!running || !card_ok) {
		tell_gone(c, 39);
		return;
	}
	memset(&req, 0, sizeof req);
	req.node = (dn_u16)(p[0] | p[1] << 8);
	req.objnum = p[2];
	req.objname = text[0];
	req.srcname = text[1];
	req.user = text[2];
	req.password = text[3];
	req.account = text[4];
	req.data = p + pos + 1;
	req.datalen = p[pos];
	c->taken = c->told_taken = c->told_unacked = 0;
	c->node = req.node;
	if (req.objnum)
		snprintf(c->object, sizeof c->object, "%u", req.objnum);
	else
		snprintf(c->object, sizeof c->object, "%.16s", text[0]);
	c->link = dn_connect(&req, &handler);
	memset(text, 0, sizeof text);
	if (c->link)
		dn_set_user(c->link, c);
	else
		tell_gone(c, DN_R_RESOURCES);
	return;
bad:
	tell_gone(c, 5);
}

static void do_lat(struct client *c, const unsigned char *p, unsigned len)
{
	drop_link(c);
	c->up = 0;
	c->taken = c->told_taken = c->told_unacked = 0;
	if (!len || len > LAT_NAMELEN) {
		tell_gone(c, LAT_R_NOSVC);
		return;
	}
	memcpy(c->service, p, len);
	c->service[len] = 0;
	lat_try(c);
}

static void do_node(struct client *c, const char *s)
{
	unsigned char m[3] = { 0, 0, 0 };
	struct node *n = node_by_name(s);
	dn_u16 a = 0;

	if (n)
		a = n->addr;
	else
		parse_addr(s, &a);
	m[0] = (unsigned char)a;
	m[1] = (unsigned char)(a >> 8);
	m[2] = a && adj_find(a);
	ipc_put(c->ipc, IPC_NODEINFO, m, 3);
}

/* 0 = weiter, <0 = Programm weg */
static int serve(struct client *c)
{
	unsigned char *p, m[8];
	unsigned long unacked = 0;
	unsigned len;
	int type, r;
	char *s;

	ipc_flush(c->ipc);
	/* wer schneller sendet als das Netz, wartet hier */
	while (!(c->link && dn_pending(c->link) >= MAXUNACKED) &&
	       (r = ipc_get(c->ipc, &type, &p, &len)) != 0) {
		if (r < 0)
			return -1;
		if (!c->hello) {
			if (type != IPC_HELLO || len < 6 || memcmp(p, IPC_MAGIC, 6))
				return -1;
			c->hello = 1;
			len -= 6;
			snprintf(c->program, sizeof c->program, "%.*s", (int)(len > 16 ? 16 : len), p + 6);
			m[0] = (unsigned char)cfg.addr;
			m[1] = (unsigned char)(cfg.addr >> 8);
			m[2] = running && card_ok;
			m[3] = m[2] && lat_ok;
			ipc_put(c->ipc, IPC_WELCOME, m, 4);
			continue;
		}
		switch (type) {
		case IPC_CONNECT:
			do_connect(c, p, len);
			memset(p, 0, len);      /* Passwort */
			break;
		case IPC_SEND:
			c->taken++;
			if (c->link)
				dn_send(c->link, p, len);
			/* net_send schickt nie mehr, als in den Puffer passt */
			else if (c->lat && lat_write(c->lat - 1, p, len) != (int)len)
				return -1;
			break;
		case IPC_LAT:
			do_lat(c, p, len);
			break;
		case IPC_DISCONNECT:
			if (c->link || c->service[0]) {
				drop_link(c);
				tell_gone(c, 0);
			}
			break;
		case IPC_NODE:
		case IPC_COMMAND:
		case IPC_NODES:
			s = malloc(len + 1);
			if (!s)
				return -1;
			memcpy(s, p, len);
			s[len] = 0;
			if (type == IPC_NODE)
				do_node(c, s);
			else if (type == IPC_COMMAND)
				command(c, s);
			else
				take_nodes(c, s);
			free(s);
			break;
		}
	}
	lat_try(c);
	if (c->link || c->lat) {
		unacked = c->link ? dn_pending(c->link) : LAT_TXBUF - lat_room(c->lat - 1);
		if (c->taken != c->told_taken || unacked != c->told_unacked) {
			int i;

			for (i = 0; i < 4; i++) {
				m[i] = (unsigned char)(c->taken >> 8 * i);
				m[4 + i] = (unsigned char)(unacked >> 8 * i);
			}
			ipc_put(c->ipc, IPC_PENDING, m, 8);
			c->told_taken = c->taken;
			c->told_unacked = unacked;
		}
	}
	return ipc_queued(c->ipc) > MAXQUEUE ? -1 : 0;
}

static void serve_all(void)
{
	struct client *c, **pp;
	struct ipc *i;

	while ((i = ipc_accept()) != NULL) {
		c = calloc(1, sizeof *c);
		if (!c) {
			ipc_close(i);
			break;
		}
		c->ipc = i;
		c->next = clients;
		clients = c;
	}
	for (pp = &clients; (c = *pp) != NULL; ) {
		if (!serve(c)) {
			pp = &c->next;
			continue;
		}
		*pp = c->next;
		drop_link(c);
		ipc_close(c->ipc);
		free(c);
	}
}

static int daemon_run(void)
{
	if (load_cfg()) {
		say("%s: %s\n", cfgname, strerror(errno));
		return 1;
	}
	if (ipc_listen())
		return 1;
	say("DNETD " VERSION " running, settings in %s\n", cfgname);
	net_restart();
	if (!cfg.addr || !cfg.iface[0])
		say("Not configured yet. In NCP: SHOW KNOWN LINES, SET LINE number,\n"
		    "SET EXECUTOR ADDRESS area.node\n");
	while (!plat_stopped() && !service_stop) {
		plat_wait(card_ok ? 100 : 500);
		net_poll();
		lat_poll();
		serve_all();
	}
	if (running)
		dn_shutdown();
	if (lat_ok)
		lat_shutdown();
	eth_close();
	say("DNETD stopped\n");
	return 0;
}

/* ---- Dienst einrichten ------------------------------------------------------------ */

#ifdef _WIN32
#define SVCNAME "DNETD"

static SERVICE_STATUS_HANDLE status_handle;

static void set_status(DWORD state, DWORD rc)
{
	SERVICE_STATUS s;

	memset(&s, 0, sizeof s);
	s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
	s.dwCurrentState = state;
	s.dwControlsAccepted = state == SERVICE_RUNNING ?
	                       SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
	s.dwWin32ExitCode = rc;
	SetServiceStatus(status_handle, &s);
}

static DWORD WINAPI on_control(DWORD code, DWORD type, void *data, void *ctx)
{
	(void)type; (void)data; (void)ctx;
	if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN)
		service_stop = 1;
	return code == SERVICE_CONTROL_INTERROGATE || service_stop ? NO_ERROR :
	       ERROR_CALL_NOT_IMPLEMENTED;
}

static void WINAPI service_main(DWORD argc, char **argv)
{
	int rc;

	(void)argc; (void)argv;
	status_handle = RegisterServiceCtrlHandlerExA(SVCNAME, on_control, NULL);
	set_status(SERVICE_RUNNING, 0);
	rc = daemon_run();
	set_status(SERVICE_STOPPED, rc ? ERROR_SERVICE_SPECIFIC_ERROR : 0);
}

static void data_dir(char *out, int size)
{
	const char *p = getenv("ProgramData");

	snprintf(out, (size_t)size, "%s\\DNETD", p && *p ? p : "C:\\ProgramData");
}

static int win_error(const char *what)
{
	DWORD e = GetLastError();

	if (e == ERROR_ACCESS_DENIED)
		say("%s: Access denied. Please use a command prompt opened as administrator.\n", what);
	else
		say("%s: Windows error %lu\n", what, e);
	return 1;
}

static void stop_service(SC_HANDLE h)
{
	SERVICE_STATUS s;
	int i;

	ControlService(h, SERVICE_CONTROL_STOP, &s);
	for (i = 0; i < 50 && QueryServiceStatus(h, &s) && s.dwCurrentState != SERVICE_STOPPED; i++)
		Sleep(100);
	Sleep(300);                     /* bis die Datei frei ist */
}

/* Der Dienst laeuft mit vollen Rechten. Das Programm kommt deshalb in einen
   Ordner, in den nur Administratoren schreiben. */
static int service_install(int remove)
{
	const char *pf = getenv("ProgramFiles");
	char self[MAX_PATH], dir[300], exe[400], cmd[420];
	SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_ALL_ACCESS), h;
	struct ipc *c;
	int i, rc = 1;

	if (!m)
		return win_error("Service");
	h = OpenServiceA(m, SVCNAME, SERVICE_ALL_ACCESS);
	if (h)
		stop_service(h);
	if (remove) {
		if (!h || !DeleteService(h))
			rc = win_error("Removing the service");
		else {
			say("The DNETD service has been removed.\n");
			rc = 0;
		}
		goto done;
	}
	snprintf(dir, sizeof dir, "%s\\DNETD", pf && *pf ? pf : "C:\\Program Files");
	snprintf(exe, sizeof exe, "%s\\dnetd.exe", dir);
	snprintf(cmd, sizeof cmd, "\"%s\" -service", exe);
	CreateDirectoryA(dir, NULL);
	GetModuleFileNameA(NULL, self, sizeof self);
	if (_stricmp(self, exe) && !CopyFileA(self, exe, FALSE)) {
		win_error(exe);
		goto done;
	}
	if (h)
		ChangeServiceConfigA(h, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, cmd,
		                     NULL, NULL, NULL, NULL, NULL, NULL);
	else
		h = CreateServiceA(m, SVCNAME, "DNETD (DECnet)", SERVICE_ALL_ACCESS,
		                   SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
		                   cmd, NULL, NULL, NULL, NULL, NULL);
	if (!h) {
		win_error("Creating the service");
		goto done;
	}
	/* braucht der erste Start lange (Virenscanner), meldet Windows schon einen
	   Fehler, obwohl der Dienst noch kommt */
	if (!StartServiceA(h, 0, NULL) && GetLastError() != ERROR_SERVICE_REQUEST_TIMEOUT) {
		win_error("Starting the service");
		goto done;
	}
	for (i = 0; !(c = ipc_connect()); i++) {
		if (i == 100) {
			say("The service does not start. See the log, ProgramData\\DNETD\\dnetd.log.\n");
			goto done;
		}
		Sleep(100);
	}
	ipc_close(c);
	say("The DNETD service is running and will start with Windows.\n");
	rc = 0;
done:
	if (h)
		CloseServiceHandle(h);
	CloseServiceHandle(m);
	return rc;
}

static void find_files(int service)
{
	char dir[300], name[400], old[400];

	data_dir(dir, sizeof dir);
	CreateDirectoryA(dir, NULL);
	if (!cfgname[0])
		snprintf(cfgname, sizeof cfgname, "%s\\dnetd.cfg", dir);
	if (service) {
		snprintf(name, sizeof name, "%s\\dnetd.log", dir);
		snprintf(old, sizeof old, "%s\\dnetd.old", dir);
		logfile = fopen(name, "a");
		if (logfile && !fseek(logfile, 0, SEEK_END) && ftell(logfile) > MAXLOG) {
			fclose(logfile);
			MoveFileExA(name, old, MOVEFILE_REPLACE_EXISTING);
			logfile = fopen(name, "a");
		}
	}
}

static int run_service(void)
{
	SERVICE_TABLE_ENTRYA t[] = { { SVCNAME, service_main }, { NULL, NULL } };

	return StartServiceCtrlDispatcherA(t) ? 0 : 1;
}
#else
#define UNIT "/etc/systemd/system/dnetd.service"
#define PROG "/usr/local/sbin/dnetd"

static int run_service(void)
{
	return daemon_run();
}

static void find_files(int service)
{
	(void)service;
	if (!cfgname[0])
		snprintf(cfgname, sizeof cfgname, "/etc/dnetd.cfg");
}

static int copy_self(void)
{
	char buf[8192];
	FILE *in = fopen("/proc/self/exe", "rb"), *out;
	size_t n;
	int bad;

	if (!in)
		return -1;
	unlink(PROG);                   /* es kann noch laufen */
	out = fopen(PROG, "wb");
	if (!out) {
		fclose(in);
		return -1;
	}
	while ((n = fread(buf, 1, sizeof buf, in)) > 0)
		fwrite(buf, 1, n, out);
	bad = ferror(in) || ferror(out);
	fclose(in);
	return fclose(out) || bad || chmod(PROG, 0755) ? -1 : 0;
}

static int service_install(int remove)
{
	char self[500];
	ssize_t k;
	FILE *f;

	if (geteuid()) {
		say("This needs sudo.\n");
		return 1;
	}
	if (access("/run/systemd/system", F_OK)) {
		say("systemd is not running here. Please start dnetd at boot yourself.\n");
		return 1;
	}
	if (remove) {
		if (system("systemctl disable --now dnetd"))
			return 1;
		unlink(UNIT);
		unlink(PROG);
		say("The dnetd service has been removed.\n");
		return system("systemctl daemon-reload") != 0;
	}
	k = readlink("/proc/self/exe", self, sizeof self - 1);
	self[k > 0 ? k : 0] = 0;
	if (strcmp(self, PROG) && copy_self()) {
		say("%s: %s\n", PROG, strerror(errno));
		return 1;
	}
	f = fopen(UNIT, "w");
	if (!f) {
		say("%s: %s\n", UNIT, strerror(errno));
		return 1;
	}
	fputs("[Unit]\nDescription=DECnet Phase IV\nAfter=network.target\n\n"
	      "[Service]\nExecStart=" PROG " -service\nRestart=on-failure\n\n"
	      "[Install]\nWantedBy=multi-user.target\n", f);
	fclose(f);
	if (system("systemctl daemon-reload && systemctl enable dnetd && systemctl restart dnetd"))
		return 1;
	say("The dnetd service is running and will start at boot.\n");
	return 0;
}
#endif

int main(int argc, char **argv)
{
	int i, service = 0;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-service")) {
			service = 1;
		} else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
			snprintf(cfgname, sizeof cfgname, "%s", argv[++i]);
		} else {
			con_init();
			if (!strcmp(argv[i], "-install") || !strcmp(argv[i], "-remove"))
				return service_install(argv[i][1] == 'r');
			say("DNETD " VERSION ", resident DECnet\n\n"
			    "  dnetd -install    install and start as a service (administrator, sudo)\n"
			    "  dnetd -remove     remove the service\n"
			    "  dnetd             try it in this window, stop with Ctrl-C\n"
			    "  dnetd -c FILE     use another settings file\n\n"
			    "DNETD is configured with NCP.\n");
			return 2;
		}
	}
#ifdef _WIN32
	/* ein Dienst darf auf das Abmelden des Benutzers nicht hoeren */
	if (!service)
#endif
		con_init();
	find_files(service);
	return service ? run_service() : daemon_run();
}
