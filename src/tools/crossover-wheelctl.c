/*
 * crossover-wheelctl - set the wheel's rotation range, gain and autocenter,
 * and light a Logitech wheel's rev lights.
 *
 * A T150 by default, or a Logitech G923 or G29 in native mode when no T150
 * is there, looked for in the daemon's own order. Those two speak the
 * classic Logitech protocol and are set through the daemon's own
 * descriptors for them, so the packets are the ones the daemon sends.
 *
 * Everything here goes through IOHIDDeviceSetReport on a device opened
 * without seizing it, so it needs no root, no entitlement and no device
 * capture, and a game running in a bottle keeps reading the wheel while this
 * runs. That is not an assumption: RESEARCH.md A19 is the measurement.
 *
 * The wheel keeps these settings itself, so this is fire and forget. There is
 * no daemon involved and nothing to leave running.
 *
 * It deliberately does not open the wheel's input. Settings are honoured with
 * it closed, only force feedback needs it, and opening one here would change
 * how the wheel behaves after the tool exits.
 *
 * macOS only.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDManager.h>

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common.h"
#include "t150/encode.h"
#include "t150/g29.h"
#include "t150/g923.h"
#include "t150/t150.h"
#include "t150d.h"

#define MAX_PKT		4
#define PKT_LEN		T150_PKT_MAX

struct job {
	uint8_t	bytes[MAX_PKT][PKT_LEN];
	size_t	len[MAX_PKT];
	size_t	n;
};

/*
 * The wheels it sets, in the order it looks for them when told no id. A
 * classic wheel is set through its descriptor; the T150 through the
 * encoders, as it always was.
 */
struct target {
	long				 vid, pid;
	const char			*name;
	const struct t150_wheel		*classic;
};

static const struct target targets[] = {
	{ T150_VID, T150_PID_FIRMWARE, "T150", NULL },
	{ G923_VID, G923_PID, "G923", &t150_wheel_g923 },
	{ G29_VID, G29_PID, "G29", &t150_wheel_g29 },
};
#define NTARGETS	(sizeof(targets) / sizeof(targets[0]))

static void
usage(void)
{
	fprintf(stderr,
	    "usage: crossover-wheelctl [-v vid] [-p pid] command\n"
	    "\n"
	    "  -v vid       vendor id\n"
	    "  -p pid       product id. Without either, the first found of a\n"
	    "               T150 at %04x:%04x, a G923 at %04x:%04x and a G29\n"
	    "               at %04x:%04x. With only one, the other is the\n"
	    "               T150's\n"
	    "\n"
	    "commands:\n"
	    "  range DEGREES      lock to lock, %u to %u on a T150, %u to %u\n"
	    "                     on a G923 or a G29\n"
	    "  gain N             overall force, 0 to %u, on a T150 only\n"
	    "  autocenter N       centring spring, 0 to %u, 0 releases it\n"
	    "  leds N             light the first N of a G923's or a G29's\n"
	    "                     %u rev lights, 0 for none\n"
	    "  status             what the wheel says it is\n"
	    "\n"
	    "  Needs no privilege and does not take the wheel from a running\n"
	    "  game. The wheel keeps these settings until it is unplugged.\n",
	    T150_VID, T150_PID_FIRMWARE, G923_VID, G923_PID, G29_VID, G29_PID,
	    T150_RANGE_MIN, T150_RANGE_MAX, t150_wheel_g923.range_min,
	    t150_wheel_g923.range_max, T150_DI_MAX, T150_DI_MAX,
	    t150_wheel_g923.leds_count);
	exit(2);
}

/*
 * Append whatever the encoder produced, refusing a packet it would not make.
 * The encoder fills the caller's own buffer and this copies it in, so the
 * bounds check happens before anything is written to the job: handing the
 * encoder j->bytes[j->n] directly would have it write the slot first and be
 * told the job was full afterwards.
 */
