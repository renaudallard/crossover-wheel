/*
 * hid_darwin.c - the backend that actually drives the wheel.
 *
 * Writes the daemon's packets to the wheel with IOHIDDeviceSetReport, which
 * needs no root, no entitlement and no device capture. That last part is the
 * whole reason this design works: CrossOver keeps reading the wheel as an
 * ordinary joystick while this writes to it, so a game gets its input from
 * the normal path and its force feedback from here.
 *
 * The framing is the wheel's, from its descriptor in t150d.h. The T150's is
 * the one that was measured, not the one its report descriptor suggests:
 * report type output, report id 0, and the payload raw. See RESEARCH.md A19
 * for the run that settled it and PROTOCOL.md for why the declared id 0x0A
 * report is a red herring. A G923 is sent its whole sixteen byte report,
 * RESEARCH.md G11.
 *
 * Opening the wheel's input is protocol, and this file holds it open for as
 * long as it holds the wheel. The firmware renders no effect while no
 * application has the input open, and it also rests the pedals at maximum,
 * so a wheel whose input is shut reads to a game as though both pedals are
 * pressed. Every acquire therefore closes the input and opens it again: the
 * close ends anything an inherited wheel was still rendering, since an open
 * outlives whoever sent it (A30), and the open is what the pedals and the
 * next game need. Every slot is scrubbed first for the same inheritance
 * reason.
 *
 * Which packets those are is the wheel's, from its struct t150_wheel (the
 * T150's is in wheel_t150.c), and so are the identity this looks for and the
 * boot switch it tries. The reasons given below for each step are the T150's,
 * which is the only wheel any of them was measured on.
 *
 * NOT reentrant. With -w a thread of its own does every write and is the only
 * one to touch the device, and the queue it is fed through is under a mutex.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDManager.h>

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "t150d.h"

#include "mac/bootswitch.h"
#include "wirequeue.h"

/*
 * How long to wait before looking for the wheel again after losing it.
 * Unplugged wheels come back on their own and a game that keeps sending is
 * not a reason to walk the IOKit registry every millisecond.
 */
#define RESCAN_MS	500u

/*
 * How long a lesser wheel is held off while a preferred one switched out of
 * boot mode comes back. A switched T150 leaves the bus, enumerates again and
 * runs its calibration sweep, "a few seconds" in RESEARCH.md A50, and the
 * scan that follows the switch finds it at neither id. Generous, because the
 * cost of running out early is the wrong wheel held until it is unplugged.
 */
#define BOOT_WAIT_MS	10000u

/* The most wheels the backend is given to choose from. */
#define WHEELS_MAX	4u

struct hid_be {
	IOHIDManagerRef	 mgr;
	IOHIDDeviceRef	 dev;		/* borrowed from the manager */
	CFSetRef	 devices;	/* owns dev, released with it */
	/*
	 * The backend this drives, so acquire() can say that it happened.
	 * The scrub below wipes every slot on the wheel and the session has
	 * no other way to find that out.
	 */
	struct t150_backend *be;
	uint64_t	 next_scan_ms;
	/*
	 * The last boot mode outcome that was logged. The scan runs twice a
	 * second now, so saying the same thing every time buries whatever
	 * else the daemon has to say, and the commonest outcome by far is
	 * the least interesting one.
	 */
	int		 last_boot[WHEELS_MAX];	/* per wheel, -1 for none */
	/*
	 * The wheels this may drive, in order of preference, which acquire()
	 * looks for, and the one it found last, which the replug check looks
	 * for and whose packets every write uses.
	 */
	const struct t150_wheel *const *wheels;
	size_t		 nwheels;
	const struct t150_wheel *wheel;
	/*
	 * Whether acquire runs on the writer's thread, which it does from the
	 * writer's start on, so a wheel it finds there is only proposed: the
	 * session reads be->wheel on its own thread, so that thread adopts it,
	 * in hid_tick. Until it has, swap_pending is set, the queue is held
	 * empty and every push is refused, because whatever the session sends
	 * meanwhile is built for the wheel that went. proposed and
	 * swap_pending are under mtx; writer is set before the writer starts.
	 */
	int		 writer;
	int		 swap_pending;
	const struct t150_wheel *proposed;
	/*
	 * A preferred wheel switched out of boot mode and on its way back:
	 * until when a wheel after it in the list is held off, 0 for no wait,
	 * and its place in the list. Started once and not renewed until a
	 * wheel is taken, so one that keeps taking the switch and never comes
	 * back holds the other off for this long and no longer.
	 */
	uint64_t	 boot_wait_until;
	size_t		 boot_wait_index;
	/*
	 * Set when a write found a different wheel than the one its packet
	 * was built for, and cleared by the next tick: until then every write
	 * is refused, because the rest of the sequence that packet began was
	 * built for the old wheel too. The main loop ticks the backend just
	 * before the session, which reconciles with the epoch and the wheel
	 * then.
	 */
	int		 swap_hold;
	unsigned int	 gap_ms;
	int		 verbose;
	int		 opened;
	/*
	 * Whether the last write to the wheel failed and has been said. A
	 * wheel that is present and refusing with a status that does not mean
	 * removal is written to again on the very next pass, and a game
	 * driving at its physics rate turns that into a thousand identical
	 * lines a second: enough to bury everything else the session had to
	 * say, on exactly the failure the rest of the log exists to diagnose.
	 * The first status is the news and a run of them is one fault, so it
	 * is said once and again after a write that worked, which is the only
	 * thing that makes the next one news.
	 */
	int		 write_failed_said;
	/* And why the wheel could not be opened, which is tried every scan. */
	IOReturn	 open_failed;

	/* How long an acquire may try its writes again: see ACQ_RETRY_MS. */
	unsigned int	 retry_ms;

	/* The wheel took the acquire and not the open of its input. */
	int		 input_owed;

	/*
	 * The writer, when -w asked for one. Everything about the device is
	 * then owned by that thread and touched by nothing else: this file
	 * says at the top that it is not reentrant, and the way to keep that
	 * true with a thread is for the other thread never to come in.
	 *
	 * The poll thread only ever appends to the queue and signals. It does
	 * not acquire, does not release, does not write and does not read the
	 * device, so there is one owner and no lock around IOKit at all.
	 *
	 * The queue coalesces, which is what keeps the wheel current rather
	 * than merely fed: see wirequeue.c for the rates that make that
	 * necessary.
	 */
	int			 threaded;
	pthread_t		 thread;
	pthread_mutex_t		 mtx;
	pthread_cond_t		 cv;
	struct t150_wirequeue	 q;
	int			 stop;
	/*
	 * A packet the writer has taken off the queue but not yet finished
	 * writing. An empty queue is not an empty wheel: the writer pops
	 * before it writes, so hid_drain has to wait for this too or it would
	 * report success while the last packet was still in flight.
	 *
	 * Under the mutex, set where the pop happens so there is no window
	 * between taking a packet and admitting to holding it.
	 */
	int			 inflight;
	/* The writer has left its loop and touches nothing here any more. */
	int			 ended;
};

/*
 * How long hid_drain waits without the queue getting any shorter, and how long
 * hid_close does, which has nothing after it: see writer_wait.
 */
#define DRAIN_MS	250u
#define CLOSE_MS	5000u

static uint64_t
mono_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;

	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

static void
nap_ms(unsigned int ms)
{
	struct timespec ts;

	if (ms == 0)
		return;
	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&ts, NULL);
}

/*
 * A matching dictionary for a vendor and product, and with joystick set for
 * the joystick node alone.
 */
