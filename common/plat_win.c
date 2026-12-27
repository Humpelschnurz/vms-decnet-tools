/*
 * plat_win.c - Windows 10/11: Npcap und die Konsole.
 *
 * wpcap.dll wird erst zur Laufzeit geladen. So braucht der Bau kein
 * Npcap-SDK, und ohne Npcap kommt eine verstaendliche Meldung.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ipc.h"
#include "plat.h"
#include "keys.h"

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif

/* aus pcap.h, nur was gebraucht wird */
#define ERRBUF 256
typedef struct pcap pcap_t;
struct pcap_pkthdr { struct timeval ts; unsigned caplen, len; };
struct pcap_addr {
	struct pcap_addr *next;
	const unsigned char *addr;      /* struct sockaddr */
};
struct pcap_if {
	struct pcap_if *next;
	char *name, *description;
	struct pcap_addr *addresses;
	unsigned flags;
};
struct bpf_program { unsigned len; void *insns; };

static int  (*p_findalldevs)(struct pcap_if **, char *);
static void (*p_freealldevs)(struct pcap_if *);
static pcap_t *(*p_open_live)(const char *, int, int, int, char *);
static void (*p_close)(pcap_t *);
static int  (*p_setnonblock)(pcap_t *, int, char *);
static int  (*p_next_ex)(pcap_t *, struct pcap_pkthdr **, const unsigned char **);
static int  (*p_sendpacket)(pcap_t *, const unsigned char *, int);
static int  (*p_compile)(pcap_t *, struct bpf_program *, const char *, int, unsigned);
static int  (*p_setfilter)(pcap_t *, struct bpf_program *);
static void (*p_freecode)(struct bpf_program *);
static int  (*p_datalink)(pcap_t *);
static char *(*p_geterr)(pcap_t *);
static int  (*p_setmintocopy)(pcap_t *, int);           /* darf fehlen */
static HANDLE (*p_getevent)(pcap_t *);                  /* darf fehlen */

static pcap_t *pc;
static HANDLE pcev, hin, hout;
static DWORD in_mode, out_mode;
static UINT out_cp;
static int raw, key_modes, protocols;
static volatile LONG stop;

static int get_proc(HMODULE m, const char *name, void *var, size_t size)
{
	FARPROC f = GetProcAddress(m, name);

	memcpy(var, &f, size);
	return f != NULL;
}

static int load_pcap(void)
{
	static int ok;
	char dir[MAX_PATH + 16];
	HMODULE m;
	UINT n;

	if (ok)
		return 0;
	n = GetSystemDirectoryA(dir, MAX_PATH);
	if (n && n < MAX_PATH) {
		strcat(dir, "\\Npcap");
		SetDllDirectoryA(dir);
	}
	m = LoadLibraryA("wpcap.dll");
	if (!m) {
		say("Npcap is missing. Please install it from https://npcap.com/.\n");
		return -1;
	}
#define GET(v, s) get_proc(m, s, &(v), sizeof (v))
	if (!GET(p_findalldevs, "pcap_findalldevs") || !GET(p_freealldevs, "pcap_freealldevs") ||
	    !GET(p_open_live, "pcap_open_live") || !GET(p_close, "pcap_close") ||
	    !GET(p_setnonblock, "pcap_setnonblock") || !GET(p_next_ex, "pcap_next_ex") ||
	    !GET(p_sendpacket, "pcap_sendpacket") || !GET(p_compile, "pcap_compile") ||
	    !GET(p_setfilter, "pcap_setfilter") || !GET(p_freecode, "pcap_freecode") ||
	    !GET(p_datalink, "pcap_datalink") || !GET(p_geterr, "pcap_geterr")) {
		say("wpcap.dll is too old. Please install Npcap from https://npcap.com/.\n");
		return -1;
	}
	/* Wine hat fuer diese beiden nur Attrappen, die das Programm abbrechen */
	if (!GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version")) {
		GET(p_setmintocopy, "pcap_setmintocopy");
		GET(p_getevent, "pcap_getevent");
	}
	ok = 1;
	return 0;
}

int eth_list(struct plat_if *list, int max)
{
	struct pcap_if *all, *d;
	struct pcap_addr *a;
	size_t k;
	char err[ERRBUF] = "";
	int n = 0;

	if (load_pcap())
		return -1;
	if (p_findalldevs(&all, err) < 0) {
		say("Network cards: %s\n", err);
		return -1;
	}
	for (d = all; d && n < max; d = d->next) {
		if (d->flags & 1)               /* Loopback */
			continue;
		snprintf(list[n].name, sizeof list[n].name, "%s", d->name);
		snprintf(list[n].text, sizeof list[n].text, "%s",
		         d->description ? d->description : d->name);
		for (a = d->addresses; a; a = a->next)
			if (a->addr && a->addr[0] == 2) {       /* AF_INET */
				k = strlen(list[n].text);
				snprintf(list[n].text + k, sizeof list[n].text - k, "  %u.%u.%u.%u",
				         a->addr[4], a->addr[5], a->addr[6], a->addr[7]);
			}
		n++;
	}
	p_freealldevs(all);
	return n;
}

