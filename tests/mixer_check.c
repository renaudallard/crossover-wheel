/*
 * mixer_check - the classic Logitech mixer, through simulated time.
 *
 * Every expected byte below is worked out from the wire layout in
 * RESEARCH.md G3 and from what DirectInput says an effect does, and is
 * written out by hand next to the arithmetic that gives it, so a failure
 * says which of the two the mixer got wrong.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdio.h>
#include <string.h>

#include "mixer.h"

static int failures;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

static void
expect_pkt(const char *what, const struct t150_wire *w, const uint8_t *want)
{
	size_t i;

	if (w->len != T150_MIX_CMD_LEN ||
	    memcmp(w->buf, want, T150_MIX_CMD_LEN) != 0) {
		fprintf(stderr, "FAIL %s: got", what);
		for (i = 0; i < w->len; i++)
			fprintf(stderr, " %02x", w->buf[i]);
		fprintf(stderr, "\n");
		failures++;
	}
}

static struct t150_effect
constant(int32_t magnitude, uint32_t direction)
{
	struct t150_effect ef;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.direction = direction;
	ef.u.constant.magnitude = magnitude;
	return ef;
}

static struct t150_effect
periodic(uint8_t kind, int32_t magnitude, uint32_t period_us)
{
	struct t150_effect ef;

	memset(&ef, 0, sizeof(ef));
	ef.kind = kind;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.direction = 9000;
	ef.u.periodic.magnitude = magnitude;
	ef.u.periodic.period = period_us;
	return ef;
}

static struct t150_effect
condition(uint8_t kind, uint8_t slot, int32_t coeff, int32_t saturation)
{
	struct t150_effect ef;

	memset(&ef, 0, sizeof(ef));
	ef.kind = kind;
	ef.slot = slot;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.u.condition.pos_coeff = coeff;
	ef.u.condition.neg_coeff = coeff;
	ef.u.condition.pos_saturation = saturation;
	ef.u.condition.neg_saturation = saturation;
	return ef;
}

/* A mixer just set up, so every slot is known and quiet. */
static void
fresh(struct t150_mix *m)
{
	struct t150_wire out[T150_MIX_SETUP_LEN];

	t150_mix_forget(m);
	if (t150_mix_setup(m, out, T150_MIX_SETUP_LEN) != T150_MIX_SETUP_LEN)
		fail("setup refused room for itself");
}

/* What constant_byte returns for a constant slot stopped by the pass. */
#define STOPPED	0x100

/* The constant byte one pass gives a single effect at now. */
static int
constant_byte(struct t150_mix *m, const struct t150_mix_effect *fx, size_t n,
    uint32_t gain, uint64_t now)
{
	struct t150_wire out[T150_MIX_SLOTS];
	size_t i, got;

	got = t150_mix_pass(m, fx, n, gain, now, out, T150_MIX_SLOTS);
	for (i = 0; i < got; i++) {
		if ((out[i].buf[0] & 0xf0) != 0x10)
			continue;
		if ((out[i].buf[0] & 0x0f) == 0x03)
			return STOPPED;
		return out[i].buf[2];
	}

	return -1;	/* unchanged */
}

static void
test_setup(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SETUP_LEN];
	static const uint8_t loop[] = { 0x0d, 0, 0, 0, 0, 0, 0 };
	/* Every slot stopped: 0x10, 0x20, 0x40, 0x80 plus 3. */
	static const uint8_t s0[] = { 0x13, 0, 0, 0, 0, 0, 0 };
	static const uint8_t s1[] = { 0x23, 0, 0, 0, 0, 0, 0 };
	static const uint8_t s2[] = { 0x43, 0, 0, 0, 0, 0, 0 };
	static const uint8_t s3[] = { 0x83, 0, 0, 0, 0, 0, 0 };

	t150_mix_forget(&m);
	if (t150_mix_setup(&m, out, T150_MIX_SETUP_LEN - 1) != 0)
		fail("setup wrote into too small an array");
	if (t150_mix_setup(&m, out, T150_MIX_SETUP_LEN) != T150_MIX_SETUP_LEN) {
		fail("setup is not five packets");
		return;
	}
	expect_pkt("setup loop mode", &out[0], loop);
	expect_pkt("setup slot 0 stopped", &out[1], s0);
	expect_pkt("setup slot 1 stopped", &out[2], s1);
	expect_pkt("setup slot 2 stopped", &out[3], s2);
	expect_pkt("setup slot 3 stopped", &out[4], s3);

	if (t150_mix_pass(&m, NULL, 0, T150_DI_MAX, 0, out, T150_MIX_SLOTS)
	    != 0)
		fail("a pass with nothing to play after setup sent something");
}

