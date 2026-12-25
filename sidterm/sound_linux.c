/*
 * sound_linux.c - Ton unter Linux ueber aplay (ALSA), pw-cat oder pacat.
 * So bleibt SIDTERM ein statisches Programm. Fehlen alle, laeuft der Ton
 * stumm weiter.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "plat.h"
#include "sid.h"
#include "sound.h"

#define BLOCK (SID_RATE / 100)          /* 10 ms */

static pthread_mutex_t snd_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t snd_thread;
static volatile int snd_end;
static int snd_pipe = -1;
static pid_t snd_pid;
static void (*snd_fill)(short *, unsigned);

void snd_lock(void)
{
	pthread_mutex_lock(&snd_mutex);
}

void snd_unlock(void)
{
	pthread_mutex_unlock(&snd_mutex);
}

static void *snd_run(void *arg)
{
	short buf[BLOCK];
	unsigned long next = plat_ms();
	long wait;

	(void)arg;
	while (!snd_end) {
		snd_fill(buf, BLOCK);
		if (snd_pipe >= 0 && write(snd_pipe, buf, sizeof buf) < 0) {
			close(snd_pipe);
			snd_pipe = -1;
		}
		/* der Player nimmt nicht schneller ab, als er spielt; die Uhr
		   begrenzt nur, was sich in der Leitung staut */
		next += 10;
		wait = (long)(next - plat_ms());
		if (wait > 0)
			usleep((useconds_t)wait * 1000);
		else if (wait < -100)
			next = plat_ms();
	}
	return NULL;
}

int snd_start(void (*fill)(short *, unsigned))
{
	int p[2], nul;

	snd_fill = fill;
	signal(SIGPIPE, SIG_IGN);
	if (!pipe(p)) {
		fcntl(p[1], F_SETFD, FD_CLOEXEC);
		fcntl(p[1], F_SETPIPE_SZ, 4096);
		snd_pid = fork();
		if (!snd_pid) {
			setpgid(0, 0);          /* Strg-C trifft nur SIDTERM */
			dup2(p[0], 0);
			nul = open("/dev/null", O_WRONLY);
			dup2(nul, 1);
			dup2(nul, 2);
			execlp("aplay", "aplay", "-q", "-t", "raw", "-f", "S16_LE", "-r", "44100",
			       "-c", "1", "--buffer-time=60000", "-", (char *)NULL);
			execlp("pw-cat", "pw-cat", "-p", "--raw", "--format=s16", "--rate=44100",
			       "--channels=1", "--latency=40ms", "-", (char *)NULL);
			execlp("pacat", "pacat", "--format=s16le", "--rate=44100", "--channels=1",
			       "--latency-msec=40", (char *)NULL);
			_exit(1);
		}
		close(p[0]);
		snd_pipe = p[1];
	}
	return pthread_create(&snd_thread, NULL, snd_run, NULL) ? -1 : 0;
}

void snd_stop(void)
{
	snd_end = 1;
	pthread_join(snd_thread, NULL);
	if (snd_pipe >= 0)
		close(snd_pipe);
	if (snd_pid > 0)
		waitpid(snd_pid, NULL, 0);
}
