/*
 * proxy_check - what the proxy says to the daemon while a game plays.
 *
 * It links the proxy's own sources and stands in for what is on either side
 * of them: a DirectInput device below, and a daemon on a thread, which takes
 * the proxy's connection on the loopback, writes down every frame and answers
 * what the test told it to. A test is then what a game does and what the
 * daemon heard of it.
 *
 * This runs on Windows, in CI. It cannot prove anything about a wheel.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <winsock2.h>
#include <ws2tcpip.h>

#include <stdio.h>
#include <string.h>

#include "proxy.h"

/* What DllMain calls, and has no header to say so. */
void	t150_client_init_lock(void);
void	t150_device_init_lock(void);
void	t150_effect_init_lock(void);

#define TOKEN		"0123456789abcdef0123456789abcdef"

static int failures;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

/* The daemon. */

static CRITICAL_SECTION d_lock;		/* over everything below */
static char d_heard[4096];		/* the frames since the last look */
static uint8_t d_refuse;		/* this op is answered an error */
static int d_refuse_err;		/* and this one */
static uint8_t d_slow;			/* and this one is answered late */
static int d_refuse_slot = -1;		/* an upload to this is refused once */
static uint8_t d_loaded[T150_SLOT_MAX][T150_PROTO_EFFECT_LEN];
static uint8_t d_known[T150_SLOT_MAX];	/* and whether anything is in there */
static SOCKET d_client = INVALID_SOCKET;
static SOCKET d_listen = INVALID_SOCKET;
static HANDLE d_thread;
/* Room is left for the endings the tests add to it. */
static char d_endpoint[MAX_PATH - 16];

static void
d_say(const char *fmt, ...)
{
	size_t n = strlen(d_heard);
	va_list ap;

	va_start(ap, fmt);
	(void)vsnprintf(d_heard + n, sizeof(d_heard) - n, fmt, ap);
	va_end(ap);
}

/*
 * One frame, in words. An upload of what the slot holds already is left out:
 * the proxy may skip one for 50 ms, so whether it goes depends on the clock.
 */
static void
d_note(uint8_t op, const uint8_t *p)
{
	size_t i;

	switch (op) {
	case T150_OP_KEEPALIVE:
		break;
	case T150_OP_HELLO:
		d_say("hello, ");
		break;
	case T150_OP_EFFECT_UPLOAD:
		i = p[1];
		if (d_known[i] && memcmp(d_loaded[i], p,
		    T150_PROTO_EFFECT_LEN) == 0)
			break;
		memcpy(d_loaded[i], p, T150_PROTO_EFFECT_LEN);
		d_known[i] = 1;
		d_say("upload %u, ", p[1]);
		break;
	case T150_OP_EFFECT_START:
		d_say("start %u x%u, ", p[0], p[1]);
		break;
	case T150_OP_EFFECT_STOP:
		d_say("stop %u, ", p[0]);
		break;
	case T150_OP_EFFECT_DESTROY:
		d_known[p[0]] = 0;
		d_say("destroy %u, ", p[0]);
		break;
	case T150_OP_RESET:
		memset(d_known, 0, sizeof(d_known));
		d_say("reset, ");
		break;
	case T150_OP_STOP_ALL:
		d_say("stop all, ");
		break;
	case T150_OP_SET_GAIN:
		d_say("gain, ");
		break;
	case T150_OP_SET_AUTOCENTER:
		d_say("autocenter, ");
		break;
	default:
		d_say("op %u, ", op);
		break;
	}
}

static int
d_read(SOCKET s, uint8_t *buf, size_t len)
{
	size_t off;
	int r;

	for (off = 0; off < len; off += (size_t)r)
		if ((r = recv(s, (char *)buf + off, (int)(len - off), 0)) <= 0)
			return -1;

	return 0;
}

static void
d_serve(SOCKET s)
{
	uint8_t buf[T150_PROTO_HDR_LEN + T150_PROTO_MAX_PAYLOAD];
	struct t150_proto_hdr hdr;
	size_t n;
	int refuse, slow;

	for (;;) {
		if (d_read(s, buf, T150_PROTO_HDR_LEN) != 0 ||
		    t150_proto_unpack_hdr(buf, T150_PROTO_HDR_LEN, &hdr) != 0 ||
		    hdr.length > T150_PROTO_MAX_PAYLOAD ||
		    d_read(s, buf, hdr.length) != 0)
			return;

		EnterCriticalSection(&d_lock);
		d_note(hdr.op, buf);
		refuse = d_refuse != 0 && hdr.op == d_refuse ?
		    d_refuse_err :
		    hdr.op == T150_OP_EFFECT_START && !d_known[buf[0]] ?
		    T150_ERR_BAD_SLOT : 0;
		if (hdr.op == T150_OP_EFFECT_UPLOAD &&
		    buf[1] == d_refuse_slot) {
			d_refuse_slot = -1;
			refuse = T150_ERR_DEVICE_IO;
		}
		slow = d_slow != 0 && hdr.op == d_slow;
		LeaveCriticalSection(&d_lock);
		if (slow)
			Sleep(100);

		hdr.op = refuse ? T150_OP_ERROR : T150_OP_OK;
		hdr.length = refuse ? 2 : 0;
		n = t150_proto_pack_hdr(buf, sizeof(buf), &hdr);
		if (refuse) {
			buf[n++] = (uint8_t)refuse;
			buf[n++] = 0;
		}
		if (send(s, (const char *)buf, (int)n, 0) != (int)n)
			return;
	}
}

static DWORD WINAPI
d_main(LPVOID arg)
{
	SOCKET lfd = d_listen, s;

	(void)arg;
	while ((s = accept(lfd, NULL, NULL)) != INVALID_SOCKET) {
		EnterCriticalSection(&d_lock);
		d_client = s;
		LeaveCriticalSection(&d_lock);
		d_serve(s);
		EnterCriticalSection(&d_lock);
		(void)closesocket(d_client);
		d_client = INVALID_SOCKET;
		LeaveCriticalSection(&d_lock);
	}

	return 0;
}