static void
test_constant(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SLOTS];
	struct t150_effect ef = constant(5000, 9000);
	struct t150_mix_effect fx = { &ef, 0, 0 };
	/*
	 * 0x80 + 5000 * 128 / 10000 = 0x80 + 64, loaded with 0x01 since the
	 * setup left the slot stopped.
	 */
	static const uint8_t half[] = { 0x11, 0x00, 0xc0, 0, 0, 0, 0 };

	fresh(&m);
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS)
	    != 1) {
		fail("a constant is not one packet");
		return;
	}
	expect_pkt("constant at half", &out[0], half);

	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 2, out, T150_MIX_SLOTS)
	    != 0)
		fail("an unchanged constant was sent again");

	/* Half again from the device gain: 2500 is 0x80 + 32. */
	if (constant_byte(&m, &fx, 1, 5000, 4) != 0xa0)
		fail("the device gain did not scale the constant");

	/* Full scale each way, 0x80 + 128 clamped to 0xff, and 0x00. */
	ef.u.constant.magnitude = T150_DI_MAX;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 6) != 0xff)
		fail("full positive force is not 0xff");
	ef.u.constant.magnitude = -T150_DI_MAX;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 8) != 0x00)
		fail("full negative force is not 0x00");

	/* Aimed west, the same magnitude pushes the other way: 0x80 - 64. */
	ef.u.constant.magnitude = 5000;
	ef.direction = 27000;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 10) != 0x40)
		fail("a constant aimed west did not reverse");

	/*
	 * Aimed north, nothing reaches a wheel that turns east and west, and
	 * the slot is stopped rather than sent the middle byte.
	 */
	ef.direction = 0;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 12) != STOPPED)
		fail("a constant aimed north was not stopped");

	/* A magnitude past full scale is held at full scale. */
	ef.direction = 9000;
	ef.u.constant.magnitude = 400000;
	if (t150_mix_level(&fx, 14) != T150_DI_MAX)
		fail("a constant past full scale left the range");

	/*
	 * Two constants add, and the sum clamps at full scale before the
	 * device gain scales it: 16000 is held at 10000, and half gain makes
	 * that 5000, 0xc0. Scaling first would give 8000, 0xe6.
	 */
	{
		struct t150_effect a = constant(8000, 9000);
		struct t150_effect b = constant(8000, 9000);
		struct t150_mix_effect two[2] = { { &a, 0, 0 }, { &b, 0, 0 } };

		if (constant_byte(&m, two, 2, 5000, 16) != 0xc0)
			fail("two strong constants were not clamped first");
	}
}

/*
 * The constant slot never holds the middle byte, which the G29's firmware
 * renders as the least force there is rather than none (RESEARCH.md G14):
 * it is stopped instead, as Logitech's driver stops it, and loaded again
 * with the next force.
 */
static void
test_constant_zero_stops(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SLOTS];
	struct t150_effect ef = constant(5000, 9000);
	struct t150_mix_effect fx = { &ef, 0, 0 };
	static const uint8_t stop[] = { 0x13, 0, 0, 0, 0, 0, 0 };
	static const uint8_t back[] = { 0x11, 0x00, 0xc0, 0, 0, 0, 0 };

	fresh(&m);
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 0) != 0xc0)
		fail("a constant did not play");

	/* Nothing left to sum: one stop, then silence. */
	if (t150_mix_pass(&m, NULL, 0, T150_DI_MAX, 2, out, T150_MIX_SLOTS)
	    != 1) {
		fail("the end of the force was not one packet");
		return;
	}
	expect_pkt("no force stops the constant slot", &out[0], stop);
	if (t150_mix_pass(&m, NULL, 0, T150_DI_MAX, 4, out, T150_MIX_SLOTS)
	    != 0)
		fail("a stopped constant slot was stopped again");

	/* The force back: loaded, since the slot no longer plays. */
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 6, out, T150_MIX_SLOTS)
	    != 1) {
		fail("the force coming back was not one packet");
		return;
	}
	expect_pkt("a force after a stop loads the slot", &out[0], back);

	/*
	 * Levels that round to the middle byte stop too: 0x80 + level * 128
	 * / 10000 is 0x80 from -78 to 78, and the first to play are 79 and
	 * -79.
	 */
	ef.u.constant.magnitude = 77;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 8) != STOPPED)
		fail("a level that rounds to the middle byte still played");
	ef.u.constant.magnitude = -78;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 10) != -1)
		fail("a negative level that rounds to the middle byte played");
	ef.u.constant.magnitude = 79;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 12) != 0x81)
		fail("the least positive force on the wire was not 0x81");
	/*
	 * 0x7f, which the G29 renders as no force (RESEARCH.md G14): the
	 * byte keeps 0x80 as its middle, as new-lg4ff's does, rather than
	 * bet on that wheel's zero.
	 */
	ef.u.constant.magnitude = -79;
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 14) != 0x7f)
		fail("the first negative level to play was not 0x7f");
}

