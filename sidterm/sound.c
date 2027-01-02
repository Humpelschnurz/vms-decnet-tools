/*
 * sound.c - spielt SID-Register ab, die ein VMS-Programm mitten im
 * Terminalstrom schickt.
 *
 *   ESC _ S <Gruppen> ESC \      Gruppe: @TTTT und beliebig viele RRWW
 *   ESC _ S R ESC \              Ruhe: alle Register 0, Zeitbasis neu
 *
 * TTTT ist die Uhr der VAX in Millisekunden modulo 65536, RR das Register
 * (00 bis 18), WW der Wert, alles hexadezimal. Andere Terminals ueberlesen
 * solche Folgen (APC).
 *
 * VMS sammelt Ausgabe und schickt sie buendelweise. Deshalb zaehlt die Zeit
 * der VAX: Eine Gruppe erklingt zu ihrer Zeit plus einem Vorlauf. Kommt eine
 * zu spaet, waechst der Vorlauf entsprechend; bleibt er laenger ungenutzt,
 * schrumpft er wieder. Kommt alles sofort an, ist er fast null.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "plat.h"
#include "sid.h"
#include "sound.h"

#define LEAD_MIN   15           /* ms, faengt kleine Schwankungen ab */
#define LEAD_CHECK 2000         /* so lange ungenutzt, dann kuerzen */
#define PAUSE_MAX  20000        /* danach beginnt die Zeitrechnung neu */
#define DUE_MAX    4000         /* weiter voraus wird nichts geplant */
#define QUEUE      8192         /* Zweierpotenz */

#define EV_RESET   0xff

static struct { unsigned long due; unsigned char reg, val; } queue[QUEUE];
static unsigned qhead, qtail;           /* geschuetzt durch snd_lock */

static struct sid sid;
static int started, playing;
static FILE *wav;
static unsigned long wavlen;

static int timed;                       /* Zeitbasis steht */
static unsigned vax16;                  /* letzte Zeit der VAX */
static unsigned long vax, offset;       /* fortgezaehlt; faellig = vax + offset */
static unsigned long last_due, last_seen;
static unsigned long slack, slack_since;

static void fill(short *buf, unsigned n);

static void event(unsigned long due, unsigned reg, unsigned val)
{
	if (!playing || qhead - qtail >= QUEUE)
		return;
	queue[qhead % QUEUE].due = due;
	queue[qhead % QUEUE].reg = (unsigned char)reg;
	queue[qhead % QUEUE].val = (unsigned char)val;
	qhead++;
}

static int before(unsigned long a, unsigned long b)
{
	return (long)(a - b) < 0;
}

static void set_time(unsigned t)
{
	unsigned long now = plat_ms(), due, room;
	unsigned step = (t - vax16) & 0xffff;

	/* ruecklaeufig, lange Pause oder unglaubwuerdig weit voraus: von vorn */
	if (timed && (step >= 0x8000 || now - last_seen > PAUSE_MAX ||
	              before(now + DUE_MAX, vax + step + offset)))
		timed = 0;
	if (!timed) {
		timed = 1;
		vax = 0;
		offset = now + LEAD_MIN;
		slack = DUE_MAX;
		slack_since = now;
	} else
		vax += step;
	vax16 = t;
	last_seen = now;

	due = vax + offset;
	if (before(due, now)) {                 /* zu spaet: Vorlauf vergroessern */
		offset = now + LEAD_MIN - vax;
		due = vax + offset;
		slack = DUE_MAX;
		slack_since = now;
	}
	room = due - now;
	if (room < slack)
		slack = room;
	if (now - slack_since > LEAD_CHECK) {
		if (slack > 2 * LEAD_MIN)       /* unhoerbar kleine Schritte */
			offset -= slack > 200 ? 20 : 5;
		slack = DUE_MAX;
		slack_since = now;
	}
	if (before(due, last_due) && !before(last_due, now))
		due = last_due;                 /* Reihenfolge wahren */
	last_due = due;
}

static int hex(const char *s, unsigned n, unsigned *v)
{
	unsigned c;

	for (*v = 0; n; n--, s++) {
		c = (unsigned char)*s;
		if (c >= '0' && c <= '9')
			c -= '0';
		else if ((c | 32) >= 'a' && (c | 32) <= 'f')
			c = (c | 32) - 'a' + 10;
		else
			return -1;
		*v = *v << 4 | c;
	}
	return 0;
}

