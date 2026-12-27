/*
 * t150boot - take the wheel out of boot mode.
 *
 * Every T-series wheel enumerates at the shared boot product id 044f:b65d and
 * only reveals its own identity, and its own protocol, after a pair of vendor
 * control transfers on endpoint 0. Nothing else in this project works until
 * that has happened, and sleep, wake and a replug all put the wheel back, so
 * this is meant to run on every plug-in rather than once.
 *
 * It needs no privilege. Both transfers were measured succeeding as an
 * ordinary user with the device unopened, which is RESEARCH.md A6, so this
 * can be a LaunchAgent that fires on the wheel appearing and never asks for a
 * password.
 *
 * It never claims a USB interface. An endpoint 0 device request does not need
 * one, claiming the interface macOS's HID driver already owns would be
 * refused, and libusb_claim_interface is currently reported to panic macOS
 * 26.3 on Apple silicon.
 *
 * What it does NOT do is send the five initialisation packets the Linux
 * driver sends on the interrupt OUT pipe first. Those need the device
 * captured, which needs root, and probe_intr -I is the tool for it. Whether
 * they matter is unsettled: they were adopted here to explain a wheel that
 * came back "blocked", and that turned out to be the autocenter holding at
 * full strength rather than anything the switch did or did not do. See
 * RESEARCH.md A13 and A15.
 *
 * The two transfers themselves live in src/mac/bootswitch.c, because the
 * daemon needs them too: a wheel replugged mid game comes back at the boot id
 * and the daemon opens only the firmware one. What stays here is the policy,
 * which is all this tool really is.
 *
 * macOS only.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */


#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "t150/t150.h"

#include "mac/bootswitch.h"

/*
 * The wheel takes a moment to drop off the bus and come back. As long as the
 * daemon gives it: BOOT_WAIT_MS in hid_darwin.c.
 */
#define SETTLE_TRIES	200
#define SETTLE_STEP_MS	50

static void
nap_ms(long ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000L;
	(void)nanosleep(&ts, NULL);
}

static void
usage(void)
{
	fprintf(stderr,
	    "usage: t150boot [-nq] [-v vid] [-p pid] [-V value]\n"
	    "\n"
	    "  -v vid       vendor id (default 0x%04x)\n"
	    "  -p pid       boot product id (default 0x%04x)\n"
	    "  -V value     switch value (default 0x%04x, the T150 row)\n"
	    "  -n           query the model and stop, switching nothing\n"
	    "  -q           say nothing unless something goes wrong\n"
	    "\n"
	    "  Needs no privilege. Exits 0 if the wheel was switched or was\n"
	    "  already out of boot mode, so it is safe to run on every\n"
	    "  plug-in.\n",
	    T150_VID, T150_PID_BOOT, T150_SWITCH_VALUE);
	exit(2);
}

