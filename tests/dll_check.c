/*
 * dll_check - what the proxy can be checked for without a wheel.
 *
 * Three parts. The first unit tests the DIEFFECT conversion, which is the
 * fiddliest code in the proxy and the part most likely to be quietly wrong:
 * a direction handled badly produces a game that reports success and a wheel
 * that does nothing.
 *
 * The second runs the pedal settings over a stand-in for each wheel.
 *
 * The third loads the built DLL the way a game would, with a copy of the
 * real dinput8 beside it under the name the proxy chain-loads, and checks
 * that both doors into it work and that with no daemon listening it stays
 * out of the way.
 *
 * This runs on Windows, in CI. It cannot prove anything about a wheel.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "proxy.h"

/* What DllMain calls, and has no header to say so. */
void	t150_client_init_lock(void);
void	t150_device_init_lock(void);
void	t150_effect_init_lock(void);

static int failures;

static void
fail(const char *what)
{
	fprintf(stderr, "FAIL %s\n", what);
	failures++;
}

static void
check_u32(const char *what, uint32_t got, uint32_t want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s: want %lu, got %lu\n", what,
	    (unsigned long)want, (unsigned long)got);
	failures++;
}

static void
check_i32(const char *what, int32_t got, int32_t want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s: want %ld, got %ld\n", what, (long)want,
	    (long)got);
	failures++;
}

#define ALL_PARAMS							\
	(DIEP_DURATION | DIEP_STARTDELAY | DIEP_GAIN | DIEP_DIRECTION |	\
	 DIEP_ENVELOPE | DIEP_TYPESPECIFICPARAMS)

static void
test_direction(void)
{
	struct t150_effect ef;
	DIEFFECT eff;
	LONG dir[2];

	memset(&eff, 0, sizeof(eff));
	eff.dwSize = sizeof(eff);
	eff.rglDirection = dir;

	/*
	 * One axis is the case that matters, because a wheel has one axis and
	 * DirectInput's direction array is degenerate there: the side lives
	 * in the sign of the magnitude. Taking the direction literally would
	 * hand the encoder due north, which projects onto no force at all.
	 */
	memset(&ef, 0, sizeof(ef));
	eff.cAxes = 1;
	eff.dwFlags = DIEFF_CARTESIAN;
	dir[0] = 0;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("one axis is due east", ef.direction, 9000);

	dir[0] = -1;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("one negative axis is due west", ef.direction, 27000);

	/*
	 * Only cartesian is degenerate on one axis. A polar or spherical
	 * angle means the same thing whatever the axis count, and dropping it
	 * puts every force on the same side. SDL sends exactly this shape,
	 * one axis and a real polar angle, once an axis is marked as a force
	 * feedback actuator.
	 */
	eff.dwFlags = DIEFF_POLAR;
	dir[0] = 18000;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("one axis keeps its polar angle", ef.direction, 18000);

	dir[0] = -9000;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("one axis wraps a negative polar angle", ef.direction, 27000);

	eff.dwFlags = DIEFF_SPHERICAL;
	dir[0] = 0;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("one axis keeps its spherical angle", ef.direction, 9000);

	/* No direction at all is still due east rather than due north. */
	eff.dwFlags = DIEFF_POLAR;
	eff.cAxes = 0;
	eff.rglDirection = NULL;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("no axes and no direction is due east", ef.direction, 9000);
	eff.rglDirection = dir;

	/* Polar is already in our units. */
	eff.cAxes = 2;
	eff.dwFlags = DIEFF_POLAR;
	dir[0] = 27000;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("polar passes through", ef.direction, 27000);

	dir[0] = -9000;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("a negative polar angle wraps", ef.direction, 27000);

	/* Cartesian, measured from the axis pointing away from the player. */
	eff.dwFlags = DIEFF_CARTESIAN;
	dir[0] = 1;
	dir[1] = 0;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("cartesian +x is east", ef.direction, 9000);

	dir[0] = -1;
	dir[1] = 0;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("cartesian -x is west", ef.direction, 27000);

	dir[0] = 0;
	dir[1] = -1;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("cartesian -y is north", ef.direction, 0);

	/* Spherical is polar turned a quarter turn. */
	eff.dwFlags = DIEFF_SPHERICAL;
	dir[0] = 0;
	t150_effect_convert(&ef, &eff, DIEP_DIRECTION);
	check_u32("spherical zero is east", ef.direction, 9000);
}

/*
 * A direction survives being read back out and written in again.
 *
 * GetParameters answered in polar whatever the caller asked for, and rewrote
 * the caller's flags to say polar. That breaks the read-modify-write pattern
 * that exists so members the caller does not touch survive: a game filling a
 * DIEFFECT with DIEFF_CARTESIAN, reading everything, changing only the
 * magnitude and writing it back handed direction_of a polar angle in a struct
 * still flagged cartesian. On one axis that is read as a sign, so a force
 * pointing left came back as a large positive number and pushed right.
 *
 * The two halves are t150_direction_out and t150_effect_convert, so the round
 * trip can be checked here without a device.
 */
static void
test_direction_round_trip(void)
{
	static const uint32_t dirs[] = { 0, 4500, 9000, 18000, 22500, 27000, 31500 };
	static const DWORD systems[] = { DIEFF_POLAR, DIEFF_SPHERICAL,
	    DIEFF_CARTESIAN };
	size_t i, j;

	for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		for (j = 0; j < sizeof(systems) / sizeof(systems[0]); j++) {
			struct t150_effect ef;
			DIEFFECT p;
			LONG axes[2] = { 0, 0 };
			DWORD naxes = systems[j] == DIEFF_CARTESIAN ? 2 : 1;

			t150_direction_out(dirs[i], systems[j], axes, naxes);

			memset(&ef, 0, sizeof(ef));
			memset(&p, 0, sizeof(p));
			p.dwSize = sizeof(p);
			p.dwFlags = systems[j];
			p.cAxes = naxes;
			p.rglDirection = axes;
			t150_effect_convert(&ef, &p, DIEP_DIRECTION);

			/*
			 * Cartesian on two axes goes through sin, cos and
			 * atan2, so it comes back within a rounding step
			 * rather than exactly. A whole degree is far tighter
			 * than the wheel can tell: t150_dir_sin feeds one
			 * signed byte.
			 */
			if (dirs[i] > ef.direction ?
			    dirs[i] - ef.direction > 100 :
			    ef.direction - dirs[i] > 100) {
				fprintf(stderr, "FAIL direction %lu in system "
				    "0x%lx came back as %lu\n",
				    (unsigned long)dirs[i],
				    (unsigned long)systems[j],
				    (unsigned long)ef.direction);
				failures++;
			}
		}
	}

	/* One axis carries a side and not an angle, so only the side survives. */
	{
		struct t150_effect ef;
		DIEFFECT p;
		LONG axis = 0;

		t150_direction_out(27000, DIEFF_CARTESIAN, &axis, 1);
		if (axis >= 0) {
			fprintf(stderr, "FAIL a westward force is not negative "
			    "on one cartesian axis\n");
			failures++;
		}
		memset(&ef, 0, sizeof(ef));
		memset(&p, 0, sizeof(p));
		p.dwSize = sizeof(p);
		p.dwFlags = DIEFF_CARTESIAN;
		p.cAxes = 1;
		p.rglDirection = &axis;
		t150_effect_convert(&ef, &p, DIEP_DIRECTION);
		check_u32("one cartesian axis keeps its side", ef.direction,
		    27000);
	}
}

/*
 * A DIEFFECT that ends before dwStartDelay is not read past its end.
 *
 * That member is the one DirectInput 6 added, so a caller built against the
 * older headers passes a struct which stops before it, and dwSize is how it
 * says which it has. Both guards, on the way in at t150_effect_convert and on
 * the way out at eff_GetParameters, exist for a memory safety defect a
 * previous audit found, and RESEARCH.md records it as one of two.
 *
 * Every DIEFFECT this file built set dwSize to sizeof(DIEFFECT), so the guard
 * was never taken in its false direction: someone simplifying that function
 * could drop the test, since the flags argument already looks like it names
 * the field, and the whole suite would stay green while a DirectX 5 era game
 * had eight bytes read off the end of its stack.
 *
 * The struct here is deliberately shorter than a DIEFFECT and the bytes past
 * its end are poisoned, so reading them shows up as a value rather than as
 * whatever happened to be there.
 */
/*
 * The whole test rests on a DIEFFECT_DX5 being a DIEFFECT that stops exactly
 * where dwStartDelay begins, so that the poison past the end of the caller's
 * struct lands on that member and nowhere else. Checked against the real
 * header rather than assumed: the first version of this asserted dwStartDelay
 * was the last member and was wrong, because on x86_64 the struct is padded
 * out past it.
 */
_Static_assert(sizeof(DIEFFECT_DX5) == offsetof(DIEFFECT, dwStartDelay),
    "a DIEFFECT_DX5 is no longer a DIEFFECT stopping before dwStartDelay");

