/*
 * device.c - the wrapped IDirectInputDevice8.
 *
 * Only the wheel gets wrapped, and only its force feedback surface is
 * touched. Input is forwarded untouched, which is what makes this safe to
 * leave installed.
 *
 * The pedals are the one thing that could justify an exception and do not.
 * The T150's descriptor labels them backwards, the brake first and the
 * accelerator second where the common convention is the reverse, and its
 * firmware
 * rests a released pedal at logical maximum. A game that binds pedals by
 * asking the player to press them resolves both by itself, and correcting
 * them underneath such a game re-crosses what it got right, which is
 * measured twice over in RESEARCH.md A39 and A41. So T150_PEDALS is opt-in
 * for a game that assumes the convention and cannot rebind: swap for the
 * labels, invert for the rest position, full for both. A37 is the
 * measurement of what is actually wrong with the descriptor. On a G923 or a
 * G29 these three act on the accelerator and the brake and leave the clutch
 * alone; the mescon driver's wiki reports a G923 also rests a released pedal
 * at logical maximum, and none of it was measured on either. RESEARCH.md G17.
 *
 * The fourth word, windows, is for a game with a profile of its own for the
 * wheel. It moves no value: every axis, the clutch's too, goes by the name it
 * has on Windows. RESEARCH.md G19.
 *
 * T150_BRAKE is opt-in too, for a person rather than for a game: it makes the
 * brake read fully pressed before the end of its travel, for a pedal that is
 * heavy to push all the way. RESEARCH.md G18.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdlib.h>
#include <string.h>

#include "proxy.h"
#include "t150/g29.h"
#include "t150/g923.h"
#include "t150/t150.h"

/*
 * A DirectInput product GUID carries the USB ids in its first word. The
 * wheels are the daemon's: a T150, and a G923 or a G29 once it is in
 * native mode.
 */
#define PRODUCT_WORD(vid, pid)	(((DWORD)(pid) << 16) | (DWORD)(vid))

static int
is_t150(const GUID *product)
{
	return product->Data1 == PRODUCT_WORD(T150_VID, T150_PID_FIRMWARE);
}

int
t150_is_wheel(const GUID *product)
{
	if (product == NULL)
		return 0;

	return is_t150(product) ||
	    product->Data1 == PRODUCT_WORD(G923_VID, G923_PID) ||
	    product->Data1 == PRODUCT_WORD(G29_VID, G29_PID);
}

/*
 * Whether the wheel has rev lights, which only the two Logitech wheels do.
 * The daemon decides what lights them; this only spares a T150's game the
 * revs it would send for nothing.
 */
int
t150_has_leds(const GUID *product)
{
	if (product == NULL)
		return 0;

	return product->Data1 == PRODUCT_WORD(G923_VID, G923_PID) ||
	    product->Data1 == PRODUCT_WORD(G29_VID, G29_PID);
}

/*
 * The instance GUID a game is given for the wheel, in place of the one
 * DirectInput made up.
 *
 * Wine derives a joystick's guidInstance from the raw input handle its HID
 * device was given: dlls/dinput/joystick_hid.c does guidInstance.Data1 ^=
 * handle, and dlls/hidclass.sys/pnp.c hands that handle out with an
 * InterlockedIncrement on a static counter, so the first joystick in a bottle
 * gets 4 and each one after it the next number. The handle is stamped when
 * the device's collections are built, which happens once per arrival, so the
 * number is a fact about the order devices arrived in and not about the
 * wheel. This wheel arrives more than once: a replug, a wake, and the switch
 * out of the boot identity every T-series wheel shares are each a removal and
 * a creation as far as the bottle is concerned, and the counter only goes
 * back to the start when the bottle itself is shut down.
 *
 * A game stores guidInstance to find its device again, so a wheel that came
 * back at a different number is a device it has never seen: every button has
 * to be mapped again while the name on the screen never changes. It is the
 * same wheel every time, and this is how it says so.
 *
 * A constant of this project's own rather than anything derived from Wine's,
 * so it cannot be a guidInstance the bottle really handed out. The first word
 * is "t150" and the two after it are the wheel's ids, so a log naming it is
 * readable. Deliberately not the product GUID's first word: t150_is_wheel
 * matches on that word alone and is asked about products, and two GUIDs that
 * answer the same question are one mistake away from being confused.
 *
 * One per kind of wheel, so a game that stored a T150 does not find a G923
 * under the same GUID with the T150's bindings on it. Two wheels of one kind
 * in a bottle would both answer to the same one, which is the same scope the
 * daemon has.
 */
const GUID t150_instance_guid = {
	0x74313530, T150_PID_FIRMWARE, T150_VID,
	{ 0x74, 0x31, 0x35, 0x30, 0x66, 0x66, 0x62, 0x00 }
};

const GUID t150_g923_instance_guid = {
	0x74313530, G923_PID, G923_VID,
	{ 0x74, 0x31, 0x35, 0x30, 0x66, 0x66, 0x62, 0x00 }
};

const GUID t150_g29_instance_guid = {
	0x74313530, G29_PID, G29_VID,
	{ 0x74, 0x31, 0x35, 0x30, 0x66, 0x66, 0x62, 0x00 }
};

const GUID *
t150_instance_for(const GUID *product)
{
	if (product == NULL)
		return NULL;
	if (is_t150(product))
		return &t150_instance_guid;
	if (product->Data1 == PRODUCT_WORD(G923_VID, G923_PID))
		return &t150_g923_instance_guid;
	if (product->Data1 == PRODUCT_WORD(G29_VID, G29_PID))
		return &t150_g29_instance_guid;

	return NULL;
}

int
t150_is_stable_instance(const GUID *instance)
{
	if (instance == NULL)
		return 0;

	return IsEqualGUID(instance, &t150_instance_guid) ||
	    IsEqualGUID(instance, &t150_g923_instance_guid) ||
	    IsEqualGUID(instance, &t150_g29_instance_guid) ? 1 : 0;
}

/* The product word a stable instance GUID stands for: its ids are in it. */
DWORD
t150_stable_product(const GUID *instance)
{
	return PRODUCT_WORD(instance->Data3, instance->Data2);
}

/*
 * One slot map for the process, not one per wrapped device.
 *
 * The slots being handed out are the daemon's, and the daemon keeps one table
 * per connection while this proxy opens exactly one connection per process.
 * A per-device map therefore handed out slot 0 twice for the same sixteen
 * slots on the wheel as soon as a game held two wrapped devices, and SDL
 * makes exactly that: SDL_HapticOpen creates a second DirectInput device for
 * the wheel rather than reusing the joystick's. The second effect then
 * overwrote the first's parameters, and releasing either one destroyed the
 * slot the other was still playing.
 *
 * Interlocked rather than locked. There is nothing else here to serialise,
 * and a CRITICAL_SECTION would need somewhere to be initialised that is not
 * DllMain.
 */
static volatile LONG slots_in_use;

int
t150_slot_alloc(void)
{
	int i = 0;

	while (i < (int)T150_SLOT_MAX) {
		LONG bit = (LONG)1 << i;
		LONG old = slots_in_use;

		if ((old & bit) != 0) {
			i++;
			continue;
		}
		if (InterlockedCompareExchange(&slots_in_use, old | bit,
		    old) == old)
			return i;
		/* Another thread moved it: read again and re-test this slot. */
	}

	return -1;
}

void
t150_slot_free(int slot)
{
	LONG bit, old;

	if (slot < 0 || slot >= (int)T150_SLOT_MAX)
		return;

	bit = (LONG)1 << slot;
	do {
		old = slots_in_use;
	} while (InterlockedCompareExchange(&slots_in_use, old & ~bit,
	    old) != old);
}

static struct t150_device *
from_iface(IDirectInputDevice8W *p)
{
	return (struct t150_device *)p;
}

#define INNER(self) (from_iface(self)->inner)

/*
 * The pedal transforms apply only to the two stock joystick formats,
 * recognised by their state sizes, where each axis has a fixed offset. A
 * game that built its own format gets its data untouched, because offsets
 * there mean whatever the game said they mean. Both stock structs start with
 * the same axis block, so one set of offsets does for both.
 *
 * The swap corrects a T150's backwards labels, brake on Y and accelerator
 * on Z where games expect the opposite. The inversion corrects the rest
 * position: the firmware reports a released pedal at logical max, so a game
 * reads the throttle as held open and the car drives itself, which test
 * 20's video shows happening.
 *
 * On Windows these wheels do neither. What they do there is the Windows
 * layout further down, which goes by the names of the axes instead.
 */