void sound_sequence(const char *s, unsigned n)
{
	unsigned i = 1, v;

	if (!n || s[0] != 'S')
		return;
	if (!started) {                         /* erst jetzt, spart das Geraet */
		started = 1;
		playing = !snd_start(fill);
	}
	snd_lock();
	if (n == 2 && s[1] == 'R') {
		/* nicht abschneiden, was noch im Vorlauf steckt */
		if (before(last_due, plat_ms()))
			last_due = plat_ms();
		event(last_due, EV_RESET, 0);
		timed = 0;
		last_seen = plat_ms();
	}
	while (i < n) {
		if (s[i] == '@' && i + 5 <= n && !hex(s + i + 1, 4, &v)) {
			set_time(v);
			i += 5;
		} else if (timed && i + 4 <= n && !hex(s + i, 4, &v)) {
			if (v >> 8 < SID_REGS)
				event(last_due, v >> 8, v & 0xff);
			i += 4;
		} else
			break;                  /* unbekannt: Rest ueberlesen */
	}
	snd_unlock();
}

/* Rechnet nur mit der Uhr, das Tongeraet braucht es dafuer nicht */
void sound_time(const char *s, unsigned n)
{
	unsigned v;

	if (n >= 5 && s[0] == '@' && !hex(s + 1, 4, &v))
		set_time(v);
}

unsigned long sound_due(void)
{
	return last_due;
}

int sound_active(void)
{
	return last_seen && plat_ms() - last_seen < 3000;
}

void sound_silence(void)
{
	if (!started)
		return;
	snd_lock();
	qtail = qhead;
	timed = 0;
	event(plat_ms(), EV_RESET, 0);
	snd_unlock();
}

static void put_le(unsigned long v, int n)
{
	for (; n; n--, v >>= 8)
		putc((int)(v & 0xff), wav);
}

static void wav_head(void)
{
	fseek(wav, 0, SEEK_SET);
	fputs("RIFF", wav);
	put_le(36 + wavlen, 4);
	fputs("WAVEfmt ", wav);
	put_le(16, 4);
	put_le(1, 2);
	put_le(1, 2);
	put_le(SID_RATE, 4);
	put_le(SID_RATE * 2, 4);
	put_le(2, 2);
	put_le(16, 2);
	fputs("data", wav);
	put_le(wavlen, 4);
}

/* im Tonfaden: n Abtastwerte, die etwa jetzt an die Reihe kommen */
static void fill(short *buf, unsigned n)
{
	static double clock;            /* ms, laeuft mit den Abtastwerten */
	double now = plat_ms(), end;
	unsigned done = 0, k, i;

	/* Tonkarte und Uhr laufen nicht genau gleich */
	if (clock < now - 40 || clock > now + 40)
		clock = now;
	else
		clock += (now - clock) * 0.02;
	end = clock + n * 1000.0 / SID_RATE;
	snd_lock();
	while (qtail != qhead) {
		double due = queue[qtail % QUEUE].due;

		if (due >= end)
			break;
		k = due <= clock ? 0 : (unsigned)((due - clock) * SID_RATE / 1000);
		if (k > n)
			k = n;
		if (k > done) {
			sid_render(&sid, buf + done, k - done);
			done = k;
		}
		if (queue[qtail % QUEUE].reg == EV_RESET)
			sid_reset(&sid);
		else
			sid_write(&sid, queue[qtail % QUEUE].reg, queue[qtail % QUEUE].val);
		qtail++;
	}
	snd_unlock();
	sid_render(&sid, buf + done, n - done);
	clock = end;
	if (wav) {
		for (i = 0; i < n; i++)
			put_le((unsigned short)buf[i], 2);
		wavlen += n * 2;
	}
}

int sound_open(int mute, const char *wavfile)
{
	sid_reset(&sid);
	if (wavfile) {
		wav = fopen(wavfile, "wb");
		if (!wav)
			return -1;
		wav_head();
	}
	started = mute;
	return 0;
}

void sound_close(void)
{
	if (playing)
		snd_stop();
	playing = 0;
	if (wav) {
		wav_head();
		fclose(wav);
		wav = NULL;
	}
}