static void
test_a_dx5_effect_is_not_read_past_its_end(void)
{
	/*
	 * A caller's struct that really does end early, with everything past
	 * it poisoned. A full sized DIEFFECT with a small dwSize would not do:
	 * the member is still there and still zero, so reading it unguarded
	 * would give the same answer as not reading it and the test would pass
	 * either way.
	 */
	unsigned char raw[sizeof(DIEFFECT) + 4 * sizeof(DWORD)];
	const size_t dx5 = sizeof(DIEFFECT_DX5);
	DIEFFECT *p = (DIEFFECT *)(void *)raw;
	DICONSTANTFORCE cf;
	struct t150_effect out;
	LONG dir = 0;
	DWORD axis = DIJOFS_X;

	memset(&cf, 0, sizeof(cf));
	cf.lMagnitude = 4200;

	memset(raw, 0xee, sizeof(raw));		/* past the end, and visible */
	memset(raw, 0, dx5);			/* the caller's own struct */

	p->dwSize = (DWORD)dx5;
	p->dwFlags = DIEFF_OBJECTOFFSETS | DIEFF_CARTESIAN;
	p->dwDuration = 250000;
	p->dwGain = 6000;
	p->cAxes = 1;
	p->rgdwAxes = &axis;
	p->rglDirection = &dir;
	p->cbTypeSpecificParams = sizeof(cf);
	p->lpvTypeSpecificParams = &cf;

	memset(&out, 0, sizeof(out));
	out.kind = T150_EFFECT_CONSTANT;
	t150_effect_convert(&out, p, ALL_PARAMS);

	check_u32("a DX5 effect still gives its duration", out.duration, 250000);
	check_u32("and its gain", out.gain, 6000);
	check_i32("and its magnitude", out.u.constant.magnitude, 4200);
	/*
	 * The one that matters. Unguarded this reads the poison, because
	 * dwStartDelay sits exactly where the caller's struct stopped.
	 */
	check_u32("and no start delay is read past its end", out.start_delay, 0);

	/* And a full sized one still carries one, so the guard is not a ban. */
	memset(raw, 0, sizeof(raw));
	p->dwSize = sizeof(DIEFFECT);
	p->dwFlags = DIEFF_OBJECTOFFSETS | DIEFF_CARTESIAN;
	p->cAxes = 1;
	p->rgdwAxes = &axis;
	p->rglDirection = &dir;
	p->dwStartDelay = 50000;
	memset(&out, 0, sizeof(out));
	out.kind = T150_EFFECT_CONSTANT;
	t150_effect_convert(&out, p, ALL_PARAMS);
	check_u32("a full sized effect still carries its start delay",
	    out.start_delay, 50000);
}

static void
test_constant(void)
{
	DICONSTANTFORCE cf = { -7500 };
	struct t150_effect ef;
	DIENVELOPE env;
	DIEFFECT eff;
	LONG dir[1] = { 0 };

	memset(&env, 0, sizeof(env));
	env.dwSize = sizeof(env);
	env.dwAttackLevel = 4000;
	env.dwAttackTime = 100000;
	env.dwFadeLevel = 2000;
	env.dwFadeTime = 250000;

	memset(&eff, 0, sizeof(eff));
	eff.dwSize = sizeof(eff);
	eff.dwDuration = 2000000;
	eff.dwStartDelay = 50000;
	eff.dwGain = 7500;
	eff.cAxes = 1;
	eff.dwFlags = DIEFF_CARTESIAN;
	eff.rglDirection = dir;
	eff.lpEnvelope = &env;
	eff.cbTypeSpecificParams = sizeof(cf);
	eff.lpvTypeSpecificParams = &cf;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_CONSTANT;
	t150_effect_convert(&ef, &eff, ALL_PARAMS);

	check_u32("duration", ef.duration, 2000000);
	check_u32("start delay", ef.start_delay, 50000);
	check_u32("gain", ef.gain, 7500);
	check_i32("magnitude", ef.u.constant.magnitude, -7500);
	check_u32("envelope present", ef.envelope.present, 1);
	check_u32("attack time", ef.envelope.attack_time, 100000);
	check_i32("attack level", ef.envelope.attack_level, 4000);
	check_u32("fade time", ef.envelope.fade_time, 250000);
	check_i32("fade level", ef.envelope.fade_level, 2000);

	/* An infinite duration must survive rather than being clamped. */
	eff.dwDuration = INFINITE;
	t150_effect_convert(&ef, &eff, DIEP_DURATION);
	check_u32("infinite duration", ef.duration, T150_DURATION_INFINITE);

	/* Only the named fields move. */
	eff.dwGain = 1;
	t150_effect_convert(&ef, &eff, DIEP_DURATION);
	check_u32("an unnamed field is left alone", ef.gain, 7500);
}

static void
test_periodic_and_condition(void)
{
	DIPERIODIC per = { 6000, -1000, 9000, 20000 };
	DICONDITION cond;
	struct t150_effect ef;
	DIEFFECT eff;

	memset(&eff, 0, sizeof(eff));
	eff.dwSize = sizeof(eff);
	eff.cbTypeSpecificParams = sizeof(per);
	eff.lpvTypeSpecificParams = &per;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SINE;
	t150_effect_convert(&ef, &eff, DIEP_TYPESPECIFICPARAMS);
	check_i32("periodic magnitude", ef.u.periodic.magnitude, 6000);
	check_i32("periodic offset", ef.u.periodic.offset, -1000);
	check_u32("periodic phase", ef.u.periodic.phase, 9000);
	check_u32("periodic period", ef.u.periodic.period, 20000);

	memset(&cond, 0, sizeof(cond));
	cond.lOffset = -2500;
	cond.lPositiveCoefficient = 8000;
	cond.lNegativeCoefficient = -8000;
	cond.dwPositiveSaturation = 9000;
	cond.dwNegativeSaturation = 7000;
	cond.lDeadBand = 500;
	eff.cbTypeSpecificParams = sizeof(cond);
	eff.lpvTypeSpecificParams = &cond;

	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	t150_effect_convert(&ef, &eff, DIEP_TYPESPECIFICPARAMS);
	check_i32("condition centre", ef.u.condition.center, -2500);
	check_i32("positive coefficient", ef.u.condition.pos_coeff, 8000);
	check_i32("negative coefficient", ef.u.condition.neg_coeff, -8000);
	check_i32("positive saturation", ef.u.condition.pos_saturation, 9000);
	check_i32("negative saturation", ef.u.condition.neg_saturation, 7000);
	check_i32("deadband", ef.u.condition.deadband, 500);

	/* A payload too short to hold the struct is ignored, not read. */
	eff.cbTypeSpecificParams = 4;
	memset(&ef, 0, sizeof(ef));
	ef.kind = T150_EFFECT_SPRING;
	t150_effect_convert(&ef, &eff, DIEP_TYPESPECIFICPARAMS);
	check_i32("a short payload is refused", ef.u.condition.pos_coeff, 0);
}

static void
test_guids(void)
{
	check_u32("constant guid", t150_kind_from_guid(&GUID_ConstantForce),
	    T150_EFFECT_CONSTANT);
	check_u32("sine guid", t150_kind_from_guid(&GUID_Sine),
	    T150_EFFECT_SINE);
	check_u32("spring guid", t150_kind_from_guid(&GUID_Spring),
	    T150_EFFECT_SPRING);
	check_u32("inertia guid", t150_kind_from_guid(&GUID_Inertia),
	    T150_EFFECT_INERTIA);
	check_u32("an unknown guid", t150_kind_from_guid(&GUID_XAxis),
	    T150_EFFECT_NONE);
}

static void
test_wheel_match(void)
{
	GUID g;

	memset(&g, 0, sizeof(g));
	g.Data1 = 0xb677044f;
	if (!t150_is_wheel(&g))
		fail("the wheel's product guid was not recognised");

	g.Data1 = 0xb65d044f;
	if (t150_is_wheel(&g))
		fail("the boot mode product id was taken for the wheel");

	g.Data1 = 0xc294046d;
	if (t150_is_wheel(&g))
		fail("another vendor's wheel was taken for ours");

	/* A G923 in native mode is a wheel; in PlayStation mode it is not. */
	g.Data1 = 0xc266046d;
	if (!t150_is_wheel(&g))
		fail("a G923 in native mode was not recognised");
	g.Data1 = 0xc267046d;
	if (t150_is_wheel(&g))
		fail("a G923 in PlayStation mode was taken for a wheel");

	/*
	 * A G29 in native mode is a wheel. At the Driving Force id it comes
	 * up at it is not, which is the id checked above as another wheel.
	 */
	g.Data1 = 0xc24f046d;
	if (!t150_is_wheel(&g))
		fail("a G29 in native mode was not recognised");

	/* The rev lights' thread is for the two Logitech wheels only. */
	if (!t150_has_leds(&g))
		fail("a G29 was not given its rev lights");
	g.Data1 = 0xc266046d;
	if (!t150_has_leds(&g))
		fail("a G923 was not given its rev lights");
	g.Data1 = 0xb677044f;
	if (t150_has_leds(&g))
		fail("a T150 was given rev lights");
	if (t150_has_leds(NULL))
		fail("no product was given rev lights");
}

