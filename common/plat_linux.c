/*
 * plat_linux.c - Linux: AF_PACKET und termios.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "ipc.h"
#include "plat.h"

static int sock = -1, ifindex, protocols, raw, utf8, in_eof;
static struct termios saved;
static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

int con_line(char *buf, int max)
{
	return fgets(buf, max, stdin) ? 0 : -1;
}

const char *con_type(void)
{
	return NULL;
}

int con_sprites(void)
{
	return 0;
}

void con_title(const char *name)
{
	(void)name;
}

int con_connect(char *name, int max, int *lat)
{
	(void)name, (void)max, (void)lat;
	return 1;
}

int plat_stopped(void)
{
	return stop;
}

int eth_list(struct plat_if *list, int max)
{
	struct if_nameindex *ni = if_nameindex(), *p;
	int n = 0;

	if (!ni) {
		say("%s: %s\n", "if_nameindex", strerror(errno));
		return -1;
	}
	for (p = ni; p->if_index && n < max; p++) {
		if (!strcmp(p->if_name, "lo"))
			continue;
		snprintf(list[n].name, sizeof list[n].name, "%s", p->if_name);
		snprintf(list[n].text, sizeof list[n].text, "%s", p->if_name);
		n++;
	}
	if_freenameindex(ni);
	return n;
}

int eth_mac(const char *name, unsigned char *mac)
{
	struct ifreq r;
	int s = socket(AF_INET, SOCK_DGRAM, 0), bad;

	memset(&r, 0, sizeof r);
	snprintf(r.ifr_name, sizeof r.ifr_name, "%s", name);
	bad = s < 0 || ioctl(s, SIOCGIFHWADDR, &r) < 0;
	if (s >= 0)
		close(s);
	if (bad)
		return -1;
	memcpy(mac, r.ifr_hwaddr.sa_data, 6);
	return 0;
}

int eth_link(const char *name)
{
	struct ifreq r;
	int s = socket(AF_INET, SOCK_DGRAM, 0), bad;

	memset(&r, 0, sizeof r);
	snprintf(r.ifr_name, sizeof r.ifr_name, "%s", name);
	bad = s < 0 || ioctl(s, SIOCGIFFLAGS, &r) < 0;
	if (s >= 0)
		close(s);
	return bad ? -1 : (r.ifr_flags & IFF_RUNNING) != 0;
}

int eth_open(const char *name, int protos)
{
	struct sockaddr_ll sa;
	struct packet_mreq mr;

	ifindex = (int)if_nametoindex(name);
	if (!ifindex) {
		say("There is no network card %s.\n", name);
		return -1;
	}
	protocols = protos;
	/* ETH_P_ALL: auf einem Bridge-Port saehe ein Socket nur fuer 0x6003
	   nichts, weil die Bridge die Rahmen vorher nimmt */
	sock = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (sock < 0) {
		say("%s: %s\n", "Access to the network card (needs sudo or setcap)", strerror(errno));
		return -1;
	}
	memset(&sa, 0, sizeof sa);
	sa.sll_family = AF_PACKET;
	sa.sll_protocol = htons(ETH_P_ALL);
	sa.sll_ifindex = ifindex;
	if (bind(sock, (struct sockaddr *)&sa, sizeof sa) < 0) {
		say("%s: %s\n", "bind", strerror(errno));
		eth_close();
		return -1;
	}
	/* Rahmen an unsere DECnet-MAC kommen nur so an */
	memset(&mr, 0, sizeof mr);
	mr.mr_ifindex = ifindex;
	mr.mr_type = PACKET_MR_PROMISC;
	if (setsockopt(sock, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mr, sizeof mr) < 0)
		say("%s: %s\n", "Promiscuous mode", strerror(errno));
	return 0;
}

int eth_send(const unsigned char *frame, unsigned len)
{
	struct sockaddr_ll sa;

	memset(&sa, 0, sizeof sa);
	sa.sll_family = AF_PACKET;
	sa.sll_ifindex = ifindex;
	sa.sll_halen = 6;
	memcpy(sa.sll_addr, frame, 6);
	return sendto(sock, frame, len, 0, (struct sockaddr *)&sa, sizeof sa) < 0 ? -1 : 0;
}

