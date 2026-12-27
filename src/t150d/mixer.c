/*
 * mixer.c - the host side mixer for the classic Logitech protocol.
 *
 * See mixer.h for what this is for. The wire layout, from RESEARCH.md G3:
 *
 *   byte 0   which slot and what to do with it: 0x10 shifted left by the
 *            slot number, plus 0x01 to load and play, 0x0c to update one
 *            that plays, or 0x03 to stop
 *   byte 1   the kind: 0x00 constant, 0x0b spring, 0x0c damper
 *   2 .. 6   the parameters, laid out per kind below
 *
 * The G923 has no friction of its own, so friction is sent as a damper, and
 * so is inertia, which no classic wheel has.
 *
 * Every computation is in DirectInput's units until the last step, so what
 * the game asked for can be checked against what goes out without knowing
 * the wire. Integer arithmetic throughout, in 64 bits wherever a product of
 * a level and a time could pass 32.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <string.h>

#include "t150/encode.h"
#include "mixer.h"

#define OP_START	0x01u
#define OP_UPDATE	0x0cu
#define OP_STOP		0x03u
#define OP_LOOP		0x0du	/* fixed loop mode, the first thing sent */

#define KIND_CONSTANT	0x00u
#define KIND_SPRING	0x0bu
#define KIND_DAMPER	0x0cu

/*
 * The constant force byte: 0x80 is the middle, 0x00 and 0xff the two ends.
 * The middle is not sent: the G29's firmware takes 0x7f for no force and
 * 0x80 for the least force there is (RESEARCH.md G14), and Logitech's own
 * driver stops the slot instead of sending it, as this file does.
 */
#define FORCE_ZERO	0x80

/* Spring positions are eleven bits across the whole travel. */
#define POS_MAX		2047

/* Coefficients are four bits, saturations eight. */
#define COEFF_MAX	15
#define CLIP_MAX	255

static int32_t
clamp_di(int64_t v)
{
	if (v > T150_DI_MAX)
		return T150_DI_MAX;
	if (v < -T150_DI_MAX)
		return -T150_DI_MAX;

	return (int32_t)v;
}

static uint8_t
slot_hdr(unsigned int slot, uint8_t op)
{
	return (uint8_t)((0x10u << slot) | op);
}

void
t150_mix_forget(struct t150_mix *m)
{
	memset(m, 0, sizeof(*m));
}

/*
 * Where an effect is in time: how far into its current iteration, and how
 * long one iteration is, 0 for an effect that never ends. Returns 0 outside
 * the window.
 *
 * A duration of 0 never ends, as the session treats it, and so does
 * T150_DURATION_INFINITE. A duration under a millisecond is over before the
 * first pass can see it.
 */
static int
when(const struct t150_mix_effect *fx, uint64_t now_ms, uint64_t *t,
    uint64_t *len)
{
	const struct t150_effect *ef = fx->ef;
	uint64_t delay, el;

	delay = ef->start_delay / 1000;
	if (now_ms < fx->started_ms)
		return 0;
	el = now_ms - fx->started_ms;
	if (el < delay || el >= t150_effect_span_ms(ef, fx->iterations))
		return 0;

	*t = el - delay;
	*len = 0;
	if (ef->duration != 0 && ef->duration != T150_DURATION_INFINITE) {
		/* At least 1, or the effect was over above. */
		*len = ef->duration / 1000;
		*t %= *len;
	}

	return 1;
}

int
t150_mix_running(const struct t150_mix_effect *fx, uint64_t now_ms)
{
	uint64_t t, len;

	return when(fx, now_ms, &t, &len);
}

static int
is_periodic(uint8_t kind)
{
	return kind == T150_EFFECT_SQUARE || kind == T150_EFFECT_SINE ||
	    kind == T150_EFFECT_TRIANGLE || kind == T150_EFFECT_SAWTOOTH_UP ||
	    kind == T150_EFFECT_SAWTOOTH_DOWN;
}