/*
 * The GUID the proxy hands out in place of the one DirectInput derives from
 * the order the wheel arrived in.
 *
 * The last two cases are what the constant was chosen to keep apart. Wine
 * builds a joystick's instance GUID by XORing a fixed one with a small
 * counter, so anything in that family has to answer no however many times the
 * counter has been round; and t150_is_wheel matches on the first word alone,
 * so a constant sharing that word with the product GUID would be one mistake
 * away from being taken for a product.
 */
static void
test_stable_instance(void)
{
	/* dlls/dinput/joystick_hid.c, hid_joystick_guid. */
	static const GUID wine_joystick = { 0x9e573edb, 0x7734, 0x11d2,
	    { 0x8d, 0x4a, 0x23, 0x90, 0x3f, 0xb6, 0xbd, 0xf7 } };
	GUID g;
	unsigned i;

	if (!t150_is_stable_instance(&t150_instance_guid))
		fail("the proxy's own instance guid was not recognised");

	if (t150_is_stable_instance(&GUID_NULL))
		fail("a null guid was taken for the proxy's own");

	for (i = 0; i < 64; i++) {
		g = wine_joystick;
		g.Data1 ^= i;
		if (t150_is_stable_instance(&g))
			fail("a wine joystick instance guid was taken for "
			    "the proxy's own");
	}

	if (t150_is_wheel(&t150_instance_guid))
		fail("the instance guid was taken for a product guid");

	/*
	 * One per kind of wheel, each recognised, each standing for its own
	 * product, and never the same: a game that stored a T150 must not
	 * find a G923 under its GUID.
	 */
	memset(&g, 0, sizeof(g));
	g.Data1 = 0xc266046d;
	if (t150_instance_for(&g) != &t150_g923_instance_guid)
		fail("a G923 was not given its own instance guid");
	g.Data1 = 0xb677044f;
	if (t150_instance_for(&g) != &t150_instance_guid)
		fail("a T150 was not given its instance guid");
	g.Data1 = 0xc294046d;
	if (t150_instance_for(&g) != NULL)
		fail("another wheel was given an instance guid");
	if (!t150_is_stable_instance(&t150_g923_instance_guid))
		fail("the G923's instance guid was not recognised");
	if (IsEqualGUID(&t150_instance_guid, &t150_g923_instance_guid))
		fail("the T150 and the G923 share an instance guid");
	if (t150_stable_product(&t150_instance_guid) != 0xb677044f ||
	    t150_stable_product(&t150_g923_instance_guid) != 0xc266046d)
		fail("an instance guid does not stand for its product");
	if (t150_is_wheel(&t150_g923_instance_guid))
		fail("the G923's instance guid was taken for a product guid");

	/* And the G29's, apart from both. */
	g.Data1 = 0xc24f046d;
	if (t150_instance_for(&g) != &t150_g29_instance_guid)
		fail("a G29 was not given its own instance guid");
	if (!t150_is_stable_instance(&t150_g29_instance_guid))
		fail("the G29's instance guid was not recognised");
	if (IsEqualGUID(&t150_g29_instance_guid, &t150_instance_guid) ||
	    IsEqualGUID(&t150_g29_instance_guid, &t150_g923_instance_guid))
		fail("the G29 shares an instance guid");
	if (t150_stable_product(&t150_g29_instance_guid) != 0xc24f046d)
		fail("the G29's instance guid does not stand for its product");
	if (t150_is_wheel(&t150_g29_instance_guid))
		fail("the G29's instance guid was taken for a product guid");
}

/*
 * Load the DLL as a game would. The chain-load target has to exist first,
 * so the caller copies the system dinput8 next to it under that name.
 */
static void
test_load(const char *path)
{
	HRESULT (WINAPI *create)(HINSTANCE, DWORD, REFIID, void **, LPUNKNOWN);
	HRESULT (WINAPI *getclass)(REFCLSID, REFIID, void **);
	IDirectInput8W *di = NULL;
	IClassFactory *cf = NULL;
	HMODULE m;

	if ((m = LoadLibraryA(path)) == NULL) {
		fail("the proxy would not load");
		return;
	}

	create = (void *)GetProcAddress(m, "DirectInput8Create");
	getclass = (void *)GetProcAddress(m, "DllGetClassObject");
	if (create == NULL || getclass == NULL) {
		fail("the proxy is missing an export");
		(void)FreeLibrary(m);
		return;
	}

	/* The door most games use. */
	if (FAILED(create(GetModuleHandleW(NULL), DIRECTINPUT_VERSION,
	    &IID_IDirectInput8W, (void **)&di, NULL)) || di == NULL) {
		fail("DirectInput8Create did not chain load");
		(void)FreeLibrary(m);
		return;
	}

	/*
	 * With no daemon listening this must behave exactly like the real
	 * thing. There is no wheel on a build machine either, so the point
	 * is that nothing crashes and nothing is invented, a missing callback
	 * included.
	 */
	if (IDirectInput8_EnumDevices(di, DI8DEVCLASS_GAMECTRL, NULL, NULL,
	    DIEDFL_ATTACHEDONLY) != (HRESULT)DIERR_INVALIDPARAM)
		fail("a null callback was not refused as DirectInput does");

	/*
	 * The other character flavour is a wrapper of its own, not this one
	 * under another name: this object was made wide, and a game asking it
	 * for the ANSI interface used to get it back unchanged and then read
	 * wide structures as ANSI. IUnknown is still this object, because that
	 * is the one identity COM does insist on.
	 */
	{
		IDirectInput8A *dia = NULL;
		IUnknown *unk = NULL;

		if (FAILED(IDirectInput8_QueryInterface(di, &IID_IDirectInput8A,
		    (void **)&dia)) || dia == NULL) {
			fail("the ANSI interface was refused");
		} else {
			if ((void *)dia == (void *)di)
				fail("the ANSI interface is the wide object "
				    "under another name");
			if (IDirectInput8_EnumDevices(dia,
			    DI8DEVCLASS_GAMECTRL, NULL, NULL,
			    DIEDFL_ATTACHEDONLY) != (HRESULT)DIERR_INVALIDPARAM)
				fail("nor by the ANSI interface");
			IDirectInput8_Release(dia);
		}
		if (FAILED(IDirectInput8_QueryInterface(di, &IID_IUnknown,
		    (void **)&unk)) || unk == NULL)
			fail("IUnknown was refused");
		else {
			if ((void *)unk != (void *)di)
				fail("IUnknown is not this object");
			IUnknown_Release(unk);
		}
	}

	IDirectInput8_Release(di);

	/* The door SDL uses. */
	if (FAILED(getclass(&CLSID_DirectInput8, &IID_IClassFactory,
	    (void **)&cf)) || cf == NULL) {
		fail("DllGetClassObject did not chain load");
		(void)FreeLibrary(m);
		return;
	}
	if (FAILED(IClassFactory_CreateInstance(cf, NULL, &IID_IDirectInput8W,
	    (void **)&di)) || di == NULL)
		fail("the class factory made no IDirectInput8");
	else
		IDirectInput8_Release(di);

	IClassFactory_Release(cf);
	(void)FreeLibrary(m);
}

/*
 * A wheel under the wrapper, for the pedal corrections: which axes it has,
 * each known by the offset it has in a stock format, what each reads and in
 * which range, and the buffered events. Where each one really goes is for the
 * game's data format to say, matched the way DirectInput does it.
 */
static DWORD fake_axes;		/* a bit for each offset that has an axis */
static DWORD fake_place[8];	/* where the game's format puts each */
static LONG fake_state[8];	/* what each axis reads, by offset over four */
static LONG fake_min[8], fake_max[8];
static DWORD fake_events;	/* a bit for each offset that has an event */
static HRESULT fake_answer;	/* what reading the events returns */
static DWORD fake_size;		/* of the game's data format */
static const DIDATAFORMAT *fake_format;	/* the last one it was given */
static const DIDATAFORMAT *fake_game;	/* the one the game is setting */
static IDirectInputDevice8W *fake_reader;	/* read during a range change */

#define AXIS(ofs)	(1u << (ofs))
#define NOWHERE		0xffffffffu

static const GUID * const stock_names[8] = {
	&GUID_XAxis, &GUID_YAxis, &GUID_ZAxis, &GUID_RxAxis, &GUID_RyAxis,
	&GUID_RzAxis, &GUID_Slider, &GUID_Slider
};

/* The axis the game's format has at an offset, or 8 for none. */
static DWORD
fake_at(DWORD ofs)
{
	DWORD i;

	for (i = 0; i < 8; i++)
		if (fake_place[i] == ofs)
			break;

	return i;
}

static ULONG WINAPI
fake_Release(IDirectInputDevice8W *self)
{
	(void)self;

	return 0;
}

static HRESULT WINAPI
fake_GetProperty(IDirectInputDevice8W *self, REFGUID prop,
    LPDIPROPHEADER hdr)
{
	DIPROPRANGE *r = (DIPROPRANGE *)hdr;
	DWORD i = fake_at(hdr->dwObj);

	(void)self;
	if (prop != DIPROP_RANGE || hdr->dwHow != DIPH_BYOFFSET || i == 8)
		return DIERR_OBJECTNOTFOUND;
	r->lMin = fake_min[i];
	r->lMax = fake_max[i];

	return DI_OK;
}