/*
 * Where a T150's pedals sit in the state struct, which is not where the
 * descriptor's usage names would put them. A37 measured the accelerator as
 * usage Rz and called it DirectInput axis 2; those are not the same place,
 * and only the second one is true in a bottle. Wine maps that axis to
 * DIJOFS_Z, offset 8, which test 27 confirmed on hardware: this wheel
 * publishes X, Y, Z and Rx and nothing at all at offset 20. Aiming the
 * corrections at Rz meant they mirrored the brake, left the accelerator
 * exactly as it was, and drove an axis the wheel does not have to its
 * maximum. RESEARCH.md A43 and A44.
 *
 * A G923 and a G29 have the accelerator at the same offset, but the clutch
 * at Y and the brake on an axis whose place depends on how the wheel reached
 * the bottle: Rx through SDL, which numbers the axes in order, and Rz
 * straight from HID. RESEARCH.md G17.
 */
#define STATE_DIJOYSTATE	80u
#define STATE_DIJOYSTATE2	272u

/* The shortest buffered event DirectInput accepts: DIDEVICEOBJECTDATA_DX3. */
#define EVENT_DX3		(4u * sizeof(DWORD))
#define OFS_Y			4u
#define OFS_Z			8u
#define OFS_RX			12u
#define OFS_RZ			20u
#define PEDAL_BRAKE		0
#define PEDAL_GAS		1

/*
 * The least of its travel the brake may be full at, in percent. Anything
 * lower is taken for a typing mistake: the brake would be full at a touch.
 */
#define BRAKE_FULL_MIN		10

/*
 * The effects we offer. Everything the daemon can render or downgrade is
 * listed, because a game told an effect is unsupported may give up on force
 * feedback entirely, and an approximated effect is better than none.
 */
struct effect_desc {
	const GUID	*guid;
	DWORD		 type;
	const char	*name;
};

#define FF_ENV	(DIEFT_FFATTACK | DIEFT_FFFADE)
#define FF_COND	(DIEFT_POSNEGCOEFFICIENTS | DIEFT_SATURATION | DIEFT_DEADBAND)

static const struct effect_desc effects[] = {
	{ &GUID_ConstantForce, DIEFT_CONSTANTFORCE | FF_ENV, "Constant Force" },
	{ &GUID_RampForce, DIEFT_RAMPFORCE | FF_ENV, "Ramp Force" },
	{ &GUID_Square, DIEFT_PERIODIC | FF_ENV, "Square Wave" },
	{ &GUID_Sine, DIEFT_PERIODIC | FF_ENV, "Sine Wave" },
	{ &GUID_Triangle, DIEFT_PERIODIC | FF_ENV, "Triangle Wave" },
	{ &GUID_SawtoothUp, DIEFT_PERIODIC | FF_ENV, "Sawtooth Up" },
	{ &GUID_SawtoothDown, DIEFT_PERIODIC | FF_ENV, "Sawtooth Down" },
	{ &GUID_Spring, DIEFT_CONDITION | FF_COND, "Spring" },
	{ &GUID_Damper, DIEFT_CONDITION | FF_COND, "Damper" },
	{ &GUID_Friction, DIEFT_CONDITION | FF_COND, "Friction" },
	{ &GUID_Inertia, DIEFT_CONDITION | FF_COND, "Inertia" }
};

#define EFFECT_PARAMS							\
	(DIEP_DURATION | DIEP_GAIN | DIEP_DIRECTION | DIEP_ENVELOPE |	\
	 DIEP_TYPESPECIFICPARAMS | DIEP_STARTDELAY)

static void
fill_info(const struct effect_desc *d, void *out, int wide)
{
	if (wide) {
		DIEFFECTINFOW *w = out;
		int i;

		w->guid = *d->guid;
		w->dwEffType = d->type;
		w->dwStaticParams = EFFECT_PARAMS;
		w->dwDynamicParams = EFFECT_PARAMS;
		/* The bound first, so the last name that fits is not read past. */
		for (i = 0; i < MAX_PATH - 1 && d->name[i] != '\0'; i++)
			w->tszName[i] = (WCHAR)d->name[i];
		w->tszName[i] = L'\0';
	} else {
		DIEFFECTINFOA *a = out;

		a->guid = *d->guid;
		a->dwEffType = d->type;
		a->dwStaticParams = EFFECT_PARAMS;
		a->dwDynamicParams = EFFECT_PARAMS;
		(void)strncpy(a->tszName, d->name, MAX_PATH - 1);
		a->tszName[MAX_PATH - 1] = '\0';
	}
}

/*
 * The other character flavour is a second wrapper around the builtin's own
 * other flavour, for the reason di_QueryInterface in main.c gives: the one
 * object answering both names handed an ANSI device out under a wide name,
 * with the device below it still speaking ANSI. The new wrapper starts with
 * the caches every wrapper starts with, so a gain set through one flavour is
 * not the value the other reports back, and a data format or a pedal's range
 * set through one is not known to the other; the slots, the effects and
 * everything the daemon holds are per process and shared.
 */
static HRESULT WINAPI
dev_QueryInterface(IDirectInputDevice8W *self, REFIID iid, void **out)
{
	struct t150_device *d = from_iface(self);
	IDirectInputDevice8W *inner;
	void *wrapped;
	int want_wide;
	HRESULT hr;

	if (out == NULL)
		return E_POINTER;

	if (IsEqualGUID(iid, &IID_IUnknown) ||
	    (d->wide && IsEqualGUID(iid, &IID_IDirectInputDevice8W)) ||
	    (!d->wide && IsEqualGUID(iid, &IID_IDirectInputDevice8A))) {
		IDirectInputDevice8_AddRef(self);
		*out = self;
		return S_OK;
	}

	want_wide = IsEqualGUID(iid, &IID_IDirectInputDevice8W);
	if (want_wide || IsEqualGUID(iid, &IID_IDirectInputDevice8A)) {
		hr = IDirectInputDevice8_QueryInterface(d->inner, iid,
		    (void **)&inner);
		if (FAILED(hr))
			return hr;
		if (FAILED(hr = t150_device_wrap(inner, want_wide,
		    &d->product, &wrapped))) {
			IDirectInputDevice8_Release(inner);
			return hr;
		}
		*out = wrapped;
		return S_OK;
	}

	/*
	 * Anything else is the builtin's business. A game that asks for an
	 * older interface gets the real one and loses force feedback, which
	 * is better than getting a wrapper whose vtable does not match what
	 * it asked for.
	 */
	return IDirectInputDevice8_QueryInterface(d->inner, iid, out);
}

static ULONG WINAPI
dev_AddRef(IDirectInputDevice8W *self)
{
	return (ULONG)InterlockedIncrement(&from_iface(self)->refs);
}

/*
 * What the game's Release does not free is freed by the last effect. An
 * effect may outlive its device and still asks it for the gain, but it does
 * not hold a reference the game can see: a device released before its effects
 * stayed acquired with its force on, and a game that releases until the count
 * is zero took the one an effect was counting on.
 */
void
t150_device_unuse(struct t150_device *d)
{
	if (InterlockedDecrement(&d->uses) == 0)
		free(d);
}

/* What d->held says, and it changes under this: see proxy.h. */
#define HELD	1
#define TAKEN	2
/*
 * Not an SRWLOCK, although it needs no more: held while the daemon is asked,
 * and a process that ends kills its threads wherever they are. What a DLL does
 * on the way out would wait for ever for one of those, where a critical section
 * lets it through.
 */
static CRITICAL_SECTION held_lock;

/*
 * Whether this object is the one the forces depend on. The reset an Unacquire
 * sends reaches every effect of the process, and a game that let go of a
 * second object it had made to look at the wheel lost the forces of the first.
 * So only one acquired for more than reading, which is the builtin's own rule.
 * One that has effects does more than read whatever it said.
 */
static int
drives(const struct t150_device *d)
{
	return !d->reads_only || d->uses > 1;
}

