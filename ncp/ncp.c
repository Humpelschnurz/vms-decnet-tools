/*
 * ncp.c - verwaltet DNETD, Befehle wie im Network Control Program von VMS.
 *
 * Die Befehle fuehrt DNETD aus (dnetd/command.c). Nur COPY KNOWN NODES
 * arbeitet hier: es liest die Knoten eines anderen Rechners ueber dessen
 * NML (Objekt 19, Protokoll NICE).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

#include "ipc.h"
#include "net.h"
#include "plat.h"

#define VERSION    "0.2"
#define NML_OBJECT 19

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

static void show_line(const char *s)
{
	say("%s\n", s);
}

/* k in Grossbuchstaben muss dastehen, der Rest darf fehlen */
static int kw(const char *w, const char *k)
{
	size_t i, n = strlen(w);

	if (n > strlen(k))
		return 0;
	for (i = 0; i < n; i++)
		if (toupper((unsigned char)w[i]) != toupper((unsigned char)k[i]))
			return 0;
	return !isupper((unsigned char)k[n]);
}

/* 0 = Zeile, <0 = Ende der Eingabe */
static int ask(const char *q, char *buf, int max, int hidden)
{
	int r;
#ifdef _WIN32
	HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
	DWORD m;
	int con = GetConsoleMode(h, &m);

	if (con && hidden)
		SetConsoleMode(h, m & ~(DWORD)ENABLE_ECHO_INPUT);
#else
	struct termios t, n;
	int con = isatty(0) && tcgetattr(0, &t) == 0;

	if (con && hidden) {
		n = t;
		n.c_lflag &= ~(tcflag_t)ECHO;
		tcsetattr(0, TCSAFLUSH, &n);
	}
#endif
	if (con)
		say("%s", q);
	r = fgets(buf, max, stdin) ? 0 : -1;
	if (con && hidden) {
#ifdef _WIN32
		SetConsoleMode(h, m);
#else
		tcsetattr(0, TCSAFLUSH, &t);
#endif
		say("\n");
	}
	if (!r)
		buf[strcspn(buf, "\r\n")] = 0;
	return r || plat_stopped() ? -1 : 0;
}

/* ---- COPY KNOWN NODES ------------------------------------------------------------ */

static struct {
	struct dn_link *link;
	int up, done, reason;           /* done: 1 fertig, 2 Fehler gemeldet, 3 getrennt */
	int more;                       /* es kommen mehrere Antworten */
	char *list;                     /* Zeilen "ADRESSE NAME" */
	size_t len;
} copy;

static void add_node(unsigned addr, const unsigned char *name, unsigned n)
{
	char *p;

	if (!addr || !n || n > 6)
		return;
	p = realloc(copy.list, copy.len + 24);
	if (!p)
		return;
	copy.list = p;
	copy.len += (size_t)sprintf(p + copy.len, "%u.%u %.*s\n", addr >> 10, addr & 1023, (int)n, name);
}

static void on_connected(struct dn_link *l, const dn_u8 *data, unsigned len)
{
	/* READ INFORMATION, SUMMARY der Knoten, alle bekannten */
	static const unsigned char req[] = { 20, 0x00, 0xff };

	(void)data; (void)len;
	copy.up = 1;
	net_send(l, req, sizeof req);
}

/* Antwort: Rueckgabe 1, Einzelheit 2, Meldung (Laenge, Text), dann der Knoten:
   Adresse 2, Laenge des Namens (Bit 7 = Executor), Name, Parameter */
static void on_data(struct dn_link *l, const dn_u8 *m, unsigned len)
{
	unsigned pos = 4, n;
	int code;

	(void)l;
	if (!len || copy.done)
		return;
	code = (signed char)m[0];
	if (code == 2) {
		copy.more = 1;
		return;
	}
	if (code == -128) {
		copy.done = 1;
		return;
	}
	if (code < 0) {
		n = len > 3 ? m[3] : 0;
		if (len > 4 && n > len - 4)
			n = len - 4;
		say("%%NCP-W-NICE, listener response error %d%s%.*s\n", code, n ? ", " : "", (int)n,
		    len > 4 ? (const char *)m + 4 : "");
		copy.done = 2;
		return;
	}
	if (len > 3)
		pos += m[3];
	if (pos + 3 <= len) {
		n = m[pos + 2] & 0x7f;
		if (pos + 3 + n <= len)
			add_node(m[pos] | m[pos + 1] << 8, m + pos + 3, n);
	}
	if (!copy.more)
		copy.done = 1;
}

static void on_disconnect(struct dn_link *l, dn_u16 reason)
{
	(void)l;
	copy.link = NULL;
	copy.reason = reason;
	if (!copy.done)
		copy.done = 3;
}

static struct dn_object handler = {
	0, NULL, NULL, on_data, on_disconnect, NULL, on_connected
};

static const char *reason_text(int r)
{
	switch (r) {
	case 1:  return "insufficient resources at the remote node";
	case 4:  return "NML is not known there";
	case 34: case 36: return "access control rejected, try USER name";
	case 38: case 39: return "remote node is not reachable";
	case 41: return "network partner exited";
	default: return "network partner disconnected";
	}
}

