/*
 * leds_check - the proxy's rev lights thread, run with a fake clock.
 *
 * src/dll/leds.c is Windows code, and the only place the proxy runs is CI's
 * Windows job, which never drives this. So a copy of it is built here against
 * tests/winstub: a clock that moves only when the thread sleeps, a connection
 * that records what is said on it, and shared memory the test writes. The
 * thread runs for real and is let through one wake at a time, so every step
 * is in the order the test says.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "proxy.h"

#define LEDS_MS		20	/* as leds.c */

static int failures;

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int wakes_owed;		/* wakes the test has allowed */
static int parked;		/* the thread is asleep */

static ULONGLONG clk = 1000;
static int up = 1;
static unsigned int gen = 1;
static int send_rc;

#define MAX_SENT	4096
static struct t150_revs sent[MAX_SENT];
static int nsent;

static uint8_t phys[4096], stat_[4096];
static int ac_present;
static int opens, maps, unmaps;

static LPTHREAD_START_ROUTINE thread_fn;
static int threads;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

ULONGLONG WINAPI
GetTickCount64(void)
{
	return clk;
}

/* Park until the test allows a wake, then move the clock. */
void WINAPI
Sleep(DWORD ms)
{
	pthread_mutex_lock(&mtx);
	parked = 1;
	pthread_cond_broadcast(&cv);
	while (wakes_owed == 0)
		pthread_cond_wait(&cv, &mtx);
	wakes_owed--;
	parked = 0;
	clk += ms;
	pthread_mutex_unlock(&mtx);
}

/* Let the thread wake n times, and wait until it sleeps again. */
static void
run(int n)
{
	while (n-- > 0) {
		pthread_mutex_lock(&mtx);
		wakes_owed++;
		pthread_cond_broadcast(&cv);
		while (wakes_owed != 0 || !parked)
			pthread_cond_wait(&cv, &mtx);
		pthread_mutex_unlock(&mtx);
	}
}

HANDLE WINAPI
OpenFileMappingA(DWORD acc, WINBOOL inherit, LPCSTR name)
{
	(void)acc;
	(void)inherit;
	opens++;
	if (!ac_present)
		return NULL;
	if (strcmp(name, T150_AC_PHYSICS_NAME) == 0)
		return phys;
	if (strcmp(name, T150_AC_STATIC_NAME) == 0)
		return stat_;
	return NULL;
}

LPVOID WINAPI
MapViewOfFile(HANDLE h, DWORD acc, DWORD hi, DWORD lo, SIZE_T n)
{
	(void)acc;
	(void)hi;
	(void)lo;
	(void)n;
	maps++;
	return h;
}

WINBOOL WINAPI
UnmapViewOfFile(LPCVOID p)
{
	(void)p;
	unmaps++;
	return 1;
}

WINBOOL WINAPI
CloseHandle(HANDLE h)
{
	(void)h;
	return 1;
}

/* Both blocks are a page, which is what a real view rounds up to. */
SIZE_T WINAPI
VirtualQuery(LPCVOID p, PMEMORY_BASIC_INFORMATION m, SIZE_T n)
{
	(void)p;
	memset(m, 0, sizeof(*m));
	m->RegionSize = sizeof(phys);
	return n;
}

HANDLE WINAPI
CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stack, LPTHREAD_START_ROUTINE f,
    LPVOID arg, DWORD flags, LPDWORD id)
{
	(void)sa;
	(void)stack;
	(void)arg;
	(void)flags;
	(void)id;
	thread_fn = f;
	threads++;
	return &thread_fn;
}

unsigned int
t150_client_state(int *online)
{
	*online = up;
	return gen;
}

int
t150_client_send(uint8_t op, const void *payload, size_t len,
    unsigned int *g)
{
	*g = gen;
	if (op != T150_OP_REVS)
		fail("the thread said something other than revs");
	if (send_rc != 0)
		return send_rc;
	if (nsent >= MAX_SENT ||
	    t150_proto_unpack_revs(payload, len, &sent[nsent]) != 0) {
		fail("the revs did not unpack");
		return -1;
	}
	nsent++;
	return 0;
}

void
t150_log(const char *fmt, ...)
{
	(void)fmt;
}

static void
put_u32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v & 0xff);
	b[1] = (uint8_t)((v >> 8) & 0xff);
	b[2] = (uint8_t)((v >> 16) & 0xff);
	b[3] = (uint8_t)((v >> 24) & 0xff);
}

/* The game's Escape, as RESEARCH.md G16 has it. */
static void
escape_as(float rpm, float first, float red, DWORD size, DWORD command)
{
	uint8_t b[T150_REVS_ESCAPE_LEN];
	DIEFFESCAPE e;

	put_u32(b, T150_REVS_ESCAPE_LEN);
	put_u32(b + 4, 1);
	memcpy(b + 8, &rpm, sizeof(rpm));
	memcpy(b + 12, &first, sizeof(first));
	memcpy(b + 16, &red, sizeof(red));

	memset(&e, 0, sizeof(e));
	e.dwSize = size;
	e.dwCommand = command;
	e.lpvInBuffer = b;
	e.cbInBuffer = sizeof(b);
	t150_leds_escape(&e);
}