/*
 * With a reader, another thread's read of the wheel comes in here, after the
 * game asked for the change and before it is made.
 */
static HRESULT WINAPI
fake_SetProperty(IDirectInputDevice8W *self, REFGUID prop,
    LPCDIPROPHEADER hdr)
{
	const DIPROPRANGE *r = (const DIPROPRANGE *)hdr;
	DIJOYSTATE2 js;
	DWORD i;

	(void)self;
	if (prop != DIPROP_RANGE)
		return DIERR_UNSUPPORTED;
	if (fake_reader != NULL)
		(void)IDirectInputDevice8_GetDeviceState(fake_reader,
		    sizeof(js), &js);
	for (i = 0; i < 8; i++)
		if (hdr->dwHow == DIPH_DEVICE || hdr->dwObj == fake_place[i]) {
			fake_min[i] = r->lMin;
			fake_max[i] = r->lMax;
		}

	return DI_OK;
}

/*
 * The name of an axis is all the wrapper may change in a game's data format:
 * not the name of anything else, and not where or what anything is.
 */
static void
check_passed_on(const DIDATAFORMAT *df, const DIDATAFORMAT *game)
{
	const DIOBJECTDATAFORMAT *a, *b;
	DWORD i, j;

	if (df->dwSize != game->dwSize || df->dwObjSize != game->dwObjSize ||
	    df->dwFlags != game->dwFlags ||
	    df->dwDataSize != game->dwDataSize ||
	    df->dwNumObjs != game->dwNumObjs) {
		fail("a data format was passed on in another shape");
		return;
	}
	for (i = 0; i < df->dwNumObjs; i++) {
		a = &df->rgodf[i];
		b = &game->rgodf[i];
		for (j = 0; j < 8; j++)
			if (b->pguid != NULL &&
			    IsEqualGUID(b->pguid, stock_names[j]))
				break;
		if (a->dwOfs != b->dwOfs || a->dwType != b->dwType ||
		    a->dwFlags != b->dwFlags ||
		    (j == 8 && a->pguid != b->pguid))
			fail("more than an axis name changed in a format");
	}
}

static HRESULT WINAPI
fake_SetDataFormat(IDirectInputDevice8W *self, LPCDIDATAFORMAT df)
{
	const DIOBJECTDATAFORMAT *o;
	DWORD i, j;

	(void)self;
	fake_format = df;
	if (df == NULL)
		return E_POINTER;
	if (fake_game != NULL)
		check_passed_on(df, fake_game);
	if (df->dwSize != sizeof(*df) || df->dwObjSize != sizeof(*o) ||
	    (df->rgodf == NULL && df->dwNumObjs != 0))
		return DIERR_INVALIDPARAM;
	for (i = 0; i < 8; i++)
		fake_place[i] = NOWHERE;
	for (j = 0; j < df->dwNumObjs; j++) {
		o = &df->rgodf[j];
		for (i = 0; i < 8; i++)
			if ((fake_axes & AXIS(i * 4)) &&
			    fake_place[i] == NOWHERE &&
			    (o->dwType & DIDFT_AXIS) != 0 &&
			    (o->pguid == NULL ||
			    IsEqualGUID(o->pguid, stock_names[i])) &&
			    (DIDFT_GETINSTANCE(o->dwType) == 0xffff ||
			    DIDFT_GETINSTANCE(o->dwType) == i))
				break;
		if (i < 8)
			fake_place[i] = o->dwOfs;
		else if (!(o->dwType & DIDFT_OPTIONAL))
			return DIERR_INVALIDPARAM;
	}
	fake_size = df->dwDataSize;

	return DI_OK;
}

/* One of its axes as DirectInput describes it, in the A or the W form. */
static void
fake_object(DIDEVICEOBJECTINSTANCEW *o, DWORD size, DWORD i)
{
	memset(o, 0, size);
	o->dwSize = size;
	o->guidType = *stock_names[i];
	o->dwOfs = i * 4;
	o->dwType = DIDFT_ABSAXIS | DIDFT_MAKEINSTANCE(i);
}

static DWORD fake_object_size = sizeof(DIDEVICEOBJECTINSTANCEW);

static HRESULT WINAPI
fake_EnumObjects(IDirectInputDevice8W *self,
    LPDIENUMDEVICEOBJECTSCALLBACKW cb, LPVOID ref, DWORD flags)
{
	DIDEVICEOBJECTINSTANCEW o;
	DWORD i;

	(void)self;
	if (flags != DIDFT_ALL && !(flags & DIDFT_AXIS))
		return DI_OK;
	for (i = 0; i < 8; i++) {
		if (!(fake_axes & AXIS(i * 4)))
			continue;
		fake_object(&o, fake_object_size, i);
		if (cb(&o, ref) != DIENUM_CONTINUE)
			break;
	}

	return DI_OK;
}

static HRESULT WINAPI
fake_GetObjectInfo(IDirectInputDevice8W *self, LPDIDEVICEOBJECTINSTANCEW o,
    DWORD obj, DWORD how)
{
	DWORD i = fake_at(obj);

	(void)self;
	if (how != DIPH_BYOFFSET || i == 8)
		return DIERR_OBJECTNOTFOUND;
	fake_object(o, o->dwSize, i);

	return DI_OK;
}

static HRESULT WINAPI
fake_GetDeviceState(IDirectInputDevice8W *self, DWORD len, LPVOID data)
{
	LONG *axis = data;
	DWORD i;

	(void)self;
	memset(data, 0, len);
	for (i = 0; i < 8; i++)
		if (fake_place[i] != NOWHERE)
			axis[fake_place[i] / 4] = fake_state[i];

	return DI_OK;
}

static HRESULT WINAPI
fake_GetDeviceData(IDirectInputDevice8W *self, DWORD len,
    LPDIDEVICEOBJECTDATA data, LPDWORD inout, DWORD flags)
{
	DWORD i, n = 0;

	(void)self;
	(void)flags;
	for (i = 0; i < 8 && n < *inout; i++)
		if ((fake_events & AXIS(i * 4)) && fake_place[i] != NOWHERE) {
			DWORD *ev = (DWORD *)((char *)data + n++ * len);

			ev[0] = fake_place[i];
			ev[1] = (DWORD)fake_state[i];
		}
	*inout = n;

	return fake_answer;
}

static IDirectInputDevice8WVtbl fake_vtbl = {
	.Release = fake_Release,
	.EnumObjects = fake_EnumObjects,
	.GetObjectInfo = fake_GetObjectInfo,
	.GetProperty = fake_GetProperty,
	.SetProperty = fake_SetProperty,
	.SetDataFormat = fake_SetDataFormat,
	.GetDeviceState = fake_GetDeviceState,
	.GetDeviceData = fake_GetDeviceData
};

/*
 * The wheels there are, the axes each has in a bottle and which one is the
 * brake. A T150's is Y. A G923 and a G29 have the clutch there and the brake
 * on Rx or Rz, by the route in. The accelerator is Z on all of them but a T150
 * straight from HID, which has it on Rz, where the proxy does not look.
 */
#define XYZ		(AXIS(0) | AXIS(4) | AXIS(8))
#define GAS		8

static const GUID t150_product = { 0xb677044f, 0, 0, { 0 } };
static const GUID g923_product = { 0xc266046d, 0, 0, { 0 } };
static const GUID g29_product = { 0xc24f046d, 0, 0, { 0 } };

static const struct fake_wheel {
	const char	*name;
	const GUID	*product;
	DWORD		 axes;
	DWORD		 brake;
} fake_wheels[] = {
	{ "T150 through SDL", &t150_product, XYZ | AXIS(12), 4 },
	{ "T150 from HID", &t150_product,
	    AXIS(0) | AXIS(4) | AXIS(20) | AXIS(24), 4 },
	{ "G923 through SDL", &g923_product, XYZ | AXIS(12), 12 },
	{ "G923 from HID", &g923_product, XYZ | AXIS(20), 20 },
	{ "G29 through SDL", &g29_product, XYZ | AXIS(12), 12 },
	{ "G29 from HID", &g29_product, XYZ | AXIS(20), 20 }
};
#define FAKE_WHEELS	(sizeof(fake_wheels) / sizeof(fake_wheels[0]))

/* What a game does to the wrapper: say its data format, and set a range. */
static HRESULT
say_format(IDirectInputDevice8W *dev, DWORD size, DIOBJECTDATAFORMAT *obj,
    DWORD n)
{
	DIDATAFORMAT df;
	HRESULT hr;

	memset(&df, 0, sizeof(df));
	df.dwSize = sizeof(df);
	df.dwObjSize = sizeof(*obj);
	df.dwFlags = DIDF_ABSAXIS;
	df.dwDataSize = size;
	df.dwNumObjs = n;
	df.rgodf = obj;
	fake_game = &df;
	hr = IDirectInputDevice8_SetDataFormat(dev, &df);
	fake_game = NULL;

	return hr;
}

