/*
 * leds.c - the engine's revs, read where a game leaves them, for the rev
 * lights.
 *
 * DirectInput has no call for a wheel's lights, so a game that drives them
 * says its revs some other way. Two are read here: the Escape a Logitech SDK
 * title sends on the wheel's device, which reaches this proxy because it
 * wraps that device, and the shared memory Assetto Corsa and Competizione
 * publish. What they light is the daemon's question: the revs go to it as
 * they are. RESEARCH.md G16.
 *
 * The game's own thread pays for a copy of the Escape, which then goes on to
 * Wine as before. The revs are said to the daemon from a thread of this
 * file's own, every LEDS_MS, and only in a process that wrapped a G923 or a
 * G29. That thread shares the connection and its lock with the game's own
 * calls, so a game call can wait behind one round trip of revs, and without
 * -w behind the wheel's write when the daemon changes the strip. Neither has
 * been measured. It says nothing on a connection it did not find, because a
 * connection made here would be this process asking for the wheel, and a
 * launcher that once created the wheel's device would then ask on its own
 * schedule while the game was quiet and take it.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdio.h>
#include <string.h>

#include "proxy.h"
#include "t150/revs.h"

/* How often the revs are looked at, about a frame of a 50 Hz strip. */
#define LEDS_MS		20
/*
 * Revs older than this are no engine: an Escape not seen again, or a physics
 * block whose counter has not moved, which is also what a paused game does.
 */
#define FRESH_MS	500
/* Said again this often unchanged, so a wheel that lost them gets them. */
#define RESEND_MS	1000
/*
 * And no more often than this when they move, in steps of a REVS_STEPS-th
 * of the redline. The revs share the game's connection and its lock, so
 * every one said is a round trip a game call may wait behind, and a strip
 * of five lights has no use for each rpm. A bar's lights come on at whole
 * eighths of the redline, which are steps too, so none comes on late; shift
 * lights may, by up to one step.
 */
#define SEND_MS		40
#define REVS_STEPS	256u
/* A shared memory block not there is looked for this often. */
#define OPEN_MS		1000
/* And one that stopped moving is let go after this, for the next session. */
#define CLOSE_MS	5000
/* How many escapes that are not revs the log is told about. */
#define OTHER_MAX	16

static SRWLOCK esc_lock = SRWLOCK_INIT;
static struct t150_revs esc_revs;
static ULONGLONG esc_ms;	/* when esc_revs arrived, 0 for never */
static LONG esc_said;
static LONG other_seen;
static LONG started;

/* The bytes of an escape the log does not know, as far as is useful. */
static void
say_other(const DIEFFESCAPE *esc)
{
	char hex[3 * 32 + 1];
	const uint8_t *b = esc->lpvInBuffer;
	DWORD i, n;

	n = b != NULL ? esc->cbInBuffer : 0;
	if (n > 32)
		n = 32;
	hex[0] = '\0';
	for (i = 0; i < n; i++)
		(void)snprintf(hex + i * 3, sizeof(hex) - i * 3, " %02x", b[i]);

	t150_log("escape: command %lu, %lu in, %lu out:%s%s\n",
	    (unsigned long)esc->dwCommand, (unsigned long)esc->cbInBuffer,
	    (unsigned long)esc->cbOutBuffer, hex,
	    esc->cbInBuffer > n && b != NULL ? " ..." : "");
}

void
t150_leds_escape(const DIEFFESCAPE *esc)
{
	struct t150_revs r;

	/*
	 * Nothing until a wheel with lights has been wrapped and its thread
	 * started: a T150's game sends no revs anywhere, and reading or
	 * logging its escapes was work for nothing.
	 */
	if (started == 0 || esc == NULL || esc->dwSize != sizeof(*esc))
		return;

	if (t150_revs_from_escape(esc->dwCommand, esc->lpvInBuffer,
	    esc->cbInBuffer, &r) == 0) {
		AcquireSRWLockExclusive(&esc_lock);
		esc_revs = r;
		esc_ms = GetTickCount64();
		ReleaseSRWLockExclusive(&esc_lock);
		if (InterlockedExchange(&esc_said, 1) == 0)
			t150_log("the game sends its revs through Escape, "
			    "for the rev lights\n");
		return;
	}

	/*
	 * The first few of anything else, because which escapes a game sends,
	 * and what in, is only known for one game (RESEARCH.md G16), and a
	 * log from another is how the next one is learnt.
	 */
	if (InterlockedIncrement(&other_seen) <= OTHER_MAX)
		say_other(esc);
}

