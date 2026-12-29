/*
 * command.c - Einstellungen, Knotendatenbank und die NCP-Befehle.
 *
 * Aufbau der Befehle wie in NCP unter VMS. Es gibt nur eine Datenbank, die
 * immer gespeichert wird: SET ist DEFINE, SHOW ist LIST, CLEAR ist PURGE.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#define SYSTEM "Windows"
#else
#define SYSTEM "Linux"
#endif

#include "net.h"
#include "plat.h"
#include "dnetd.h"

struct config cfg;
char cfgname[600];

/* ---- Knoten ------------------------------------------------------------------- */

struct node *node_by_addr(dn_u16 addr)
{
	int lo = 0, hi = cfg.nnodes;

	while (lo < hi) {
		int mid = (lo + hi) / 2;

		if (cfg.nodes[mid].addr < addr)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < cfg.nnodes && cfg.nodes[lo].addr == addr ? &cfg.nodes[lo] : NULL;
}

struct node *node_by_name(const char *name)
{
	int i;

	for (i = 0; i < cfg.nnodes; i++)
		if (same_name(cfg.nodes[i].name, name))
			return &cfg.nodes[i];
	return NULL;
}

/* wie bei VMS: 1 bis 6 Buchstaben und Ziffern, mindestens ein Buchstabe */
static int valid_name(const char *s)
{
	int i, alpha = 0;

	for (i = 0; s[i]; i++) {
		if (!isalnum((unsigned char)s[i]) || i == 6)
			return 0;
		alpha |= isalpha((unsigned char)s[i]);
	}
	return alpha != 0;
}

static void node_remove(struct node *n)
{
	int i = (int)(n - cfg.nodes);

	memmove(n, n + 1, (size_t)(cfg.nnodes - i - 1) * sizeof *n);
	cfg.nnodes--;
}

/* Adresse und Name gibt es danach je genau einmal. 1 = neu oder geaendert */
static int node_set(dn_u16 addr, const char *name)
{
	struct node *n = node_by_name(name), *all;
	int i;

	if (n && n->addr == addr)
		return 0;
	if (n)
		node_remove(n);
	n = node_by_addr(addr);
	if (!n) {
		all = realloc(cfg.nodes, (size_t)(cfg.nnodes + 1) * sizeof *all);
		if (!all)
			return -1;
		cfg.nodes = all;
		for (i = cfg.nnodes++; i > 0 && all[i - 1].addr > addr; i--)
			all[i] = all[i - 1];
		n = &all[i];
		n->addr = addr;
	}
	for (i = 0; name[i]; i++)
		n->name[i] = (char)toupper((unsigned char)name[i]);
	n->name[i] = 0;
	return 1;
}

/* ---- Datei ---------------------------------------------------------------------- */

int load_cfg(void)
{
	char line[400], *v, name[8], a[16];
	FILE *f = fopen(cfgname, "r");
	dn_u16 addr;

	if (!f)
		return errno == ENOENT ? 0 : -1;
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
		else if (!strcmp(line, "rechner") && sscanf(v, "%7s %15s", name, a) == 2 &&
		         valid_name(name) && !parse_addr(a, &addr))
			node_set(addr, name);
	}
	fclose(f);
	return 0;
}

/* erst daneben schreiben: ein Absturz soll die Knoten nicht kosten */
static int save_cfg(void)
{
	char tmp[620];
	FILE *f;
	int i, bad;

	snprintf(tmp, sizeof tmp, "%s.neu", cfgname);
	f = fopen(tmp, "w");
	if (!f)
		return -1;
	fprintf(f, "# DNETD, written by NCP\n");
	if (cfg.iface[0])
		fprintf(f, "karte %s\n", cfg.iface);
	if (cfg.addr)
		fprintf(f, "adresse %s\n", dn_ntoa(cfg.addr));
	for (i = 0; i < cfg.nnodes; i++)
		fprintf(f, "rechner %s %s\n", cfg.nodes[i].name, dn_ntoa(cfg.nodes[i].addr));
	bad = ferror(f);
	if (fclose(f) || bad)
		return -1;
#ifdef _WIN32
	return MoveFileExA(tmp, cfgname, MOVEFILE_REPLACE_EXISTING) ? 0 : -1;
#else
	return rename(tmp, cfgname);
#endif
}