/* Adresse der Karte und ob sie Verbindung hat, 0 = gut.
   Npcap nennt die Karte \Device\NPF_{GUID}, Windows {GUID} */
static int adapter(const char *name, unsigned char *mac, int *up)
{
	const char *guid = strchr(name, '{');
	IP_ADAPTER_ADDRESSES *all, *a;
	ULONG size = 65536, r;
	int rc = -1;

	if (!guid)
		return -1;
	do {
		all = malloc(size);
		if (!all)
			return -1;
		r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES, NULL, all, &size);
		if (r)
			free(all);
	} while (r == ERROR_BUFFER_OVERFLOW);
	if (r)
		return -1;
	for (a = all; a; a = a->Next)
		if (!_stricmp(a->AdapterName, guid) && a->PhysicalAddressLength == 6) {
			memcpy(mac, a->PhysicalAddress, 6);
			*up = a->OperStatus == IfOperStatusUp;
			rc = 0;
			break;
		}
	free(all);
	return rc;
}

int eth_mac(const char *name, unsigned char *mac)
{
	int up;

	return adapter(name, mac, &up);
}

int eth_link(const char *name)
{
	unsigned char mac[6];
	int up;

	return adapter(name, mac, &up) ? -1 : up;
}

int eth_open(const char *name, int protos)
{
	struct bpf_program f;
	char err[ERRBUF] = "";

	if (load_pcap())
		return -1;
	protocols = protos;
	pc = p_open_live(name, 65535, 1, 10, err);
	if (!pc) {
		say("Network card: %s\n", err);
		return -1;
	}
	if (p_datalink(pc) != 1) {
		say("This card does not provide Ethernet.\n");
		eth_close();
		return -1;
	}
	if (p_compile(pc, &f, protos == ETH_LAT ? "ether proto 0x6004" : protos == ETH_DECNET ?
	              "ether proto 0x6003" : "ether proto 0x6003 or ether proto 0x6004", 1, 0xffffffff) == 0) {
		p_setfilter(pc, &f);
		p_freecode(&f);
	}
	if (p_setmintocopy)
		p_setmintocopy(pc, 0);          /* jeden Rahmen sofort melden */
	if (p_setnonblock(pc, 1, err) < 0) {
		say("Network card: %s\n", err);
		eth_close();
		return -1;
	}
	pcev = p_getevent ? p_getevent(pc) : NULL;
	return 0;
}

int eth_send(const unsigned char *frame, unsigned len)
{
	return p_sendpacket(pc, frame, (int)len);
}

int eth_recv(unsigned char *frame, unsigned max)
{
	const unsigned char *d;
	struct pcap_pkthdr *h;
	int r;

	if (!pc)
		return -1;
	while ((r = p_next_ex(pc, &h, &d)) == 1) {
		if (h->caplen <= 14 || h->caplen > max || d[12] != 0x60 ||
		    !((d[13] == 0x03 && (protocols & ETH_DECNET)) ||
		      (d[13] == 0x04 && (protocols & ETH_LAT))))
			continue;
		memcpy(frame, d, h->caplen);
		return (int)h->caplen;
	}
	return r < 0 ? -1 : 0;
}

void eth_close(void)
{
	if (pc)
		p_close(pc);
	pc = NULL;
	pcev = NULL;
}

static BOOL WINAPI on_ctrl(DWORD type)
{
	(void)type;
	InterlockedExchange(&stop, 1);
	if (type == CTRL_CLOSE_EVENT)
		Sleep(1500);            /* Zeit, um die Verbindung abzubauen */
	return TRUE;
}

static void at_exit(void)
{
	con_restore();
	if (out_cp)
		SetConsoleOutputCP(out_cp);
}

void con_init(void)
{
	hin = GetStdHandle(STD_INPUT_HANDLE);
	hout = GetStdHandle(STD_OUTPUT_HANDLE);
	out_cp = GetConsoleOutputCP();
	SetConsoleOutputCP(CP_UTF8);
	SetConsoleCtrlHandler(on_ctrl, TRUE);
	atexit(at_exit);
}

int con_utf8(void)
{
	return 1;
}

