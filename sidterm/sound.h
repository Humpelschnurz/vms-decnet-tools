/*
 * sound.h - Ton aus dem Terminalstrom
 *
 * Format der Steuerfolgen (ESC _ S ... ESC \) siehe sound.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SOUND_H
#define SOUND_H

int  sound_open(int mute, const char *wavfile);  /* wavfile darf NULL sein */
void sound_close(void);
/* Inhalt einer Folge hinter ESC _ ; danach gilt sound_due */
void sound_sequence(const char *s, unsigned n);
/* fuer andere Folgen mit Zeitmarke: s ist @TTTT, danach gilt sound_due */
void sound_time(const char *s, unsigned n);
/* Text, der jetzt eintrifft, gehoert zu diesem Zeitpunkt (plat_ms) */
unsigned long sound_due(void);
/* 1, solange in den letzten Sekunden Folgen kamen */
int  sound_active(void);
void sound_silence(void);               /* sofort still */

/* vom Betriebssystem (sound_linux.c, sound_win.c): ruft fill in einem eigenen Faden auf */
int  snd_start(void (*fill)(short *buf, unsigned n));   /* 0 = gut */
void snd_stop(void);
void snd_lock(void);
void snd_unlock(void);

#endif
