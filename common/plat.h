/*
 * plat.h - was die Programme vom Betriebssystem brauchen: Ethernet, Tastatur,
 * Bildschirm, Uhr. plat_linux.c erfuellt es, unter Windows
 * plat_win.c mit con_win.c oder sidterm/window_win.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PLAT_H
#define PLAT_H

#define ETH_MAXFRAME 1600
#define PLAT_MAXIF   32

struct plat_if {
	char name[256];         /* fuer eth_open */
	char text[256];         /* fuer Menschen */
};

/* Ethernet. Fehlermeldungen gehen mit say an den Benutzer. */
int  eth_list(struct plat_if *list, int max);          /* Anzahl, <0 Fehler */
#define ETH_DECNET 1                    /* Ethertype 0x6003 */
#define ETH_LAT    2                    /* Ethertype 0x6004 */
int  eth_open(const char *name, int protos);           /* 0 = gut */
int  eth_mac(const char *name, unsigned char *mac);    /* Adresse der Karte, 0 = gut */
int  eth_link(const char *name);        /* 1 = Kabel steht, 0 = nicht, <0 = unbekannt */
int  eth_send(const unsigned char *frame, unsigned len);   /* 0 = gut */
/* naechster Rahmen: Laenge, 0 = keiner da, <0 = Karte weg */
int  eth_recv(unsigned char *frame, unsigned max);
void eth_close(void);

void say(const char *fmt, ...);          /* Meldung an den Benutzer */

/* Terminal */
void con_init(void);                    /* Zeichensatz, vor jeder Ausgabe */
int  con_raw(void);                     /* 0 = gut; kein Terminal: -1 */
void con_restore(void);
void con_size(int *width, int *height);
/* Modi der Tasten (keys.h), sobald die VAX sie umschaltet */
void con_modes(int modes);
/* getippte Zeichen als ISO 8859-1; 0 = keine, <0 = Eingabe zu Ende */
int  con_read(char *buf, int max);
/* fertige Bytes (UTF-8, wenn con_utf8) */
void con_write(const char *buf, long n);
int  con_utf8(void);
void con_pause(void);                   /* Fenster nach Fehler offen halten */
int  con_line(char *buf, int max);      /* eine getippte Zeile, <0 = Ende */
void *con_event(void);                  /* Windows: HANDLE, gesetzt bei Tasten */
/* nur SIDTERM; die Konsole kennt das alles nicht */
const char *con_type(void);             /* eingestellte Emulation, NULL = keine */
void con_title(const char *name);       /* Rechner, NULL = keiner */
int  con_sprites(void);                 /* 1 = zeichnet sie (sidterm/sprites.c) */
/* fragt nach dem Rechner: 0 = gut, <0 = abgebrochen, 1 = kann nicht fragen.
   name enthaelt vorher einen Vorschlag */
int  con_connect(char *name, int max, int *lat);

/* 0, wenn name auf diesem Rechner noch keinem anderen Programm gehoert */
int  plat_lock(const char *name);
/* wartet auf Rahmen, Taste oder Nachricht (ipc.h), hoechstens ms */
void plat_wait(int ms);
unsigned long plat_ms(void);
int  plat_stopped(void);

#endif