static uint64_t
sooner(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

uint64_t
t150_mix_next(const struct t150_mix_effect *fx, uint64_t now_ms)
{
	const struct t150_effect *ef = fx->ef;
	const struct t150_envelope *env = &ef->envelope;
	uint64_t start, t, len, base, end, attack, fade, from;
	uint64_t next = UINT64_MAX;
	int shaped;

	start = fx->started_ms + ef->start_delay / 1000;
	if (now_ms < start)
		return start;
	if (!when(fx, now_ms, &t, &len))
		return UINT64_MAX;

	/* A periodic with a period moves all the time; without one, never. */
	if (is_periodic(ef->kind) && ef->u.periodic.period > 0)
		return now_ms;
	/* A ramp slides for as long as it has a length to slide over. */
	if (ef->kind == T150_EFFECT_RAMP && len > 0)
		return now_ms;

	/*
	 * What is left whose strength an envelope shapes over time is a
	 * constant, or a ramp that never ends and so holds its start: a
	 * condition carries one only because DirectInput lets a game pass it,
	 * and this file renders none for it, and a periodic with no period is
	 * its offset alone.
	 */
	shaped = env->present && (ef->kind == T150_EFFECT_CONSTANT ||
	    ef->kind == T150_EFFECT_RAMP);
	attack = shaped ? env->attack_time / 1000 : 0;
	fade = shaped && len > 0 ? env->fade_time / 1000 : 0;
	if (attack > 0 && t < attack)
		return now_ms;

	/* An effect that never ends has no fade and no next iteration. */
	if (len == 0)
		return UINT64_MAX;

	base = now_ms - t;
	end = t150_effect_span_ms(ef, fx->iterations);
	if (end != UINT64_MAX)
		end += fx->started_ms;
	if (fade > 0) {
		from = len > fade ? len - fade : 0;
		if (t >= from)
			return now_ms;
		next = sooner(next, base + from);
	}
	if (attack > 0 && base + len < end)
		next = sooner(next, base + len);

	return sooner(next, end);
}

/*
 * Shape a level by the envelope, DirectInput's way: the envelope's levels
 * are absolute strengths, the sign comes from the effect, the attack runs
 * from the attack level up to the effect's own strength, and the fade from
 * that strength to the fade level over the end of the iteration. An effect
 * that never ends has no fade.
 */
static int32_t
envelope(const struct t150_effect *ef, int32_t level, uint64_t t, uint64_t len)
{
	const struct t150_envelope *env = &ef->envelope;
	int64_t amp, from, to;
	uint64_t attack, fade, into;

	/*
	 * Clamped on this path too: nothing upstream stops a client sending a
	 * magnitude past full scale, and every level this file returns is
	 * within DirectInput's range.
	 */
	if (!env->present)
		return clamp_di(level);

	amp = level < 0 ? -(int64_t)level : level;
	attack = env->attack_time / 1000;
	fade = env->fade_time / 1000;

	if (attack > 0 && t < attack) {
		from = env->attack_level < 0 ? -(int64_t)env->attack_level :
		    env->attack_level;
		amp = from + (amp - from) * (int64_t)t / (int64_t)attack;
	} else if (len > 0 && fade > 0 && t + fade > len) {
		to = env->fade_level < 0 ? -(int64_t)env->fade_level :
		    env->fade_level;
		into = t + fade - len;
		if (into > fade)
			into = fade;
		amp = amp + (to - amp) * (int64_t)into / (int64_t)fade;
	}

	return clamp_di(level < 0 ? -amp : amp);
}

/*
 * One cycle of a waveform at angle a, in hundredths of a degree, scaled to
 * amp. The square and the triangle are aligned with the sine, positive for
 * the first half of the cycle. The sawtooths run from one end to the other
 * across the cycle, the way their names say.
 */
static int64_t
wave(uint8_t kind, uint32_t a, int64_t amp)
{
	switch (kind) {
	case T150_EFFECT_SINE:
		return amp * t150_dir_sin(a) / 32767;
	case T150_EFFECT_SQUARE:
		return a < 18000 ? amp : -amp;
	case T150_EFFECT_TRIANGLE:
		if (a < 9000)
			return amp * (int64_t)a / 9000;
		if (a < 27000)
			return amp * (18000 - (int64_t)a) / 9000;
		return amp * ((int64_t)a - 36000) / 9000;
	case T150_EFFECT_SAWTOOTH_UP:
		return -amp + 2 * amp * (int64_t)a / 36000;
	case T150_EFFECT_SAWTOOTH_DOWN:
		return amp - 2 * amp * (int64_t)a / 36000;
	default:
		return 0;
	}
}

/*
 * A constant and a ramp are projected onto the wheel's one axis, as the
 * T150 encoder does with a constant. A periodic is not, which is also what
 * the T150 encoder does: its direction is not on that wheel's wire, and a
 * vibration aimed north would otherwise go silent on one wheel and be felt
 * on the other.
 *
 * Divided by 32767, the direction's own full scale, rather than the 32768
 * the T150 encoder uses: here the level goes on to fill a byte, and the
 * extra part in 32768 left a full force one step short of either end.
 */
static int32_t
project(const struct t150_effect *ef, int32_t level)
{
	return (int32_t)((int64_t)level * t150_dir_sin(ef->direction) / 32767);
}

int32_t
t150_mix_level(const struct t150_mix_effect *fx, uint64_t now_ms)
{
	const struct t150_effect *ef = fx->ef;
	uint64_t t, len, period;
	int64_t span, level;
	uint32_t a;

	if (!when(fx, now_ms, &t, &len))
		return 0;

	switch (ef->kind) {
	case T150_EFFECT_CONSTANT:
		return project(ef, envelope(ef, ef->u.constant.magnitude, t,
		    len));
	case T150_EFFECT_RAMP:
		/* An endless ramp has nowhere to go and holds its start. */
		level = ef->u.ramp.start;
		if (len > 0) {
			span = (int64_t)ef->u.ramp.end - ef->u.ramp.start;
			level += span * (int64_t)t / (int64_t)len;
		}
		return project(ef, envelope(ef, clamp_di(level), t, len));
	case T150_EFFECT_SQUARE:
	case T150_EFFECT_SINE:
	case T150_EFFECT_TRIANGLE:
	case T150_EFFECT_SAWTOOTH_UP:
	case T150_EFFECT_SAWTOOTH_DOWN:
		level = ef->u.periodic.offset;
		period = ef->u.periodic.period;
		/*
		 * A period of 0 has no cycle to be in, so only the offset is
		 * left. Otherwise the angle is the phase plus how far into
		 * its period this moment is, both in hundredths of a degree,
		 * reduced before the multiply so a long run cannot overflow.
		 */
		if (period > 0) {
			a = (uint32_t)((ef->u.periodic.phase +
			    (t % period * 1000 % period) * 36000 / period) %
			    36000);
			level += wave(ef->kind, a, envelope(ef,
			    ef->u.periodic.magnitude, t, len));
		}
		return clamp_di(level);
	default:
		return 0;
	}
}

static int
is_condition(uint8_t kind)
{
	return kind == T150_EFFECT_SPRING || kind == T150_EFFECT_DAMPER ||
	    kind == T150_EFFECT_FRICTION || kind == T150_EFFECT_INERTIA;
}

/* A DirectInput quantity scaled by the device gain. */
static int64_t
gained(int64_t v, uint32_t gain)
{
	return v * gain / T150_DI_MAX;
}

/* A position from -10000 to 10000 onto the eleven bit travel. */
static int
position(int64_t v)
{
	return (int)((clamp_di(v) + T150_DI_MAX) * POS_MAX / (2 * T150_DI_MAX));
}

/*
 * The saturation the slot gets. The wire has one where DirectInput has one
 * per side, so the larger: the smaller would weaken a side the game asked
 * to be strong, and a side whose saturation is 0 would take the other with
 * it.
 */
static uint8_t
clip(const struct t150_condition *c, uint32_t gain)
{
	int64_t s = c->pos_saturation > c->neg_saturation ?
	    c->pos_saturation : c->neg_saturation;

	if (s < 0)
		s = 0;
	s = gained(s, gain);
	if (s > T150_DI_MAX)
		s = T150_DI_MAX;

	return (uint8_t)(s * CLIP_MAX / T150_DI_MAX);
}

/*
 * A coefficient's strength in sixteenths of full scale, 0 to 16. Linear,
 * although the G29's firmware renders the four bit step through an uneven
 * table, because Logitech's own driver maps it linearly too (RESEARCH.md
 * G14).
 */
static int
sixteenths(int32_t coeff, uint32_t gain)
{
	int64_t c = coeff < 0 ? -(int64_t)coeff : coeff;

	c = gained(c, gain);
	if (c > T150_DI_MAX)
		c = T150_DI_MAX;

	return (int)(c * 16 / T150_DI_MAX);
}

/*
 * A spring. Each side has an edge, a slope in four bits and a sign. The
 * slope field cannot say zero: its lowest value is the weakest real spring,
 * one sixteenth, so a side weaker than that is switched off by moving its
 * edge to the end of the travel, where nothing can reach it.
 *
 * The edges are the deadband's, which DirectInput measures from the centre
 * on each side.
 */
static void
spring(uint8_t cmd[T150_MIX_CMD_LEN], const struct t150_condition *c,
    uint32_t gain)
{
	/*
	 * A negative deadband has no meaning and is taken as none, as the
	 * T150 encoder takes it: left alone it would put the low edge above
	 * the high one.
	 */
	int64_t band = c->deadband < 0 ? 0 : c->deadband;
	int lo = position((int64_t)c->center - band);
	int hi = position((int64_t)c->center + band);
	int kn = sixteenths(c->neg_coeff, gain) - 1;
	int kp = sixteenths(c->pos_coeff, gain) - 1;

	if (kn < 0) {
		lo = 0;
		kn = 0;
	}
	if (kp < 0) {
		hi = POS_MAX;
		kp = 0;
	}

	cmd[1] = KIND_SPRING;
	cmd[2] = (uint8_t)(lo >> 3);
	cmd[3] = (uint8_t)(hi >> 3);
	cmd[4] = (uint8_t)((kp << 4) | kn);
	cmd[5] = (uint8_t)(((hi & 7) << 5) | ((c->pos_coeff < 0) << 4) |
	    ((lo & 7) << 1) | (c->neg_coeff < 0));
	cmd[6] = clip(c, gain);
}

/*
 * A damper: a slope and a sign for each side, and no position. Its clip is
 * never 1, which the G29's firmware takes, with 0, as no clip at all and
 * full force, where for a spring it is the least there is (RESEARCH.md
 * G14). A clip of 0 is not sent either: the slot is stopped.
 */
static void
damper(uint8_t cmd[T150_MIX_CMD_LEN], const struct t150_condition *c,
    uint32_t gain)
{
	int kn = sixteenths(c->neg_coeff, gain);
	int kp = sixteenths(c->pos_coeff, gain);

	cmd[1] = KIND_DAMPER;
	cmd[2] = (uint8_t)(kn > COEFF_MAX ? COEFF_MAX : kn);
	cmd[3] = c->neg_coeff < 0;
	cmd[4] = (uint8_t)(kp > COEFF_MAX ? COEFF_MAX : kp);
	cmd[5] = c->pos_coeff < 0;
	cmd[6] = clip(c, gain);
	if (cmd[6] == 1)
		cmd[6] = 2;
}

/*
 * Whether an effect needs one of the three condition slots: a condition that
 * runs and that the wheel would render something for. One with no strength of
 * its own would hold a slot for nothing, and three of them left a spring of
 * full strength with nowhere to go. The device gain is not asked, since a game
 * that takes it to nothing and back would find another three playing.
 */
static int
wants_slot(const struct t150_mix_effect *fx, uint64_t now_ms)
{
	const struct t150_effect *ef = fx->ef;
	const struct t150_condition *c;

	if (ef == NULL || !is_condition(ef->kind) ||
	    !t150_mix_running(fx, now_ms))
		return 0;
	c = &ef->u.condition;

	return clip(c, T150_DI_MAX) != 0 &&
	    (sixteenths(c->neg_coeff, T150_DI_MAX) != 0 ||
	    sixteenths(c->pos_coeff, T150_DI_MAX) != 0);
}

/* The constant force byte for a level in DirectInput units. */
static uint8_t
force_byte(int32_t level)
{
	int64_t b = FORCE_ZERO + (int64_t)level * 128 / T150_DI_MAX;

	if (b < 0)
		return 0;
	if (b > 255)
		return 255;

	return (uint8_t)b;
}

/*
 * Whether desired, a command with its header's operation not yet chosen,
 * needs sending to slot i, and with which operation. A slot that plays is
 * loaded with a start the first time and updated after that. A stopped slot
 * is stopped once.
 *
 * A condition slot is only ever loaded once it is known to be stopped, which
 * is the order new-lg4ff keeps: one that may be playing something else, of
 * another kind or after the mixer has forgotten the wheel, is stopped by
 * this pass and loaded by the next. Nothing says the wheel takes a new kind
 * over one it is rendering. The constant slot never changes kind, and is
 * loaded straight away as new-lg4ff loads it.
 */
static int
needs(const struct t150_mix *m, unsigned int i,
    uint8_t desired[T150_MIX_CMD_LEN], int play, int *later)
{
	const uint8_t *was = m->sent[i];
	int was_playing = m->known[i] && (was[0] & 0x0fu) != OP_STOP;

	if (play && i != T150_MIX_CONSTANT &&
	    (!m->known[i] || (was_playing && was[1] != desired[1]))) {
		memset(desired, 0, T150_MIX_CMD_LEN);
		play = 0;
		*later = 1;
	}

	if (!play) {
		desired[0] = slot_hdr(i, OP_STOP);
		return !m->known[i] || memcmp(was, desired,
		    T150_MIX_CMD_LEN) != 0;
	}

	if (!was_playing) {
		desired[0] = slot_hdr(i, OP_START);
		return 1;
	}

	desired[0] = slot_hdr(i, OP_UPDATE);
	return memcmp(was + 1, desired + 1, T150_MIX_CMD_LEN - 1) != 0;
}

size_t
t150_mix_setup(struct t150_mix *m, struct t150_wire *out, size_t max)
{
	unsigned int i;

	if (max < T150_MIX_SETUP_LEN)
		return 0;

	memset(out, 0, sizeof(*out) * T150_MIX_SETUP_LEN);
	out[0].len = T150_MIX_CMD_LEN;
	out[0].buf[0] = OP_LOOP;

	for (i = 0; i < T150_MIX_SLOTS; i++) {
		uint8_t *cmd = out[1 + i].buf;

		out[1 + i].len = T150_MIX_CMD_LEN;
		cmd[0] = slot_hdr(i, OP_STOP);
		memcpy(m->sent[i], cmd, T150_MIX_CMD_LEN);
		m->known[i] = 1;
	}

	return T150_MIX_SETUP_LEN;
}

size_t
t150_mix_pass(struct t150_mix *m, const struct t150_mix_effect *fx, size_t n,
    uint32_t device_gain, uint64_t now_ms, struct t150_wire *out, size_t max)
{
	uint8_t want[T150_MIX_SLOTS][T150_MIX_CMD_LEN];
	int play[T150_MIX_SLOTS], freed[T150_MIX_SLOTS], later = 0;
	size_t src[T150_MIX_SLOTS];
	int64_t sum = 0;
	unsigned int i;
	size_t k, w = 0;

	if (device_gain > T150_DI_MAX)
		device_gain = T150_DI_MAX;

	memset(want, 0, sizeof(want));
	memset(play, 0, sizeof(play));
	memset(freed, 0, sizeof(freed));
	for (i = 0; i < T150_MIX_SLOTS; i++)
		src[i] = n;

	for (k = 0; k < n; k++) {
		const struct t150_effect *ef = fx[k].ef;

		if (ef == NULL || !t150_mix_running(&fx[k], now_ms))
			continue;
		if (!is_condition(ef->kind))
			sum += t150_mix_level(&fx[k], now_ms);
	}

	/*
	 * A condition slot whose effect no longer needs it is let go, and
	 * stays empty for this pass so its stop goes out before anything else
	 * is loaded into it.
	 */
	for (i = T150_MIX_CONSTANT + 1; i < T150_MIX_SLOTS; i++) {
		if (m->owner[i] == 0)
			continue;
		for (k = 0; k < n; k++) {
			if (wants_slot(&fx[k], now_ms) &&
			    fx[k].ef->slot + 1u == m->owner[i])
				break;
		}
		if (k < n) {
			src[i] = k;
		} else {
			m->owner[i] = 0;
			freed[i] = 1;
		}
	}

	/*
	 * A condition that needs a slot and has none takes the first one free.
	 * With all three taken it has nowhere to go, which is the wheel's limit
	 * and not this file's.
	 */
	for (k = 0; k < n; k++) {
		const struct t150_effect *ef = fx[k].ef;
		unsigned int held = 0;

		if (!wants_slot(&fx[k], now_ms))
			continue;
		for (i = T150_MIX_CONSTANT + 1; i < T150_MIX_SLOTS; i++)
			held |= m->owner[i] == ef->slot + 1u;
		if (held)
			continue;
		for (i = T150_MIX_CONSTANT + 1; i < T150_MIX_SLOTS; i++) {
			if (m->owner[i] == 0 && !freed[i]) {
				m->owner[i] = (uint16_t)(ef->slot + 1u);
				src[i] = k;
				break;
			}
		}
		if (i < T150_MIX_SLOTS)
			continue;
		/* None free now, but one this pass freed will be next time. */
		for (i = T150_MIX_CONSTANT + 1; i < T150_MIX_SLOTS; i++)
			later |= freed[i];
	}

	for (i = T150_MIX_CONSTANT + 1; i < T150_MIX_SLOTS; i++) {
		const struct t150_effect *ef;

		if (src[i] == n)
			continue;
		ef = fx[src[i]].ef;
		if (ef->kind == T150_EFFECT_SPRING)
			spring(want[i], &ef->u.condition, device_gain);
		else
			damper(want[i], &ef->u.condition, device_gain);
		/* One the device gain leaves nothing of is stopped. */
		play[i] = want[i][6] != 0;
	}

	/*
	 * The constant slot plays while the sum is a force, and is stopped
	 * while it rounds to the middle byte, which is no force here and the
	 * least force there is on the G29.
	 */
	want[T150_MIX_CONSTANT][1] = KIND_CONSTANT;
	want[T150_MIX_CONSTANT][2] = force_byte(clamp_di(gained(clamp_di(sum),
	    device_gain)));
	play[T150_MIX_CONSTANT] = want[T150_MIX_CONSTANT][2] != FORCE_ZERO;

	for (i = 0; i < T150_MIX_SLOTS; i++) {
		if (!play[i])
			memset(want[i], 0, sizeof(want[i]));
		if (!needs(m, i, want[i], play[i], &later))
			continue;
		if (w >= max) {
			later = 1;
			break;
		}
		out[w].len = T150_MIX_CMD_LEN;
		memset(out[w].buf, 0, sizeof(out[w].buf));
		memcpy(out[w].buf, want[i], T150_MIX_CMD_LEN);
		memcpy(m->sent[i], want[i], T150_MIX_CMD_LEN);
		m->known[i] = 1;
		w++;
	}
	m->pending = (uint8_t)later;

	return w;
}
