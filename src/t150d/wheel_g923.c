/*
 * wheel_g923.c - the Logitech G923, PlayStation edition, as the daemon sees
 * it outside the effect path.
 *
 * The macOS backend picks this when a wheel at 046d:c266 is on the bus and
 * no T150 is, at either of its ids, switching one it finds at 046d:c267 out
 * of PlayStation mode first, and tests/daemon_check.c drives the session
 * through it, but no G923 has been near it. What is still unknown is in
 * RESEARCH.md G6, whether macOS takes the switch's numbered report the way
 * hidapi frames it first among it.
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
#include "t150/g923.h"
#include "t150d.h"

_Static_assert(G923_SWITCH_LEN <= T150_PKT_MAX - 1,
    "the switch report must fit the descriptor's boot report");

#define G923_RANGE_MIN		40u
#define G923_RANGE_MAX		900u

#define CMD_LEN			T150_MIX_CMD_LEN

/* The centring spring: set it, turn it on, or turn it off. */
#define OP_SPRING_SET		0xfeu
#define OP_SPRING_SET_KIND	0x0du
#define OP_SPRING_ON		0x14u
#define OP_SPRING_OFF		0xf5u
#define SPRING_COEFF_MAX	7u	/* the most new-lg4ff ever sends */
#define SPRING_CLIP_MAX		255u

/* The extended command that sets the rotation range. */
#define OP_EXT			0xf8u
#define OP_EXT_RANGE		0x81u

static size_t
cmd(struct t150_wire *w, const uint8_t b[CMD_LEN])
{
	memset(w, 0, sizeof(*w));
	memcpy(w->buf, b, CMD_LEN);
	w->len = CMD_LEN;

	return 1;
}

/* The mixer's own setup: every slot quiet, and the mixer told so. */
static size_t
g923_scrub(struct t150_wire *out, size_t max)
{
	struct t150_mix m;

	return t150_mix_setup(&m, out, max);
}

/*
 * Off is its own command. On is the spring's slope and saturation, then the
 * command that turns it on. The slope runs 0 to 7 and the saturation 0 to
 * 255, both in proportion to the strength asked for.
 */
static size_t
g923_autocenter(struct t150_wire *out, size_t max, uint32_t force)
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
static size_t
g923_range(struct t150_wire *out, size_t max, unsigned int degrees)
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
 * No input to open, and no gain on the wire: the host mixer scales every
 * force itself. The effect kinds it takes, and what friction and inertia
 * become, are the T150's table: both wheels render a damper for them, and
 * the session keeps a ramp as a constant on either, which the mixer turns
 * back into the slide.
 */
const struct t150_wheel t150_wheel_g923 = {
	.vid		= G923_VID,
	.pid		= G923_PID,
	.boot_pid	= G923_PID_PS,
	.boot_switch	= 0,
	.boot_report_id	= G923_SWITCH_REPORT_ID,
	.boot_report_len = G923_SWITCH_LEN,
	.boot_report	= G923_SWITCH_PAYLOAD,
	/*
	 * Unnumbered and sixteen bytes long: the joystick interface at
	 * 046d:c266 declares one output report, with no report id, of
	 * sixteen bytes on vendor page 0xff01, in two dumps from real wheels
	 * that agree byte for byte (RESEARCH.md G11). The seven byte commands
	 * go out padded with zeros, as the Linux HID layer sends them.
	 */
	.out_report_id	= 0,
	.out_report_len	= 16,
	.range_min	= G923_RANGE_MIN,
	.range_max	= G923_RANGE_MAX,
	.host_mixer	= 1,
	.scrub		= g923_scrub,
	.autocenter	= g923_autocenter,
	.input		= NULL,
	.gain		= NULL,
	.range		= g923_range,
};