/*
 * The game lets go of the wheel. DirectInput's contract is that unacquiring
 * stops force feedback. The daemon's watchdog would get there eventually, but
 * only after half a second of the wheel still pulling.
 */
static void
let_go(struct t150_device *d, int was_acquired, int ends_forces)
{
	EnterCriticalSection(&held_lock);
	if ((d->held || was_acquired) && ends_forces) {
		(void)t150_client_call(T150_OP_RESET, NULL, 0);
		t150_effect_all_stopped();
		t150_effect_all_unloaded();
	}
	if (d->held == TAKEN)
		t150_effect_actuators(T150_OFF_TAKEN, 1);
	d->held = 0;
	LeaveCriticalSection(&held_lock);
}

/*
 * What a read says of who has the wheel.
 *
 * The builtin takes a foreground device from the game when its window loses
 * the foreground, and DirectInput stops the forces then. Nothing tells the
 * proxy: a read that answers so is the first it hears of it.
 *
 * The forces are held back rather than ended. On Windows the game would have
 * every effect call refused until it acquires the wheel again, and learn from
 * that to start its effects again. Here they are answered as ever, so a game
 * that is waiting for the refusal would never do it, and what plays by the
 * time it has the wheel back is started for it.
 *
 * Not for a wheel that was unplugged, which is INPUTLOST: the daemon puts the
 * forces back by itself once it returns, and has none to stop until then.
 *
 * A read that works puts things right as an Acquire does, for the one that was
 * answered before another thread's Acquire and is looked at after it.
 */
static HRESULT
after_read(struct t150_device *d, HRESULT hr)
{
	int gone = hr == DIERR_NOTACQUIRED || hr == DIERR_INPUTLOST;
	LONG from = gone ? HELD : TAKEN;

	if ((!gone && FAILED(hr)) || d->held != from)
		return hr;

	EnterCriticalSection(&held_lock);
	if (d->held == from) {
		d->held = gone ? TAKEN : HELD;
		if (!gone) {
			t150_effect_actuators(T150_OFF_TAKEN, 1);
		} else if (hr == DIERR_NOTACQUIRED && drives(d)) {
			t150_log("the wheel was taken from the game, no force "
			    "until it is back\n");
			t150_effect_actuators(T150_OFF_TAKEN, 0);
			(void)t150_client_call(T150_OP_STOP_ALL, NULL, 0);
		}
	}
	LeaveCriticalSection(&held_lock);

	return hr;
}

static ULONG WINAPI
dev_Release(IDirectInputDevice8W *self)
{
	struct t150_device *d = from_iface(self);
	LONG r = InterlockedDecrement(&d->refs);

	if (r == 0) {
		/* Not while the other flavour of it is there: it goes on. */
		let_go(d, 0, IDirectInputDevice8_Release(d->inner) == 0 &&
		    d->uses > 1);
		t150_device_unuse(d);
	}

	return (ULONG)r;
}

static HRESULT WINAPI
dev_GetCapabilities(IDirectInputDevice8W *self, LPDIDEVCAPS caps)
{
	HRESULT hr = IDirectInputDevice8_GetCapabilities(INNER(self), caps);

	if (FAILED(hr) || caps == NULL)
		return hr;

	/*
	 * This is the answer the whole project exists to change. Wine derives
	 * force feedback from a PID collection in the descriptor and the
	 * wheel has none, so without this the game never asks for anything
	 * else.
	 */
	caps->dwFlags |= DIDC_FORCEFEEDBACK | DIDC_FFATTACK | DIDC_FFFADE |
	    DIDC_POSNEGCOEFFICIENTS | DIDC_SATURATION | DIDC_DEADBAND;

	/*
	 * dwFlags is at offset 4 and exists in every version of this struct,
	 * but the three force feedback fields sit at 24, 28 and 40, past the
	 * end of the 24-byte DIDEVCAPS_DX3 a caller is allowed to pass and
	 * which the builtin accepts. Writing them unguarded put twelve bytes
	 * up to twenty past such a caller's object.
	 */
	if (caps->dwSize >= sizeof(DIDEVCAPS)) {
		caps->dwFFSamplePeriod = 1000;
		caps->dwFFMinTimeResolution = 1000;
		caps->dwFFDriverVersion = 1;
	}

	t150_log("GetCapabilities, size %lu\n", (unsigned long)caps->dwSize);

	return hr;
}

/*
 * Say which axis the force goes to.
 *
 * Claiming DIDC_FORCEFEEDBACK on the device while forwarding EnumObjects
 * untouched leaves a device that has force feedback and no axis to apply it
 * to, which is a shape no real wheel has and one that callers handle badly.
 * RESEARCH.md B13 measured the cost in SDL: it counts only axes carrying
 * DIDOI_FFACTUATOR, finds none, and then builds a condition effect with
 * cAxes zero, so its parameter block is zero bytes, the size gate in
 * effect.c discards it, and a spring uploads with every coefficient zero
 * while every call returns DI_OK. The same zero also loses the direction of
 * every constant and periodic effect, and in SDL 2.30.12, the version
 * CrossOver 26 bundles, it walks a 24-byte memset into a one-byte
 * allocation in the game's own heap.
 *
 * The wheel is X, which A43 confirmed on hardware, and it is the only thing
 * this project can move. Marking it costs one bit in two fields and is what
 * a PID descriptor would have said if the T150 carried one.
 *
 * dwSize, guidType, dwOfs, dwType and dwFlags sit at the same offsets in
 * the A and W forms of this struct, so the marking is the same work for
 * both and the name that follows them is copied verbatim.
 */
struct enum_objects {
	const struct t150_device	*d;
	LPDIENUMDEVICEOBJECTSCALLBACKW	 cb;
	void				*ref;
	int				 only_ff;
};

/*
 * The name one of the wheel's axes has on Windows, given the one it has in a
 * bottle, or that same one where they agree or the layout is not asked for.
 *
 * A game that comes with a profile for the wheel looks for the pedals where
 * Windows has them. For a G923 and a G29 that is the accelerator on Y, the
 * brake on Rz and the clutch on the first slider, where Logitech's driver
 * puts them, and for a T150 the places in its own descriptor: the brake on
 * Y, the accelerator on Rz and a third pedal on the slider. In a bottle SDL
 * hands the axes over in order and Wine names them X, Y, Z and Rx. Straight
 * from HID they keep the descriptor's names, so there a T150 has nothing to
 * change and the other two have their brake on Rz already. RESEARCH.md G19.
 */
static const GUID *
windows_name(const struct t150_device *d, const GUID *axis)
{
	if (!d->windows)
		return axis;

	if (is_t150(&d->product)) {
		if (IsEqualGUID(axis, &GUID_ZAxis))
			return &GUID_RzAxis;
		if (IsEqualGUID(axis, &GUID_RxAxis))
			return &GUID_Slider;
	} else {
		if (IsEqualGUID(axis, &GUID_YAxis))
			return &GUID_Slider;
		if (IsEqualGUID(axis, &GUID_ZAxis))
			return &GUID_YAxis;
		if (IsEqualGUID(axis, &GUID_RxAxis))
			return &GUID_RzAxis;
	}

	return axis;
}

static int
is_wheel_axis(const DIDEVICEOBJECTINSTANCEW *o)
{
	return IsEqualGUID(&o->guidType, &GUID_XAxis) != 0;
}

static void
mark_actuator(DIDEVICEOBJECTINSTANCEW *o)
{
	o->dwType |= DIDFT_FFACTUATOR;
	o->dwFlags |= DIDOI_FFACTUATOR;
}

static BOOL CALLBACK
enum_objects_thunk(LPCDIDEVICEOBJECTINSTANCEW o, LPVOID ref)
{
	struct enum_objects *c = ref;
	const GUID *name = windows_name(c->d, &o->guidType);
	int wheel = is_wheel_axis(o);
	DIDEVICEOBJECTINSTANCEW tmp;

	if (!wheel && c->only_ff)
		return DIENUM_CONTINUE;

	/*
	 * One there is nothing to say about is passed as it came, and so is
	 * anything larger than this build knows about.
	 */
	if ((!wheel && name == &o->guidType) || o->dwSize > sizeof(tmp))
		return c->cb(o, c->ref);

	/*
	 * Cleared first, because the copy is only as long as the caller's own
	 * form. A caller passing the DX3 structure, or the ANSI one, fills 552
	 * or 316 of these 576 bytes and the rest went to the game as whatever
	 * was on this stack. Nothing reads it, since the size is in the struct,
	 * but handing a caller memory it did not ask for is not this function's
	 * to do and its opposite number in main.c has always cleared first.
	 */
	memset(&tmp, 0, sizeof(tmp));
	memcpy(&tmp, o, o->dwSize);
	if (wheel)
		mark_actuator(&tmp);
	tmp.guidType = *name;

	return c->cb(&tmp, c->ref);
}

