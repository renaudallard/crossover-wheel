/*
 * daemon_check - what the daemon does with a frame.
 *
 * The session takes the current time as an argument rather than reading a
 * clock, so the watchdog and the ramp slicer can be driven through
 * simulated time and checked exactly, instead of by sleeping and hoping.
 *
 * Every expected packet here is a byte string from docs/PROTOCOL.md, so a
 * failure means either the session picked the wrong packet or the encoder
 * built it wrongly, and the two are easy to tell apart.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "t150/g29.h"
#include "t150/proto.h"
#include "t150/t150.h"	/* the rotation bounds the daemon advertises */
#include "t150d.h"

#define TOKEN	"0123456789abcdef0123456789abcdef"

static int failures;
static char *logbuf;
static size_t loglen;
static size_t consumed;
static FILE *logfp;
static struct t150_backend be;
static struct t150_session sess;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

/*
 * Compare everything written since the last call. The stream is never
 * rewound: a memory stream keeps whatever it had beyond the seek point, so
 * rewinding would leave the tail of a long line behind a short one and the
 * comparisons would drift.
 */
static void
expect_log(const char *what, const char *want)
{
	const char *tail;

	(void)fflush(logfp);
	tail = logbuf + consumed;

	if (strcmp(tail, want) != 0) {
		fprintf(stderr, "FAIL %s\n  want: %s  got:  %s", what,
		    want[0] == '\0' ? "(nothing)\n" : want,
		    tail[0] == '\0' ? "(nothing)\n" : tail);
		failures++;
	}

	consumed = loglen;
}

/*
 * Whether a packet appears anywhere since the last comparison, for a test
 * that cares that something was sent rather than exactly what surrounded it.
 * Consumes the log like expect_log does.
 */
static int
log_contains(const char *want)
{
	int found;

	(void)fflush(logfp);
	found = strstr(logbuf + consumed, want) != NULL;
	consumed = loglen;

	return found;
}

/* Ignore whatever the setup for a test wrote, without asserting anything. */
static void
drain_log(void)
{
	(void)fflush(logfp);
	consumed = loglen;
}

/* The same on a session of the caller's choosing, for the handover tests. */
static void
frame_on(struct t150_session *s, uint8_t op, const uint8_t *payload, size_t len,
    uint64_t now, uint8_t want_op, enum t150_proto_err want_err)
{
	struct t150_reply rep;

	memset(&rep, 0, sizeof(rep));
	(void)t150_session_frame(s, op, payload, len, now, &rep);

	if (rep.op != want_op) {
		fprintf(stderr, "FAIL op %u: wanted reply %u, got %u\n", op,
		    want_op, rep.op);
		failures++;
		return;
	}
	if (want_op == T150_OP_ERROR && rep.payload[0] != (uint8_t)want_err) {
		fprintf(stderr, "FAIL op %u: wanted error %u, got %u\n", op,
		    (unsigned)want_err, rep.payload[0]);
		failures++;
	}
}

static void
frame(uint8_t op, const uint8_t *payload, size_t len, uint64_t now,
    uint8_t want_op, enum t150_proto_err want_err)
{
	struct t150_reply rep;

	memset(&rep, 0, sizeof(rep));
	(void)t150_session_frame(&sess, op, payload, len, now, &rep);

	if (rep.op != want_op) {
		fprintf(stderr, "FAIL op %u: wanted reply %u, got %u\n", op,
		    want_op, rep.op);
		failures++;
		return;
	}
	if (want_op == T150_OP_ERROR && rep.payload[0] != (uint8_t)want_err) {
		fprintf(stderr, "FAIL op %u: wanted error %u, got %u\n", op,
		    (unsigned)want_err, rep.payload[0]);
		failures++;
	}
}

/*
 * Run the emitter. An upload only sets what the slot should hold, so every
 * test that expects packets from one has to say when the daemon got round to
 * sending them, and every test that expects none has to prove the frame
 * itself was silent. Both halves are asserted, because expect_log("") also
 * passes for a test that simply forgot to tick.
 */
static unsigned int
tick(uint64_t now)
{
	return t150_session_tick(&sess, now);
}

static void
hello(uint64_t now)
{
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, now,
	    T150_OP_OK, T150_ERR_NONE);
	/*
	 * A successful hello opens the wheel's input and states the device
	 * settings a client inherits, which every test after this one would
	 * otherwise have to account for. The packets themselves are checked by
	 * test_handshake and test_hello_states_the_settings.
	 */
	expect_log("hello opens the wheel's input and sets the gain",
	    "write 2: 42 04\n"
	    "write 2: 43 80\n");
}

static size_t
pack(uint8_t *buf, const struct t150_effect *ef)
{
	return t150_proto_pack_effect(buf, T150_PROTO_EFFECT_LEN, ef);
}

static void
put_u32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v & 0xff);
	b[1] = (uint8_t)((v >> 8) & 0xff);
	b[2] = (uint8_t)((v >> 16) & 0xff);
	b[3] = (uint8_t)((v >> 24) & 0xff);
}

static void
reset_session(void)
{
	/*
	 * t150_session_init agrees with the backend itself now, which is what
	 * a session opened against a daemon that has just acquired the wheel
	 * does. Tests that want a re-acquire bump be.epoch themselves.
	 */
	t150_session_init(&sess, &be, TOKEN);
	(void)fflush(logfp);
	consumed = loglen;
}

static void
test_handshake(void)
{
	reset_session();

	/* Nothing is accepted before the token, not even a keepalive. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 0, T150_OP_ERROR, T150_ERR_BAD_TOKEN);
	frame(T150_OP_HELLO, (const uint8_t *)"wrong", 5, 0, T150_OP_ERROR,
	    T150_ERR_BAD_TOKEN);
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN - 1, 0,
	    T150_OP_ERROR, T150_ERR_BAD_TOKEN);
	expect_log("handshake writes nothing", "");

	hello(0);
	frame(T150_OP_KEEPALIVE, NULL, 0, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("a good handshake writes nothing either", "");

	/* An operation nobody has defined is refused, not guessed at. */
	frame(99, NULL, 0, 0, T150_OP_ERROR, T150_ERR_UNSUPPORTED);
}

/*
 * A client is using the wheel while it sends anything other than keepalives,
 * and for T150_IN_USE_MS after. The daemon refuses a newcomer's HELLO while
 * it is, so a launcher or the controller panel cannot take the wheel from a
 * game in the middle of a race; a keepalive alone must not count, or a
 * client that has stopped driving would hold the wheel for as long as its
 * process lives.
 */
static void
test_in_use(void)
{
	struct t150_reply rep;
	uint8_t arg[4];

	reset_session();
	if (t150_session_in_use(&sess, 0))
		fail("a client that has not said hello is using the wheel");
	hello(0);
	if (t150_session_in_use(&sess, 0))
		fail("a hello alone counts as using the wheel");

	put_u32(arg, 10000);
	frame(T150_OP_SET_GAIN, arg, 4, 100, T150_OP_OK, T150_ERR_NONE);
	drain_log();
	if (!t150_session_in_use(&sess, 100 + T150_IN_USE_MS - 1))
		fail("a client that has just set the gain is not using the "
		    "wheel");
	if (t150_session_in_use(&sess, 100 + T150_IN_USE_MS))
		fail("a client quiet for T150_IN_USE_MS is still using the "
		    "wheel");

	frame(T150_OP_KEEPALIVE, NULL, 0, 100 + T150_IN_USE_MS, T150_OP_OK,
	    T150_ERR_NONE);
	if (t150_session_in_use(&sess, 100 + T150_IN_USE_MS))
		fail("a keepalive counts as using the wheel");

	memset(&rep, 0, sizeof(rep));
	t150_session_refuse(&sess, 1234, &rep);
	if (rep.op != T150_OP_ERROR || rep.len != 2 ||
	    rep.payload[0] != (uint8_t)T150_ERR_DEVICE_SEIZED)
		fail("a refused hello is not answered DEVICE_SEIZED");
	expect_log("refusing a hello writes nothing to the wheel", "");
}

static void
test_settings(void)
{
	uint8_t arg[4];

	reset_session();
	hello(0);

	put_u32(arg, 10000);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("autocenter on is strength then enable",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	/*
	 * Off is the force, not the enable flag. Clearing 0x04 alone leaves
	 * the wheel gripped, which is the mistake that cost this project six
	 * hardware sessions and which used to live in this code path.
	 */
	expect_log("autocenter off releases the force, not just the flag",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/* Half gain is 0x40: the wire's full scale is 0x80, not 0xff. */
	put_u32(arg, 5000);
	frame(T150_OP_SET_GAIN, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("gain", "write 2: 43 40\n");

	put_u32(arg, 900);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("range", "write 4: 40 11 55 d5\n");

	/* A truncated payload is a frame error, not a zero argument. */
	frame(T150_OP_SET_GAIN, arg, 3, 0, T150_OP_ERROR, T150_ERR_BAD_FRAME);
}

static void
test_upload_and_play(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.slot = 0;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	expect_log("an upload writes nothing by itself", "");
	(void)tick(0);
	expect_log("a constant uploads as three packets",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");

	/* The same effect again is already on the wheel and costs nothing. */
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 1, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(T150_EMIT_MS + 1);
	expect_log("re-uploading an unchanged effect is silent", "");

	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("start", "write 4: 41 00 41 01\n");

	frame(T150_OP_EFFECT_STOP, start, 1, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("stop", "write 4: 41 00 00 01\n");

	/* Stopping twice does not write twice: it is already stopped. */
	frame(T150_OP_EFFECT_STOP, start, 1, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("a second stop is silent", "");

	/* A slot nobody uploaded to cannot be played. */
	start[0] = 5;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);
	start[0] = T150_SLOT_MAX;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);

	/* Nor can an effect be uploaded to one. */
	ef.slot = T150_SLOT_MAX;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);
	expect_log("a bad slot writes nothing", "");
}

static void
test_gain_folding(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	/*
	 * The wheel has one device gain and no per-effect gain, so a
	 * per-effect gain has to be folded into the magnitude before the
	 * effect is encoded. Half gain on a full magnitude is half force.
	 */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = 5000;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	expect_log("the upload itself is silent", "");
	(void)tick(0);
	expect_log("per-effect gain is folded into the magnitude",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 20\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

static void
test_downgrade(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	/* Square has its own type code, 0x4020, and is sent as itself. */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SQUARE;
	ef.slot = 1;
	ef.duration = 2000000;
	ef.gain = T150_DI_MAX;
	ef.u.periodic.magnitude = 10000;
	ef.u.periodic.period = 20000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	expect_log("the upload itself is silent", "");
	(void)tick(0);
	expect_log("square is sent as a square",
	    "write 9: 02 38 00 00 00 00 00 00 00\n"
	    "write 8: 04 2a 00 7f 00 00 14 00\n"
	    "write 15: 01 01 20 40 d0 07 00 00 00 2a 00 38 00 00 00\n");
}

static void
test_ramp(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	/*
	 * A ramp is not in the protocol either. It goes out as a constant
	 * that the daemon re-computes as it slides, so the first tick carries
	 * the start value and the later ones carry the rest. Each of those is
	 * the full set of three packets, because any difference sends the set.
	 */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 2;
	ef.duration = 1000000;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = 0;
	ef.u.ramp.end = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	expect_log("the upload itself is silent", "");
	(void)tick(0);
	expect_log("a ramp uploads as a constant at its start value",
	    "write 9: 02 54 00 00 00 00 00 00 00\n"
	    "write 4: 03 46 00 00\n"
	    "write 15: 01 02 00 40 e8 03 00 00 00 46 00 54 00 00 00\n");

	start[0] = 2;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 1000, T150_OP_OK, T150_ERR_NONE);
	expect_log("ramp start", "write 4: 41 02 41 01\n");

	/*
	 * Keepalives between the ticks, because a real client sends them and
	 * because without one the watchdog would fire in the middle of the
	 * slide and this would be testing the wrong thing.
	 */
	frame(T150_OP_KEEPALIVE, NULL, 0, 1500, T150_OP_OK, T150_ERR_NONE);

	/* Halfway along, the level is halfway between the two ends. */
	(void)tick(1500);
	expect_log("a ramp slides: the level, then the re-play",
	    "write 4: 03 46 00 20\n"
	    "write 4: 41 02 41 01\n");

	/*
	 * Past its own end the daemon stops it rather than leaving that to the
	 * wheel, and nothing is re-played.
	 *
	 * The wheel is given a length in its commit and does end the effect by
	 * itself, but the re-play above is understood to restart that
	 * countdown, so an effect whose level kept moving would finish one
	 * whole duration after the last re-play rather than after its own
	 * start. Ending it where the game asked is right whether or not a play
	 * restarts anything: see t150_session_tick.
	 */
	frame(T150_OP_KEEPALIVE, NULL, 0, 2500, T150_OP_OK, T150_ERR_NONE);
	(void)tick(2500);
	expect_log("a ramp that has run its course is stopped",
	    "write 4: 41 02 00 01\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 2600, T150_OP_OK, T150_ERR_NONE);
	(void)tick(2600);
	expect_log("and stays stopped, writing nothing further", "");
}

static void
test_watchdog(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];
	unsigned int next;

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	/* Still inside the window, so nothing happens. */
	next = t150_session_tick(&sess, 100 + T150_WATCHDOG_MS - 1);
	expect_log("the watchdog waits", "");
	if (next == 0 || next >= T150_WATCHDOG_MS)
		fail("the watchdog asked to be called back at the wrong time");

	/*
	 * Silence for the whole window is treated as a fault, whether or not
	 * the socket is still open: a crashed game sends no reset, and the
	 * wheel would otherwise hold the last force it was given.
	 */
	(void)t150_session_tick(&sess, 100 + T150_WATCHDOG_MS);
	expect_log("the watchdog stops the effect and releases the wheel",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/* Having fired, it does not keep firing. */
	(void)t150_session_tick(&sess, 100 + 10 * T150_WATCHDOG_MS);
	expect_log("the watchdog fires once", "");
}

/*
 * A per-effect gain has to reach everything the effect pushes with, not just
 * the magnitude. A condition's coefficients are its slope and the
 * saturations only cap it, so scaling the caps alone left the wheel pushing
 * at full rate everywhere below them.
 */
static void
test_gain_reaches_conditions(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX / 2;
	ef.u.condition.pos_coeff = 10000;
	ef.u.condition.neg_coeff = -10000;
	ef.u.condition.pos_saturation = 10000;
	ef.u.condition.neg_saturation = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	expect_log("the upload itself is silent", "");
	(void)tick(100);

	/*
	 * Half gain, so the coefficients land at half of 100 and the
	 * saturations at half of the spring's 0x54 maximum.
	 */
	expect_log("half gain halves a spring's slope as well as its cap",
	    "write 11: 05 1c 00 00 00 00 00 00 00 46 54\n"
	    "write 11: 05 0e 00 32 ce 00 00 00 00 2a 2a\n"
	    "write 15: 01 00 40 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

/*
 * No client that goes closes the wheel's input, however it went. Only the
 * daemon does, on its own way out.
 */
static void
test_session_end_leaves_the_input_open(void)
{
	reset_session();
	hello(0);
	drain_log();

	/*
	 * The daemon still holds the wheel, so it still holds its input open.
	 * Closing it here rested the pedals at firmware maximum, and the next
	 * game to enumerate the wheel calibrated them fully pressed.
	 */
	t150_session_end(&sess, "test");
	expect_log("ending a session releases the wheel but not its input",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/* Nor does the watchdog: a quiet client may yet come back. */
	reset_session();
	hello(0);
	drain_log();
	(void)t150_session_tick(&sess, T150_WATCHDOG_MS);
	expect_log("the watchdog leaves the input open",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/* A goodbye is the graceful way out and ends the same way. */
	reset_session();
	hello(0);
	frame(T150_OP_BYE, NULL, 0, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();
	t150_session_end(&sess, "test");
	expect_log("a goodbye releases the wheel and leaves the input open",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/*
	 * The daemon leaving is the one moment the input is closed, and it is
	 * closed unconditionally: the backend opens it on its own account too,
	 * so the last thing said is the safe state outright.
	 */
	reset_session();
	hello(0);
	drain_log();
	t150_session_shutdown(&sess, "test");
	expect_log("shutting down closes the wheel's input",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n"
	    "write 2: 42 00\n");

	/*
	 * A connection that never said hello never had the wheel's input
	 * opened for it and never sent anything to render, so there is
	 * nothing of its doing to undo. Any local process can open the port,
	 * and doing so must not reach the hardware.
	 */
	reset_session();
	drain_log();
	t150_session_end(&sess, "test");
	expect_log("a client that never said hello leaves the wheel alone", "");

	/* A rejected hello is no hello: same silence. */
	reset_session();
	frame(T150_OP_HELLO, (const uint8_t *)"wrongwrongwrongwrongwrongwrong12",
	    T150_TOKEN_LEN, 0, T150_OP_ERROR, T150_ERR_BAD_TOKEN);
	drain_log();
	t150_session_end(&sess, "test");
	expect_log("a rejected hello leaves the wheel alone", "");
}

/*
 * DISFFC_STOPALL must stop without releasing, or a game that pauses cannot
 * start its effects again afterwards.
 */
static void
test_stop_all_keeps_slots(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	frame(T150_OP_STOP_ALL, NULL, 0, 110, T150_OP_OK, T150_ERR_NONE);
	expect_log("stop all stops the effect", "write 4: 41 00 00 01\n");

	/* The slot survives, so the same effect starts again. */
	frame(T150_OP_EFFECT_START, start, 2, 120, T150_OP_OK, T150_ERR_NONE);
	expect_log("and the slot is still loaded", "write 4: 41 00 41 01\n");

	/* A reset, by contrast, releases it. */
	frame(T150_OP_RESET, NULL, 0, 130, T150_OP_OK, T150_ERR_NONE);
	drain_log();
	frame(T150_OP_EFFECT_START, start, 2, 140, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);
}

/*
 * Updating a force that is already playing is the commonest thing a racing
 * game does, and the slot used to be wiped clean by it, taking the playing
 * flag with it. Nothing stops the effect on the wheel when a slot is
 * re-uploaded, so the watchdog then had no reason to send a stop and the
 * wheel kept pushing after the game died.
 */
static void
test_reupload_keeps_playing(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);

	/* The game changes the force without stopping it first. */
	ef.u.constant.magnitude = 5000;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 200, T150_OP_OK,
	    T150_ERR_NONE);
	drain_log();

	(void)t150_session_tick(&sess, 200 + T150_WATCHDOG_MS);
	expect_log("the watchdog still stops an effect that was re-uploaded",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");
}

static void
test_panic_paths(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	/* A reset stops and releases effects but leaves the autocenter, which
	 * the game owns separately. */
	frame(T150_OP_RESET, NULL, 0, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("reset stops the effect only", "write 4: 41 00 00 01\n");

	/* Goodbye is the graceful version, and does release the wheel. */
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();
	frame(T150_OP_BYE, NULL, 0, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("goodbye leaves the wheel limp",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");
}

/* ------------------------------------------------------------------ */
/* The emitter: what is coalesced, what is not, and what it costs. */

/* Fill a plain infinite constant, which is what most of these need. */
static void
constant(struct t150_effect *ef, uint8_t slot, int32_t magnitude)
{
	memset(ef, 0, sizeof(*ef));
	ef->kind = T150_EFFECT_CONSTANT;
	ef->slot = slot;
	ef->duration = T150_DURATION_INFINITE;
	ef->direction = 9000;
	ef->gain = T150_DI_MAX;
	ef->u.constant.magnitude = magnitude;
}

static void
upload_at(struct t150_effect *ef, uint64_t now)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, ef), now, T150_OP_OK,
	    T150_ERR_NONE);
}

/*
 * A change too small to reach the wire is not a change. The constant's level
 * is one signed byte, so sixty four DirectInput magnitudes share each value,
 * and a comparison of effect structs rather than of encoded bytes would send
 * a packet the wheel cannot tell from the one it already has.
 */
static void
test_subwire_change_is_silent(void)
{
	struct t150_effect ef;

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	ef.u.constant.magnitude = 9990;
	upload_at(&ef, 10);
	(void)tick(10);
	expect_log("a magnitude that encodes to the same byte is silent", "");

	/* One that does reach the wire still goes. */
	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 20);
	(void)tick(20);
	expect_log("a magnitude that does reach the wire is sent, alone",
	    "write 4: 03 0e 00 20\n");
}

/*
 * A stop cancels whatever was waiting for that slot. Nothing establishes that
 * a parameter packet is inert on a stopped slot, and a pass firing just after
 * a stop would be asking that of a wheel someone is holding.
 */
static void
test_stop_drops_pending_state(void)
{
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 1);
	frame(T150_OP_EFFECT_STOP, start, 1, 2, T150_OP_OK, T150_ERR_NONE);
	expect_log("the stop itself goes out at once", "write 4: 41 00 00 01\n");

	(void)tick(2 + T150_EMIT_MS);
	expect_log("and nothing follows it to a stopped slot", "");
}

/*
 * The emitter is a floor on the interval between passes, not a timer. With
 * nothing to send it must arm nothing, or the daemon would wake 250 times a
 * second to discover there is no work.
 */
static void
test_idle_tick_returns_the_watchdog(void)
{
	struct t150_effect ef;
	unsigned int wait;

	reset_session();
	hello(0);

	wait = tick(0);
	if (wait != T150_WATCHDOG_MS)
		fail("an idle tick sleeps until the watchdog");

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	wait = tick(1);
	if (wait <= T150_EMIT_MS)
		fail("a tick with nothing dirty still sleeps");
	if (wait != T150_WATCHDOG_MS - 1)
		fail("an idle tick sleeps until the watchdog, less the quiet time");
}

/* Two uploads inside one emit period cost one pass, carrying the newer one. */
static void
test_emit_rate_is_bounded(void)
{
	struct t150_effect ef;

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 1);
	(void)tick(1);
	expect_log("a second pass inside the emit period is held", "");

	ef.u.constant.magnitude = 2500;
	upload_at(&ef, 2);
	(void)tick(T150_EMIT_MS);
	expect_log("and the pass that follows carries only the newest value",
	    "write 4: 03 0e 00 10\n");
}

/*
 * A pass sends a few slots and the next one goes on where it stopped, so the
 * first ones changing all the time do not keep the others from the wheel.
 */
static void
test_every_slot_gets_its_turn(void)
{
	struct t150_effect ef;
	uint8_t slot;
	uint64_t now;
	int late = 0;

	reset_session();
	hello(0);
	for (now = 0; now < 2 * T150_EMIT_MS; now += T150_EMIT_MS) {
		for (slot = 0; slot < T150_EMIT_SLOTS; slot++) {
			constant(&ef, slot, now == 0 ? 10000 : 5000);
			upload_at(&ef, now);
		}
		if (now == 0) {
			constant(&ef, T150_EMIT_SLOTS, 10000);
			upload_at(&ef, now);
		}
		drain_log();
		(void)tick(now);
		if (now > 0)
			late = log_contains("write 15: 01 04 ");
	}
	if (!late)
		fail("a slot waited behind the ones before it");
}

/*
 * A game updating faster than the emit period has the superseded values
 * dropped rather than queued, which is the point: the wheel holds one value
 * per slot and the ones in between could not have been felt.
 *
 * Assetto Corsa's physics runs at 333 Hz, one update every three
 * milliseconds, which is faster than the four millisecond floor, so roughly
 * every other update is superseded and the wheel sees about 250 Hz. That is
 * the floor's own arithmetic and this test holds it to it: the fake backend
 * answers nothing about a writer, so no pass here is brought forward. A
 * writer that is keeping up supersedes nothing, which is
 * test_an_idle_writer_emits_ahead_of_the_floor.
 */
static void
test_updates_faster_than_the_emit_period_are_coalesced(void)
{
	struct t150_effect ef;

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	/* Three milliseconds later, inside the floor: held, not queued. */
	ef.u.constant.magnitude = 7500;
	upload_at(&ef, 3);
	(void)tick(3);
	expect_log("an update inside the emit period waits", "");

	/* Six milliseconds: the pass runs and carries only the newest. */
	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 6);
	(void)tick(6);
	expect_log("and the superseded value is dropped, not sent late",
	    "write 4: 03 0e 00 20\n");

	/* Slower than the floor, and nothing is coalesced at all. */
	ef.u.constant.magnitude = 2500;
	upload_at(&ef, 20);
	(void)tick(20);
	expect_log("an update slower than the emit period goes straight out",
	    "write 4: 03 0e 00 10\n");
}

static int write_fails;
static int (*real_write)(void *priv, const uint8_t *buf, size_t len);

/* Upload a full scale constant to a slot and start it. */
static void
load_and_play(uint8_t slot, uint64_t now)
{
	struct t150_effect ef;
	uint8_t start[2];

	constant(&ef, slot, 10000);
	upload_at(&ef, now);
	start[0] = slot;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, now, T150_OP_OK, T150_ERR_NONE);
}

/*
 * The fake backend, with a switch for refusing every write and a counter for
 * refusing one of them. Refusing all or none cannot reach the cases that
 * matter most: a burst that fails part way through, which is what the
 * per-packet bookkeeping in flush_slot and the per-slot loops in the release
 * paths exist for.
 */
static int write_fail_at;	/* refuse this write only, counting from 1 */
static int write_count;

static int
failing_write(void *priv, const uint8_t *buf, size_t len)
{
	write_count++;

	if (write_fails || (write_fail_at != 0 && write_count == write_fail_at))
		return -1;

	return real_write(priv, buf, len);
}

/* Arm the counter: the next write is number one. */
static void
fail_write_number(int n)
{
	write_fail_at = n;
	write_count = 0;
}

/*
 * The writer's answer to "have you anything in hand", which the real backend
 * takes from its queue and this one is simply told.
 */
static int idle_answer;

static int
fake_idle(void *priv)
{
	(void)priv;

	return idle_answer;
}

/*
 * A backend whose writer is out of work lets a pass run ahead of the floor.
 *
 * The floor exists to keep a burst of synchronous USB transfers out of the
 * frame a game is waiting on. A writer thread with an empty queue has neither
 * the burst nor the frame to protect, so the update goes out now rather than
 * up to a whole period later, and the floor comes straight back the moment
 * that writer falls behind.
 */
static void
test_an_idle_writer_emits_ahead_of_the_floor(void)
{
	struct t150_effect ef;

	reset_session();
	be.idle = fake_idle;
	idle_answer = 1;
	sess.early_pass = 1;
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	/* Inside the floor, which is where an update would otherwise wait. */
	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 1);
	(void)tick(1);
	expect_log("an idle writer takes the update at once",
	    "write 4: 03 0e 00 20\n");

	/* Behind again, and the floor is back. */
	idle_answer = 0;
	ef.u.constant.magnitude = 2500;
	upload_at(&ef, 2);
	(void)tick(2);
	expect_log("a writer with work waits for the floor", "");

	(void)tick(T150_EMIT_MS + 1);
	expect_log("and the floor's own pass still carries it",
	    "write 4: 03 0e 00 10\n");

	be.idle = NULL;
}

/*
 * A backend that answers before the wheel has the packet.
 *
 * This is the contract -w has and failing_write above does not: hid_write
 * copies the bytes into a queue and returns 0 straight away, and a refusal the
 * writer meets afterwards comes back out of band, charged to whatever is
 * written next. Every rule in session.c is written against the other meaning
 * of 0, and nothing here modelled this one, which is why fifty tests passed
 * over a safe state that erased a slot the wheel was still rendering.
 *
 * The two tests below are the ones that would have caught it.
 */
#define DEFER_MAX	64

static struct {
	uint8_t	buf[T150_PKT_MAX];
	uint8_t	len;
} deferred[DEFER_MAX];
static size_t deferred_n;
static int deferred_refuse_at;	/* the wheel refuses this queued packet, from 1 */

static void deferred_run(void);

/*
 * Whether the writer runs while the poll thread is still pushing, which is
 * what a real one does and what a model calling deferred_run afterwards can
 * never show. It is the ordering that broke the first version of the drain:
 * a refusal recorded here was consumed by the next push and the drain saw
 * nothing.
 */
static int deferred_eager;

static int
deferred_write(void *priv, const uint8_t *buf, size_t len)
{
	(void)priv;

	if (deferred_n >= DEFER_MAX || len == 0 || len > T150_PKT_MAX)
		return -1;

	memcpy(deferred[deferred_n].buf, buf, len);
	deferred[deferred_n].len = (uint8_t)len;
	deferred_n++;

	/*
	 * About this packet and nothing else, which is hid_write's whole
	 * answer now: a refusal it met earlier travels by the lost count.
	 */
	if (deferred_eager)
		deferred_run();

	return 0;		/* queued, which is not the same as written */
}

/*
 * The writer thread. Everything queued is tried, the chosen packet is refused
 * and dropped, and the refusal is owed onward exactly as hid_darwin.c owes it:
 * the flag for the next write, and the epoch so the session stops believing
 * the wheel holds what it was told.
 */
static void
deferred_run(void)
{
	size_t i;

	for (i = 0; i < deferred_n; i++) {
		if (deferred_refuse_at != 0 &&
		    (int)i + 1 == deferred_refuse_at) {
			be.lost++;
			continue;
		}
		(void)real_write(be.priv, deferred[i].buf, deferred[i].len);
	}
	deferred_n = 0;
	deferred_refuse_at = 0;
}

/* Only whether the queue emptied, which for this model it always does. */
static int
deferred_drain(void *priv)
{
	(void)priv;

	deferred_run();

	return 0;
}

/* Hand the session the deferred backend, after the handshake has been checked. */
static void
use_deferred_backend(void)
{
	deferred_n = 0;
	deferred_eager = 0;
	deferred_refuse_at = 0;
	be.write = deferred_write;
	be.drain = deferred_drain;
}

static void
use_normal_backend(void)
{
	be.write = failing_write;
	be.drain = NULL;
	deferred_n = 0;
	deferred_eager = 0;
	deferred_refuse_at = 0;
}

/* A playing constant in slot 0, on a wheel that has taken all of it. */
static void
deferred_constant(void)
{
	uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;

	use_normal_backend();
	reset_session();
	hello(0);
	use_deferred_backend();
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	deferred_run();
	drain_log();
}

/*
 * The safe state may not forget a slot on a stop that was only queued.
 *
 * A stop answered 0 at queue time and refused by the wheel afterwards used to
 * take the slot with it: used went to 0, armed went to 0 with it, and the
 * watchdog never looked at that slot again. Ten seconds of ticks later the
 * stop had still not been sent and the wheel was still pulling.
 */
static void
test_a_queued_stop_the_wheel_refused_keeps_the_slot(void)
{
	uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;

	reset_session();
	hello(0);
	use_deferred_backend();

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	deferred_run();
	drain_log();

	/*
	 * The game goes quiet. The watchdog fires, the safe state stops the
	 * slot, and the wheel refuses that stop: the first thing the drain
	 * below tries.
	 */
	deferred_refuse_at = 1;
	(void)tick(T150_WATCHDOG_MS);

	if (!sess.slots[0].used)
		fail("a queued stop the wheel refused must not release the slot");
	if (!sess.slots[0].stop_owed)
		fail("and the stop is still owed");
	if (!sess.armed)
		fail("and the session stays armed so the watchdog comes back");

	/* And the retry really goes out once the wheel takes writes again. */
	deferred_run();
	drain_log();
	/*
	 * The dropped packet is what the next test is about, so this one takes
	 * the count and leaves. It is the count, not the epoch: an epoch bump
	 * means the wheel was scrubbed and must be taught everything again,
	 * and nothing here bumps one.
	 */
	sess.lost = atomic_load(&be.lost);
	sess.last_frame_ms = T150_WATCHDOG_MS;
	(void)tick(T150_WATCHDOG_MS + T150_EMIT_MS);
	deferred_run();
	expect_log("the owed stop is retried and lands",
	    "write 4: 41 00 00 01\n");
	if (sess.slots[0].stop_owed)
		fail("and the debt is settled once it has");

	use_normal_backend();
}

/*
 * A refusal that lands while the safe state is still pushing its stops is not
 * lost.
 *
 * The safe state stops every slot and only then asks whether any of it
 * arrived, so with a real writer the refusals arrive spread across that loop
 * rather than after it. The first version of this told the session by a
 * one-shot flag that hid_write also cleared, so a refusal recorded during the
 * loop was taken by the next slot's push and the drain saw nothing: it
 * answered 0, and the slot the wheel was still rendering was forgotten. That
 * is the fault the drain exists to prevent, reintroduced by the way it was
 * told.
 *
 * deferred_eager is what makes the ordering happen here: the writer runs
 * inside the push rather than after the loop.
 */
static void
test_a_refusal_during_the_safe_state_is_not_lost(void)
{
	uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;
	size_t i;

	reset_session();
	hello(0);
	use_deferred_backend();

	/* Two playing slots, so there is a later push to swallow the flag. */
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	start[0] = 0;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	constant(&ef, 1, 10000);
	upload_at(&ef, 0);
	start[0] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	deferred_run();
	drain_log();

	/*
	 * The writer runs as the stops are pushed, and refuses the first of
	 * them, which is slot 0's. Slot 1's push follows it.
	 */
	deferred_eager = 1;
	deferred_refuse_at = 1;
	(void)tick(T150_WATCHDOG_MS);

	if (!sess.slots[0].used || !sess.slots[0].stop_owed)
		fail("the slot whose stop was refused mid-loop is kept");
	if (!sess.armed)
		fail("and the session stays armed for it");
	for (i = 0; i < T150_SLOT_MAX; i++) {
		if (sess.slots[i].used && !sess.slots[i].stop_owed)
			fail("a slot kept without a stop owed");
	}

	use_normal_backend();
}

/*
 * A slot the watchdog has parked keeps its place when a later safe state sees
 * some other packet refused. Its own stop landed long before. The log said it
 * was put back when the game returned, and it was stopped instead.
 */
static void
test_a_parked_slot_outlives_a_refusal_that_is_not_its_own(void)
{
	deferred_constant();
	(void)tick(T150_WATCHDOG_MS);
	deferred_run();
	if (!sess.slots[0].restart_owed)
		fail("the watchdog did not park the slot");

	/* A wheel taken anew arms the watchdog again, and refuses its gain. */
	be.epoch++;
	deferred_refuse_at = 1;
	(void)tick(700);
	deferred_run();
	if (!sess.slots[0].restart_owed || sess.slots[0].stop_owed)
		fail("a refused gain cost a parked slot its place");
	drain_log();

	frame(T150_OP_KEEPALIVE, NULL, 0, 2000, T150_OP_OK, T150_ERR_NONE);
	(void)tick(2000);
	(void)tick(2000 + T150_EMIT_MS);
	deferred_run();
	if (!sess.slots[0].playing || !log_contains("write 4: 41 00 41 01"))
		fail("the parked force did not come back with the game");

	use_normal_backend();
}

/*
 * A queued write the wheel refused is re-taught rather than believed.
 *
 * The refusal carries no identity, so it is charged to whichever packet is
 * written next and the slot that actually lost one keeps a sent[] record for
 * bytes the wheel never received. flush_slot then finds nothing to do for ever
 * after. Measured before the epoch bump: a game easing a force off to zero had
 * the wheel hold full scale through two hundred further frames.
 */
static void
test_a_queued_write_the_wheel_refused_is_taught_again(void)
{
	uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;

	reset_session();
	hello(0);
	use_deferred_backend();

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	deferred_run();
	drain_log();

	/* The game eases the force off. The wheel refuses that update. */
	ef.u.constant.magnitude = 0;
	upload_at(&ef, 10);
	(void)tick(10);
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();

	/*
	 * And uploads nothing more, since it has said what it wants, so only
	 * the session noticing the wheel is not what it believes can put this
	 * right.
	 */
	(void)tick(20);
	deferred_run();
	/*
	 * The device settings are restated first, because the session cannot
	 * name the packet that went missing and it may have been one of them,
	 * and then the slot is taught again and started again.
	 */
	expect_log("the level the wheel refused is taught again",
	    "write 2: 43 80\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n"
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 00\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");

	use_normal_backend();
}

/* Whether any slot of the session still owes a stop. */
static int
stops_left(void)
{
	size_t i;

	for (i = 0; i < T150_SLOT_MAX; i++)
		if (sess.slots[i].used && sess.slots[i].stop_owed)
			return 1;

	return 0;
}

/*
 * A stop the wheel refuses after the writer took it is sent again.
 *
 * It was answered 0 when it was queued, so the slot owed nothing: no tick, no
 * watchdog and no safe state ever stopped it again, and the wheel pulled on
 * after the game had gone. The same for an effect destroyed, whose slot the
 * game sees as empty by then.
 */
static void
test_a_stop_refused_late_is_sent_again(void)
{
	const uint8_t slot = 0;
	uint8_t start[2] = { 0, 1 };
	struct t150_session next;
	struct t150_effect ef;
	uint8_t op;

	for (op = 0; op < 2; op++) {
		deferred_constant();
		frame(op ? T150_OP_EFFECT_DESTROY : T150_OP_EFFECT_STOP, &slot,
		    1, 10, T150_OP_OK, T150_ERR_NONE);
		deferred_refuse_at = 1;
		deferred_run();
		expect_log("the wheel took no stop", "");
		(void)tick(20);
		deferred_run();
		if (!log_contains("write 4: 41 00 00 01\n"))
			fail("a stop refused late is sent again");
		if (sess.slots[0].stop_owed || sess.slots[0].used != !op)
			fail("and the slot is as the game left it");

		/* Refused again: again, though not on every tick. */
		sess.lost = atomic_load(&be.lost) - 1;
		(void)tick(30);
		deferred_run();
		if (log_contains("write 4: 41 00 00 01\n"))
			fail("a stop is sent again on every tick");
		if (tick(40) > 20 + T150_STOP_RETRY_MS - 40)
			fail("the daemon sleeps past the next try");
		(void)tick(20 + T150_STOP_RETRY_MS);
		deferred_run();
		if (!log_contains("write 4: 41 00 00 01\n"))
			fail("a stop refused twice is not sent again");
	}

	/* An effect started since is not stopped by it. */
	deferred_constant();
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_OK, T150_ERR_NONE);
	constant(&ef, 0, 5000);
	upload_at(&ef, 10);
	frame(T150_OP_EFFECT_START, start, 2, 10, T150_OP_OK, T150_ERR_NONE);
	deferred_refuse_at = 1;
	deferred_run();
	(void)tick(20);
	deferred_run();
	if (log_contains("write 4: 41 00 00 01\n"))
		fail("a lost stop is sent to an effect started since");

	/* A client that leaves before any tick has seen the refusal. */
	deferred_constant();
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_OK, T150_ERR_NONE);
	deferred_refuse_at = 1;
	deferred_run();
	t150_session_end(&sess, NULL);
	if (!log_contains("write 4: 41 00 00 01\n"))
		fail("the safe state passes over a stop refused late");

	/* Nor is one the wheel took sent again for a later refusal. */
	drain_log();
	be.lost++;
	(void)tick(500);
	deferred_run();
	if (log_contains("write 4: 41 00 00 01\n"))
		fail("a stop known to have landed is sent again");

	/* And one refused in the safe state itself, across a handover. */
	deferred_constant();
	frame(T150_OP_EFFECT_DESTROY, &slot, 1, 10, T150_OP_OK,
	    T150_ERR_NONE);
	deferred_refuse_at = 1;
	t150_session_end(&sess, NULL);
	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	(void)tick(600);
	deferred_run();
	if (!log_contains("write 4: 41 00 00 01\n"))
		fail("the next session does not know of the refused stop");

	/* The daemon leaving has no next tick, so it tries a second time. */
	deferred_constant();
	deferred_refuse_at = 1;
	t150_session_shutdown(&sess, NULL);
	deferred_run();
	if (!log_contains("write 4: 41 00 00 01\n"))
		fail("the daemon leaves without trying a refused stop again");
	if (stops_left())
		fail("and a stop that then landed is still owed");

	use_normal_backend();
}

/*
 * A start puts a ramp back to its beginning, with or without the upload the
 * proxy sends ahead of it.
 *
 * The wheel has no ramp. The daemon renders one as a constant it re-computes
 * as the ramp slides, so something has to put that level back when the game
 * plays it again, and for a long time the only thing that did was do_upload.
 * That made it a precondition on the proxy rather than a property of the
 * daemon, and it made every bare SetParameters on a running ramp throw the
 * wheel back to a start value the slide had already left.
 *
 * A start is the event that means begin again, so it is what rewinds now. The
 * proxy still never skips a ramp upload, but it no longer has to: a skip can
 * no longer leave the wheel replaying whatever level the slide had reached,
 * which for the ramp here is full scale, since it ends at T150_DI_MAX.
 */
static void
test_a_start_puts_a_ramp_back_to_its_start(void)
{
	struct t150_effect ef;
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t start[2];
	size_t i;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 2;
	ef.duration = 300000;		/* 300 ms, so 250 is well along it */
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = 0;
	ef.u.ramp.end = 10000;
	start[0] = 2;
	start[1] = 1;

	/* Twice over: with the upload the proxy sends, and without it. */
	for (i = 0; i < 2; i++) {
		reset_session();
		hello(0);
		frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
		    T150_ERR_NONE);
		frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK,
		    T150_ERR_NONE);
		(void)tick(0);
		(void)tick(250);
		expect_log("the slide has carried the level well away from zero",
		    "write 9: 02 54 00 00 00 00 00 00 00\n"
		    "write 4: 03 46 00 00\n"
		    "write 15: 01 02 00 40 2c 01 00 00 00 46 00 54 00 00 00\n"
		    "write 4: 41 02 41 01\n"
		    "write 4: 03 46 00 35\n"
		    "write 4: 41 02 41 01\n");
		drain_log();

		if (i == 0) {
			frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 260,
			    T150_OP_OK, T150_ERR_NONE);
			frame(T150_OP_EFFECT_START, start, 2, 260, T150_OP_OK,
			    T150_ERR_NONE);
			expect_log("an upload and a start put the ramp back",
			    "write 4: 03 46 00 00\nwrite 4: 41 02 41 01\n");
		} else {
			frame(T150_OP_EFFECT_START, start, 2, 260, T150_OP_OK,
			    T150_ERR_NONE);
			expect_log("and a start on its own does it too",
			    "write 4: 03 46 00 00\nwrite 4: 41 02 41 01\n");
		}
	}
}