/* A new daemon knows nothing of the one before, as a restarted one does. */
static int
d_start(void)
{
	struct sockaddr_in sa;
	int len = sizeof(sa);
	FILE *fp;

	memset(d_known, 0, sizeof(d_known));
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if ((d_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) ==
	    INVALID_SOCKET ||
	    bind(d_listen, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
	    listen(d_listen, 1) != 0 ||
	    getsockname(d_listen, (struct sockaddr *)&sa, &len) != 0 ||
	    (fp = fopen(d_endpoint, "w")) == NULL)
		return -1;
	(void)fprintf(fp, "%u\n%s\n", ntohs(sa.sin_port), TOKEN);
	(void)fclose(fp);

	d_thread = CreateThread(NULL, 0, d_main, NULL, 0, NULL);

	return d_thread != NULL ? 0 : -1;
}

static void
d_stop(void)
{
	(void)closesocket(d_listen);
	EnterCriticalSection(&d_lock);
	if (d_client != INVALID_SOCKET)
		(void)shutdown(d_client, SD_BOTH);
	LeaveCriticalSection(&d_lock);
	(void)WaitForSingleObject(d_thread, INFINITE);
	(void)CloseHandle(d_thread);
}

/*
 * What the daemon heard since the last time this was asked. The proxy may
 * still be saying it, so it has half a second for that.
 */
static void
heard(const char *what, const char *want)
{
	ULONGLONG until = GetTickCount64() + 500;
	size_t n, len = strlen(want);

	if (len > 0)
		len += 2;	/* the comma and space d_say ends with */
	for (;;) {
		EnterCriticalSection(&d_lock);
		if ((n = strlen(d_heard)) >= len || GetTickCount64() >= until)
			break;
		LeaveCriticalSection(&d_lock);
		Sleep(1);
	}
	if (n > 0)
		d_heard[n - 2] = '\0';	/* the last comma */
	if (strcmp(d_heard, want) != 0) {
		fprintf(stderr, "FAIL %s\n  want: %s\n  got:  %s\n", what,
		    want[0] == '\0' ? "(nothing)" : want,
		    d_heard[0] == '\0' ? "(nothing)" : d_heard);
		failures++;
	}
	d_heard[0] = '\0';
	LeaveCriticalSection(&d_lock);
}

/* Until the daemon has heard something, or half a second. */
static void
wait_heard(const char *what)
{
	ULONGLONG until = GetTickCount64() + 500;
	int found;

	do {
		Sleep(1);
		EnterCriticalSection(&d_lock);
		found = strstr(d_heard, what) != NULL;
		LeaveCriticalSection(&d_lock);
	} while (!found && GetTickCount64() < until);
}

static void
refuse_with(uint8_t op, int err)
{
	EnterCriticalSection(&d_lock);
	d_refuse = op;
	d_refuse_err = err;
	LeaveCriticalSection(&d_lock);
}

static void
refuse(uint8_t op)
{
	refuse_with(op, T150_ERR_DEVICE_IO);
}

/* The device below the proxy, which is Wine's in a bottle. */

struct inner {
	IDirectInputDevice8W	 iface;
	LONG			 refs;
	int			 acquired;
	HRESULT			 lost;	/* what a read answers without it */
};

static ULONG WINAPI
inner_AddRef(IDirectInputDevice8W *self)
{
	return (ULONG)++((struct inner *)self)->refs;
}

static ULONG WINAPI
inner_Release(IDirectInputDevice8W *self)
{
	struct inner *in = (struct inner *)self;

	if (--in->refs == 0)
		in->acquired = 0;

	return (ULONG)in->refs;
}

/* The ANSI name of the device, which is one object with the wide one. */
static HRESULT WINAPI
inner_QueryInterface(IDirectInputDevice8W *self, REFIID iid, void **out)
{
	(void)iid;
	(void)inner_AddRef(self);
	*out = self;

	return DI_OK;
}

static HRESULT WINAPI
inner_Acquire(IDirectInputDevice8W *self)
{
	struct inner *in = (struct inner *)self;

	if (in->acquired)
		return DI_NOEFFECT;
	in->acquired = 1;

	return DI_OK;
}

static HRESULT WINAPI
inner_Unacquire(IDirectInputDevice8W *self)
{
	struct inner *in = (struct inner *)self;

	if (!in->acquired)
		return DI_NOEFFECT;
	in->acquired = 0;

	return DI_OK;
}

static HRESULT WINAPI
inner_SetCooperativeLevel(IDirectInputDevice8W *self, HWND hwnd, DWORD flags)
{
	(void)self;
	(void)hwnd;
	(void)flags;

	return DI_OK;
}

static HRESULT WINAPI
inner_GetProperty(IDirectInputDevice8W *self, REFGUID prop,
    LPDIPROPHEADER hdr)
{
	(void)self;
	(void)prop;
	(void)hdr;

	return DIERR_OBJECTNOTFOUND;
}

static HRESULT WINAPI
inner_GetDeviceState(IDirectInputDevice8W *self, DWORD len, LPVOID data)
{
	if (!((struct inner *)self)->acquired)
		return ((struct inner *)self)->lost;
	memset(data, 0, len);

	return DI_OK;
}

static HRESULT WINAPI
inner_GetDeviceData(IDirectInputDevice8W *self, DWORD len,
    LPDIDEVICEOBJECTDATA data, LPDWORD inout, DWORD flags)
{
	(void)len;
	(void)data;
	(void)flags;
	if (!((struct inner *)self)->acquired)
		return ((struct inner *)self)->lost;
	*inout = 0;

	return DI_OK;
}

static HRESULT WINAPI
inner_Poll(IDirectInputDevice8W *self)
{
	return ((struct inner *)self)->acquired ? DI_NOEFFECT :
	    ((struct inner *)self)->lost;
}

static IDirectInputDevice8WVtbl inner_vtbl = {
	.QueryInterface = inner_QueryInterface,
	.AddRef = inner_AddRef,
	.Release = inner_Release,
	.Acquire = inner_Acquire,
	.Unacquire = inner_Unacquire,
	.SetCooperativeLevel = inner_SetCooperativeLevel,
	.GetProperty = inner_GetProperty,
	.GetDeviceState = inner_GetDeviceState,
	.GetDeviceData = inner_GetDeviceData,
	.Poll = inner_Poll
};
static struct inner inner = { { &inner_vtbl }, 0, 0, 0 };
static struct inner inner_other = { { &inner_vtbl }, 0, 0, 0 };

/* The game. */

static const GUID t150_product = { 0xb677044f, 0, 0, { 0 } };

/* The device a game gets. */
static IDirectInputDevice8W *
create(struct inner *in)
{
	void *out;

	in->refs = 1;
	in->acquired = 0;
	in->lost = DIERR_NOTACQUIRED;
	if (t150_device_wrap(&in->iface, 1, &t150_product, &out) != DI_OK) {
		fail("the stand-in wheel was not wrapped");
		exit(1);
	}

	return out;
}

/* And the one it drives its forces through, acquired for that. */
static IDirectInputDevice8W *
wheel(void)
{
	IDirectInputDevice8W *dev = create(&inner);

	(void)IDirectInputDevice8_SetCooperativeLevel(dev, NULL,
	    DISCL_EXCLUSIVE | DISCL_BACKGROUND);
	(void)IDirectInputDevice8_Acquire(dev);

	return dev;
}

/* A constant force on that device, of this strength and length. */
static IDirectInputEffect *
constant(IDirectInputDevice8W *dev, LONG magnitude, DWORD duration)
{
	DWORD axis = DIJOFS_X;
	LONG dir = 1;
	DICONSTANTFORCE cf = { magnitude };
	IDirectInputEffect *e = NULL;
	DIEFFECT p;

	memset(&p, 0, sizeof(p));
	p.dwSize = sizeof(p);
	p.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
	p.dwDuration = duration;
	p.dwGain = DI_FFNOMINALMAX;
	p.dwTriggerButton = DIEB_NOTRIGGER;
	p.cAxes = 1;
	p.rgdwAxes = &axis;
	p.rglDirection = &dir;
	p.cbTypeSpecificParams = sizeof(cf);
	p.lpvTypeSpecificParams = &cf;
	if (IDirectInputDevice8_CreateEffect(dev, &GUID_ConstantForce, &p, &e,
	    NULL) != DI_OK || e == NULL) {
		fail("a constant force could not be created");
		exit(1);
	}

	return e;
}

static HRESULT
set_level(IDirectInputEffect *e, LONG magnitude, DWORD flags)
{
	DICONSTANTFORCE cf = { magnitude };
	DIEFFECT p;

	memset(&p, 0, sizeof(p));
	p.dwSize = sizeof(p);
	p.cbTypeSpecificParams = sizeof(cf);
	p.lpvTypeSpecificParams = &cf;

	return IDirectInputEffect_SetParameters(e, &p,
	    DIEP_TYPESPECIFICPARAMS | flags);
}

static void
set_length(IDirectInputEffect *e, DWORD duration)
{
	DIEFFECT p;

	memset(&p, 0, sizeof(p));
	p.dwSize = sizeof(p);
	p.dwDuration = duration;
	(void)IDirectInputEffect_SetParameters(e, &p, DIEP_DURATION);
}

static void
command(IDirectInputDevice8W *dev, DWORD what)
{
	if (IDirectInputDevice8_SendForceFeedbackCommand(dev, what) != DI_OK)
		fail("a force feedback command was refused");
}

static DWORD
state(IDirectInputDevice8W *dev)
{
	DWORD st = 0;

	if (IDirectInputDevice8_GetForceFeedbackState(dev, &st) != DI_OK)
		fail("a device would not say its state");

	return st;
}

static int
playing(IDirectInputEffect *e)
{
	DWORD st = 0;

	if (IDirectInputEffect_GetEffectStatus(e, &st) != DI_OK)
		fail("an effect would not say its status");

	return (st & DIEGES_PLAYING) != 0;
}

/* Whether a new daemon has said hello and was given an effect after it. */
static int
d_taught(void)
{
	const char *hello;
	int r;

	EnterCriticalSection(&d_lock);
	r = (hello = strstr(d_heard, "hello")) != NULL &&
	    strstr(hello, "upload") != NULL;
	LeaveCriticalSection(&d_lock);

	return r;
}

/*
 * A daemon started again under the game, which goes on setting this force
 * until the proxy has found the new one. Not until that is answered DI_OK: for
 * a moment it is without the daemon being asked.
 */
static void
d_again(IDirectInputEffect *e)
{
	ULONGLONG until = GetTickCount64() + 5000;

	if (d_start() != 0) {
		fail("the stand-in daemon did not start again");
		return;
	}
	while ((void)IDirectInputEffect_Download(e), !d_taught() &&
	    GetTickCount64() < until)
		Sleep(20);
}

static void
d_restart(IDirectInputEffect *e)
{
	d_stop();
	d_again(e);
}

/* The life of a force: created, started, changed, stopped and let go. */
static void
test_a_force(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);

	heard("a force is loaded when it is created", "upload 0");
	(void)IDirectInputEffect_Start(e, 2, 0);
	heard("a start carries its count", "start 0 x2");
	if (!playing(e))
		fail("a started force is not playing");
	(void)set_level(e, 6000, 0);
	heard("a new level is uploaded and not started again", "upload 0");
	(void)set_level(e, 7000, DIEP_START);
	heard("with DIEP_START it is", "upload 0, start 0 x1");
	(void)IDirectInputEffect_Stop(e);
	heard("a stop is said", "stop 0");
	if (playing(e))
		fail("a stopped force is playing");
	(void)IDirectInputEffect_Release(e);
	heard("a force let go is released", "destroy 0");
	(void)IDirectInputDevice8_Release(dev);
}

