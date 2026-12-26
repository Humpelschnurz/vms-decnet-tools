/*
 * falsim.c - kleiner Nachbau von FAL, NML und MIRROR zum Pruefen ohne VAX.
 * Dateien nur im Speicher; Benutzer TEST, Passwort GEHEIM.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "plat.h"
#include "decnet/dn.h"

struct file {
	char name[90]; int ver, rfm, rat, fsz, mrs, nrec;
	unsigned char *b; long n; int *len;
};
static struct file fs[64];
static int nfs;
static unsigned char mac[6];
/* Zustand je Verbindung, damit mehrere DNCOPY zugleich arbeiten koennen */
struct state { struct file *cur; int block, rfm, rat, mrs; };
#define ST    ((struct state *)dn_get_user(l))
#define cur   (ST->cur)
#define block (ST->block)

const int english = 1;
void say(const char *f, ...) { (void)f; }
static void tx(void *c, const dn_u8 *d, const dn_u8 *p, unsigned n)
{
	unsigned char f[ETH_MAXFRAME];
	(void)c;
	memset(f, 0, sizeof f);
	memcpy(f, d, 6); memcpy(f + 6, mac, 6); f[12] = 0x60; f[13] = 3;
	memcpy(f + 14, p, n);
	eth_send(f, n + 14 < 60 ? 60 : n + 14);
}
static void *al(void *c, unsigned n) { (void)c; return malloc(n); }
static void fr(void *c, void *p) { (void)c; free(p); }

