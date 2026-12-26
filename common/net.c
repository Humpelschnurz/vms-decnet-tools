/*
 * net.c - DECnet ueber DNETD oder die eigene Netzwerkkarte, siehe net.h.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ipc.h"
#include "lat/lat.h"
#include "net.h"
#include "plat.h"

int net_dead;
unsigned net_maxframe;
void (*net_note)(const char *msg);
void (*net_frame)(int out, const unsigned char *frame, unsigned len);

static unsigned char mymac[6];
static unsigned long last_tick;

/* Verbindung zu DNETD und der eine Link darin */
static struct ipc *svc;
static dn_u16 svc_addr;
static struct dn_object *svc_handler;   /* NULL = kein Link */
static int svc_lat;                     /* DNETD kann LAT */
static unsigned long svc_sent, svc_taken, svc_unacked;
static int info_come, info_heard, done_come, done_rc;
static dn_u16 info_addr;
static void (*svc_line)(const char *s);

/* fuer dn_link reicht ein Wert ungleich NULL, der Inhalt ist nsp.c bekannt */
#define SVC_LINK ((struct dn_link *)(void *)&svc)

/* LAT ueber die eigene Karte */
static int lat_on, lat_sid = -1;
static char lat_want[LAT_NAMELEN + 1];  /* wartet auf die Ansage dieses Dienstes */
static unsigned long lat_since;
static struct dn_object *lat_handler;
#define LAT_LINK ((struct dn_link *)(void *)&lat_sid)

/* ---- eigene Netzwerkkarte -------------------------------------------------- */

static void send_type(int type, const dn_u8 *dst, const dn_u8 *payload, unsigned len)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned n = 14 + len;

	if (n > sizeof f)
		return;
	memcpy(f, dst, 6);
	memcpy(f + 6, mymac, 6);
	f[12] = (unsigned char)(type >> 8);
	f[13] = (unsigned char)type;
	memcpy(f + 14, payload, len);
	while (n < 60)
		f[n++] = 0;
	if (n > net_maxframe)
		net_maxframe = n;
	if (net_frame)
		net_frame(1, f, n);
	if (eth_send(f, n) && net_note)
		net_note("sending failed");
}

static void send_frame(void *ctx, const dn_u8 *dst, const dn_u8 *payload, unsigned len)
{
	(void)ctx;
	send_type(DN_ETHERTYPE, dst, payload, len);
}

static void *xalloc(void *ctx, unsigned n) { (void)ctx; return malloc(n); }
static void xfree(void *ctx, void *p) { (void)ctx; free(p); }

static void core_log(void *ctx, int level, const char *msg)
{
	(void)ctx;
	(void)level;
	if (net_note)
		net_note(msg);
}

static void lat_poll(unsigned long now);

static void card_pump(void)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t;
	int n;

	while ((n = eth_recv(f, sizeof f)) > 0) {
		if (!memcmp(f + 6, mymac, 6) || (memcmp(f, mymac, 6) && !(f[0] & 1)))
			continue;
		if ((unsigned)n > net_maxframe)
			net_maxframe = (unsigned)n;
		if (net_frame)
			net_frame(0, f, (unsigned)n);
		if (lat_on)
			lat_input(f + 6, f, f + 14, (unsigned)n - 14);
		else
			dn_input(f + 6, f, f + 14, (unsigned)n - 14);
	}
	if (n < 0)
		net_dead = 1;
	t = plat_ms();
	if (lat_on) {
		lat_poll(t);
	} else if (t - last_tick >= 100) {
		dn_tick((unsigned)(t - last_tick));
		last_tick = t;
	}
}

/* ---- LAT ohne DNETD ---------------------------------------------------------- */

static void lat_frame(void *ctx, const dn_u8 *dst, const dn_u8 *payload, unsigned len)
{
	(void)ctx;
	send_type(LAT_ETHERTYPE, dst, payload, len);
}

static void lat_gone(int reason)
{
	struct dn_object *h = lat_handler;

	lat_handler = NULL;
	lat_sid = -1;
	lat_want[0] = 0;
	if (h)
		h->disconnect(LAT_LINK, (dn_u16)reason);
}