int
main(int argc, char *argv[])
{
	IOUSBDeviceInterface500 **dev;
	io_service_t svc;
	uint8_t buf[T150_RQ_MODEL_LEN];
	unsigned long parsed;
	long vid = T150_VID, pid = T150_PID_BOOT;
	UInt32 done = 0;
	IOReturn r;
	unsigned int value = T150_SWITCH_VALUE;
	int ch, i, query_only = 0, quiet = 0, value_given = 0, rc = 1;

	while ((ch = getopt(argc, argv, "nqv:p:V:")) != -1) {
		switch (ch) {
		case 'n':
			query_only = 1;
			break;
		case 'q':
			quiet = 1;
			break;
		case 'v':
			if (probe_parse_uint(optarg, 0xffff, &parsed) != 0)
				usage();
			vid = (long)parsed;
			break;
		case 'p':
			if (probe_parse_uint(optarg, 0xffff, &parsed) != 0)
				usage();
			pid = (long)parsed;
			break;
		case 'V':
			if (probe_parse_uint(optarg, 0xffff, &parsed) != 0)
				usage();
			value = (unsigned int)parsed;
			value_given = 1;
			break;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();

	if ((svc = t150_usb_find(vid, pid)) == IO_OBJECT_NULL) {
		/*
		 * Nothing at the boot id is the normal outcome once the wheel
		 * has been switched, so a LaunchAgent that fires on every
		 * plug-in must not treat it as a failure.
		 */
		if (!quiet)
			printf("no wheel at %04lx:%04lx, nothing to switch\n",
			    vid, pid);
		return 0;
	}

	dev = t150_usb_open(svc);
	IOObjectRelease(svc);
	if (dev == NULL)
		errx(1, "cannot get a device interface for %04lx:%04lx",
		    vid, pid);

	/*
	 * Deliberately without opening the device. The request is a device
	 * request on endpoint 0 and was measured working this way, and
	 * opening would fail anyway while macOS's HID driver holds it.
	 */
	r = t150_usb_model(dev, buf, sizeof(buf), &done);
	if (r != kIOReturnSuccess) {
		warnx("the model query failed: %s", probe_ioreturn_str(r));
		goto out;
	}
	if (done <= T150_RQ_MODEL_OFF_MODEL) {
		warnx("the model query returned only %u byte(s)",
		    (unsigned int)done);
		goto out;
	}

	if (!quiet)
		printf("attachment 0x%02x, model 0x%02x%s\n",
		    buf[T150_RQ_MODEL_OFF_ATTACH], buf[T150_RQ_MODEL_OFF_MODEL],
		    buf[T150_RQ_MODEL_OFF_MODEL] == T150_MODEL ? "  T150" :
		    "  not a T150");

	if (query_only) {
		rc = 0;
		goto out;
	}

	/*
	 * Refuse rather than send one wheel's switch value to another. The
	 * default is the T150 row of the kernel driver's table and means
	 * nothing to a T300RS or a TMX, and this used to warn and go ahead
	 * anyway, which -q then hid. Naming the model is enough for someone
	 * to look up their own value and pass it with -V, which is also how
	 * they say they meant it.
	 */
	if (buf[T150_RQ_MODEL_OFF_MODEL] != T150_MODEL && !value_given) {
		warnx("this is model 0x%02x, not the T150's 0x%02x. Its switch "
		    "value is in hid-tminit's model table; pass it with -V",
		    buf[T150_RQ_MODEL_OFF_MODEL], T150_MODEL);
		goto out;
	}

	r = t150_usb_switch(dev, (uint16_t)value);

	/*
	 * The transfer's own result decides nothing, either way. The wheel
	 * leaves the bus before it completes, so a success and half a dozen
	 * different failures all mean the same thing: ask the wheel. Only
	 * whether it reappears at its firmware id settles it, and that is what
	 * makes this tool's exit status worth anything to a LaunchAgent.
	 *
	 * left_the_bus() therefore only decides whether to mention the code
	 * when the wheel does not come back, rather than gating the check.
	 */
	if (buf[T150_RQ_MODEL_OFF_MODEL] != T150_MODEL) {
		/* Reachable only via -V, and nobody here knows its firmware id. */
		if (r == kIOReturnSuccess || t150_usb_left_the_bus(r)) {
			if (!quiet)
				printf("switch sent. Whether it worked is not "
				    "checkable for a model this tool does not "
				    "know\n");
			rc = 0;
		} else {
			warnx("the mode switch failed: %s",
			    probe_ioreturn_str(r));
		}
		goto out;
	}

	for (i = 0; i < SETTLE_TRIES; i++) {
		io_service_t back;

		nap_ms(SETTLE_STEP_MS);
		if ((back = t150_usb_find(vid, T150_PID_FIRMWARE)) == IO_OBJECT_NULL)
			continue;
		IOObjectRelease(back);
		if (!quiet)
			printf("switched, the wheel is at 0x%04x\n",
			    T150_PID_FIRMWARE);
		rc = 0;
		goto out;
	}

	if (r == kIOReturnSuccess || t150_usb_left_the_bus(r))
		warnx("the switch was accepted but the wheel never came back "
		    "at 0x%04x. Replug it", T150_PID_FIRMWARE);
	else
		warnx("the mode switch failed with %s and the wheel did not "
		    "come back at 0x%04x", probe_ioreturn_str(r),
		    T150_PID_FIRMWARE);

out:
	(*dev)->Release(dev);

	return rc;
}