static void
test_window(void)
{
	struct t150_mix m;
	struct t150_effect ef = constant(5000, 9000);
	struct t150_mix_effect fx = { &ef, 100, 2 };

	/* 100 ms of delay, then two passes of 50 ms: 200 to 300. */
	ef.start_delay = 100000;
	ef.duration = 50000;

	if (t150_mix_running(&fx, 150) || t150_mix_running(&fx, 199))
		fail("an effect ran during its start delay");
	if (!t150_mix_running(&fx, 200) || !t150_mix_running(&fx, 299))
		fail("an effect did not run through both iterations");
	if (t150_mix_running(&fx, 300))
		fail("an effect ran past its iterations");
	if (t150_mix_running(&fx, 50))
		fail("an effect ran before it was started");

	fresh(&m);
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 250) != 0xc0)
		fail("a running effect pushed nothing");
	if (constant_byte(&m, &fx, 1, T150_DI_MAX, 300) != STOPPED)
		fail("an expired effect was not released");

	/* Repeated until it is stopped: no last pass, and no end to wait for. */
	fx.iterations = T150_ITERATIONS_INFINITE;
	if (!t150_mix_running(&fx, 100000000))
		fail("an effect repeated for ever ended");
	if (t150_mix_next(&fx, 100000000) != UINT64_MAX)
		fail("an effect repeated for ever has an end to wait for");
	/* A pass too short to see is over however often it is repeated. */
	ef.duration = 999;
	if (t150_mix_running(&fx, 200))
		fail("a pass of no length ran");

	/* A duration of 0 never ends, as the session has it. */
	ef.start_delay = 0;
	ef.duration = 0;
	fx.iterations = 0;
	if (!t150_mix_running(&fx, 1000000))
		fail("a duration of 0 ended");
}

static void
test_periodic(void)
{
	struct t150_effect ef = periodic(T150_EFFECT_SQUARE, 4000, 100000);
	struct t150_mix_effect fx = { &ef, 0, 0 };

	/* A 100 ms square: +4000 for the first half, -4000 for the second. */
	if (t150_mix_level(&fx, 10) != 4000 ||
	    t150_mix_level(&fx, 60) != -4000)
		fail("the square is not up then down");
	/* And again a cycle later. */
	if (t150_mix_level(&fx, 110) != 4000)
		fail("the square did not repeat");

	/* A quarter period of a sine is its peak, half a period zero. */
	ef.kind = T150_EFFECT_SINE;
	if (t150_mix_level(&fx, 25) != 4000)
		fail("a sine at a quarter period is not at its peak");
	if (t150_mix_level(&fx, 50) != 0)
		fail("a sine at half a period is not at zero");

	/* A phase of 90 degrees puts the peak at the start. */
	ef.u.periodic.phase = 9000;
	if (t150_mix_level(&fx, 0) != 4000)
		fail("the phase did not move the sine");
	ef.u.periodic.phase = 0;

	/* The triangle reaches its peak a quarter in, like the sine. */
	ef.kind = T150_EFFECT_TRIANGLE;
	if (t150_mix_level(&fx, 0) != 0 || t150_mix_level(&fx, 25) != 4000 ||
	    t150_mix_level(&fx, 75) != -4000)
		fail("the triangle is not aligned with the sine");

	/* The sawtooths run from one end to the other over a period. */
	ef.kind = T150_EFFECT_SAWTOOTH_UP;
	if (t150_mix_level(&fx, 0) != -4000 || t150_mix_level(&fx, 50) != 0)
		fail("the rising sawtooth does not rise");
	ef.kind = T150_EFFECT_SAWTOOTH_DOWN;
	if (t150_mix_level(&fx, 0) != 4000 || t150_mix_level(&fx, 50) != 0)
		fail("the falling sawtooth does not fall");

	/* The offset shifts the whole wave. */
	ef.kind = T150_EFFECT_SQUARE;
	ef.u.periodic.offset = 1000;
	if (t150_mix_level(&fx, 10) != 5000 ||
	    t150_mix_level(&fx, 60) != -3000)
		fail("the offset did not shift the wave");

	/* A periodic keeps its direction off the wire, as the T150 does. */
	ef.direction = 0;
	if (t150_mix_level(&fx, 10) != 5000)
		fail("a periodic aimed north went quiet");

	/* A period of 0 has no cycle, so only the offset is left. */
	ef.u.periodic.period = 0;
	if (t150_mix_level(&fx, 10) != 1000)
		fail("a periodic with no period did more than its offset");

	/*
	 * The angle is right after a long run, not merely in range. 2^50 ms
	 * times a thousand times 36000 would pass 64 bits if the angle were
	 * not reduced first. A 100 ms period puts 2^50 ms at the same point
	 * of the cycle as 24 ms, since 2^50 = 1125899906842624.
	 */
	ef.kind = T150_EFFECT_SINE;
	ef.u.periodic.offset = 0;
	ef.u.periodic.period = 100000;
	if (t150_mix_level(&fx, (uint64_t)1 << 50) !=
	    t150_mix_level(&fx, 24) || t150_mix_level(&fx, 24) == 0)
		fail("a sine after a long run is at the wrong point");
}