static CFMutableDictionaryRef
match_dict(unsigned int vid, unsigned int pid, int joystick)
{
	CFMutableDictionaryRef d;
	CFNumberRef n;
	int v = (int)vid, p = (int)pid;
	int up = 0x01, us = 0x04;	/* generic desktop, joystick */

	d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
	    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (d == NULL)
		return NULL;

	if ((n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &v))) {
		CFDictionarySetValue(d, CFSTR(kIOHIDVendorIDKey), n);
		CFRelease(n);
	}
	if ((n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &p))) {
		CFDictionarySetValue(d, CFSTR(kIOHIDProductIDKey), n);
		CFRelease(n);
	}

	/*
	 * Narrow it to the joystick node the wheel publishes in firmware
	 * mode, so that a device with more than one HID node cannot leave the
	 * choice to whatever order an unordered set happens to yield.
	 */
	if (!joystick)
		return d;
	if ((n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &up))) {
		CFDictionarySetValue(d, CFSTR(kIOHIDPrimaryUsagePageKey), n);
		CFRelease(n);
	}
	if ((n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &us))) {
		CFDictionarySetValue(d, CFSTR(kIOHIDPrimaryUsageKey), n);
		CFRelease(n);
	}

	return d;
}

/* Let the go and release whatever we are holding, without closing the manager. */
static void
drop_device(struct hid_be *h)
{
	if (h->dev != NULL && h->opened)
		(void)IOHIDDeviceClose(h->dev, kIOHIDOptionsTypeNone);
	h->opened = 0;
	h->dev = NULL;
	if (h->devices != NULL) {
		CFRelease(h->devices);
		h->devices = NULL;
	}
}

/*
 * Errors that mean the wheel is gone rather than that one packet was bad.
 *
 * The named IOKit returns are the polite way for the device to say so, and
 * they are not the way it actually said it. A wheel unplugged mid race takes
 * the mach port behind its IOHIDDeviceRef with it, and the next SetReport
 * comes back 0x10000003, which is MACH_SEND_INVALID_DEST: a send to a dead
 * port name, from a layer below IOKit entirely. That is not in the list
 * below and never could be, so the daemon kept a corpse, every write failed,
 * the wheel's input was never reopened, and the driver felt nothing but the
 * wheel's own centring spring for the rest of the session. Test 30, and it
 * took a wheel being unplugged in a game to find it.
 *
 * So the test is the domain rather than the list. Both mach and IOKit put
 * the system in the top six bits; IOKit's is 0x38 and everything it returns
 * begins 0xE00002xx. A status from any other system came from below the
 * driver, and by the time a mach send has failed the port is already dead,
 * which is the same thing as the device being gone.
 *
 * Not permitted is macOS telling the daemon of a user who has been switched
 * out (RESEARCH.md B7), and the wheel is gone for that one too. The daemon of
 * whoever is at the screen has it now, and what this one put on it is not
 * there any more by the time it is permitted again. So it is taken anew then,
 * as after a replug.
 */
#define ERR_SYSTEM(x)	(((unsigned int)(x) >> 26) & 0x3f)
#define SYS_IOKIT	0x38u

static int
means_removed(IOReturn r)
{
	if (r == kIOReturnSuccess)
		return 0;
	if (ERR_SYSTEM(r) != SYS_IOKIT)
		return 1;

	return r == kIOReturnNoDevice || r == kIOReturnNotOpen ||
	    r == kIOReturnOffline || r == kIOReturnNotAttached ||
	    r == kIOReturnNotResponding || r == kIOReturnNotPermitted;
}

/* One packet to a device that is that wheel. */
static IOReturn
write_to(IOHIDDeviceRef dev, const struct t150_wheel *w, const uint8_t *buf,
    size_t len)
{
	uint8_t id = w->out_report_id;
	uint8_t framed[T150_PKT_MAX + 1];
	uint8_t padded[T150_PKT_MAX];

	/*
	 * Padded with zeros to the wheel's whole output report when it has
	 * one longer than the packet, which is what the Linux HID layer puts
	 * on the wire for the same command.
	 */
	if (len < w->out_report_len && w->out_report_len <= T150_PKT_MAX) {
		memset(padded, 0, sizeof(padded));
		memcpy(padded, buf, len);
		buf = padded;
		len = w->out_report_len;
	}

	/*
	 * Unnumbered, the payload raw. The T150's descriptor declares an
	 * output report with id 0x0A, and that is not what it listens to:
	 * every packet this project has ever moved the wheel with was sent
	 * unnumbered. RESEARCH.md A19.
	 */
	if (id == 0)
		return IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, 0,
		    buf, (CFIndex)len);

	/*
	 * Numbered, with the id at the front of the buffer and passed as
	 * well, which is how hidapi's macOS set_report sends one.
	 */
	if (len > T150_PKT_MAX)
		return kIOReturnBadArgument;
	framed[0] = id;
	memcpy(framed + 1, buf, len);

	return IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, id, framed,
	    (CFIndex)len + 1);
}

static IOReturn
raw_write(struct hid_be *h, const uint8_t *buf, size_t len)
{
	return write_to(h->dev, h->wheel, buf, len);
}

/*
 * The writes acquire makes, counted, with the first refusal kept. The line
 * saying the wheel is open used to be printed after every one of them had
 * failed, and the two that did report a failure gave no code, so a wheel
 * that macOS refused outright read the same as one that took everything.
 */
struct acq_writes {
	int		 sent;
	int		 failed;
	IOReturn	 first;
	uint64_t	 until;		/* when to stop trying again */
};

/*
 * One that a wheel refuses is tried again, since nothing says any of these
 * later: a stop the scrub lost left a force of a daemon before this one
 * playing, and an open that was lost left the pedals reading the wrong way.
 * ACQ_RETRY_MS bounds it for the whole acquire and not for each write, so that
 * a wheel that refuses everything holds nobody up for long. Without a writer a
 * client is waiting for its answer meanwhile, and the proxy hangs up after
 * T150_WATCHDOG_MS / 2, so ACQ_RETRY_SERVING_MS is shorter: the pauses of the
 * acquire itself, which a longer -g makes longer, come on top.
 */
#define ACQ_RETRY_MS	200
#define ACQ_RETRY_SERVING_MS	100
#define ACQ_RETRY_GAP	10

static IOReturn
acq_write(struct hid_be *h, struct acq_writes *aw, const uint8_t *buf,
    size_t len)
{
	IOReturn r;

	while ((r = raw_write(h, buf, len)) != kIOReturnSuccess &&
	    !means_removed(r)) {
		if (aw->until == 0)
			aw->until = mono_ms() + h->retry_ms;
		if (mono_ms() >= aw->until)
			break;
		nap_ms(ACQ_RETRY_GAP);
	}

	aw->sent++;
	if (r != kIOReturnSuccess && aw->failed++ == 0)
		aw->first = r;

	return r;
}

/*
 * Leave the wheel at -a, and return what that was.
 *
 * Reported rather than sent in silence, for the reason the gain and the range
 * are: a wheel that vibrates about a point is what A17 says this spring feels
 * like, the tester now reports one at dead centre and again near 135 degrees,
 * and nothing anywhere could say whether this packet had reached the wheel,
 * been refused, or been sent to a wheel that was already going away. That is
 * three faults with one silence between them.
 *
 * On the T150 this is the force, then the flag, which is the order
 * crossover-wheelctl uses. Said once for the pair, and failed if either was
 * refused, since a force without its flag is the spring the firmware may
 * discard.
 */
static uint32_t
acq_autocenter(struct hid_be *h, struct acq_writes *aw)
{
	struct t150_wire seq[T150_SEQ_MAX];
	uint32_t spring = atomic_load(&h->be->autocenter);
	IOReturn r, first = kIOReturnSuccess;
	size_t i, n;

	if ((n = h->wheel->autocenter(seq, T150_SEQ_MAX, spring)) == 0)
		return spring;
	for (i = 0; i < n; i++) {
		r = acq_write(h, aw, seq[i].buf, seq[i].len);
		if (r != kIOReturnSuccess && first == kIOReturnSuccess)
			first = r;
		nap_ms(h->gap_ms);
	}
	if (h->verbose && first == kIOReturnSuccess)
		daemon_log("wheel autocentre %s: sent\n",
		    spring == 0 ? "released" : "set");
	else if (h->verbose)
		daemon_log("wheel autocentre %s: the write failed: 0x%08x\n",
		    spring == 0 ? "released" : "set", (unsigned int)first);

	return spring;
}