/* ---- Antworten ------------------------------------------------------------------- */

static struct client *cl;               /* wer gerade fragt */
static int failed;
static struct plat_if cards[PLAT_MAXIF];

static void out(const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	ipc_put(cl->ipc, IPC_TEXT, buf, (unsigned)strlen(buf));
}

static void fail(const char *fmt, ...)
{
	char buf[240];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	out("%%NCP-W-%s", buf);
	failed = 1;
}

static void done(void)
{
	unsigned char rc = (unsigned char)failed;

	ipc_put(cl->ipc, IPC_DONE, &rc, 1);
}

static void save(void)
{
	if (save_cfg())
		fail("NOSAVE, cannot write %s: %s", cfgname, strerror(errno));
}

/* ---- SHOW ------------------------------------------------------------------------- */

static const char *node_text(dn_u16 a)
{
	static char buf[24];
	struct node *n = node_by_addr(a);

	if (n)
		snprintf(buf, sizeof buf, "%s (%s)", dn_ntoa(a), n->name);
	else
		snprintf(buf, sizeof buf, "%s", dn_ntoa(a));
	return buf;
}

static void title(const char *what)
{
	char when[32];
	time_t t = time(NULL);
	char *p;

	strftime(when, sizeof when, "%d-%b-%Y %H:%M:%S", localtime(&t));
	for (p = when; *p; p++)
		*p = (char)toupper((unsigned char)*p);
	out("%s", "");
	out("%s as of %s", what, when);
	out("%s", "");
}

static int active_links(dn_u16 addr)            /* 0 = alle */
{
	struct client *c;
	int n = 0;

	for (c = clients; c; c = c->next)
		if ((c->link && (!addr || c->node == addr)) || (c->lat && !addr))
			n++;
	return n;
}

static void executor_line(void)
{
	out("Executor node = %s", cfg.addr ? node_text(cfg.addr) : "(no address)");
	out("%s", "");
}

static void node_head(void)
{
	out("    Node            State         Links  Next node");
	out("%s", "");
}

static void node_line(dn_u16 a)
{
	int links = active_links(a);
	struct adjacent *h = adj_find(a);
	dn_u16 next = h ? a : dn_designated_router();
	char n[8] = "";

	if (links)
		snprintf(n, sizeof n, "%d", links);
	/* nur was zu hoeren oder verbunden ist, ist sicher erreichbar */
	out(" %-18s %-12s  %-5s  %s", node_text(a), h || links ? "reachable" : "", n,
	    next && next != cfg.addr ? dn_ntoa(next) : "");
}

static int by_addr(const void *a, const void *b)
{
	return ((const struct adjacent *)a)->addr - ((const struct adjacent *)b)->addr;
}

static void show_nodes(int active)
{
	int i, n = 0;

	title(active ? "Active Node Summary" : "Known Node Summary");
	executor_line();
	node_head();
	for (i = 0; i < cfg.nnodes; i++) {
		dn_u16 a = cfg.nodes[i].addr;

		if (a == cfg.addr || (active && !adj_find(a) && !active_links(a)))
			continue;
		node_line(a);
		n++;
	}
	qsort(adj, (size_t)nadj, sizeof adj[0], by_addr);
	/* wer zu hoeren ist, aber keinen Namen hat */
	for (i = 0; i < nadj; i++)
		if (!node_by_addr(adj[i].addr)) {
			node_line(adj[i].addr);
			n++;
		}
	out("%s", "");
	out("%d node%s", n, n == 1 ? "" : "s");
}

static const char *type_text(int type)
{
	return type == 1 ? "area router" : type == 2 ? "router" : "endnode";
}

static void show_adjacent(void)
{
	int i;

	qsort(adj, (size_t)nadj, sizeof adj[0], by_addr);
	title("Adjacent Node Summary");
	executor_line();
	out("    Node            Type         Priority  Hello  Last heard");
	out("%s", "");
	for (i = 0; i < nadj; i++) {
		char prio[8] = "";

		if (adj[i].type != 3)
			snprintf(prio, sizeof prio, "%d", adj[i].prio);
		out(" %-18s %-12s %-8s  %3u s  %lu s ago", node_text(adj[i].addr),
		    type_text(adj[i].type), prio, adj[i].timer, (plat_ms() - adj[i].seen) / 1000);
	}
	out("%s", "");
	out("%d node%s", nadj, nadj == 1 ? "" : "s");
}