static struct file *mk(const char *name, int rfm, int rat, int fsz, int mrs)
{
	struct file *f = &fs[nfs++];
	int i;
	memset(f, 0, sizeof *f);
	snprintf(f->name, sizeof f->name, "%s", name);
	f->ver = 1;
	for (i = 0; i < nfs - 1; i++)
		if (!strcmp(fs[i].name, name) && fs[i].ver >= f->ver)
			f->ver = fs[i].ver + 1;
	f->rfm = rfm; f->rat = rat; f->fsz = fsz; f->mrs = mrs;
	return f;
}
static void rec(struct file *f, const void *p, long n)
{
	f->b = realloc(f->b, (size_t)(f->n + n + 1));
	f->len = realloc(f->len, sizeof(int) * (size_t)(f->nrec + 1));
	memcpy(f->b + f->n, p, (size_t)n);
	f->n += n;
	f->len[f->nrec++] = (int)n;
}
static void put(struct dn_link *l, int type, const void *p, long n)
{
	unsigned char m[5000];
	int h = 4;
	m[0] = (unsigned char)type; m[1] = 6; m[2] = (unsigned char)n; m[3] = (unsigned char)(n >> 8);
	memcpy(m + h, p, (size_t)n);
	dn_send(l, m, (unsigned)(n + h));
}
static void status(struct dn_link *l, int c)
{
	unsigned char s[2] = { (unsigned char)c, (unsigned char)(c >> 8) };
	put(l, 9, s, 2);
}
static void attr(struct dn_link *l, struct file *f)
{
	long bl = f->n / 512 + 1, fb = f->n % 512;
	/* RFM RAT ALQ FSZ EBK FFB */
	unsigned char a[] = { 0x80 | 0x4c, 0x80 | 0x02, 0x30, f->rfm, f->rat, 2, bl, bl >> 8, f->fsz,
	                      2, bl, bl >> 8, fb, fb >> 8 };
	put(l, 2, a, sizeof a);
}
static int match(const char *p, const char *s)
{
	if (*p == '*')
		return match(p + 1, s) || (*s && match(p, s + 1));
	return *p == *s && (!*p || match(p + 1, s + 1));
}
static struct file *find(const char *spec, int from, int newest)
{
	char s[300], *v;
	const char *q = strrchr(spec, ']');
	int i, k;
	snprintf(s, sizeof s, "%s", q ? q + 1 : spec);
	v = strchr(s, ';');
	k = v ? atoi(v + 1) : 0;
	if (v) *v = 0;
	if (!*s) strcpy(s, "*");
	for (i = from; i < nfs; i++) {
		int j, newer = 0;
		for (j = 0; j < nfs; j++)
			newer |= !strcmp(fs[j].name, fs[i].name) && fs[j].ver > fs[i].ver;
		if (match(s, fs[i].name) && (k ? k == fs[i].ver : !newest || !newer))
			return &fs[i];
	}
	return NULL;
}
static void nam(struct dn_link *l, int t, const char *s)
{
	unsigned char m[300];
	m[0] = (unsigned char)t; m[1] = (unsigned char)strlen(s); memcpy(m + 2, s, strlen(s));
	put(l, 15, m, (long)strlen(s) + 2);
}
static void one(struct dn_link *l, int t, const unsigned char *b, long n)
{
	char s[300], x[120];
	struct file *f;
	int i;
	long k;
	switch (t) {
	case 1: {
		static const unsigned char c[] = { 0, 4, 7, 3, 7, 2, 0, 5, 0, 0xa2, 0xf9, 0xf9, 0xf4, 0xaa, 0x2c };
		put(l, 1, c, sizeof c);
		break;
	}
	case 2: {
		const unsigned char *p = b;
		int m = *p & 127, m2 = 0;
		if (*p++ & 128) m2 = *p++;
		(void)m2;
		ST->rfm = 2; ST->rat = 0; ST->mrs = 0;
		if (m & 1) p++;
		if (m & 2) p++;
		if (m & 4) ST->rfm = *p++;
		if (m & 8) ST->rat = *p++;
		if (m & 16) p += 2;
		if (m & 32) ST->mrs = p[0] | p[1] << 8;
		break;
	}
	case 3:
		snprintf(s, sizeof s, "%.*s", b[2], b + 3);
		block = b[3 + b[2]] & 0x20;
		if (b[0] == 6) {
			if (!strstr(s, "*") && !find(s, 0, 1)) { status(l, 0x4032); break; }
			nam(l, 8, "SIM$DISK:"); nam(l, 4, "[TEST]");
			for (i = 0; (f = find(s, i, strchr(s, ';') != NULL)) != NULL; i = (int)(f - fs) + 1) {
				snprintf(x, sizeof x, "%s;%d", f->name, f->ver);
				nam(l, 2, x); attr(l, f); put(l, 6, "", 0);
			}
			put(l, 7, "\2", 1);
		} else if (b[0] == 1) {
			cur = find(s, 0, 1);
			if (!cur) { status(l, 0x4032); break; }
			attr(l, cur); put(l, 6, "", 0);
		} else if (b[0] == 2) {
			const char *q = strrchr(s, ']');
			if (strstr(s, "VERBOTEN")) { status(l, 0x4000 | 0125); break; }
			cur = mk(q ? q + 1 : s, ST->rfm, ST->rat, 0, ST->mrs);
			snprintf(x, sizeof x, "SIM$DISK:[TEST]%s;%d", cur->name, cur->ver);
			attr(l, cur); nam(l, 1, x); put(l, 6, "", 0);
		}
		break;
	case 4:
		if (b[0] == 2) { put(l, 6, "", 0); break; }
		if (b[0] == 1) {
			unsigned char d[4200] = { 0 };
			if (b[2] == 5) {
				if (!block) { status(l, 0x5000 | 0123); break; }
				for (k = 0; k < cur->n; k += 512) {
					d[0] = 1; d[1] = (unsigned char)(k / 512 + 1);
					memset(d + 2, 0xee, 512);
					memcpy(d + 2, cur->b + k, (size_t)(cur->n - k < 512 ? cur->n - k : 512));
					put(l, 8, d, 514);
				}
			} else for (i = 0, k = 0; i < cur->nrec; k += cur->len[i++]) {
				d[0] = 0;
				memcpy(d + 1, cur->b + k, (size_t)cur->len[i]);
				put(l, 8, d, cur->len[i] + 1);
			}
			status(l, 0x5000 | 047);
		}
		break;
	case 7: put(l, 7, "\2", 1); break;
	case 8:
		if (cur->rfm == 1 && n - 1 != cur->mrs) printf("FALSCHE SATZLAENGE %ld\n", n - 1);
		rec(cur, b + 1, n - 1);
		break;
	}
}
static void on_data(struct dn_link *l, const dn_u8 *b, unsigned len)
{
	unsigned p = 0;
	while (p < len) {
		int t = b[p], fl = b[p + 1];
		long n;
		p += 2;
		if (fl & 2) { n = b[p++]; if (fl & 4) n |= b[p++] << 8; } else n = len - p;
		one(l, t, b + p, n);
		p += (unsigned)n;
	}
}
static void on_conn(struct dn_link *l, const struct dn_conninfo *c)
{
	if (strcmp(c->user, "TEST") || strcmp(c->password, "GEHEIM")) dn_reject(l, 34, NULL, 0);
	else {
		dn_set_user(l, calloc(1, sizeof(struct state)));
		dn_accept(l, NULL, 0);
	}
}
static void on_disc(struct dn_link *l, dn_u16 r) { (void)r; free(dn_get_user(l)); }
static struct dn_object o = { 17, "FAL", on_conn, on_data, on_disc, NULL, NULL };