/*
 * What the manager's matching finds, or NULL for nothing. The manager is
 * scheduled on the run loop and pumped until it goes quiet, because a
 * manager that has never run its sources reports no devices.
 */
static CFSetRef
copy_devices(struct hid_be *h)
{
	CFSetRef set;

	IOHIDManagerScheduleWithRunLoop(h->mgr, CFRunLoopGetCurrent(),
	    kCFRunLoopDefaultMode);
	while (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, TRUE) ==
	    kCFRunLoopRunHandledSource)
		continue;
	IOHIDManagerUnscheduleFromRunLoop(h->mgr, CFRunLoopGetCurrent(),
	    kCFRunLoopDefaultMode);

	if ((set = IOHIDManagerCopyDevices(h->mgr)) == NULL)
		return NULL;
	if (CFSetGetCount(set) < 1) {
		CFRelease(set);
		return NULL;
	}

	return set;
}

/* An integer property a device states, or -1. */
static long
device_number(IOHIDDeviceRef dev, CFStringRef key)
{
	CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
	int n;

	if (v == NULL || CFGetTypeID(v) != CFNumberGetTypeID() ||
	    !CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n))
		return -1;

	return n;
}

/*
 * A wheel whose way out of boot mode is output reports, such as the G923's
 * report 0x30 (RESEARCH.md G2) or the G29's two unnumbered commands (G15),
 * sent through IOHID to whichever of its nodes takes them. A numbered report
 * goes out with the id at the front of the buffer and the id passed as well,
 * and an unnumbered one as the payload alone, which is how hidapi's macOS
 * set_report sends each. Opened without seizing it and closed again at once:
 * the wheel leaves the bus as soon as it has the switch.
 *
 * For a boot id other wheels share, a node is only sent the switch when the
 * wheel's boot_ident takes its release number; T150_BOOT_OTHER_MODEL, with
 * *release set, says something else was there.
 */
static enum t150_boot_result
report_switch(struct hid_be *h, const struct t150_wheel *w,
    unsigned int *release)
{
	CFMutableDictionaryRef d;
	CFSetRef set;
	const void **items;
	uint8_t buf[T150_PKT_MAX];
	CFIndex k, n, len;
	IOReturn r;
	io_service_t svc;
	unsigned int i;
	long rel;
	int sent = 0, other = 0;

	/*
	 * Asked of the USB registry first, which costs no pump of the run
	 * loop. Nothing at the boot id is the usual answer, and matching
	 * through IOHID to learn it would add a pump's timeout to every
	 * rescan, which is the cost find_wheels exists to keep down.
	 */
	if ((svc = t150_usb_find(w->vid, w->boot_pid)) == IO_OBJECT_NULL)
		return T150_BOOT_ABSENT;
	IOObjectRelease(svc);

	if ((d = match_dict(w->vid, w->boot_pid, 0)) == NULL)
		return T150_BOOT_REFUSED;
	IOHIDManagerSetDeviceMatching(h->mgr, d);
	CFRelease(d);
	if ((set = copy_devices(h)) == NULL)
		return T150_BOOT_ABSENT;

	n = CFSetGetCount(set);
	if ((items = calloc((size_t)n, sizeof(*items))) == NULL) {
		CFRelease(set);
		return T150_BOOT_REFUSED;
	}
	CFSetGetValues(set, items);

	for (k = 0; k < n && !sent; k++) {
		IOHIDDeviceRef dev = (IOHIDDeviceRef)items[k];

		if (w->boot_ident != NULL) {
			rel = device_number(dev, CFSTR(kIOHIDVersionNumberKey));
			if (rel < 0 || !w->boot_ident((unsigned int)rel)) {
				*release = rel < 0 ? 0 : (unsigned int)rel;
				other = 1;
				continue;
			}
		}
		if (IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone) !=
		    kIOReturnSuccess)
			continue;
		sent = 1;
		for (i = 0; i < w->boot_report_count && sent; i++) {
			len = 0;
			if (w->boot_report_id != 0)
				buf[len++] = w->boot_report_id;
			memcpy(buf + len,
			    w->boot_report + i * w->boot_report_len,
			    w->boot_report_len);
			len += w->boot_report_len;
			r = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput,
			    w->boot_report_id, buf, len);
			/*
			 * A wheel that left the bus during the last of them
			 * has taken the switch: see t150_usb_left_the_bus.
			 */
			sent = r == kIOReturnSuccess ||
			    (i + 1 == w->boot_report_count &&
			    r != kIOReturnNotPermitted && means_removed(r));
		}
		(void)IOHIDDeviceClose(dev, kIOHIDOptionsTypeNone);
	}
	free(items);
	CFRelease(set);

	if (sent)
		return T150_BOOT_SENT;

	return other ? T150_BOOT_OTHER_MODEL : T150_BOOT_REFUSED;
}

/*
 * A wheel not at its firmware id may still be sitting at its boot id, which
 * is where every replug and every wake leaves it, so switch it and let the
 * next scan find it. Until this existed a wheel unplugged during a game never
 * came back on its own however correctly the daemon noticed it had gone: the
 * person driving had to run t150boot by hand, mid race.
 *
 * Returns what the switch found, T150_BOOT_SENT when a wheel took it and is
 * on its way back.
 */
static enum t150_boot_result
boot_switch_one(struct hid_be *h, size_t i)
{
	const struct t150_wheel *w = h->wheels[i];
	enum t150_boot_result r;
	unsigned int release = 0;
	uint8_t model = 0;

	if (w->boot_report_len > 0)
		r = report_switch(h, w, &release);
	else
		r = t150_boot_switch(w->vid, w->boot_pid, w->boot_switch,
		    &model);

	/*
	 * Every outcome is said, including the boring one. A silent failure
	 * here is indistinguishable from never having looked, which is
	 * exactly the question a replug report has to answer. Once per change
	 * and per wheel, naming the wheel's boot id: with one record for all
	 * of them, two wheels answering differently said both answers on
	 * every scan.
	 */
	if (h->verbose && (int)r != h->last_boot[i]) {
		h->last_boot[i] = (int)r;
		if (r == T150_BOOT_SENT)
			daemon_log("switched the wheel at "
			    "%04x:%04x out of boot mode, waiting for it to "
			    "come back\n",
			    (unsigned int)w->vid, (unsigned int)w->boot_pid);
		else if (r == T150_BOOT_OTHER_MODEL && w->boot_report_len > 0)
			daemon_log("boot mode %04x:%04x: another "
			    "wheel at that id (release %04x), not switching "
			    "it\n", (unsigned int)w->vid,
			    (unsigned int)w->boot_pid, release);
		else if (r == T150_BOOT_OTHER_MODEL)
			daemon_log("boot mode %04x:%04x: %s "
			    "(0x%02x), not switching it. Use t150boot -V\n",
			    (unsigned int)w->vid, (unsigned int)w->boot_pid,
			    t150_boot_result_str(r), model);
		else
			daemon_log("boot mode %04x:%04x: %s\n",
			    (unsigned int)w->vid, (unsigned int)w->boot_pid,
			    t150_boot_result_str(r));
	}

	return r;
}

/*
 * Every wheel before the before'th in the list that has a boot mode, so
 * whichever of them is sitting in it gets switched. A wheel that comes up
 * ready has no boot mode to be found in, and one out of reach is not
 * switched into reach. Returns 1 when one took the switch.
 */