static void show_node(dn_u16 a)
{
	struct adjacent *h = adj_find(a);

	title("Node Summary");
	node_head();
	node_line(a);
	if (h) {
		out("%s", "");
		out("Type                     = %s", type_text(h->type));
		out("Hello timer              = %u", h->timer);
	}
}

static void show_links(void)
{
	struct client *c;
	int n = 0;

	title("Known Link Summary");
	out("    Node            Object            Program           State");
	out("%s", "");
	for (c = clients; c; c = c->next)
		if (c->link) {
			out(" %-18s %-16s  %-16s  %s", node_text(c->node), c->object, c->program,
			    c->up ? "run" : "connecting");
			n++;
		} else if (c->lat) {
			out(" %-18s %-16s  %-16s  %s", c->service, "LAT", c->program,
			    c->up ? "run" : "connecting");
			n++;
		}
	out("%s", "");
	out("%d link%s", n, n == 1 ? "" : "s");
}

static void show_services(void)
{
	char s[200];
	int i;

	title("Known LAT Service Summary");
	out("Service           Node           Rating  Identification");
	out("%s", "");
	for (i = 0; lat_ok && net_lat_line(i, s, sizeof s); i++)
		out("%s", s);
	out("%s", "");
	out("%d service%s", i, i == 1 ? "" : "s");
}

static void show_lines(void)
{
	int i, n = eth_list(cards, PLAT_MAXIF), seen = 0;

	title("Known Line Summary");
	out("   Line  State    Name");
	out("%s", "");
	for (i = 0; i < n; i++) {
		int mine = !strcmp(cards[i].name, cfg.iface);

		seen |= mine;
		out("   %3d   %-7s  %s", i + 1, mine ? (card_ok ? "on" : "failed") : "", cards[i].text);
	}
	if (n <= 0)
		out("   No network cards found.");
	else if (!cfg.iface[0])
		out("   None selected, use SET LINE number.");
	else if (!seen)
		out("         missing  %s", cfg.iface);
	if (card_ok) {
		out("%s", "");
		out("DECnet frames received   = %lu", frames_in);
		out("DECnet frames sent       = %lu", frames_out);
	}
}

static void show_executor(void)
{
	dn_u8 mac[6];
	dn_u16 r = dn_designated_router();
	int i, n = eth_list(cards, PLAT_MAXIF);

	title("Node Summary");
	executor_line();
	out("State                    = %s", card_ok ? "on" : "off");
	if (cfg.addr) {
		dn_node_mac(mac, cfg.addr);
		out("Physical address         = %02X-%02X-%02X-%02X-%02X-%02X", mac[0], mac[1], mac[2],
		    mac[3], mac[4], mac[5]);
	}
	out("Identification           = DNETD V" VERSION " for " SYSTEM);
	out("Type                     = nonrouting IV");
	for (i = 0; i < n && strcmp(cards[i].name, cfg.iface); i++)
		;
	out("Line                     = %s", !cfg.iface[0] ? "(none, use SET LINE)" :
	    i < n ? cards[i].text : cfg.iface);
	if (cfg.iface[0] && (i = eth_link(cfg.iface)) >= 0)
		out("Link                     = %s", i ? "up" : "down (cable, switch)");
	if (card_ok && last_heard)
		out("Last frame received      = %lu s ago", (plat_ms() - last_heard) / 1000);
	else if (card_ok)
		out("Last frame received      = none since the line was opened");
	if (card_ok)
		out("Designated router        = %s", r ? node_text(r) : "(none heard)");
	out("Active links             = %d", active_links(0));
	out("Known nodes              = %d", cfg.nnodes);
	out("Database                 = %s", cfgname);
}

/* ---- Befehl zerlegen ----------------------------------------------------------------- */

/* k in Grossbuchstaben muss dastehen, der Rest darf fehlen: "SHow" */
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

/* Name oder Adresse eines Knotens, Meldung bei Fehler */
static int get_node(const char *s, dn_u16 *a)
{
	struct node *n = node_by_name(s);

	if (n)
		*a = n->addr;
	else if (parse_addr(s, a)) {
		fail("UNKNODE, unknown node %.40s", s);
		return -1;
	}
	return 0;
}

