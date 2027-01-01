/*
 * con_win.c - Windows 10/11: Tastatur und Bildschirm in der Konsole.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "plat.h"
#include "keys.h"

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif

static HANDLE hin, hout;
static DWORD in_mode, out_mode;
static UINT out_cp;
static int raw, key_modes;
static volatile LONG stop;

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

void *con_event(void)
{
	return raw ? hin : NULL;
}

int con_line(char *buf, int max)
{
	return fgets(buf, max, stdin) ? 0 : -1;
}

const char *con_type(void)
{
	return NULL;
}

int con_sprites(void)
{
	return 0;
}

void con_title(const char *name)
{
	(void)name;
}

int con_connect(char *name, int max, int *lat)
{
	(void)name, (void)max, (void)lat;
	return 1;
}

int plat_stopped(void)
{
	return stop != 0;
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