static int
boot_switch_before(struct hid_be *h, size_t before)
{
	size_t i;
	int sent = 0;

	for (i = 0; i < before; i++) {
		const struct t150_wheel *w = h->wheels[i];

		if (w->boot_pid == 0)
			continue;
		if (boot_switch_one(h, i) != T150_BOOT_SENT)
			continue;
		if (!sent && h->boot_wait_until == 0) {
			h->boot_wait_until = mono_ms() + BOOT_WAIT_MS;
			h->boot_wait_index = i;
		}
		sent = 1;
	}

	return sent;
}

/*
 * No wheel at its firmware id: any of them in boot mode is switched, and
 * the rescan timer decides when to look again. Always -1, since the wheel
 * is not usable yet either way.
 */
static int
boot_switch_if_present(struct hid_be *h)
{
	(void)boot_switch_before(h, h->nwheels);

	return -1;
}

/*
 * Every listed wheel on the bus, matched in one pass, or NULL for none. One
 * pass and not one per wheel, because the pump below ends on a timeout and
 * each pass costs that timeout: looking for two wheels one after the other
 * doubled the time a rescan holds the daemon's only thread, every half second
 * while the wheel is away.
 */
static CFSetRef
find_wheels(struct hid_be *h)
{
	CFMutableDictionaryRef *d;
	CFArrayRef all;
	size_t i;

	if ((d = calloc(h->nwheels, sizeof(*d))) == NULL)
		return NULL;
	for (i = 0; i < h->nwheels; i++)
		if ((d[i] = match_dict(h->wheels[i]->vid, h->wheels[i]->pid,
		    1)) == NULL)
			break;
	all = i == h->nwheels ? CFArrayCreate(kCFAllocatorDefault,
	    (const void **)d, (CFIndex)h->nwheels, &kCFTypeArrayCallBacks) :
	    NULL;
	while (i > 0)
		CFRelease(d[--i]);
	free(d);
	if (all == NULL)
		return NULL;
	IOHIDManagerSetDeviceMatchingMultiple(h->mgr, all);
	CFRelease(all);

	return copy_devices(h);
}


/* Which listed wheel a device is, or h->nwheels for none of them. */
static size_t
wheel_index(const struct hid_be *h, IOHIDDeviceRef dev)
{
	long vid = device_number(dev, CFSTR(kIOHIDVendorIDKey));
	long pid = device_number(dev, CFSTR(kIOHIDProductIDKey));
	size_t i;

	for (i = 0; i < h->nwheels; i++)
		if (h->wheels[i]->vid == vid && h->wheels[i]->pid == pid)
			break;

	return i;
}

/*
 * Find the wheel and open it without seizing it. Returns 0 when h->dev is
 * usable.
 */