/* NML: antwortet auf SHOW KNOWN NODES wie VMS; Benutzer FALSCH wird abgelehnt */
static void nml_conn(struct dn_link *l, const struct dn_conninfo *c)
{
	static const dn_u8 v[3] = { 4, 0, 0 };
	if (!strcmp(c->user, "FALSCH")) dn_reject(l, 34, NULL, 0);
	else dn_accept(l, v, 3);
}
static void nml_data(struct dn_link *l, const dn_u8 *b, unsigned len)
{
	static const char *names[] = { "SIM", "ALPHA", "", "PC", "NODE4" };
	dn_u8 m[40], one = 2, end = 0x80;
	unsigned i, n, a;
	if (len != 3 || b[0] != 20 || b[1] != 0 || b[2] != 0xff) {
		dn_send(l, (const dn_u8 *)"\xff\xff\xff\4Nein", 8);
		return;
	}
	dn_send(l, &one, 1);
	for (i = 0; i < 1000; i++) {
		char s[8];
		snprintf(s, sizeof s, i < 5 ? names[i] : "N%u", i);
		a = 1 << 10 | (i + 1);
		n = (unsigned)strlen(s);
		m[0] = 1; m[1] = m[2] = 0xff; m[3] = 0;
		m[4] = (dn_u8)a; m[5] = (dn_u8)(a >> 8); m[6] = (dn_u8)(n | (i ? 0 : 0x80));
		memcpy(m + 7, s, n);
		m[7 + n] = 0; m[8 + n] = 0; m[9 + n] = 0x81; m[10 + n] = 4;  /* STATE */
		dn_send(l, m, 11 + n);
	}
	dn_send(l, &end, 1);
}
static struct dn_object nml = { 19, "NML", nml_conn, nml_data, on_disc, NULL, NULL };

/* MIRROR schickt alles zurueck */
static void mir_conn(struct dn_link *l, const struct dn_conninfo *c)
{
	static const dn_u8 max[2] = { 0x00, 0x10 };
	(void)c;
	dn_accept(l, max, 2);
}
static void mir_data(struct dn_link *l, const dn_u8 *b, unsigned len)
{
	dn_u8 m[4096];
	memcpy(m, b, len);
	m[0] = 1;
	dn_send(l, m, len);
}
static struct dn_object mirror = { 25, "MIRROR", mir_conn, mir_data, on_disc, NULL, NULL };

int main(int argc, char **argv)
{
	struct dn_env e = { tx, al, fr, NULL, NULL, 0 };
	unsigned char fb[ETH_MAXFRAME], big[1300];
	unsigned long t = plat_ms(), u;
	struct file *f;
	int n, i;
	(void)argc;
	con_init();
	setvbuf(stdout, NULL, _IOLBF, 0);
	f = mk("TEXT.TXT", 2, 2, 0, 0); rec(f, "alt", 3);
	f = mk("TEXT.TXT", 2, 2, 0, 0); rec(f, "eins", 4); rec(f, "", 0); rec(f, "drei", 4);
	f = mk("BATCH.LOG", 3, 4, 2, 0); rec(f, "\1\215hallo", 7); rec(f, "\1\215welt", 6);
	f = mk("PROG.C", 5, 2, 0, 0); rec(f, "a\nb\n", 4);
	for (i = 0; i < 1300; i++) big[i] = (unsigned char)(i * 7);
	f = mk("IMG.EXE", 1, 0, 0, 512); rec(f, big, 1300);
	if (eth_open(argv[1])) return 1;
	dn_init(&e, 1 << 10 | 1);
	dn_node_mac(mac, 1 << 10 | 1);
	dn_register_object(&o);
	dn_register_object(&nml);
	dn_register_object(&mirror);
	while (!plat_stopped()) {
		plat_wait(20);
		while ((n = eth_recv(fb, sizeof fb)) > 0)
			if (!memcmp(fb, mac, 6) || (fb[0] & 1)) dn_input(fb + 6, fb, fb + 14, (unsigned)n - 14);
		u = plat_ms();
		if (u - t >= 100) { dn_tick((unsigned)(u - t)); t = u; }
	}
	return 0;
}