static void
escape(float rpm, float first, float red)
{
	escape_as(rpm, first, red, sizeof(DIEFFESCAPE), 0);
}

/* An engine held at rpm, the escape said again before each wake. */
static void
hold(float rpm, float first, float red, int wakes)
{
	while (wakes-- > 0) {
		escape(rpm, first, red);
		run(1);
	}
}

static const struct t150_revs *
last(void)
{
	static const struct t150_revs none;

	return nsent > 0 ? &sent[nsent - 1] : &none;
}

static void
ac_blocks(int32_t packet, int32_t rpms, int32_t max)
{
	memset(stat_, 0, sizeof(stat_));
	stat_[0] = '1';
	stat_[2] = '.';
	stat_[4] = '7';
	put_u32(stat_ + 412, (uint32_t)max);
	put_u32(phys + 20, (uint32_t)rpms);
	put_u32(phys, (uint32_t)packet);
}

static void *
thread_main(void *arg)
{
	(void)arg;
	(void)thread_fn(NULL);
	return NULL;
}

static void
test_start(void)
{
	pthread_t th;

	/*
	 * Revs before any wheel with lights was wrapped are not taken: a
	 * T150's process never starts the thread, and its escapes go by.
	 */
	escape(5000, 4000, 6000);
	t150_leds_start();
	t150_leds_start();
	if (threads != 1 || thread_fn == NULL) {
		fail("the thread was not started exactly once");
		return;
	}
	if (pthread_create(&th, NULL, thread_main, NULL) != 0) {
		fail("cannot run the thread");
		return;
	}
	(void)pthread_detach(th);
	/* Until it first sleeps. */
	pthread_mutex_lock(&mtx);
	while (!parked)
		pthread_cond_wait(&cv, &mtx);
	pthread_mutex_unlock(&mtx);

	run(1);
	if (nsent != 0)
		fail("revs from before the thread started were taken");
	/* That wake looked for the shared memory; the next test counts. */
	opens = 0;
}

static void
test_quiet_until_there_is_an_engine(void)
{
	/* Offline for longer than an escape stays fresh. */
	up = 0;
	escape(5000, 4000, 6000);
	run(30);
	if (nsent != 0 || opens != 0)
		fail("an offline proxy said revs or looked for shared memory");

	up = 1;
	run(50);
	if (nsent != 0)
		fail("a process that never had an engine said one");
}

static void
test_escape(void)
{
	int n;

	escape(5000, 4000, 6000);
	run(1);
	if (nsent != 1 || last()->rpm != 5000 || last()->first != 4000 ||
	    last()->redline != 6000)
		fail("the escape's revs were not said at the next wake");

	hold(5000, 4000, 6000, 10);
	if (nsent != 1)
		fail("unchanged revs were said again at once");
	hold(5000, 4000, 6000, 1000 / LEDS_MS);
	if (nsent != 2)
		fail("unchanged revs were not said again after a second");

	escape(5500, 4000, 6000);
	run(1);
	if (nsent != 3 || last()->rpm != 5500)
		fail("changed revs were not said");

	/*
	 * An escape stamped after the thread read its clock, as one from the
	 * game's thread can be: newer than now, which is fresh.
	 */
	clk += 3 * LEDS_MS;
	escape(5500, 4000, 6000);
	clk -= 3 * LEDS_MS;
	run(1);
	if (last()->redline == 0)
		fail("an escape newer than the thread's clock was taken as stale");
	if (nsent != 3)
		fail("an escape newer than the clock was said again");

	n = nsent;
	escape_as(5900, 4000, 6000, 12, 0);
	run(1);
	escape_as(900, 0, 0, sizeof(DIEFFESCAPE), 5);
	run(1);
	if (nsent != n)
		fail("an escape of the wrong size or command was read");

	/* Gone stale: dark once, then dark each second. */
	run(30);
	if (nsent != n + 1 || last()->redline != 0)
		fail("a stale escape did not go dark");
	run(10);
	if (nsent != n + 1)
		fail("dark was said again at once");
	run(1000 / LEDS_MS);
	if (nsent != n + 2 || last()->redline != 0)
		fail("dark was not said again after a second");
}