static HRESULT WINAPI
dev_EnumObjects(IDirectInputDevice8W *self, LPDIENUMDEVICEOBJECTSCALLBACKW cb,
    LPVOID ref, DWORD flags)
{
	struct enum_objects c;
	DWORD ask = flags;

	if (cb == NULL)
		return IDirectInputDevice8_EnumObjects(INNER(self), cb, ref,
		    flags);

	c.d = from_iface(self);
	c.cb = cb;
	c.ref = ref;

	/*
	 * A caller asking only for actuators would get nothing from the
	 * device below, which has none, so ask it for the axes instead and
	 * let the thunk keep the one that is.
	 */
	c.only_ff = (flags & DIDFT_FFACTUATOR) != 0;
	if (c.only_ff)
		ask = (flags & ~(DWORD)DIDFT_FFACTUATOR) | DIDFT_AXIS;

	return IDirectInputDevice8_EnumObjects(INNER(self), enum_objects_thunk,
	    &c, ask);
}

/*
 * Tell the daemon one device property, in DirectInput's own units.
 */
static int
say_prop(REFGUID prop, DWORD val)
{
	uint8_t arg[4];
	uint32_t v;

	if (prop == DIPROP_FFGAIN)
		v = val;
	else	/* DirectInput's autocenter is on or off. */
		v = val == DIPROPAUTOCENTER_OFF ? 0 : (uint32_t)T150_DI_MAX;
	arg[0] = (uint8_t)(v & 0xff);
	arg[1] = (uint8_t)((v >> 8) & 0xff);
	arg[2] = (uint8_t)((v >> 16) & 0xff);
	arg[3] = (uint8_t)((v >> 24) & 0xff);

	return t150_client_call(prop == DIPROP_FFGAIN ? T150_OP_SET_GAIN :
	    T150_OP_SET_AUTOCENTER, arg, sizeof(arg));
}

/*
 * Saying a property and recording that it was said are one step. A replay
 * reads the value and then waits its turn to send, so without this a game
 * thread setting a new one could be sent first and the replay's old one after
 * it, with both recording it as told: the daemon kept the old value and
 * nothing said the new one again. Taken before the client's lock, never
 * inside it.
 */
static CRITICAL_SECTION props;

/* From DllMain, and with no teardown: see t150_client_init_lock. */
void	t150_device_init_lock(void);

void
t150_device_init_lock(void)
{
	InitializeCriticalSection(&props);
	InitializeCriticalSection(&held_lock);
}

/*
 * Say the device properties again when the daemon has been replaced.
 *
 * A restarted daemon is a fresh session: it starts at full gain and knows
 * nothing of what this game asked for. DirectInput gives a game no reason to
 * set a property twice, so nothing else can put it back, and the driver's
 * chosen strength was silently replaced with full for the rest of the run.
 * Effects already re-upload themselves on a generation change; this is the
 * device level equivalent.
 *
 * gen is read by the caller before anything is said here, so a property is
 * never recorded against a newer connection than the one that took it. It
 * counts as told only once the daemon has taken it, because a daemon that
 * answers an error has not remembered the value and keeps the connection, so
 * nothing would ever bring this back. One that is refused is tried again on
 * the next upload that goes.
 *
 * Looked at without the lock first, because this runs on every upload and
 * almost never has anything to say, and again with it before saying anything.
 */
void
t150_device_replay_props(struct t150_device *d, unsigned int gen)
{
	int gain = 0, autocenter = 0;

	if ((!d->gain_set || d->gain_gen == gen) &&
	    (!d->autocenter_set || d->autocenter_gen == gen))
		return;

	EnterCriticalSection(&props);
	if (d->gain_set && d->gain_gen != gen &&
	    say_prop(DIPROP_FFGAIN, d->gain) == 0) {
		d->gain_gen = gen;
		gain = 1;
	}
	if (d->autocenter_set && d->autocenter_gen != gen &&
	    say_prop(DIPROP_AUTOCENTER, d->autocenter) == 0) {
		d->autocenter_gen = gen;
		autocenter = 1;
	}
	LeaveCriticalSection(&props);

	if (gain || autocenter)
		t150_log("said the %s to the daemon again\n",
		    gain && autocenter ? "gain and autocenter" :
		    gain ? "gain" : "autocenter");
}

static HRESULT WINAPI
dev_GetProperty(IDirectInputDevice8W *self, REFGUID prop, LPDIPROPHEADER hdr)
{
	struct t150_device *d = from_iface(self);

	if (hdr != NULL && hdr->dwSize >= sizeof(DIPROPDWORD)) {
		DIPROPDWORD *dw = (DIPROPDWORD *)hdr;

		if (prop == DIPROP_FFGAIN) {
			dw->dwData = d->gain;
			return DI_OK;
		}
		if (prop == DIPROP_AUTOCENTER) {
			dw->dwData = d->autocenter;
			return DI_OK;
		}
	}

	return IDirectInputDevice8_GetProperty(INNER(self), prop, hdr);
}

static void pedal_ranges_refresh(struct t150_device *d);

static HRESULT WINAPI
dev_SetProperty(IDirectInputDevice8W *self, REFGUID prop, LPCDIPROPHEADER hdr)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr;

	if (hdr != NULL && hdr->dwSize >= sizeof(DIPROPDWORD)) {
		const DIPROPDWORD *dw = (const DIPROPDWORD *)hdr;

		if (prop == DIPROP_FFGAIN || prop == DIPROP_AUTOCENTER) {
			unsigned int gen;
			int r;

			/*
			 * Kept whatever the answer. A refused one is recorded
			 * as told to no connection, so the next upload says
			 * it. Under the lock, so a replay on another thread
			 * cannot say the old value after this one: it goes
			 * first, or finds the value told, or says the new one
			 * when this call was refused.
			 */
			EnterCriticalSection(&props);
			gen = t150_client_state(NULL);
			if (prop == DIPROP_FFGAIN) {
				d->gain = dw->dwData;
				d->gain_set = 1;
			} else {
				d->autocenter = dw->dwData;
				d->autocenter_set = 1;
			}
			r = say_prop(prop, dw->dwData);
			if (prop == DIPROP_FFGAIN)
				d->gain_gen = r == 0 ? gen : 0;
			else
				d->autocenter_gen = r == 0 ? gen : 0;
			LeaveCriticalSection(&props);

			return r == 0 ? DI_OK : DIERR_INPUTLOST;
		}
	}

	hr = IDirectInputDevice8_SetProperty(INNER(self), prop, hdr);

	/* However the game addressed the axis, it may be one of the pedals. */
	if (prop == DIPROP_RANGE)
		pedal_ranges_refresh(d);

	return hr;
}

static HRESULT WINAPI
dev_Acquire(IDirectInputDevice8W *self)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr;

	if (FAILED(hr = IDirectInputDevice8_Acquire(d->inner)))
		return hr;

	/* Whichever flavour of the device it was taken from. */
	EnterCriticalSection(&held_lock);
	d->held = HELD;
	if (drives(d))
		t150_effect_actuators(T150_OFF_TAKEN, 1);
	LeaveCriticalSection(&held_lock);

	return hr;
}

static HRESULT WINAPI
dev_Unacquire(IDirectInputDevice8W *self)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr = IDirectInputDevice8_Unacquire(d->inner);

	/*
	 * The builtin is asked too, because the other flavour of the same
	 * device may be what acquired it.
	 */
	let_go(d, hr == DI_OK, drives(d));

	return hr;
}

/*
 * Only the two stock joystick formats put the pedals at a known offset. In
 * a format the game built, an offset means whatever the game said it means,
 * so neither the transform nor the question of whether the axes are there
 * has an answer worth asking.
 */
static int
stock_format(DWORD len)
{
	return len == STATE_DIJOYSTATE || len == STATE_DIJOYSTATE2;
}

