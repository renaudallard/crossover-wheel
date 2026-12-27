/*
 * log.c - the daemon's own lines on standard error.
 *
 * Every line it writes there carries its name first, so a log copied out of
 * a terminal or out of the login item's file says which program wrote it.
 * The name is in one place, T150_DAEMON_NAME.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdarg.h>
#include <stdio.h>

#include "t150d.h"

void
daemon_log(const char *fmt, ...)
{
	va_list ap;

	/*
	 * Two calls, so held as one: the writer thread logs too, and its
	 * line must not land between another's name and its text.
	 */
	flockfile(stderr);
	/*
	 * A line that could not be written, on a full disk say, leaves an
	 * error behind, and with it macOS drops the text of every line after.
	 * So one that warn(3) left is cleared first, and this line's own last.
	 */
	clearerr(stderr);
	(void)fputs(T150_DAEMON_NAME ": ", stderr);
	va_start(ap, fmt);
	(void)vfprintf(stderr, fmt, ap);
	va_end(ap);
	clearerr(stderr);
	funlockfile(stderr);
}