static void lat_data(void *ctx, int sid, const unsigned char *buf, unsigned len)
{
	(void)ctx;
	if (sid == lat_sid && lat_handler)
		lat_handler->data(LAT_LINK, buf, len);
}

static void lat_event(void *ctx, int sid, int ev, int reason)
{
	(void)ctx;
	if (sid != lat_sid)
		return;
	if (ev == LAT_EV_DOWN)
		lat_gone(reason);
	else if (lat_handler)
		lat_handler->connected(LAT_LINK, NULL, 0);
}

static void lat_log(void *ctx, const char *msg)
{
	(void)ctx;
	if (net_note)
		net_note(msg);
}

/* verbinden, sobald der Dienst bekannt ist */
static void lat_try(unsigned long now)
{
	int sid;

	if (!lat_want[0])
		return;
	if (lat_find_service(lat_want)) {
		sid = lat_connect(lat_want, "SIDTERM");
		lat_want[0] = 0;
		lat_sid = sid;
		if (sid < 0)
			lat_gone(-sid);
	} else if (now - lat_since >= NET_LATWAIT) {
		lat_gone(LAT_R_NOSVC);
	}
}

static void lat_poll(unsigned long now)
{
	if (now - last_tick >= 10) {
		lat_tick((unsigned)(now - last_tick));
		last_tick = now;
	}
	lat_try(now);
}

/* wie ein DECserver ohne eigenen Namen */
void net_lat_name(char *buf, const unsigned char *mac)
{
	snprintf(buf, LAT_NAMELEN + 1, "LAT_%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2],
	         mac[3], mac[4], mac[5]);
}

int net_lat_line(int i, char *buf, unsigned size)
{
	const struct lat_service *v = lat_service(i);

	if (!v)
		return 0;
	snprintf(buf, size, "%-16s  %-16s  %3d  %s", v->name, v->node, v->rating, v->ident);
	/* die Texte kommen aus dem Netz: keine Steuerzeichen ans Terminal */
	for (; *buf; buf++)
		if ((unsigned char)*buf < ' ' || (unsigned char)*buf > '~')
			*buf = '.';
	return 1;
}

/* ---- DNETD ------------------------------------------------------------------ */

static void svc_gone(dn_u16 reason)
{
	struct dn_object *h = svc_handler;

	svc_handler = NULL;
	if (h)
		h->disconnect(SVC_LINK, reason);
}

static void svc_pump(void)
{
	unsigned char *p;
	unsigned len;
	int type, r;

	while ((r = ipc_get(svc, &type, &p, &len)) > 0) {
		switch (type) {
		case IPC_WELCOME:
			if (len >= 3 && p[2])
				svc_addr = (dn_u16)(p[0] | p[1] << 8);
			svc_lat = len >= 4 && p[3];
			info_come = 1;
			break;
		case IPC_CONNECTED:
			if (svc_handler)
				svc_handler->connected(SVC_LINK, p, len);
			break;
		case IPC_DATA:
			if (svc_handler)
				svc_handler->data(SVC_LINK, p, len);
			break;
		case IPC_GONE:
			if (len >= 2)
				svc_gone((dn_u16)(p[0] | p[1] << 8));
			break;
		case IPC_PENDING:
			if (len >= 8) {
				svc_taken = p[0] | p[1] << 8 | p[2] << 16 | (unsigned long)p[3] << 24;
				svc_unacked = p[4] | p[5] << 8 | p[6] << 16 | (unsigned long)p[7] << 24;
			}
			break;
		case IPC_NODEINFO:
			if (len >= 3) {
				info_addr = (dn_u16)(p[0] | p[1] << 8);
				info_heard = p[2];
				info_come = 1;
			}
			break;
		case IPC_TEXT:
			if (svc_line) {
				char s[256];

				snprintf(s, sizeof s, "%.*s", (int)len, (char *)p);
				svc_line(s);
			}
			break;
		case IPC_DONE:
			done_rc = len ? p[0] : 1;
			done_come = 1;
			break;
		}
	}
	if (r < 0) {
		net_dead = 1;
		svc_gone(DN_R_NOLINK);
	}
}

