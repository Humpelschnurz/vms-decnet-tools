/*
 * dnetd.h - gemeinsames von dnetd.c (Netz, Programme) und command.c (NCP).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DNETD_H
#define DNETD_H

#include "ipc.h"
#include "decnet/dn.h"

#define VERSION "0.6"

/* ein Programm, das DNETD benutzt */
struct client {
	struct client *next;
	struct ipc *ipc;
	char program[17];
	int hello;                      /* hat sich gemeldet */
	struct dn_link *link;
	int lat;                        /* LAT-Sitzung + 1, 0 = keine */
	char service[17];               /* ihr Dienst; ohne lat: wartet auf die Ansage */
	dn_u16 node;
	char object[20];
	int up;
	unsigned long taken, told_taken, told_unacked;
};

struct node { dn_u16 addr; char name[7]; };

/* wer sich auf diesem Ethernet mit Hello meldet */
struct adjacent {
	dn_u16 addr;
	int type;                       /* IINFO: 1 Bereichsrouter, 2 Router, 3 Endknoten */
	int prio;
	unsigned timer;                 /* Sekunden */
	unsigned long seen;             /* plat_ms */
};

extern struct client *clients;
extern struct adjacent adj[];
extern int nadj;
extern int card_ok, lat_ok;
extern unsigned long frames_in, frames_out;
extern unsigned long last_heard;        /* plat_ms, 0 = seit dem Oeffnen der Karte nichts */

/* Einstellungen und Knoten, stehen in cfgname */
extern struct config {
	char iface[256];
	dn_u16 addr;
	struct node *nodes;             /* nach Adresse sortiert */
	int nnodes;
} cfg;
extern char cfgname[600];

/* dnetd.c */
void net_restart(void);                 /* nach neuer Adresse oder Karte */
struct adjacent *adj_find(dn_u16 addr);

/* command.c */
int  load_cfg(void);                    /* <0: Datei da, aber nicht lesbar */
struct node *node_by_addr(dn_u16 addr);
struct node *node_by_name(const char *name);
void command(struct client *c, char *line);
void take_nodes(struct client *c, char *text);

#endif
