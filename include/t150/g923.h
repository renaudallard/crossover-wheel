/*
 * g923.h - Logitech G923 PlayStation edition identity.
 *
 * Shared by the daemon and the proxy, as t150.h is for the T150. Every value
 * is read from the Linux drivers RESEARCH.md section G cites. A G923 is
 * reported to work with them, but none was measured on its own.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_G923_H
#define T150_G923_H

#define G923_VID		0x046du
#define G923_PID		0xc266u	/* native mode, which is driven */
#define G923_PID_PS		0xc267u	/* PlayStation mode, as it comes up */

/* Lock to lock, in degrees: new-lg4ff's bounds for it, RESEARCH.md G8. */
#define G923_RANGE_MIN		40u
#define G923_RANGE_MAX		900u

/*
 * The switch from PlayStation mode to native mode: one output report, id
 * 0x30, with this payload. The wheel re-enumerates at G923_PID. RESEARCH.md
 * G2, from new-lg4ff's lg4ff_mode_switch_30_g923.
 */
#define G923_SWITCH_REPORT_ID	0x30u
#define G923_SWITCH_LEN		7u
#define G923_SWITCH_PAYLOAD	{ 0xf8, 0x09, 0x07, 0x01, 0x01, 0x00, 0x00 }

#endif /* T150_G923_H */