int eth_recv(unsigned char *frame, unsigned max)
{
	struct sockaddr_ll from;
	socklen_t fl;
	ssize_t n;

	for (;;) {
		fl = sizeof from;
		n = recvfrom(sock, frame, max, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
		if (n < 0)
			return errno == EAGAIN || errno == EINTR ? 0 : -1;
		if (from.sll_pkttype == PACKET_OUTGOING)
			continue;
		if (n > 14 && frame[12] == 0x60 &&
		    ((frame[13] == 0x03 && (protocols & ETH_DECNET)) ||
		     (frame[13] == 0x04 && (protocols & ETH_LAT))))
			return (int)n;
	}
}

void eth_close(void)
{
	if (sock >= 0)
		close(sock);
	sock = -1;
}

void con_init(void)
{
	/* statisch gebunden gibt es keine Locale-Daten, daher selbst schauen */
	const char *l = getenv("LC_ALL");

	if (!l || !*l)
		l = getenv("LC_CTYPE");
	if (!l || !*l)
		l = getenv("LANG");
	utf8 = l && (strcasestr(l, "utf-8") || strcasestr(l, "utf8"));
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
}

int con_utf8(void)
{
	return utf8;
}

int con_raw(void)
{
	struct termios t;

	if (tcgetattr(0, &saved) < 0)
		return -1;
	t = saved;
	t.c_iflag &= ~(BRKINT | INLCR | ICRNL | IGNCR | ISTRIP | IXON | IXOFF);
	t.c_iflag |= IGNBRK;
	t.c_oflag &= ~OPOST;
	t.c_lflag &= ~(ICANON | ISIG | ECHO | ECHONL | IEXTEN);
	t.c_cflag = (t.c_cflag & ~(CSIZE | PARENB)) | CS8;
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	tcsetattr(0, TCSANOW, &t);
	raw = 1;
	return 0;
}

void con_restore(void)
{
	if (raw)
		tcsetattr(0, TCSADRAIN, &saved);
	raw = 0;
}

void con_size(int *width, int *height)
{
	struct winsize ws;

	if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) {
		*width = ws.ws_col;
		*height = ws.ws_row;
	}
}

int con_read(char *buf, int max)
{
	static unsigned lead;           /* erstes Byte eines UTF-8-Zeichens */
	struct pollfd pfd = { 0, POLLIN, 0 };
	unsigned char in[256];
	ssize_t n;
	int i, o = 0;

	if (in_eof)
		return -1;
	if (poll(&pfd, 1, 0) <= 0)
		return 0;
	n = read(0, in, max < (int)sizeof in ? (size_t)max : sizeof in);
	if (n < 0 && errno == EINTR)
		return 0;
	if (n <= 0) {
		in_eof = 1;
		return -1;
	}
	if (!utf8) {
		memcpy(buf, in, (size_t)n);
		return (int)n;
	}
	for (i = 0; i < n; i++) {
		if (in[i] < 0x80) {
			buf[o++] = (char)in[i];
			lead = 0;
		} else if (in[i] >= 0xc0)
			lead = in[i];
		else if (lead) {
			if (lead == 0xc2 || lead == 0xc3)
				buf[o++] = (char)((lead & 3) << 6 | (in[i] & 0x3f));
			lead = 0;       /* anderes kennt das VT200 nicht */
		}
	}
	return o;
}

void con_write(const char *buf, long n)
{
	while (n > 0) {
		ssize_t w = write(1, buf, (size_t)n);

		if (w < 0) {
			struct pollfd pfd = { 1, POLLOUT, 0 };

			if (errno != EAGAIN && errno != EINTR)
				return;
			poll(&pfd, 1, 100);
			continue;
		}
		buf += w;
		n -= w;
	}
}

/* das Terminalfenster sieht die Steuerfolgen selbst */
void con_modes(int modes)
{
	(void)modes;
}

void con_pause(void)
{
}

/* abstrakter Socket: verschwindet mit dem Prozess */
int plat_lock(const char *name)
{
	struct sockaddr_un sa;
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (s < 0)
		return 0;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path + 1, sizeof sa.sun_path - 1, "%s", name);
	return bind(s, (struct sockaddr *)&sa, sizeof sa) < 0 && errno == EADDRINUSE ? -1 : 0;
}

void plat_wait(int ms)
{
	struct pollfd pfd[66];
	int n = ipc_pollfds(pfd, 64);

	pfd[n].fd = sock;
	pfd[n++].events = POLLIN;
	/* ohne Roh-Modus (Suche, Verbindungsaufbau) nicht auf Tasten achten */
	if (raw && !in_eof) {
		pfd[n].fd = 0;
		pfd[n++].events = POLLIN;
	}
	poll(pfd, (nfds_t)n, ms);
}

unsigned long plat_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned long)ts.tv_sec * 1000 + (unsigned long)ts.tv_nsec / 1000000;
}