/*
 * And an upload on its own does not rewind a ramp that is running.
 *
 * A game animating a force calls SetParameters without DIEP_START, which
 * reaches do_upload and nothing else. Rewinding there threw the wheel back to
 * the start value the slide had already left, roughly every other write:
 * measured on a ramp releasing from full scale to nothing with SetParameters
 * at 60 Hz, twenty four of its forty nine writes went the wrong way, to full
 * scale every time, while the game believed it was easing the force off.
 */
static void
test_an_upload_does_not_rewind_a_running_ramp(void)
{
	struct t150_effect ef;
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t start[2];

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 2;
	ef.duration = 400000;		/* 400 ms */
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = 10000;	/* a force the game is easing off */
	ef.u.ramp.end = 0;
	start[0] = 2;
	start[1] = 1;

	reset_session();
	hello(0);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	(void)tick(200);		/* half way down */
	drain_log();

	/* The game says the same thing again, without asking for a start. */
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 200, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(210);
	expect_log("a bare upload leaves a running ramp where it has slid to",
	    "");

	/* And the slide carries on downward rather than starting again. */
	(void)tick(230);
	expect_log("and the slide carries on from there",
	    "write 4: 03 46 00 1b\n"
	    "write 4: 41 02 41 01\n");
}

/*
 * And a finished effect stops asking to be woken.
 *
 * The slicer arms the ramp timer for any playing ramp, whether or not it can
 * still move, so a ramp that had run its course pinned the tick's answer at
 * T150_RAMP_TICK_MS: fifty wakes a second for the rest of the session, to
 * recompute a level held at the ramp's end. t150d.h states the opposite as the
 * invariant, that an idle daemon wakes twice a second rather than 250 times,
 * and stopping the effect where it ends is what makes that true again.
 */
static void
test_a_finished_ramp_stops_pinning_the_timeout(void)
{
	struct t150_effect ef;
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t start[2];
	unsigned int next;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 1;
	ef.duration = 200000;		/* 200 ms */
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = 0;
	ef.u.ramp.end = 10000;
	start[0] = 1;
	start[1] = 1;

	reset_session();
	hello(0);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);

	next = tick(100);
	if (next > T150_RAMP_TICK_MS)
		fail("a ramp still sliding asks to be woken for the next slice");

	frame(T150_OP_KEEPALIVE, NULL, 0, 300, T150_OP_OK, T150_ERR_NONE);
	(void)tick(300);
	frame(T150_OP_KEEPALIVE, NULL, 0, 400, T150_OP_OK, T150_ERR_NONE);
	next = tick(400);
	if (next != T150_WATCHDOG_MS)
		fail("a ramp that has finished still pins the poll timeout");
}

/*
 * A ramp with a start delay and two iterations: at its start until the delay
 * is over, then a slide from start to end, and then the same slide again. It
 * was walked as one slide from the moment of the start, so it had reached its
 * end before the wheel played any of it.
 */
static void
test_a_ramp_waits_for_its_delay_and_repeats(void)
{
	static const struct {
		uint64_t	at;
		int32_t		level;
	} want[] = {
		{ 100, 0 }, { 200, 0 }, { 300, 5000 }, { 380, 9000 },
		{ 400, 0 }, { 500, 5000 }, { 580, 9000 }
	};
	const uint8_t start[2] = { 0, 2 };
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	size_t i;

	reset_session();
	hello(0);
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.duration = 200000;
	ef.start_delay = 200000;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.end = 10000;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	for (i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		frame(T150_OP_KEEPALIVE, NULL, 0, want[i].at, T150_OP_OK,
		    T150_ERR_NONE);
		(void)tick(want[i].at);
		if (sess.slots[0].ef.u.constant.magnitude != want[i].level) {
			fprintf(stderr, "FAIL a ramp at %llu ms: want %d, got "
			    "%d\n", (unsigned long long)want[i].at,
			    want[i].level,
			    sess.slots[0].ef.u.constant.magnitude);
			failures++;
		}
	}
	(void)tick(600);
	if (sess.slots[0].playing)
		fail("a ramp plays on after its last iteration");
}

/*
 * A start refused before its play packet, while the parameters it needs are
 * written, is replayed like one refused at the play itself. With the wheel
 * off the bus that is where it stops, and the game does not ask again.
 */