static int
add(struct job *j, const uint8_t *src, size_t n)
{
	if (n == 0 || n > PKT_LEN || j->n >= MAX_PKT)
		return -1;
	memcpy(j->bytes[j->n], src, n);
	j->len[j->n] = n;
	j->n++;

	return 0;
}

/*
 * A classic wheel's packets, from its descriptor: the commands the daemon
 * sends it, padded to its whole output report as the daemon pads them.
 * Returns -1 for a value the wheel does not take, or for gain, which such a
 * wheel takes none of on the wire: the daemon scales every force itself.
 * The rev lights are what a running game's revs set through the daemon, so
 * this is for seeing that they light at all.
 */
static int
build_classic(struct job *j, const struct t150_wheel *w, const char *cmd,
    unsigned long v)
{
	struct t150_wire out[MAX_PKT];
	size_t i, n;

	memset(out, 0, sizeof(out));
	if (strcmp(cmd, "range") == 0) {
		if (v < w->range_min || v > w->range_max)
			return -1;
		n = w->range(out, MAX_PKT, (unsigned int)v);
	} else if (strcmp(cmd, "autocenter") == 0) {
		if (v > T150_DI_MAX)
			return -1;
		n = w->autocenter(out, MAX_PKT, (uint32_t)v);
	} else if (strcmp(cmd, "leds") == 0) {
		if (w->leds == NULL || v > w->leds_count)
			return -1;
		n = w->leds(out, MAX_PKT, (unsigned int)v);
	} else {
		return -1;
	}
	if (n == 0)
		return -1;

	for (i = 0; i < n; i++) {
		if (out[i].len < w->out_report_len)
			out[i].len = w->out_report_len;
		if (add(j, out[i].buf, out[i].len) != 0)
			return -1;
	}

	return 0;
}

static int
build(struct job *j, int argc, char *argv[])
{
	uint8_t tmp[PKT_LEN];
	unsigned long v;

	if (argc < 1)
		return -1;

	if (strcmp(argv[0], "status") == 0)
		return argc == 1 ? 0 : -1;

	if (argc != 2)
		return -1;

	if (strcmp(argv[0], "range") == 0) {
		if (probe_parse_uint(argv[1], T150_RANGE_MAX, &v) != 0 ||
		    v < T150_RANGE_MIN)
			return -1;
		return add(j, tmp, t150_enc_range(tmp, sizeof(tmp),
		    (unsigned int)v));
	}

	if (strcmp(argv[0], "gain") == 0) {
		if (probe_parse_uint(argv[1], T150_DI_MAX, &v) != 0)
			return -1;
		return add(j, tmp, t150_enc_gain(tmp, sizeof(tmp),
		    (uint32_t)v));
	}

	if (strcmp(argv[0], "autocenter") == 0) {
		if (probe_parse_uint(argv[1], T150_DI_MAX, &v) != 0)
			return -1;
		/*
		 * The force, then the flag. Zero force is what releases the
		 * wheel: the flag only decides whether the autocenter
		 * survives an application opening the input, and the effect
		 * is active whenever none has. Sending only the flag is the
		 * mistake that cost this project six sessions.
		 */
		if (add(j, tmp, t150_enc_autocenter_force(tmp, sizeof(tmp),
		    (uint32_t)v)) != 0)
			return -1;
		return add(j, tmp, t150_enc_autocenter_enable(tmp,
		    sizeof(tmp), v != 0));
	}

	return -1;
}

/*
 * Which node to write to. A CFSet has no order, so taking the first element
 * of a multi-node match is a coin toss, and the wheel publishes more than one
 * node in some modes. Prefer the Generic Desktop one, which is the joystick
 * or gamepad collection that carries the wheel, and refuse to guess when
 * there is more than one candidate.
 */