static int
acquire(struct hid_be *h)
{
	const void **items;
	CFIndex k, n;
	IOReturn r;
	size_t best;
	struct acq_writes aw = { 0, 0, kIOReturnSuccess, 0 };
	uint32_t spring;
	/*
	 * Every sequence the wheel's descriptor gives is at most T150_SEQ_MAX
	 * packets of T150_PKT_MAX bytes, and an operation handed less room
	 * than it needs returns 0 rather than writing past the end, so this
	 * cannot overflow even if a sequence grows.
	 */
	struct t150_wire seq[T150_SEQ_MAX];
	size_t i, nseq;
	int proposed = 0;

	drop_device(h);

	if ((h->devices = find_wheels(h)) == NULL) {
		h->open_failed = kIOReturnSuccess;
		return boot_switch_if_present(h);
	}
	n = CFSetGetCount(h->devices);
	if ((items = calloc((size_t)n, sizeof(*items))) == NULL) {
		CFRelease(h->devices);
		h->devices = NULL;
		return -1;
	}
	CFSetGetValues(h->devices, items);

	/*
	 * The first wheel of the list among those found. One out of reach is
	 * matched anyway, so that a person who plugged it in hears why nothing
	 * happens rather than nothing at all.
	 */
	best = h->nwheels;
	for (k = 0; k < n; k++) {
		size_t w = wheel_index(h, (IOHIDDeviceRef)items[k]);

		if (w >= h->nwheels)
			continue;
		if (w < best) {
			best = w;
			h->dev = (IOHIDDeviceRef)items[k];
		}
	}
	free(items);
	if (best == h->nwheels) {
		CFRelease(h->devices);
		h->devices = NULL;
		return boot_switch_if_present(h);
	}

	/*
	 * A wheel ahead of this one in the list wins over it while it comes
	 * back from boot mode: found sitting at its boot id it is switched,
	 * and this one is held off until it is found ready, or until the wait
	 * runs out. The wait matters as much as the switch, since the scan
	 * after a switch finds that wheel at neither id. Without both, a T150
	 * replugged beside a G923 came back as the G923.
	 *
	 * Once the wait has run out the lesser wheel is taken whatever the
	 * boot switch says, so a wheel that keeps taking the switch and never
	 * comes back cannot keep the other off for good.
	 */
	if (h->boot_wait_until == 0 || mono_ms() < h->boot_wait_until) {
		(void)boot_switch_before(h, best);
		if (h->boot_wait_until != 0 && best > h->boot_wait_index &&
		    mono_ms() < h->boot_wait_until) {
			h->dev = NULL;
			CFRelease(h->devices);
			h->devices = NULL;
			return -1;
		}
	}
	h->boot_wait_until = 0;

	/*
	 * kIOHIDOptionsTypeNone, never kIOHIDOptionsTypeSeizeDevice. Seizing
	 * would take the wheel away from CrossOver, which is exactly what
	 * this whole design exists to avoid.
	 *
	 * Opening is not refused to a user who has been switched out, writing
	 * is. The first packet of the scrub below tells, before anything here
	 * or the menu takes the wheel for held.
	 */
	r = IOHIDDeviceOpen(h->dev, kIOHIDOptionsTypeNone);
	if (r == kIOReturnSuccess) {
		h->opened = 1;
		if (h->wheels[best]->scrub(seq, T150_SEQ_MAX) > 0 &&
		    write_to(h->dev, h->wheels[best], seq[0].buf,
		    seq[0].len) == kIOReturnNotPermitted)
			r = kIOReturnNotPermitted;
	}
	if (r != kIOReturnSuccess) {
		if (h->verbose && r != h->open_failed)
			daemon_log("cannot open the wheel "
			    "%04x:%04x: 0x%08x%s\n",
			    (unsigned int)h->wheels[best]->vid,
			    (unsigned int)h->wheels[best]->pid, (unsigned int)r,
			    r == kIOReturnExclusiveAccess ?
			    ", something has seized it" :
			    r == kIOReturnNotPermitted && h->opened ?
			    ", it is for whoever is at the screen" : "");
		h->open_failed = r;
		drop_device(h);
		return -1;
	}
	h->open_failed = kIOReturnSuccess;

	/*
	 * Only once it is open, so the wheel never changes without the epoch
	 * bump that tells the session, below or where the session's thread
	 * adopts it, and before anything is written, since every packet below
	 * is this wheel's. The session reads the
	 * backend's copy on its own thread. Without a writer this is that
	 * thread, and the copy changes here. With one it is proposed, and
	 * what is waiting for the old wheel goes: see writer.
	 */
	if (h->wheels[best] != h->wheel) {
		h->wheel = h->wheels[best];
		if (h->writer) {
			pthread_mutex_lock(&h->mtx);
			h->proposed = h->wheel;
			h->swap_pending = 1;
			proposed = 1;
			t150_wq_clear(&h->q);
			t150_wq_classic(&h->q, h->wheel->host_mixer);
			pthread_mutex_unlock(&h->mtx);
		} else if (h->be != NULL) {
			h->be->wheel = h->wheel;
		}
	}

	/*
	 * The wheel keeps whatever it was last told, and the input open
	 * outlives whoever sent it (RESEARCH.md A30), so the wheel taken here
	 * may arrive with an effect still playing and its input still open,
	 * left by a probe or by a daemon that died. Stop every slot, so what
	 * follows starts from a wheel whose state is known. What it still
	 * refuses is counted for the log and no more: if the wheel vanished
	 * mid-scrub the next write finds out.
	 */
	nseq = h->wheel->scrub(seq, T150_SEQ_MAX);
	for (i = 0; i < nseq; i++) {
		(void)acq_write(h, &aw, seq[i].buf, seq[i].len);
		nap_ms(h->gap_ms);
	}

	/*
	 * The rev lights the same: the off of a game that has gone may have
	 * been dropped with the wheel. Tried once and not counted, since a
	 * light is not a force. A game still there lights them again.
	 */
	nseq = h->wheel->leds != NULL ?
	    h->wheel->leds(seq, T150_SEQ_MAX, 0) : 0;
	for (i = 0; i < nseq; i++) {
		(void)raw_write(h, seq[i].buf, seq[i].len);
		nap_ms(h->gap_ms);
	}

	/*
	 * Release the autocenter, for the same reason the session's safe state
	 * does: a wheel this daemon holds should be limp rather than fighting
	 * whoever turns it. It matters more here than it looks. Closing the
	 * input below re-arms the wheel's built-in autocenter, because the
	 * firmware runs it whenever no application has the input open (A15),
	 * and that spring is felt as a stiffness about a point that does not
	 * return the wheel to centre (A17). Without this the daemon idling on
	 * its real backend leaves a wheel that is hard to turn and never
	 * recentres, which is exactly what a tester reported.
	 *
	 * The flag goes with the force, as crossover-wheelctl has always sent
	 * it. A15 found 0x04 to be a no-op and gave the reason: it decides
	 * whether the autocenter survives an application opening the wheel's
	 * input, and nothing on macOS opened it. This daemon does now, and has
	 * since it began holding the input open so the pedals read correctly,
	 * so the condition that made the flag decorative is gone. Sending the
	 * force without it leaves the daemon asking for a spring the firmware
	 * is entitled to discard.
	 */
	spring = acq_autocenter(h, &aw);

	/*
	 * Close the input, then open it, and both halves are load bearing.
	 *
	 * The close is what ends the rendering of anything the scrub above
	 * could not reach: the firmware runs no effect while no application
	 * holds the input (A28), and an open outlives whoever sent it (A30),
	 * so a wheel inherited from a crashed daemon or an abandoned probe
	 * can arrive still pushing. Closing it goes quiet at startup rather
	 * than at shutdown.
	 *
	 * The open is what makes the pedals read correctly, and this cost a
	 * release to learn. With the input shut, the wheel rests its pedals at
	 * maximum, so a game that enumerates the wheel before the proxy has
	 * connected calibrates them fully pressed and is inverted from then
	 * on. That is what a tester saw the moment the daemon started doing
	 * its own boot switch: the wheel re-enumerates, comes back with the
	 * input shut, and the game reads it in that state. Running t150boot by
	 * hand first had hidden it, because the input was still open from an
	 * earlier session.
	 *
	 * So the daemon holds the input for as long as it holds the wheel:
	 * unconditionally, on every acquire, whatever was open before. That is
	 * why nothing here tracks the last open or close that went past. The
	 * session no longer closes it when a client goes either, only when the
	 * daemon itself is leaving.
	 */
	nseq = h->wheel->input != NULL ?
	    h->wheel->input(seq, T150_SEQ_MAX, 0) : 0;
	for (i = 0; i < nseq; i++) {
		(void)acq_write(h, &aw, seq[i].buf, seq[i].len);
		nap_ms(h->gap_ms);
	}

	nseq = h->wheel->input != NULL ?
	    h->wheel->input(seq, T150_SEQ_MAX, 1) : 0;
	h->input_owed = 0;
	for (i = 0; i < nseq; i++) {
		if (i > 0)
			nap_ms(h->gap_ms);
		if ((r = acq_write(h, &aw, seq[i].buf, seq[i].len)) ==
		    kIOReturnSuccess)
			continue;
		h->input_owed = 1;
		if (h->verbose)
			daemon_log("could not open the wheel's "
			    "input: 0x%08x\n", (unsigned int)r);
	}

	/*
	 * Say that the wheel is a new one as far as its contents go. The
	 * scrub above emptied every slot, so a session that believes it has
	 * already uploaded an effect is wrong from here on, and only this
	 * tells it so. Bumped after the scrub and the input replay, so what
	 * the session reconciles against is a wheel already in a known state.
	 *
	 * Except for a wheel proposed to the session's thread, whose epoch
	 * moves where it is adopted, with the wheel: moved here as well, a
	 * session ticking between the two started again for each.
	 *
	 * What was queued meanwhile was built for the wheel as it was, updates
	 * and starts of effects this one does not have, and all of it is built
	 * anew once the epoch has moved.
	 */
	if (h->be != NULL && !proposed) {
		if (h->writer) {
			pthread_mutex_lock(&h->mtx);
			t150_wq_clear(&h->q);
			h->be->epoch++;
			pthread_mutex_unlock(&h->mtx);
		} else {
			h->be->epoch++;
		}
	}
	/* -a may have been changed since, and what said so was dropped here. */
	if (h->be != NULL && atomic_load(&h->be->autocenter) != spring)
		(void)acq_autocenter(h, &aw);
	for (i = 0; i < WHEELS_MAX; i++)
		h->last_boot[i] = -1;

	/*
	 * The menu bar application reads this line to know which wheel is
	 * held, and "the wheel left the bus", "no wheel yet" and "cannot open
	 * the wheel" to know none is: noteDaemonLine in t150menu.m. A change
	 * to their words is a change there too.
	 */
	if (h->verbose && aw.failed == 0)
		daemon_log("wheel %04x:%04x open\n",
		    (unsigned int)h->wheel->vid, (unsigned int)h->wheel->pid);
	else if (h->verbose)
		daemon_log("wheel %04x:%04x open, but it refused "
		    "%d of %d setup writes, the first with 0x%08x\n",
		    (unsigned int)h->wheel->vid, (unsigned int)h->wheel->pid,
		    aw.failed, aw.sent, (unsigned int)aw.first);

	return 0;
}

/*
 * The input a wheel would not have opened when it was taken, with every look
 * at whether it is still there. Nothing else says it before the next hello, and
 * until then the pedals read the wrong way and no force is felt.
 */
static void
open_owed_input(struct hid_be *h)
{
	struct t150_wire seq[T150_SEQ_MAX];
	size_t i, nseq;
	IOReturn r;

	if (!h->input_owed)
		return;

	nseq = h->wheel->input(seq, T150_SEQ_MAX, 1);
	for (i = 0; i < nseq; i++) {
		r = raw_write(h, seq[i].buf, seq[i].len);
		if (r == kIOReturnSuccess)
			continue;
		/*
		 * A wheel that went away and came back between two looks is
		 * found on the bus, and this is what tells.
		 */
		if (means_removed(r)) {
			drop_device(h);
			if (h->verbose)
				daemon_log("the wheel left the bus\n");
		}
		return;
	}
	h->input_owed = 0;
	if (h->verbose)
		daemon_log("the wheel's input is open now\n");
}

/*
 * One packet out of the queue, or nothing. The caller owns the device, so
 * this only moves bytes.
 */
static int
queue_pop(struct hid_be *h, struct t150_wire *out)
{
	int got;

	pthread_mutex_lock(&h->mtx);
	got = t150_wq_pop(&h->q, out);
	h->inflight = got;
	pthread_mutex_unlock(&h->mtx);

	return got;
}

/* The packet taken above has been tried, whatever the wheel made of it. */
static void
queue_done(struct hid_be *h)
{
	pthread_mutex_lock(&h->mtx);
	h->inflight = 0;
	pthread_mutex_unlock(&h->mtx);
}

