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
static unsigned long svc_sent, svc_taken, svc_unacked;
static int info_come, info_heard, done_come, done_rc;
static dn_u16 info_addr;
static void (*svc_line)(const char *s);

/* fuer dn_link reicht ein Wert ungleich NULL, der Inhalt ist nsp.c bekannt */
#define SVC_LINK ((struct dn_link *)(void *)&svc)

/* ---- eigene Netzwerkkarte -------------------------------------------------- */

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
	if (n > net_maxframe)
		net_maxframe = n;
	if (net_frame)
		net_frame(1, f, n);
	if (eth_send(f, n) && net_note)
		net_note("Senden misslungen");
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
		dn_input(f + 6, f, f + 14, (unsigned)n - 14);
	}
	if (n < 0)
		net_dead = 1;
	t = plat_ms();
	if (t - last_tick >= 100) {
		dn_tick((unsigned)(t - last_tick));
		last_tick = t;
	}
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
		say("DNETD läuft, ist aber nicht bereit. Näheres zeigt: ncp SHOW EXECUTOR\n");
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
		say("Die Adresse %s ist auf diesem PC schon in Gebrauch. Zwei Programme mit\n"
		    "derselben Adresse würden sich gegenseitig trennen. Bitte mit -a eine andere\n"
		    "freie Adresse nehmen oder den Dienst DNETD einrichten.\n", dn_ntoa(addr));
		return -1;
	}
	if (eth_open(iface))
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
	dn_shutdown();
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

int net_send(struct dn_link *l, const dn_u8 *buf, unsigned len)
{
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

	if (!svc)
		return dn_disconnect(l, reason, NULL, 0);
	m[0] = (unsigned char)reason;
	m[1] = (unsigned char)(reason >> 8);
	ipc_put(svc, IPC_DISCONNECT, m, 2);
	return 0;
}

unsigned net_pending(struct dn_link *l)
{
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
