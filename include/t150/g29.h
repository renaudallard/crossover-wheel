/*
 * g29.h - Logitech G29 identity.
 *
 * Shared by the daemon, the proxy and the menu bar app, as g923.h is for
 * the G923. Every value is read from new-lg4ff or the G29's own firmware,
 * RESEARCH.md G15; none has been checked against a wheel.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_G29_H
#define T150_G29_H

#define G29_VID			0x046du
#define G29_PID			0xc24fu	/* native mode, which is driven */
/*
 * Where a G29 with its base switched to PS3 comes up: the old Driving Force
 * id, which other Logitech wheels share in their compatibility modes.
 */
#define G29_PID_COMPAT		0xc294u

/* Lock to lock, in degrees: new-lg4ff's bounds for it, RESEARCH.md G15. */
#define G29_RANGE_MIN		40u
#define G29_RANGE_MAX		900u

/*
 * Whether a wheel at G29_PID_COMPAT is a G29, from its release number, the
 * device descriptor's bcdDevice: the two patterns new-lg4ff tells it by.
 * Any other wheel there is left alone, since the switch is the G29's.
 */
static inline int
g29_release_is_g29(unsigned int release)
{
	return (release & 0xfff8u) == 0x1350u || (release & 0xff00u) == 0x8900u;
}

/*
 * The switch to native mode: two commands on the unnumbered seven byte
 * output report, the first so the wheel comes back in compatibility mode
 * after a USB reset, the second the switch itself. The wheel re-enumerates
 * at G29_PID. new-lg4ff's lg4ff_mode_switch_ext09_g29.
 */
#define G29_SWITCH_LEN		7u
#define G29_SWITCH_COUNT	2u
#define G29_SWITCH_PAYLOAD						\
	{ 0xf8, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00,			\
	  0xf8, 0x09, 0x05, 0x01, 0x01, 0x00, 0x00 }

#endif /* T150_G29_H */