static int
pedals_wanted(const struct t150_device *d)
{
	return d->pedal_swap || d->pedal_invert || d->brake_full < 100;
}

static int
pedals_apply(const struct t150_device *d, DWORD len)
{
	return pedals_wanted(d) && d->brake_found && len == d->df_size &&
	    stock_format(len);
}

/*
 * The mirror must use the range DirectInput actually applies, so ask it
 * rather than shadow the game's SetProperty calls: a game that sets ranges
 * by object id slipped past the shadowing and the mirror then produced
 * values outside the axis entirely, both pedals pinned at the pressed end,
 * which is the 0.1.6 regression a tester caught within the hour.
 */
static int
pedal_range(struct t150_device *d, int axis, DWORD ofs)
{
	DIPROPRANGE r;

	memset(&r, 0, sizeof(r));
	r.diph.dwSize = sizeof(r);
	r.diph.dwHeaderSize = sizeof(DIPROPHEADER);
	r.diph.dwHow = DIPH_BYOFFSET;
	r.diph.dwObj = ofs;
	if (FAILED(IDirectInputDevice8_GetProperty(d->inner, DIPROP_RANGE,
	    &r.diph)))
		return 0;
	d->range_min[axis] = r.lMin;
	d->range_max[axis] = r.lMax;

	return 1;
}

/*
 * Which pedals there are and the range each is in. Asked by the calls that
 * can change the answer, once the change is made and before they return, and
 * not left to the next read: one on another thread, in the middle of a
 * change, would ask too early and leave the old range in use. One thread at a
 * time, or two that each change a range could cross, and the slower would
 * keep the answer it had before the other's change. A read that overlaps a
 * change can still mix the old range with the new, but none after it does.
 */
static SRWLOCK ranges_lock = SRWLOCK_INIT;

static void
pedal_ranges_refresh(struct t150_device *d)
{
	DWORD brake = d->brake_ofs;
	int found, gas;

	/*
	 * Only in a stock format. In any other an offset means whatever the
	 * game said, and SetDataFormat has logged that one already.
	 */
	if (!pedals_wanted(d) || !stock_format(d->df_size))
		return;

	AcquireSRWLockExclusive(&ranges_lock);

	/*
	 * The same question answers both halves. An axis that is not there
	 * has no range to report, so a failure here says the pedal this
	 * build expects is absent, and the honest response is to leave out
	 * what needs it and say so rather than transform a field nothing
	 * writes. That is the shape of the bug this replaced.
	 *
	 * The answer is decided fresh every time, never latched. This asks
	 * by offset, and an offset means whatever the current data format
	 * says it means, so a game that sets a custom format and then a
	 * stock one gets a different and equally correct answer each time.
	 * A latch would carry the first answer into the second format and
	 * disable the corrections for the life of the process.
	 */
	if (is_t150(&d->product)) {
		found = pedal_range(d, PEDAL_BRAKE, OFS_Y);
	} else {
		brake = OFS_RX;
		if (!(found = pedal_range(d, PEDAL_BRAKE, brake))) {
			brake = OFS_RZ;
			found = pedal_range(d, PEDAL_BRAKE, brake);
		}
	}
	gas = pedal_range(d, PEDAL_GAS, d->gas_ofs);

	/* Say it once per change of answer rather than at every call. */
	if (found != d->brake_found || gas != d->gas_found ||
	    brake != d->brake_ofs)
		t150_log("brake %s at offset %lu, accelerator %s at offset "
		    "%lu, swap and invert %s\n", found ? "found" : "absent",
		    (unsigned long)brake, gas ? "found" : "absent",
		    (unsigned long)d->gas_ofs,
		    found && gas ? "possible" : "not possible");
	d->brake_ofs = brake;
	d->brake_found = found;
	d->gas_found = gas;

	ReleaseSRWLockExclusive(&ranges_lock);
}

/*
 * The brake with its travel ended early: full at brake_full percent of it and
 * in proportion before. A released pedal is at the top of its range on every
 * wheel here, so the travel is counted down from there, and this comes before
 * a swap moves the value or a mirror turns it round.
 */
static LONG
brake_scale(const struct t150_device *d, LONG v)
{
	LONGLONG max = d->range_max[PEDAL_BRAKE];
	LONGLONG min = d->range_min[PEDAL_BRAKE];
	LONGLONG out = max - (max - v) * 100 / d->brake_full;

	/* An event from before a change of range can be past the top. */
	if (out > max)
		return (LONG)max;

	return (LONG)(out < min ? min : out);
}

/*
 * A swapped pedal's value in the range of the place it goes to, which a game
 * may have set apart from the other's. Its travel is counted down from the
 * top as the brake's is, so released and fully pressed stay exact. Past
 * either end, as an event from before a change of range can be, is that end.
 */
static LONG
pedal_move(const struct t150_device *d, int from, int to, LONG v)
{
	LONGLONG down = (LONGLONG)d->range_max[from] - v;
	LONGLONG have = (LONGLONG)d->range_max[from] - d->range_min[from];
	LONGLONG want = (LONGLONG)d->range_max[to] - d->range_min[to];

	/* A range of one value has no travel in it, and reads released. */
	if (down <= 0 || have == 0)
		return d->range_max[to];
	if (down >= have)
		return d->range_min[to];

	/* Unsigned, for two ranges of 32 bits multiply into all 64. */
	return (LONG)(d->range_max[to] -
	    (LONGLONG)((ULONGLONG)down * (ULONGLONG)want / (ULONGLONG)have));
}

/* Mirror a value inside the range DirectInput reports for that axis. */
static LONG
pedal_flip(const struct t150_device *d, int axis, LONG v)
{
	return d->range_min[axis] + d->range_max[axis] - v;
}

static HRESULT WINAPI
dev_GetDeviceState(IDirectInputDevice8W *self, DWORD len, LPVOID data)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr;

	hr = after_read(d,
	    IDirectInputDevice8_GetDeviceState(d->inner, len, data));
	if (hr == DI_OK && pedals_apply(d, len)) {
		LONG *brake = (LONG *)((char *)data + d->brake_ofs);
		LONG *gas = (LONG *)((char *)data + d->gas_ofs);

		*brake = brake_scale(d, *brake);
		/* That needs only the brake, and the rest both pedals. */
		if (!d->gas_found)
			return hr;
		if (d->pedal_swap) {
			LONG tmp = pedal_move(d, PEDAL_BRAKE, PEDAL_GAS,
			    *brake);

			*brake = pedal_move(d, PEDAL_GAS, PEDAL_BRAKE, *gas);
			*gas = tmp;
		}
		if (d->pedal_invert) {
			*brake = pedal_flip(d, PEDAL_BRAKE, *brake);
			*gas = pedal_flip(d, PEDAL_GAS, *gas);
		}
	}

	return hr;
}

static HRESULT WINAPI
dev_GetDeviceData(IDirectInputDevice8W *self, DWORD len,
    LPDIDEVICEOBJECTDATA data, LPDWORD inout, DWORD flags)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr;
	DWORD i;

	hr = after_read(d, IDirectInputDevice8_GetDeviceData(d->inner, len,
	    data, inout, flags));
	if (hr != DI_OK && hr != DI_BUFFEROVERFLOW)
		return hr;

	/*
	 * Buffered events carry the offset the value belongs to, so the swap
	 * here is a relabel, a change on one pedal reported as a change on
	 * the other and in its range, and the inversion mirrors the value
	 * inside that same range, matching what GetDeviceState returns.
	 *
	 * The caller chose the element size and DirectInput accepts the DX3
	 * one, four DWORDs with no uAppData, which is eight bytes shorter
	 * than the struct this parameter is typed as. Indexing that type
	 * would step past the end of the caller's array on the second event
	 * and write there, so the stride is the size the caller gave. dwOfs
	 * and dwData are the first two fields of both forms.
	 */
	if (data != NULL && inout != NULL && len >= EVENT_DX3 &&
	    pedals_apply(d, d->df_size)) {
		for (i = 0; i < *inout; i++) {
			DWORD *ofs = (DWORD *)((char *)data + (size_t)i * len);
			DWORD *val = ofs + 1;
			int axis;

			if (*ofs == d->brake_ofs)
				axis = PEDAL_BRAKE;
			else if (*ofs == d->gas_ofs)
				axis = PEDAL_GAS;
			else
				continue;

			if (axis == PEDAL_BRAKE)
				*val = (DWORD)brake_scale(d, (LONG)*val);
			if (!d->gas_found)
				continue;
			if (d->pedal_swap) {
				int to = axis == PEDAL_BRAKE ? PEDAL_GAS :
				    PEDAL_BRAKE;

				*val = (DWORD)pedal_move(d, axis, to,
				    (LONG)*val);
				*ofs = to == PEDAL_BRAKE ? d->brake_ofs :
				    d->gas_ofs;
				axis = to;
			}
			if (d->pedal_invert)
				*val = (DWORD)pedal_flip(d, axis, (LONG)*val);
		}
	}

	return hr;
}