/* A force with a length of its own ends, unless it is to repeat for ever. */
static void
test_repeats(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, 1000);

	(void)IDirectInputEffect_Start(e, 3, 0);
	Sleep(50);
	if (playing(e))
		fail("three passes of a millisecond are still playing");
	(void)IDirectInputEffect_Start(e, 300, 0);
	(void)IDirectInputEffect_Start(e, INFINITE, 0);
	Sleep(400);
	if (!playing(e))
		fail("a force repeated for ever has ended");
	heard("only a repeat for ever says so",
	    "upload 0, start 0 x3, start 0 x254, start 0 x255");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/* A pause stops what plays, and a continue starts that and nothing else. */
static void
test_a_pause(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *a = constant(dev, 5000, INFINITE);
	IDirectInputEffect *b = constant(dev, 6000, INFINITE);

	(void)IDirectInputEffect_Start(b, 1, 0);
	heard("two forces, one started", "upload 0, upload 1, start 1 x1");
	command(dev, DISFFC_PAUSE);
	command(dev, DISFFC_PAUSE);
	heard("a pause, said twice", "stop all, stop all");
	if (!(state(dev) & DIGFFS_PAUSED))
		fail("a paused device does not say so");
	command(dev, DISFFC_CONTINUE);
	heard("a continue starts what was playing", "start 1 x1");

	command(dev, DISFFC_PAUSE);
	(void)IDirectInputEffect_Start(a, 1, 0);
	heard("a start during a pause plays", "stop all, start 0 x1");
	if (state(dev) & (DIGFFS_PAUSED | DIGFFS_STOPPED))
		fail("a device that plays after a pause says it is paused");
	command(dev, DISFFC_CONTINUE);
	heard("and the continue still brings back the other", "start 1 x1");

	/* One the game starts again itself is not the continue's any more. */
	command(dev, DISFFC_PAUSE);
	(void)IDirectInputEffect_Start(b, 3, 0);
	command(dev, DISFFC_CONTINUE);
	heard("one started again during a pause is not started twice",
	    "stop all, start 1 x3, start 0 x1");
	command(dev, DISFFC_PAUSE);
	refuse(T150_OP_EFFECT_START);
	(void)IDirectInputEffect_Start(b, 3, 0);
	refuse(0);
	command(dev, DISFFC_CONTINUE);
	set_level(b, 6500, 0);
	heard("nor is one refused then, once the continue has started it",
	    "stop all, start 1 x3, start 0 x1, start 1 x3, upload 1");
	(void)IDirectInputEffect_Release(a);
	(void)IDirectInputEffect_Release(b);
	(void)IDirectInputDevice8_Release(dev);
	heard("both are released", "destroy 0, destroy 1");
}

/*
 * Unacquiring the wheel stops its forces, and unacquiring another object for
 * the same wheel, one that never was acquired or only reads, does not.
 */
