/*
 * ipc.h - Nachrichten zwischen DNETD und den Programmen auf demselben Rechner.
 *
 * Linux: Unix-Socket /run/dnetd.sock (Umgebungsvariable DNETD_SOCKET aendert
 * den Namen). Windows: TCP auf 127.0.0.1. Eine Nachricht: Laenge (4 Byte, LSB
 * zuerst), Art (1 Byte), Inhalt. Eine Verbindung traegt hoechstens einen
 * logischen Link zur Zeit.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef IPC_H
#define IPC_H

#define IPC_PORT   24579                /* 0x6003, der DECnet-Ethertype */
#define IPC_MAGIC  "DNETD1"
#define IPC_MAXMSG 131072U

enum {
	/* Programm an DNETD */
	IPC_HELLO = 1,          /* IPC_MAGIC, Programmname */
	IPC_CONNECT,            /* Knoten 2, Objekt 1, dann je Laenge 1 + Text: Objektname,
	                           Absender, Benutzer, Passwort, Konto, Daten */
	IPC_SEND,               /* eine NSP-Nachricht */
	IPC_DISCONNECT,         /* Grund 2 */
	IPC_NODE,               /* Name oder BEREICH.KNOTEN */
	IPC_COMMAND,            /* NCP-Befehl */
	IPC_NODES,              /* Zeilen "ADRESSE NAME" fuer die Datenbank */
	IPC_LAT,                /* Name eines LAT-Dienstes; weiter wie nach IPC_CONNECT, der
	                           Grund in IPC_GONE steht in lat.h */
	/* DNETD an Programm */
	IPC_WELCOME = 64,       /* eigene Adresse 2 (0 = nicht eingerichtet), Netz bereit 1,
	                           LAT bereit 1 (fehlt bis DNETD 0.3) */
	IPC_CONNECTED,          /* Daten */
	IPC_DATA,               /* eine NSP-Nachricht */
	IPC_GONE,               /* Grund 2 */
	IPC_PENDING,            /* uebernommene Nachrichten 4, unbestaetigte Segmente 4 */
	IPC_NODEINFO,           /* Adresse 2 (0 = unbekannt), gehoert 1 */
	IPC_TEXT,               /* Zeile der Antwort */
	IPC_DONE                /* 0 = gut */
};

struct ipc;

struct ipc *ipc_connect(void);          /* NULL: DNETD laeuft nicht */
int  ipc_listen(void);                  /* 0 = gut; Meldung mit say */
struct ipc *ipc_accept(void);           /* NULL: niemand da */
int  ipc_is_admin(struct ipc *c);       /* darf die Einstellungen aendern */
void ipc_put(struct ipc *c, int type, const void *data, unsigned len);
void ipc_flush(struct ipc *c);
unsigned long ipc_queued(struct ipc *c);        /* noch nicht abgenommene Byte */
/* naechste Nachricht: 1, 0 = keine, <0 = Gegenseite weg. p gilt bis zum
   naechsten Aufruf. */
int  ipc_get(struct ipc *c, int *type, unsigned char **p, unsigned *len);
void ipc_close(struct ipc *c);

/* fuer plat_wait */
#ifdef _WIN32
void *ipc_event(void);                  /* HANDLE, NULL = keine Verbindung */
#else
struct pollfd;
int  ipc_pollfds(struct pollfd *p, int max);
#endif

#endif