static void
test_ramp_and_envelope(void)
{
	struct t150_effect ef;
	struct t150_mix_effect fx = { &ef, 0, 0 };

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.duration = 1000000;
	ef.gain = T150_DI_MAX;
	ef.direction = 9000;
	ef.u.ramp.start = -10000;
	ef.u.ramp.end = 10000;

	/*
	 * A quarter of the way along a 1 s ramp from -10000 to 10000 is
	 * -5000, half way is 0.
	 */
	if (t150_mix_level(&fx, 250) != -5000)
		fail("a ramp a quarter along is not at -5000");
	if (t150_mix_level(&fx, 500) != 0)
		fail("a ramp half along is not at zero");
	/* And one played three times begins again with each. */
	fx.iterations = 3;
	if (t150_mix_level(&fx, 1250) != -5000)
		fail("the second pass of a ramp is not a slide of its own");
	fx.iterations = 0;
	if (t150_mix_level(&fx, 1000) != 0)
		fail("a finished ramp still pushed");

	/* An endless ramp holds its start. */
	ef.duration = T150_DURATION_INFINITE;
	if (t150_mix_level(&fx, 5000) != -10000)
		fail("an endless ramp did not hold its start");

	/*
	 * A constant of 10000 with a 100 ms attack from 0 and a 200 ms fade
	 * to 0 over a 1 s effect: half strength half way through the attack,
	 * full in the middle, half strength half way through the fade.
	 */
	ef = constant(10000, 9000);
	ef.duration = 1000000;
	ef.envelope.present = 1;
	ef.envelope.attack_time = 100000;
	ef.envelope.attack_level = 0;
	ef.envelope.fade_time = 200000;
	ef.envelope.fade_level = 0;
	if (t150_mix_level(&fx, 50) != 5000)
		fail("the attack is not half way at half its time");
	if (t150_mix_level(&fx, 500) != 10000)
		fail("the envelope weakened the middle");
	if (t150_mix_level(&fx, 900) != 5000)
		fail("the fade is not half way at half its time");

	/* A negative effect keeps its sign through the envelope. */
	ef.u.constant.magnitude = -10000;
	if (t150_mix_level(&fx, 50) != -5000)
		fail("the envelope lost a negative effect's sign");

	/* An endless effect has no fade. */
	ef.u.constant.magnitude = 10000;
	ef.duration = T150_DURATION_INFINITE;
	if (t150_mix_level(&fx, 900) != 10000)
		fail("an endless effect faded");
}

/* When an effect can next change, which is when a pass is next needed. */
static void
test_next(void)
{
	struct t150_effect ef = constant(5000, 9000);
	struct t150_mix_effect fx = { &ef, 100, 0 };

	/* An endless constant never changes once it runs. */
	if (t150_mix_next(&fx, 150) != UINT64_MAX)
		fail("an endless constant asked for another pass");

	/* Its start delay running out is a change: 100 + 50 ms. */
	ef.start_delay = 50000;
	if (t150_mix_next(&fx, 120) != 150)
		fail("a start delay did not ask for a pass when it ends");
	ef.start_delay = 0;

	/* An attack changes all through, and not after: 100 ms from 100. */
	ef.envelope.present = 1;
	ef.envelope.attack_time = 100000;
	if (t150_mix_next(&fx, 150) != 150)
		fail("an attack under way did not change continuously");
	if (t150_mix_next(&fx, 250) != UINT64_MAX)
		fail("an endless effect past its attack still asked");

	/*
	 * A 500 ms effect from 100 with that attack and a 200 ms fade: the
	 * fade begins at 400 and the effect ends at 600; in the fade it
	 * changes all the time.
	 */
	ef.duration = 500000;
	ef.envelope.fade_time = 200000;
	if (t150_mix_next(&fx, 250) != 400)
		fail("the fade's beginning was not the next change");
	if (t150_mix_next(&fx, 450) != 450)
		fail("a fade under way did not change continuously");
	if (t150_mix_next(&fx, 600) != UINT64_MAX)
		fail("a finished effect asked for a pass");

	/* Without an envelope, only its end, and with two passes the second. */
	ef.envelope.present = 0;
	fx.iterations = 2;
	if (t150_mix_next(&fx, 250) != 1100)
		fail("a two pass effect did not ask for its end");

	/*
	 * With an attack, each iteration starts it again: the second begins
	 * at 600.
	 */
	ef.envelope.present = 1;
	ef.envelope.fade_time = 0;
	if (t150_mix_next(&fx, 250) != 600)
		fail("the next iteration's attack was not the next change");

	/*
	 * An endless ramp holds its start, but its envelope still shapes it:
	 * through the attack it changes all the time.
	 */
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_RAMP;
	ef.duration = T150_DURATION_INFINITE;
	ef.gain = T150_DI_MAX;
	ef.direction = 9000;
	ef.u.ramp.start = 5000;
	ef.u.ramp.end = 5000;
	ef.envelope.present = 1;
	ef.envelope.attack_time = 100000;
	fx.started_ms = 100;
	if (t150_mix_next(&fx, 150) != 150)
		fail("an endless ramp's attack did not change continuously");

	/* An envelope on a condition renders nothing and asks for nothing. */
	ef = condition(T150_EFFECT_DAMPER, 1, 5000, 10000);
	ef.envelope.present = 1;
	ef.envelope.attack_time = 2000000;
	fx.started_ms = 100;
	if (t150_mix_next(&fx, 150) != UINT64_MAX)
		fail("an envelope on a condition asked for passes");

	/* A periodic moves all the time, unless it has no period. */
	ef = periodic(T150_EFFECT_SINE, 4000, 100000);
	fx.iterations = 0;
	if (t150_mix_next(&fx, 150) != 150)
		fail("a sine did not change continuously");
	ef.u.periodic.period = 0;
	if (t150_mix_next(&fx, 150) != UINT64_MAX)
		fail("a periodic with no period asked for passes");
}