static IOHIDDeviceRef
pick_node(const struct probe_devlist *dl, int *joysticks)
{
	IOHIDDeviceRef found = NULL;
	CFIndex i;
	int seen = 0;

	*joysticks = 1;
	if (dl->count == 1)
		return (IOHIDDeviceRef)dl->items[0];

	for (i = 0; i < dl->count; i++) {
		IOHIDDeviceRef d = (IOHIDDeviceRef)dl->items[i];
		long page = 0;

		if (probe_get_long(d, CFSTR(kIOHIDPrimaryUsagePageKey),
		    &page) != 0 || page != 0x01)
			continue;
		found = d;
		seen++;
	}

	*joysticks = seen;

	return seen == 1 ? found : NULL;
}

static void
show_status(IOHIDDeviceRef dev, long vid, long pid, const struct target *t)
{
	char s[128];
	long n;

	printf("wheel     %04lx:%04lx", vid, pid);
	if (t != NULL && t->classic != NULL)
		printf("  %s, native mode", t->name);
	else if (pid == (long)T150_PID_FIRMWARE)
		printf("  firmware mode");
	else if (pid == (long)T150_PID_BOOT)
		printf("  boot mode, run t150boot");
	printf("\n");

	if (probe_get_string(dev, CFSTR(kIOHIDProductKey), s, sizeof(s)) == 0)
		printf("product   %s\n", s);
	if (probe_get_long(dev, CFSTR(kIOHIDPrimaryUsagePageKey), &n) == 0)
		printf("usage     page %ld", n);
	if (probe_get_long(dev, CFSTR(kIOHIDPrimaryUsageKey), &n) == 0)
		printf(" usage %ld", n);
	printf("\n");
	if (probe_get_long(dev, CFSTR(kIOHIDMaxOutputReportSizeKey), &n) == 0)
		printf("output    %ld bytes\n", n);

	/*
	 * The wheel reports no setting back, so there is nothing to read: it
	 * has no input report that carries its range or gain. What it is set
	 * to is only what it was last told.
	 */
	printf("settings  not readable, the wheel reports none back\n");
}

/*
 * The wheel to set: the one at the ids given, or the first of the targets
 * found. *t is the matching target, or NULL for ids that are none of them,
 * which are set as a T150, as they always were.
 */
static int
find_wheel(struct probe_devlist *dl, int explicit, long *vid, long *pid,
    const struct target **t)
{
	size_t i;

	*t = NULL;
	if (explicit) {
		for (i = 0; i < NTARGETS; i++)
			if (targets[i].vid == *vid && targets[i].pid == *pid)
				*t = &targets[i];
		if (probe_devlist_open(dl, *vid, 1, *pid) != 0)
			return -1;
		return dl->count > 0 ? 0 : 1;
	}

	/* The last one, empty, is left open: the caller closes it on any path. */
	for (i = 0; i < NTARGETS; i++) {
		if (i > 0)
			probe_devlist_close(dl);
		if (probe_devlist_open(dl, targets[i].vid, 1,
		    targets[i].pid) != 0)
			return -1;
		if (dl->count > 0) {
			*vid = targets[i].vid;
			*pid = targets[i].pid;
			*t = &targets[i];
			return 0;
		}
	}

	return 1;
}

/* Whether the command is one this tool knows, before any wheel is asked. */
static int
known(int argc, char *argv[], unsigned long *v)
{
	if (argc == 1 && strcmp(argv[0], "status") == 0)
		return 1;
	if (argc != 2 || probe_parse_uint(argv[1], 0xffff, v) != 0)
		return 0;

	return strcmp(argv[0], "range") == 0 || strcmp(argv[0], "gain") == 0 ||
	    strcmp(argv[0], "autocenter") == 0 || strcmp(argv[0], "leds") == 0;
}