static void
test_a_start_refused_in_its_upload_is_replayed(void)
{
	const uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;

	reset_session();
	hello(0);
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	write_fails = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	be.epoch++;
	(void)tick(100);
	expect_log("a start refused in its upload is replayed",
	    "write 2: 43 80\n"
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");
}

/*
 * What such a start could not write is still owed when nothing else says so:
 * the stop before it had taken the slot off the list of those to send.
 */
static void
test_a_start_refused_after_a_stop_owes_its_upload(void)
{
	const uint8_t slot = 0, start[2] = { 0, 1 };
	struct t150_effect ef;

	reset_session();
	hello(0);
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_STOP, &slot, 1, 0, T150_OP_OK, T150_ERR_NONE);
	write_fails = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	(void)tick(100);
	expect_log("a start refused after a stop leaves its upload owed",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

/*
 * An effect repeated until it is stopped goes on past the 254 passes a T150's
 * play packet can ask for: it is played again before they run out, and once,
 * not on every tick.
 */
static void
test_an_endless_repeat_does_not_run_out(void)
{
	const uint8_t start[2] = { 0, T150_ITERATIONS_INFINITE };
	const uint8_t slot = 0;
	struct t150_effect ef;
	unsigned int plays = 0;
	uint64_t now, last = 0;

	reset_session();
	hello(0);
	/* Not at full strength, which has an end of its own when it is held. */
	constant(&ef, 0, 5000);
	ef.duration = 20000;		/* 254 passes are 5080 ms */
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	if (!log_contains("write 4: 41 00 41 fe\n"))
		fail("an endless repeat asks for every pass it can");
	for (now = 150; now < 60000; now += 150) {
		frame(T150_OP_KEEPALIVE, NULL, 0, now, T150_OP_OK,
		    T150_ERR_NONE);
		(void)tick(now);
		if (log_contains("write 4: 41 00 41 fe\n")) {
			if (now - last > 5080)
				fail("the wheel ran out of passes");
			last = now;
			plays++;
		}
	}
	if (plays < 11 || plays > 13)
		fail("an endless repeat is played again too often, or not");
	if (!sess.slots[0].playing)
		fail("an endless repeat ended");
	frame(T150_OP_EFFECT_STOP, &slot, 1, now, T150_OP_OK, T150_ERR_NONE);
	expect_log("and the game's stop ends it", "write 4: 41 00 00 01\n");
}

/*
 * An effect longer than the commit's sixteen bits of milliseconds plays for
 * as long as the game asked, and no longer. The wheel is told it is endless,
 * and the tick ends it.
 */
static void
test_a_long_effect_plays_for_all_of_it(void)
{
	const uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;
	uint64_t now;

	reset_session();
	hello(0);
	/* Not at full strength, which has an end of its own when it is held. */
	constant(&ef, 0, 5000);
	ef.duration = 100000000;	/* 100 seconds */
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("a hundred seconds is endless on the wheel",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 20\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");
	for (now = 100; now < 100000; now += 100) {
		frame(T150_OP_KEEPALIVE, NULL, 0, now, T150_OP_OK,
		    T150_ERR_NONE);
		(void)tick(now);
	}
	expect_log("nothing ends it early", "");
	(void)tick(100000);
	expect_log("and the daemon ends it", "write 4: 41 00 00 01\n");
}

/*
 * A slot that holds nothing but an inherited stop is released once that stop
 * is paid, even across a re-acquire.
 *
 * t150_session_inherit_debts hands on the debt and nothing else, so the slot
 * carries no effect. session_emit releases such a slot once the stop lands,
 * and reads dirty to decide whether the game has since put something in it.
 * session_forget_wheel used to set dirty on every used slot, this one
 * included, so the release never happened: the next pass could not encode a
 * kind that was never set, and the resulting write error was charged to the
 * next EFFECT_UPLOAD, which had succeeded. In the bottle that is a good
 * upload answered DEVICE_IO.
 */
static void
test_an_inherited_stop_is_released_across_a_re_acquire(void)
{
	struct t150_session next;
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	/* A playing slot whose stop the wheel then refuses. */
	constant(&ef, 3, 10000);
	upload_at(&ef, 0);
	start[0] = 3;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	drain_log();

	write_fails = 1;
	t150_session_panic(&sess, NULL);
	write_fails = 0;
	if (!sess.slots[3].stop_owed)
		fail("the refused stop should be owed");

	/* A new client displaces it and inherits the debt, and the wheel has
	 * been re-acquired in the meantime. */
	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	sess.verbose = 0;
	be.epoch++;
	drain_log();

	(void)tick(100);
	if (sess.slots[3].used)
		fail("a slot holding only a paid stop is released");
	if (sess.io_err)
		fail("and no write error is left owing to the next upload");
}

/*
 * An effect the wheel cannot be given is refused, with a frame to refuse it
 * in.
 *
 * proto.c has always told clients to expect this: an unknown kind is not a
 * frame error, the daemon answers T150_ERR_UNSUPPORTED, which a game can
 * survive. Nothing ever sent it. The effect was stored and answered OK, and
 * the pass that discovered it could not be encoded had no frame left, so the
 * error went to whichever later upload came next - one that had succeeded.
 */
static void
test_an_unencodable_effect_is_refused_at_the_door(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	/* Nothing downgrades to this and no encoder has a code for it. */
	memset(&ef, 0, sizeof(ef));
	ef.kind = 99;
	ef.slot = 4;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.direction = 9000;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_ERROR,
	    T150_ERR_UNSUPPORTED);

	if (sess.slots[4].used)
		fail("a refused effect leaves the slot alone");

	(void)tick(0);
	expect_log("and nothing is written for it", "");

	/* A good upload afterwards is answered on its own merits. */
	constant(&ef, 4, 5000);
	upload_at(&ef, 1);
	if (sess.io_err)
		fail("no write error is left owing from the refusal");
}

/*
 * A displacing client's device settings wait for the handover.
 *
 * The newcomer proves its token before the incumbent has been made safe, so
 * writing its gain and range inside the hello told the wheel to render at the
 * newcomer's strength while the outgoing client's forces were still playing.
 * pending defers them and settings_owed pays the debt on the tick after the
 * caller has made the wheel safe.
 *
 * Neither field was ever assigned in a test, so both directions were invisible:
 * the deferral being dropped, which is the hazard the fields were added for,
 * and the debt never being paid, which leaves the promoted session driving a
 * wheel that has forgotten its gain.
 */
static void
test_a_displacing_clients_settings_wait_for_the_handover(void)
{
	struct t150_session newcomer;

	/* A pending session, as main.c builds one for a second connection. */
	t150_session_init(&newcomer, &be, TOKEN);
	newcomer.pending = 1;
	newcomer.verbose = 0;
	newcomer.range_deg = 900;
	drain_log();

	frame_on(&newcomer, T150_OP_HELLO, (const uint8_t *)TOKEN,
	    T150_TOKEN_LEN, 0, T150_OP_OK, T150_ERR_NONE);

	/*
	 * The input open and nothing else. That one packet is deliberate: the
	 * promoted session needs the wheel listening from the moment it takes
	 * over, and it is the only thing here that does not depend on who
	 * holds the wheel.
	 */
	expect_log("a pending hello opens the input and states no settings",
	    "write 2: 42 04\n");
	if (!newcomer.settings_owed)
		fail("a pending hello leaves its settings owed");

	/* The caller makes the incumbent safe and promotes it; then a tick. */
	(void)t150_session_tick(&newcomer, 1);
	expect_log("and the tick after the handover states them",
	    "write 2: 43 80\n"
	    "write 4: 40 11 55 d5\n");
	if (newcomer.settings_owed)
		fail("the debt is settled once it has been paid");
}

/*
 * The end of an effect is everything the wheel was told, not the duration.
 *
 * The commit carries a start delay and the play packet an iteration count, so
 * the window the wheel renders in begins at started_ms + start_delay and lasts
 * that many durations. Measuring one duration from the start was free while
 * the only reader was the re-play guard, and stopped being free when the tick
 * began stopping a slot on the answer: a delayed effect was stopped before the
 * wheel would have begun it, and a repeating one was cut off after its first
 * pass.
 */
static void
test_the_end_of_an_effect_counts_delay_and_iterations(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	/* Three iterations of half a second, after a one second delay. */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.slot = 0;
	ef.duration = 500000;
	ef.start_delay = 1000000;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	reset_session();
	hello(0);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 3;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	drain_log();

	/*
	 * A duration in, the wheel has not even begun: the delay still has
	 * half a second to run. Stopping here cancelled the effect outright.
	 */
	frame(T150_OP_KEEPALIVE, NULL, 0, 500, T150_OP_OK, T150_ERR_NONE);
	(void)tick(500);
	expect_log("nothing is stopped while the start delay is still running",
	    "");

	/* And not part way through the iterations either. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 1800, T150_OP_OK, T150_ERR_NONE);
	(void)tick(1800);
	expect_log("nor part way through the iterations", "");

	/*
	 * The daemon sleeps no further than the end, or a level this effect no
	 * longer has is held until the next frame.
	 */
	frame(T150_OP_KEEPALIVE, NULL, 0, 2470, T150_OP_OK, T150_ERR_NONE);
	if (tick(2470) != 30)
		fail("the tick sleeps past the end of an effect");
	expect_log("nor just before the end", "");

	/* 1000 delay + 3 * 500 = 2500, and then it goes. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 2600, T150_OP_OK, T150_ERR_NONE);
	(void)tick(2600);
	expect_log("and it is stopped once all of them have run",
	    "write 4: 41 00 00 01\n");
}

/*
 * A game still animating a ramp after its own end does not get the wheel
 * thrown back to the ramp's beginning.
 *
 * The tick stops an effect when its duration is up, which clears playing, and
 * the proxy never skips a ramp upload, so those uploads go on arriving. Keyed
 * on whether the slot was playing, do_upload then found false and rewound the
 * level; for a release that beginning is the full force the game had spent the
 * whole slide winding down.
 */
static void
test_an_upload_after_the_end_does_not_rewind_a_ramp(void)
{
	struct t150_effect ef;
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t start[2];
	uint64_t t;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 2;
	ef.duration = 200000;		/* 200 ms */
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = 10000;	/* a release, from full force */
	ef.u.ramp.end = 0;
	start[0] = 2;
	start[1] = 1;

	reset_session();
	hello(0);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);

	/* Run it out, keeping the client alive so only the end stops it. */
	for (t = 0; t <= 260; t += 20) {
		frame(T150_OP_KEEPALIVE, NULL, 0, t, T150_OP_OK, T150_ERR_NONE);
		(void)tick(t);
	}
	if (sess.slots[2].playing)
		fail("the ramp should have been stopped at its end");
	drain_log();

	/*
	 * The game has not noticed and keeps sending the same effect. Nothing
	 * may go back to the wheel at the ramp's start value.
	 */
	for (t = 280; t <= 400; t += 20) {
		frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), t, T150_OP_OK,
		    T150_ERR_NONE);
		(void)tick(t);
	}
	if (strstr(logbuf + consumed, "write 4: 03 46 00 40\n") != NULL)
		fail("an upload after the end put full force back on the wheel");
}

/* The floor is what applies unless -E asks for the early pass. */
static void
test_the_floor_holds_unless_asked_otherwise(void)
{
	struct t150_effect ef;

	reset_session();
	be.idle = fake_idle;
	idle_answer = 1;
	sess.early_pass = 0;
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 1);
	(void)tick(1);
	expect_log("the floor holds unless -E asks otherwise", "");

	be.idle = NULL;
}

/*
 * Except after a pass that failed. The deadline is the only thing stopping a
 * wheel that has gone from turning the retry into a spin, and an idle writer
 * is exactly what a wheel that has gone looks like from the queue.
 */
static void
test_a_failed_pass_is_not_brought_forward(void)
{
	struct t150_effect ef;

	reset_session();
	be.idle = fake_idle;
	idle_answer = 1;
	sess.early_pass = 1;
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	write_fails = 1;
	(void)tick(0);
	drain_log();

	/*
	 * The writes are allowed again before the tick that must not happen,
	 * and that is the whole test. Asserting an empty log while they are
	 * still refused proves nothing, because a refused write logs nothing
	 * either: this could not tell a pass that never ran from a pass that
	 * ran and wrote nothing, and it passed with the guard it exists for
	 * deleted.
	 */
	write_fails = 0;

	(void)tick(1);
	expect_log("a failed pass is not retried ahead of its deadline", "");

	/*
	 * The deadline itself still carries it, so nothing is lost. The whole
	 * set goes because the pass that failed recorded none of it.
	 */
	(void)tick(T150_EMIT_MS);
	expect_log("and the deadline's own pass sends it",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
	be.idle = NULL;
}

/*
 * A wheel that refuses every write must not turn the poll timeout into a
 * spin. The slot stays dirty so the state is not lost, but the retry rides on
 * the next frame or the next watchdog wake rather than on a four millisecond
 * deadline.
 */
static void
test_write_failure_does_not_pin_the_poll_loop(void)
{
	struct t150_effect ef;
	unsigned int wait;

	reset_session();
	hello(0);
	drain_log();

	write_fails = 1;
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	wait = tick(0);
	write_fails = 0;

	if (wait <= T150_EMIT_MS)
		fail("a failed pass must not shorten the poll timeout");
	drain_log();

	/* The state survived, so the next pass sends it. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 100, T150_OP_OK, T150_ERR_NONE);
	(void)tick(100);
	expect_log("a failed write is retried in full, not lost",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

/*
 * A stop the wheel refuses must not be forgotten. The slot used to be wiped
 * regardless, which set used to 0, and from that moment nothing in the daemon
 * would look at it again: not the watchdog, not the disconnect path, not the
 * way out. The wheel went on pulling with nothing left able to stop it.
 */
static void
test_a_refused_stop_keeps_the_slot_and_retries(void)
{
	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	/* The wheel stops taking writes, and the watchdog fires. */
	write_fails = 1;
	(void)tick(T150_WATCHDOG_MS);
	write_fails = 0;
	drain_log();

	/*
	 * The wheel comes back. Something has to try the stop again, and with
	 * the client gone quiet the watchdog is what does.
	 */
	(void)tick(T150_WATCHDOG_MS * 2);
	if (!log_contains("41 00 00 01"))
		fail("a refused stop is never tried again");

	/*
	 * And once it is taken the retry stops rather than running for the
	 * rest of the session.
	 */
	drain_log();
	(void)tick(T150_WATCHDOG_MS * 3);
	expect_log("a stop the wheel took is not sent again", "");
}

/*
 * A stop is a stop however many tries it took. The retry used to release the
 * slot when it finally landed, so a refused write turned an EFFECT_STOP, which
 * leaves an effect downloaded, into an EFFECT_DESTROY: a game that started it
 * again without re-uploading, which DIES_NODOWNLOAD is exactly, asked for a
 * slot that no longer existed.
 */
static void
test_a_late_stop_leaves_the_slot_as_a_prompt_one_would(void)
{
	uint8_t slot = 0;

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	/* Taken at once: the slot stays loaded, as do_stop intends. */
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_OK, T150_ERR_NONE);
	if (!sess.slots[0].used)
		fail("a stop the wheel took released the slot");

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	/* Refused once, then taken by the retry: the same slot, the same way. */
	write_fails = 1;
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	(void)tick(20);
	if (!sess.slots[0].used)
		fail("a stop the wheel took late released the slot");
	if (sess.slots[0].stop_owed)
		fail("the debt outlived the stop that paid it");
}

/*
 * The game re-using a slot does not settle a stop the wheel refused.
 *
 * The debt used to be wiped along with the rest of the slot, so the emitter's
 * retry skipped it, every later safe state sent nothing for it, and a wheel
 * still rendering the old effect went on doing so until the daemon exited. A
 * stop and an upload for one slot inside a single read is the whole of it:
 * main.c consumes both frames before the next tick, so the retry that would
 * have paid the debt never runs in between.
 */
static void
test_a_refused_stop_survives_a_re_upload(void)
{
	struct t150_effect ef;
	uint8_t slot = 0;

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	write_fails = 1;
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	constant(&ef, 0, 5000);
	upload_at(&ef, 10);
	drain_log();

	/*
	 * The stop first, because it belongs to the effect that was playing,
	 * and then the new level, because paying the debt must not throw the
	 * upload away with it.
	 */
	(void)tick(20);
	expect_log("a re-upload cancelled a stop the wheel had refused",
	    "write 4: 41 00 00 01\n"
	    "write 4: 03 0e 00 20\n");

	(void)tick(40);
	expect_log("the debt is paid once", "");
}

/*
 * A start settles a stop still owed on that slot, because both say the wheel
 * may be rendering it and every release path acts on either.
 *
 * The proxy uploads before it starts, so a game playing an effect again sends
 * stop, upload and start in one burst. With the debt left standing across all
 * three the next emission pass stopped and released the effect the game had
 * just started, which is the whole of a force that comes back and then goes.
 */
static void
test_a_start_settles_a_stop_still_owed(void)
{
	struct t150_effect ef;
	uint8_t start[2] = { 0, 1 }, slot = 0;

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	write_fails = 1;
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	constant(&ef, 0, 10000);
	upload_at(&ef, 10);
	frame(T150_OP_EFFECT_START, start, 2, 10, T150_OP_OK, T150_ERR_NONE);
	expect_log("the start reaches the wheel", "write 4: 41 00 41 01\n");

	(void)tick(20);
	expect_log("and nothing stops it again", "");
	if (!sess.slots[0].used || !sess.slots[0].playing)
		fail("the pass released a slot the game had just started");
}

/*
 * A displacement replaces the whole session, and a stop the wheel refused
 * lives in the one being replaced. The newcomer's table starts empty, so
 * without the handover the only record that the wheel may still be pulling
 * went with the connection that made it.
 */
static void
test_a_displaced_session_hands_over_what_it_could_not_stop(void)
{
	struct t150_session next;
	struct t150_effect ef;

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	/* The wheel refuses the stop the displacement asks for. */
	write_fails = 1;
	t150_session_panic(&sess, "displaced by a new client");
	write_fails = 0;
	drain_log();

	t150_session_init(&next, &be, TOKEN);
	next.epoch = be.epoch;
	t150_session_inherit_debts(&next, &sess);
	sess = next;

	/* The newcomer proved its token before it was promoted, as pend_hello
	 * has it do, so the session that takes over has said hello already. */
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 5,
	    T150_OP_OK, T150_ERR_NONE);
	drain_log();

	(void)tick(10);
	expect_log("the session taking over retries the stop",
	    "write 4: 41 00 00 01\n");

	/*
	 * And the slot goes with the debt, because a slot inherited for one
	 * holds no effect. Kept, it looks like any other used slot to the
	 * re-acquire, which marks it dirty; the pass then cannot encode a kind
	 * that was never set, and the write error that follows is answered to
	 * the next upload, which had succeeded.
	 */
	if (sess.slots[0].used)
		fail("a slot inherited for a debt outlived the debt");

	be.epoch++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 20, T150_OP_OK, T150_ERR_NONE);
	(void)tick(20);
	drain_log();

	constant(&ef, 0, 10000);
	upload_at(&ef, 30);
}

/*
 * A stop the wheel refused is still a stop the game asked for. Leaving the
 * slot marked as playing had session_replay_starts, which reads that as "the
 * game wants this running", start the very force the game had asked to be rid
 * of as soon as the wheel came back.
 */