/*
 * The axes of a stock format, whatever the size, one of its buttons, which it
 * asks for without a name, and its first hat.
 */
static void
set_format(IDirectInputDevice8W *dev, DWORD size)
{
	DIOBJECTDATAFORMAT obj[10];
	DWORD i;

	for (i = 0; i < 8; i++) {
		obj[i].pguid = stock_names[i];
		obj[i].dwOfs = i * 4;
		obj[i].dwType = DIDFT_OPTIONAL | DIDFT_AXIS |
		    DIDFT_ANYINSTANCE;
		obj[i].dwFlags = DIDOI_ASPECTPOSITION;
	}
	obj[8].pguid = NULL;
	obj[8].dwOfs = DIJOFS_BUTTON(0);
	obj[8].dwType = DIDFT_OPTIONAL | DIDFT_BUTTON | DIDFT_ANYINSTANCE;
	obj[8].dwFlags = 0;
	obj[9].pguid = &GUID_POV;
	obj[9].dwOfs = DIJOFS_POV(0);
	obj[9].dwType = DIDFT_OPTIONAL | DIDFT_POV | DIDFT_ANYINSTANCE;
	obj[9].dwFlags = 0;
	if (say_format(dev, size, obj, 10) != DI_OK)
		fail("a stock data format was refused");
}

static void
set_range(IDirectInputDevice8W *dev, DWORD how, DWORD ofs, LONG min, LONG max)
{
	DIPROPRANGE r;

	memset(&r, 0, sizeof(r));
	r.diph.dwSize = sizeof(r);
	r.diph.dwHeaderSize = sizeof(DIPROPHEADER);
	r.diph.dwHow = how;
	r.diph.dwObj = ofs;
	r.lMin = min;
	r.lMax = max;
	(void)IDirectInputDevice8_SetProperty(dev, DIPROP_RANGE, &r.diph);
}

/*
 * The wrapper a game would get over that wheel, whose axes all go from 0 to
 * 1000, in the stock format and with the two settings as a bottle would have
 * them. NULL is a bottle without one.
 */
static IDirectInputDevice8W *
wrap_fake(const struct fake_wheel *w, const char *pedals, const char *brake)
{
	static IDirectInputDevice8W fake = { &fake_vtbl };
	IDirectInputDevice8W *dev;
	void *out;
	size_t i;

	fake_axes = w->axes;
	for (i = 0; i < 8; i++) {
		fake_min[i] = 0;
		fake_max[i] = 1000;
	}
	(void)SetEnvironmentVariableA("T150_PEDALS", pedals);
	(void)SetEnvironmentVariableA("T150_BRAKE", brake);
	if (t150_device_wrap(&fake, 1, w->product, &out) != DI_OK) {
		fail("the stand-in wheel was not wrapped");
		return NULL;
	}
	(void)SetEnvironmentVariableA("T150_PEDALS", NULL);
	(void)SetEnvironmentVariableA("T150_BRAKE", NULL);

	dev = out;
	set_format(dev, sizeof(DIJOYSTATE2));

	return dev;
}

/* One of its axes, in the state and in an event: where it is and its value. */
static void
check_axis(IDirectInputDevice8W *dev, const char *what, DWORD ofs, DWORD to,
    LONG want)
{
	DIDEVICEOBJECTDATA ev;
	DIJOYSTATE2 js;
	char name[128];
	DWORD n = 1;

	(void)snprintf(name, sizeof(name), "%s, axis %lu in the state", what,
	    (unsigned long)ofs);
	(void)IDirectInputDevice8_GetDeviceState(dev, fake_size, &js);
	check_i32(name, ((LONG *)&js)[to / 4], want);

	(void)snprintf(name, sizeof(name), "%s, axis %lu in an event", what,
	    (unsigned long)ofs);
	fake_events = AXIS(ofs);
	(void)IDirectInputDevice8_GetDeviceData(dev, sizeof(ev), &ev, &n, 0);
	check_u32(name, ev.dwOfs, to);
	check_i32(name, (LONG)ev.dwData, want);
}

/*
 * Every axis of every wheel through every correction. The values are all
 * different so that one landing on the wrong pedal shows. The last wheel has
 * no brake to be found, which is offset zero here. Nothing may touch it, nor
 * the one whose accelerator is not found.
 */
static void
test_pedals(void)
{
	static const struct fake_wheel none = { "G923 with no brake",
	    &g923_product, XYZ, 0 };
	static const char * const words[] = { "", "swap", "invert", "full" };
	const struct fake_wheel *w;
	IDirectInputDevice8W *dev;
	char name[96];
	size_t i, j;
	DWORD ofs, to;
	LONG want;

	for (ofs = 0; ofs < 32; ofs += 4)
		fake_state[ofs / 4] = 100 + (LONG)ofs;

	for (i = 0; i <= FAKE_WHEELS; i++) {
		w = i < FAKE_WHEELS ? &fake_wheels[i] : &none;
		for (j = 0; j < sizeof(words) / sizeof(words[0]); j++) {
			if ((dev = wrap_fake(w, words[j], "")) == NULL)
				return;
			(void)snprintf(name, sizeof(name), "%s, pedals \"%s\"",
			    w->name, words[j]);
			for (ofs = 0; ofs < 32; ofs += 4) {
				if (!(w->axes & AXIS(ofs)))
					continue;
				to = ofs;
				want = fake_state[ofs / 4];
				if (w->brake != 0 && (w->axes & AXIS(GAS)) &&
				    (ofs == GAS || ofs == w->brake)) {
					if (j == 1 || j == 3)
						to = ofs == GAS ? w->brake :
						    GAS;
					if (j == 2 || j == 3)
						want = 1000 - want;
				}
				check_axis(dev, name, ofs, to, want);
			}
			(void)IDirectInputDevice8_Release(dev);
		}
	}
}

/*
 * The brake with its travel ended early. The other pedals must not notice,
 * and it comes out where the pedals setting puts it.
 */
static void
check_brake(const struct fake_wheel *w, const char *pedals,
    const char *percent, LONG raw, LONG want)
{
	/* Ending the travel needs the brake alone, the corrections both. */
	int both = (w->axes & AXIS(GAS)) != 0;
	int full = strcmp(pedals, "full") == 0;
	int swap = both && (full || strcmp(pedals, "swap") == 0);
	int invert = both && (full || strcmp(pedals, "invert") == 0);
	IDirectInputDevice8W *dev;
	char name[96];

	fake_state[0] = 610;
	fake_state[1] = 620;
	fake_state[2] = 640;
	fake_state[w->brake / 4] = raw;
	if ((dev = wrap_fake(w, pedals, percent)) == NULL)
		return;
	(void)snprintf(name, sizeof(name), "%s, pedals \"%s\", brake \"%s\"",
	    w->name, pedals, percent == NULL ? "the menu's" : percent);
	check_axis(dev, name, w->brake, swap ? GAS : w->brake,
	    invert ? 1000 - want : want);
	if (both)
		check_axis(dev, name, GAS, swap ? w->brake : GAS,
		    invert ? 1000 - 640 : 640);
	check_axis(dev, name, 0, 0, 610);
	if (w->brake != 4)
		check_axis(dev, name, 4, 4, 620);
	(void)IDirectInputDevice8_Release(dev);
}

static void
test_brake(void)
{
	/* Worked out by hand: 1000 is released and 0 is fully pressed. */
	static const struct {
		const char	*percent;
		LONG		 raw;
		LONG		 want;
	} t[] = {
		{ "", 750, 750 },
		{ "100", 750, 750 },
		{ "50", 1000, 1000 },
		{ "50", 750, 500 },
		{ "50", 500, 0 },
		{ "50", 100, 0 },
		{ "50", 0, 0 },
		{ "80", 800, 750 },
		{ "60", 900, 834 },
		{ "10", 950, 500 },
		/* Past the top, as an event from before a range change is. */
		{ "50", 1500, 1000 },
		/* No percent from 10 to 100, so the whole travel. */
		{ "9", 750, 750 },
		{ "0", 750, 750 },
		{ "-50", 750, 750 },
		{ "101", 750, 750 },
		{ "70%", 750, 750 },
		{ "half", 750, 750 }
	};
	IDirectInputDevice8W *dev;
	size_t i, j;

	for (i = 0; i < FAKE_WHEELS; i++) {
		for (j = 0; j < sizeof(t) / sizeof(t[0]); j++)
			check_brake(&fake_wheels[i], "", t[j].percent,
			    t[j].raw, t[j].want);

		/* Ended early first, then moved and turned round. */
		check_brake(&fake_wheels[i], "swap", "50", 800, 600);
		check_brake(&fake_wheels[i], "invert", "50", 800, 600);
		check_brake(&fake_wheels[i], "full", "50", 800, 600);
	}

	/* The widest range there is, where the sum does not fit in a LONG. */
	if ((dev = wrap_fake(&fake_wheels[2], "", "10")) == NULL)
		return;
	set_range(dev, DIPH_DEVICE, 0, LONG_MIN, LONG_MAX);
	fake_state[3] = 0;
	check_axis(dev, "the widest range, half pressed", 12, 12, LONG_MIN);
	fake_state[3] = LONG_MAX;
	check_axis(dev, "the widest range, released", 12, 12, LONG_MAX);
	(void)IDirectInputDevice8_Release(dev);
}