static void
test_assetto_corsa(void)
{
	int i, n, maps0, unmaps0, opens0;

	ac_blocks(7, 6000, 8000);
	ac_present = 1;
	maps0 = maps;
	n = nsent;
	run(1000 / LEDS_MS + 1);
	if (maps != maps0 + 2)
		fail("Assetto Corsa's blocks were not opened within a second");
	for (i = n; i < nsent; i++)
		if (sent[i].redline != 0)
			fail("a counter that never moved was believed");

	n = nsent;
	put_u32(phys, 8);
	run(1);
	if (nsent != n + 1 || last()->rpm != 6000 || last()->redline != 8000 ||
	    last()->first != 0)
		fail("Assetto Corsa's revs were not said once it moved");
	/* Two wakes from here on: no more often than every 40 ms. */
	put_u32(phys, 9);
	put_u32(phys + 20, 7000);
	run(2);
	if (last()->rpm != 7000)
		fail("Assetto Corsa's revs were not followed");

	/*
	 * A block that stops reading while its last move is fresh gives no
	 * revs at all, rather than whatever was in the buffer.
	 */
	stat_[2] = 0;
	run(2);
	if (last()->redline != 0)
		fail("a block that no longer reads still gave revs");
	stat_[2] = '.';
	put_u32(phys, 99);
	run(2);
	if (last()->rpm != 7000)
		fail("a block that reads again was not followed");

	/* An escape wins while it is fresh, and the blocks after it. */
	put_u32(phys, 10);
	escape(3000, 2000, 4000);
	run(2);
	if (last()->rpm != 3000 || last()->redline != 4000)
		fail("a fresh escape did not win over the shared memory");
	for (i = 0; i < 30; i++) {
		put_u32(phys, (uint32_t)(11 + i));
		run(1);
	}
	if (last()->rpm != 7000 || last()->redline != 8000)
		fail("the shared memory did not take over from a stale escape");

	/* Frozen: dark after half a second, let go after five. */
	unmaps0 = unmaps;
	run(30);
	if (last()->redline != 0)
		fail("a frozen counter did not go dark");
	for (i = 30; i < 5000 / LEDS_MS + 5 && unmaps == unmaps0; i++)
		run(1);
	if (unmaps != unmaps0 + 2 || i < 5000 / LEDS_MS - 30)
		fail("blocks frozen for five seconds were not let go then");

	/* Not looked for again for a second, then once a second. */
	ac_present = 0;
	opens0 = opens;
	run(1000 / LEDS_MS - 2);
	if (opens != opens0)
		fail("blocks just let go were looked for again at once");
	run(3000 / LEDS_MS);
	if (opens - opens0 < 2 * 2 || opens - opens0 > 2 * 4)
		fail("missing blocks were not looked for once a second");

	/* A static block that is not UTF-16 lights nothing. */
	ac_present = 1;
	ac_blocks(100, 6000, 8000);
	stat_[2] = 0;
	n = nsent;
	for (i = 0; i < 100; i++) {
		put_u32(phys, (uint32_t)(101 + i));
		run(1);
	}
	for (i = n; i < nsent; i++)
		if (sent[i].redline != 0)
			fail("a static block that is not UTF-16 was read");
	ac_present = 0;
}

static void
test_connection(void)
{
	int n;

	/* An older daemon refuses: nothing more on that connection. */
	send_rc = 1;
	escape(5000, 4000, 6000);
	run(1);
	send_rc = 0;
	n = nsent;
	hold(5000, 4000, 6000, 2000 / LEDS_MS);
	if (nsent != n)
		fail("a daemon that refused the revs was told them again");
	gen++;
	hold(5000, 4000, 6000, 1);
	if (nsent != n + 1)
		fail("a new connection was not told the revs");

	/* A send that fails is tried again at the next wake. */
	send_rc = -1;
	hold(5100, 4000, 6000, 1);
	send_rc = 0;
	n = nsent;
	hold(5100, 4000, 6000, 1);
	if (nsent != n + 1 || last()->rpm != 5100)
		fail("a failed send was not tried again");

	/* Reconnected with the same revs: said at once. */
	gen++;
	n = nsent;
	hold(5100, 4000, 6000, 1);
	if (nsent != n + 1)
		fail("a reconnected daemon was not told the revs at once");

	/*
	 * Revs moving a step every wake are said every other wake, 40 ms, and
	 * revs creeping by one rpm a wake once a step, a 256th of the redline.
	 */
	n = nsent;
	for (int i = 0; i < 200; i++)
		hold((float)(3000 + 100 * i), 2000, 30000, 1);
	if (nsent - n < 95 || nsent - n > 101)
		fail("revs moving fast were not said every 40 ms");
	n = nsent;
	for (int i = 0; i < 512; i++)
		hold((float)(4000 + i), 2000, 9000, 1);
	if (nsent - n < 12 || nsent - n > 17)
		fail("revs creeping by one rpm were not said once a step");
}

int
main(void)
{
	test_start();
	if (failures == 0) {
		test_quiet_until_there_is_an_engine();
		test_escape();
		test_assetto_corsa();
		test_connection();
	}

	if (failures != 0) {
		fprintf(stderr, "leds_check: %d failure(s)\n", failures);
		return 1;
	}

	printf("leds_check: ok\n");
	return 0;
}