static int copy_nodes(const char *from, const char *user, const char *password)
{
	static const unsigned char version[3] = { 4, 0, 0 };
	struct dn_connreq req;
	unsigned long t = plat_ms();
	int rc = 1;

	memset(&copy, 0, sizeof copy);
	memset(&req, 0, sizeof req);
	if (net_node(from, &req.node, NULL)) {
		say("%%NCP-W-UNKNODE, unknown node %s\n", from);
		return 1;
	}
	req.objnum = NML_OBJECT;
	req.srcname = "NCP";
	req.user = user;
	req.password = password;
	req.data = version;
	req.datalen = sizeof version;
	copy.link = net_connect(&req, &handler);
	while (!copy.done && !net_dead && !plat_stopped() && plat_ms() - t < 90000)
		net_pump(50);
	if (copy.done == 1) {
		if (copy.len)
			rc = net_admin(IPC_NODES, copy.list, (unsigned)copy.len, show_line);
		else
			say("%%NCP-W-NONODES, %s has no named nodes\n", from);
	} else if (copy.done == 3) {
		say("%%NCP-W-CONNECT, no connection to NML on %s: %s (%d)\n", from,
		    reason_text(copy.reason), copy.reason);
	} else if (!copy.done && !plat_stopped() && !net_dead) {
		say("%%NCP-W-TIMEOUT, no answer from NML on %s\n", from);
	}
	if (copy.link) {
		net_disconnect(copy.link, 0);
		t = plat_ms();
		while (copy.link && !net_dead && plat_ms() - t < 1000)
			net_pump(50);
	}
	free(copy.list);
	return rc;
}

/* ---- Befehle ------------------------------------------------------------------------ */

static int help(void)
{
	say("NCP " VERSION " manages DNETD, the resident DECnet of this PC.\n\n"
	    "  SHOW KNOWN NODES                 all nodes in the database or heard\n"
	    "  SHOW ACTIVE NODES                those heard or connected now\n"
	    "  SHOW ADJACENT NODES              who sends hellos on this Ethernet\n"
	    "  SHOW NODE node                   node is a name or an address like 1.1\n"
	    "  SHOW EXECUTOR                    this PC\n"
	    "  SHOW KNOWN LINKS                 connections of the programs\n"
	    "  SHOW KNOWN SERVICES              LAT services announced on this Ethernet\n"
	    "  SHOW KNOWN LINES                 network cards with their numbers\n\n"
	    "  SET NODE address NAME name       add or rename a node\n"
	    "  CLEAR NODE node                  remove it\n"
	    "  CLEAR KNOWN NODES ALL            remove all\n"
	    "  COPY KNOWN NODES FROM node [USER name [PASSWORD password]]\n"
	    "                                   take over the database of a VMS system\n\n"
	    "  SET LINE number                  use this network card\n"
	    "  SET EXECUTOR ADDRESS address [NAME name]\n\n"
	    "  EXIT\n\n"
	    "Words can be shortened: SH KN NO. Changes are always saved; DEFINE, LIST and\n"
	    "PURGE do the same as SET, SHOW and CLEAR.\n");
	return 0;
}

static int copy_command(char **w, int n)
{
	const char *user = NULL, *password = NULL;
	char secret[40] = "";
	int i, rc;

	if (n < 5 || !kw(w[1], "KNown") || !kw(w[2], "Nodes") || !kw(w[3], "From"))
		goto syntax;
	for (i = 5; i + 1 < n; i += 2)
		if (kw(w[i], "User"))
			user = w[i + 1];
		else if (kw(w[i], "Password"))
			password = w[i + 1];
		else
			goto syntax;
	if (i != n)
		goto syntax;
	if (user && !password) {
		if (ask("Password: ", secret, sizeof secret, 1))
			return 1;
		password = secret;
	}
	rc = copy_nodes(w[4], user, password);
	memset(secret, 0, sizeof secret);
	return rc;
syntax:
	say("%%NCP-W-SYNTAX, use COPY KNOWN NODES FROM node [USER name [PASSWORD password]]\n");
	return 1;
}

/* 0 = gut, <0 = Ende */
static int execute(const char *line)
{
	char buf[512], *w[16], *p;
	int n = 0, rc;

	snprintf(buf, sizeof buf, "%s", line);
	for (p = strtok(buf, " \t"); p && n < 16; p = strtok(NULL, " \t"))
		w[n++] = p;
	if (!n)
		return 0;
	if (kw(w[0], "EXit") || kw(w[0], "QUit"))
		return -1;
	if (kw(w[0], "Help") || !strcmp(w[0], "?"))
		return help();
	if (kw(w[0], "COpy"))
		return copy_command(w, n);
	rc = net_admin(IPC_COMMAND, line, (unsigned)strlen(line), show_line);
	return rc < 0 ? 1 : rc;
}

static int run(int argc, char **argv)
{
	char line[512] = "";
	size_t n = 0;
	int i, rc = 0;

	for (i = 1; i < argc; i++)
		n += (size_t)snprintf(line + n, n < sizeof line ? sizeof line - n : 0, "%s%s",
		                      i > 1 ? " " : "", argv[i]);
	if (n >= sizeof line) {
		say("%%NCP-W-SYNTAX, command too long\n");
		return 1;
	}
	if (argc == 2 && (kw(argv[1], "Help") || !strcmp(argv[1], "-h")))
		return help();
	if (!net_service("NCP")) {
		say("%%NCP-W-NODNETD, DNETD is not running. Install it with: dnetd -install\n");
		return 1;
	}
	if (argc > 1) {
		rc = execute(line);
		return rc < 0 ? 0 : rc;
	}
	while (!net_dead && !ask("NCP>", line, sizeof line, 0)) {
		rc = execute(line);
		if (rc < 0) {
			rc = 0;
			break;
		}
	}
	if (net_dead)
		say("%%NCP-W-NODNETD, DNETD was stopped\n");
	return net_dead ? 1 : rc;
}

int main(int argc, char **argv)
{
	int rc;

	con_init();
	rc = run(argc, argv);
	net_stop();
	con_pause();
	return rc;
}