/* The names an axis can have, for the set of those the wheel has here. */
static const GUID * const axis_names[] = {
	&GUID_XAxis, &GUID_YAxis, &GUID_ZAxis, &GUID_RxAxis, &GUID_RyAxis,
	&GUID_RzAxis, &GUID_Slider
};
#define AXIS_NAMES	(sizeof(axis_names) / sizeof(axis_names[0]))

static BOOL CALLBACK
note_axis(LPCDIDEVICEOBJECTINSTANCEW o, LPVOID ref)
{
	DWORD *have = ref;
	size_t i;

	for (i = 0; i < AXIS_NAMES; i++)
		if (IsEqualGUID(&o->guidType, axis_names[i]))
			*have |= (DWORD)1 << i;

	return DIENUM_CONTINUE;
}

/*
 * The name the wheel has here for the axis Windows calls want. A name it has
 * here for some other axis becomes one nothing has, so that a game looking
 * for it finds no axis, as on Windows.
 */
static const GUID *
bottle_name(const struct t150_device *d, DWORD have, const GUID *want)
{
	static const GUID nothing = { 0, 0, 0, { 0 } };
	size_t i;

	for (i = 0; i < AXIS_NAMES; i++)
		if ((have & (DWORD)1 << i) != 0 &&
		    IsEqualGUID(windows_name(d, axis_names[i]), want))
			return axis_names[i];

	return windows_name(d, want) == want ? want : &nothing;
}

/*
 * The game's data format, with each axis asked for by the name it has here.
 * DirectInput then puts every pedal where the game expects it on Windows, in
 * the state, in the events and for whatever is asked by offset, and does so
 * in a format of the game's own as in a stock one.
 */
static HRESULT
set_windows_format(struct t150_device *d, LPCDIDATAFORMAT df)
{
	DIDATAFORMAT mine;
	DIOBJECTDATAFORMAT *obj;
	DWORD have = 0, i;
	HRESULT hr;

	/* One with nothing to rename, or that DirectInput will refuse. */
	if (df == NULL || df->dwSize != sizeof(mine) ||
	    df->dwObjSize != sizeof(*obj) || df->dwNumObjs == 0 ||
	    df->rgodf == NULL)
		return IDirectInputDevice8_SetDataFormat(d->inner, df);

	if (FAILED(hr = IDirectInputDevice8_EnumObjects(d->inner, note_axis,
	    &have, DIDFT_AXIS)))
		return hr;
	if ((obj = calloc(df->dwNumObjs, sizeof(*obj))) == NULL)
		return DIERR_OUTOFMEMORY;

	memcpy(obj, df->rgodf, df->dwNumObjs * sizeof(*obj));
	for (i = 0; i < df->dwNumObjs; i++)
		if (obj[i].pguid != NULL)
			obj[i].pguid = bottle_name(d, have, obj[i].pguid);

	mine = *df;
	mine.rgodf = obj;
	hr = IDirectInputDevice8_SetDataFormat(d->inner, &mine);
	free(obj);

	return hr;
}

static HRESULT WINAPI
dev_SetDataFormat(IDirectInputDevice8W *self, LPCDIDATAFORMAT df)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr;

	hr = d->windows ? set_windows_format(d, df) :
	    IDirectInputDevice8_SetDataFormat(d->inner, df);
	if (hr == DI_OK && df != NULL) {
		d->df_size = df->dwDataSize;
		pedal_ranges_refresh(d);
		if (pedals_wanted(d) && !stock_format(df->dwDataSize))
			t150_log("custom data format (%lu bytes), the "
			    "pedals' values left as they are\n",
			    (unsigned long)df->dwDataSize);
	}

	return hr;
}

static HRESULT WINAPI
dev_SetEventNotification(IDirectInputDevice8W *self, HANDLE ev)
{
	return IDirectInputDevice8_SetEventNotification(INNER(self), ev);
}

static HRESULT WINAPI
dev_SetCooperativeLevel(IDirectInputDevice8W *self, HWND hwnd, DWORD flags)
{
	struct t150_device *d = from_iface(self);
	HRESULT hr;

	hr = IDirectInputDevice8_SetCooperativeLevel(d->inner, hwnd, flags);
	if (SUCCEEDED(hr))
		d->reads_only = (flags & DISCL_EXCLUSIVE) == 0;

	return hr;
}

static HRESULT WINAPI
dev_GetObjectInfo(IDirectInputDevice8W *self, LPDIDEVICEOBJECTINSTANCEW obj,
    DWORD how, DWORD flags)
{
	HRESULT hr;

	hr = IDirectInputDevice8_GetObjectInfo(INNER(self), obj, how, flags);

	/* What EnumObjects says of it, for a caller that asks directly. */
	if (hr == DI_OK && obj != NULL) {
		if (is_wheel_axis(obj))
			mark_actuator(obj);
		obj->guidType = *windows_name(from_iface(self),
		    &obj->guidType);
	}

	return hr;
}

static HRESULT WINAPI
dev_GetDeviceInfo(IDirectInputDevice8W *self, LPDIDEVICEINSTANCEW inst)
{
	HRESULT hr = IDirectInputDevice8_GetDeviceInfo(INNER(self), inst);

	/*
	 * The same answer the enumeration gave. Only the wheel is wrapped, so
	 * there is nothing else this can reach, and guidInstance is at the
	 * same offset in the ANSI structure a game may have handed in.
	 *
	 * A wheel the daemon is not holding is never wrapped and so never
	 * comes through here, and reports what DirectInput calls it. That
	 * costs nothing: what a game stores is what the enumeration gave it,
	 * and the enumeration substitutes whether or not the daemon answers.
	 */
	if (SUCCEEDED(hr) && inst != NULL &&
	    t150_instance_for(&inst->guidProduct) != NULL)
		inst->guidInstance = *t150_instance_for(&inst->guidProduct);

	return hr;
}

static HRESULT WINAPI
dev_RunControlPanel(IDirectInputDevice8W *self, HWND owner, DWORD flags)
{
	return IDirectInputDevice8_RunControlPanel(INNER(self), owner, flags);
}

static HRESULT WINAPI
dev_Initialize(IDirectInputDevice8W *self, HINSTANCE inst, DWORD ver,
    REFGUID guid)
{
	return IDirectInputDevice8_Initialize(INNER(self), inst, ver, guid);
}

static HRESULT WINAPI
dev_CreateEffect(IDirectInputDevice8W *self, REFGUID guid, LPCDIEFFECT eff,
    LPDIRECTINPUTEFFECT *out, LPUNKNOWN outer)
{
	HRESULT hr;

	if (outer != NULL)
		return CLASS_E_NOAGGREGATION;
	if (out == NULL)
		return E_POINTER;

	/*
	 * The line that says which of the four possible failures is happening.
	 * cAxes and cbTypeSpecificParams are the two fields that decide
	 * whether a condition effect arrives with real coefficients or with
	 * the zeros a caller produces when it believes the device has no
	 * force feedback axis. RESEARCH.md B13.
	 */
	if (eff != NULL)
		t150_log("CreateEffect %08lx flags 0x%08lx cAxes %lu "
		    "typeparams %lu\n", (unsigned long)guid->Data1,
		    (unsigned long)eff->dwFlags, (unsigned long)eff->cAxes,
		    (unsigned long)eff->cbTypeSpecificParams);
	else
		t150_log("CreateEffect %08lx with no parameters\n",
		    (unsigned long)guid->Data1);

	hr = t150_effect_create(from_iface(self), guid, eff, out);
	if (FAILED(hr))
		t150_log("CreateEffect refused, hr 0x%08lx\n",
		    (unsigned long)hr);

	return hr;
}

