/*
 * wire.h - one packet as the daemon builds it.
 *
 * On its own so that the session's header and the mixer's can both use it
 * without including each other.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_WIRE_H
#define T150_WIRE_H

#include <stdint.h>

/* Every packet the daemon builds fits in this. */
#define T150_PKT_MAX		16u

/* One packet exactly as it went out, for deciding whether it need go again. */
struct t150_wire {
	uint8_t	len;			/* 0 when nothing has been sent yet */
	uint8_t	buf[T150_PKT_MAX];
};

#endif /* T150_WIRE_H */