static int get_addr(const char *s, dn_u16 *a)
{
	if (!parse_addr(s, a))
		return 0;
	fail("IVADDR, %.40s is not an address, use area.node (1.1 to 63.1023)", s);
	return -1;
}

static int get_name(const char *s)
{
	if (valid_name(s))
		return 0;
	fail("IVNAME, %.40s is not a node name (1 to 6 letters and digits)", s);
	return -1;
}

static void name_node(dn_u16 a, const char *name)
{
	if (get_name(name))
		return;
	if (node_set(a, name) < 0)
		fail("NOMEM, out of memory");
	else
		save();
}

/* SET NODE adresse NAME name, SET NODE name ADDRESS adresse */
static void set_node(char **w, int n)
{
	dn_u16 a;

	if (n == 3 && kw(w[1], "Name")) {
		if (!get_node(w[0], &a))
			name_node(a, w[2]);
	} else if (n == 3 && kw(w[1], "Address")) {
		if (!get_addr(w[2], &a))
			name_node(a, w[0]);
	} else {
		fail("SYNTAX, use SET NODE address NAME name");
	}
}

static void set_executor(char **w, int n)
{
	dn_u16 a = cfg.addr;
	const char *name = NULL;
	int i;

	for (i = 0; i + 1 < n; i += 2) {
		if (kw(w[i], "Address")) {
			if (get_addr(w[i + 1], &a))
				return;
		} else if (kw(w[i], "Name")) {
			name = w[i + 1];
		} else {
			break;
		}
	}
	if (!n || i != n) {
		fail("SYNTAX, use SET EXECUTOR ADDRESS address [NAME name]");
		return;
	}
	if (name && get_name(name))
		return;
	if (name && !a) {
		fail("NOADDR, set the executor address first");
		return;
	}
	if (a != cfg.addr) {
		if (active_links(0)) {
			fail("LINKS, %d links are active, close them first", active_links(0));
			return;
		}
		if (adj_find(a)) {
			fail("ADDRINUSE, %s is in use by another node", dn_ntoa(a));
			return;
		}
		cfg.addr = a;
		save();
		net_restart();
		if (cfg.iface[0] && !card_ok)
			fail("LINE, line could not be started, see the DNETD log");
	}
	if (name)
		name_node(a, name);
}

/* SET LINE nummer oder Name der Karte */
static void set_line(const char *s)
{
	int i, n = eth_list(cards, PLAT_MAXIF);
	unsigned u;
	char c;

	if (sscanf(s, "%u%c", &u, &c) == 1)
		i = u >= 1 && (int)u <= n ? (int)u - 1 : n;
	else
		for (i = 0; i < n && strcmp(cards[i].name, s); i++)
			;
	if (n <= 0 || i >= n) {
		fail("UNKLINE, unknown line %.80s, see SHOW KNOWN LINES", s);
		return;
	}
	if (!strcmp(cards[i].name, cfg.iface) && card_ok)
		return;
	if (active_links(0)) {
		fail("LINKS, %d links are active, close them first", active_links(0));
		return;
	}
	strcpy(cfg.iface, cards[i].name);
	save();
	net_restart();
	if (cfg.addr && !card_ok)
		fail("LINE, line could not be started, see the DNETD log");
}

static void clear(char **w, int n)
{
	dn_u16 a;
	struct node *k;

	if (n >= 2 && kw(w[0], "KNown") && kw(w[1], "Nodes")) {
		if (n != 3 || !kw(w[2], "ALL")) {
			fail("SYNTAX, use CLEAR KNOWN NODES ALL to remove every node");
			return;
		}
		out("%d nodes removed", cfg.nnodes);
		cfg.nnodes = 0;
		save();
		return;
	}
	if (n < 2 || n > 3 || !kw(w[0], "Node") || (n == 3 && !kw(w[2], "ALl") && !kw(w[2], "Name"))) {
		fail("SYNTAX, use CLEAR NODE node");
		return;
	}
	if (get_node(w[1], &a))
		return;
	k = node_by_addr(a);
	if (!k) {
		fail("UNKNODE, node %s is not in the database", dn_ntoa(a));
		return;
	}
	node_remove(k);
	save();
}