/*
 * A game may change the range at any time, and read the wheel on another
 * thread meanwhile. The corrections are in the new range either way.
 */
static void
test_range_change(void)
{
	IDirectInputDevice8W *dev;

	if ((dev = wrap_fake(&fake_wheels[2], "invert", "50")) == NULL)
		return;

	/* The brake a fifth of the way down each time, so 40% and mirrored. */
	fake_state[3] = 800;
	check_axis(dev, "before a range change", 12, 12, 400);

	set_range(dev, DIPH_DEVICE, 0, 0, 200);
	fake_state[3] = 160;
	check_axis(dev, "after a range change", 12, 12, 80);

	fake_reader = dev;
	set_range(dev, DIPH_DEVICE, 0, 0, 1000);
	fake_reader = NULL;
	fake_state[3] = 800;
	check_axis(dev, "after a read during a range change", 12, 12, 400);

	/* One pedal's alone, so that neither is worked out in the other's. */
	set_range(dev, DIPH_BYOFFSET, GAS, 0, 200);
	fake_state[GAS / 4] = 150;
	check_axis(dev, "the other pedal's range changed", 12, 12, 400);
	check_axis(dev, "its own range changed", GAS, GAS, 50);

	(void)IDirectInputDevice8_Release(dev);
}

/*
 * Swapped pedals whose ranges differ: each is read in the range of the place
 * it lands in. Worked out by hand, a released pedal being at the top.
 */
static void
test_swapped_ranges(void)
{
	static const struct {
		const char	*pedals;
		const char	*percent;
		LONG		 brake[3];	/* range, then what it reads */
		LONG		 gas[3];
		LONG		 at_gas;	/* what the game then reads */
		LONG		 at_brake;
	} t[] = {
		/* A quarter and a half of the way down, then mirrored. */
		{ "swap", "", { 0, 1000, 750 }, { 0, 200, 100 }, 150, 500 },
		{ "swap", "50", { 0, 1000, 750 }, { 0, 200, 100 }, 100, 500 },
		{ "full", "", { 0, 1000, 750 }, { 0, 200, 150 }, 50, 250 },
		{ "swap", "", { -1000, 1000, 500 }, { 0, 200, 150 }, 150, 500 },
		{ "full", "", { -1000, 1000, 500 }, { 0, 200, 150 }, 50, -500 },
		/* Released and fully pressed, one of each. */
		{ "swap", "", { 0, 1000, 1000 }, { 0, 200, 0 }, 200, 0 },
		{ "swap", "", { 0, 1000, 0 }, { 0, 200, 200 }, 0, 1000 },
		/* Past the ends, as an event from before a range change is. */
		{ "swap", "", { 0, 1000, -5 }, { 0, 200, 300 }, 0, 1000 },
		{ "swap", "", { 0, 1000, 1005 }, { 0, 200, -5 }, 200, 0 },
		/* A range of one value has no travel in it, so released. */
		{ "swap", "", { 0, 1000, 500 }, { 7, 7, 5 }, 7, 1000 },
		/* The two widest that differ, a step from fully pressed. */
		{ "swap", "", { LONG_MIN, LONG_MAX - 1, LONG_MIN + 1 },
		    { LONG_MIN, LONG_MAX, LONG_MIN + 1 },
		    LONG_MIN + 2, LONG_MIN + 1 }
	};
	const struct fake_wheel *w;
	IDirectInputDevice8W *dev;
	char name[96];
	size_t i, j;

	for (i = 0; i < FAKE_WHEELS; i++) {
		w = &fake_wheels[i];
		if (!(w->axes & AXIS(GAS)))
			continue;
		for (j = 0; j < sizeof(t) / sizeof(t[0]); j++) {
			dev = wrap_fake(w, t[j].pedals, t[j].percent);
			if (dev == NULL)
				return;
			set_range(dev, DIPH_BYOFFSET, w->brake, t[j].brake[0],
			    t[j].brake[1]);
			set_range(dev, DIPH_BYOFFSET, GAS, t[j].gas[0],
			    t[j].gas[1]);
			fake_state[w->brake / 4] = t[j].brake[2];
			fake_state[GAS / 4] = t[j].gas[2];
			(void)snprintf(name, sizeof(name),
			    "%s, swapped ranges %lu", w->name,
			    (unsigned long)j);
			check_axis(dev, name, w->brake, GAS, t[j].at_gas);
			check_axis(dev, name, GAS, w->brake, t[j].at_brake);
			(void)IDirectInputDevice8_Release(dev);
		}
	}
}

/*
 * A game may read several events at once, in the short elements of DirectX 3,
 * and be told that some before them were lost. Each is corrected where it
 * lies, and nothing is written past the last.
 */
static void
test_events(void)
{
	union {
		DIDEVICEOBJECTDATA	 first;
		DWORD			 field[3][4];
	} ev;
	IDirectInputDevice8W *dev;
	DWORD n = 3;
	HRESULT hr;

	if ((dev = wrap_fake(&fake_wheels[2], "invert", "")) == NULL)
		return;
	fake_state[GAS / 4] = 640;
	fake_state[3] = 750;
	fake_events = AXIS(GAS) | AXIS(12);
	fake_answer = DI_BUFFEROVERFLOW;
	/* One of the brake's past the last, which has to stay as it is. */
	memset(&ev, 0, sizeof(ev));
	ev.field[2][0] = 12;
	ev.field[2][1] = 640;
	hr = IDirectInputDevice8_GetDeviceData(dev, sizeof(ev.field[0]),
	    &ev.first, &n, 0);
	fake_answer = DI_OK;

	check_u32("lost events, the answer", (uint32_t)hr,
	    (uint32_t)DI_BUFFEROVERFLOW);
	check_u32("short events, how many", n, 2);
	check_u32("the first short event, its axis", ev.field[0][0], GAS);
	check_i32("the first short event", (LONG)ev.field[0][1], 360);
	check_u32("the second short event, its axis", ev.field[1][0], 12);
	check_i32("the second short event", (LONG)ev.field[1][1], 250);
	check_u32("past the last short event, its axis", ev.field[2][0], 12);
	check_u32("past the last short event", ev.field[2][1], 640);

	(void)IDirectInputDevice8_Release(dev);
}

/*
 * In a data format of the game's own an offset means what the game said, so
 * nothing is corrected there. A stock one after it is, and so is one after a
 * format that had no pedals, whose answer must not stick.
 */
static void
test_formats(void)
{
	const struct fake_wheel *w = &fake_wheels[2];
	IDirectInputDevice8W *dev;

	if ((dev = wrap_fake(w, "invert", "")) == NULL)
		return;
	fake_state[3] = 750;

	set_format(dev, 64);
	check_axis(dev, "in a format of the game's own", 12, 12, 750);
	set_format(dev, sizeof(DIJOYSTATE));
	check_axis(dev, "in a stock format after it", 12, 12, 250);

	fake_axes = AXIS(0);
	set_format(dev, sizeof(DIJOYSTATE2));
	fake_axes = w->axes;
	set_format(dev, sizeof(DIJOYSTATE2));
	check_axis(dev, "in a format after one with no pedals", 12, 12, 250);

	(void)IDirectInputDevice8_Release(dev);
}

/*
 * Where the pedals of each of those wheels are in a bottle, and where Windows
 * has them: the brake, the accelerator and the third pedal.
 */
static const struct {
	DWORD	 here[3];
	DWORD	 there[3];
} layouts[FAKE_WHEELS] = {
	{ { 4, 8, 12 }, { 4, 20, 24 } },
	{ { 4, 20, 24 }, { 4, 20, 24 } },
	{ { 12, 8, 4 }, { 20, 4, 24 } },
	{ { 20, 8, 4 }, { 20, 4, 24 } },
	{ { 12, 8, 4 }, { 20, 4, 24 } },
	{ { 20, 8, 4 }, { 20, 4, 24 } }
};

/* What the wrapper lists: the axis under each name, and how many in all. */
struct listing {
	DWORD	 type[8];	/* its dwType, by the name's place */
	DWORD	 n;
	DWORD	 size;
};

static BOOL CALLBACK
note_listed(LPCDIDEVICEOBJECTINSTANCEW o, LPVOID ref)
{
	struct listing *l = ref;
	DWORD i;

	for (i = 0; i < 7; i++)
		if (IsEqualGUID(&o->guidType, stock_names[i]))
			l->type[i] = o->dwType;
	l->n++;
	l->size = o->dwSize;

	return DIENUM_CONTINUE;
}

/*
 * The names a game is given for the axes, listed and asked for one by one,
 * each with the number its axis has in the bottle, for that is what a game
 * hands back. The steering is always X and the only one that takes a force.
 */