/* wartet, bis *flag gesetzt ist */
static int svc_wait(int *flag, unsigned long limit)
{
	unsigned long t = plat_ms();

	while (!*flag && !net_dead && !plat_stopped() && plat_ms() - t < limit)
		net_pump(50);
	return *flag ? 0 : -1;
}

int net_service(const char *program)
{
	char hello[40];

	svc = ipc_connect();
	if (!svc)
		return 0;
	snprintf(hello, sizeof hello, "%s%s", IPC_MAGIC, program);
	ipc_put(svc, IPC_HELLO, hello, (unsigned)strlen(hello));
	info_come = 0;
	/* NCP soll DNETD auch einrichten koennen */
	if (!svc_wait(&info_come, 3000) && (svc_addr || !strcmp(program, "NCP")))
		return 1;
	if (info_come)
		say("DNETD is running but not ready. For details: ncp SHOW EXECUTOR\n");
	ipc_close(svc);
	svc = NULL;
	net_dead = 0;
	return 0;
}

int net_node(const char *name, dn_u16 *addr, int *heard)
{
	if (!svc)
		return -1;
	info_come = 0;
	ipc_put(svc, IPC_NODE, name, (unsigned)strlen(name));
	if (svc_wait(&info_come, 3000) || !info_addr)
		return -1;
	*addr = info_addr;
	if (heard)
		*heard = info_heard;
	return 0;
}

int net_admin(int type, const char *text, unsigned len, void (*line)(const char *s))
{
	int r;

	if (!svc)
		return -1;
	done_come = 0;
	svc_line = line;
	ipc_put(svc, type, text, len);
	r = svc_wait(&done_come, 30000);
	svc_line = NULL;
	return r ? -1 : done_rc;
}

/* ---- gemeinsam ---------------------------------------------------------------- */

int net_start(const char *iface, dn_u16 addr)
{
	struct dn_env env;
	char name[32];

	if (svc)
		return 0;
	snprintf(name, sizeof name, "SIDTERM-%s", dn_ntoa(addr));
	if (plat_lock(name)) {
		say("Address %s is already in use on this PC. Two programs with the same address\n"
		    "would break each other's connections. Please use -a with another free\n"
		    "address, or set up the DNETD service.\n", dn_ntoa(addr));
		return -1;
	}
	if (eth_open(iface, ETH_DECNET))
		return -1;
	dn_node_mac(mymac, addr);
	memset(&env, 0, sizeof env);
	env.send_frame = send_frame;
	env.alloc = xalloc;
	env.free = xfree;
	env.log = core_log;
	env.loglevel = net_note ? DN_LOG_DEBUG : DN_LOG_ERR;
	svc_addr = addr;
	dn_init(&env, addr);
	dn_seed_links((dn_u16)(time(NULL) ^ (plat_ms() << 4)));
	last_tick = plat_ms();
	dn_tick(0);
	return 0;
}

int net_lat_start(const char *iface)
{
	struct lat_env env;

	if (svc) {
		if (svc_lat)
			return 0;
		say("This DNETD does not offer LAT, that needs DNETD 0.4 or later. Please install the\n"
		    "new one (dnetd -install), or name the network card: sidterm -i CARD /LAT ...\n");
		return -1;
	}
	if (eth_mac(iface, mymac)) {
		say("The address of the network card cannot be read.\n");
		return -1;
	}
	if (eth_open(iface, ETH_LAT))
		return -1;
	memset(&env, 0, sizeof env);
	env.send_frame = lat_frame;
	env.data = lat_data;
	env.event = lat_event;
	env.log = lat_log;
	env.verbose = net_note ? 2 : 0;
	memcpy(env.mac, mymac, 6);
	net_lat_name(env.node, mymac);
	strcpy(env.ident, "SIDTERM");
	lat_init(&env, (unsigned)time(NULL) ^ (unsigned)(plat_ms() << 4));
	lat_on = 1;
	lat_since = last_tick = plat_ms();
	return 0;
}