static HRESULT WINAPI
dev_EnumEffects(IDirectInputDevice8W *self, LPDIENUMEFFECTSCALLBACKW cb,
    LPVOID ref, DWORD type)
{
	struct t150_device *d = from_iface(self);
	BOOL (WINAPI *fn)(const void *, void *) = (void *)cb;
	size_t i;
	DWORD want;

	if (cb == NULL)
		return E_POINTER;

	/*
	 * Mask before comparing, the way Wine does, and compare the masked
	 * value: the reduction was added but the test below still used the
	 * raw type, so a caller asking for DIEFT_ALL with any flag bit set,
	 * DIEFT_FFATTACK say, failed "not DIEFT_ALL" and then matched
	 * nothing, because no entry has a type nibble of zero. That is an
	 * empty enumeration returned as DI_OK. SDL treats no supported
	 * effects as a fatal error and abandons force feedback for the
	 * device, so it was a silent way to lose everything. No caller is
	 * known to pass that combination today.
	 */
	want = DIEFT_GETTYPE(type);
	t150_log("EnumEffects type 0x%08lx\n", (unsigned long)type);

	for (i = 0; i < sizeof(effects) / sizeof(effects[0]); i++) {
		union {
			DIEFFECTINFOW w;
			DIEFFECTINFOA a;
		} info;

		if (want != DIEFT_ALL && DIEFT_GETTYPE(effects[i].type) != want)
			continue;

		memset(&info, 0, sizeof(info));
		if (d->wide)
			info.w.dwSize = sizeof(DIEFFECTINFOW);
		else
			info.a.dwSize = sizeof(DIEFFECTINFOA);
		fill_info(&effects[i], &info, d->wide);

		if (fn(&info, ref) == DIENUM_STOP)
			break;
	}

	return DI_OK;
}

static HRESULT WINAPI
dev_GetEffectInfo(IDirectInputDevice8W *self, LPDIEFFECTINFOW info, REFGUID guid)
{
	struct t150_device *d = from_iface(self);
	size_t i;

	if (info == NULL)
		return E_POINTER;
	/*
	 * fill_info writes a whole DIEFFECTINFO, name and all, so the caller
	 * has to have said it passed one. Every other place in this file that
	 * writes into a caller's struct checks its size first, and Wine
	 * answers DIERR_INVALIDPARAM here for anything else.
	 */
	if (info->dwSize != (d->wide ? sizeof(DIEFFECTINFOW) :
	    sizeof(DIEFFECTINFOA)))
		return DIERR_INVALIDPARAM;

	for (i = 0; i < sizeof(effects) / sizeof(effects[0]); i++) {
		if (!IsEqualGUID(effects[i].guid, guid))
			continue;
		fill_info(&effects[i], info, d->wide);
		return DI_OK;
	}

	return DIERR_DEVICENOTREG;
}

/*
 * The device level status, out of what this proxy actually knows.
 *
 * It used to be two constants. DIGFFS_EMPTY says the device holds no effects
 * and was set on every answer, including with sixteen slots downloaded, which
 * is the one flag a game is most likely to act on; DIGFFS_STOPPED and
 * DIGFFS_PAUSED were never set at all, so a game that paused and asked was
 * told its forces were running.
 *
 * The power and actuator halves are the honest limit of this. Whether a wheel
 * is on the bus is the daemon's knowledge and no opcode carries it back:
 * T150_OP_STATE is declared in proto.h and implemented nowhere, and the daemon
 * only ever answers a frame. So the connection is what these describe, and
 * that is not nothing - with no daemon there is certainly no force feedback -
 * but a wheel unplugged under a live daemon still reads as powered. A game
 * that wants the truth gets it from Download, which does fail while the wheel
 * is away.
 *
 * A pause is reported as actuators off rather than on, because that is what
 * the proxy did to the wheel: DISFFC_PAUSE has no opcode of its own and is
 * sent as a stop-everything.
 */
DWORD
t150_ff_state(int online, int downloaded, int playing, int paused, int off)
{
	DWORD st;

	if (!online)
		return DIGFFS_POWEROFF | DIGFFS_ACTUATORSOFF | DIGFFS_EMPTY |
		    DIGFFS_STOPPED;

	st = DIGFFS_POWERON;
	st |= paused || off ? DIGFFS_ACTUATORSOFF : DIGFFS_ACTUATORSON;
	if (paused)
		st |= DIGFFS_PAUSED;
	else if (!playing)
		st |= DIGFFS_STOPPED;
	if (!downloaded)
		st |= DIGFFS_EMPTY;

	return st;
}

static HRESULT WINAPI
dev_GetForceFeedbackState(IDirectInputDevice8W *self, LPDWORD out)
{
	int up, downloaded, playing, paused, off;

	(void)self;

	if (out == NULL)
		return E_POINTER;

	(void)t150_client_state(&up);
	t150_effect_survey(&downloaded, &playing, &paused, &off);
	*out = t150_ff_state(up, downloaded, playing, paused, off);

	return DI_OK;
}

static HRESULT WINAPI
dev_SendForceFeedbackCommand(IDirectInputDevice8W *self, DWORD flags)
{
	/* Nothing here is per device: the daemon's slots are per connection. */
	(void)self;

	/*
	 * These mean different things and used to be sent as the same op.
	 * RESET stops and releases every effect; STOPALL stops them and
	 * leaves them downloaded, so a game that pauses with STOPALL can
	 * start the same effects again. Sending STOPALL as a reset destroyed
	 * the slots underneath it.
	 */
	/*
	 * A stop that could not be delivered because the wheel is not there
	 * is a stop that has already happened: an absent wheel renders
	 * nothing. Answering DIERR_INPUTLOST instead sent a game that was
	 * merely tidying up into a recovery it cannot complete, and these
	 * three are exactly the calls a game makes while reinitialising
	 * force feedback after being told its input was lost.
	 */
	if (flags & DISFFC_RESET) {
		(void)t150_client_call(T150_OP_RESET, NULL, 0);
		/*
		 * A reset releases the slots, so what the daemon holds is
		 * nothing and the next upload has to say so again. STOPALL and
		 * the pause below leave every effect downloaded, which is the
		 * whole difference between them, and neither is this.
		 */
		t150_effect_all_unloaded();
	} else if (flags & DISFFC_STOPALL) {
		(void)t150_client_call(T150_OP_STOP_ALL, NULL, 0);
	}

	/*
	 * Pause and actuators-off have no wire opcode of their own, and
	 * answering DI_OK while the wheel carried on pulling was the wrong
	 * way to be wrong: a game that pauses believes the wheel went quiet.
	 * Stop everything instead, which is the closest honest thing the
	 * protocol can do and errs towards a still wheel. The effects stay
	 * downloaded, so a continue only has to start them again.
	 *
	 * With the actuators off they go on playing as far as the game can
	 * tell, and whatever it starts meanwhile waits for them to be on: see
	 * t150_effect_actuators.
	 */
	if (flags & DISFFC_SETACTUATORSOFF) {
		t150_effect_actuators(T150_OFF_GAME, 0);
		if (!(flags & DISFFC_PAUSE))
			(void)t150_client_call(T150_OP_STOP_ALL, NULL, 0);
	}
	if (flags & DISFFC_PAUSE) {
		(void)t150_client_call(T150_OP_STOP_ALL, NULL, 0);
		/*
		 * Remembering which were running, because a stop-everything
		 * names no effect and nothing else can tell the continue below
		 * what to put back. This cleared the flag outright, so a game
		 * that paused was left with no force feedback for the rest of
		 * its run: the pause said the effects stayed downloaded and
		 * the continue then did nothing at all.
		 */
		t150_effect_all_paused();
	} else if (flags & (DISFFC_RESET | DISFFC_STOPALL)) {
		/*
		 * The game's effects are stopped now and only the device knows
		 * it: these name no effect, so the objects would otherwise
		 * still believe they were playing and be started again by the
		 * replay that follows a reconnect.
		 */
		t150_effect_all_stopped();
	}

	/*
	 * And the other half of each. The slots are still there, so this is a
	 * start each and nothing more.
	 */
	if (flags & DISFFC_SETACTUATORSON)
		t150_effect_actuators(T150_OFF_GAME, 1);
	if (flags & DISFFC_CONTINUE)
		t150_effect_all_continued();

	return DI_OK;
}

