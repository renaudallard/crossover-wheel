/*
 * effect.h - the normalized effect model shared by the proxy DLL and the
 * daemon.
 *
 * The proxy DLL sits above Wine's DirectInput and intercepts DIEFFECT
 * structures, so this model deliberately keeps DirectInput's units and
 * conventions rather than the USB PID ones:
 *
 *   magnitudes and levels   -10000 .. 10000
 *   saturations             0 .. 10000
 *   coefficients            -10000 .. 10000
 *   times and periods       microseconds, T150_DURATION_INFINITE for endless
 *   directions              hundredths of a degree, 0 .. 35999, 0 = from north
 *
 * All conversion to wheel bytes happens in the daemon's encoder, so the DLL
 * carries no wheel knowledge and the encoder stays unit-testable on Linux.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_EFFECT_H
#define T150_EFFECT_H

#include <stdint.h>

#define T150_DURATION_INFINITE	UINT32_MAX

/*
 * The iteration count of an effect that repeats until it is stopped, which is
 * what DirectInput's INFINITE asks Start for. A finite count is one less at
 * most, and 0 plays once.
 */
#define T150_ITERATIONS_INFINITE	255u

/*
 * Full scale for the DirectInput units above. Magnitudes and coefficients
 * run from -T150_DI_MAX to +T150_DI_MAX, saturations and gains from 0 to it.
 * Directions are 0 to T150_DI_DIR_MAX exclusive.
 */
#define T150_DI_MAX		10000
#define T150_DI_DIR_MAX		36000

/*
 * Effect slots. The wheel addresses effects by slot; the DLL allocates them
 * and is responsible for keeping the mapping stable for the life of an
 * IDirectInputEffect.
 */
#define T150_SLOT_MAX		16u

enum t150_effect_kind {
	T150_EFFECT_NONE = 0,
	T150_EFFECT_CONSTANT,
	T150_EFFECT_RAMP,
	T150_EFFECT_SQUARE,
	T150_EFFECT_SINE,
	T150_EFFECT_TRIANGLE,
	T150_EFFECT_SAWTOOTH_UP,
	T150_EFFECT_SAWTOOTH_DOWN,
	T150_EFFECT_SPRING,
	T150_EFFECT_DAMPER,
	T150_EFFECT_FRICTION,
	T150_EFFECT_INERTIA
};

/*
 * Which of the above the T150 renders in hardware.
 *
 * Constant, square, triangle, sine, both sawtooths, spring and damper are
 * native, all eight named by Thrustmaster's own Windows driver. Square and
 * triangle were downgraded here for a long time because the Linux driver
 * supports neither and no type code was known for them; the vendor's
 * descriptor and type table gave both, 0x4020 and 0x4021. RESEARCH.md A40.
 * Ramp, friction and inertia are not in the wire protocol at all.
 *
 * Refusing the rest is wrong, because a game that gets DIERR_UNSUPPORTED
 * from CreateEffect may disable force feedback outright. The daemon
 * downgrades instead, and says so in its log: friction and inertia to
 * damper, ramp to a time-sliced constant.
 */
#define T150_SUPPORTS_NATIVE(k)						\
	((k) == T150_EFFECT_CONSTANT || (k) == T150_EFFECT_SINE ||	\
	 (k) == T150_EFFECT_SQUARE || (k) == T150_EFFECT_TRIANGLE ||	\
	 (k) == T150_EFFECT_SAWTOOTH_UP ||				\
	 (k) == T150_EFFECT_SAWTOOTH_DOWN ||				\
	 (k) == T150_EFFECT_SPRING || (k) == T150_EFFECT_DAMPER)

struct t150_envelope {
	uint32_t	attack_time;	/* microseconds */
	int32_t		attack_level;
	uint32_t	fade_time;	/* microseconds */
	int32_t		fade_level;
	uint8_t		present;	/* 0 when the game supplied no envelope */
};

struct t150_constant {
	int32_t		magnitude;
};

struct t150_ramp {
	int32_t		start;
	int32_t		end;
};

struct t150_periodic {
	int32_t		magnitude;
	int32_t		offset;
	uint32_t	phase;		/* hundredths of a degree, 0 .. 35999 */
	uint32_t	period;		/* microseconds */
};

struct t150_condition {
	int32_t		center;
	int32_t		pos_coeff;
	int32_t		neg_coeff;
	int32_t		pos_saturation;
	int32_t		neg_saturation;
	int32_t		deadband;
};

struct t150_effect {
	uint8_t			kind;		/* enum t150_effect_kind */
	uint8_t			slot;		/* 0 .. T150_SLOT_MAX - 1 */
	uint32_t		duration;	/* microseconds */
	uint32_t		start_delay;	/* microseconds */
	uint32_t		gain;		/* 0 .. 10000, per effect */
	uint32_t		direction;	/* hundredths of a degree */
	struct t150_envelope	envelope;
	union {
		struct t150_constant	constant;
		struct t150_ramp	ramp;
		struct t150_periodic	periodic;
		struct t150_condition	condition;
	} u;
};

/*
 * How many milliseconds after its start an effect is over: its start delay
 * and then every pass of its duration. UINT64_MAX for one that never ends by
 * itself, which a duration of 0 is as well. In one place because the daemon,
 * its mixer and the proxy each have to agree on it.
 */
static inline uint64_t
t150_effect_span_ms(const struct t150_effect *ef, uint8_t iterations)
{
	uint64_t passes = iterations > 0 ? iterations : 1;

	if (ef->duration == 0 || ef->duration == T150_DURATION_INFINITE)
		return UINT64_MAX;
	/* Passes of no length are over at once, however many there are. */
	if (iterations == T150_ITERATIONS_INFINITE && ef->duration >= 1000)
		return UINT64_MAX;

	return ef->start_delay / 1000 + passes * (ef->duration / 1000);
}

#endif /* T150_EFFECT_H */