static void
test_a_refused_stop_is_not_replayed_as_a_start(void)
{
	uint8_t slot = 0;

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	/* The wheel goes; the game stops the effect and is told it failed. */
	write_fails = 1;
	frame(T150_OP_EFFECT_STOP, &slot, 1, 10, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	/* The wheel comes back, which scrubs it and bumps the epoch. */
	be.epoch++;
	(void)tick(20);
	(void)tick(30);
	(void)tick(40);

	if (log_contains("41 00 41"))
		fail("the re-acquire started an effect the game had stopped");
}

/*
 * STOPALL means every slot. Returning from inside the loop on the first
 * refusal left every slot above it playing, which is the opposite of what was
 * asked for.
 */
static void
test_stop_all_tries_every_slot_before_reporting(void)
{
	reset_session();
	hello(0);
	load_and_play(0, 0);
	load_and_play(1, 0);
	(void)tick(0);
	drain_log();

	/* The wheel refuses the first stop and takes the second. */
	fail_write_number(1);
	frame(T150_OP_STOP_ALL, NULL, 0, 10, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	fail_write_number(0);

	expect_log("the slot after the refused one is still stopped",
	    "write 4: 41 01 00 01\n");
}

/*
 * RESET was the one release path that ignored the write and answered OK. It
 * then wiped the slot, so a refused stop left the wheel pulling and the game
 * told that DISFFC_RESET had succeeded.
 */
static void
test_reset_reports_a_stop_the_wheel_refused(void)
{
	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	write_fails = 1;
	frame(T150_OP_RESET, NULL, 0, 10, T150_OP_ERROR, T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	/* The slot survived, so the retry can still reach it. */
	(void)tick(20);
	if (!log_contains("41 00 00 01"))
		fail("reset forgot a slot whose stop the wheel refused");
}

/*
 * Every loop that stops everything, with more than one slot playing.
 *
 * Each of these walks all sixteen slots, and every successful start in the
 * suite was for one slot at a time, so a regression that stopped the first
 * playing slot and left the rest was invisible to the whole of it. On this
 * hardware every unstopped slot stays latched.
 */
static void
test_every_teardown_stops_every_playing_slot(void)
{
	int i;

	for (i = 0; i < 4; i++) {
		reset_session();
		hello(0);
		load_and_play(0, 0);
		load_and_play(1, 0);
		(void)tick(0);
		drain_log();

		switch (i) {
		case 0:
			/* The watchdog, which is what all of this is for. */
			(void)tick(T150_WATCHDOG_MS);
			expect_log("the watchdog stops both slots",
			    "write 4: 41 00 00 01\n"
			    "write 4: 41 01 00 01\n"
			    "write 4: 40 03 00 00\n"
			    "write 4: 40 04 00 00\n");
			break;
		case 1:
			frame(T150_OP_RESET, NULL, 0, 10, T150_OP_OK,
			    T150_ERR_NONE);
			expect_log("a reset stops both slots",
			    "write 4: 41 00 00 01\n"
			    "write 4: 41 01 00 01\n");
			break;
		case 2:
			frame(T150_OP_STOP_ALL, NULL, 0, 10, T150_OP_OK,
			    T150_ERR_NONE);
			expect_log("a stop all stops both slots",
			    "write 4: 41 00 00 01\n"
			    "write 4: 41 01 00 01\n");
			break;
		default:
			t150_session_end(&sess, "test");
			expect_log("a client going away stops both slots",
			    "write 4: 41 00 00 01\n"
			    "write 4: 41 01 00 01\n"
			    "write 4: 40 03 00 00\n"
			    "write 4: 40 04 00 00\n");
			break;
		}
	}
}

/*
 * DESTROY is the one opcode that erases a slot the wheel may still be
 * playing, and no test sent it. The proxy sends it on the last Release of an
 * effect and on Unload, without a Stop first, so a game releasing a running
 * effect goes straight down this path: the stop inside it is the only thing
 * in the daemon that can ever stop that effect.
 */
static void
test_destroy_stops_the_effect_and_releases_the_slot(void)
{
	uint8_t slot = 0;
	uint8_t start[2];

	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	frame(T150_OP_EFFECT_DESTROY, &slot, 1, 10, T150_OP_OK, T150_ERR_NONE);
	expect_log("destroying a playing effect stops it first",
	    "write 4: 41 00 00 01\n");

	/* The slot is gone, so nothing can be started in it. */
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 20, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);

	/* And the watchdog has nothing left to stop. */
	(void)tick(T150_WATCHDOG_MS + 20);
	expect_log("a destroyed slot leaves the watchdog only the autocenter",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");
}

/*
 * A per-effect gain scales the envelope with the force it rides on. Left
 * alone, a halved effect kept a full strength attack and fade and pushed
 * harder at the ends than in the middle. The word envelope did not appear in
 * this file, so the fix had no test.
 */
static void
test_gain_scales_the_envelope(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	ef.gain = T150_DI_MAX / 2;
	ef.envelope.present = 1;
	ef.envelope.attack_time = 1000000;
	ef.envelope.attack_level = 10000;
	ef.envelope.fade_time = 1000000;
	ef.envelope.fade_level = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(0);

	/*
	 * Half of the envelope's full scale 0x7f is 0x40, and the levels are
	 * bytes 5 and 8 of ff_first. The times are unscaled: gain is a
	 * strength, not a duration.
	 */
	expect_log("the envelope levels are halved with the force",
	    "write 9: 02 1c 00 e8 03 40 e8 03 40\n"
	    "write 4: 03 0e 00 20\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

/*
 * A ramp is the one effect the daemon recomputes on its own clock, so its
 * gain is folded in twice: once at upload and once on every slide. test_ramp
 * runs at full gain, where both calls are no-ops.
 */
static void
test_a_ramp_is_scaled_by_its_gain(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 2;
	ef.duration = 1000000;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX / 2;
	ef.u.ramp.start = 0;
	ef.u.ramp.end = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(0);
	drain_log();

	start[0] = 2;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 1000, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	/* Halfway along at half gain: a quarter of full scale, 0x40 -> 0x10. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 1500, T150_OP_OK, T150_ERR_NONE);
	(void)tick(1500);
	expect_log("a ramp at half gain slides to a quarter",
	    "write 4: 03 46 00 10\n"
	    "write 4: 41 02 41 01\n");
}

/*
 * The emitter writes at most four slots a pass and resumes where it stopped,
 * which is what keeps a storm on the low slots from starving the high ones.
 * No test made more than two slots dirty, so neither the cap nor the cursor
 * was ever reached.
 */
static void
test_the_pass_is_capped_and_resumes(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	int i;

	reset_session();
	hello(0);

	for (i = 0; i < 6; i++) {
		constant(&ef, (uint8_t)i, 10000);
		frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0,
		    T150_OP_OK, T150_ERR_NONE);
	}
	drain_log();

	/*
	 * Four slots, identified by their parameter keys: slot 0 is 0x1c and
	 * 0x0e, and each slot after it is 0x1c further on.
	 */
	(void)tick(0);
	expect_log("the first pass carries four slots and stops",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 9: 02 38 00 00 00 00 00 00 00\n"
	    "write 4: 03 2a 00 40\n"
	    "write 15: 01 01 00 40 ff ff 00 00 00 2a 00 38 00 00 00\n"
	    "write 9: 02 54 00 00 00 00 00 00 00\n"
	    "write 4: 03 46 00 40\n"
	    "write 15: 01 02 00 40 ff ff 00 00 00 46 00 54 00 00 00\n"
	    "write 9: 02 70 00 00 00 00 00 00 00\n"
	    "write 4: 03 62 00 40\n"
	    "write 15: 01 03 00 40 ff ff 00 00 00 62 00 70 00 00 00\n");

	(void)tick(T150_EMIT_MS);
	expect_log("and the next resumes where it left off",
	    "write 9: 02 8c 00 00 00 00 00 00 00\n"
	    "write 4: 03 7e 00 40\n"
	    "write 15: 01 04 00 40 ff ff 00 00 00 7e 00 8c 00 00 00\n"
	    "write 9: 02 a8 00 00 00 00 00 00 00\n"
	    "write 4: 03 9a 00 40\n"
	    "write 15: 01 05 00 40 ff ff 00 00 00 9a 00 a8 00 00 00\n");
}

/*
 * flush_slot records each packet only once its own write has succeeded, so
 * that a burst which fails part way through leaves the slot believing exactly
 * what reached the wheel. Refusing every write or none cannot reach that: the
 * coalescer suppresses any packet whose bytes match what it believes was
 * sent, so a slot that recorded bytes the wheel never got would drop that
 * packet for good.
 */
static void
test_a_burst_that_fails_part_way_is_finished_later(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	/* The upload is three packets; refuse the third. */
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	fail_write_number(3);
	(void)tick(0);
	fail_write_number(0);
	drain_log();

	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	(void)tick(10);

	/*
	 * The whole set, because a commit that is not on the wheel means the
	 * effect is being defined rather than moved. What matters is that
	 * anything goes at all: had flush_slot recorded all three before
	 * writing them, the bytes would have matched on this pass and the
	 * effect would have sat on the wheel for ever without its commit.
	 */
	expect_log("a burst that failed part way is finished on the next pass",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");

	/*
	 * A new envelope moves the first packet only, so the commit refused
	 * here has the bytes of the one the wheel took above. It is owed all
	 * the same. 200 ms of attack from 10000: 00c8 and 7f.
	 */
	ef.envelope.present = 1;
	ef.envelope.attack_time = 200000;
	ef.envelope.attack_level = 10000;
	/* Which is also the upload that hears about the first refusal. */
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 20, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	fail_write_number(3);
	(void)tick(20);
	fail_write_number(0);
	drain_log();
	frame(T150_OP_KEEPALIVE, NULL, 0, 30, T150_OP_OK, T150_ERR_NONE);
	(void)tick(30);
	expect_log("a refused commit with the bytes of the last is sent again",
	    "write 9: 02 1c 00 c8 00 7f 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

/*
 * The re-acquire guard holds the replayed starts until the parameters are on
 * the wheel. Every existing test has the emission pass run in the same tick
 * as the epoch change, so the slots are clean by the time the guard is
 * evaluated and it never decides anything.
 */
static void
test_the_replay_waits_for_the_parameters(void)
{
	struct t150_effect ef;

	reset_session();
	hello(0);
	load_and_play(0, 0);

	/*
	 * A pass at t=0 puts the emit floor in front of the tick below, which
	 * is what makes the guard decide anything: with the pass free to run
	 * in the same tick as the epoch change, the slots are clean by the
	 * time it is evaluated whichever way it is written.
	 */
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	frame(T150_OP_KEEPALIVE, NULL, 0, 1, T150_OP_OK, T150_ERR_NONE);
	be.epoch++;
	(void)tick(1);
	if (log_contains("41 00 41"))
		fail("the start was replayed before the parameters went");

	/* The tick after the floor carries the parameters, then the start. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 1 + T150_EMIT_MS, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(1 + T150_EMIT_MS);
	expect_log("the parameters go first and the start follows them",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");
}

static void
sine(struct t150_effect *ef, uint8_t slot, int32_t magnitude)
{
	memset(ef, 0, sizeof(*ef));
	ef->kind = T150_EFFECT_SINE;
	ef->slot = slot;
	ef->duration = T150_DURATION_INFINITE;
	ef->gain = T150_DI_MAX;
	ef->u.periodic.magnitude = magnitude;
	ef->u.periodic.period = 50000;
}

/*
 * A game that updates more effects than one pass takes gets its starts back
 * as well. They used to wait until no slot had anything left to send, which
 * under such a game is never. Vibrations, because a constant whose level moves
 * is played again anyway.
 */
static void
test_the_replay_does_not_wait_for_a_busy_game(void)
{
	struct t150_effect ef;
	char play[24];
	int32_t level = 1000;
	uint64_t now;
	uint8_t slot;

	reset_session();
	hello(0);
	for (slot = 0; slot < 2 * T150_EMIT_SLOTS; slot++) {
		uint8_t start[2] = { slot, 1 };

		sine(&ef, slot, level);
		upload_at(&ef, 0);
		frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK,
		    T150_ERR_NONE);
	}
	(void)tick(0);
	(void)tick(T150_EMIT_MS);
	drain_log();

	/* Every slot is owed to the wheel again before each pass. */
	be.epoch++;
	for (now = 10; now < 10 + 4 * T150_EMIT_MS; now += T150_EMIT_MS) {
		level += 500;
		for (slot = 0; slot < 2 * T150_EMIT_SLOTS; slot++) {
			sine(&ef, slot, level);
			upload_at(&ef, now);
		}
		(void)tick(now);
	}
	(void)fflush(logfp);
	for (slot = 0; slot < 2 * T150_EMIT_SLOTS; slot++) {
		(void)snprintf(play, sizeof(play), "write 4: 41 %02x 41 01\n",
		    slot);
		if (strstr(logbuf + consumed, play) == NULL)
			fail("a busy game did not get its starts back");
	}
	drain_log();

	/* Once each: with nothing new to send, nothing is played again. */
	(void)tick(now);
	(void)tick(now + T150_EMIT_MS);
	drain_log();
	now += 2 * T150_EMIT_MS;
	(void)tick(now);
	expect_log("a start the wheel took is not sent again", "");

	/* A stop settles what is owed, so nothing plays it again. */
	be.epoch++;
	(void)tick(now);
	frame(T150_OP_EFFECT_STOP, (const uint8_t *)"\0", 1, now,
	    T150_OP_OK, T150_ERR_NONE);
	drain_log();
	(void)tick(now + T150_EMIT_MS);
	if (log_contains("write 4: 41 00 41"))
		fail("a stopped effect was started again by the replay");

	/* And so does a start the game makes itself, first. */
	be.epoch++;
	now += T150_WATCHDOG_MS;
	(void)tick(now);
	frame(T150_OP_EFFECT_START, (const uint8_t *)"\2\1", 2, now,
	    T150_OP_OK, T150_ERR_NONE);
	drain_log();
	(void)tick(now + T150_EMIT_MS);
	if (log_contains("write 4: 41 02 41"))
		fail("a start the game made was made again by the replay");
}

/*
 * The write happens after the frame that caused it has been answered, so a
 * device error has nowhere to go but the next upload. It is reported there
 * and on nothing else: the proxy drops its socket on an error reply to a
 * keepalive and nothing reconnects, so that would cost the game its force
 * feedback for the life of the process.
 */
static void
test_device_error_is_reported_on_the_next_upload(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);
	drain_log();

	write_fails = 1;
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	write_fails = 0;

	/* A keepalive in between says nothing about it. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);

	ef.u.constant.magnitude = 5000;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 20, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);

	/*
	 * The frame that carried the bad news is not also the frame that got
	 * thrown away: its state was stored before the error was answered.
	 */
	drain_log();
	(void)tick(20 + T150_EMIT_MS);
	expect_log("the upload that reported the error still took effect",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 20\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");

	/* Reported once, not on every upload afterwards. */
	ef.u.constant.magnitude = 2500;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 30, T150_OP_OK,
	    T150_ERR_NONE);
}

/*
 * What a client inherits when it takes the wheel. The gain is unconditional,
 * because nothing else ever set it and a wheel scales every force by it. The
 * range is only sent when the daemon was given one, because no game can ask
 * for it and guessing a number would be worse than leaving the wheel alone.
 */
static void
test_hello_states_the_settings(void)
{
	reset_session();
	sess.range_deg = 900;
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("hello opens the input, sets full gain and the range",
	    "write 2: 42 04\n"
	    "write 2: 43 80\n"
	    "write 4: 40 11 55 d5\n");

	/* Without one, the wheel keeps whatever range it had. */
	reset_session();
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("no range given, none sent",
	    "write 2: 42 04\n"
	    "write 2: 43 80\n");
}

/*
 * A level change costs one packet, and -t puts the other two back.
 *
 * The vendor's own DirectInput capture uploads an effect once and then
 * modulates it with bare update packets, so that is the default. Every write
 * is a synchronous call on the thread a game is waiting for, and two in three
 * of them were re-stating bytes the wheel already had.
 */
static void
test_only_the_packet_that_moved_is_sent(void)
{
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);
	/*
	 * An earlier test moved the backend's epoch, so the first tick of any
	 * session after it re-applies the settings. Take that here rather
	 * than in the middle of an assertion about effect packets.
	 */
	(void)tick(0);
	drain_log();

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	expect_log("the first emission is the whole effect",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");

	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 10);
	(void)tick(10);
	expect_log("a level change is one packet", "write 4: 03 0e 00 20\n");

	/* A change of duration is the effect being redefined, so all three. */
	ef.duration = 2000000;
	upload_at(&ef, 20);
	(void)tick(20);
	expect_log("a change to the commit sends the set",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 20\n"
	    "write 15: 01 00 00 40 d0 07 00 00 00 0e 00 1c 00 00 00\n");

	/*
	 * A constant that is playing is re-played after its level moves, the
	 * way Thrustmaster's own driver does it, and a stopped one is not.
	 * The tester felt the difference when the update went out alone.
	 */
	reset_session();
	hello(0);
	(void)tick(0);
	drain_log();
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 10);
	(void)tick(10);
	expect_log("a playing constant is re-played after its level moves",
	    "write 4: 03 0e 00 20\n"
	    "write 4: 41 00 41 01\n");

	frame(T150_OP_EFFECT_STOP, start, 1, 20, T150_OP_OK, T150_ERR_NONE);
	drain_log();
	ef.u.constant.magnitude = 2500;
	upload_at(&ef, 30);
	(void)tick(30);
	expect_log("a stopped one is not",
	    "write 4: 03 0e 00 10\n");

	/* -t restores the old behaviour for a side by side comparison. */
	reset_session();
	sess.always_triple = 1;
	hello(0);
	(void)tick(0);
	drain_log();
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();
	ef.u.constant.magnitude = 5000;
	upload_at(&ef, 10);
	(void)tick(10);
	expect_log("with -t a level change still sends all three",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 20\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n");
}

/*
 * A game that starts an effect on every frame must not starve the others.
 *
 * The emit deadline is one deadline for the whole session. When a start
 * pushed it, a game whose frames are closer together than the emit period
 * moved it further away than its own next frame, the pass never ran, and
 * every slot the game was not starting kept whatever the wheel already had.
 * Assetto Corsa's physics is 3 ms against a 4 ms period, and its damper went
 * half a second without an update while its constant force was restarted
 * every frame.
 */
static void
test_a_start_every_frame_does_not_starve_other_slots(void)
{
	struct t150_effect ef;
	uint8_t start[2];
	uint64_t t;

	reset_session();
	hello(0);

	/* Slot 0 is the force the game restarts; slot 1 is the damper. */
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_DAMPER;
	ef.slot = 1;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.condition.pos_coeff = 2000;
	ef.u.condition.neg_coeff = 2000;
	upload_at(&ef, 0);
	(void)tick(0);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	/* The surface changes: the damper is re-uploaded once, at 3 ms. */
	ef.u.condition.pos_coeff = 8000;
	ef.u.condition.neg_coeff = 8000;
	upload_at(&ef, 3);

	/*
	 * The game carries on at 3 ms a frame, restarting slot 0 each time.
	 * The damper must still reach the wheel within one emit period.
	 */
	for (t = 3; t <= 40; t += 3) {
		(void)tick(t);
		constant(&ef, 0, (int32_t)(t * 100));
		upload_at(&ef, t);
		frame(T150_OP_EFFECT_START, start, 2, t, T150_OP_OK,
		    T150_ERR_NONE);
	}

	/*
	 * 0x50 is the changed coefficient, on slot 1's parameter key 0x2a.
	 * Its presence anywhere in the burst is the whole assertion: before
	 * the fix this slot was silent for as long as the game kept starting.
	 */
	if (!log_contains("write 11: 05 2a 00 50 50"))
		fail("a start every frame starves the other slots");
}

/*
 * Re-acquiring the wheel scrubs every slot, and the session has no other way
 * to learn that. Without the epoch the coalescer would go on suppressing an
 * upload it believes the wheel already has, and a replugged wheel would stay
 * empty for the rest of the session with nothing said anywhere.
 */
static void
test_backend_epoch_reuploads_everything(void)
{
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	/* The same upload again changes nothing and writes nothing. */
	upload_at(&ef, 10);
	(void)tick(10);
	expect_log("nothing to say before the wheel is re-acquired", "");

	/*
	 * The settings, then the effect, then the start it was playing with,
	 * in that order: the wheel cannot be told to play parameters it does
	 * not have yet.
	 */
	be.epoch++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 20, T150_OP_OK, T150_ERR_NONE);
	(void)tick(20);
	expect_log("a re-acquired wheel gets its settings, effect and start",
	    "write 2: 43 80\n"
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");

	/* Once, not on every tick after it. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 30, T150_OP_OK, T150_ERR_NONE);
	(void)tick(30);
	expect_log("and not again on the tick after", "");
}

/*
 * Which gain goes back matters. The proxy sends DIPROP_FFGAIN when the game
 * sets it and again only after a reconnect, so restoring full scale here was
 * the end of the driver's chosen strength: a wheel re-acquired mid race put
 * every force back to full and nothing anywhere said so.
 */
static void
test_a_re_acquire_restores_the_clients_gain(void)
{
	uint8_t arg[4];

	reset_session();
	hello(0);

	put_u32(arg, 5000);
	frame(T150_OP_SET_GAIN, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("half gain reaches the wheel", "write 2: 43 40\n");

	be.epoch++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	(void)tick(10);
	expect_log("and the wheel gets that back, not full scale",
	    "write 2: 43 40\n");
}

/*
 * And the rotation range, which was the one setting a re-acquire dropped: the
 * daemon went on restating whatever -r was started with, so a client that had
 * set its own lost it the moment the wheel was replugged.
 */
static void
test_a_re_acquire_restores_the_clients_range(void)
{
	uint8_t arg[4];

	reset_session();
	hello(0);

	put_u32(arg, 900);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("900 degrees reaches the wheel", "write 4: 40 11 55 d5\n");

	be.epoch++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	(void)tick(10);
	expect_log("and the wheel gets that back after a re-acquire",
	    "write 2: 43 80\n"
	    "write 4: 40 11 55 d5\n");
}

/*
 * The client's centring spring is device state the wheel forgets, exactly
 * like the gain. The client sets it once and has no reason to say it again.
 */
static void
test_a_re_acquire_restores_the_clients_autocenter(void)
{
	uint8_t arg[4];

	reset_session();
	hello(0);

	put_u32(arg, 10000);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	be.epoch++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	(void)tick(10);
	expect_log("a re-acquired wheel is given the spring back",
	    "write 2: 43 80\n"
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
}

/*
 * -a is what a person wants the wheel to feel like when no game is driving
 * it, which is the whole point of the option: a game that sends no forces at
 * all leaves the wheel limp otherwise. The safe state wrote a hard zero, so
 * the first client to go away undid it and nothing put it back until the
 * wheel was physically replugged.
 */
static void
test_the_safe_state_restores_the_configured_spring(void)
{
	reset_session();
	sess.autocenter = 10000;
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	/* The game goes quiet and the watchdog makes the wheel safe. */
	(void)tick(T150_WATCHDOG_MS);
	expect_log("the effect stops and the wheel keeps the spring it was told",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
}

/*
 * A stop drops whatever was waiting for its slot, which is deliberate: a pass
 * that fired just after a stop would be writing a force to a wheel someone is
 * holding. What it must not do is leave a later start playing parameters the
 * wheel was never given, and the start only flushed when the slot was still
 * marked dirty, which the stop had just cleared.
 */
static void
test_a_start_after_a_stop_still_teaches_the_wheel(void)
{
	struct t150_effect ef;
	uint8_t slot = 0;
	uint8_t start[2];

	reset_session();
	hello(0);

	/* Uploaded, then stopped before the emitter ever ran. */
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_STOP, &slot, 1, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("neither the upload nor the stop writes anything", "");

	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("the start carries the parameters the wheel never got",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");

	/* And a start on a slot the wheel already holds still costs nothing. */
	frame(T150_OP_EFFECT_START, start, 2, 1, T150_OP_OK, T150_ERR_NONE);
	expect_log("a start with nothing to teach is one packet",
	    "write 4: 41 00 41 01\n");
}

/* And with no -a the safe state is the limp wheel it has always been. */
static void
test_the_safe_state_is_limp_without_a_spring(void)
{
	reset_session();
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	(void)tick(T150_WATCHDOG_MS);
	expect_log("no spring asked for, so the wheel is left limp",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");
}

/*
 * A start refused while the wheel was off the bus is still a start the game
 * asked for, and the wheel has to be told about it when it comes back.
 *
 * This is the whole of test 35: two starts were refused during a replug, the
 * daemon forgot they had ever been asked for, the game never asked again
 * because from its side nothing had failed, and the wheel came back with
 * every effect loaded and stopped. Force feedback was gone until the game
 * was restarted.
 */
static void
test_a_refused_start_is_replayed_when_the_wheel_returns(void)
{
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);

	/* The wheel goes: every write fails from here. */
	write_fails = 1;
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	drain_log();

	/* It comes back, which the backend says by moving its epoch. */
	be.epoch++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	(void)tick(10);

	if (!log_contains("write 4: 41 00 41 01"))
		fail("a start refused during a replug is never replayed");
}

/* How many times a phrase appears, for logs where once is the whole point. */
static int
count_substr(const char *hay, const char *needle)
{
	size_t nlen = strlen(needle);
	int n = 0;

	while ((hay = strstr(hay, needle)) != NULL) {
		n++;
		hay += nlen;
	}

	return n;
}

static FILE *cap;
static int cap_saved;

/*
 * Take stderr over for the length of a test, because the -v lines go there
 * and everything else in this file is checked against the packet log.
 *
 * One pair rather than a copy in every test that wants it, and the size check
 * in capture_end is not a buffer check. Everything captured here is bounded to
 * one line per transition or one a second, so a capture that does not fit
 * means a line is being said per call, which is the flood these tests exist to
 * prevent. It says so, rather than leaving an empty string behind for four
 * assertions to fail against, which is what both copies of this used to do.
 */
static int
capture_start(void)
{
	if ((cap = tmpfile()) == NULL) {
		fail("no temporary file for the capture");
		return -1;
	}

	(void)fflush(stderr);
	if ((cap_saved = dup(fileno(stderr))) < 0) {
		(void)fclose(cap);
		cap = NULL;
		fail("cannot take over stderr");
		return -1;
	}
	(void)dup2(fileno(cap), fileno(stderr));

	/*
	 * Last, because the callers answer a failure above by returning, which
	 * skips the capture_end that would have put this back. Set first, a
	 * failed capture left every later -v line printing onto the harness's
	 * own stderr for the rest of the run.
	 */
	sess.verbose = 1;

	return 0;
}

static void
capture_end(char *out, size_t outlen)
{
	long n;

	out[0] = '\0';

	(void)fflush(stderr);
	(void)dup2(cap_saved, fileno(stderr));
	(void)close(cap_saved);

	if ((n = ftell(cap)) >= (long)outlen)
		fail("the log grew past the transitions it should hold");
	else if (n > 0) {
		rewind(cap);
		if (fread(out, 1, (size_t)n, cap) == (size_t)n)
			out[n] = '\0';
	}

	(void)fclose(cap);
	cap = NULL;
	sess.verbose = 0;
}

/*
 * A line that cannot be written is lost, and the ones after it are not. On
 * macOS they were nothing but the daemon's name.
 */
static void
test_a_lost_log_line_is_the_only_one(void)
{
	char said[256];
	int left;

	if (capture_start() != 0)
		return;
	(void)close(fileno(stderr));
	daemon_log("line %d\n", 1);
	left = ferror(stderr);
	/* What a warn(3) that could not be written either leaves. */
	(void)fputs("lost too\n", stderr);
	(void)dup2(fileno(cap), fileno(stderr));
	daemon_log("line %d\n", 2);
	daemon_log("line %d\n", 3);
	capture_end(said, sizeof(said));
	/* Or a Mac would not print what fails from here on. */
	clearerr(stderr);

	if (left)
		fail("a lost log line left its error to the next warn(3)");
	if (strcmp(said, T150_DAEMON_NAME ": line 2\n"
	    T150_DAEMON_NAME ": line 3\n") != 0)
		fail("a log line that was lost took the next ones with it");
}

/*
 * A damper on a slot, which is what the tester's own log holds on slot 1.
 */
static void
damper(struct t150_effect *ef, uint8_t slot)
{
	memset(ef, 0, sizeof(*ef));
	ef->kind = T150_EFFECT_DAMPER;
	ef->slot = slot;
	ef->duration = T150_DURATION_INFINITE;
	ef->gain = T150_DI_MAX;
	ef->u.condition.pos_coeff = 9998;
	ef->u.condition.neg_coeff = 9998;
	ef->u.condition.pos_saturation = 10000;
	ef->u.condition.neg_saturation = 10000;
}


/*
 * An effect the wheel has no name for is said to be sent as another, and not
 * again for each of the updates it is given while it plays. For one that is
 * stopped it is said every time: the ramp check in build.yml counts on that.
 */
static void
test_a_downgrade_is_logged_once(void)
{
	char said[1024];
	uint8_t start[2] = { 1, 1 }, stop[1] = { 1 };
	struct t150_effect ef;
	uint64_t now;

	reset_session();
	hello(0);
	if (capture_start() != 0)
		return;
	damper(&ef, 1);
	ef.kind = T150_EFFECT_FRICTION;
	for (now = 0; now < 100; now += 10) {
		ef.u.condition.pos_coeff -= 100;
		upload_at(&ef, now);
		if (now == 0)
			frame(T150_OP_EFFECT_START, start, 2, now, T150_OP_OK,
			    T150_ERR_NONE);
	}
	ef.kind = T150_EFFECT_INERTIA;
	upload_at(&ef, now);
	frame(T150_OP_EFFECT_STOP, stop, 1, now, T150_OP_OK, T150_ERR_NONE);
	upload_at(&ef, now);
	capture_end(said, sizeof(said));
	if (count_substr(said, "effect 10 sent as") != 1)
		fail("friction was not said once to be sent as a damper");
	if (count_substr(said, "effect 11 sent as") != 2)
		fail("a stopped effect was not said to be sent as another");
}

/*
 * The verbose parameter line has to say which condition it is. A spring
 * resists displacement from a centre and a damper resists velocity, so only
 * one of them can produce a vibration anchored to a position, and the tester
 * reported exactly that at dead centre and again near 135 degrees. The line
 * said "condition" for both and could not settle it.
 *
 * Worth a test rather than an eyeball because a reversed ternary here reads
 * perfectly and would send the next release chasing the wrong effect.
 */
static void
upload_condition_verbose(uint8_t kind, char *out, size_t outlen)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = kind;
	ef.slot = 3;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.condition.center = 0;
	ef.u.condition.pos_coeff = 9998;
	ef.u.condition.neg_coeff = 9998;
	ef.u.condition.pos_saturation = 10000;
	ef.u.condition.neg_saturation = 10000;
	ef.u.condition.deadband = 0;

	if (capture_start() != 0)
		return;

	/*
	 * Any time at all past the one second rate limit, which starts at
	 * zero on a fresh session.
	 */
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 2000, T150_OP_OK,
	    T150_ERR_NONE);

	capture_end(out, outlen);
}

static void
test_the_parameter_log_names_the_condition(void)
{
	char out[4096];

	upload_condition_verbose(T150_EFFECT_SPRING, out, sizeof(out));
	if (strstr(out, "slot 3 spring:") == NULL)
		fail("a spring is logged as a spring");
	if (strstr(out, "deadband 0") == NULL)
		fail("and its deadband is shown");

	upload_condition_verbose(T150_EFFECT_DAMPER, out, sizeof(out));
	if (strstr(out, "slot 3 damper:") == NULL)
		fail("a damper is logged as a damper");

	/*
	 * A game asking for friction gets a damper, and the line has to show
	 * what the wheel was given rather than what was asked for, because
	 * the downgrade already says the latter on its own line.
	 */
	upload_condition_verbose(T150_EFFECT_FRICTION, out, sizeof(out));
	if (strstr(out, "slot 3 damper:") == NULL)
		fail("a downgraded friction is logged as the damper it became");
}


/*
 * The start and stop lines exist to answer one question: was this slot ever
 * started at all? An effect uploaded and never started renders nothing, and
 * a damper the game asks for and never plays looks exactly like a damper the
 * wheel ignores.
 *
 * So the line has to survive the way a real game behaves. Assetto Corsa
 * starts an already playing slot on every frame, which is 333 a second, and a
 * line per call would bury the report it is meant to inform. Only the
 * transition is said.
 */
static void
test_start_and_stop_are_logged_once_per_transition(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t arg[2] = { 3, 1 };
	struct t150_effect ef;
	char out[4096];
	int i;

	reset_session();
	hello(0);

	damper(&ef, 3);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 0, T150_OP_OK,
	    T150_ERR_NONE);

	if (capture_start() != 0)
		return;

	/* Started once, then started again nine times the way a game does. */
	for (i = 0; i < 10; i++)
		frame(T150_OP_EFFECT_START, arg, 2, (uint64_t)(10 + i),
		    T150_OP_OK, T150_ERR_NONE);
	/* Then stopped, and stopped again, which is also something games do. */
	frame(T150_OP_EFFECT_STOP, arg, 1, 100, T150_OP_OK, T150_ERR_NONE);
	frame(T150_OP_EFFECT_STOP, arg, 1, 101, T150_OP_OK, T150_ERR_NONE);

	capture_end(out, sizeof(out));

	if (count_substr(out, "slot 3 damper started") != 1)
		fail("ten starts of one slot say so once");
	if (count_substr(out, "slot 3 damper stopped") != 1)
		fail("and two stops say so once");
	if (strstr(out, "damper started") > strstr(out, "damper stopped"))
		fail("and the start is said before the stop");
}

/*
 * The safe state has to say how long the client was quiet, because nothing
 * else in the log is timestamped and the number was being computed and thrown
 * away. Half a second past the deadline is a game that hitched over a track
 * load; five seconds is a game or a socket that has gone. A report cannot tell
 * those apart from a fixed sentence, and one arrived that could not.
 */
static void
test_the_watchdog_says_how_long_and_what_it_took(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t arg[2] = { 1, 1 };
	struct t150_effect ef;
	char out[4096];

	reset_session();
	hello(0);

	damper(&ef, 1);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, arg, 2, 100, T150_OP_OK, T150_ERR_NONE);

	if (capture_start() != 0)
		return;

	(void)t150_session_tick(&sess, 700);

	capture_end(out, sizeof(out));

	if (strstr(out, "safe state: no frame for 600 ms") == NULL)
		fail("the safe state says how long the client was quiet");
	if (strstr(out, "slot 1 damper stopped by the safe state") == NULL)
		fail("and names the playing slot it took");
}

/*
 * A stop the wheel would not take used to read exactly like one that landed,
 * because the line went out before the write. A wheel left holding a force is
 * the worst thing this daemon can do, so that is the one line that has to be
 * earned rather than announced.
 */
static void
test_a_stop_the_wheel_refused_is_not_logged_as_a_stop(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t arg[2] = { 0, 1 };
	struct t150_effect ef;
	char out[4096];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, arg, 2, 100, T150_OP_OK, T150_ERR_NONE);

	if (capture_start() != 0)
		return;

	write_fails = 1;
	frame(T150_OP_EFFECT_STOP, arg, 1, 110, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	frame(T150_OP_EFFECT_STOP, arg, 1, 111, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;

	capture_end(out, sizeof(out));

	if (count_substr(out,
	    "slot 0 constant could not be stopped: the write failed") != 1)
		fail("a refused stop says the write failed, once");
	if (count_substr(out, "slot 0 constant stopped") != 0)
		fail("and is never logged as a stop that landed");
}

/*
 * A reset is the one thing a game can do that empties every slot with the
 * connection still up, and it said nothing at all. That is the window in which
 * a later start is turned away for a slot the daemon no longer holds, and a
 * log showing neither could not tell that window from a game that never asked
 * for a start in the first place. A whole hardware report was spent on exactly
 * that distinction.
 */
static void
test_a_reset_and_a_stop_all_say_what_they_took(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t one[2] = { 1, 1 };
	struct t150_effect ef;
	char out[4096];

	reset_session();
	hello(0);

	damper(&ef, 1);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, one, 2, 100, T150_OP_OK, T150_ERR_NONE);
	damper(&ef, 2);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);

	if (capture_start() != 0)
		return;

	frame(T150_OP_RESET, NULL, 0, 110, T150_OP_OK, T150_ERR_NONE);
	frame(T150_OP_RESET, NULL, 0, 111, T150_OP_OK, T150_ERR_NONE);

	capture_end(out, sizeof(out));

	if (count_substr(out,
	    "the game reset force feedback, 2 effect(s) released") != 1)
		fail("a reset says how many effects it released");
	if (count_substr(out, "reset force feedback") != 1)
		fail("and the second reset, with nothing left, is silent");

	reset_session();
	hello(0);

	damper(&ef, 1);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, one, 2, 100, T150_OP_OK, T150_ERR_NONE);
	damper(&ef, 2);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	one[0] = 2;
	frame(T150_OP_EFFECT_START, one, 2, 100, T150_OP_OK, T150_ERR_NONE);

	if (capture_start() != 0)
		return;

	frame(T150_OP_STOP_ALL, NULL, 0, 110, T150_OP_OK, T150_ERR_NONE);
	frame(T150_OP_STOP_ALL, NULL, 0, 111, T150_OP_OK, T150_ERR_NONE);

	capture_end(out, sizeof(out));

	if (count_substr(out,
	    "the game stopped every effect, 2 of them playing") != 1)
		fail("a stop-everything says how many were playing");
	if (count_substr(out, "stopped every effect") != 1)
		fail("and the second one, with nothing playing, is silent");
}

/*
 * The started line was printed before the write that carries it, so a start
 * the wheel refused still said "started" and the start that finally landed
 * said nothing: the old guard was the playing flag, which the first refused
 * start had already set. That line is the one a report of this class leans on
 * hardest, because an effect uploaded and never started renders nothing and
 * from here looks exactly like one the wheel ignores.
 */
static void
test_a_refused_start_says_so_once_and_the_good_news_comes_back(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t arg[2] = { 3, 1 };
	struct t150_effect ef;
	char out[4096];
	const char *bad, *good;

	reset_session();
	hello(0);

	damper(&ef, 3);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	/*
	 * So the parameters are already on the wheel and the play packet is
	 * the write that fails below.
	 */
	(void)t150_session_tick(&sess, 110);

	if (capture_start() != 0)
		return;

	write_fails = 1;
	frame(T150_OP_EFFECT_START, arg, 2, 120, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	frame(T150_OP_EFFECT_START, arg, 2, 121, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	frame(T150_OP_EFFECT_START, arg, 2, 122, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	frame(T150_OP_EFFECT_START, arg, 2, 123, T150_OP_OK, T150_ERR_NONE);

	capture_end(out, sizeof(out));

	bad = strstr(out, "slot 3 could not be started: the write failed");
	good = strstr(out, "slot 3 damper started");
	if (count_substr(out, "could not be started") != 1)
		fail("three refused starts say so once");
	if (count_substr(out, "slot 3 damper started") != 1)
		fail("and the one the wheel took says so, which the old guard "
		    "could never do");
	if (bad == NULL || good == NULL || bad > good)
		fail("and the refusal is said before the recovery");
}

/*
 * The flood guard. A game animating a force uploads it and starts it again on
 * every frame, which is Assetto Corsa's shape and the shape of the report this
 * came from, so the latch has to survive a re-upload of a slot that is already
 * loaded.
 */
static void
test_a_re_upload_does_not_repeat_the_start_line(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t arg[2] = { 2, 1 };
	struct t150_effect ef;
	char out[4096];
	int i;

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.slot = 2;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;

	if (capture_start() != 0)
		return;

	for (i = 0; i < 10; i++) {
		ef.u.constant.magnitude = (int32_t)(100 * i);
		frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef),
		    (uint64_t)(3 * i), T150_OP_OK, T150_ERR_NONE);
		frame(T150_OP_EFFECT_START, arg, 2, (uint64_t)(3 * i),
		    T150_OP_OK, T150_ERR_NONE);
	}

	capture_end(out, sizeof(out));

	if (count_substr(out, "slot 2 constant started") != 1)
		fail("ten uploads and ten starts say started once");
}

/*
 * The line the whole of this exists for. A start for a slot the daemon does
 * not hold was refused in complete silence, so a game that asked and was
 * turned away and a game that never asked at all produced byte for byte the
 * same log, and one hardware report could not be taken any further than that.
 */
static void
test_a_start_with_nothing_uploaded_says_so_once(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	uint8_t arg[2] = { 3, 1 };
	uint8_t none[2] = { T150_SLOT_MAX, 1 };
	struct t150_effect ef;
	char out[4096];
	int i;

	reset_session();
	hello(0);

	if (capture_start() != 0)
		return;

	/* A game asking on every frame for a slot that was never loaded. */
	for (i = 0; i < 10; i++)
		frame(T150_OP_EFFECT_START, arg, 2, (uint64_t)(10 + i),
		    T150_OP_ERROR, T150_ERR_BAD_SLOT);
	/* And a client that is not our proxy, naming a slot that cannot exist. */
	frame(T150_OP_EFFECT_START, none, 2, 30, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);
	frame(T150_OP_EFFECT_START, none, 2, 31, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);

	/* Loading the slot makes the next answer news again. */
	damper(&ef, 3);
	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 40, T150_OP_OK,
	    T150_ERR_NONE);
	frame(T150_OP_EFFECT_START, arg, 2, 40, T150_OP_OK, T150_ERR_NONE);

	capture_end(out, sizeof(out));

	if (count_substr(out,
	    "slot 3 could not be started: nothing is uploaded to it") != 1)
		fail("ten starts of an empty slot say so once");
	if (count_substr(out, "which does not exist") != 1)
		fail("and a slot that cannot exist says so once");
	if (count_substr(out, "slot 3 damper started") != 1)
		fail("and loading the slot lets the next answer be said");
}

/*
 * A slot inherited from a displaced client is marked used and holds nothing.
 * A start on one of those reached flush_slot, which cannot encode a kind that
 * was never set and returns before writing anything, so the log said the write
 * had failed when nothing had been written, about an effect it had to call
 * "nothing". The refusal has to be the one that names an empty slot.
 */
static void
test_a_start_on_an_inherited_slot_is_not_a_failed_write(void)
{
	struct t150_session next;
	struct t150_effect ef;
	uint8_t start[2] = { 3, 1 };
	char out[4096];

	reset_session();
	hello(0);

	constant(&ef, 3, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);

	/* A refused stop is what leaves a debt to inherit. */
	write_fails = 1;
	t150_session_panic(&sess, NULL);
	write_fails = 0;

	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	drain_log();
	hello(0);
	drain_log();

	if (!sess.slots[3].used || sess.slots[3].ef.kind != T150_EFFECT_NONE)
		fail("the inherited slot is used and holds nothing");

	if (capture_start() != 0)
		return;

	frame(T150_OP_EFFECT_START, start, 2, 10, T150_OP_ERROR,
	    T150_ERR_BAD_SLOT);

	capture_end(out, sizeof(out));

	if (count_substr(out,
	    "slot 3 could not be started: nothing is uploaded to it") != 1)
		fail("an inherited slot says nothing is uploaded to it");
	if (strstr(out, "the write failed") != NULL)
		fail("and never says a write failed when none was tried");
}

/*
 * A game setting its device gain to zero silences every force on the wheel and
 * left a log that looked perfectly healthy: effects uploaded, started and
 * answered, and a wheel doing nothing. do_setting printed on no path at all,
 * and a whole hardware report was read without knowing whether that had
 * happened.
 */
static void
test_the_game_setting_its_gain_says_so_when_it_moves(void)
{
	uint8_t arg[4] = { 0, 0, 0, 0 };
	char out[4096];

	reset_session();
	hello(0);

	if (capture_start() != 0)
		return;

	/* Off, which is the case that matters, then the same again. */
	frame(T150_OP_SET_GAIN, arg, 4, 10, T150_OP_OK, T150_ERR_NONE);
	frame(T150_OP_SET_GAIN, arg, 4, 11, T150_OP_OK, T150_ERR_NONE);
	/* And back up, which is news again. */
	arg[0] = (uint8_t)(T150_DI_MAX & 0xff);
	arg[1] = (uint8_t)((T150_DI_MAX >> 8) & 0xff);
	frame(T150_OP_SET_GAIN, arg, 4, 12, T150_OP_OK, T150_ERR_NONE);

	capture_end(out, sizeof(out));

	if (count_substr(out, "the game set the device gain to 0 of") != 1)
		fail("a game setting its gain to zero says so once");
	if (count_substr(out, "the game set the device gain to 10000 of") != 1)
		fail("and putting it back is news again");
}

/*
 * The replay announced the start and then discarded the wheel's answer, so a
 * replay the wheel refused was reported as a force that had come back, and it
 * said so again on every tick for as long as it kept failing. It was the one
 * verbose line in the file whose repeat rate the game did not set.
 */
static void
test_the_replay_does_not_announce_a_start_the_wheel_refused(void)
{
	struct t150_effect ef;
	char out[4096];
	const char *bad, *good;

	reset_session();
	hello(0);
	load_and_play(0, 0);

	/* A pass at t=0 puts the emit floor in front of the ticks below. */
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	(void)tick(0);
	drain_log();

	if (capture_start() != 0)
		return;

	frame(T150_OP_KEEPALIVE, NULL, 0, 1, T150_OP_OK, T150_ERR_NONE);
	be.epoch++;
	(void)tick(1);

	/*
	 * The three parameter packets land and the play packet is the one the
	 * wheel refuses, which is the case the old line got wrong.
	 */
	fail_write_number(4);
	frame(T150_OP_KEEPALIVE, NULL, 0, 1 + T150_EMIT_MS, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(1 + T150_EMIT_MS);
	(void)tick(1 + 2 * T150_EMIT_MS);

	capture_end(out, sizeof(out));

	bad = strstr(out, "could not be started");
	good = strstr(out, "slot 0 constant started, the wheel had been away");
	if (count_substr(out, "could not be started") != 1)
		fail("a replay the wheel refused says so once");
	if (count_substr(out, "the wheel had been away") != 1)
		fail("and the replay that lands says so once");
	if (bad == NULL || good == NULL || bad > good)
		fail("and the refusal comes before the recovery");
}

/*
 * The watchdog cannot tell a game that has gone from a game that went quiet,
 * so it assumes the first. A frame arriving afterwards proves it wrong, and
 * until now nothing acted on that: the safe state had emptied every slot, the
 * game had no idea any of it had happened, and a game that starts an effect
 * once and then only modulates it - which is every road force - never asked
 * for a start again. Parameters flowed for the rest of the session and no play
 * packet was ever sent. RESEARCH.md A53.
 */
static void
test_the_watchdog_gives_the_force_back_when_the_game_returns(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	(void)tick(100 + T150_WATCHDOG_MS);
	expect_log("the watchdog stops the force and releases the wheel",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/*
	 * A bare keepalive, which is all a game that is merely slow sends. The
	 * frame itself writes nothing: the play waits for the tick, so that
	 * parameters always reach the wheel before it is told to play them.
	 */
	frame(T150_OP_KEEPALIVE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	expect_log("the frame that proves the game is there writes nothing",
	    "");

	/*
	 * And nothing but the play, because the slot kept its record of what
	 * the wheel holds: the safe state sent a stop, and there is no erase
	 * packet, so the effect really is still loaded.
	 */
	(void)tick(700);
	expect_log("the force the watchdog took is put back",
	    "write 4: 41 00 41 01\n");
}

/*
 * The spring the game set is the other thing the watchdog takes: the safe
 * state leaves the wheel at -a. The connection never dropped, so the game has
 * no reason to say its own again, and one that had turned the spring off drove
 * the rest of the session against -a.
 */
static void
test_the_watchdog_gives_the_spring_back_when_the_game_returns(void)
{
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);

	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 100, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	(void)tick(100 + T150_WATCHDOG_MS);
	expect_log("the watchdog leaves the wheel at the configured spring",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	expect_log("the game that is still there gets its own back",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 710, T150_OP_OK, T150_ERR_NONE);
	(void)tick(710);
	expect_log("once, not on every frame after", "");

	/* A second silence takes it away again, and a second return. */
	(void)tick(710 + T150_WATCHDOG_MS);
	expect_log("a second silence puts the configured spring back",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
	frame(T150_OP_KEEPALIVE, NULL, 0, 1400, T150_OP_OK, T150_ERR_NONE);
	expect_log("and a second return undoes it again",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");
}

/*
 * A game that never set a spring has none to be given back, and one that has
 * really gone gets nothing: the wheel stays at -a.
 */
static void
test_a_spring_nobody_set_is_not_put_back(void)
{
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	load_and_play(0, 0);
	(void)tick(0);
	drain_log();

	(void)tick(T150_WATCHDOG_MS);
	drain_log();
	frame(T150_OP_KEEPALIVE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	expect_log("a game with no spring of its own writes none", "");

	/*
	 * One that set a spring, went quiet, and then said goodbye is not
	 * owed it: the goodbye's safe state leaves the wheel at -a and the
	 * game's own spring is not written on the way.
	 */
	reset_session();
	sess.autocenter = 10000;
	hello(0);
	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(T150_WATCHDOG_MS);
	drain_log();
	frame(T150_OP_BYE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	expect_log("a goodbye after a silence writes only the -a spring",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
	frame(T150_OP_KEEPALIVE, NULL, 0, 710, T150_OP_ERROR,
	    T150_ERR_BAD_TOKEN);
	(void)tick(710 + T150_WATCHDOG_MS);
	expect_log("and nothing after it", "");
}

/*
 * A spring the wheel refuses on the way back stays owed. The connection holds,
 * so the proxy believes it said it and will not say it again, and the next
 * frame is the only thing left to try.
 */
static void
test_a_refused_spring_is_tried_again(void)
{
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(T150_WATCHDOG_MS);
	drain_log();

	fail_write_number(1);
	frame(T150_OP_KEEPALIVE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	fail_write_number(0);
	expect_log("the first packet back is refused",
	    "write 4: 40 04 00 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 710, T150_OP_OK, T150_ERR_NONE);
	expect_log("and the next frame says the whole spring again",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 720, T150_OP_OK, T150_ERR_NONE);
	expect_log("once it is taken, no more", "");
}

/*
 * A wheel replugged while the game was quiet. The re-acquire states the gain
 * but not the spring the watchdog parked, which would put the game's spring
 * on a wheel nobody is driving; the watchdog leaves it at -a, and the game
 * that returns still gets its own back.
 */
static void
test_a_parked_spring_survives_a_replug(void)
{
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(T150_WATCHDOG_MS);
	drain_log();

	be.epoch++;
	(void)tick(T150_WATCHDOG_MS + 10);
	(void)tick(2 * T150_WATCHDOG_MS + 20);
	expect_log("the re-acquire states the gain but not the parked spring",
	    "write 2: 43 80\n"
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 3 * T150_WATCHDOG_MS, T150_OP_OK,
	    T150_ERR_NONE);
	expect_log("the game returning after a replug gets its spring back",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");
}

/*
 * A device setting the wheel refuses after it was queued. The writer can only
 * count it, and nothing compares a setting against what the wheel holds, so
 * the gain a game asked for used to stay wrong for the rest of the session.
 * The tick that sees the count restates the settings, and the spring among
 * them is whichever the wheel should be holding: -a while the game has none
 * of its own, the game's once it has.
 */
static void
test_a_queued_setting_the_wheel_refused_is_restated(void)
{
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	use_deferred_backend();

	put_u32(arg, 5000);
	frame(T150_OP_SET_GAIN, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();
	(void)tick(10);
	deferred_run();
	expect_log("a refused gain is said again, with the -a spring",
	    "write 2: 43 40\n"
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	/*
	 * A second loss inside the same watchdog period waits for the period
	 * to end, so a wheel refusing everything is not sent the settings on
	 * every frame.
	 */
	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 20, T150_OP_OK, T150_ERR_NONE);
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();
	(void)tick(30);
	deferred_run();
	expect_log("a second loss in the same period waits", "");
	frame(T150_OP_KEEPALIVE, NULL, 0, 10 + T150_WATCHDOG_MS, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(10 + T150_WATCHDOG_MS);
	deferred_run();
	expect_log("and then the game's own spring is said again",
	    "write 2: 43 40\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 20 + T150_WATCHDOG_MS, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(20 + T150_WATCHDOG_MS);
	deferred_run();
	expect_log("and nothing more once the wheel has them", "");

	use_normal_backend();
}

/*
 * A loss seen on the tick the watchdog fires. The safe state goes out alone,
 * the gain waits for the client and comes back with it, and only the spring,
 * which arms nothing, is said while the client is quiet.
 */
static void
test_a_loss_at_the_watchdog_waits_for_the_client(void)
{
	uint8_t start[2] = { 0, 1 };
	struct t150_effect ef;

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	use_deferred_backend();
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	deferred_run();
	drain_log();

	be.lost++;
	(void)tick(T150_WATCHDOG_MS);
	deferred_run();
	expect_log("the watchdog's safe state goes out alone",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
	if (!sess.slots[0].restart_owed)
		fail("the slot the watchdog stopped is parked");

	/*
	 * While the client is quiet only the spring is said, since it arms
	 * nothing; the gain waits for the client.
	 */
	(void)tick(2 * T150_WATCHDOG_MS);
	deferred_run();
	expect_log("only the -a spring is restated while the client is quiet",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	frame(T150_OP_KEEPALIVE, NULL, 0, 2 * T150_WATCHDOG_MS + 10,
	    T150_OP_OK, T150_ERR_NONE);
	(void)tick(2 * T150_WATCHDOG_MS + 10);
	deferred_run();
	/*
	 * The settings first, then the effect taught again, since the loss
	 * made the session forget what the wheel holds, then the play.
	 */
	expect_log("the client back, the gain and its force come back",
	    "write 2: 43 80\n"
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");

	use_normal_backend();
}

/*
 * A session that displaced another one is marked pending for life, so a
 * restate that skips pending sessions would never reach the client that took
 * the wheel over.
 */
static void
test_a_promoted_session_restates_its_settings(void)
{
	uint8_t arg[4];

	reset_session();
	sess.pending = 1;
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	(void)tick(0);
	expect_log("a promoted session states its settings on its first tick",
	    "write 2: 42 04\n"
	    "write 2: 43 80\n");
	use_deferred_backend();
	put_u32(arg, 5000);
	frame(T150_OP_SET_GAIN, arg, 4, 10, T150_OP_OK, T150_ERR_NONE);
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();
	(void)tick(20);
	deferred_run();
	expect_log("a promoted session's refused gain is said again",
	    "write 2: 43 40\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	use_normal_backend();
}

/*
 * A promoted session whose first tick also sees a loss: the outgoing
 * session's -a may be what the wheel refused. The owed settings never state
 * -a, so they must not stand in for the restate's spring.
 */
static void
test_a_promoted_session_restates_a_lost_spring(void)
{
	reset_session();
	sess.autocenter = 10000;
	sess.pending = 1;
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	drain_log();
	be.lost++;
	(void)tick(0);
	expect_log("the owed gain and the lost -a both go",
	    "write 2: 43 80\n"
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
}

/*
 * The watchdog's own -a refused while the client stays quiet. The game's
 * spring would stay on a wheel nobody is driving until the client spoke or
 * went, so the spring is said again without waiting for it.
 */
static void
test_a_refused_watchdog_spring_is_restated_while_quiet(void)
{
	uint8_t arg[4];

	reset_session();
	hello(0);
	use_deferred_backend();
	put_u32(arg, 10000);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	deferred_run();
	drain_log();

	(void)tick(T150_WATCHDOG_MS);
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();
	(void)tick(T150_WATCHDOG_MS + 10);
	deferred_run();
	expect_log("the refused -a goes again with the client still quiet",
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	use_normal_backend();
}

/*
 * The spring has a clock of its own. A wheel that refuses every packet loses
 * each restated -a too, and without the limit that would be two packets on
 * every tick for as long as it refuses, with nobody connected.
 */
static void
test_a_lost_spring_is_restated_once_a_period(void)
{
	reset_session();
	sess.autocenter = 10000;
	drain_log();

	be.lost++;
	(void)tick(10);
	expect_log("the first loss restates -a",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
	be.lost++;
	(void)tick(20);
	expect_log("a second loss inside the period waits", "");
	(void)tick(10 + T150_WATCHDOG_MS);
	expect_log("and goes when the period is up",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
}

/*
 * A client gone, the -a its safe state wrote refused after it was queued, and
 * the next client accepted before any tick saw the refusal: main.c replaces
 * the session, and the new one starts from the lost count that already holds
 * it. The spring is a debt like an unpaid stop, and travels the same way.
 */
static void
test_a_lost_spring_survives_a_quick_reconnect(void)
{
	struct t150_session next;
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	use_deferred_backend();
	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	deferred_run();

	t150_session_end(&sess, "the client went");
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();

	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	sess.autocenter = 10000;
	(void)tick(10);
	deferred_run();
	expect_log("the new session restates the -a the old one lost",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	/*
	 * And a reconnect with nothing refused carries nothing, looked at past
	 * the spring's clock so a wrongly carried debt would show.
	 */
	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	sess.autocenter = 10000;
	(void)tick(20 + T150_WATCHDOG_MS);
	deferred_run();
	expect_log("a clean reconnect writes nothing", "");

	/*
	 * A spring the old session owed but was holding back for its rate
	 * limit goes across too, still on the old session's clock.
	 */
	be.lost++;
	(void)tick(30 + T150_WATCHDOG_MS);
	deferred_run();
	expect_log("a loss past the clock says -a at once",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");
	be.lost++;
	(void)tick(40 + T150_WATCHDOG_MS);
	deferred_run();
	expect_log("a second loss waits out the period", "");
	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	sess.autocenter = 10000;
	(void)tick(50 + T150_WATCHDOG_MS);
	deferred_run();
	expect_log("the new session keeps the old clock", "");
	(void)tick(30 + 2 * T150_WATCHDOG_MS);
	deferred_run();
	expect_log("and says the spring when it is up",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	/*
	 * A refusal landing after the next client was accepted is not in the
	 * count the newcomer started from, so nothing is owed at the hand
	 * over. The clock goes across all the same, so the newcomer's own
	 * sight of the rise waits out the period rather than saying -a again
	 * at once, which a client reconnecting in a loop would turn into a
	 * spring on every connection.
	 */
	t150_session_init(&next, &be, TOKEN);
	t150_session_inherit_debts(&next, &sess);
	sess = next;
	sess.autocenter = 10000;
	be.lost++;
	(void)tick(40 + 2 * T150_WATCHDOG_MS);
	deferred_run();
	expect_log("a refusal after the accept waits out the carried clock",
	    "");
	(void)tick(30 + 3 * T150_WATCHDOG_MS);
	deferred_run();
	expect_log("and goes when it is up",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	use_normal_backend();
}

/*
 * A re-acquire and a loss in the same tick. The re-acquire has just stated
 * every setting to a wheel that forgot them, so the loss adds nothing.
 */
static void
test_a_loss_with_a_reacquire_states_once(void)
{
	reset_session();
	hello(0);
	drain_log();

	be.epoch++;
	be.lost++;
	frame(T150_OP_KEEPALIVE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	(void)tick(10);
	expect_log("the settings go once", "write 2: 43 80\n");
	frame(T150_OP_KEEPALIVE, NULL, 0, 20, T150_OP_OK, T150_ERR_NONE);
	(void)tick(20);
	expect_log("and not again on the next tick", "");
}

/*
 * A client gone, and the -a spring the safe state wrote refused after it was
 * queued. Nothing else would ever put it back, and the wheel was left with
 * whatever spring the game had on it.
 */
static void
test_a_refused_spring_after_goodbye_is_restated(void)
{
	uint8_t arg[4];

	reset_session();
	sess.autocenter = 10000;
	hello(0);
	use_deferred_backend();
	put_u32(arg, 0);
	frame(T150_OP_SET_AUTOCENTER, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	deferred_run();
	drain_log();

	frame(T150_OP_BYE, NULL, 0, 10, T150_OP_OK, T150_ERR_NONE);
	deferred_refuse_at = 1;
	deferred_run();
	drain_log();
	(void)tick(20);
	deferred_run();
	expect_log("the refused -a is written again with nobody connected",
	    "write 4: 40 03 64 00\n"
	    "write 4: 40 04 01 00\n");

	use_normal_backend();
}

/*
 * And a client that does not come back gets nothing at all. This is the half
 * that matters: the watchdog exists because a wheel left holding a force pulls
 * at whoever is holding it, and no amount of recovery may put one back on a
 * wheel nobody is driving.
 *
 * A ramp, because it is the case that decides where the intent is kept. The
 * daemon walks a ramp itself, so a parked one whose playing flag had been left
 * standing would go on sliding, dirty itself and be re-played by the emitter
 * with no client anywhere.
 */
static void
test_a_client_that_never_returns_leaves_the_wheel_stopped(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.duration = 4000000;	/* four seconds of slide */
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = 0;
	ef.u.ramp.end = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	drain_log();

	(void)tick(100 + T150_WATCHDOG_MS);
	expect_log("the watchdog stops the ramp and releases the wheel",
	    "write 4: 41 00 00 01\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/* Seconds of ticks, well inside the ramp's own duration. */
	(void)tick(1000);
	(void)tick(1500);
	(void)tick(2000);
	(void)tick(3000);
	expect_log("a parked ramp does not slide back onto the wheel", "");
}

/*
 * An effect whose own window passed while the client was quiet is not put
 * back. The game asked for a force of a stated length, that length is over,
 * and starting it again would be playing something nobody asked to hear
 * twice. It stays loaded, like every other stop.
 */
static void
test_an_effect_that_ended_is_not_put_back(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = 200000;	/* a fifth of a second, one pass */
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);

	/* Its own end comes first, then the watchdog. */
	(void)tick(400);
	(void)tick(100 + T150_WATCHDOG_MS);
	drain_log();

	frame(T150_OP_KEEPALIVE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	(void)tick(700);
	expect_log("an effect that had already ended is not started again", "");
}

/*
 * What the game asks for in the frame that brings it back wins. The intent is
 * restored before the operation is looked at, so a stop arriving now is the
 * game's own and goes down over it.
 */
static void
test_the_games_own_stop_wins_over_the_recovery(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2], slot = 0;

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	(void)tick(100 + T150_WATCHDOG_MS);
	drain_log();

	/*
	 * The stop is sent even though the wheel is already stopped, which is
	 * the conservative answer and costs one packet: the daemon has just
	 * told itself the game may want this running again.
	 */
	frame(T150_OP_EFFECT_STOP, &slot, 1, 700, T150_OP_OK, T150_ERR_NONE);
	expect_log("the game's own stop goes down", "write 4: 41 00 00 01\n");

	(void)tick(700);
	(void)tick(800);
	expect_log("and nothing puts the force back after it", "");
}

/*
 * Three different things ask for a replay and the line said "the wheel had
 * been away" for all of them, which is true of exactly one. A dropped packet
 * leaves the wheel where it was, and a client coming back after the watchdog
 * has not lost a wheel at all: a reader chasing a report would be sent looking
 * for a replug that never happened.
 */
static void
test_the_replay_says_why_it_is_replaying(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];
	char out[2048];

	reset_session();
	hello(0);
	if (capture_start() != 0)
		return;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	(void)tick(100 + T150_WATCHDOG_MS);
	frame(T150_OP_KEEPALIVE, NULL, 0, 700, T150_OP_OK, T150_ERR_NONE);
	(void)tick(700);
	capture_end(out, sizeof(out));

	if (count_substr(out, "putting back 1 effect(s)") != 1)
		fail("the recovery says how much it put back, once");
	if (count_substr(out, "the game was still there") != 1)
		fail("and the start it replays says why it was replayed");
	if (strstr(out, "the wheel had been away") != NULL)
		fail("a client coming back is not a wheel that went away");
}


/*
 * Every hook the logging backend does not use is still assigned.
 *
 * The session calls the optional ones on a plain non-NULL test, so one left
 * holding whatever was on a caller's stack is a jump into nothing, and drain is
 * called from the safe state, which is the one path whose failure leaves a
 * force on somebody's hands. Poisoned on the way in, because a zeroed struct
 * would pass this whether or not the backend assigned anything.
 */
static void
test_the_logging_backend_fills_in_every_hook(void)
{
	/*
	 * A copy, so the check below can tell the wheel it was given from the
	 * only wheel there is.
	 */
	struct t150_wheel copy = t150_wheel_t150;
	struct t150_backend spare;

	if (t150_backend_fake(&spare, NULL, logfp) == 0)
		fail("the logging backend took no wheel at all");

	memset(&spare, 0xa5, sizeof(spare));
	if (t150_backend_fake(&spare, &copy, logfp) != 0) {
		fail("the logging backend refused a second instance");
		return;
	}

	if (spare.write == NULL)
		fail("the logging backend has no write");
	if (spare.wheel != &copy)
		fail("the logging backend lost the wheel it was given");
	if (spare.close != NULL || spare.tick != NULL || spare.idle != NULL ||
	    spare.drain != NULL)
		fail("a hook the logging backend does not use is not NULL");
	if (atomic_load(&spare.epoch) != 0 || atomic_load(&spare.lost) != 0)
		fail("the logging backend left a counter unassigned");
}


/*
 * The T150's scrub, which only the macOS backend sends and so nothing else
 * here sees: one stop for every slot, in slot order, the stop being the
 * control packet daemon_check already expects of a stop. And an operation
 * handed less room than its sequence needs gives nothing at all rather than
 * the part that fits, which is the contract t150d.h states and the one every
 * caller relies on when it treats 0 as a failed write.
 */
static void
test_the_t150_descriptor(void)
{
	const struct t150_wheel *wh = &t150_wheel_t150;
	struct t150_wire seq[T150_SEQ_MAX];
	size_t i, n;

	n = wh->scrub(seq, T150_SEQ_MAX);
	if (n != T150_SLOT_MAX) {
		fail("the scrub is not one packet per slot");
		return;
	}
	for (i = 0; i < n; i++) {
		const uint8_t want[4] = { 0x41, (uint8_t)i, 0x00, 0x01 };

		if (seq[i].len != sizeof(want) ||
		    memcmp(seq[i].buf, want, sizeof(want)) != 0)
			fail("a scrub packet is not a stop of its own slot");
	}

	if (wh->scrub(seq, T150_SLOT_MAX - 1) != 0)
		fail("a scrub with room for fifteen stops sent some");
	if (wh->autocenter(seq, 1, 0) != 0)
		fail("an autocentre with room for one packet sent it");
	if (wh->input(seq, 0, 1) != 0 || wh->gain(seq, 0, 10000) != 0 ||
	    wh->range(seq, 0, 900) != 0)
		fail("an operation with no room gave a packet");
}

/* ------------------------------------------------------------------ */
/*
 * The G923's path: the same session, driven through the host mixer.
 *
 * Every packet below is a classic Logitech command of seven bytes, worked
 * out by hand from RESEARCH.md G3 and G8: slot 0 is the constant force, its
 * byte 0x80 + level * 128 / 10000, stopped rather than sent 0x80 (G14), and
 * the header is 0x10 shifted by the slot plus 0x01 to load, 0x0c to update
 * or 0x03 to stop.
 */

static struct t150_backend gbe;
static struct t150_session gsess;

#define G_SLOTS_QUIET							\
	"write 7: 23 00 00 00 00 00 00\n"				\
	"write 7: 43 00 00 00 00 00 00\n"				\
	"write 7: 83 00 00 00 00 00 00\n"

static void
g_reset(void)
{
	write_fails = 0;
	t150_session_init(&gsess, &gbe, TOKEN);
	drain_log();
}

static void
g_frame(uint8_t op, const uint8_t *payload, size_t len, uint64_t now,
    uint8_t want_op, enum t150_proto_err want_err)
{
	frame_on(&gsess, op, payload, len, now, want_op, want_err);
}

static void
g_upload(struct t150_effect *ef, uint64_t now)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];

	g_frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, ef), now, T150_OP_OK,
	    T150_ERR_NONE);
}

static void
g_start(uint8_t slot, uint64_t now)
{
	uint8_t p[2] = { slot, 1 };

	g_frame(T150_OP_EFFECT_START, p, 2, now, T150_OP_OK, T150_ERR_NONE);
}

static void
g_setting(uint8_t op, uint32_t v, uint64_t now, uint8_t want_op,
    enum t150_proto_err want_err)
{
	uint8_t p[4];

	put_u32(p, v);
	g_frame(op, p, 4, now, want_op, want_err);
}

/*
 * A hello and the first pass, which states every slot because the mixer of
 * a new session knows nothing about the wheel.
 */
static void
g_hello(uint64_t now)
{
	g_frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, now,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("a G923 hello writes nothing: no input, no gain", "");
	(void)t150_session_tick(&gsess, now);
	expect_log("the first pass states every slot",
	    "write 7: 13 00 00 00 00 00 00\n" G_SLOTS_QUIET);
}

static void
test_g923_constant(void)
{
	struct t150_effect ef;
	uint8_t slot0 = 0;
	unsigned int wait;

	g_reset();
	g_hello(0);

	constant(&ef, 0, 5000);
	g_upload(&ef, 1);
	expect_log("a G923 upload writes nothing by itself", "");
	(void)t150_session_tick(&gsess, 1 + T150_EMIT_MS);
	expect_log("a stopped slot is not rendered", "");

	/* 5000 is 0x80 + 64, loaded since the slot is stopped. */
	g_start(0, 10);
	expect_log("a start renders the constant",
	    "write 7: 11 00 c0 00 00 00 00\n");

	wait = t150_session_tick(&gsess, 12);
	expect_log("an unchanged constant is not sent again", "");
	if (wait <= T150_MIX_PERIOD_MS)
		fail("a plain constant kept the session waking for the mixer");

	/* A re-upload of a playing slot reaches the wheel with the emitter. */
	constant(&ef, 0, -5000);
	g_upload(&ef, 20);
	(void)t150_session_tick(&gsess, 20 + T150_EMIT_MS);
	expect_log("a re-upload moves the force",
	    "write 7: 1c 00 40 00 00 00 00\n");

	/* Half the device gain: -2500 is 0x80 - 32. */
	g_setting(T150_OP_SET_GAIN, 5000, 30, T150_OP_OK, T150_ERR_NONE);
	expect_log("the device gain is applied by the mixer",
	    "write 7: 1c 00 60 00 00 00 00\n");

	/*
	 * A gain the wheel did not take is not remembered, as on the T150:
	 * the next pass, which states every slot because the failure left
	 * the mixer knowing nothing, is at the half gain set above, -2500.
	 */
	write_fails = 1;
	g_setting(T150_OP_SET_GAIN, T150_DI_MAX, 35, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	if (gsess.gain != 5000)
		fail("a gain the wheel refused was remembered");
	(void)t150_session_tick(&gsess, 38);
	expect_log("the refused gain left the force where it was",
	    "write 7: 11 00 60 00 00 00 00\n" G_SLOTS_QUIET);

	g_frame(T150_OP_EFFECT_STOP, &slot0, 1, 40, T150_OP_OK, T150_ERR_NONE);
	expect_log("a stop takes the force off",
	    "write 7: 13 00 00 00 00 00 00\n");
}

/*
 * A game that repeats itself from one time to another, as a stuck one does:
 * the same upload and a start of what plays already, ten times a second.
 */
static void
repeat_on(struct t150_session *s, struct t150_effect *ef, uint64_t from,
    uint64_t to)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN], start[2];

	start[0] = ef->slot;
	start[1] = 1;
	for (; from <= to; from += 100) {
		frame_on(s, T150_OP_EFFECT_UPLOAD, buf, pack(buf, ef), from,
		    T150_OP_OK, T150_ERR_NONE);
		frame_on(s, T150_OP_EFFECT_START, start, 2, from, T150_OP_OK,
		    T150_ERR_NONE);
		(void)t150_session_tick(s, from);
	}
}

/* And one that says nothing, with its proxy's keepalive to speak for it. */
static void
keep_alive(uint64_t from, uint64_t to)
{
	for (; from <= to; from += 100) {
		frame(T150_OP_KEEPALIVE, NULL, 0, from, T150_OP_OK,
		    T150_ERR_NONE);
		(void)tick(from);
	}
}

/*
 * A constant at full strength that nothing changes is let go of, whether the
 * game goes on asking for it or says nothing at all, and the next force it
 * asks for is felt at once.
 */
static void
test_a_stuck_full_force_is_let_go(void)
{
	struct t150_effect ef;
	char out[8192];

	reset_session();
	hello(0);
	constant(&ef, 0, -T150_DI_MAX);
	if (capture_start() != 0)
		return;
	repeat_on(&sess, &ef, 0, T150_FULL_FORCE_MS - 100);
	if (log_contains("03 0e 00 00"))
		fail("a full force was let go of before its time");
	repeat_on(&sess, &ef, T150_FULL_FORCE_MS, T150_FULL_FORCE_MS);
	expect_log("a stuck full force is let go of",
	    "write 4: 41 00 41 01\n"
	    "write 4: 03 0e 00 00\n"
	    "write 4: 41 00 41 01\n");
	repeat_on(&sess, &ef, 15100, 60000);
	if (log_contains("03 0e"))
		fail("a force the wheel was let go of came back unchanged");

	/* The other way round is another force, with a time of its own. */
	ef.u.constant.magnitude = T150_DI_MAX;
	upload_at(&ef, 60100);
	(void)tick(60100);
	expect_log("another force is felt at once",
	    "write 4: 03 0e 00 40\n"
	    "write 4: 41 00 41 01\n");
	keep_alive(60200, 75000);
	expect_log("which has as long as the first", "");
	keep_alive(75100, 75100);
	expect_log("and is let go of from a game that hangs too",
	    "write 4: 03 0e 00 00\n"
	    "write 4: 41 00 41 01\n");

	capture_end(out, sizeof(out));
	if (count_substr(out, "letting go of the wheel") != 2)
		fail("each letting go is not said once");
	if (count_substr(out, "the wheel has it again") != 1)
		fail("a force that came back is not said once");
}

/*
 * Nor is one whose direction moves at a strength that does not, a jolt that
 * ends and is played again, or an effect that is no constant.
 */
static void
test_other_full_effects_are_left_alone(void)
{
	struct t150_effect ef;
	uint64_t t;

	reset_session();
	hello(0);
	constant(&ef, 0, T150_DI_MAX);
	for (t = 0; t < 40000; t += 10000) {
		ef.direction = ef.direction == 9000 ? 27000 : 9000;
		repeat_on(&sess, &ef, t, t + 9900);
	}
	if (log_contains("03 0e 00 00"))
		fail("a full force that changes sides was let go of");

	reset_session();
	hello(0);
	constant(&ef, 0, T150_DI_MAX);
	ef.duration = 1000000;
	for (t = 0; t < 40000; t += 1100) {
		repeat_on(&sess, &ef, t, t);
		keep_alive(t + 100, t + 1000);
	}
	if (log_contains("03 0e 00 00"))
		fail("a jolt played again and again was let go of");

	reset_session();
	hello(0);
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.condition.center = T150_DI_MAX;
	ef.u.condition.pos_coeff = T150_DI_MAX;
	ef.u.condition.neg_coeff = T150_DI_MAX;
	ef.u.condition.pos_saturation = T150_DI_MAX;
	ef.u.condition.neg_saturation = T150_DI_MAX;
	repeat_on(&sess, &ef, 0, 0);
	keep_alive(100, 40000);
	if (sess.slots[0].let_go)
		fail("a spring was let go of");

	ef.kind = T150_EFFECT_RAMP;
	ef.duration = 60000000;
	ef.u.ramp.start = T150_DI_MAX;
	ef.u.ramp.end = T150_DI_MAX;
	reset_session();
	hello(0);
	repeat_on(&sess, &ef, 0, 0);
	keep_alive(100, 40000);
	if (sess.slots[0].let_go)
		fail("a ramp was let go of");
}

/* What is no stuck full force: anything less, or that moves, or that stops. */
static void
test_a_force_that_is_not_stuck_is_left_alone(void)
{
	struct t150_effect ef;
	uint8_t slot0 = 0;
	uint64_t t;

	reset_session();
	hello(0);
	constant(&ef, 0, T150_DI_MAX - 1);
	repeat_on(&sess, &ef, 0, 60000);
	if (log_contains("03 0e 00 00"))
		fail("a force below full strength was let go of");

	/* A moment at less, however short, begins again. */
	for (t = 60100; t < 120000; t += 10000) {
		ef.u.constant.magnitude = T150_DI_MAX - 200;
		upload_at(&ef, t);
		ef.u.constant.magnitude = T150_DI_MAX;
		repeat_on(&sess, &ef, t, t + 9900);
	}
	if (log_contains("03 0e 00 00"))
		fail("a full force that moves was let go of");

	/* As does a stop, for a game that then asks for the same again. */
	reset_session();
	hello(0);
	repeat_on(&sess, &ef, 0, 14000);
	frame(T150_OP_EFFECT_STOP, &slot0, 1, 14050, T150_OP_OK,
	    T150_ERR_NONE);
	repeat_on(&sess, &ef, 14100, 29000);
	if (log_contains("03 0e 00 00"))
		fail("a full force started again kept the time of the last");
	repeat_on(&sess, &ef, 29100, 29100);
	if (!log_contains("03 0e 00 00"))
		fail("a full force started again is never let go of");
	frame(T150_OP_EFFECT_STOP, &slot0, 1, 29150, T150_OP_OK,
	    T150_ERR_NONE);
	drain_log();
	repeat_on(&sess, &ef, 29200, 29200);
	expect_log("a stop and a start give back a force that was let go of",
	    "write 4: 03 0e 00 40\n"
	    "write 4: 41 00 41 01\n");
}

/* A replug or a stall must not bring back the force that was let go of. */
static void
test_a_let_go_force_stays_so(void)
{
	struct t150_effect ef;

	reset_session();
	hello(0);
	constant(&ef, 0, T150_DI_MAX);
	repeat_on(&sess, &ef, 0, T150_FULL_FORCE_MS);
	drain_log();

	be.epoch++;
	repeat_on(&sess, &ef, 15100, 15300);
	(void)fflush(logfp);
	if (strstr(logbuf + consumed, "03 0e 00 40") != NULL)
		fail("a replug brought back a force that was let go of");
	if (!log_contains("03 0e 00 00"))
		fail("a wheel that came back was not taught the force is off");

	(void)tick(15300 + T150_WATCHDOG_MS);
	drain_log();
	repeat_on(&sess, &ef, 16000, 16200);
	if (log_contains("03 0e 00 40"))
		fail("a stall brought back a force that was let go of");
}

static void
test_g923_stuck_full_force(void)
{
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	constant(&ef, 0, T150_DI_MAX);
	repeat_on(&gsess, &ef, 0, T150_FULL_FORCE_MS - 100);
	expect_log("a G923 holds a full force",
	    "write 7: 11 00 ff 00 00 00 00\n");
	repeat_on(&gsess, &ef, T150_FULL_FORCE_MS, 60000);
	expect_log("and stops it when it is stuck",
	    "write 7: 13 00 00 00 00 00 00\n");
	ef.u.constant.magnitude = 5000;
	repeat_on(&gsess, &ef, 60100, 60100);
	expect_log("until the game asks for another",
	    "write 7: 11 00 c0 00 00 00 00\n");
}

static void
test_g923_periodic_and_ramp(void)
{
	struct t150_effect ef;
	unsigned int wait;

	g_reset();
	g_hello(0);

	/* A 100 ms square of 4000: 0x80 + 51 up, 0x80 - 51 down. */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SQUARE;
	ef.slot = 2;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.periodic.magnitude = 4000;
	ef.u.periodic.period = 100000;
	g_upload(&ef, 100);
	g_start(2, 100);
	expect_log("a square starts on its high half",
	    "write 7: 11 00 b3 00 00 00 00\n");

	wait = t150_session_tick(&gsess, 102);
	expect_log("the square holds through its high half", "");
	if (wait > T150_MIX_PERIOD_MS)
		fail("a playing square let the session sleep past a pass");

	(void)t150_session_tick(&gsess, 150);
	expect_log("the square turns over half way",
	    "write 7: 1c 00 4d 00 00 00 00\n");

	/*
	 * Restarted in its low half, it starts again on its high half, 0xb3.
	 * The old phase here is the low half the wheel already holds, so this
	 * cannot show whether a pass at the old start went first; the restart
	 * at 215 below is the one that does.
	 */
	g_start(2, 160);
	expect_log("a restart is one pass at the new start",
	    "write 7: 1c 00 b3 00 00 00 00\n");
	/*
	 * And again at 215, where the old start of 160 would be 55 ms in, the
	 * low half: a pass at the old start would send 0x4d before the 0xb3.
	 * The wheel last took the high half, so the restart sends nothing.
	 */
	(void)t150_session_tick(&gsess, 162);
	drain_log();
	g_start(2, 215);
	expect_log("a restart sends nothing of the old phase", "");

	/*
	 * A ramp from -10000 to 10000 over a second, rendered by the mixer
	 * rather than walked by the slicer: 0x00 at its start, no force half
	 * way, which stops the slot. The square is stopped first so the ramp
	 * is alone in the sum, and the ramp is loaded into a slot it left.
	 */
	g_frame(T150_OP_EFFECT_STOP, &ef.slot, 1, 200, T150_OP_OK,
	    T150_ERR_NONE);
	drain_log();
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.slot = 3;
	ef.duration = 1000000;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.ramp.start = -10000;
	ef.u.ramp.end = 10000;
	g_upload(&ef, 1000);
	g_start(3, 1000);
	expect_log("a ramp starts at its start",
	    "write 7: 11 00 00 00 00 00 00\n");
	/* A keepalive, or half a second of silence is the watchdog's. */
	g_frame(T150_OP_KEEPALIVE, NULL, 0, 1400, T150_OP_OK, T150_ERR_NONE);
	drain_log();
	(void)t150_session_tick(&gsess, 1500);
	expect_log("a ramp is half way at half its time",
	    "write 7: 13 00 00 00 00 00 00\n");
}

static void
test_g923_condition_and_settings(void)
{
	struct t150_effect ef;
	uint8_t slot5 = 5;

	g_reset();
	gsess.range_deg = 900;
	g_frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	/* 900 degrees is 0x0384, little endian. */
	expect_log("the hello states the range",
	    "write 7: f8 81 84 03 00 00 00\n");
	(void)t150_session_tick(&gsess, 0);
	drain_log();

	/*
	 * A full spring in game slot 5 takes the wheel's slot 1: centre 1023
	 * on both edges, 15 each side, full saturation. RESEARCH.md G3.
	 */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	ef.slot = 5;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.condition.pos_coeff = 10000;
	ef.u.condition.neg_coeff = 10000;
	ef.u.condition.pos_saturation = 10000;
	ef.u.condition.neg_saturation = 10000;
	g_upload(&ef, 10);
	g_start(5, 10);
	expect_log("a spring loads the first condition slot",
	    "write 7: 21 0b 7f 7f ff ee ff\n");
	g_frame(T150_OP_EFFECT_STOP, &slot5, 1, 20, T150_OP_OK, T150_ERR_NONE);
	expect_log("a stopped spring stops its slot",
	    "write 7: 23 00 00 00 00 00 00\n");

	/* The G923's bounds, not the T150's. */
	g_setting(T150_OP_SET_RANGE, 1000, 30, T150_OP_ERROR,
	    T150_ERR_BAD_FRAME);
	g_setting(T150_OP_SET_RANGE, 30, 30, T150_OP_ERROR, T150_ERR_BAD_FRAME);
	g_setting(T150_OP_SET_RANGE, 40, 30, T150_OP_OK, T150_ERR_NONE);
	expect_log("40 degrees is in range for a G923",
	    "write 7: f8 81 28 00 00 00 00\n");

	/* Full centring is slope 7 and saturation 255, then on; 0 is off. */
	g_setting(T150_OP_SET_AUTOCENTER, 10000, 40, T150_OP_OK, T150_ERR_NONE);
	expect_log("full centring",
	    "write 7: fe 0d 07 07 ff 00 00\n"
	    "write 7: 14 00 00 00 00 00 00\n");
	g_setting(T150_OP_SET_AUTOCENTER, 0, 50, T150_OP_OK, T150_ERR_NONE);
	expect_log("centring off", "write 7: f5 00 00 00 00 00 00\n");
}

static void
test_g923_watchdog_and_replug(void)
{
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();

	/* The watchdog takes the force off and releases the centring. */
	(void)t150_session_tick(&gsess, T150_WATCHDOG_MS);
	expect_log("the watchdog makes a G923 safe",
	    "write 7: 13 00 00 00 00 00 00\n"
	    "write 7: f5 00 00 00 00 00 00\n");

	/* The game was still there, so its force comes back. */
	g_frame(T150_OP_KEEPALIVE, NULL, 0, T150_WATCHDOG_MS + 10, T150_OP_OK,
	    T150_ERR_NONE);
	(void)t150_session_tick(&gsess, T150_WATCHDOG_MS + 10);
	expect_log("a parked force comes back on a G923",
	    "write 7: 11 00 c0 00 00 00 00\n");

	/*
	 * A re-acquired wheel was scrubbed, so the mixer forgets what it held
	 * and the replay states every slot with the force back on.
	 */
	gbe.epoch++;
	(void)t150_session_tick(&gsess, T150_WATCHDOG_MS + 20);
	expect_log("a replugged G923 gets its force back",
	    "write 7: 11 00 c0 00 00 00 00\n" G_SLOTS_QUIET);
}

/*
 * The session sleeps until the mixer has something to change: through an
 * attack it wakes every period, and once the attack is over it sleeps until
 * the watchdog as for a plain constant.
 */
static void
test_g923_sleeps_when_nothing_changes(void)
{
	struct t150_effect ef;
	unsigned int wait;

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	ef.envelope.present = 1;
	ef.envelope.attack_time = 100000;
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();

	if (t150_session_tick(&gsess, 50) > T150_MIX_PERIOD_MS)
		fail("an attack under way let the session sleep");
	wait = t150_session_tick(&gsess, 150);
	if (wait <= T150_MIX_PERIOD_MS)
		fail("an attack that had ended kept the session waking");

	/* A 300 ms constant wakes the session at its end, and stops. */
	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	ef.duration = 300000;
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();
	g_frame(T150_OP_KEEPALIVE, NULL, 0, 200, T150_OP_OK, T150_ERR_NONE);
	if (t150_session_tick(&gsess, 210) != 90)
		fail("a finite constant did not wake the session at its end");
	(void)t150_session_tick(&gsess, 300);
	expect_log("the finite constant ends on time",
	    "write 7: 13 00 00 00 00 00 00\n");

	/* A start delay: no wake before it ends, and one when it does. */
	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	ef.start_delay = 100000;
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();
	wait = t150_session_tick(&gsess, 10);
	if (wait != 90)
		fail("a start delay did not wake the session when it ends");
	(void)t150_session_tick(&gsess, 100);
	expect_log("the delayed constant starts on time",
	    "write 7: 11 00 c0 00 00 00 00\n");
}

/*
 * A spring playing when the wheel is replugged: the replay stops its slot,
 * since the mixer no longer knows what the wheel holds, and the next pass
 * loads it, with nothing from the game in between.
 */
static void
test_g923_spring_survives_a_replug(void)
{
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	ef.slot = 4;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.condition.pos_coeff = 10000;
	ef.u.condition.neg_coeff = 10000;
	ef.u.condition.pos_saturation = 10000;
	ef.u.condition.neg_saturation = 10000;
	g_upload(&ef, 0);
	g_start(4, 0);
	drain_log();

	gbe.epoch++;
	(void)t150_session_tick(&gsess, 10);
	expect_log("a replug states every slot, the spring's stopped",
	    "write 7: 13 00 00 00 00 00 00\n" G_SLOTS_QUIET);
	if (t150_session_tick(&gsess, 10) > T150_MIX_PERIOD_MS)
		fail("the deferred load let the session sleep");
	(void)t150_session_tick(&gsess, 12);
	expect_log("the spring is loaded on the next pass",
	    "write 7: 21 0b 7f 7f ff ee ff\n");
}

/*
 * An effect played three times is still on after its first pass, and an update
 * meanwhile does not take the other two away.
 */
static void
test_g923_repeats_survive_an_update(void)
{
	struct t150_effect ef;
	uint8_t start[2] = { 0, 3 };

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	ef.duration = 100000;
	g_upload(&ef, 0);
	g_frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)t150_session_tick(&gsess, 10);
	drain_log();

	ef.u.constant.magnitude = 2500;
	g_upload(&ef, 150);
	(void)t150_session_tick(&gsess, 150);
	expect_log("the second pass of three plays the new level",
	    "write 7: 1c 00 a0 00 00 00 00\n");
	(void)t150_session_tick(&gsess, 290);
	expect_log("and so does the third", "");
	(void)t150_session_tick(&gsess, 300);
	expect_log("and then it is over", "write 7: 13 00 00 00 00 00 00\n");
}

/*
 * A vibration goes on once a wheel that refused everything for a moment takes
 * packets again. The daemon sleeps for as long as the tick says, and after a
 * refusal that is until somebody calls: the mixer's own pace has to come back
 * with the first pass that lands, or the wheel stays at one level of the wave.
 */
static void
test_g923_a_vibration_outlives_a_refusal(void)
{
	struct t150_effect ef;
	uint64_t now;
	unsigned int wait, passes = 0;

	g_reset();
	g_hello(0);
	sine(&ef, 0, 10000);
	g_upload(&ef, 0);
	g_start(0, 0);
	for (now = 0; now < 200; now += wait > 0 ? wait : 1) {
		write_fails = now >= 20 && now < 30;
		wait = t150_session_tick(&gsess, now);
		if (now >= 20 && now < 40 && wait > 5)
			wait = 5;	/* the game's own frames */
		if (now >= 100)
			passes++;
	}
	write_fails = 0;
	drain_log();
	if (passes < 10)
		fail("a refusal froze a vibration on a G923");
}

/*
 * A client that has gone leaves nothing to put back, so a wheel re-acquired
 * afterwards is left as the scrub left it.
 */
static void
test_g923_idle_session_leaves_a_replug_alone(void)
{
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	t150_session_end(&gsess, "the client went");
	drain_log();

	gbe.epoch++;
	(void)t150_session_tick(&gsess, 10);
	expect_log("an idle session writes nothing to a replugged wheel", "");
	if (gsess.armed)
		fail("an idle session armed itself on a replug");
}

/*
 * The release paths on a G923: a stop the wheel refused is retried by the
 * emitter, a reset stops and releases everything, and a session displacing
 * another pays the stops it inherits.
 */
static void
test_g923_release_paths(void)
{
	struct t150_session next;
	struct t150_effect ef;
	uint8_t slot0 = 0;

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();

	/* Refused, owed, and paid by the emitter once the wheel takes it. */
	write_fails = 1;
	g_frame(T150_OP_EFFECT_STOP, &slot0, 1, 10, T150_OP_ERROR,
	    T150_ERR_DEVICE_IO);
	write_fails = 0;
	if (!gsess.slots[0].stop_owed)
		fail("a refused stop on a G923 was not owed");
	(void)t150_session_tick(&gsess, 10 + T150_EMIT_MS);
	expect_log("the owed stop is paid, every slot stated",
	    "write 7: 13 00 00 00 00 00 00\n" G_SLOTS_QUIET);
	if (gsess.slots[0].stop_owed)
		fail("a paid stop on a G923 was still owed");

	/* A reset takes the constant off and stops the spring. */
	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	ef.slot = 4;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.condition.pos_coeff = 10000;
	ef.u.condition.neg_coeff = 10000;
	ef.u.condition.pos_saturation = 10000;
	ef.u.condition.neg_saturation = 10000;
	g_upload(&ef, 0);
	g_start(4, 0);
	drain_log();
	g_frame(T150_OP_RESET, NULL, 0, 20, T150_OP_OK, T150_ERR_NONE);
	expect_log("a reset releases everything on a G923",
	    "write 7: 13 00 00 00 00 00 00\n"
	    "write 7: 23 00 00 00 00 00 00\n");
	if (gsess.slots[0].used || gsess.slots[4].used)
		fail("a reset on a G923 kept a slot");

	/*
	 * A refused stop handed to the session that displaces this one: its
	 * mixer knows nothing of the wheel, so paying the stop states every
	 * slot quiet.
	 */
	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	write_fails = 1;
	t150_session_panic(&gsess, "displaced by a new client");
	write_fails = 0;
	drain_log();
	t150_session_init(&next, &gbe, TOKEN);
	t150_session_inherit_debts(&next, &gsess);
	(void)t150_session_tick(&next, 30 + T150_EMIT_MS);
	expect_log("an inherited stop is paid on a G923",
	    "write 7: 13 00 00 00 00 00 00\n" G_SLOTS_QUIET);
	if (next.slots[0].used)
		fail("an inherited stop, once paid, kept its slot");
}

/*
 * A packet the backend dropped: a client that is here gets its settings and
 * every slot stated again, and a session whose client has gone gets only the
 * -a spring, since that may have been the packet.
 */
static void
test_g923_lost_packet(void)
{
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();
	atomic_fetch_add(&gbe.lost, 1);
	(void)t150_session_tick(&gsess, 10);
	expect_log("a lost packet restates the spring and every slot",
	    "write 7: f5 00 00 00 00 00 00\n"
	    "write 7: 11 00 c0 00 00 00 00\n" G_SLOTS_QUIET);

	t150_session_end(&gsess, "the client went");
	drain_log();
	atomic_fetch_add(&gbe.lost, 1);
	(void)t150_session_tick(&gsess, 10 + T150_WATCHDOG_MS);
	expect_log("an idle session states only -a for a lost packet",
	    "write 7: f5 00 00 00 00 00 00\n");
}

/*
 * The wheel swapped under a session, which reaches it as a re-acquire with
 * the backend naming a different wheel: a T150's constant comes back through
 * the G923's mixer, and through the T150's upload again once it is back.
 */
static void
test_a_swapped_wheel(void)
{
	struct t150_effect ef;
	uint8_t start[2] = { 0, 1 };

	reset_session();
	hello(0);
	constant(&ef, 0, 10000);
	upload_at(&ef, 0);
	frame(T150_OP_EFFECT_START, start, 2, 0, T150_OP_OK, T150_ERR_NONE);
	(void)tick(T150_EMIT_MS);
	drain_log();

	be.wheel = &t150_wheel_g923;
	be.epoch++;
	(void)tick(10);
	expect_log("a T150 swapped for a G923 plays through the mixer",
	    "write 7: 11 00 ff 00 00 00 00\n" G_SLOTS_QUIET);

	/*
	 * And back again, this time with the wheel changed and the epoch not
	 * moved, which the session takes for a wheel that has been away all
	 * the same.
	 */
	be.wheel = &t150_wheel_t150;
	(void)tick(20);
	expect_log("and through the T150's upload once it is back",
	    "write 2: 43 80\n"
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");
}

/*
 * -r is checked against every wheel the daemon drives, so the one attached
 * may not take it: 1080 degrees, the menu's widest row, is the T150's and
 * not a G923's, which is given its own widest, 900, rather than nothing.
 * Left out, the wheel stayed at whatever range it had while the menu showed
 * its widest. What -r asked for is kept, for a wheel that takes it.
 */
static void
test_g923_is_given_the_nearest_range_it_takes(void)
{
	g_reset();
	gsess.range_deg = T150_RANGE_MAX;
	g_frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("a range beyond the G923's is its widest",
	    "write 7: f8 81 84 03 00 00 00\n");
	if (gsess.range_deg != T150_RANGE_MAX)
		fail("bringing -r within the wheel must not change what it was");
}

/*
 * The same rule on a T150 from below: -r 100 is a G923's number, under the
 * T150's 270, so the hello gives the T150 its narrowest.
 */
static void
test_t150_is_given_the_nearest_range_it_takes(void)
{
	reset_session();
	sess.range_deg = 100;
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("a range under the T150's is its narrowest",
	    "write 2: 42 04\n"
	    "write 2: 43 80\n"
	    "write 4: 40 11 ff 3f\n");
}

/*
 * The G29 speaks the G923's classic protocol, so the same session drives
 * it through the same mixer: the range and the first pass as for the G923,
 * and a constant. Its descriptor's bounds are its own, 40 to 900.
 */
static void
test_g29_is_driven_like_a_g923(void)
{
	struct t150_effect ef;

	gbe.wheel = &t150_wheel_g29;
	g_reset();
	gsess.range_deg = 900;
	g_frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("a G29 hello states the range",
	    "write 7: f8 81 84 03 00 00 00\n");
	(void)t150_session_tick(&gsess, 0);
	expect_log("the first pass states every slot of a G29",
	    "write 7: 13 00 00 00 00 00 00\n" G_SLOTS_QUIET);

	constant(&ef, 0, 5000);
	g_upload(&ef, 1);
	g_start(0, 10);
	expect_log("a G29 is given the constant",
	    "write 7: 11 00 c0 00 00 00 00\n");

	g_reset();
	gsess.range_deg = 1000;
	g_frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("a range beyond the G29's is its widest",
	    "write 7: f8 81 84 03 00 00 00\n");
	gbe.wheel = &t150_wheel_g923;

	if (t150_wheel_g29.range_min != 40 || t150_wheel_g29.range_max != 900)
		fail("the G29's bounds are not new-lg4ff's 40 to 900");
	if (!t150_wheel_g29.host_mixer || t150_wheel_g29.out_report_len != 16)
		fail("the G29 is not driven as a classic wheel");
}

/*
 * Which wheel at 046d:c294 is a G29, by its release number: new-lg4ff's two
 * patterns, 0x1350 under the mask 0xfff8 and 0x89 in the high byte. The
 * G923's 0x38, the G27's 0x1230 and the DFGT's 0x13 high byte with another
 * low byte are other wheels, and must never be sent the G29's switch.
 */
static void
test_g29_is_told_by_its_release(void)
{
	static const unsigned int g29[] = { 0x1350, 0x1357, 0x8900, 0x89ff };
	static const unsigned int other[] = {
		0x1358, 0x1340, 0x1300, 0x1230, 0x1200, 0x3800, 0x8800, 0x0000
	};
	size_t i;

	for (i = 0; i < sizeof(g29) / sizeof(g29[0]); i++)
		if (!g29_release_is_g29(g29[i]) ||
		    !t150_wheel_g29.boot_ident(g29[i]))
			fail("a G29's release number was not taken");
	for (i = 0; i < sizeof(other) / sizeof(other[0]); i++)
		if (g29_release_is_g29(other[i]) ||
		    t150_wheel_g29.boot_ident(other[i]))
			fail("another wheel's release number was taken");
	if (t150_wheel_g29.boot_pid != G29_PID_COMPAT ||
	    t150_wheel_g29.boot_report_id != 0 ||
	    t150_wheel_g29.boot_report_count != 2 ||
	    t150_wheel_g29.boot_report[7] != 0xf8 ||
	    t150_wheel_g29.boot_report[8] != 0x09 ||
	    t150_wheel_g29.boot_report[9] != 0x05)
		fail("the G29's switch is not two unnumbered commands");
}

/*
 * A start with a delay writes nothing to a G923 until the delay is over, and
 * the watchdog has to be on by then: with the game hung in between, the force
 * came on over a wheel nobody was driving. Asked after a safe state, which is
 * what turns the watchdog off, for a start of the game's own and for one put
 * back because the game was still there.
 */
static void
test_g923_delayed_start_arms_the_watchdog(void)
{
	struct t150_effect ef;
	uint64_t t0, now;
	int again;

	for (again = 0; again < 2; again++) {
		g_reset();
		g_hello(0);
		constant(&ef, 0, 5000);
		ef.start_delay = 2000000;
		t0 = 10;
		if (again) {
			g_upload(&ef, t0);
			g_start(0, t0);
			(void)t150_session_tick(&gsess, t0 + T150_WATCHDOG_MS);
			if (!gsess.slots[0].restart_owed)
				fail("a delayed effect was not parked");
			t0 += T150_WATCHDOG_MS + 100;
			g_frame(T150_OP_KEEPALIVE, NULL, 0, t0, T150_OP_OK,
			    T150_ERR_NONE);
		} else {
			t150_session_panic(&gsess, NULL);
			g_upload(&ef, t0);
			g_start(0, t0);
		}
		drain_log();

		/* And from here on, silence. */
		for (now = t0; now < t0 + 4000; now += 50)
			(void)t150_session_tick(&gsess, now);
		if (log_contains("write 7: 11 "))
			fail("a delayed force came on with nobody driving");
	}
}

static void
test_g923_failed_pass(void)
{
	struct t150_effect ef;
	unsigned int wait;

	g_reset();
	g_hello(0);
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SINE;
	ef.slot = 0;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.periodic.magnitude = 4000;
	ef.u.periodic.period = 100000;
	g_upload(&ef, 0);
	g_start(0, 0);
	drain_log();

	/* The wheel goes: a pass fails, and the session stops waking for it. */
	write_fails = 1;
	wait = t150_session_tick(&gsess, 25);
	if (wait <= T150_MIX_PERIOD_MS)
		fail("a failed pass kept the session waking every period");
	write_fails = 0;
	expect_log("a failed pass wrote nothing", "");

	/* The error goes to the next upload, and the wheel is told it all. */
	{
		uint8_t buf[T150_PROTO_EFFECT_LEN];

		g_frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 30,
		    T150_OP_ERROR, T150_ERR_DEVICE_IO);
	}
	(void)t150_session_tick(&gsess, 30);
	/* 30 ms into a 100 ms sine: 4000 * sin(108 degrees), 0x80 + 48. */
	expect_log("after a failure every slot is stated again",
	    "write 7: 11 00 b0 00 00 00 00\n" G_SLOTS_QUIET);
}

/*
 * A rotation range the wheel will not take is refused rather than sent.
 *
 * t150.h says every way into this setting refuses a number outside the bounds
 * "rather than sending one and relying on that, so the range they advertise is
 * the range they keep". -r, crossover-wheelctl and probe_intr all do. This
 * door did not: t150_range_arg clamps the top and not the bottom, so a zero
 * encoded as 40 11 00 00 and went to the wheel, and the value is remembered
 * and re-sent on every re-acquire, so one frame could cancel the -r the daemon
 * was started with.
 */
static void
test_a_range_outside_the_bounds_is_refused(void)
{
	uint8_t arg[4];

	reset_session();
	hello(0);
	/* What -r would have left, which a refusal below must not replace. */
	sess.range_deg = 900;
	drain_log();

	put_u32(arg, 0);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_ERROR, T150_ERR_BAD_FRAME);
	put_u32(arg, T150_RANGE_MIN - 1);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_ERROR, T150_ERR_BAD_FRAME);
	put_u32(arg, T150_RANGE_MAX + 1);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_ERROR, T150_ERR_BAD_FRAME);
	expect_log("a range outside the bounds reaches no wheel", "");
	if (sess.range_deg != 900)
		fail("a refused range must not replace the one -r asked for");

	/* Both ends of the range the daemon advertises are taken. */
	put_u32(arg, T150_RANGE_MIN);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	put_u32(arg, T150_RANGE_MAX);
	frame(T150_OP_SET_RANGE, arg, 4, 0, T150_OP_OK, T150_ERR_NONE);
	expect_log("and one inside them goes",
	    "write 4: 40 11 ff 3f\n"
	    "write 4: 40 11 ff ff\n");
	if (sess.range_deg != T150_RANGE_MAX)
		fail("a range that was taken is the one remembered");
}


/*
 * A wheel re-acquired while the client is quiet is not taught a parked slot.
 *
 * slot_stop says why a pass must not write parameters to a stopped slot: no
 * wheel has ever been given one, and a wheel picked up while nobody is driving
 * is exactly where that question would be asked with somebody holding it. The
 * teaching waits for the game, and then has to happen, because a play packet
 * for parameters a scrubbed wheel does not hold renders nothing.
 */
static void
test_a_parked_slot_is_taught_only_when_the_game_returns(void)
{
	uint8_t buf[T150_PROTO_EFFECT_LEN];
	struct t150_effect ef;
	uint8_t start[2];

	reset_session();
	hello(0);

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.direction = 9000;
	ef.gain = T150_DI_MAX;
	ef.u.constant.magnitude = 10000;

	frame(T150_OP_EFFECT_UPLOAD, buf, pack(buf, &ef), 100, T150_OP_OK,
	    T150_ERR_NONE);
	start[0] = 0;
	start[1] = 1;
	frame(T150_OP_EFFECT_START, start, 2, 100, T150_OP_OK, T150_ERR_NONE);
	(void)tick(100 + T150_WATCHDOG_MS);
	drain_log();

	/*
	 * The wheel is unplugged and comes back, with nobody driving. The
	 * re-acquire restates the device gain, which re-arms the daemon, so
	 * the watchdog fires again on the continued silence. Neither says
	 * anything about the parked slot, and the second fire must not forget
	 * it either.
	 */
	be.epoch++;
	(void)tick(700);
	(void)tick(800);
	expect_log("a re-acquired wheel is told nothing about a parked slot",
	    "write 2: 43 80\n"
	    "write 4: 40 03 00 00\n"
	    "write 4: 40 04 00 00\n");

	/* Then the game speaks, and the whole effect goes before the play. */
	frame(T150_OP_KEEPALIVE, NULL, 0, 900, T150_OP_OK, T150_ERR_NONE);
	(void)tick(900);
	expect_log("and the game coming back gets the effect and the play",
	    "write 9: 02 1c 00 00 00 00 00 00 00\n"
	    "write 4: 03 0e 00 40\n"
	    "write 15: 01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00\n"
	    "write 4: 41 00 41 01\n");
}

/* ------------------------------------------------------------------ */
/*
 * The rev lights. The proxy says the revs and the daemon lights the strip:
 * the first light at the game's first, one more each quarter of the way, all
 * five at the redline, and only when that changes. RESEARCH.md G16.
 */

static void
revs_on(struct t150_session *s, uint32_t rpm, uint32_t first, uint32_t red,
    uint64_t now)
{
	uint8_t p[T150_PROTO_REVS_LEN];

	put_u32(p, rpm);
	put_u32(p + 4, first);
	put_u32(p + 8, red);
	frame_on(s, T150_OP_REVS, p, sizeof(p), now, T150_OP_OK,
	    T150_ERR_NONE);
}

static void
test_g923_rev_lights(void)
{
	uint8_t shortp[T150_PROTO_REVS_LEN - 1];

	g_reset();
	g_hello(0);

	revs_on(&gsess, 7500, 7000, 8000, 1);
	expect_log("7500 of 8000 lights four in a bar from half the redline",
	    "write 7: f8 12 0f 00 00 00 00\n");
	revs_on(&gsess, 7600, 7000, 8000, 2);
	expect_log("revs that light the same four write nothing", "");
	revs_on(&gsess, 8100, 7000, 8000, 3);
	expect_log("past the redline lights all five",
	    "write 7: f8 12 1f 00 00 00 00\n");
	revs_on(&gsess, 3000, 0, 8000, 4);
	expect_log("an idle with no first light is dark",
	    "write 7: f8 12 00 00 00 00 00\n");

	memset(shortp, 0, sizeof(shortp));
	g_frame(T150_OP_REVS, shortp, sizeof(shortp), 5, T150_OP_ERROR,
	    T150_ERR_BAD_FRAME);
	expect_log("a short REVS writes nothing", "");

	if (t150_session_in_use(&gsess, 5))
		fail("the revs counted as using the wheel");

	/*
	 * A light is not a force: once the watchdog has left the wheel safe,
	 * with nothing playing, revs light the strip and arm nothing.
	 */
	(void)t150_session_tick(&gsess, 5 + T150_WATCHDOG_MS);
	drain_log();
	if (gsess.armed)
		fail("the watchdog left a wheel with no force armed");
	revs_on(&gsess, 8000, 7000, 8000, 6 + T150_WATCHDOG_MS);
	expect_log("revs after the watchdog light the strip",
	    "write 7: f8 12 1f 00 00 00 00\n");
	if (gsess.armed)
		fail("the revs armed the watchdog");
}

/*
 * A launcher holding the wheel says the revs the game publishes, and must not
 * turn the game away for it. The revs feed the watchdog like any frame, so
 * the holder is not made safe while they flow.
 */
static void
test_revs_are_not_use(void)
{
	struct t150_session newcomer;
	uint8_t p[T150_PROTO_REVS_LEN];
	struct t150_reply rep;

	g_reset();
	g_hello(0);
	revs_on(&gsess, 7500, 7000, 8000, 10);
	drain_log();
	if (t150_session_in_use(&gsess, 10))
		fail("a holder that only said revs was in use");

	/* With a force on, revs that keep coming keep the watchdog fed. */
	{
		struct t150_effect ef;
		uint64_t t;

		constant(&ef, 0, 5000);
		g_upload(&ef, 20);
		g_start(0, 20);
		drain_log();
		for (t = 20; t < 20 + 3 * T150_WATCHDOG_MS; t += 100) {
			revs_on(&gsess, 7500, 7000, 8000, t);
			(void)t150_session_tick(&gsess, t);
		}
		if (log_contains("f5 00"))
			fail("revs flowing let the watchdog fire");
	}

	/* The same frame on a session that never said hello is refused. */
	t150_session_init(&newcomer, &gbe, TOKEN);
	memset(p, 0, sizeof(p));
	memset(&rep, 0, sizeof(rep));
	(void)t150_session_frame(&newcomer, T150_OP_REVS, p, sizeof(p), 11,
	    &rep);
	if (rep.op != T150_OP_ERROR || rep.payload[0] != T150_ERR_BAD_TOKEN)
		fail("revs before hello were taken");
	expect_log("revs before hello write nothing", "");
}

static void
test_g923_rev_lights_go_dark_when_safe(void)
{
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 0);
	g_start(0, 0);
	revs_on(&gsess, 8000, 7000, 8000, 0);
	drain_log();

	/* The watchdog takes the force off, the spring, and the lights last. */
	(void)t150_session_tick(&gsess, T150_WATCHDOG_MS);
	expect_log("the watchdog darkens the strip",
	    "write 7: 13 00 00 00 00 00 00\n"
	    "write 7: f5 00 00 00 00 00 00\n"
	    "write 7: f8 12 00 00 00 00 00\n");

	/* The game was there after all, and its next revs light it again. */
	revs_on(&gsess, 8000, 7000, 8000, T150_WATCHDOG_MS + 10);
	(void)t150_session_tick(&gsess, T150_WATCHDOG_MS + 10);
	if (!log_contains("write 7: f8 12 1f 00 00 00 00\n"))
		fail("the strip did not come back with the revs");

	/* A client that goes for good leaves it dark. */
	t150_session_end(&gsess, "the client went");
	if (!log_contains("write 7: f8 12 00 00 00 00 00\n"))
		fail("a client going left its lights on");
}

/* A session that never lit a light owes the strip nothing. */
static void
test_g923_dark_session_writes_no_lights(void)
{
	g_reset();
	g_hello(0);
	revs_on(&gsess, 0, 0, 0, 1);
	expect_log("a first dark REVS says so once",
	    "write 7: f8 12 00 00 00 00 00\n");
	revs_on(&gsess, 0, 0, 0, 2);
	expect_log("and only once", "");
	/*
	 * Replugged, so what the strip shows is not known, which is when a
	 * safe state that did not ask whether anything was ever lit would
	 * write it.
	 */
	gbe.epoch++;
	(void)t150_session_tick(&gsess, 3);
	drain_log();
	t150_session_end(&gsess, "the client went");
	if (log_contains("f8 12"))
		fail("a session that lit nothing turned the lights off");
}

/*
 * What the wheel shows is not known after a re-acquire or a dropped lights
 * packet, so the next revs are written even when they light what was lit
 * before. Any other dropped packet leaves the strip alone.
 */
static void
test_g923_rev_lights_after_a_replug_and_a_loss(void)
{
	g_reset();
	g_hello(0);
	revs_on(&gsess, 7500, 7000, 8000, 1);
	drain_log();

	gbe.epoch++;
	(void)t150_session_tick(&gsess, 2);
	drain_log();
	revs_on(&gsess, 7500, 7000, 8000, 3);
	expect_log("a replugged wheel is told its lights again",
	    "write 7: f8 12 0f 00 00 00 00\n");

	atomic_fetch_add(&gbe.lost, 1);
	(void)t150_session_tick(&gsess, 4);
	drain_log();
	revs_on(&gsess, 7500, 7000, 8000, 5);
	expect_log("a dropped force packet leaves the strip alone", "");

	atomic_fetch_add(&gbe.leds_lost, 1);
	(void)t150_session_tick(&gsess, 6);
	expect_log("a dropped lights packet is only noted", "");
	revs_on(&gsess, 7500, 7000, 8000, 7);
	expect_log("and not written again at once", "");
	revs_on(&gsess, 7500, 7000, 8000, 6 + T150_LEDS_RETRY_MS);
	expect_log("but once the wait is over",
	    "write 7: f8 12 0f 00 00 00 00\n");
}

/*
 * A refused strip is not the game's error, and is not asked for again at the
 * rate of the revs.
 */
static void
test_g923_refused_rev_lights(void)
{
	struct t150_effect ef;
	uint64_t t = 10;

	g_reset();
	g_hello(0);
	write_fails = 1;
	revs_on(&gsess, 8000, 7000, 8000, t);
	write_fails = 0;
	drain_log();
	revs_on(&gsess, 8000, 7000, 8000, t + 20);
	expect_log("a refused strip waits before it is written again", "");
	revs_on(&gsess, 8000, 7000, 8000, t + T150_LEDS_RETRY_MS);
	expect_log("and is written once the wait is over",
	    "write 7: f8 12 1f 00 00 00 00\n");

	/*
	 * Refused by the writer after it was taken, as with -w: the game's
	 * next upload is answered OK, and nothing is taught again.
	 */
	atomic_fetch_add(&gbe.leds_lost, 1);
	t += T150_LEDS_RETRY_MS + 10;
	(void)t150_session_tick(&gsess, t);
	expect_log("a lights packet the writer refused touches no force", "");
	if (gsess.io_err || gsess.settings_lost)
		fail("a refused lights packet was taken for a lost force");
	constant(&ef, 0, 5000);
	g_upload(&ef, t + 1);

	/*
	 * An off refused and then overtaken by revs that light the strip is
	 * not written when the wait is over: the strip is lit instead.
	 */
	g_reset();
	g_hello(0);
	revs_on(&gsess, 8000, 7000, 8000, 1);
	write_fails = 1;
	revs_on(&gsess, 3000, 0, 8000, 2);
	write_fails = 0;
	revs_on(&gsess, 7500, 7000, 8000, 3);
	drain_log();
	/* Still talking, so the watchdog stays out of it. */
	for (t = 100; t < 2 + T150_LEDS_RETRY_MS; t += 100) {
		g_frame(T150_OP_KEEPALIVE, NULL, 0, t, T150_OP_OK,
		    T150_ERR_NONE);
		(void)t150_session_tick(&gsess, t);
	}
	(void)t150_session_tick(&gsess, 2 + T150_LEDS_RETRY_MS);
	revs_on(&gsess, 7500, 7000, 8000, 3 + T150_LEDS_RETRY_MS);
	expect_log("an overtaken off is not written",
	    "write 7: f8 12 0f 00 00 00 00\n");

	/* A shutdown inside the wait still turns the strip off. */
	g_reset();
	g_hello(0);
	revs_on(&gsess, 8000, 7000, 8000, 1);
	write_fails = 1;
	revs_on(&gsess, 3000, 0, 8000, 2);
	write_fails = 0;
	drain_log();
	t150_session_shutdown(&gsess, "the daemon is leaving");
	if (!log_contains("write 7: f8 12 00 00 00 00 00\n"))
		fail("a shutdown inside the wait left the strip lit");
}

/*
 * The off a gone client's safe state owes is tried again by the tick, since
 * no revs will come to do it, and goes with the session to the next client.
 */
static void
test_g923_owed_dark_strip(void)
{
	uint8_t start[2] = { 0, 1 };
	struct t150_session fresh;
	struct t150_effect ef;

	g_reset();
	g_hello(0);
	revs_on(&gsess, 8000, 7000, 8000, 1);
	drain_log();

	write_fails = 1;
	t150_session_end(&gsess, "the client went");
	write_fails = 0;
	drain_log();
	(void)t150_session_tick(&gsess, 2);
	expect_log("an owed off waits", "");
	if (t150_session_tick(&gsess, 3) > T150_LEDS_RETRY_MS)
		fail("the tick did not wake for an owed off");
	(void)t150_session_tick(&gsess, 1 + T150_LEDS_RETRY_MS);
	expect_log("an owed off is written once the wait is over",
	    "write 7: f8 12 00 00 00 00 00\n");
	(void)t150_session_tick(&gsess, 2 + 3 * T150_LEDS_RETRY_MS);
	expect_log("and only once", "");

	/*
	 * The watchdog's off, refused after it was queued, while the client
	 * that lit the strip stays connected and silent.
	 */
	g_reset();
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 1);
	g_frame(T150_OP_EFFECT_START, start, 2, 1, T150_OP_OK, T150_ERR_NONE);
	revs_on(&gsess, 8000, 7000, 8000, 1);
	drain_log();
	(void)t150_session_tick(&gsess, 1 + T150_WATCHDOG_MS);
	if (!log_contains("write 7: f8 12 00 00 00 00 00\n"))
		fail("the watchdog did not turn the strip off");
	atomic_fetch_add(&gbe.leds_lost, 1);
	(void)t150_session_tick(&gsess, 600);
	drain_log();
	(void)t150_session_tick(&gsess, 600 + T150_LEDS_RETRY_MS);
	expect_log("a watchdog's off the writer refused is written again",
	    "write 7: f8 12 00 00 00 00 00\n");

	/* Refused again, then a client arrives before the tick sees it. */
	g_reset();
	g_hello(0);
	revs_on(&gsess, 8000, 7000, 8000, 1);
	t150_session_end(&gsess, "the client went");
	atomic_fetch_add(&gbe.leds_lost, 1);
	drain_log();
	t150_session_init(&fresh, &gbe, TOKEN);
	t150_session_inherit_debts(&fresh, &gsess);
	if (!fresh.leds_off_owed || !fresh.leds_used)
		fail("a refused off was not handed to the next client");

	/*
	 * The refusal lands after the handover, the usual order with a
	 * writer: the newcomer, which has lit nothing, owes the off itself.
	 */
	g_reset();
	g_hello(0);
	revs_on(&gsess, 8000, 7000, 8000, 1);
	t150_session_end(&gsess, "the client went");
	t150_session_init(&fresh, &gbe, TOKEN);
	t150_session_inherit_debts(&fresh, &gsess);
	frame_on(&fresh, T150_OP_HELLO, (const uint8_t *)TOKEN,
	    T150_TOKEN_LEN, 2, T150_OP_OK, T150_ERR_NONE);
	atomic_fetch_add(&gbe.leds_lost, 1);
	(void)t150_session_tick(&fresh, 3);
	drain_log();
	(void)t150_session_tick(&fresh, 3 + T150_LEDS_RETRY_MS);
	if (!log_contains("write 7: f8 12 00 00 00 00 00\n"))
		fail("an off refused after the handover was never repaid");

	/* Refused again: still owed, since this client lit nothing. */
	atomic_fetch_add(&gbe.leds_lost, 1);
	(void)t150_session_tick(&fresh, 4 + T150_LEDS_RETRY_MS);
	drain_log();
	(void)t150_session_tick(&fresh, 5 + 2 * T150_LEDS_RETRY_MS);
	if (!log_contains("write 7: f8 12 00 00 00 00 00\n"))
		fail("a second refused off was never repaid");
}

/*
 * Shift lights start at the game's own first light, or near the top when it
 * names none, and the bar ignores the game's.
 */
static void
test_g923_rev_light_styles(void)
{
	g_reset();
	g_hello(0);
	gsess.leds_style = T150_REVS_SHIFT;
	revs_on(&gsess, 7500, 7000, 8000, 1);
	expect_log("shift lights from the game's first: three",
	    "write 7: f8 12 07 00 00 00 00\n");
	revs_on(&gsess, 6000, 0, 8000, 2);
	expect_log("shift lights with no first are dark at 75%",
	    "write 7: f8 12 00 00 00 00 00\n");
	revs_on(&gsess, 6800, 0, 8000, 3);
	expect_log("and light one at 85%",
	    "write 7: f8 12 01 00 00 00 00\n");
}

/*
 * -s scales whatever gain the game asked for: the T150 is sent the product,
 * and the G923's mixer renders at it.
 */
static void
test_strength_scales_the_gain(void)
{
	struct t150_effect ef;
	uint8_t p[4];

	reset_session();
	sess.strength = 5000;
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	expect_log("half strength sends a T150 half its gain",
	    "write 2: 42 04\n"
	    "write 2: 43 40\n");
	put_u32(p, 5000);
	frame(T150_OP_SET_GAIN, p, 4, 1, T150_OP_OK, T150_ERR_NONE);
	expect_log("and a quarter for a game's half",
	    "write 2: 43 20\n");
	t150_session_end(&sess, "the client went");
	drain_log();

	/* 5000 at half strength on a G923 is 0x80 + 32. */
	g_reset();
	gsess.strength = 5000;
	g_hello(0);
	constant(&ef, 0, 5000);
	g_upload(&ef, 1);
	g_start(0, 10);
	expect_log("half strength halves a G923's constant",
	    "write 7: 11 00 a0 00 00 00 00\n");
}

/*
 * What a T150 is sent for one upload and its flush, as a string, so two
 * uploads can be compared without spelling out their packets.
 */
static void
t150_bytes_for(struct t150_effect *ef, unsigned int fx_family,
    uint32_t fx, char *out, size_t outlen)
{
	reset_session();
	sess.fx_strength[fx_family] = fx;
	hello(0);
	upload_at(ef, 1);
	(void)tick(1 + T150_EMIT_MS);
	(void)fflush(logfp);
	(void)snprintf(out, outlen, "%s", logbuf + consumed);
	consumed = loglen;
	t150_session_end(&sess, "the client went");
	drain_log();
}

/*
 * -F scales each family of effect by itself: a full constant at half its
 * family's strength is sent as a half constant, and friction follows the
 * damper's strength.
 */
static void
test_effect_strengths(void)
{
	struct t150_effect ef;
	char a[512], b[512];

	constant(&ef, 0, 10000);
	t150_bytes_for(&ef, T150_FX_CONSTANT, 5000, a, sizeof(a));
	constant(&ef, 0, 5000);
	t150_bytes_for(&ef, T150_FX_CONSTANT, T150_DI_MAX, b, sizeof(b));
	if (a[0] == '\0' || strcmp(a, b) != 0)
		fail("a constant at half strength is not a half constant");

	/* A periodic's own gain halves the wave and what it swings about. */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SINE;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX / 2;
	ef.u.periodic.magnitude = 8000;
	ef.u.periodic.offset = 4000;
	ef.u.periodic.period = 100000;
	t150_bytes_for(&ef, T150_FX_PERIODIC, T150_DI_MAX, a, sizeof(a));
	ef.gain = T150_DI_MAX;
	ef.u.periodic.magnitude = 4000;
	ef.u.periodic.offset = 2000;
	t150_bytes_for(&ef, T150_FX_PERIODIC, T150_DI_MAX, b, sizeof(b));
	if (a[0] == '\0' || strcmp(a, b) != 0)
		fail("a sine at half gain is not half a sine");

	/* Another family's strength leaves a constant alone. */
	constant(&ef, 0, 10000);
	t150_bytes_for(&ef, T150_FX_PERIODIC, 0, a, sizeof(a));
	t150_bytes_for(&ef, T150_FX_CONSTANT, T150_DI_MAX, b, sizeof(b));
	if (strcmp(a, b) != 0)
		fail("the periodic strength changed a constant");

	/* Friction is the damper's, at the kind the game asked for. */
	damper(&ef, 0);
	ef.kind = T150_EFFECT_FRICTION;
	t150_bytes_for(&ef, T150_FX_DAMPER, 0, a, sizeof(a));
	t150_bytes_for(&ef, T150_FX_DAMPER, T150_DI_MAX, b, sizeof(b));
	if (strcmp(a, b) == 0)
		fail("friction did not follow the damper's strength");
	t150_bytes_for(&ef, T150_FX_SPRING, 0, a, sizeof(a));
	if (strcmp(a, b) != 0)
		fail("the spring's strength changed friction");

	/*
	 * Applied when an effect is sent, not when it was uploaded: a strength
	 * changed after the upload reaches the effect the wheel holds at the
	 * next send. A constant of 10000 is 0x40 on the wire, half is 0x20.
	 */
	reset_session();
	hello(0);
	constant(&ef, 0, 10000);
	upload_at(&ef, 1);
	(void)tick(1 + T150_EMIT_MS);
	drain_log();
	sess.fx_strength[T150_FX_CONSTANT] = 5000;
	sess.slots[0].dirty = 1;
	(void)tick(1 + 2 * T150_EMIT_MS);
	if (!log_contains("write 4: 03 0e 00 20\n"))
		fail("a strength changed after the upload did not reach it");
	t150_session_end(&sess, "the client went");
	drain_log();

	/* And on a G923, through the mixer: a full constant at half. */
	g_reset();
	gsess.fx_strength[T150_FX_CONSTANT] = 5000;
	g_hello(0);
	constant(&ef, 0, 10000);
	g_upload(&ef, 1);
	g_start(0, 10);
	expect_log("a G923's full constant at half strength",
	    "write 7: 11 00 c0 00 00 00 00\n");

	/* And a strength changed after the start reaches the next pass. */
	gsess.fx_strength[T150_FX_CONSTANT] = T150_DI_MAX;
	gsess.mix_owed = 1;
	(void)t150_session_tick(&gsess, 10 + T150_MIX_PERIOD_MS);
	if (!log_contains("write 7: 1c 00 ff 00 00 00 00\n") &&
	    !log_contains("write 7: 11 00 ff 00 00 00 00\n"))
		fail("a G923 strength changed after the start did not reach it");
}

/*
 * -f flashes the full strip at the redline on the tick, and stops as the revs
 * drop; without it the full strip stays full.
 */
static void
test_g923_rev_lights_flash(void)
{
	unsigned int wait;

	g_reset();
	g_hello(0);
	gsess.leds_flash = 1;
	revs_on(&gsess, 8000, 0, 8000, 10);
	expect_log("the redline lights the whole strip first",
	    "write 7: f8 12 1f 00 00 00 00\n");
	wait = t150_session_tick(&gsess, 11);
	if (wait > T150_LEDS_FLASH_MS)
		fail("a flashing strip did not keep the session waking");
	expect_log("not off before its time", "");
	(void)t150_session_tick(&gsess, 10 + T150_LEDS_FLASH_MS);
	expect_log("then off", "write 7: f8 12 00 00 00 00 00\n");
	revs_on(&gsess, 8100, 0, 8000, 10 + T150_LEDS_FLASH_MS + 5);
	expect_log("revs still at the redline leave the flash alone", "");
	(void)t150_session_tick(&gsess, 10 + 2 * T150_LEDS_FLASH_MS);
	expect_log("then on again", "write 7: f8 12 1f 00 00 00 00\n");

	revs_on(&gsess, 7000, 0, 8000, 10 + 2 * T150_LEDS_FLASH_MS + 5);
	expect_log("a dip below the redline is held", "");
	(void)t150_session_tick(&gsess, 10 + 4 * T150_LEDS_FLASH_MS);
	expect_log("after the hold it fills again",
	    "write 7: f8 12 0f 00 00 00 00\n");
	(void)t150_session_tick(&gsess, 10 + 6 * T150_LEDS_FLASH_MS);
	expect_log("and the flash has stopped", "");

	/*
	 * An engine on its limiter, bouncing across the redline every 20 ms:
	 * the flash still goes dark.
	 */
	g_reset();
	g_hello(0);
	gsess.leds_flash = 1;
	{
		uint64_t t;

		for (t = 10; t < 10 + 3 * T150_LEDS_FLASH_MS; t += 20) {
			revs_on(&gsess, (t / 20) % 2 ? 8000 : 7900, 0, 8000,
			    t);
			(void)t150_session_tick(&gsess, t);
		}
	}
	if (!log_contains("write 7: f8 12 00 00 00 00 00\n"))
		fail("a limiter bounce kept the flash from going dark");

	/* Flashing at a safe state: off, and no more flashes. */
	revs_on(&gsess, 8000, 0, 8000, 1000);
	drain_log();
	t150_session_end(&gsess, "the client went");
	expect_log("a client going stops the flash dark",
	    "write 7: f5 00 00 00 00 00 00\n"
	    "write 7: f8 12 00 00 00 00 00\n");
	(void)t150_session_tick(&gsess, 1000 + 3 * T150_LEDS_FLASH_MS);
	if (log_contains("f8 12 1f"))
		fail("the strip flashed on after the client went");

	/*
	 * And at the watchdog, which leaves the client's hello standing: no
	 * flash on a wheel nobody is driving.
	 */
	g_reset();
	g_hello(0);
	gsess.leds_flash = 1;
	revs_on(&gsess, 8000, 0, 8000, 10);
	drain_log();
	(void)t150_session_tick(&gsess, 10 + T150_WATCHDOG_MS);
	drain_log();
	(void)t150_session_tick(&gsess, 10 + T150_WATCHDOG_MS +
	    3 * T150_LEDS_FLASH_MS);
	if (log_contains("f8 12 1f"))
		fail("the strip flashed on after the watchdog");

	/* Without -f the full strip stays full. */
	g_reset();
	g_hello(0);
	revs_on(&gsess, 8000, 0, 8000, 10);
	drain_log();
	(void)t150_session_tick(&gsess, 10 + 3 * T150_LEDS_FLASH_MS);
	expect_log("no flash without -f", "");
}

/*
 * -c's reload: settings changed under a running session reach the wheel at
 * once. The gain at the new strength for a client that is there, every
 * playing effect at its family's new strength, and -a when no client's
 * spring is in force.
 */
static void
test_restate(void)
{
	struct t150_effect ef;

	/* A T150 with a client: the gain and the playing constant. */
	reset_session();
	hello(0);
	load_and_play(0, 1);
	(void)tick(1 + T150_EMIT_MS);
	drain_log();
	sess.strength = 5000;
	sess.fx_strength[T150_FX_CONSTANT] = 5000;
	t150_session_restate(&sess);
	if (!log_contains("write 2: 43 40\n"))
		fail("a reload did not state the gain at the new strength");
	(void)tick(1 + 2 * T150_EMIT_MS);
	if (!log_contains("write 4: 03 0e 00 20\n"))
		fail("a reload did not reach the playing constant");
	t150_session_end(&sess, "the client went");
	drain_log();

	/*
	 * A session that took the wheel by displacement keeps its pending
	 * flag; a reload still states the gain to it.
	 */
	reset_session();
	sess.pending = 1;
	frame(T150_OP_HELLO, (const uint8_t *)TOKEN, T150_TOKEN_LEN, 0,
	    T150_OP_OK, T150_ERR_NONE);
	(void)tick(1);
	drain_log();
	sess.strength = 5000;
	t150_session_restate(&sess);
	if (!log_contains("write 2: 43 40\n"))
		fail("a displacing client was not given the reload's gain");
	t150_session_end(&sess, "the client went");
	drain_log();

	/*
	 * A client the watchdog found quiet: the reload arms nothing, and the
	 * gain waits for the client's next frame.
	 */
	reset_session();
	hello(0);
	load_and_play(0, 1);
	(void)tick(1 + T150_EMIT_MS);
	(void)tick(1 + T150_WATCHDOG_MS);
	drain_log();
	if (sess.armed)
		fail("the watchdog left the wheel armed");
	sess.clock_ms = 2 + T150_WATCHDOG_MS;
	sess.strength = 5000;
	t150_session_restate(&sess);
	if (sess.armed || log_contains("43 40"))
		fail("a reload under a quiet client armed the watchdog");
	frame(T150_OP_KEEPALIVE, NULL, 0, 3 + T150_WATCHDOG_MS, T150_OP_OK,
	    T150_ERR_NONE);
	(void)tick(3 + T150_WATCHDOG_MS);
	if (!log_contains("write 2: 43 40\n"))
		fail("the reload's gain did not follow the client's next frame");
	t150_session_end(&sess, "the client went");
	drain_log();

	/* No client: the wheel is given the new -a. */
	reset_session();
	sess.autocenter = 2500;
	t150_session_restate(&sess);
	if (!log_contains("write 4: 40 03 19 00\n"))
		fail("a reload with no client did not set the new spring");

	/* A G923 playing a constant: the next pass renders the new one. */
	g_reset();
	g_hello(0);
	constant(&ef, 0, 10000);
	g_upload(&ef, 1);
	g_start(0, 10);
	drain_log();
	gsess.fx_strength[T150_FX_CONSTANT] = 5000;
	t150_session_restate(&gsess);
	(void)t150_session_tick(&gsess, 10 + T150_MIX_PERIOD_MS);
	if (!log_contains(" 00 c0 00 00 00 00\n"))
		fail("a reload did not reach a G923's playing constant");
}

/* A T150 has no lights: the revs are taken and nothing is written. */
static void
test_t150_takes_revs_and_writes_nothing(void)
{
	reset_session();
	hello(0);
	revs_on(&sess, 8000, 7000, 8000, 1);
	expect_log("a T150 is sent no lights", "");
	t150_session_end(&sess, "the client went");
	drain_log();
}

int
main(void)
{
	if ((logfp = open_memstream(&logbuf, &loglen)) == NULL) {
		fprintf(stderr, "daemon_check: cannot open a memory stream\n");
		return 1;
	}
	if (t150_backend_fake(&be, &t150_wheel_t150, logfp) != 0) {
		fprintf(stderr, "daemon_check: cannot open the fake backend\n");
		return 1;
	}
	/*
	 * Everything goes through the wrapper, which is transparent until a
	 * test asks it to refuse. That is how a device error is provoked
	 * without a device.
	 */
	real_write = be.write;
	be.write = failing_write;
	if (t150_backend_fake(&gbe, &t150_wheel_g923, logfp) != 0) {
		fprintf(stderr, "daemon_check: cannot open a G923 backend\n");
		return 1;
	}
	gbe.write = failing_write;

	test_handshake();
	test_in_use();
	test_settings();
	test_upload_and_play();
	test_gain_folding();
	test_downgrade();
	test_ramp();
	test_watchdog();
	test_reupload_keeps_playing();
	test_stop_all_keeps_slots();
	test_session_end_leaves_the_input_open();
	test_gain_reaches_conditions();
	test_panic_paths();
	test_subwire_change_is_silent();
	test_stop_drops_pending_state();
	test_idle_tick_returns_the_watchdog();
	test_emit_rate_is_bounded();
	test_every_slot_gets_its_turn();
	test_updates_faster_than_the_emit_period_are_coalesced();
	test_write_failure_does_not_pin_the_poll_loop();
	test_a_refused_stop_keeps_the_slot_and_retries();
	test_a_late_stop_leaves_the_slot_as_a_prompt_one_would();
	test_a_refused_stop_survives_a_re_upload();
	test_a_start_settles_a_stop_still_owed();
	test_a_displaced_session_hands_over_what_it_could_not_stop();
	test_a_refused_stop_is_not_replayed_as_a_start();
	test_stop_all_tries_every_slot_before_reporting();
	test_reset_reports_a_stop_the_wheel_refused();
	test_every_teardown_stops_every_playing_slot();
	test_destroy_stops_the_effect_and_releases_the_slot();
	test_gain_scales_the_envelope();
	test_a_ramp_is_scaled_by_its_gain();
	test_the_pass_is_capped_and_resumes();
	test_a_burst_that_fails_part_way_is_finished_later();
	test_the_replay_waits_for_the_parameters();
	test_the_replay_does_not_wait_for_a_busy_game();
	test_device_error_is_reported_on_the_next_upload();
	test_backend_epoch_reuploads_everything();
	test_a_re_acquire_restores_the_clients_gain();
	test_a_re_acquire_restores_the_clients_range();
	test_a_re_acquire_restores_the_clients_autocenter();
	test_the_safe_state_restores_the_configured_spring();
	test_the_safe_state_is_limp_without_a_spring();
	test_a_start_after_a_stop_still_teaches_the_wheel();
	test_a_refused_start_is_replayed_when_the_wheel_returns();
	test_a_start_every_frame_does_not_starve_other_slots();
	test_a_downgrade_is_logged_once();
	test_the_parameter_log_names_the_condition();
	test_start_and_stop_are_logged_once_per_transition();
	test_the_watchdog_says_how_long_and_what_it_took();
	test_a_stop_the_wheel_refused_is_not_logged_as_a_stop();
	test_a_reset_and_a_stop_all_say_what_they_took();
	test_a_refused_start_says_so_once_and_the_good_news_comes_back();
	test_a_re_upload_does_not_repeat_the_start_line();
	test_a_start_with_nothing_uploaded_says_so_once();
	test_a_start_on_an_inherited_slot_is_not_a_failed_write();
	test_the_game_setting_its_gain_says_so_when_it_moves();
	test_the_replay_does_not_announce_a_start_the_wheel_refused();
	test_hello_states_the_settings();
	test_only_the_packet_that_moved_is_sent();
	test_an_idle_writer_emits_ahead_of_the_floor();
	test_a_queued_stop_the_wheel_refused_keeps_the_slot();
	test_a_parked_slot_outlives_a_refusal_that_is_not_its_own();
	test_a_queued_write_the_wheel_refused_is_taught_again();
	test_a_stop_refused_late_is_sent_again();
	test_a_refusal_during_the_safe_state_is_not_lost();
	test_a_failed_pass_is_not_brought_forward();
	test_the_floor_holds_unless_asked_otherwise();
	test_a_start_puts_a_ramp_back_to_its_start();
	test_an_upload_does_not_rewind_a_running_ramp();
	test_an_upload_after_the_end_does_not_rewind_a_ramp();
	test_a_finished_ramp_stops_pinning_the_timeout();
	test_a_ramp_waits_for_its_delay_and_repeats();
	test_a_start_refused_in_its_upload_is_replayed();
	test_a_start_refused_after_a_stop_owes_its_upload();
	test_an_endless_repeat_does_not_run_out();
	test_a_long_effect_plays_for_all_of_it();
	test_the_end_of_an_effect_counts_delay_and_iterations();
	test_an_inherited_stop_is_released_across_a_re_acquire();
	test_an_unencodable_effect_is_refused_at_the_door();
	test_a_displacing_clients_settings_wait_for_the_handover();
	test_the_watchdog_gives_the_force_back_when_the_game_returns();
	test_the_watchdog_gives_the_spring_back_when_the_game_returns();
	test_a_spring_nobody_set_is_not_put_back();
	test_a_parked_spring_survives_a_replug();
	test_a_refused_spring_is_tried_again();
	test_a_queued_setting_the_wheel_refused_is_restated();
	test_a_refused_spring_after_goodbye_is_restated();
	test_a_loss_at_the_watchdog_waits_for_the_client();
	test_a_promoted_session_restates_its_settings();
	test_a_loss_with_a_reacquire_states_once();
	test_a_lost_spring_is_restated_once_a_period();
	test_a_lost_spring_survives_a_quick_reconnect();
	test_a_promoted_session_restates_a_lost_spring();
	test_a_refused_watchdog_spring_is_restated_while_quiet();
	test_a_client_that_never_returns_leaves_the_wheel_stopped();
	test_an_effect_that_ended_is_not_put_back();
	test_the_games_own_stop_wins_over_the_recovery();
	test_the_replay_says_why_it_is_replaying();
	test_the_logging_backend_fills_in_every_hook();
	test_the_t150_descriptor();
	test_a_stuck_full_force_is_let_go();
	test_a_force_that_is_not_stuck_is_left_alone();
	test_other_full_effects_are_left_alone();
	test_a_let_go_force_stays_so();
	test_g923_constant();
	test_g923_stuck_full_force();
	test_g923_periodic_and_ramp();
	test_g923_condition_and_settings();
	test_g923_watchdog_and_replug();
	test_g923_sleeps_when_nothing_changes();
	test_g923_spring_survives_a_replug();
	test_g923_repeats_survive_an_update();
	test_g923_a_vibration_outlives_a_refusal();
	test_g923_idle_session_leaves_a_replug_alone();
	test_g923_release_paths();
	test_g923_lost_packet();
	test_a_swapped_wheel();
	test_g923_is_given_the_nearest_range_it_takes();
	test_t150_is_given_the_nearest_range_it_takes();
	test_g923_delayed_start_arms_the_watchdog();
	test_g923_failed_pass();
	test_g923_rev_lights();
	test_revs_are_not_use();
	test_g923_rev_lights_go_dark_when_safe();
	test_g923_dark_session_writes_no_lights();
	test_g923_rev_lights_after_a_replug_and_a_loss();
	test_g923_refused_rev_lights();
	test_g923_owed_dark_strip();
	test_t150_takes_revs_and_writes_nothing();
	test_g923_rev_light_styles();
	test_strength_scales_the_gain();
	test_effect_strengths();
	test_g923_rev_lights_flash();
	test_restate();
	test_g29_is_driven_like_a_g923();
	test_g29_is_told_by_its_release();
	test_a_range_outside_the_bounds_is_refused();
	test_a_parked_slot_is_taught_only_when_the_game_returns();
	test_a_lost_log_line_is_the_only_one();

	(void)fclose(logfp);
	free(logbuf);

	if (failures != 0) {
		fprintf(stderr, "daemon_check: %d failure(s)\n", failures);
		return 1;
	}

	printf("daemon_check: ok\n");
	return 0;
}