static void
test_unacquire(void)
{
	IDirectInputDevice8W *dev = wheel(), *other;
	IDirectInputEffect *e = constant(dev, 5000, INFINITE), *f;

	(void)IDirectInputEffect_Start(e, 1, 0);
	other = create(&inner_other);
	(void)IDirectInputDevice8_Unacquire(other);
	(void)IDirectInputDevice8_SetCooperativeLevel(other, NULL,
	    DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
	(void)IDirectInputDevice8_Acquire(other);
	(void)IDirectInputDevice8_Unacquire(other);
	(void)IDirectInputDevice8_Release(other);
	heard("another object of the wheel leaves its force alone",
	    "upload 0, start 0 x1");
	if (!playing(e))
		fail("a force ended with another object of the wheel");

	(void)IDirectInputDevice8_Unacquire(dev);
	heard("unacquiring the wheel stops it", "reset");
	if (playing(e))
		fail("a force plays on an unacquired wheel");
	(void)IDirectInputDevice8_Unacquire(dev);
	heard("and that is said once", "");

	/* A frame on another thread may start it once more after that. */
	(void)IDirectInputEffect_Start(e, 1, 0);
	(void)IDirectInputDevice8_Unacquire(dev);
	heard("a force started since then is stopped",
	    "upload 0, start 0 x1, stop 0");
	(void)IDirectInputEffect_Start(e, 1, 0);
	command(dev, DISFFC_PAUSE);
	(void)IDirectInputDevice8_Unacquire(dev);
	command(dev, DISFFC_CONTINUE);
	heard("and one that is paused does not come back",
	    "start 0 x1, stop all, stop 0");

	/* Which leaves the forces of the object that holds the wheel alone. */
	(void)IDirectInputDevice8_Acquire(dev);
	(void)IDirectInputEffect_Start(e, 1, 0);
	other = create(&inner_other);
	f = constant(other, 6000, INFINITE);
	(void)IDirectInputEffect_Start(f, 1, 0);
	(void)IDirectInputDevice8_Release(other);
	heard("one released without having had the wheel stops its own",
	    "start 0 x1, upload 1, start 1 x1, stop 1");
	if (!playing(e) || playing(f))
		fail("the wrong force ended with another object of the wheel");
	(void)IDirectInputEffect_Release(f);
	(void)IDirectInputDevice8_Unacquire(dev);
	heard("and the wheel's own go with it", "destroy 1, reset");

	/* It said it only reads, and has a force all the same. */
	(void)IDirectInputDevice8_SetCooperativeLevel(dev, NULL,
	    DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
	(void)IDirectInputDevice8_Acquire(dev);
	(void)IDirectInputEffect_Start(e, 1, 0);
	(void)IDirectInputDevice8_Unacquire(dev);
	heard("a force is stopped whatever the wheel was acquired for",
	    "upload 0, start 0 x1, reset");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/* The builtin takes the wheel from the game, and the game finds out. */
static void
taken(IDirectInputDevice8W *dev, int how)
{
	DWORD n = 0;
	DIJOYSTATE2 js;

	inner.acquired = 0;
	if ((how == 0 ? IDirectInputDevice8_GetDeviceState(dev, sizeof(js),
	    &js) : how == 1 ? IDirectInputDevice8_Poll(dev) :
	    IDirectInputDevice8_GetDeviceData(dev, sizeof(DIDEVICEOBJECTDATA),
	    NULL, &n, 0)) != inner.lost)
		fail("a read of a wheel that was taken was not refused");
	(void)IDirectInputDevice8_Poll(dev);
}

/*
 * A game that lost the foreground lost the wheel with it, and nothing moves
 * until it has it back. Then what it plays by that time does. One that was
 * unplugged is the daemon's to put back.
 */
static void
test_a_wheel_taken(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *a = constant(dev, 5000, INFINITE);
	IDirectInputEffect *b = constant(dev, 6000, INFINITE);
	int how;

	(void)IDirectInputEffect_Start(a, 1, 0);
	heard("two forces, one started", "upload 0, upload 1, start 0 x1");
	for (how = 0; how < 3; how++) {
		taken(dev, how);
		(void)set_level(a, 5001 + how, 0);
		(void)IDirectInputEffect_Start(b, 2, 0);
		heard("a wheel that was taken is still",
		    "stop all, upload 0");
		(void)IDirectInputDevice8_Acquire(dev);
		(void)IDirectInputDevice8_Acquire(dev);
		heard("and moves again once the game has it",
		    "start 0 x1, start 1 x2");
	}

	/* A read that works says as much as an Acquire does. */
	taken(dev, 1);
	inner.acquired = 1;
	(void)IDirectInputDevice8_Poll(dev);
	heard("a wheel that can be read is back",
	    "stop all, start 0 x1, start 1 x2");

	inner.lost = DIERR_INPUTLOST;
	taken(dev, 0);
	(void)IDirectInputDevice8_Acquire(dev);
	heard("a wheel unplugged is left to the daemon", "");
	inner.lost = DIERR_NOTACQUIRED;

	/* Its own Unacquire still ends the forces, and holds nothing back. */
	taken(dev, 0);
	(void)IDirectInputDevice8_Unacquire(dev);
	(void)IDirectInputDevice8_Acquire(dev);
	heard("a wheel taken and then let go of", "stop all, reset");
	(void)IDirectInputEffect_Start(a, 1, 0);
	heard("plays what is started next", "upload 0, start 0 x1");

	/* Nor does one that is released while it is away, effects or not. */
	taken(dev, 0);
	(void)IDirectInputDevice8_Release(dev);
	heard("a wheel taken and then released", "stop all, reset");
	(void)IDirectInputEffect_Release(a);
	(void)IDirectInputEffect_Release(b);
	dev = wheel();
	taken(dev, 0);
	(void)IDirectInputDevice8_Release(dev);
	dev = create(&inner);
	a = constant(dev, 7000, INFINITE);
	(void)IDirectInputEffect_Start(a, 1, 0);
	heard("leaves the next one its forces",
	    "destroy 0, destroy 1, stop all, upload 0, start 0 x1");
	(void)IDirectInputEffect_Release(a);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/*
 * The hold is the lost wheel's own. Another object that lost it too, and only
 * looks at it, does not end the hold by letting go, and the hold does end when
 * the wheel comes back to an object that only looks at it by then.
 */
static void
test_whose_wheel_was_taken(void)
{
	IDirectInputDevice8W *dev = wheel(), *other;
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);
	int release;

	(void)IDirectInputEffect_Start(e, 1, 0);
	heard("a force", "upload 0, start 0 x1");
	for (release = 0; release < 2; release++) {
		other = create(&inner_other);
		(void)IDirectInputDevice8_SetCooperativeLevel(other, NULL,
		    DISCL_NONEXCLUSIVE | DISCL_FOREGROUND);
		(void)IDirectInputDevice8_Acquire(other);
		taken(dev, 1);
		inner_other.acquired = 0;
		(void)IDirectInputDevice8_Poll(other);
		inner_other.acquired = 1;
		(void)IDirectInputDevice8_Poll(other);
		if (!release)
			(void)IDirectInputDevice8_Unacquire(other);
		(void)IDirectInputDevice8_Release(other);
		(void)IDirectInputDevice8_Poll(dev);
		heard("a wheel looked at by another object is still",
		    "stop all");
		(void)IDirectInputDevice8_Acquire(dev);
		heard("until the game has it back", "start 0 x1");
	}

	/* The game lets go of a wheel it lost, and one more frame comes. */
	taken(dev, 1);
	(void)IDirectInputDevice8_Unacquire(dev);
	(void)IDirectInputEffect_Start(e, 1, 0);
	heard("a wheel that was taken and let go of is still",
	    "stop all, reset, upload 0");
	(void)IDirectInputDevice8_Acquire(dev);
	heard("until the game has it back", "start 0 x1");

	/* Nor does one that is only now given it to look at. */
	other = create(&inner_other);
	taken(dev, 1);
	(void)IDirectInputDevice8_Acquire(other);
	heard("a wheel given to another object to look at is still",
	    "stop all");
	(void)IDirectInputDevice8_Acquire(dev);
	(void)IDirectInputDevice8_Release(other);
	heard("until the game has its own back", "start 0 x1");

	taken(dev, 1);
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_SetCooperativeLevel(dev, NULL,
	    DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
	(void)IDirectInputDevice8_Acquire(dev);
	e = constant(dev, 6000, INFINITE);
	(void)IDirectInputEffect_Start(e, 1, 0);
	heard("a wheel that came back for less plays",
	    "stop all, destroy 0, upload 0, start 0 x1");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/* A game may use both names of the wheel, and either one drives it. */
static void
test_the_other_name(void)
{
	IDirectInputDevice8W *dev = wheel(), *ansi;
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);
	void *out;

	if (IDirectInputDevice8_QueryInterface(dev, &IID_IDirectInputDevice8A,
	    &out) != DI_OK || out == dev) {
		fail("the wheel has no other name");
		return;
	}
	ansi = out;
	(void)IDirectInputEffect_Start(e, 1, 0);
	(void)IDirectInputDevice8_Unacquire(ansi);
	heard("letting go of it under its other name stops the force",
	    "upload 0, start 0 x1, reset");

	(void)IDirectInputDevice8_Acquire(ansi);
	(void)IDirectInputEffect_Start(e, 1, 0);
	taken(ansi, 1);
	heard("losing it under that name stops the force",
	    "upload 0, start 0 x1, stop all");
	(void)IDirectInputDevice8_Acquire(ansi);
	heard("and having it back starts it", "start 0 x1");
	(void)IDirectInputDevice8_Release(ansi);
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/*
 * A device released before its effects lets go of the wheel then, and the
 * effects can still be released afterwards. Releasing it in a loop is what
 * some games do.
 */
static void
test_a_device_released_first(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);

	(void)IDirectInputDevice8_AddRef(dev);
	(void)IDirectInputEffect_Start(e, 1, 0);
	heard("a force on a device held twice", "upload 0, start 0 x1");
	if (IDirectInputDevice8_Release(dev) != 1)
		fail("a device counts more than the game's own references");
	heard("one reference less changes nothing", "");
	if (IDirectInputDevice8_Release(dev) != 0)
		fail("a device outlives the game's last reference");
	if (inner.refs != 0)
		fail("the builtin's device was not released with it");
	heard("a device released with a force on stops it", "reset");
	if (playing(e))
		fail("a force plays without its device");
	(void)set_level(e, 6000, 0);
	(void)IDirectInputEffect_Release(e);
	heard("its effect is there until it is released",
	    "upload 0, destroy 0");
}

/*
 * With the actuators off nothing moves the wheel, whatever is started, and
 * once they are on what is playing by then does.
 */
static void
test_the_actuators(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *a = constant(dev, 5000, INFINITE);
	IDirectInputEffect *b = constant(dev, 6000, INFINITE);
	IDirectInputEffect *c = constant(dev, 7000, 50000);
	IDirectInputDevice8W *other;

	(void)IDirectInputEffect_Start(a, 1, 0);
	heard("three forces, one started",
	    "upload 0, upload 1, upload 2, start 0 x1");
	command(dev, DISFFC_SETACTUATORSOFF);
	if (IDirectInputEffect_Start(b, 3, 0) != DI_OK ||
	    IDirectInputEffect_Start(c, 1, 0) != DI_OK ||
	    set_level(a, 5500, DIEP_START) != DI_OK)
		fail("a start with the actuators off was refused");
	heard("nothing is started with the actuators off",
	    "stop all, upload 0");
	if (!playing(b) || (state(dev) &
	    (DIGFFS_ACTUATORSOFF | DIGFFS_ACTUATORSON | DIGFFS_STOPPED |
	    DIGFFS_PAUSED)) != DIGFFS_ACTUATORSOFF)
		fail("a force does not run on with the actuators off");
	(void)IDirectInputEffect_Stop(a);
	command(dev, DISFFC_STOPALL);
	(void)IDirectInputEffect_Start(a, 1, 0);
	(void)IDirectInputEffect_Start(b, 3, 0);
	(void)IDirectInputEffect_Start(c, 1, 0);
	(void)IDirectInputEffect_Stop(a);
	Sleep(150);
	heard("nor after everything was stopped", "stop 0, stop all, stop 0");
	command(dev, DISFFC_SETACTUATORSON);
	heard("what plays by then starts once they are on", "start 1 x3");
	if (!(state(dev) & DIGFFS_ACTUATORSON))
		fail("the actuators are on and the device says not");

	/* A reset puts them on, and leaves nothing to start. */
	command(dev, DISFFC_SETACTUATORSOFF);
	command(dev, DISFFC_RESET);
	(void)IDirectInputEffect_Start(a, 1, 0);
	heard("a reset puts the actuators on",
	    "stop all, reset, upload 0, start 0 x1");

	/* So does taking the wheel again, with the next force asked for. */
	command(dev, DISFFC_SETACTUATORSOFF);
	(void)IDirectInputDevice8_Acquire(dev);
	(void)IDirectInputEffect_Start(b, 3, 0);
	heard("a wheel the game had all along keeps them off",
	    "stop all, upload 1");
	other = create(&inner_other);
	(void)IDirectInputDevice8_Acquire(other);
	(void)IDirectInputEffect_Start(b, 3, 0);
	(void)IDirectInputDevice8_Release(other);
	heard("and so does another object given it to look at", "");
	taken(dev, 0);
	(void)IDirectInputDevice8_Acquire(dev);
	heard("a wheel taken back starts nothing by itself", "stop all");
	(void)IDirectInputEffect_Start(c, 1, 0);
	heard("and plays only what is started from then on",
	    "upload 2, start 2 x1");
	if (playing(a) || playing(b))
		fail("what the actuators had silenced plays with another");

	/* Said, they have it back, and turned off once more they stay off. */
	(void)IDirectInputEffect_Stop(c);
	command(dev, DISFFC_SETACTUATORSOFF);
	(void)IDirectInputEffect_Start(a, 1, 0);
	taken(dev, 0);
	(void)IDirectInputDevice8_Acquire(dev);
	command(dev, DISFFC_PAUSE);
	command(dev, DISFFC_CONTINUE);
	command(dev, DISFFC_SETACTUATORSON);
	heard("the actuators turned on start what plays, and no continue",
	    "stop 2, stop all, stop all, stop all, start 0 x1");
	command(dev, DISFFC_SETACTUATORSOFF);
	taken(dev, 0);
	(void)IDirectInputDevice8_Acquire(dev);
	command(dev, DISFFC_SETACTUATORSOFF);
	(void)IDirectInputEffect_Start(b, 3, 0);
	heard("and stay off when they are turned off after that",
	    "stop all, stop all, stop all");
	taken(dev, 0);
	(void)IDirectInputDevice8_Acquire(dev);
	command(dev, DISFFC_RESET);
	command(dev, DISFFC_SETACTUATORSOFF);
	(void)IDirectInputEffect_Start(b, 3, 0);
	heard("and after a reset as well",
	    "stop all, reset, stop all, upload 1");
	(void)IDirectInputEffect_Release(a);
	(void)IDirectInputEffect_Release(b);
	(void)IDirectInputEffect_Release(c);
	(void)IDirectInputDevice8_Release(dev);
	heard("all are released", "destroy 0, destroy 1, destroy 2");
}

static DWORD WINAPI
stopper(LPVOID e)
{
	(void)IDirectInputEffect_Stop((IDirectInputEffect *)e);

	return 0;
}

/*
 * A stop on one thread is not undone by what another says for the game: the
 * actuators come on while the daemon is still busy with the stop.
 */
static void
test_a_stop_meanwhile(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);
	HANDLE t;

	command(dev, DISFFC_SETACTUATORSOFF);
	(void)IDirectInputEffect_Start(e, 1, 0);
	d_slow = T150_OP_EFFECT_STOP;
	if ((t = CreateThread(NULL, 0, stopper, e, 0, NULL)) == NULL) {
		fail("no second thread");
		return;
	}
	wait_heard("stop 0");
	command(dev, DISFFC_SETACTUATORSON);
	(void)WaitForSingleObject(t, INFINITE);
	(void)CloseHandle(t);
	d_slow = 0;
	heard("a stop holds against the actuators coming on",
	    "upload 0, stop all, stop 0");
	if (playing(e))
		fail("a force stopped meanwhile is playing");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/*
 * A new daemon under a game gets every force that was playing, not only the
 * one the game goes on setting, and one that a pause held back as well.
 */
static void
test_a_new_daemon(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *a = constant(dev, 5000, INFINITE);
	IDirectInputEffect *b = constant(dev, 6000, INFINITE);
	IDirectInputEffect *c = constant(dev, 7000, INFINITE);

	(void)IDirectInputEffect_Start(a, 1, 0);
	(void)IDirectInputEffect_Start(b, 3, 0);
	heard("three forces, two started",
	    "upload 0, upload 1, upload 2, start 0 x1, start 1 x3");
	d_restart(a);
	heard("a new daemon gets both",
	    "hello, upload 0, start 0 x1, upload 1, start 1 x3");
	set_level(a, 5500, 0);
	heard("and gets them once", "upload 0");

	command(dev, DISFFC_PAUSE);
	d_restart(c);
	heard("a new daemon during a pause", "stop all, hello, upload 2");
	command(dev, DISFFC_CONTINUE);
	heard("what was paused goes to it whole",
	    "start 0 x1, upload 0, start 0 x1, "
	    "start 1 x3, upload 1, start 1 x3");

	/* And one that is away while the game takes its wheel back. */
	taken(dev, 0);
	d_stop();
	(void)IDirectInputDevice8_Acquire(dev);
	Sleep(2100);
	d_again(a);
	heard("a new daemon after the game came back gets both",
	    "stop all, hello, upload 0, start 0 x1, upload 1, start 1 x3");

	/* The same after two pauses, the first one's end having failed. */
	command(dev, DISFFC_PAUSE);
	d_stop();
	command(dev, DISFFC_CONTINUE);
	command(dev, DISFFC_PAUSE);
	command(dev, DISFFC_CONTINUE);
	d_again(a);
	heard("a new daemon after two pauses gets both",
	    "stop all, hello, upload 0, start 0 x1, upload 1, start 1 x3");

	/* One that answers an error first gets the other all the same. */
	d_refuse_slot = 1;
	d_restart(a);
	heard("a new daemon refuses the other",
	    "hello, upload 0, start 0 x1, upload 1");
	set_level(a, 5600, 0);
	heard("and is told again with the next frame",
	    "upload 0, start 1 x3");
	set_level(a, 5700, 0);
	heard("and only then", "upload 0");
	(void)IDirectInputEffect_Release(a);
	(void)IDirectInputEffect_Release(b);
	(void)IDirectInputEffect_Release(c);
	(void)IDirectInputDevice8_Release(dev);
	heard("all are released", "destroy 0, destroy 1, destroy 2");
}

/*
 * A daemon that hangs with its queue full neither takes a connect nor refuses
 * it, and the game's thread is what waits for that.
 */
static void
test_a_hung_daemon(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);
	struct timeval tv = { 0, 100000 };
	struct sockaddr_in sa;
	int len = sizeof(sa), r;
	SOCKET lfd, s[32];
	ULONGLONG t;
	u_long on = 1;
	size_t n = 0;
	fd_set w;
	FILE *fp;

	heard("one force", "upload 0");
	d_stop();
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if ((lfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) ==
	    INVALID_SOCKET ||
	    bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
	    listen(lfd, 1) != 0 ||
	    getsockname(lfd, (struct sockaddr *)&sa, &len) != 0 ||
	    (fp = fopen(d_endpoint, "w")) == NULL) {
		fail("a daemon that hangs could not be made");
		return;
	}
	(void)fprintf(fp, "%u\n%s\n", ntohs(sa.sin_port), TOKEN);
	(void)fclose(fp);
	do {
		if ((s[n] = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) ==
		    INVALID_SOCKET)
			break;
		(void)ioctlsocket(s[n], FIONBIO, &on);
		(void)connect(s[n], (struct sockaddr *)&sa, sizeof(sa));
		FD_ZERO(&w);
		FD_SET(s[n], &w);
		r = select(0, NULL, &w, NULL, &tv);
	} while (++n < sizeof(s) / sizeof(s[0]) && r == 1);

	Sleep(1100);
	t = GetTickCount64();
	if (IDirectInputEffect_Download(e) == DI_OK)
		fail("an effect went to a daemon that hangs");
	t = GetTickCount64() - t;
	if (t > 600) {
		fail("a daemon that hangs holds the game");
		fprintf(stderr, "  for %u ms\n", (unsigned int)t);
	}

	while (n > 0)
		(void)closesocket(s[--n]);
	(void)closesocket(lfd);
	if (d_start() != 0)
		fail("the stand-in daemon did not start again");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
}

/* DIES_SOLO stops every other force of the device first, and only those. */
static void
test_solo(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *a = constant(dev, 5000, INFINITE);
	IDirectInputEffect *b = constant(dev, 6000, INFINITE);
	IDirectInputEffect *c = constant(dev, 7000, INFINITE);

	(void)IDirectInputEffect_Start(a, 1, 0);
	(void)IDirectInputEffect_Start(b, 1, 0);
	(void)IDirectInputEffect_Start(a, 1, DIES_SOLO);
	(void)IDirectInputEffect_Start(a, 1, DIES_SOLO);
	heard("a solo start stops what else plays",
	    "upload 0, upload 1, upload 2, start 0 x1, start 1 x1, stop 1, "
	    "start 0 x1, start 0 x1");
	if (playing(b) || !playing(a))
		fail("after a solo start the wrong force plays");
	(void)IDirectInputEffect_Release(a);
	(void)IDirectInputEffect_Release(b);
	(void)IDirectInputEffect_Release(c);
	(void)IDirectInputDevice8_Release(dev);
	heard("all are released", "destroy 0, destroy 1, destroy 2");
}

/*
 * A force whose length ran out is over for everything, not only for a game
 * that asks: neither a continue nor a new daemon plays it again.
 */
static void
test_a_force_that_ended(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 9000, 50000);

	(void)IDirectInputEffect_Start(e, 1, 0);
	Sleep(150);
	if (!(state(dev) & DIGFFS_STOPPED))
		fail("a device whose only force has ended is not stopped");
	command(dev, DISFFC_PAUSE);
	command(dev, DISFFC_CONTINUE);
	heard("a continue leaves a force that ended alone",
	    "upload 0, start 0 x1, stop all");

	(void)IDirectInputEffect_Start(e, 1, 0);
	Sleep(150);
	set_length(e, INFINITE);
	if (playing(e))
		fail("a force that ended plays again once it is made longer");
	set_length(e, 50000);
	d_restart(e);
	heard("and so does a new daemon",
	    "start 0 x1, upload 0, upload 0, hello, upload 0");

	(void)IDirectInputEffect_Start(e, 1, 0);
	Sleep(150);
	refuse(T150_OP_EFFECT_UPLOAD);
	(void)IDirectInputEffect_Start(e, INFINITE, 0);
	refuse(0);
	if (playing(e))
		fail("a force that ended plays again after a refused start");
	(void)IDirectInputEffect_Stop(e);
	heard("that start is the last one", "start 0 x1, stop 0");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/* A start the daemon refused goes out with the next upload. */
static void
test_a_refused_start(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE), *f;

	refuse(T150_OP_EFFECT_START);
	if (IDirectInputEffect_Start(e, 1, 0) != (HRESULT)DIERR_NOTDOWNLOADED)
		fail("a refused start was not said to the game");
	refuse(0);
	if (playing(e))
		fail("a refused start is playing");
	(void)set_level(e, 6000, 0);
	heard("a refused start goes with the next upload",
	    "upload 0, start 0 x1, upload 0, start 0 x1");

	/* The game was told, so a pause does not make it one to put back. */
	(void)IDirectInputEffect_Stop(e);
	refuse(T150_OP_EFFECT_START);
	(void)IDirectInputEffect_Start(e, 1, 0);
	refuse(0);
	command(dev, DISFFC_PAUSE);
	command(dev, DISFFC_CONTINUE);
	heard("a continue leaves a start that was refused alone",
	    "stop 0, start 0 x1, stop all");

	/* Given up in the end, it may be on once the wheel is back. */
	(void)IDirectInputEffect_Stop(e);
	refuse(T150_OP_EFFECT_START);
	(void)IDirectInputEffect_Start(e, 1, 0);
	refuse(0);
	Sleep(2100);
	(void)set_level(e, 7000, 0);
	f = constant(dev, 5000, INFINITE);
	(void)IDirectInputEffect_Start(f, 1, DIES_SOLO);
	(void)IDirectInputEffect_Start(f, 1, DIES_SOLO);
	heard("and a solo start stops one that was given up",
	    "stop 0, start 0 x1, upload 0, upload 1, stop 0, start 1 x1, "
	    "start 1 x1");
	(void)IDirectInputEffect_Release(f);
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and both are released", "destroy 1, destroy 0");
}

/* The level the daemon has for a slot. */
static LONG
d_level(int slot)
{
	struct t150_effect ef;

	memset(&ef, 0, sizeof(ef));
	EnterCriticalSection(&d_lock);
	(void)t150_proto_unpack_effect(d_loaded[slot], T150_PROTO_EFFECT_LEN,
	    &ef);
	LeaveCriticalSection(&d_lock);

	return ef.u.constant.magnitude;
}

/* Until a force no longer plays, or half a second. */
static void
wait_ended(IDirectInputEffect *e)
{
	ULONGLONG until = GetTickCount64() + 500;

	while (playing(e) && GetTickCount64() < until)
		Sleep(1);
}

/*
 * The proxy's own thread is at the second force and the daemon takes its time,
 * so whatever is asked for next finds that thread busy.
 */
static void
keep_busy(IDirectInputEffect *second)
{
	static LONG level;

	(void)set_level(second, ++level, 0);
	wait_heard("upload 1");
}

/*
 * The game does not wait for the daemon to update a force that plays, and of
 * what it asks for meanwhile the daemon gets the newest. Whatever it asks for
 * next still comes after.
 */
static void
test_a_busy_daemon(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);
	IDirectInputEffect *f = constant(dev, 6000, INFINITE);
	ULONGLONG t;
	int i;

	(void)IDirectInputEffect_Start(e, 1, 0);
	(void)IDirectInputEffect_Start(f, 1, 0);
	heard("two forces", "upload 0, upload 1, start 0 x1, start 1 x1");

	d_slow = T150_OP_EFFECT_UPLOAD;
	t = GetTickCount64();
	keep_busy(f);
	for (i = 0; i <= 5; i++)
		(void)set_level(e, 5100 + i, DIEP_START);
	t = GetTickCount64() - t;
	if (t > 300) {
		fail("an update of a force waits for the daemon");
		fprintf(stderr, "  for %u ms\n", (unsigned int)t);
	}
	heard("the newest update goes, and those before it do not",
	    "upload 1, upload 0, start 0 x1");
	if (d_level(0) != 5105)
		fail("the daemon has a level that is not the newest");

	keep_busy(f);
	(void)set_level(e, 6000, DIEP_START);
	(void)IDirectInputEffect_Stop(e);
	heard("a stop comes after the update before it",
	    "upload 1, upload 0, start 0 x1, stop 0");
	if (playing(e))
		fail("a force stopped behind an update is playing");

	(void)IDirectInputEffect_Start(e, 1, 0);
	keep_busy(f);
	(void)set_level(e, 6100, 0);
	command(dev, DISFFC_PAUSE);
	command(dev, DISFFC_CONTINUE);
	heard("a pause comes after it as well", "start 0 x1, upload 1, "
	    "upload 0, stop all, start 0 x1, start 1 x1");
	if (d_level(0) != 6100)
		fail("a continue plays a level that is not the newest");

	keep_busy(f);
	(void)set_level(e, 6200, DIEP_START);
	command(dev, DISFFC_RESET);
	heard("and a reset", "upload 1, upload 0, start 0 x1, reset");
	if (playing(e))
		fail("a force plays after a reset behind an update");

	(void)IDirectInputEffect_Start(e, 1, 0);
	(void)IDirectInputEffect_Start(f, 1, 0);
	heard("both once more", "upload 0, start 0 x1, upload 1, start 1 x1");
	keep_busy(f);
	(void)set_level(e, 6250, DIEP_START);
	(void)IDirectInputEffect_Unload(e);
	Sleep(150);
	heard("and an unload, with nothing after it",
	    "upload 1, upload 0, start 0 x1, destroy 0");
	if (playing(e))
		fail("a force unloaded behind an update is playing");

	(void)IDirectInputEffect_Start(e, 1, 0);
	heard("the first once more", "upload 0, start 0 x1");
	(void)set_level(e, 6300, 0);
	wait_heard("upload 0");
	if (IDirectInputEffect_Release(e) != 0)
		fail("a force that is being updated is still there after its "
		    "last release");
	(void)IDirectInputEffect_Release(f);
	d_slow = 0;
	heard("a release waits for the update under way",
	    "upload 0, destroy 0, destroy 1");
	Sleep(50);
	heard("and nothing comes after it", "");
	(void)IDirectInputDevice8_Release(dev);
}

/*
 * An update the daemon refused is not the game's to hear until it asks for the
 * next one, which puts right what was lost.
 */
static void
test_a_refused_update(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);
	ULONGLONG until;
	HRESULT hr;

	(void)IDirectInputEffect_Start(e, 1, 0);
	heard("a force", "upload 0, start 0 x1");
	refuse(T150_OP_EFFECT_START);
	(void)set_level(e, 7000, DIEP_START);
	wait_ended(e);
	if (playing(e))
		fail("a force whose start was refused later is playing");
	if (set_level(e, 7050, DIEP_START) != (HRESULT)DIERR_NOTDOWNLOADED)
		fail("the next update did not say that starts are refused");
	refuse(0);
	if (set_level(e, 7100, 0) != DI_OK || !playing(e))
		fail("a start that was refused later is not put right");
	heard("a start refused later goes with the next update",
	    "upload 0, start 0 x1, upload 0, start 0 x1, upload 0, "
	    "start 0 x1");

	refuse(T150_OP_EFFECT_UPLOAD);
	until = GetTickCount64() + 500;
	while ((hr = set_level(e, 7200, 0)) == DI_OK &&
	    GetTickCount64() < until)
		Sleep(1);
	if (hr != (HRESULT)DIERR_NOTDOWNLOADED)
		fail("the next update did not say that updates are refused");
	heard("an update that is refused", "upload 0");
	refuse(0);
	if (set_level(e, 7300, 0) != DI_OK || d_level(0) != 7300)
		fail("an update that was refused is not said again");
	heard("the ones after it", "upload 0");

	/* The start it carried is not lost, however long the next one takes. */
	refuse(T150_OP_EFFECT_UPLOAD);
	(void)set_level(e, 7400, DIEP_START);
	heard("a start behind an upload that is refused", "upload 0");
	Sleep(2100);
	refuse(0);
	(void)set_level(e, 7500, 0);
	heard("goes with the next one", "upload 0, start 0 x1");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/* A device setting, said to the wheel. */
static HRESULT
set_prop(IDirectInputDevice8W *dev, REFGUID prop, DWORD val)
{
	DIPROPDWORD p;

	memset(&p, 0, sizeof(p));
	p.diph.dwSize = sizeof(p);
	p.diph.dwHeaderSize = sizeof(p.diph);
	p.diph.dwHow = DIPH_DEVICE;
	p.dwData = val;

	return IDirectInputDevice8_SetProperty(dev, prop, &p.diph);
}

/*
 * A gain or a centring spring the daemon refused is kept and goes with the
 * next upload, so the game is not told that the wheel has none.
 */
static void
test_a_refused_setting(void)
{
	IDirectInputDevice8W *dev = wheel();
	IDirectInputEffect *e = constant(dev, 5000, INFINITE);

	refuse(T150_OP_SET_GAIN);
	if (set_prop(dev, DIPROP_FFGAIN, 4000) != DI_OK)
		fail("the game was told of a gain that is only late");
	refuse(T150_OP_SET_AUTOCENTER);
	if (set_prop(dev, DIPROP_AUTOCENTER, DIPROPAUTOCENTER_OFF) != DI_OK)
		fail("the game was told of a spring that is only late");
	refuse(0);
	heard("both were said", "upload 0, gain, autocenter");
	(void)set_level(e, 6000, 0);
	(void)set_level(e, 7000, 0);
	heard("and go once more with the next upload",
	    "upload 0, gain, autocenter, upload 0");
	(void)IDirectInputEffect_Release(e);
	(void)IDirectInputDevice8_Release(dev);
	heard("and it is released", "destroy 0");
}

/* Whether the proxy's log ends with that line. */
static int
said(const char *line)
{
	char path[MAX_PATH], got[256] = "";
	FILE *fp;

	if (GetEnvironmentVariableA("T150_LOG", path, sizeof(path)) == 0 ||
	    (fp = fopen(path, "r")) == NULL)
		return 0;
	while (fgets(got, sizeof(got), fp) != NULL)
		continue;
	(void)fclose(fp);

	return strstr(got, line) != NULL;
}

/* Why the wheel is not to be had, before anything has it. */
static void
test_a_refused_hello(void)
{
	refuse_with(T150_OP_HELLO, T150_ERR_DEVICE_SEIZED);
	if (t150_client_start() == 0 ||
	    !said("another program is using the wheel"))
		fail("a wheel in use was not said to be");
	refuse_with(T150_OP_HELLO, T150_ERR_BAD_TOKEN);
	if (t150_client_start() == 0 || !said("would not take our token"))
		fail("a refused token was not said to be");
	refuse(0);
	heard("two refused hellos", "hello, hello");
}

/* The endpoint is looked for in the home of whoever runs Wine. */
static void
test_the_home_folder(void)
{
	static const char *const below[] = { "", "\\Library",
	    "\\Library\\Application Support",
	    "\\Library\\Application Support\\t150ffb" };
	static const char *const files[] = { "endpoint", "brake" };
	char home[MAX_PATH], path[2 * MAX_PATH], was[MAX_PATH], got[16] = "";
	DWORD n = GetEnvironmentVariableA("WINEHOMEDIR", was, sizeof(was));
	size_t i;
	FILE *fp;

	(void)snprintf(home, sizeof(home), "\\??\\%s-home", d_endpoint);
	for (i = 0; i < sizeof(below) / sizeof(below[0]); i++) {
		(void)snprintf(path, sizeof(path), "%s%s", home + 4, below[i]);
		(void)CreateDirectoryA(path, NULL);
	}
	for (i = 0; i < 2; i++) {
		(void)snprintf(path, sizeof(path), "%s%s\\%s", home + 4,
		    below[3], files[i]);
		if ((fp = fopen(path, "w")) != NULL) {
			(void)fputs("73\n", fp);
			(void)fclose(fp);
		}
	}

	(void)SetEnvironmentVariableA("T150_ENDPOINT", NULL);
	(void)SetEnvironmentVariableA("WINEHOMEDIR", home);
	if (t150_client_setting("brake", got, sizeof(got)) != 0 ||
	    strcmp(got, "73") != 0)
		fail("the folder in the home Wine names was not found");
	(void)SetEnvironmentVariableA("WINEHOMEDIR", n > 0 &&
	    n < sizeof(was) ? was : NULL);
	(void)SetEnvironmentVariableA("T150_ENDPOINT", d_endpoint);

	for (i = 0; i < 2; i++) {
		(void)snprintf(path, sizeof(path), "%s%s\\%s", home + 4,
		    below[3], files[i]);
		(void)DeleteFileA(path);
	}
	for (i = sizeof(below) / sizeof(below[0]); i-- > 0; ) {
		(void)snprintf(path, sizeof(path), "%s%s", home + 4, below[i]);
		(void)RemoveDirectoryA(path);
	}
}

int
main(void)
{
	WSADATA wsa;
	char dir[MAX_PATH];
	DWORD n = GetTempPathA(sizeof(dir), dir);

	InitializeCriticalSection(&d_lock);
	t150_client_init_lock();
	t150_device_init_lock();
	t150_effect_init_lock();

	if (n == 0 || n >= sizeof(dir) || (size_t)snprintf(d_endpoint,
	    sizeof(d_endpoint), "%st150-proxy-check-%lu", dir,
	    (unsigned long)GetCurrentProcessId()) >= sizeof(d_endpoint) ||
	    WSAStartup(MAKEWORD(2, 2), &wsa) != 0 || d_start() != 0) {
		fprintf(stderr, "proxy_check: no stand-in daemon\n");
		return 1;
	}
	(void)SetEnvironmentVariableA("T150_ENDPOINT", d_endpoint);
	(void)snprintf(dir, sizeof(dir), "%s.log", d_endpoint);
	(void)SetEnvironmentVariableA("T150_LOG", dir);
	test_a_refused_hello();
	if (t150_client_start() != 0)
		fail("the proxy did not connect");
	heard("the proxy says hello", "hello");

	test_a_force();
	test_repeats();
	test_a_pause();
	test_unacquire();
	test_a_wheel_taken();
	test_whose_wheel_was_taken();
	test_the_other_name();
	test_a_device_released_first();
	test_the_actuators();
	test_a_stop_meanwhile();
	test_a_new_daemon();
	test_solo();
	test_a_force_that_ended();
	test_a_refused_start();
	test_a_busy_daemon();
	test_a_refused_update();
	test_a_refused_setting();
	test_the_home_folder();
	test_a_hung_daemon();

	d_stop();
	(void)DeleteFileA(d_endpoint);
	(void)DeleteFileA(dir);

	if (failures != 0) {
		fprintf(stderr, "proxy_check: %d failure(s)\n", failures);
		return 1;
	}

	printf("proxy_check: ok\n");

	return 0;
}