/*
 * The last thing said to the wheel, on the way out.
 *
 * One let go of because a write failed as if it had left the bus may still be
 * there, and holding the force whose stop that write was. Taking it once more
 * stops every slot, and its input is closed again after that, which is how the
 * session leaves it. Nothing for one that has really gone.
 */
static void
leave_wheel(struct hid_be *h)
{
	struct t150_wire seq[T150_SEQ_MAX];
	io_service_t svc;
	size_t i, n;

	if (h->dev != NULL)
		return;
	if ((svc = t150_usb_find(h->wheel->vid, h->wheel->pid)) ==
	    IO_OBJECT_NULL)
		return;
	IOObjectRelease(svc);
	if (h->verbose)
		daemon_log("the wheel is still there, taking it once more to "
		    "stop it\n");
	if (acquire(h) != 0)
		return;

	n = h->wheel->input != NULL ?
	    h->wheel->input(seq, T150_SEQ_MAX, 0) : 0;
	for (i = 0; i < n; i++) {
		(void)raw_write(h, seq[i].buf, seq[i].len);
		nap_ms(h->gap_ms);
	}
}

/*
 * The writer. It owns the device: it acquires it, drops it, scans for it and
 * is the only thing that writes to it. The poll thread appends and signals
 * and never blocks, which is the whole point: a game waiting for the daemon's
 * reply is no longer waiting for a USB transfer to finish.
 */
static void *
writer_main(void *arg)
{
	struct hid_be *h = arg;
	struct t150_wire p;

	for (;;) {
		struct timespec ts;

		pthread_mutex_lock(&h->mtx);
		/*
		 * Wait once, not until there is work. A condition variable is
		 * normally waited on in a loop, because a wakeup does not
		 * promise the condition holds; here the opposite is wanted.
		 * The timeout is the clock that drives everything this thread
		 * does when no game is connected: noticing the wheel has gone,
		 * switching a replugged one out of boot mode, picking it up
		 * again. A loop that goes straight back to waiting whenever
		 * the queue is empty never reaches any of it, and the queue is
		 * empty exactly when no game is sending.
		 *
		 * That is what happened. The comment here used to claim the
		 * timeout drove the scan while the loop around it made sure it
		 * could not, so a wheel unplugged and replugged with no game
		 * running sat at the boot id until the daemon was restarted.
		 * A spurious wakeup now costs one early pass over an empty
		 * queue, which is nothing.
		 */
		if (t150_wq_depth(&h->q) == 0 && !h->stop) {
			(void)clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += (long)RESCAN_MS * 1000000L;
			if (ts.tv_nsec >= 1000000000L) {
				ts.tv_sec += ts.tv_nsec / 1000000000L;
				ts.tv_nsec %= 1000000000L;
			}
			(void)pthread_cond_timedwait(&h->cv, &h->mtx, &ts);
		}
		if (h->stop && t150_wq_depth(&h->q) == 0) {
			pthread_mutex_unlock(&h->mtx);
			break;
		}
		pthread_mutex_unlock(&h->mtx);

		/*
		 * Ask whether the wheel we believe we hold is still on the
		 * bus, which is the job hid_tick does when there is no writer
		 * and which nothing was doing when there is one.
		 *
		 * Without this the daemon keeps a dead device reference for
		 * ever. h->dev is cleared only by a write that fails with a
		 * removal status, and a replug is exactly when nothing is
		 * writing: no game is connected, the emitter has nothing to
		 * send, and this thread sits on its condition variable. So
		 * the wheel comes back at the boot id, nobody switches it,
		 * and it stays locked until the daemon is restarted. That was
		 * the whole of 0.1.17's replug fix, undone for -w by a tick
		 * that returns early when threaded.
		 */
		if (h->dev != NULL && mono_ms() >= h->next_scan_ms) {
			io_service_t svc;

			h->next_scan_ms = mono_ms() + RESCAN_MS;
			svc = t150_usb_find(h->wheel->vid, h->wheel->pid);
			if (svc != IO_OBJECT_NULL) {
				IOObjectRelease(svc);
				open_owed_input(h);
			} else {
				drop_device(h);
				if (h->verbose)
					daemon_log("the wheel "
					    "left the bus\n");
			}
		}

		/*
		 * Look for the wheel on this thread too, for the same reason
		 * the poll thread used to: a replug leaves it at the boot id
		 * and nothing else will go looking.
		 */
		if (h->dev == NULL) {
			if (mono_ms() >= h->next_scan_ms) {
				h->next_scan_ms = mono_ms() + RESCAN_MS;
				(void)acquire(h);
			}
			if (h->dev == NULL) {
				/* Nowhere to put them. */
				pthread_mutex_lock(&h->mtx);
				t150_wq_clear(&h->q);
				pthread_mutex_unlock(&h->mtx);
				continue;
			}
		}

		while (queue_pop(h, &p)) {
			IOReturn r = raw_write(h, p.buf, p.len);

			if (r != kIOReturnSuccess) {
				if (h->verbose && !h->write_failed_said)
					daemon_log("SetReport "
					    "failed: 0x%08x\n",
					    (unsigned int)r);
				h->write_failed_said = 1;
				/*
				 * Not counted as refused. Taking the wheel
				 * again stops every slot, so a stop among
				 * these is as good as made, and the watchdog
				 * can still give a game that was only quiet
				 * its forces back.
				 */
				if (means_removed(r)) {
					drop_device(h);
					h->next_scan_ms = mono_ms() + RESCAN_MS;
					queue_done(h);
					break;
				}
				/*
				 * The wheel is still there and refused this
				 * packet, which was answered 0 when it was
				 * queued. Count it.
				 *
				 * A count rather than a flag, because a flag
				 * has to be consumed to be read and every
				 * reader then takes it from the others: with
				 * one, a refusal landing while the safe state
				 * was still pushing its stops was swallowed by
				 * the next push and hid_drain saw nothing, so
				 * the safe state forgot a slot the wheel was
				 * still rendering. That is the fault the drain
				 * exists to prevent, reintroduced by the way
				 * it was told about.
				 *
				 * Nobody consumes this. The session keeps its
				 * own copy and reconciles, exactly as it does
				 * with the epoch beside it. The rev lights are
				 * counted apart, since a light is not a force.
				 */
				if (h->be != NULL) {
					if (h->wheel->leds != NULL &&
					    t150_classic_is_leds(p.buf,
					    p.len))
						h->be->leds_lost++;
					else
						h->be->lost++;
				}
			} else {
				/*
				 * A write that worked makes the next failure
				 * news again.
				 */
				h->write_failed_said = 0;
			}
			nap_ms(h->gap_ms);
			queue_done(h);
		}
	}
	leave_wheel(h);

	pthread_mutex_lock(&h->mtx);
	h->ended = 1;
	pthread_mutex_unlock(&h->mtx);

	return NULL;
}

/*
 * Whether the writer has a backlog, which is the emitter's cue that an early
 * pass costs nothing: the packets it builds go out next rather than behind a
 * queue that is already longer than the wheel can drain. A packet in flight
 * does not count, because the pass this allows is exactly the one that should
 * be building the next packet while the wheel takes that one.
 *
 * Answered from the queue alone. Whether the wheel is actually there is the
 * writer's business and h->dev is the writer's to read, which is the whole of
 * how this file stays thread safe. It does not change the answer either: with
 * a writer, a packet handed over while the wheel is away is dropped by the
 * thread that owns that decision, exactly as it is today.
 *
 * The threaded test is not the wiring test, which is the NULL hook: this
 * function is not reachable without a writer. It is here because the queue and
 * its mutex are only initialised when there is one, and reading them otherwise
 * would be reading an uninitialised pthread_mutex_t.
 */