static void
test_conditions(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SLOTS];
	struct t150_effect sp = condition(T150_EFFECT_SPRING, 1, 10000, 10000);
	struct t150_effect da = condition(T150_EFFECT_DAMPER, 2, 5000, 10000);
	struct t150_effect fr = condition(T150_EFFECT_FRICTION, 3, 5000, 10000);
	struct t150_effect in = condition(T150_EFFECT_INERTIA, 4, 5000, 10000);
	struct t150_mix_effect fx[4] = {
		{ &sp, 0, 0 }, { &da, 0, 0 }, { &fr, 0, 0 }, { &in, 0, 0 }
	};
	/*
	 * The spring in slot 1, loaded with 0x21. The centre is position
	 * 10000 * 2047 / 20000 = 1023 on both edges: 1023 >> 3 = 0x7f, and
	 * 1023 & 7 = 7, which goes at bits 5 to 7 for the high edge and 1 to 3
	 * for the low one, 0xe0 | 0x0e. Full coefficients are 16 sixteenths,
	 * sent as 15 on each side, 0xff. Full saturation is 0xff.
	 */
	static const uint8_t spring_full[] = {
		0x21, 0x0b, 0x7f, 0x7f, 0xff, 0xee, 0xff
	};
	/* The damper in slot 2: half is 8 sixteenths each side. */
	static const uint8_t damper_half[] = {
		0x41, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff
	};
	/* Friction in slot 3, sent as the same damper. */
	static const uint8_t friction_as_damper[] = {
		0x81, 0x0c, 0x08, 0x00, 0x08, 0x00, 0xff
	};
	static const uint8_t slot1_stop[] = { 0x23, 0, 0, 0, 0, 0, 0 };
	size_t got;

	fresh(&m);
	got = t150_mix_pass(&m, fx, 4, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	if (got != 3) {
		fail("three conditions are not three packets");
		return;
	}
	expect_pkt("spring", &out[0], spring_full);
	expect_pkt("damper", &out[1], damper_half);
	expect_pkt("friction as damper", &out[2], friction_as_damper);
	/* The inertia had no slot left and must not have taken one. */

	/* Half the device gain halves the slope and the saturation. */
	{
		/* Damper 5000 at half gain is 4 sixteenths, 255 / 2 = 127. */
		static const uint8_t damper_gained[] = {
			0x4c, 0x0c, 0x04, 0x00, 0x04, 0x00, 0x7f
		};

		got = t150_mix_pass(&m, fx, 2, 5000, 2, out, T150_MIX_SLOTS);
		/*
		 * Slot 1 changes too, its spring at 8 sixteenths sent as 7,
		 * and slot 3 is stopped now that friction is not passed.
		 */
		if (got != 3) {
			fail("a gain change did not resend both conditions");
		} else {
			expect_pkt("damper at half gain", &out[1],
			    damper_gained);
		}
	}

	/* A damper that pushes along on one side has the sign there alone. */
	{
		static const uint8_t left[] = {
			0x41, 0x0c, 0x08, 0x01, 0x08, 0x00, 0xff
		};
		static const uint8_t right[] = {
			0x41, 0x0c, 0x08, 0x00, 0x08, 0x01, 0xff
		};

		da.u.condition.neg_coeff = -5000;
		fresh(&m);
		(void)t150_mix_pass(&m, fx, 2, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		expect_pkt("damper with a negative left", &out[1], left);
		da.u.condition.neg_coeff = 5000;
		da.u.condition.pos_coeff = -5000;
		fresh(&m);
		(void)t150_mix_pass(&m, fx, 2, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		expect_pkt("damper with a negative right", &out[1], right);
		da.u.condition.pos_coeff = 5000;
	}

	/* The spring stops, and its slot is stopped with 0x23. */
	fresh(&m);
	(void)t150_mix_pass(&m, fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	got = t150_mix_pass(&m, NULL, 0, T150_DI_MAX, 2, out, T150_MIX_SLOTS);
	if (got != 1)
		fail("a stopped condition is not one packet");
	else
		expect_pkt("spring stopped", &out[0], slot1_stop);

	/*
	 * A damper replacing the spring does not take the spring's slot in
	 * the same pass: slot 1 is stopped with 0x23 and the damper loaded
	 * into slot 2, which was known to be stopped, with 0x41.
	 */
	fresh(&m);
	(void)t150_mix_pass(&m, fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	got = t150_mix_pass(&m, fx + 1, 1, T150_DI_MAX, 2, out,
	    T150_MIX_SLOTS);
	if (got != 2) {
		fail("a replaced condition is not a stop and a load");
	} else {
		expect_pkt("the replaced spring stopped", &out[0], slot1_stop);
		if (out[1].buf[0] != 0x41 || out[1].buf[1] != 0x0c)
			fail("the damper did not take the free slot");
	}

	/*
	 * A saturation of 50 is a clip of 50 * 255 / 10000 = 1. A spring is
	 * sent it, the least it can be. A damper is sent 2, since the G29's
	 * firmware takes a damper clip of 1 for no clip at all, full force
	 * (RESEARCH.md G14).
	 */
	fresh(&m);
	sp.u.condition.pos_saturation = 50;
	sp.u.condition.neg_saturation = 50;
	da.u.condition.pos_saturation = 50;
	da.u.condition.neg_saturation = 50;
	got = t150_mix_pass(&m, fx, 2, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	if (got != 2) {
		fail("a weak spring and damper are not two packets");
	} else {
		if (out[0].buf[6] != 1)
			fail("a spring's clip of 1 was not sent as 1");
		if (out[1].buf[6] != 2)
			fail("a damper's clip of 1 was not sent as 2");
	}

	/*
	 * A condition with no saturation is stopped, not loaded. For the
	 * damper this is what keeps it safe: a damper clip of 0 is full force
	 * on the G29 (RESEARCH.md G14).
	 */
	fresh(&m);
	sp.u.condition.pos_saturation = 0;
	sp.u.condition.neg_saturation = 0;
	if (t150_mix_pass(&m, fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS) != 0)
		fail("a spring with no strength was loaded");
	fresh(&m);
	da.u.condition.pos_saturation = 0;
	da.u.condition.neg_saturation = 0;
	if (t150_mix_pass(&m, fx + 1, 1, T150_DI_MAX, 0, out,
	    T150_MIX_SLOTS) != 0)
		fail("a damper with no saturation was loaded");
}

/*
 * A condition keeps its wire slot while others come and go, and a slot is
 * only loaded once it is known to be stopped.
 */
static void
test_condition_slots(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SLOTS];
	struct t150_effect sp = condition(T150_EFFECT_SPRING, 2, 10000, 10000);
	struct t150_effect da = condition(T150_EFFECT_DAMPER, 5, 5000, 10000);
	struct t150_mix_effect fx[2] = { { &sp, 0, 0 }, { &da, 0, 0 } };
	static const uint8_t slot1_stop[] = { 0x23, 0, 0, 0, 0, 0, 0 };
	size_t got;

	/* Spring in wire slot 1, damper in 2; the spring stops. */
	fresh(&m);
	(void)t150_mix_pass(&m, fx, 2, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	got = t150_mix_pass(&m, fx + 1, 1, T150_DI_MAX, 2, out,
	    T150_MIX_SLOTS);
	if (got != 1)
		fail("stopping one condition touched another");
	else
		expect_pkt("only the spring's slot stops", &out[0], slot1_stop);

	/*
	 * The same effect changing kind while it plays: its slot is stopped
	 * by one pass and loaded with the new kind by the next.
	 */
	fresh(&m);
	(void)t150_mix_pass(&m, fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	sp.kind = T150_EFFECT_DAMPER;
	got = t150_mix_pass(&m, fx, 1, T150_DI_MAX, 2, out, T150_MIX_SLOTS);
	if (got != 1)
		fail("a kind change did not stop the slot first");
	else
		expect_pkt("a kind change stops first", &out[0], slot1_stop);
	got = t150_mix_pass(&m, fx, 1, T150_DI_MAX, 4, out, T150_MIX_SLOTS);
	if (got != 1 || out[0].buf[0] != 0x21 || out[0].buf[1] != 0x0c)
		fail("a kind change was not loaded after its stop");
	sp.kind = T150_EFFECT_SPRING;

	/*
	 * A forgotten wheel may be rendering anything in slot 1, so it is
	 * stopped before the spring goes in: the constant is loaded, the three
	 * condition slots stopped, and the spring loaded on the next pass.
	 */
	t150_mix_forget(&m);
	got = t150_mix_pass(&m, fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	if (got != T150_MIX_SLOTS || out[1].buf[0] != 0x23)
		fail("a forgotten slot was loaded before it was stopped");
	/* And the pass says it left the load for the next one. */
	if (!m.pending)
		fail("a pass that deferred a load did not say so");
	got = t150_mix_pass(&m, fx, 1, T150_DI_MAX, 2, out, T150_MIX_SLOTS);
	if (got != 1 || out[0].buf[0] != 0x21 || out[0].buf[1] != 0x0b)
		fail("the spring was not loaded once its slot was stopped");
	if (m.pending)
		fail("a pass with nothing left over said it had");

	/*
	 * Three conditions hold the slots and one stops while a fourth waits:
	 * the freed slot is not reloaded this pass, so the next is owed.
	 */
	{
		struct t150_effect c[4];
		struct t150_mix_effect f[4];
		size_t k;

		for (k = 0; k < 4; k++) {
			c[k] = condition(T150_EFFECT_DAMPER, (uint8_t)(k + 1),
			    5000, 10000);
			f[k].ef = &c[k];
			f[k].started_ms = 0;
			f[k].iterations = 0;
		}
		fresh(&m);
		(void)t150_mix_pass(&m, f, 4, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		if (m.pending)
			fail("a fourth condition with no slot owed a pass");
		(void)t150_mix_pass(&m, f + 1, 3, T150_DI_MAX, 2, out,
		    T150_MIX_SLOTS);
		if (!m.pending)
			fail("a condition waiting for a slot owed no pass");
		got = t150_mix_pass(&m, f + 1, 3, T150_DI_MAX, 4, out,
		    T150_MIX_SLOTS);
		if (got != 1 || out[0].buf[0] != 0x21)
			fail("the waiting condition took no freed slot");
	}

	/*
	 * A condition that renders nothing takes no slot, whichever way it
	 * lost its strength, so a spring started after three of them plays.
	 */
	{
		struct t150_effect c[4];
		struct t150_mix_effect f[4];
		size_t k;

		for (k = 0; k < 4; k++) {
			c[k] = condition(T150_EFFECT_DAMPER, (uint8_t)k, 5000,
			    10000);
			f[k].ef = &c[k];
			f[k].started_ms = 0;
			f[k].iterations = 0;
		}
		/* No saturation, no coefficient, and one under a sixteenth. */
		c[0].u.condition.pos_saturation = 0;
		c[0].u.condition.neg_saturation = 0;
		c[1].u.condition.pos_coeff = 0;
		c[1].u.condition.neg_coeff = 0;
		c[2].u.condition.pos_coeff = 624;
		c[2].u.condition.neg_coeff = -624;
		c[3] = condition(T150_EFFECT_SPRING, 3, 10000, 10000);
		fresh(&m);
		got = t150_mix_pass(&m, f, 4, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		if (got != 1 || out[0].buf[0] != 0x21 || out[0].buf[1] != 0x0b)
			fail("conditions that render nothing kept a spring out");

		/* One whose strength goes gives its slot to one that waits. */
		for (k = 0; k < 3; k++)
			c[k] = condition(T150_EFFECT_DAMPER, (uint8_t)k, 5000,
			    10000);
		fresh(&m);
		(void)t150_mix_pass(&m, f, 4, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		c[1].u.condition.pos_coeff = 0;
		c[1].u.condition.neg_coeff = 0;
		got = t150_mix_pass(&m, f, 4, T150_DI_MAX, 2, out,
		    T150_MIX_SLOTS);
		if (got != 1 || out[0].buf[0] != 0x43 || !m.pending)
			fail("a condition with no strength left kept its slot");
		got = t150_mix_pass(&m, f, 4, T150_DI_MAX, 4, out,
		    T150_MIX_SLOTS);
		if (got != 1 || out[0].buf[0] != 0x41 || out[0].buf[1] != 0x0b)
			fail("the spring did not take the slot it left");

		/* No gain stops them all, and its return loads them again. */
		if (t150_mix_pass(&m, f, 4, 0, 6, out, T150_MIX_SLOTS) != 3)
			fail("a gain of 0 did not stop three conditions");
		if (t150_mix_pass(&m, f, 4, T150_DI_MAX, 8, out,
		    T150_MIX_SLOTS) != 3 || (out[0].buf[0] & 0x0f) != 0x01)
			fail("the conditions did not come back with the gain");

		/*
		 * And the same three, not one that had been waiting: the one
		 * without a place is now the first there is.
		 */
		for (k = 0; k < 4; k++)
			c[k] = condition(T150_EFFECT_DAMPER, (uint8_t)k, 5000,
			    10000);
		c[3].kind = T150_EFFECT_SPRING;
		fresh(&m);
		(void)t150_mix_pass(&m, f + 1, 3, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		(void)t150_mix_pass(&m, f, 4, 0, 2, out, T150_MIX_SLOTS);
		(void)t150_mix_pass(&m, f, 4, 0, 4, out, T150_MIX_SLOTS);
		got = t150_mix_pass(&m, f, 4, T150_DI_MAX, 6, out,
		    T150_MIX_SLOTS);
		if (got != 3 || out[2].buf[1] != 0x0b)
			fail("a gain of 0 gave a place to another condition");
	}

	/*
	 * The highest slot number is an owner like any other, not none: a
	 * condition in slot 255 keeps its wire slot, so a second condition
	 * does not take it.
	 */
	{
		struct t150_effect hi = condition(T150_EFFECT_DAMPER, 255,
		    5000, 10000);
		struct t150_effect lo = condition(T150_EFFECT_DAMPER, 3,
		    5000, 10000);
		struct t150_mix_effect two[2] = {
			{ &hi, 0, 0 }, { &lo, 0, 0 }
		};

		fresh(&m);
		(void)t150_mix_pass(&m, two, 1, T150_DI_MAX, 0, out,
		    T150_MIX_SLOTS);
		got = t150_mix_pass(&m, two, 2, T150_DI_MAX, 2, out,
		    T150_MIX_SLOTS);
		if (got != 1 || out[0].buf[0] != 0x41)
			fail("slot 255 lost its wire slot to another effect");
	}

	/*
	 * A pass with no room for everything owes the rest. Both slots here
	 * are known, so nothing else in the pass defers anything: the constant
	 * moves and the spring goes into a slot known to be stopped, and with
	 * room for one the spring is what is owed.
	 */
	{
		struct t150_effect c = constant(5000, 9000);
		struct t150_mix_effect both[2] = {
			{ &c, 0, 0 }, { &sp, 0, 0 }
		};

		fresh(&m);
		if (t150_mix_pass(&m, both, 2, T150_DI_MAX, 0, out, 1) != 1)
			fail("a pass with room for one wrote more or nothing");
		if (!m.pending)
			fail("a pass that ran out of room did not say so");
	}
}

static void
test_spring_sides(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SLOTS];
	struct t150_effect sp = condition(T150_EFFECT_SPRING, 1, 10000, 10000);
	struct t150_mix_effect fx = { &sp, 0, 0 };
	/*
	 * The negative side off: its coefficient under a sixteenth, so its
	 * edge goes to position 0, both edge bytes and bits 0, and its slope
	 * field to 0. The positive side keeps 15 and its edge at 1023.
	 */
	static const uint8_t one_sided[] = {
		0x21, 0x0b, 0x00, 0x7f, 0xf0, 0xe0, 0xff
	};
	/*
	 * And the positive side off, whose edge goes to the other end, 2047:
	 * 0xff and all three bits, 0xe0. The negative edge is at 1023.
	 */
	static const uint8_t other_sided[] = {
		0x21, 0x0b, 0x7f, 0xff, 0x0f, 0xee, 0xff
	};
	/*
	 * A deadband of 1000 either side of a centre of 2000: edges at 1000
	 * and 3000, positions 11000 * 2047 / 20000 = 1125 and 13000 * 2047 /
	 * 20000 = 1330. 1125 is 0x8c << 3 | 5, 1330 is 0xa6 << 3 | 2. A
	 * negative coefficient on the positive side sets bit 4.
	 */
	static const uint8_t banded[] = {
		0x21, 0x0b, 0x8c, 0xa6, 0xff, 0x5a, 0xff
	};

	fresh(&m);
	sp.u.condition.neg_coeff = 500;
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, 1) != 1)
		fail("a one sided spring was not sent");
	else
		expect_pkt("one sided spring", &out[0], one_sided);

	fresh(&m);
	sp.u.condition.neg_coeff = 10000;
	sp.u.condition.pos_coeff = 500;
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, 1) != 1)
		fail("a spring on its other side was not sent");
	else
		expect_pkt("other sided spring", &out[0], other_sided);
	sp.u.condition.pos_coeff = 10000;

	/*
	 * One saturation on the wire for two in DirectInput, so the larger:
	 * a side the game left at 0 must not take the other side's 0xff with
	 * it, and must not stop the slot.
	 */
	fresh(&m);
	sp.u.condition.neg_coeff = 10000;
	sp.u.condition.neg_saturation = 0;
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, 1) != 1)
		fail("a spring with one side saturated at 0 was stopped");
	else if (out[0].buf[6] != 0xff)
		fail("a spring took the smaller of its two saturations");
	sp.u.condition.neg_saturation = 10000;

	/*
	 * A negative deadband is none: both edges at the centre, 1023, as in
	 * the full spring of test_conditions.
	 */
	fresh(&m);
	sp.u.condition.neg_coeff = 10000;
	sp.u.condition.deadband = -5000;
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, 1) != 1)
		fail("a spring with a negative deadband was not sent");
	else if (out[0].buf[2] != 0x7f || out[0].buf[3] != 0x7f)
		fail("a negative deadband put the edges the wrong way round");

	fresh(&m);
	sp.u.condition.neg_coeff = 10000;
	sp.u.condition.pos_coeff = -10000;
	sp.u.condition.center = 2000;
	sp.u.condition.deadband = 1000;
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, 1) != 1)
		fail("a banded spring was not sent");
	else
		expect_pkt("banded spring", &out[0], banded);
}