static void
check_names(IDirectInputDevice8W *dev, const char *what, size_t wheel,
    int windows)
{
	const DWORD *here = layouts[wheel].here;
	const DWORD *name = windows ? layouts[wheel].there : here;
	DWORD want[8] = { 0 }, i;
	DIDEVICEOBJECTINSTANCEW o;
	struct listing l;
	char say[160];
	HRESULT hr;

	want[0] = DIDFT_ABSAXIS | DIDFT_FFACTUATOR | DIDFT_MAKEINSTANCE(0);
	for (i = 0; i < 3; i++)
		want[name[i] / 4] = DIDFT_ABSAXIS |
		    DIDFT_MAKEINSTANCE(here[i] / 4);

	memset(&l, 0, sizeof(l));
	(void)IDirectInputDevice8_EnumObjects(dev, note_listed, &l,
	    DIDFT_AXIS);
	(void)snprintf(say, sizeof(say), "%s, how many axes are listed", what);
	check_u32(say, l.n, 4);
	(void)snprintf(say, sizeof(say), "%s, the size of what is listed",
	    what);
	check_u32(say, l.size, fake_object_size);
	for (i = 0; i < 7; i++) {
		(void)snprintf(say, sizeof(say), "%s, listed under name %lu",
		    what, (unsigned long)i);
		check_u32(say, l.type[i], want[i]);

		memset(&o, 0, sizeof(o));
		o.dwSize = fake_object_size;
		hr = IDirectInputDevice8_GetObjectInfo(dev, &o, i * 4,
		    DIPH_BYOFFSET);
		(void)snprintf(say, sizeof(say), "%s, asked for at %lu", what,
		    (unsigned long)i * 4);
		check_u32(say, hr == DI_OK ? o.dwType : 0, want[i]);
		if (hr == DI_OK && !IsEqualGUID(&o.guidType, stock_names[i]))
			fail(say);
	}

	memset(&l, 0, sizeof(l));
	(void)IDirectInputDevice8_EnumObjects(dev, note_listed, &l,
	    DIDFT_FFACTUATOR);
	(void)snprintf(say, sizeof(say), "%s, the axes that take a force",
	    what);
	check_u32(say, l.n, 1);
	check_u32(say, l.type[0], want[0]);
}

/* Nothing but the wheel's own axes in the state, at the places they have. */
static void
check_empty(IDirectInputDevice8W *dev, const char *what, const DWORD *used,
    size_t n)
{
	DIJOYSTATE2 js;
	char say[160];
	DWORD i;
	size_t j;

	(void)IDirectInputDevice8_GetDeviceState(dev, fake_size, &js);
	for (i = 0; i < 8; i++) {
		for (j = 0; j < n && used[j] != i * 4; j++)
			;
		if (j < n)
			continue;
		(void)snprintf(say, sizeof(say), "%s, nothing at %lu", what,
		    (unsigned long)i * 4);
		check_i32(say, ((LONG *)&js)[i], 0);
	}
}

/* The four axes of a wheel where Windows has them, each with its value. */
static void
check_layout(IDirectInputDevice8W *dev, const char *what, size_t wheel)
{
	const DWORD *here = layouts[wheel].here;
	const DWORD *there = layouts[wheel].there;
	const DWORD used[] = { 0, there[0], there[1], there[2] };
	int k;

	check_axis(dev, what, 0, 0, fake_state[0]);
	for (k = 0; k < 3; k++)
		check_axis(dev, what, here[k], there[k],
		    fake_state[here[k] / 4]);
	check_empty(dev, what, used, 4);
}

/*
 * The Windows layout: every pedal of every wheel where a game's own profile
 * looks for it, in the state, in the events and for a range set by offset,
 * in the stock formats and in one that only shares their offsets. The brake
 * can still be full early, in its new place.
 */
static void
test_windows_layout(void)
{
	static const DWORD sizes[] = { sizeof(DIJOYSTATE2),
	    sizeof(DIJOYSTATE), 64 };
	const DWORD *here, *there;
	IDirectInputDevice8W *dev;
	char name[96];
	size_t i, wheel;
	int k;

	for (wheel = 0; wheel < FAKE_WHEELS; wheel++) {
		here = layouts[wheel].here;
		there = layouts[wheel].there;
		for (i = 0; i < 8; i++)
			fake_state[i] = 100 + (LONG)i * 10;

		dev = wrap_fake(&fake_wheels[wheel], "windows", "");
		if (dev == NULL)
			return;
		for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
			(void)snprintf(name, sizeof(name),
			    "%s, Windows layout, %lu bytes",
			    fake_wheels[wheel].name, (unsigned long)sizes[i]);
			set_format(dev, sizes[i]);
			check_layout(dev, name, wheel);
			check_names(dev, name, wheel, 1);
			fake_object_size = sizeof(DIDEVICEOBJECTINSTANCEA);
			check_names(dev, name, wheel, 1);
			fake_object_size = sizeof(DIDEVICEOBJECTINSTANCEW);
		}

		/* A range set where the game has a pedal is that pedal's. */
		for (k = 0; k < 3; k++) {
			set_range(dev, DIPH_BYOFFSET, there[k], 0, 200 + k);
			check_i32("a range set in the Windows layout",
			    fake_max[here[k] / 4], 200 + k);
		}
		check_i32("the steering's range beside it", fake_max[0], 1000);
		(void)IDirectInputDevice8_Release(dev);

		dev = wrap_fake(&fake_wheels[wheel], "windows", "50");
		if (dev == NULL)
			return;
		(void)snprintf(name, sizeof(name),
		    "%s, Windows layout, brake \"50\"",
		    fake_wheels[wheel].name);
		fake_state[here[0] / 4] = 750;
		check_axis(dev, name, here[0], there[0], 500);
		for (k = 1; k < 3; k++)
			check_axis(dev, name, here[k], there[k],
			    fake_state[here[k] / 4]);
		set_range(dev, DIPH_BYOFFSET, there[0], 0, 200);
		fake_state[here[0] / 4] = 150;
		check_axis(dev, name, here[0], there[0], 100);
		(void)IDirectInputDevice8_Release(dev);
	}
}

/*
 * The Windows layout in a game's own data format: one with offsets of its
 * own, and one made of what the wheel is listed as having. The two names these
 * wheels do not have on Windows come first in the one, so that neither can
 * take a pedal from the name it belongs under.
 */
static void
test_windows_own_format(void)
{
	static const DWORD own_name[] = { 8, 12, 24, 20, 4, 0 };
	static const DWORD own_ofs[] = { 16, 20, 0, 4, 8, 12 };
	DIOBJECTDATAFORMAT obj[8];
	IDirectInputDevice8W *dev;
	const DWORD *here, *there;
	DWORD used[4], i, n;
	struct listing l;
	char name[96];
	size_t wheel;
	int k;

	memset(obj, 0, sizeof(obj));
	for (i = 0; i < 8; i++)
		fake_state[i] = 100 + (LONG)i * 10;

	for (wheel = 0; wheel < FAKE_WHEELS; wheel++) {
		here = layouts[wheel].here;
		there = layouts[wheel].there;
		dev = wrap_fake(&fake_wheels[wheel], "windows", "");
		if (dev == NULL)
			return;

		(void)snprintf(name, sizeof(name),
		    "%s, Windows layout, a format of the game's own",
		    fake_wheels[wheel].name);
		for (i = 0; i < 6; i++) {
			obj[i].pguid = stock_names[own_name[i] / 4];
			obj[i].dwOfs = own_ofs[i];
			obj[i].dwType = DIDFT_OPTIONAL | DIDFT_AXIS |
			    DIDFT_ANYINSTANCE;
		}
		if (say_format(dev, 40, obj, 6) != DI_OK)
			fail(name);
		for (i = 0; i < 6; i++)
			for (k = 0; k < 3; k++)
				if (own_name[i] == there[k]) {
					check_axis(dev, name, here[k],
					    own_ofs[i],
					    fake_state[here[k] / 4]);
					used[k] = own_ofs[i];
				}
		check_axis(dev, name, 0, 12, fake_state[0]);
		used[3] = 12;
		check_empty(dev, name, used, 4);
		if (obj[0].pguid != stock_names[2])
			fail("the game's own data format was written to");

		memset(&l, 0, sizeof(l));
		(void)IDirectInputDevice8_EnumObjects(dev, note_listed, &l,
		    DIDFT_AXIS);
		for (i = n = 0; i < 7; i++)
			if (l.type[i] != 0) {
				obj[n].pguid = stock_names[i];
				obj[n].dwOfs = i * 4;
				obj[n++].dwType = l.type[i] &
				    ~(DWORD)DIDFT_FFACTUATOR;
			}
		(void)snprintf(name, sizeof(name),
		    "%s, Windows layout, a format of what is listed",
		    fake_wheels[wheel].name);
		if (say_format(dev, 40, obj, n) != DI_OK)
			fail(name);
		check_layout(dev, name, wheel);

		/* None of them has a Z on Windows, so to need one fails. */
		obj[0].pguid = &GUID_ZAxis;
		obj[0].dwType = DIDFT_AXIS | DIDFT_ANYINSTANCE;
		check_u32("a format that has to have a Z",
		    (uint32_t)say_format(dev, 40, obj, 1),
		    (uint32_t)DIERR_INVALIDPARAM);
		(void)IDirectInputDevice8_Release(dev);
	}
}