static int
hid_idle(void *priv)
{
	struct hid_be *h = priv;
	int empty;

	if (!h->threaded)
		return 0;

	pthread_mutex_lock(&h->mtx);
	empty = t150_wq_depth(&h->q) == 0;
	pthread_mutex_unlock(&h->mtx);

	return empty;
}

/*
 * Wait for the writer to have nothing left, or at the end to have ended, and
 * give up once it has got nowhere for limit_ms.
 *
 * That is against a wheel that has stopped taking packets, not against one
 * that is merely slow, so any progress buys the whole of it again. A fixed
 * wall clock got that wrong: -g pauses the writer after every packet, and at
 * its ceiling of 20 ms a safe state's own stops need more than DRAIN_MS of gap
 * alone, so every one of them landed and the drain reported failure anyway.
 * The session then held every slot owed and stayed armed, and did the same
 * thing again on the next watchdog, for ever.
 *
 * Only whether it emptied. Whether anything in it was refused is the backend's
 * lost count, which the caller reads for itself: answering both here meant
 * consuming something to answer the second, and whatever this consumed was
 * taken from hid_write.
 */
static int
writer_wait(struct hid_be *h, int to_end, unsigned int limit_ms)
{
	unsigned int left, last = UINT_MAX;
	uint64_t deadline = 0;
	int done;

	pthread_cond_signal(&h->cv);

	for (;;) {
		pthread_mutex_lock(&h->mtx);
		left = t150_wq_depth(&h->q);
		done = to_end ? h->ended : left == 0 && !h->inflight;
		pthread_mutex_unlock(&h->mtx);
		if (done)
			return 0;
		if (left < last) {
			last = left;
			deadline = mono_ms() + limit_ms;
		}
		if (mono_ms() >= deadline)
			return -1;
		nap_ms(1);
	}
}

/*
 * Wait for the wheel to have been told everything, and say whether it took it.
 *
 * See the drain hook in t150d.h for why this exists. In short: with a writer
 * a 0 from hid_write means queued, and the safe state needs delivered before
 * it may forget a slot. Nothing else calls this, so the wait is only ever paid
 * on the path where a wrong answer leaves a wheel pulling.
 */
static int
hid_drain(void *priv)
{
	struct hid_be *h = priv;

	return h->threaded ? writer_wait(h, 0, DRAIN_MS) : 0;
}

/* Queue it, and never block the caller. */
static int
queue_push(struct hid_be *h, const uint8_t *buf, size_t len)
{
	unsigned int was;
	int r, first;

	pthread_mutex_lock(&h->mtx);
	/* Built for a wheel that has gone: see writer. */
	if (h->swap_pending) {
		pthread_mutex_unlock(&h->mtx);
		return -1;
	}
	was = h->q.dropped;
	r = t150_wq_push(&h->q, buf, len);
	first = was == 0 && h->q.dropped != 0;
	pthread_mutex_unlock(&h->mtx);
	if (r != 0) {
		/*
		 * The first refusal, when it happens. The totals go out at
		 * close, and a report is copied off a machine while the daemon
		 * is still running, so a session that spent its whole length
		 * with a full queue read exactly like one that never refused a
		 * packet. After coalescing, full means the wheel has stopped
		 * taking writes rather than that it is merely behind, which is
		 * the difference between a wheel that feels late and a wheel
		 * that has stopped, and nothing in a running log could say it.
		 *
		 * Read off the queue's own counter, under the queue's own
		 * lock, and by comparison rather than against a value, because
		 * t150_wq_push also refuses a packet it cannot represent and
		 * that one does not move the counter. A flag of ours would be
		 * set by this thread and want clearing by the writer, and the
		 * whole of this file's thread safety is that the two never
		 * touch the same thing.
		 */
		if (h->verbose && first)
			daemon_log("the writer's queue is full, "
			    "the wheel has stopped taking writes\n");
		return r;
	}
	pthread_cond_signal(&h->cv);

	return 0;
}

static int
hid_write(void *priv, const uint8_t *buf, size_t len)
{
	struct hid_be *h = priv;
	IOReturn r;

	if (len == 0)
		return 0;

	/*
	 * With a writer, this returns the moment the bytes are copied. That
	 * is the whole fix: the daemon goes straight back to its socket and
	 * the game's next frame is answered without waiting for USB.
	 */
	/*
	 * About the packet it was handed, and about nothing else.
	 *
	 * Reporting an earlier packet's refusal here was wrong twice over. It
	 * made every other kind of write pay for the first one's fault, since
	 * a gain, a range or an autocenter has no dirty flag to bring it back.
	 * And it made this answer a lie about the packet it did take: a
	 * flush_slot that gets a non-zero stops the set there, so the wheel
	 * received a bare ff_first with no update and no commit behind it,
	 * which is the one sequence that file says is never sent.
	 *
	 * The refusal travels by the lost count instead, which nothing
	 * consumes.
	 */
	if (h->threaded)
		return queue_push(h, buf, len);

	if (h->swap_hold)
		return -1;

	if (h->dev == NULL) {
		const struct t150_wheel *was = h->wheel;
		uint64_t now = mono_ms();

		/* Rate limited, so a busy game cannot turn this into a spin. */
		if (now < h->next_scan_ms)
			return -1;
		h->next_scan_ms = now + RESCAN_MS;
		if (acquire(h) != 0)
			return -1;
		/*
		 * Not to a different wheel. The packet was built for the one
		 * that went away, and so may the rest of what the session is
		 * writing be: a safe state's autocentre is two packets written
		 * whatever the first one's answer. So nothing goes until the
		 * next tick, see swap_hold.
		 */
		if (h->wheel != was) {
			h->swap_hold = 1;
			return -1;
		}
	}

	r = raw_write(h, buf, len);
	if (r != kIOReturnSuccess) {
		if (h->verbose && !h->write_failed_said)
			daemon_log("SetReport failed: 0x%08x\n",
			    (unsigned int)r);
		h->write_failed_said = 1;
		/*
		 * Only let go of the wheel when the error says it has gone.
		 * Dropping on any failure meant one transient refusal took
		 * the device away, and every packet after it in the same
		 * burst then failed on the rescan timer without being tried:
		 * a safe state that lost its first packet lost all of them,
		 * on a wheel that was still attached and still pushing.
		 */
		if (means_removed(r)) {
			drop_device(h);
			h->next_scan_ms = mono_ms() + RESCAN_MS;
		}
		return -1;
	}

	/* A write that worked makes the next failure news again. */
	h->write_failed_said = 0;

	/*
	 * An optional pause between packets. probe_setreport has always left
	 * 20 ms between its writes with a comment saying the wheel drops back
	 * to back settings packets, and every successful run through the HID
	 * path has therefore had that pause. Nothing has ever tested whether
	 * it is needed, and the interrupt OUT path works with none, so the
	 * default here is none: a floor on the write rate would cap effect
	 * updates far below what force feedback wants. -g exists to put it
	 * back if a real wheel says otherwise.
	 */
	nap_ms(h->gap_ms);

	return 0;
}

/*
 * Notice the wheel has gone, and look for it again, on the daemon's clock
 * rather than only when something wants to write.
 *
 * A replug is exactly the case where nothing wants to write: the watchdog has
 * fired, the session has cleared every slot, the tick emits nothing and a
 * keepalive writes nothing at all. So a rescan that only runs when a write
 * fails never runs.
 *
 * Noticing has to happen here too, and the first version of this got that
 * wrong. It returned as soon as h->dev was non-NULL, which reads as "we have
 * a wheel, nothing to do", and h->dev is only cleared by a write that fails.
 * With no writes there was nothing to clear it, so the handle stayed a
 * pointer to a wheel that had been unplugged minutes ago and this returned
 * at its first line forever. The scan was fixed and the detection was left
 * where it had always been.
 *
 * The presence test is a registry match by vendor and product id, the same
 * one the boot switch uses. It needs no run loop and no open device, unlike
 * asking the HID manager, which would have to be scheduled and pumped.
 */
