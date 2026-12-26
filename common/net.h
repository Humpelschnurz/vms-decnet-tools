/*
 * net.h - DECnet fuer die Programme: ueber den Dienst DNETD, wenn er laeuft,
 * sonst ueber die Netzwerkkarte und mit eigener Adresse.
 *
 * Die Funktionen fuer Verbindungen arbeiten wie die dn_-Funktionen gleichen
 * Namens in decnet/dn.h, es gibt aber nur eine Verbindung zur Zeit.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef NET_H
#define NET_H

#include "decnet/dn.h"

/* Sucht DNETD: 1 = net_start, net_node usw. gehen darueber. Laeuft er, ist
   aber nicht eingerichtet, gibt es eine Meldung und 0. */
int  net_service(const char *program);
/* Netz bereit machen. Mit DNETD sind iface und addr ohne Bedeutung. */
int  net_start(const char *iface, dn_u16 addr);
void net_pump(int ms);
void net_stop(void);
dn_u16 net_addr(void);          /* eigene Adresse */

/* fragt DNETD nach einem Rechner: 0 = gefunden. heard (darf NULL sein): sein
   Hello war zuletzt zu hoeren */
int  net_node(const char *name, dn_u16 *addr, int *heard);

struct dn_link *net_connect(const struct dn_connreq *req, struct dn_object *handler);
int  net_send(struct dn_link *l, const dn_u8 *buf, unsigned len);
int  net_disconnect(struct dn_link *l, dn_u16 reason);
unsigned net_pending(struct dn_link *l);

/* LAT: statt net_start und net_connect. Danach gehen net_send (hoechstens
   NET_LATCHUNK Byte, und erst wenn net_pending 0 ist), net_disconnect usw. wie
   bei DECnet, die Gruende stehen in lat/lat.h. LAT hat keine Adressen, der PC
   sendet mit der Adresse seiner Karte. */
#define NET_LATCHUNK 200
#define NET_LATWAIT  70000UL            /* so lange kann eine Ansage ausbleiben, ms */
int  net_lat_start(const char *iface);
struct dn_link *net_lat_connect(const char *service, struct dn_object *handler);
/* bekannter Dienst Nummer i als Zeile, 0 = keiner mehr */
int  net_lat_line(int i, char *buf, unsigned size);
void net_lat_name(char *buf, const unsigned char *mac);         /* 17 Byte */

/* NCP: Befehl oder Knotenliste (type aus ipc.h) an DNETD, Antwort Zeile fuer
   Zeile an line. Liefert den Rueckgabewert, <0 = DNETD ist weg. */
int  net_admin(int type, const char *text, unsigned len, void (*line)(const char *s));

int  parse_addr(const char *s, dn_u16 *out);            /* BEREICH.KNOTEN, 0 = gut */
int  same_name(const char *a, const char *b);           /* ohne Gross/Klein */

extern int net_dead;                    /* Netzwerkkarte oder DNETD weg */
extern unsigned net_maxframe;           /* groesster DECnet-Rahmen; 0 mit DNETD */
/* duerfen NULL sein */
extern void (*net_note)(const char *msg);
extern void (*net_frame)(int out, const unsigned char *frame, unsigned len);

#endif
