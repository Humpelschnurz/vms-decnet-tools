/*
 * ipc.c - Nachrichten zwischen DNETD und den Programmen, siehe ipc.h.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifdef _WIN32
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <windows.h>
typedef SOCKET sock_t;
#define NOSOCK INVALID_SOCKET
#define WOULDBLOCK (WSAGetLastError() == WSAEWOULDBLOCK)
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
typedef int sock_t;
#define NOSOCK (-1)
#define WOULDBLOCK (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
#define closesocket close
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ipc.h"
#include "plat.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define HDR    5
#define INBUF  (2 * (IPC_MAXMSG + HDR))

struct ipc {
	struct ipc *next;
	sock_t s;
	int dead;
	unsigned char *in;              /* INBUF Byte */
	unsigned inpos, inlen;
	unsigned char *out;
	unsigned long outpos, outlen, outcap;
};

static struct ipc *all;
static sock_t lsock = NOSOCK;

#ifdef _WIN32
static WSAEVENT ev;

static int start(void)
{
	WSADATA d;

	if (ev)
		return 0;
	if (WSAStartup(MAKEWORD(2, 2), &d))
		return -1;
	ev = WSACreateEvent();
	return 0;
}

static void prepare(sock_t s)
{
	BOOL on = TRUE;

	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&on, sizeof on);
	/* schaltet den Socket auch auf nicht blockierend */
	WSAEventSelect(s, ev, FD_ACCEPT | FD_READ | FD_WRITE | FD_CLOSE);
}