static int
escape_revs(ULONGLONG now, struct t150_revs *out)
{
	int ok;

	AcquireSRWLockShared(&esc_lock);
	/*
	 * now is read before the lock, so an escape that arrived in between is
	 * newer than it: that one is fresh, not a difference that wrapped.
	 */
	ok = esc_ms != 0 && (esc_ms >= now || now - esc_ms < FRESH_MS);
	if (ok)
		*out = esc_revs;
	ReleaseSRWLockShared(&esc_lock);

	return ok ? 0 : -1;
}

/*
 * Assetto Corsa's two blocks, held open while they move. Only this file's
 * thread touches it.
 */
struct ac_shm {
	HANDLE		 hphys, hstat;
	const uint8_t	*phys, *stat;
	SIZE_T		 plen, slen;
	ULONGLONG	 next_open_ms;
	int32_t		 packet;	/* the physics counter last read */
	ULONGLONG	 packet_ms;	/* when it last moved */
	int		 based;		/* packet has been read since opening */
	int		 moved;		/* it has moved since the blocks opened */
	int		 said;		/* the log has been told they exist */
};

static void
ac_close(struct ac_shm *a)
{
	if (a->phys != NULL)
		(void)UnmapViewOfFile(a->phys);
	if (a->stat != NULL)
		(void)UnmapViewOfFile(a->stat);
	if (a->hphys != NULL)
		(void)CloseHandle(a->hphys);
	if (a->hstat != NULL)
		(void)CloseHandle(a->hstat);
	a->hphys = a->hstat = NULL;
	a->phys = a->stat = NULL;
	a->plen = a->slen = 0;
}

/* How much of a view can be read, which is all of its pages. */
static SIZE_T
view_len(const void *p)
{
	MEMORY_BASIC_INFORMATION mbi;

	if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi))
		return 0;

	return mbi.RegionSize;
}

static int
ac_open(struct ac_shm *a, ULONGLONG now)
{
	if (now < a->next_open_ms)
		return -1;
	a->next_open_ms = now + OPEN_MS;

	a->hphys = OpenFileMappingA(FILE_MAP_READ, FALSE, T150_AC_PHYSICS_NAME);
	a->hstat = OpenFileMappingA(FILE_MAP_READ, FALSE, T150_AC_STATIC_NAME);
	if (a->hphys != NULL)
		a->phys = MapViewOfFile(a->hphys, FILE_MAP_READ, 0, 0, 0);
	if (a->hstat != NULL)
		a->stat = MapViewOfFile(a->hstat, FILE_MAP_READ, 0, 0, 0);
	if (a->phys == NULL || a->stat == NULL) {
		ac_close(a);
		return -1;
	}
	a->plen = view_len(a->phys);
	a->slen = view_len(a->stat);
	a->based = 0;
	a->moved = 0;
	a->packet_ms = now;
	/*
	 * Once for the process: a paused game is closed and found again every
	 * CLOSE_MS, and that is not news.
	 */
	if (!a->said)
		t150_log("found Assetto Corsa's shared memory, for the rev "
		    "lights\n");
	a->said = 1;

	return 0;
}