static HRESULT WINAPI
dev_EnumCreatedEffectObjects(IDirectInputDevice8W *self,
    LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb, LPVOID ref, DWORD fl)
{
	if (cb == NULL)
		return DIERR_INVALIDPARAM;
	/* The only flag DirectInput defines here is none at all. */
	if (fl != 0)
		return DIERR_INVALIDPARAM;

	/*
	 * This used to answer DI_OK without calling the callback once, which
	 * is the worst of the three things it could have done: a game walks
	 * its effects to stop or release them before letting the device go,
	 * and was being told it had finished a job it never started.
	 */
	return t150_effect_enum(from_iface(self), cb, ref);
}

/*
 * Read for the revs a Logitech SDK title sends here, and passed on as it
 * always was: Wine answers DI_OK and drops it, and the game's answer stays
 * Wine's. See leds.c.
 */
static HRESULT WINAPI
dev_Escape(IDirectInputDevice8W *self, LPDIEFFESCAPE esc)
{
	t150_leds_escape(esc);

	return IDirectInputDevice8_Escape(INNER(self), esc);
}

static HRESULT WINAPI
dev_Poll(IDirectInputDevice8W *self)
{
	return after_read(from_iface(self),
	    IDirectInputDevice8_Poll(INNER(self)));
}

static HRESULT WINAPI
dev_SendDeviceData(IDirectInputDevice8W *self, DWORD len,
    LPCDIDEVICEOBJECTDATA data, LPDWORD inout, DWORD fl)
{
	return IDirectInputDevice8_SendDeviceData(INNER(self), len, data, inout,
	    fl);
}

static HRESULT WINAPI
dev_EnumEffectsInFile(IDirectInputDevice8W *self, LPCWSTR file,
    LPDIENUMEFFECTSINFILECALLBACK cb, LPVOID ref, DWORD flags)
{
	return IDirectInputDevice8_EnumEffectsInFile(INNER(self), file, cb, ref,
	    flags);
}

static HRESULT WINAPI
dev_WriteEffectToFile(IDirectInputDevice8W *self, LPCWSTR file, DWORD entries,
    LPDIFILEEFFECT eft, DWORD flags)
{
	return IDirectInputDevice8_WriteEffectToFile(INNER(self), file, entries,
	    eft, flags);
}

static HRESULT WINAPI
dev_BuildActionMap(IDirectInputDevice8W *self, LPDIACTIONFORMATW fmt,
    LPCWSTR user, DWORD flags)
{
	return IDirectInputDevice8_BuildActionMap(INNER(self), fmt, user, flags);
}

static HRESULT WINAPI
dev_SetActionMap(IDirectInputDevice8W *self, LPDIACTIONFORMATW fmt,
    LPCWSTR user, DWORD flags)
{
	return IDirectInputDevice8_SetActionMap(INNER(self), fmt, user, flags);
}

static HRESULT WINAPI
dev_GetImageInfo(IDirectInputDevice8W *self, LPDIDEVICEIMAGEINFOHEADERW hdr)
{
	return IDirectInputDevice8_GetImageInfo(INNER(self), hdr);
}

static const IDirectInputDevice8WVtbl device_vtbl = {
	dev_QueryInterface,
	dev_AddRef,
	dev_Release,
	dev_GetCapabilities,
	dev_EnumObjects,
	dev_GetProperty,
	dev_SetProperty,
	dev_Acquire,
	dev_Unacquire,
	dev_GetDeviceState,
	dev_GetDeviceData,
	dev_SetDataFormat,
	dev_SetEventNotification,
	dev_SetCooperativeLevel,
	dev_GetObjectInfo,
	dev_GetDeviceInfo,
	dev_RunControlPanel,
	dev_Initialize,
	dev_CreateEffect,
	dev_EnumEffects,
	dev_GetEffectInfo,
	dev_GetForceFeedbackState,
	dev_SendForceFeedbackCommand,
	dev_EnumCreatedEffectObjects,
	dev_Escape,
	dev_Poll,
	dev_SendDeviceData,
	dev_EnumEffectsInFile,
	dev_WriteEffectToFile,
	dev_BuildActionMap,
	dev_SetActionMap,
	dev_GetImageInfo
};

/*
 * A setting of the proxy's own, as one word, empty for none. A bottle's own
 * variable wins, empty included, which a zero length does not tell from none:
 * only the error says the variable is not there. Without one, the menu's row,
 * which it keeps beside the endpoint so that one choice reaches every bottle
 * and needs nothing written into any of them.
 */
static void
read_setting(const char *env, const char *file, char *v, DWORD len)
{
	DWORD n;

	SetLastError(ERROR_SUCCESS);
	n = GetEnvironmentVariableA(env, v, len);
	if (n == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND &&
	    t150_client_setting(file, v, len) == 0)
		n = (DWORD)strlen(v);
	if (n == 0 || n >= len)
		v[0] = '\0';
}

/* The percent T150_BRAKE names, or the whole travel when it names none. */
static int
brake_percent(const char *v)
{
	char *end;
	long n = strtol(v, &end, 10);

	if (end == v || *end != '\0' || n < BRAKE_FULL_MIN || n > 100)
		return 100;

	return (int)n;
}

HRESULT
t150_device_wrap(IDirectInputDevice8W *inner, int wide, const GUID *product,
    void **out)
{
	struct t150_device *d;
	char v[16];

	if ((d = calloc(1, sizeof(*d))) == NULL)
		return E_OUTOFMEMORY;

	d->vtbl = &device_vtbl;
	d->inner = inner;
	d->refs = 1;
	d->uses = 1;
	d->wide = wide;
	d->product = *product;
	d->gain = T150_DI_MAX;
	d->autocenter = DIPROPAUTOCENTER_ON;

	/*
	 * Both corrections are off by default, and that is a decision taken
	 * twice the hard way. The swap and the mirror each shipped on, and
	 * each regressed a working setup: a game that binds pedals by asking
	 * the player to press them has already resolved both the labels and
	 * the direction, and rewriting its input underneath re-crosses what it
	 * got right. Assetto Corsa bound this wheel correctly against the raw
	 * layout and every default here has made it worse.
	 *
	 * So the proxy stays what it says it is, a force feedback proxy that
	 * forwards input untouched, and the corrections are there for a game
	 * that assumes the common convention and offers no way to rebind:
	 * swap for the labels, invert for the rest position, full for both.
	 * RESEARCH.md A41. The Windows layout is a choice for the same reason:
	 * it moves the pedals of a game that has them bound already.
	 */
	read_setting("T150_PEDALS", "pedals", v, sizeof(v));
	if (strcmp(v, "swap") == 0)
		d->pedal_swap = 1;
	else if (strcmp(v, "invert") == 0)
		d->pedal_invert = 1;
	else if (strcmp(v, "full") == 0)
		d->pedal_swap = d->pedal_invert = 1;
	else if (strcmp(v, "windows") == 0)
		d->windows = 1;

	read_setting("T150_BRAKE", "brake", v, sizeof(v));
	d->brake_full = brake_percent(v);

	/* DirectInput's default axis range, replaced by asking dinput. */
	d->brake_found = d->gas_found = 1;
	d->brake_ofs = is_t150(product) ? OFS_Y : OFS_RX;
	d->gas_ofs = !d->windows ? OFS_Z : is_t150(product) ? OFS_RZ : OFS_Y;
	d->range_min[PEDAL_BRAKE] = 0;
	d->range_max[PEDAL_BRAKE] = 65535;
	d->range_min[PEDAL_GAS] = 0;
	d->range_max[PEDAL_GAS] = 65535;

	/*
	 * One line that says which build is in the bottle and what it is
	 * doing to the pedals, because test 20 was spent unable to tell two
	 * proxy versions apart from their logs.
	 */
	t150_log("proxy %s, pedal swap %s, invert %s, Windows layout %s, "
	    "brake full at %d%%\n", T150_PROXY_VERSION,
	    d->pedal_swap ? "on" : "off", d->pedal_invert ? "on" : "off",
	    d->windows ? "on" : "off", d->brake_full);

	*out = d;

	return DI_OK;
}
