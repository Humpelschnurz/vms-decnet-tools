/*
 * sound_win.c - Ton unter Windows ueber waveOut.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <mmsystem.h>

#include "sid.h"
#include "sound.h"

#define BLOCK  (SID_RATE / 100)         /* 10 ms */
#define BLOCKS 5

static CRITICAL_SECTION snd_cs;
static int snd_cs_ok;
static HANDLE snd_thread, snd_event;
static volatile LONG snd_end;
static HWAVEOUT snd_out;
static WAVEHDR snd_hdr[BLOCKS];
static short snd_buf[BLOCKS][BLOCK];
static void (*snd_fill)(short *, unsigned);

void snd_lock(void)
{
	if (!snd_cs_ok) {
		InitializeCriticalSection(&snd_cs);     /* noch kein Tonfaden da */
		snd_cs_ok = 1;
	}
	EnterCriticalSection(&snd_cs);
}

void snd_unlock(void)
{
	LeaveCriticalSection(&snd_cs);
}

static DWORD WINAPI snd_run(LPVOID arg)
{
	int i;

	(void)arg;
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	while (!snd_out && !snd_end) {          /* ohne Geraet stumm weiter */
		snd_fill(snd_buf[0], BLOCK);
		Sleep(10);
	}
	while (!snd_end) {
		for (i = 0; i < BLOCKS; i++)
			if (!(snd_hdr[i].dwFlags & WHDR_INQUEUE)) {
				snd_fill(snd_buf[i], BLOCK);
				waveOutWrite(snd_out, &snd_hdr[i], sizeof snd_hdr[i]);
			}
		WaitForSingleObject(snd_event, 100);
	}
	return 0;
}

int snd_start(void (*fill)(short *, unsigned))
{
	WAVEFORMATEX f = { WAVE_FORMAT_PCM, 1, SID_RATE, SID_RATE * 2, 2, 16, 0 };
	int i;

	snd_fill = fill;
	snd_lock();                     /* legt die Sperre an */
	snd_unlock();
	snd_event = CreateEventA(NULL, FALSE, FALSE, NULL);
	if (waveOutOpen(&snd_out, WAVE_MAPPER, &f, (DWORD_PTR)snd_event, 0, CALLBACK_EVENT))
		snd_out = NULL;
	for (i = 0; snd_out && i < BLOCKS; i++) {
		snd_hdr[i].lpData = (LPSTR)snd_buf[i];
		snd_hdr[i].dwBufferLength = sizeof snd_buf[i];
		waveOutPrepareHeader(snd_out, &snd_hdr[i], sizeof snd_hdr[i]);
	}
	snd_thread = CreateThread(NULL, 0, snd_run, NULL, 0, NULL);
	return snd_thread ? 0 : -1;
}

void snd_stop(void)
{
	InterlockedExchange(&snd_end, 1);
	WaitForSingleObject(snd_thread, 1000);
	if (snd_out) {
		waveOutReset(snd_out);
		waveOutClose(snd_out);
	}
}
