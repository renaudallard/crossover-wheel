/*
 * le.h - little endian words in and out of a byte buffer, for the two files
 * in src/lib that own a wire format.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_LE_H
#define T150_LE_H

#include <stdint.h>

static inline void
put_u16(uint8_t *b, uint16_t v)
{
	b[0] = (uint8_t)(v & 0xff);
	b[1] = (uint8_t)(v >> 8);
}

static inline void
put_u32(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)(v & 0xff);
	b[1] = (uint8_t)((v >> 8) & 0xff);
	b[2] = (uint8_t)((v >> 16) & 0xff);
	b[3] = (uint8_t)((v >> 24) & 0xff);
}

static inline uint16_t
get_u16(const uint8_t *b)
{
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static inline uint32_t
get_u32(const uint8_t *b)
{
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
	    ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

/*
 * Signed values travel as two's complement. Going out is well defined by
 * conversion, but coming back is not until C23, so do it by hand rather than
 * trusting a cast on a value above INT32_MAX.
 */
static inline void
put_i32(uint8_t *b, int32_t v)
{
	put_u32(b, (uint32_t)v);
}

static inline int32_t
get_i32(const uint8_t *b)
{
	uint32_t v = get_u32(b);

	if (v <= (uint32_t)INT32_MAX)
		return (int32_t)v;

	return (int32_t)(v - (uint32_t)INT32_MAX - 1) + INT32_MIN;
}

#endif /* T150_LE_H */