static void
test_forget_and_room(void)
{
	struct t150_mix m;
	struct t150_wire out[T150_MIX_SLOTS];
	struct t150_effect ef = constant(5000, 9000);
	struct t150_mix_effect fx = { &ef, 0, 0 };
	size_t got;

	/* A forgotten wheel is told everything: all four slots. */
	t150_mix_forget(&m);
	got = t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, T150_MIX_SLOTS);
	if (got != T150_MIX_SLOTS)
		fail("a forgotten wheel was not told every slot");
	else if (out[0].buf[0] != 0x11)
		fail("the constant slot of a forgotten wheel was not loaded");

	/* With room for one, one goes and the rest wait for the next pass. */
	t150_mix_forget(&m);
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 0, out, 1) != 1)
		fail("a pass wrote past its room or wrote nothing");
	if (t150_mix_pass(&m, &fx, 1, T150_DI_MAX, 2, out, T150_MIX_SLOTS) !=
	    T150_MIX_SLOTS - 1)
		fail("the slots left over were not sent next");
}

int
main(void)
{
	test_setup();
	test_constant();
	test_constant_zero_stops();
	test_window();
	test_periodic();
	test_ramp_and_envelope();
	test_next();
	test_conditions();
	test_condition_slots();
	test_spring_sides();
	test_forget_and_room();

	if (failures) {
		fprintf(stderr, "mixer_check: %d failure%s\n", failures,
		    failures == 1 ? "" : "s");
		return 1;
	}
	printf("mixer_check: ok\n");
	return 0;
}
