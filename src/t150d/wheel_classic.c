/*
 * wheel_classic.c - the commands outside the effect path for a Logitech
 * wheel that speaks the classic protocol, as the G923's PlayStation edition
 * and the G29 do: the scrub, the centring spring, the range and the rev
 * lights, which new-lg4ff sends both the same way (RESEARCH.md G7, G8, G15,
 * G16).
 *
 * The packets are the classic Logitech commands RESEARCH.md G8 reads out of
 * new-lg4ff. The code is this project's own, and so are the scales: how a
 * DirectInput strength becomes the spring's two bytes is a choice made here,
 * not taken from that driver, which is GPL.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "t150/effect.h"
#include "t150d.h"

#define CMD_LEN			T150_MIX_CMD_LEN

/* The centring spring: set it, turn it on, or turn it off. */
#define OP_SPRING_SET		0xfeu
#define OP_SPRING_SET_KIND	0x0du
#define OP_SPRING_ON		0x14u
#define OP_SPRING_OFF		0xf5u
#define SPRING_COEFF_MAX	7u	/* the most new-lg4ff ever sends */
#define SPRING_CLIP_MAX		255u

/* The extended command that sets the rotation range. */
#define OP_EXT			T150_CLASSIC_EXT
#define OP_EXT_RANGE		0x81u
#define OP_EXT_LEDS		T150_CLASSIC_EXT_LEDS

static size_t
cmd(struct t150_wire *w, const uint8_t b[CMD_LEN])
{
	memset(w, 0, sizeof(*w));
	memcpy(w->buf, b, CMD_LEN);
	w->len = CMD_LEN;

	return 1;
}

/* The mixer's own setup: every slot quiet, and the mixer told so. */
size_t
t150_classic_scrub(struct t150_wire *out, size_t max)
{
	struct t150_mix m;

	return t150_mix_setup(&m, out, max);
}

/*
 * Off is its own command. On is the spring's slope and saturation, then the
 * command that turns it on. The slope runs 0 to 7 and the saturation 0 to
 * 255, both in proportion to the strength asked for.
 */
size_t
t150_classic_autocenter(struct t150_wire *out, size_t max, uint32_t force)
{
	uint8_t b[CMD_LEN];
	uint32_t k, c;

	if (force > T150_DI_MAX)
		force = T150_DI_MAX;

	if (force == 0) {
		if (max < 1)
			return 0;
		memset(b, 0, sizeof(b));
		b[0] = OP_SPRING_OFF;
		return cmd(&out[0], b);
	}

	if (max < 2)
		return 0;
	k = (force * SPRING_COEFF_MAX + T150_DI_MAX / 2) / T150_DI_MAX;
	c = (force * SPRING_CLIP_MAX + T150_DI_MAX / 2) / T150_DI_MAX;

	memset(b, 0, sizeof(b));
	b[0] = OP_SPRING_SET;
	b[1] = OP_SPRING_SET_KIND;
	b[2] = (uint8_t)k;
	b[3] = (uint8_t)k;
	b[4] = (uint8_t)c;
	(void)cmd(&out[0], b);

	memset(b, 0, sizeof(b));
	b[0] = OP_SPRING_ON;
	(void)cmd(&out[1], b);

	return 2;
}

/* Degrees lock to lock, little endian. */
size_t
t150_classic_range(struct t150_wire *out, size_t max, unsigned int degrees)
{
	uint8_t b[CMD_LEN];

	if (max < 1)
		return 0;

	memset(b, 0, sizeof(b));
	b[0] = OP_EXT;
	b[1] = OP_EXT_RANGE;
	b[2] = (uint8_t)(degrees & 0xff);
	b[3] = (uint8_t)(degrees >> 8);

	return cmd(&out[0], b);
}

/*
 * The rev lights, one bit each in the third byte, the first light in bit 0
 * and the strip filling upwards from it.
 */
size_t
t150_classic_leds(struct t150_wire *out, size_t max, unsigned int lit)
{
	uint8_t b[CMD_LEN];

	if (max < 1 || lit > T150_CLASSIC_LEDS)
		return 0;

	memset(b, 0, sizeof(b));
	b[0] = OP_EXT;
	b[1] = OP_EXT_LEDS;
	b[2] = (uint8_t)((1u << lit) - 1u);

	return cmd(&out[0], b);
}