static void show(char **w, int n)
{
	dn_u16 a;

	/* SUMMARY, STATUS, CHARACTERISTICS zeigen hier dasselbe */
	if (n > 1 && (kw(w[n - 1], "SUmmary") || kw(w[n - 1], "STAtus") ||
	              kw(w[n - 1], "CHaracteristics")))
		n--;
	if (n == 1 && kw(w[0], "Executor"))
		show_executor();
	else if (n == 2 && kw(w[0], "Node")) {
		if (!get_node(w[1], &a)) {
			if (a == cfg.addr)
				show_executor();
			else
				show_node(a);
		}
	} else if (n == 2 && kw(w[0], "KNown") && kw(w[1], "Nodes"))
		show_nodes(0);
	else if (n == 2 && kw(w[0], "ACtive") && kw(w[1], "Nodes"))
		show_nodes(1);
	else if (n == 2 && kw(w[0], "ADjacent") && kw(w[1], "Nodes"))
		show_adjacent();
	else if (n == 2 && (kw(w[0], "KNown") || kw(w[0], "ACtive")) && kw(w[1], "LINKs"))
		show_links();
	else if (n == 2 && kw(w[0], "KNown") && kw(w[1], "Services"))
		show_services();
	else if (n == 2 && (kw(w[0], "KNown") || kw(w[0], "ACtive")) &&
	         (kw(w[1], "LINEs") || kw(w[1], "Circuits")))
		show_lines();
	else
		fail("SYNTAX, unknown SHOW command, see HELP");
}

#define MAXWORDS 16

void command(struct client *c, char *line)
{
	char *w[MAXWORDS], *p;
	int n = 0;

	cl = c;
	failed = 0;
	for (p = line; n < MAXWORDS; ) {
		p += strspn(p, " \t\r\n");
		if (!*p)
			break;
		w[n++] = p;
		p += strcspn(p, " \t\r\n");
		if (*p)
			*p++ = 0;
	}
	if (!n) {
		done();
		return;
	}
	if (kw(w[0], "SHow") || kw(w[0], "LIst")) {
		show(w + 1, n - 1);
		done();
		return;
	}
	if (!kw(w[0], "SEt") && !kw(w[0], "DEfine") && !kw(w[0], "CLear") && !kw(w[0], "PUrge")) {
		fail("IVCMD, unknown command %.40s, see HELP", w[0]);
	} else if (!ipc_is_admin(c->ipc)) {
		fail("NOPRIV, only root may change the database (sudo ncp)");
	} else if (kw(w[0], "CLear") || kw(w[0], "PUrge")) {
		clear(w + 1, n - 1);
	} else if (n > 2 && kw(w[1], "Node")) {
		set_node(w + 2, n - 2);
	} else if (n > 2 && kw(w[1], "Executor")) {
		set_executor(w + 2, n - 2);
	} else if (n == 3 && kw(w[1], "Line")) {
		set_line(w[2]);
	} else {
		fail("SYNTAX, use SET NODE, SET EXECUTOR or SET LINE, see HELP");
	}
	done();
}

/* Zeilen "ADRESSE NAME", von COPY KNOWN NODES */
void take_nodes(struct client *c, char *text)
{
	char *p, name[8], a[16];
	struct node *own;
	int total = 0, changed = 0, r;
	dn_u16 addr;

	cl = c;
	failed = 0;
	if (!ipc_is_admin(c->ipc)) {
		fail("NOPRIV, only root may change the database (sudo ncp)");
		done();
		return;
	}
	for (p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) {
		if (sscanf(p, "%15s %7s", a, name) != 2 || parse_addr(a, &addr) || !valid_name(name))
			continue;
		total++;
		/* wie dieser Rechner heisst, bestimmt SET EXECUTOR */
		own = cfg.addr ? node_by_addr(cfg.addr) : NULL;
		if (own && (addr == cfg.addr || same_name(own->name, name)))
			continue;
		r = node_set(addr, name);
		if (r < 0) {
			fail("NOMEM, out of memory");
			break;
		}
		changed += r;
	}
	if (changed)
		save();
	out("%d nodes received, %d new or changed", total, changed);
	done();
}