static void address(struct sockaddr_in *sa)
{
	memset(sa, 0, sizeof *sa);
	sa->sin_family = AF_INET;
	sa->sin_port = htons(IPC_PORT);
	sa->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

void *ipc_event(void)
{
	return all || lsock != NOSOCK ? ev : NULL;
}
#else
static int start(void)
{
	return 0;
}

static void prepare(sock_t s)
{
	fcntl(s, F_SETFL, O_NONBLOCK);
	fcntl(s, F_SETFD, FD_CLOEXEC);
}

static void address(struct sockaddr_un *sa)
{
	const char *p = getenv("DNETD_SOCKET");

	memset(sa, 0, sizeof *sa);
	sa->sun_family = AF_UNIX;
	snprintf(sa->sun_path, sizeof sa->sun_path, "%s", p && *p ? p : "/run/dnetd.sock");
}

/* liegt schon eine ganze Nachricht da? */
static int complete(const struct ipc *c)
{
	const unsigned char *h = c->in + c->inpos;
	unsigned have = c->inlen - c->inpos;

	return have >= HDR && have - HDR >= (h[0] | h[1] << 8 | (unsigned)h[2] << 16);
}

int ipc_pollfds(struct pollfd *p, int max)
{
	struct ipc *c;
	int n = 0;

	if (lsock != NOSOCK && n < max) {
		p[n].fd = lsock;
		p[n++].events = POLLIN;
	}
	for (c = all; c && n < max; c = c->next) {
		if (c->dead)
			continue;
		p[n].fd = c->s;
		p[n].events = 0;
		/* wer warten muss, soll poll nicht dauernd wecken */
		if (!complete(c))
			p[n].events |= POLLIN;
		if (c->outlen > c->outpos)
			p[n].events |= POLLOUT;
		n++;
	}
	return n;
}
#endif

static struct ipc *wrap(sock_t s)
{
	struct ipc *c = calloc(1, sizeof *c);

	if (c)
		c->in = malloc(INBUF);
	if (!c || !c->in) {
		free(c);
		closesocket(s);
		return NULL;
	}
	prepare(s);
	c->s = s;
	c->next = all;
	all = c;
	return c;
}

struct ipc *ipc_connect(void)
{
#ifdef _WIN32
	struct sockaddr_in sa;
#else
	struct sockaddr_un sa;
#endif
	sock_t s;

	if (start())
		return NULL;
	address(&sa);
	s = socket(sa.
#ifdef _WIN32
	           sin_family
#else
	           sun_family
#endif
	           , SOCK_STREAM, 0);
	if (s == NOSOCK)
		return NULL;
#ifdef _WIN32
	{
		/* Windows versucht einen freien Port sonst zwei Sekunden lang */
		struct { UCHAR rtt, syn; } rto = { 0xff, 0xfe };
		DWORD got;

		rto.rtt = 10;
		WSAIoctl(s, _WSAIOW(IOC_VENDOR, 17), &rto, sizeof rto, NULL, 0, &got, NULL, NULL);
	}
#endif
	if (connect(s, (struct sockaddr *)&sa, sizeof sa)) {
		closesocket(s);
		return NULL;
	}
	return wrap(s);
}

int ipc_listen(void)
{
#ifdef _WIN32
	struct sockaddr_in sa;
	BOOL on = TRUE;
#else
	struct sockaddr_un sa;
#endif
	struct ipc *c = ipc_connect();

	if (c) {
		ipc_close(c);
		say("DNETD is already running.\n");
		return -1;
	}
	if (start())
		return -1;
	address(&sa);
#ifdef _WIN32
	lsock = socket(AF_INET, SOCK_STREAM, 0);
	setsockopt(lsock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&on, sizeof on);
	if (bind(lsock, (struct sockaddr *)&sa, sizeof sa) || listen(lsock, 16)) {
		say("Port %d on 127.0.0.1 is not free (%d).\n", IPC_PORT, WSAGetLastError());
#else
	lsock = socket(AF_UNIX, SOCK_STREAM, 0);
	unlink(sa.sun_path);
	/* verbinden darf jeder, aendern nur root (ipc_is_admin) */
	if (bind(lsock, (struct sockaddr *)&sa, sizeof sa) || chmod(sa.sun_path, 0666) ||
	    listen(lsock, 16)) {
		say("%s: %s\n", sa.sun_path, strerror(errno));
#endif
		closesocket(lsock);
		lsock = NOSOCK;
		return -1;
	}
	prepare(lsock);
	return 0;
}

struct ipc *ipc_accept(void)
{
	sock_t s = accept(lsock, NULL, NULL);

	return s == NOSOCK ? NULL : wrap(s);
}

int ipc_is_admin(struct ipc *c)
{
#ifdef _WIN32
	(void)c;
	return 1;
#else
	struct ucred u;
	socklen_t n = sizeof u;

	return !getsockopt(c->s, SOL_SOCKET, SO_PEERCRED, &u, &n) &&
	       (u.uid == 0 || u.uid == geteuid());
#endif
}

void ipc_flush(struct ipc *c)
{
	while (!c->dead && c->outpos < c->outlen) {
		unsigned long n = c->outlen - c->outpos;
		long w = send(c->s, (char *)c->out + c->outpos, n > 65536 ? 65536 : (int)n,
		              MSG_NOSIGNAL);

		if (w < 0) {
			if (!WOULDBLOCK)
				c->dead = 1;
			return;
		}
		c->outpos += (unsigned long)w;
	}
	c->outpos = c->outlen = 0;
}

void ipc_put(struct ipc *c, int type, const void *data, unsigned len)
{
	unsigned char *p;

	if (c->dead)
		return;
	if (c->outlen + len + HDR > c->outcap) {
		unsigned long cap;

		if (c->outpos) {
			memmove(c->out, c->out + c->outpos, c->outlen - c->outpos);
			c->outlen -= c->outpos;
			c->outpos = 0;
		}
		cap = 2 * (c->outlen + len + HDR);
		if (cap > c->outcap) {
			p = realloc(c->out, cap);
			if (!p) {
				c->dead = 1;
				return;
			}
			c->out = p;
			c->outcap = cap;
		}
	}
	p = c->out + c->outlen;
	p[0] = (unsigned char)len;
	p[1] = (unsigned char)(len >> 8);
	p[2] = (unsigned char)(len >> 16);
	p[3] = 0;
	p[4] = (unsigned char)type;
	if (len)
		memcpy(p + HDR, data, len);
	c->outlen += len + HDR;
	ipc_flush(c);
}

unsigned long ipc_queued(struct ipc *c)
{
	return c->outlen - c->outpos;
}

int ipc_get(struct ipc *c, int *type, unsigned char **p, unsigned *len)
{
	int tried = 0;

	for (;;) {
		unsigned have = c->inlen - c->inpos;
		unsigned char *h = c->in + c->inpos;
		long n;

		if (have >= HDR) {
			*len = h[0] | h[1] << 8 | h[2] << 16 | (unsigned)h[3] << 24;
			if (*len > IPC_MAXMSG) {
				c->dead = 1;
				return -1;
			}
			if (have - HDR >= *len) {
				*type = h[4];
				*p = h + HDR;
				c->inpos += HDR + *len;
				return 1;
			}
		}
		if (tried)
			return c->dead ? -1 : 0;
		memmove(c->in, h, have);
		c->inpos = 0;
		c->inlen = have;
		n = c->dead ? 0 : recv(c->s, (char *)c->in + have, (int)(INBUF - have), 0);
		if (n > 0) {
			c->inlen += (unsigned)n;
			continue;
		}
		if (n == 0 || !WOULDBLOCK)
			c->dead = 1;
		tried = 1;
	}
}

void ipc_close(struct ipc *c)
{
	struct ipc **pp;

	for (pp = &all; *pp; pp = &(*pp)->next)
		if (*pp == c) {
			*pp = c->next;
			break;
		}
	closesocket(c->s);
	free(c->in);
	free(c->out);
	free(c);
}