/* Without the layout the names are the bottle's, whatever else is set. */
static void
test_names_left_alone(void)
{
	static const char * const words[] = { "", "swap", "invert", "full" };
	IDirectInputDevice8W *dev;
	char name[96];
	size_t i, wheel;

	for (wheel = 0; wheel < FAKE_WHEELS; wheel++)
		for (i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
			dev = wrap_fake(&fake_wheels[wheel], words[i], "");
			if (dev == NULL)
				return;
			(void)snprintf(name, sizeof(name),
			    "%s, pedals \"%s\"", fake_wheels[wheel].name,
			    words[i]);
			check_names(dev, name, wheel, 0);
			(void)IDirectInputDevice8_Release(dev);
		}
}

/*
 * A data format DirectInput refuses is still for it to refuse, so it gets the
 * game's own and nothing reads what that claims to hold.
 */
static void
test_bad_formats(void)
{
	static const struct {
		const char	*what;
		DWORD		 size, obj_size, n;
		int		 objects;
		HRESULT		 want;
	} t[] = {
		{ "a short data format", sizeof(DIDATAFORMAT) - 4,
		    sizeof(DIOBJECTDATAFORMAT), 1, 1, DIERR_INVALIDPARAM },
		{ "a data format of short objects", sizeof(DIDATAFORMAT),
		    sizeof(DIOBJECTDATAFORMAT) - 4, 1, 1, DIERR_INVALIDPARAM },
		{ "a data format whose objects are missing",
		    sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), 1, 0,
		    DIERR_INVALIDPARAM },
		{ "a data format of nothing", sizeof(DIDATAFORMAT),
		    sizeof(DIOBJECTDATAFORMAT), 0, 1, DI_OK }
	};
	DIOBJECTDATAFORMAT x = { &GUID_XAxis, 0, DIDFT_AXIS |
	    DIDFT_ANYINSTANCE, 0 };
	IDirectInputDevice8W *dev;
	DIDATAFORMAT df;
	size_t i;

	if ((dev = wrap_fake(&fake_wheels[2], "windows", "")) == NULL)
		return;
	check_u32("no data format",
	    (uint32_t)IDirectInputDevice8_SetDataFormat(dev, NULL),
	    (uint32_t)E_POINTER);
	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		memset(&df, 0, sizeof(df));
		df.dwSize = t[i].size;
		df.dwObjSize = t[i].obj_size;
		df.dwNumObjs = t[i].n;
		df.rgodf = t[i].objects ? &x : NULL;
		check_u32(t[i].what,
		    (uint32_t)IDirectInputDevice8_SetDataFormat(dev, &df),
		    (uint32_t)t[i].want);
		if (fake_format != &df)
			fail(t[i].what);
	}
	(void)IDirectInputDevice8_Release(dev);
}

/*
 * The device level status is a table of rules rather than two constants.
 *
 * DIGFFS_EMPTY says the device holds no effects and was set on every answer,
 * including with sixteen slots downloaded, which is the one flag a game is most
 * likely to act on. DIGFFS_STOPPED and DIGFFS_PAUSED were never set, so a game
 * that paused and asked was told its forces were running.
 */
static void
test_force_feedback_state(void)
{
	DWORD st;

	st = t150_ff_state(0, 0, 0, 0, 0);
	if (!(st & DIGFFS_POWEROFF) || !(st & DIGFFS_ACTUATORSOFF))
		fail("no daemon is no power and no actuators");
	if (!(st & DIGFFS_EMPTY) || !(st & DIGFFS_STOPPED))
		fail("and nothing downloaded and nothing playing");
	if (st & (DIGFFS_POWERON | DIGFFS_ACTUATORSON))
		fail("and never both halves of one question");

	st = t150_ff_state(1, 0, 0, 0, 0);
	if (!(st & DIGFFS_POWERON) || !(st & DIGFFS_ACTUATORSON))
		fail("a daemon with nothing loaded is powered");
	if (!(st & DIGFFS_EMPTY) || !(st & DIGFFS_STOPPED))
		fail("and empty and stopped");

	st = t150_ff_state(1, 1, 0, 0, 0);
	if (st & DIGFFS_EMPTY)
		fail("an effect the daemon acknowledged is not empty");
	if (!(st & DIGFFS_STOPPED))
		fail("but a downloaded effect nobody started is stopped");

	st = t150_ff_state(1, 1, 1, 0, 0);
	if (st & (DIGFFS_EMPTY | DIGFFS_STOPPED))
		fail("an effect that is playing is neither empty nor stopped");
	if (!(st & DIGFFS_ACTUATORSON))
		fail("and its actuators are on");

	st = t150_ff_state(1, 1, 0, 1, 0);
	if (!(st & DIGFFS_PAUSED))
		fail("a pause says so");
	if (!(st & DIGFFS_ACTUATORSOFF) || (st & DIGFFS_ACTUATORSON))
		fail("and a pause is a stop-everything on the wheel");
	if (st & DIGFFS_EMPTY)
		fail("and a pause leaves the effects downloaded");
}


/*
 * The menu's settings beside the endpoint: the file named for the setting in
 * the endpoint's own folder, its first line without the newline. Run against
 * a T150_ENDPOINT in the temporary folder, which is the first place the
 * proxy looks.
 */
static void
write_file(const char *path, const char *text)
{
	FILE *fp = fopen(path, "w");

	if (fp == NULL) {
		fail("cannot write a scratch file");
		return;
	}
	(void)fputs(text, fp);
	(void)fclose(fp);
}

static void
test_setting_beside_the_endpoint(void)
{
	char dir[MAX_PATH], ep[MAX_PATH], pedals[MAX_PATH], v[8];
	char brake[MAX_PATH];
	IDirectInputDevice8W *dev;
	DWORD n = GetTempPathA(sizeof(dir), dir);

	if (n == 0 || n >= sizeof(dir) ||
	    (size_t)snprintf(ep, sizeof(ep), "%st150-check-endpoint", dir) >=
	    sizeof(ep) ||
	    (size_t)snprintf(pedals, sizeof(pedals), "%spedals", dir) >=
	    sizeof(pedals) ||
	    (size_t)snprintf(brake, sizeof(brake), "%sbrake", dir) >=
	    sizeof(brake)) {
		fail("no temporary folder for the settings check");
		return;
	}
	write_file(ep, "1\n");
	(void)SetEnvironmentVariableA("T150_ENDPOINT", ep);

	(void)DeleteFileA(pedals);
	if (t150_client_setting("pedals", v, sizeof(v)) == 0)
		fail("a setting with no file was read");

	write_file(pedals, "swap\r\n");
	if (t150_client_setting("pedals", v, sizeof(v)) != 0 ||
	    strcmp(v, "swap") != 0)
		fail("the pedals beside the endpoint were not read");

	write_file(pedals, "invertedandmore\n");
	if (t150_client_setting("pedals", v, sizeof(v)) == 0 &&
	    strlen(v) >= sizeof(v))
		fail("a long setting overran its buffer");

	/* The wrapper takes one from there, whole, and only a whole one. */
	fake_state[GAS / 4] = 640;
	write_file(pedals, "windows\r\n");
	if ((dev = wrap_fake(&fake_wheels[2], NULL, "")) != NULL) {
		check_axis(dev, "the menu's Windows layout", GAS, 4, 640);
		(void)IDirectInputDevice8_Release(dev);
	}
	write_file(pedals, "windowsandmore\n");
	if ((dev = wrap_fake(&fake_wheels[2], NULL, "")) != NULL) {
		check_axis(dev, "a word that only starts like it", GAS, GAS,
		    640);
		(void)IDirectInputDevice8_Release(dev);
	}

	/* And a bottle's own over it. */
	write_file(brake, "50\r\n");
	check_brake(&fake_wheels[2], "", NULL, 750, 500);
	check_brake(&fake_wheels[2], "", "80", 800, 750);
	check_brake(&fake_wheels[2], "", "", 750, 750);

	(void)DeleteFileA(brake);
	(void)DeleteFileA(pedals);
	(void)DeleteFileA(ep);
	(void)SetEnvironmentVariableA("T150_ENDPOINT", NULL);
}

int
main(int argc, char *argv[])
{
	t150_client_init_lock();
	t150_device_init_lock();
	t150_effect_init_lock();

	test_direction();
	test_direction_round_trip();
	test_a_dx5_effect_is_not_read_past_its_end();
	test_constant();
	test_periodic_and_condition();
	test_guids();
	test_wheel_match();
	test_stable_instance();
	test_pedals();
	test_brake();
	test_range_change();
	test_swapped_ranges();
	test_events();
	test_formats();
	test_windows_layout();
	test_windows_own_format();
	test_names_left_alone();
	test_bad_formats();
	test_force_feedback_state();
	test_setting_beside_the_endpoint();

	if (argc > 1)
		test_load(argv[1]);
	else
		printf("dll_check: no dll given, skipped the load test\n");

	if (failures != 0) {
		fprintf(stderr, "dll_check: %d failure(s)\n", failures);
		return 1;
	}

	printf("dll_check: ok\n");

	return 0;
}