static void
hid_tick(void *priv, uint64_t now_ms)
{
	struct hid_be *h = priv;
	io_service_t svc;

	(void)now_ms;	/* the backend keeps its own monotonic clock */

	/*
	 * A wheel the writer found is adopted here, on the session's thread,
	 * which ticks next and starts again for it. See writer.
	 */
	if (h->writer) {
		pthread_mutex_lock(&h->mtx);
		if (h->swap_pending) {
			if (h->be != NULL) {
				h->be->wheel = h->proposed;
				h->be->epoch++;
			}
			h->swap_pending = 0;
		}
		pthread_mutex_unlock(&h->mtx);
	}

	/*
	 * The session ticks next and reconciles with the wheel and epoch a swap
	 * moved, so what it writes from here on is built for the wheel there
	 * is.
	 */
	h->swap_hold = 0;

	/*
	 * The writer owns the device when there is one, and does this same
	 * presence check itself on its own clock. Two threads asking IOKit
	 * about the same device is harmless; two threads acquiring and
	 * dropping it is not, and this file's rule is that the writer is the
	 * only one that touches it.
	 */
	if (h->threaded)
		return;

	if (mono_ms() < h->next_scan_ms)
		return;
	h->next_scan_ms = mono_ms() + RESCAN_MS;

	if (h->dev == NULL) {
		(void)acquire(h);
		return;
	}

	/* Still on the bus: keep it, and say nothing. */
	svc = t150_usb_find(h->wheel->vid, h->wheel->pid);
	if (svc != IO_OBJECT_NULL) {
		IOObjectRelease(svc);
		open_owed_input(h);
		return;
	}

	/*
	 * Gone, and nobody had written to it to find out. Let go now so the
	 * next tick can look for it properly, rather than waiting for a game
	 * that has already given up to try again.
	 */
	drop_device(h);
	if (h->verbose)
		daemon_log("the wheel left the bus\n");
}

static void
hid_close(void *priv)
{
	struct hid_be *h = priv;

	if (h == NULL)
		return;

	/*
	 * Let the writer finish what it has before the device goes. The
	 * safe state is the last thing the session writes, and it is the one
	 * burst that must not be thrown away: a wheel left holding a force
	 * pulls on somebody's hands.
	 */
	if (h->threaded) {
		pthread_mutex_lock(&h->mtx);
		h->stop = 1;
		pthread_mutex_unlock(&h->mtx);
		/*
		 * Not for ever, since whoever asked the daemon to end may be
		 * waiting for it. The writer still uses all of this then, so
		 * it is left for the end of the process, which ends the
		 * writer and the write it is in as well.
		 */
		if (writer_wait(h, 1, CLOSE_MS) != 0) {
			if (h->verbose)
				daemon_log("the wheel takes nothing any more, "
				    "leaving it as it is\n");
			return;
		}
		(void)pthread_join(h->thread, NULL);
		/*
		 * Merged packets are the queue working: the daemon builds
		 * faster than the wheel takes and the newer value replaced
		 * one the wheel was never going to render. Refused packets
		 * are the queue failing, and after coalescing that means a
		 * hundred and twenty eight distinct packets were already
		 * waiting. Each refusal went back to the session as a failed
		 * write, so the effect was owed again rather than lost.
		 */
		if (h->verbose)
			daemon_log("the writer merged %u packet(s) "
			    "into fresher ones and refused %u\n",
			    h->q.merged, h->q.dropped);
		(void)pthread_cond_destroy(&h->cv);
		(void)pthread_mutex_destroy(&h->mtx);
	} else if (!h->writer) {
		leave_wheel(h);
	}

	drop_device(h);
	if (h->mgr != NULL) {
		(void)IOHIDManagerClose(h->mgr, kIOHIDOptionsTypeNone);
		CFRelease(h->mgr);
	}
	free(h);
}

int
t150_backend_hid(struct t150_backend *be,
    const struct t150_wheel *const *wheels, size_t nwheels,
    unsigned int gap_ms, int verbose, int threaded, uint32_t autocenter)
{
	struct hid_be *h;
	size_t i;

	if (wheels == NULL || nwheels == 0 || nwheels > WHEELS_MAX)
		return -1;
	for (i = 0; i < nwheels; i++)
		if (wheels[i] == NULL)
			return -1;
	if ((h = calloc(1, sizeof(*h))) == NULL)
		return -1;

	/*
	 * All before the first acquire, which reads them. The session is
	 * given a wheel until one is found, so it always has one.
	 */
	h->wheels = wheels;
	h->nwheels = nwheels;
	h->wheel = wheels[0];
	be->wheel = h->wheel;
	/*
	 * Not any outcome, so the first of every kind is said. calloc's 0
	 * would have been T150_BOOT_SENT and would have eaten the one line
	 * here that most wants saying.
	 */
	for (i = 0; i < WHEELS_MAX; i++)
		h->last_boot[i] = -1;
	h->gap_ms = gap_ms;
	h->retry_ms = ACQ_RETRY_MS;
	be->autocenter = autocenter;
	h->verbose = verbose;
	/* Wired before the first acquire, which bumps the epoch itself. */
	h->be = be;
	be->epoch = 0;
	be->lost = 0;
	be->leds_lost = 0;

	h->mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
	if (h->mgr == NULL) {
		free(h);
		return -1;
	}
	if (IOHIDManagerOpen(h->mgr, kIOHIDOptionsTypeNone) !=
	    kIOReturnSuccess) {
		CFRelease(h->mgr);
		free(h);
		return -1;
	}

	/*
	 * Not an error if the wheel is absent now. A daemon started before
	 * the wheel is plugged in, or before t150boot has switched it out of
	 * boot mode, has to wait rather than give up.
	 */
	if (acquire(h) != 0 && verbose)
		daemon_log("no wheel yet, will keep looking\n");

	if (threaded) {
		/*
		 * Unwound by hand rather than by hid_close, which only knows
		 * to take these down once h->threaded says a writer exists,
		 * and that is not set until the thread is really running.
		 */
		t150_wq_init(&h->q);
		/*
		 * The first acquire ran on this thread, before the writer, and
		 * set be->wheel itself. The queue learns which wheel its
		 * packets are for here, and from the writer's start on every
		 * wheel found is proposed instead.
		 */
		t150_wq_classic(&h->q, h->wheel->host_mixer);
		h->writer = 1;
		if (pthread_mutex_init(&h->mtx, NULL) != 0) {
			hid_close(h);
			return -1;
		}
		if (pthread_cond_init(&h->cv, NULL) != 0) {
			(void)pthread_mutex_destroy(&h->mtx);
			hid_close(h);
			return -1;
		}
		if (pthread_create(&h->thread, NULL, writer_main, h) != 0) {
			(void)pthread_cond_destroy(&h->cv);
			(void)pthread_mutex_destroy(&h->mtx);
			hid_close(h);
			return -1;
		}
		h->threaded = 1;
	} else {
		h->retry_ms = ACQ_RETRY_SERVING_MS;
	}

	be->name = threaded ? "macOS HID, threaded" : "macOS HID";
	be->write = hid_write;
	be->tick = hid_tick;
	/*
	 * Only with a writer, because a NULL hook is what the contract in
	 * t150d.h makes mean "cannot answer", and this backend without -w
	 * writes on the caller's thread like any other that leaves it NULL.
	 */
	be->idle = threaded ? hid_idle : NULL;
	/*
	 * Same rule as idle: only a backend that answers before the wheel has
	 * the packet owes anyone a way to wait for it. Without a writer a
	 * write already means written.
	 */
	be->drain = threaded ? hid_drain : NULL;
	be->close = hid_close;
	be->priv = h;

	return 0;
}
