/*
 * latsim.c - LAT-Rechner fuer die Tests: bietet einen Dienst an und schickt
 * Getipptes zurueck. "ton" spielt einen Ton, "wer" fragt nach dem Terminal,
 * "halt" sendet XOFF und zwei Sekunden spaeter XON, "ende" meldet ab.
 *
 * latsim KARTE DIENST [VERLUST]     jeder VERLUST-te Rahmen geht verloren
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lat/lat.h"
#include "plat.h"

static unsigned char mac[6];
static int lossy;
static unsigned long count;

#define MAX (LAT_MAXCIRC * LAT_MAXSESS)
static struct {
	char ahead[78];                 /* Eingabepuffer wie bei VMS */
	unsigned na;
	unsigned long read;
	char line[64];
	unsigned n, len, pos;
	char out[70000];
	unsigned long xon;
	int bye;
} s[MAX];

void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	fflush(stdout);
}

static int lose(void)
{
	return lossy && ++count % (unsigned long)lossy == 0;
}

static void send_frame(void *ctx, const unsigned char *dst, const unsigned char *p, unsigned len)
{
	unsigned char f[ETH_MAXFRAME] = { 0 };

	(void)ctx;
	memcpy(f, dst, 6);
	memcpy(f + 6, mac, 6);
	f[12] = 0x60;
	f[13] = 0x04;
	memcpy(f + 14, p, len);
	/* Ansagen kommen immer an */
	if ((dst[0] & 1) || !lose())
		eth_send(f, len + 14 < 60 ? 60 : len + 14);
}

static void put(int i, const char *t, unsigned n)
{
	if (s[i].pos == s[i].len)
		s[i].pos = s[i].len = 0;
	if (s[i].len + n > sizeof s[i].out)
		return;
	memcpy(s[i].out + s[i].len, t, n);
	s[i].len += n;
}

static void incoming(void *ctx, int i, const char *node, const char *port)
{
	(void)ctx;
	say("SITZUNG %d %s/%s\n", i, node, port);
	memset(&s[i], 0, sizeof s[i]);
	lat_answer(i, 0);
	put(i, "\r\nUsername: ", 12);
}

static void data(void *ctx, int i, const unsigned char *b, unsigned n)
{
	(void)ctx;
	for (; n; n--, b++)
		if (s[i].na < sizeof s[i].ahead)
			s[i].ahead[s[i].na++] = (char)*b;
		else
			put(i, "\007", 1);     /* verloren */
}

/* das Programm liest: hoechstens eine Zeile */
static void input(int i)
{
	const char *b = s[i].ahead, *e = memchr(b, '\r', s[i].na), *rest;
	unsigned n = e ? (unsigned)(e - b) + 1 : s[i].na, left = s[i].na - n;
	static const char tone[] = "\033_S@00000F180E1005110609180F0411\033\\";
	char t[100];

	rest = b + n;
	for (; n; n--, b++) {
		if (*b != '\r') {
			if (s[i].n < sizeof s[i].line - 1)
				s[i].line[s[i].n++] = *b;
			put(i, b, 1);
			continue;
		}
		s[i].line[s[i].n] = 0;
		s[i].n = 0;
		if (!strcmp(s[i].line, "ton"))
			put(i, tone, sizeof tone - 1);
		else if (!strcmp(s[i].line, "wer"))
			put(i, "\033[c", 3);
		else if (!strcmp(s[i].line, "halt")) {
			put(i, "\023", 1);
			s[i].xon = plat_ms() + 2000;
		} else if (!strcmp(s[i].line, "ende"))
			s[i].bye = 1;
		put(i, t, (unsigned)sprintf(t, "\r\n<%s>\r\n", s[i].line));
	}
	memmove(s[i].ahead, rest, left);
	s[i].na = left;
}

static void event(void *ctx, int i, int ev, int reason)
{
	(void)ctx;
	if (ev == LAT_EV_DOWN)
		say("ENDE %d %s\n", i, lat_reason_text(reason));
}

int main(int argc, char **argv)
{
	unsigned char f[ETH_MAXFRAME];
	unsigned long t, last, offered;
	struct lat_env e;
	int i, n;

	if (argc < 3 || eth_mac(argv[1], mac) || eth_open(argv[1], ETH_LAT))
		return 1;
	lossy = argc > 3 ? atoi(argv[3]) : 0;
	con_init();
	memset(&e, 0, sizeof e);
	e.send_frame = send_frame;
	e.data = data;
	e.event = event;
	e.incoming = incoming;
	memcpy(e.mac, mac, 6);
	strcpy(e.node, "LATSIM");
	lat_init(&e, 1);
	lat_offer(argv[2], "Test \033[31mservice");
	last = offered = plat_ms();
	while (!plat_stopped()) {
		plat_wait(10);
		while ((n = eth_recv(f, sizeof f)) > 0)
			if (((f[0] & 1) || !memcmp(f, mac, 6)) && !lose())
				lat_input(f + 6, f, f + 14, (unsigned)n - 14);
		t = plat_ms();
		if (t != last)
			lat_tick((unsigned)(t - last));
		last = t;
		if (t - offered >= 500) {       /* sonst wartet jeder Test 20 s */
			lat_offer(argv[2], "Test \033[31mservice");
			offered = t;
		}
		for (i = 0; i < MAX; i++) {
			if (s[i].na && t - s[i].read >= 10) {
				input(i);
				s[i].read = t;
			}
			if (s[i].xon && (long)(t - s[i].xon) >= 0) {
				s[i].xon = 0;
				put(i, "\021", 1);
			}
			if (s[i].pos < s[i].len) {
				n = lat_write(i, (unsigned char *)s[i].out + s[i].pos, s[i].len - s[i].pos);
				s[i].pos = n < 0 ? s[i].len : s[i].pos + (unsigned)n;
			} else if (s[i].bye && lat_room(i) == LAT_TXBUF) {
				s[i].bye = 0;
				lat_disconnect(i);
			}
		}
	}
	lat_shutdown();
	return 0;
}