void net_pump(int ms)
{
	if (ms)
		plat_wait(ms);
	if (svc) {
		ipc_flush(svc);
		svc_pump();
	} else {
		card_pump();
	}
}

void net_stop(void)
{
	if (svc) {
		ipc_close(svc);
		svc = NULL;
		return;
	}
	if (lat_on)
		lat_shutdown();
	else
		dn_shutdown();
	lat_on = 0;
	eth_close();
}

dn_u16 net_addr(void)
{
	return svc_addr;
}

struct dn_link *net_connect(const struct dn_connreq *req, struct dn_object *handler)
{
	const char *text[5];
	unsigned char m[400];
	unsigned n = 0, i, k;

	if (!svc)
		return dn_connect(req, handler);
	if (net_dead)
		return NULL;
	m[n++] = (unsigned char)req->node;
	m[n++] = (unsigned char)(req->node >> 8);
	m[n++] = req->objnum;
	text[0] = req->objname;
	text[1] = req->srcname;
	text[2] = req->user;
	text[3] = req->password;
	text[4] = req->account;
	for (i = 0; i < 5; i++) {
		k = text[i] ? (unsigned)strlen(text[i]) : 0;
		if (k > 39)
			k = 39;
		m[n++] = (unsigned char)k;
		if (k)
			memcpy(m + n, text[i], k);
		n += k;
	}
	k = req->datalen > 16 ? 16 : req->datalen;
	m[n++] = (unsigned char)k;
	if (k)
		memcpy(m + n, req->data, k);
	n += k;
	svc_sent = svc_taken = svc_unacked = 0;
	svc_handler = handler;
	ipc_put(svc, IPC_CONNECT, m, n);
	memset(m, 0, sizeof m);
	return SVC_LINK;
}

struct dn_link *net_lat_connect(const char *service, struct dn_object *handler)
{
	if (net_dead)
		return NULL;
	if (svc) {
		svc_sent = svc_taken = svc_unacked = 0;
		svc_handler = handler;
		ipc_put(svc, IPC_LAT, service, (unsigned)strlen(service));
		return SVC_LINK;
	}
	snprintf(lat_want, sizeof lat_want, "%s", service);
	lat_handler = handler;
	return LAT_LINK;
}

int net_send(struct dn_link *l, const dn_u8 *buf, unsigned len)
{
	if (lat_on)
		return lat_write(lat_sid, buf, len) == (int)len ? 0 : -1;
	if (!svc)
		return dn_send(l, buf, len);
	if (!svc_handler || net_dead || len > IPC_MAXMSG)
		return -1;
	ipc_put(svc, IPC_SEND, buf, len);
	svc_sent++;
	return 0;
}

int net_disconnect(struct dn_link *l, dn_u16 reason)
{
	unsigned char m[2];

	if (lat_on) {
		if (lat_sid >= 0)
			lat_disconnect(lat_sid);
		else
			lat_gone(LAT_R_USER);
		return 0;
	}
	if (!svc)
		return dn_disconnect(l, reason, NULL, 0);
	m[0] = (unsigned char)reason;
	m[1] = (unsigned char)(reason >> 8);
	ipc_put(svc, IPC_DISCONNECT, m, 2);
	return 0;
}

unsigned net_pending(struct dn_link *l)
{
	if (lat_on)
		return LAT_TXBUF - lat_room(lat_sid);
	return svc ? (unsigned)(svc_sent - svc_taken + svc_unacked) : dn_pending(l);
}

/* ---- Namen und Adressen ---------------------------------------------------------- */

int parse_addr(const char *s, dn_u16 *out)
{
	unsigned a, n;
	char c;

	if (sscanf(s, "%u.%u%c", &a, &n, &c) != 2 || a < 1 || a > 63 || n < 1 || n > 1023)
		return -1;
	*out = (dn_u16)(a << 10 | n);
	return 0;
}

int same_name(const char *a, const char *b)
{
	for (; *a && *b; a++, b++)
		if ((*a >= 'a' && *a <= 'z' ? *a - 32 : *a) != (*b >= 'a' && *b <= 'z' ? *b - 32 : *b))
			return 0;
	return *a == *b;
}