int
main(int argc, char *argv[])
{
	struct probe_devlist dl;
	struct job j;
	IOHIDDeviceRef dev;
	const struct target *t;
	const struct t150_wheel *w;
	long vid = T150_VID, pid = T150_PID_FIRMWARE;
	unsigned long parsed, value = 0;
	size_t i;
	int ch, rc = 0, joysticks = 0, explicit = 0, found;
	uint8_t id = 0;

	memset(&j, 0, sizeof(j));

	while ((ch = getopt(argc, argv, "v:p:")) != -1) {
		switch (ch) {
		case 'v':
			if (probe_parse_uint(optarg, 0xffff, &parsed) != 0)
				usage();
			vid = (long)parsed;
			explicit = 1;
			break;
		case 'p':
			if (probe_parse_uint(optarg, 0xffff, &parsed) != 0)
				usage();
			pid = (long)parsed;
			explicit = 1;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;

	if (!known(argc, argv, &value))
		usage();

	if ((found = find_wheel(&dl, explicit, &vid, &pid, &t)) < 0) {
		probe_devlist_close(&dl);
		errx(1, "cannot enumerate HID devices");
	}
	if (found > 0) {
		probe_devlist_close(&dl);
		if (explicit)
			errx(1, "no wheel at %04lx:%04lx, is it plugged in and "
			    "switched to firmware mode", vid, pid);
		errx(1, "no wheel found: a T150 at %04x:%04x, a G923 at "
		    "%04x:%04x or a G29 at %04x:%04x. Is it plugged in and "
		    "out of boot mode?", T150_VID, T150_PID_FIRMWARE,
		    G923_VID, G923_PID, G29_VID, G29_PID);
	}

	w = t != NULL ? t->classic : NULL;
	if (w == NULL && strcmp(argv[0], "leds") == 0) {
		probe_devlist_close(&dl);
		errx(1, "a T150 has no rev lights");
	}
	if (w == NULL) {
		if (build(&j, argc, argv) != 0) {
			probe_devlist_close(&dl);
			usage();
		}
	} else if (argc == 2 && build_classic(&j, w, argv[0], value) != 0) {
		probe_devlist_close(&dl);
		if (strcmp(argv[0], "gain") == 0)
			errx(1, "a %s takes no gain on the wire: the daemon "
			    "scales every force itself", t->name);
		if (strcmp(argv[0], "range") == 0)
			errx(1, "a %s takes %u to %u degrees", t->name,
			    w->range_min, w->range_max);
		if (strcmp(argv[0], "leds") == 0)
			errx(1, "a %s has %u rev lights", t->name,
			    w->leds_count);
		usage();
	}
	if (w != NULL)
		id = w->out_report_id;

	if ((dev = pick_node(&dl, &joysticks)) == NULL) {
		long n = (long)dl.count;

		probe_devlist_close(&dl);
		/*
		 * pick_node refuses for two different reasons and this said
		 * the first for both, so somebody with two joystick nodes was
		 * sent looking for a missing one. The man page documents the
		 * rule the other way round: exactly one has to be a Generic
		 * Desktop collection.
		 */
		errx(1, "%ld nodes match %04lx:%04lx and %s, so there is no "
		    "telling which one drives the wheel", n, vid, pid,
		    joysticks == 0 ? "none is a joystick" :
		    "more than one is a joystick");
	}

	if (j.n == 0) {
		show_status(dev, vid, pid, t);
		probe_devlist_close(&dl);
		return 0;
	}

	if (IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone) != kIOReturnSuccess) {
		probe_devlist_close(&dl);
		errx(1, "cannot open the wheel, something may have seized it");
	}

	for (i = 0; i < j.n; i++) {
		IOReturn r = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput,
		    id, j.bytes[i], (CFIndex)j.len[i]);

		if (r != kIOReturnSuccess) {
			warnx("the wheel refused a packet: %s",
			    probe_ioreturn_str(r));
			rc = 1;
			break;
		}
	}

	(void)IOHIDDeviceClose(dev, kIOHIDOptionsTypeNone);
	probe_devlist_close(&dl);

	return rc;
}