static int
ac_revs(struct ac_shm *a, ULONGLONG now, struct t150_revs *out)
{
	uint8_t phys[T150_AC_PHYSICS_LEN], stat[T150_AC_STATIC_LEN];
	struct t150_revs r;
	int32_t packet;
	int ok;

	if (a->phys == NULL && ac_open(a, now) != 0)
		return -1;

	/*
	 * Copied before they are read, since the game writes them while this
	 * runs: each field is then read once, and a block shorter than the
	 * copy is refused rather than read past.
	 */
	if (a->plen < sizeof(phys) || a->slen < sizeof(stat)) {
		ac_close(a);
		return -1;
	}
	memcpy(phys, a->phys, sizeof(phys));
	memcpy(stat, a->stat, sizeof(stat));
	/* A block that does not read is a counter that has not moved. */
	ok = t150_revs_from_ac(phys, sizeof(phys), stat, sizeof(stat), &r,
	    &packet) == 0;

	/* The first read is where the counter was, not a move. */
	if (ok && !a->based) {
		a->packet = packet;
		a->based = 1;
	} else if (ok && packet != a->packet) {
		a->packet = packet;
		a->packet_ms = now;
		a->moved = 1;
	}
	/* Let go, and not looked for again until OPEN_MS has passed. */
	if (now - a->packet_ms >= CLOSE_MS) {
		ac_close(a);
		a->next_open_ms = now + OPEN_MS;
		return -1;
	}
	/*
	 * Only once the counter has moved since the blocks were found, so a
	 * game sitting still is not taken for one revving where it stopped.
	 */
	if (!ok || !a->moved || now - a->packet_ms >= FRESH_MS)
		return -1;
	*out = r;

	return 0;
}

/* Which step of its redline an engine is at, 0 for no engine. */
static uint64_t
revs_step(const struct t150_revs *r)
{
	if (r->redline == 0)
		return 0;

	return (uint64_t)r->rpm * REVS_STEPS / r->redline;
}

/* Whether the revs have moved enough to be worth saying. */
static int
revs_moved(const struct t150_revs *a, const struct t150_revs *b)
{
	return a->first != b->first || a->redline != b->redline ||
	    revs_step(a) != revs_step(b);
}

static DWORD WINAPI
leds_main(LPVOID arg)
{
	struct ac_shm ac;
	struct t150_revs r, last;
	uint8_t payload[T150_PROTO_REVS_LEN];
	ULONGLONG now, last_ms = 0;
	unsigned int gen, last_gen = 0, refused_gen = 0;
	int up, ever = 0, rc;

	(void)arg;
	memset(&ac, 0, sizeof(ac));
	memset(&last, 0, sizeof(last));

	for (;;) {
		Sleep(LEDS_MS);

		gen = t150_client_state(&up);
		if (!up || gen == refused_gen)
			continue;

		now = GetTickCount64();
		if (escape_revs(now, &r) != 0 && ac_revs(&ac, now, &r) != 0) {
			/*
			 * No engine. Said as such once there has been one, so
			 * the strip goes dark, and never by a process that has
			 * had none to say.
			 */
			if (!ever)
				continue;
			memset(&r, 0, sizeof(r));
		}
		ever = 1;

		/*
		 * The same connection: said when they have moved a step and
		 * SEND_MS has passed, or once a second regardless. A new one
		 * is told at once.
		 */
		if (gen == last_gen) {
			if (now - last_ms < SEND_MS)
				continue;
			if (!revs_moved(&r, &last) && now - last_ms < RESEND_MS)
				continue;
		}

		if (t150_proto_pack_revs(payload, sizeof(payload), &r) == 0)
			continue;
		rc = t150_client_send(T150_OP_REVS, payload, sizeof(payload),
		    &gen);
		if (rc > 0) {
			/* An older daemon, which knows no REVS. */
			t150_log("the daemon takes no revs, so no rev lights "
			    "until it is updated\n");
			refused_gen = gen;
			continue;
		}
		if (rc < 0)
			continue;
		last = r;
		last_ms = now;
		last_gen = gen;
	}

	/* Not reached. */
	return 0;
}

/*
 * One thread for the process, for its life, like the keepalive: a DLL has no
 * teardown hook to stop it from. The caller has pinned the module.
 */
void
t150_leds_start(void)
{
	HANDLE th;

	if (InterlockedCompareExchange(&started, 1, 0) != 0)
		return;

	th = CreateThread(NULL, 0, leds_main, NULL, 0, NULL);
	if (th == NULL) {
		InterlockedExchange(&started, 0);
		return;
	}
	(void)CloseHandle(th);
}