int con_raw(void)
{
	if (!GetConsoleMode(hin, &in_mode) || !GetConsoleMode(hout, &out_mode))
		return -1;
	if (!SetConsoleMode(hout, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT |
	                    ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN) ||
	    !SetConsoleMode(hin, ENABLE_EXTENDED_FLAGS | (in_mode & ENABLE_QUICK_EDIT_MODE))) {
		SetConsoleMode(hout, out_mode);
		SetConsoleMode(hin, in_mode);
		say("This console does not support VT sequences (needs Windows 10 or later).\n");
		return -1;
	}
	raw = 1;
	return 0;
}

void con_restore(void)
{
	if (raw) {
		SetConsoleMode(hin, in_mode);
		SetConsoleMode(hout, out_mode);
	}
	raw = 0;
}

void con_size(int *width, int *height)
{
	CONSOLE_SCREEN_BUFFER_INFO i;

	if (GetConsoleScreenBufferInfo(hout, &i)) {
		*width = i.srWindow.Right - i.srWindow.Left + 1;
		*height = i.srWindow.Bottom - i.srWindow.Top + 1;
	}
}

void con_modes(int modes)
{
	key_modes = modes;
}

int con_read(char *buf, int max)
{
	INPUT_RECORD r;
	DWORD n;
	int o = 0;

	if (!raw)
		return 0;
	while (o + 8 <= max && PeekConsoleInputW(hin, &r, 1, &n) && n) {
		KEY_EVENT_RECORD *k = &r.Event.KeyEvent;
		char key[16];
		int len, rep;

		if (!ReadConsoleInputW(hin, &r, 1, &n) || !n)
			break;
		if (r.EventType != KEY_EVENT)
			continue;
		if (!k->bKeyDown) {
			/* Alt+Ziffern liefert sein Zeichen beim Loslassen von Alt */
			WCHAR c = k->uChar.UnicodeChar;

			if (k->wVirtualKeyCode == VK_MENU && c && c <= 0xff)
				buf[o++] = (char)c;
			continue;
		}
		len = key_vt(k->wVirtualKeyCode, k->uChar.UnicodeChar, k->dwControlKeyState,
		             key_modes, key);
		rep = k->wRepeatCount ? k->wRepeatCount : 1;
		while (len && rep-- && o + len <= max) {
			memcpy(buf + o, key, (size_t)len);
			o += len;
		}
	}
	return o;
}

void con_write(const char *buf, long n)
{
	DWORD w;

	while (n > 0 && WriteFile(hout, buf, (DWORD)n, &w, NULL) && w) {
		buf += w;
		n -= (long)w;
	}
}

/* per Doppelklick gestartet ginge das Fenster sonst sofort zu */
void con_pause(void)
{
	DWORD ids[2];

	if (GetConsoleProcessList(ids, 2) == 1) {
		say("\nPress Enter to continue.");
		getchar();
	}
}

/* Mutex anlegen: NULL = gehoert schon jemand anderem */
static HANDLE lock_one(const char *name)
{
	HANDLE h = CreateMutexA(NULL, FALSE, name);

	if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(h);
		h = NULL;
	}
	return h;
}

/* Die Handles bleiben offen, bis das Programm endet. Mit Global sieht es auch
   der Dienst; nur den kurzen Namen nehmen SIDTERM bis 0.10 und DNCOPY bis 0.3.
   Ein Dienst laeuft in Sitzung 0, dort sind beide Namen dasselbe Objekt. */
int plat_lock(const char *name)
{
	char global[80];
	DWORD session = 1;
	HANDLE h;

	snprintf(global, sizeof global, "Global\\%s", name);
	h = lock_one(global);
	if (!h)
		return -1;
	ProcessIdToSessionId(GetCurrentProcessId(), &session);
	if (session && !lock_one(name)) {
		CloseHandle(h);
		return -1;
	}
	return 0;
}

void plat_wait(int ms)
{
	HANDLE h[3], ipc = ipc_event();
	DWORD n = 0;

	if (ms > 10 && pc && !pcev)
		ms = 10;
	if (ipc)
		h[n++] = ipc;
	if (pcev)
		h[n++] = pcev;
	if (raw)
		h[n++] = hin;
	if (n)
		WaitForMultipleObjects(n, h, FALSE, (DWORD)ms);
	if (ipc)
		ResetEvent(ipc);        /* danach werden alle Verbindungen gelesen */
	if (n)
		return;
	Sleep((DWORD)ms);
}

unsigned long plat_ms(void)
{
	return GetTickCount();
}

int plat_stopped(void)
{
	return stop != 0;
}
