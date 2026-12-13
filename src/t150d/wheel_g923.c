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
 * Its commands outside the effect path are the classic protocol's, in
 * wheel_classic.c.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stddef.h>
#include <stdint.h>

#include "t150/g923.h"
#include "t150d.h"

_Static_assert(G923_SWITCH_LEN <= T150_PKT_MAX - 1,
    "the switch report must fit the descriptor's boot report");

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
	.boot_report_count = 1,
	.boot_report	= G923_SWITCH_PAYLOAD,
	.boot_ident	= NULL,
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
	.scrub		= t150_classic_scrub,
	.autocenter	= t150_classic_autocenter,
	.input		= NULL,
	.gain		= NULL,
	.range		= t150_classic_range,
	.leds_count	= T150_CLASSIC_LEDS,
	.leds		= t150_classic_leds,
};
