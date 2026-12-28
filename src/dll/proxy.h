/*
 * proxy.h - internals of the in-bottle DirectInput 8 proxy.
 *
 * The proxy forwards everything it does not care about to the real builtin
 * dinput8, and wraps only the force feedback surface of the one device it
 * recognises. Every other device, and every other call, reaches the builtin
 * untouched and unwrapped, because the cheapest way to avoid breaking a
 * game is to not be in its way.
 *
 * Copyright (c) 2026 Renaud Allard
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef T150_PROXY_H
#define T150_PROXY_H

/* The Makefile stamps this from git describe; a bare compile still builds. */
#ifndef T150_PROXY_VERSION
#define T150_PROXY_VERSION "unknown"
#endif

#define DIRECTINPUT_VERSION 0x0800

/* COBJMACROS gets the IClassFactory_* call helpers; dinput.h has its own. */
#define COBJMACROS

#include <windows.h>
#include <objbase.h>
#include <dinput.h>

#include <stdint.h>

#include "t150/effect.h"
#include "t150/proto.h"

/*
 * The daemon connection. One per process, guarded by its own lock, because
 * DirectInput calls arrive from whichever thread the game feels like using.
 * There is no stop: a DLL's only teardown hook is DllMain, which cannot wait
 * on the keepalive thread without deadlocking the loader, and a game on its
 * way out is what the daemon's watchdog is for.
 */
int	t150_client_start(void);

/*
 * Whether a daemon is listening, without saying anything to it. Enumeration
 * wants only this, and asking with a full connect meant asking with the token,
 * which is what lets the daemon displace whoever holds the wheel.
 */
int	t150_client_listening(void);

/*
 * Which connection this is, and whether it is up, both of the same moment and
 * without waiting for a call that is under way. An effect that uploaded to an
 * older one has to say itself again, because the daemon on the other end of a
 * new connection has never heard of it, and an upload has to know both facts
 * to decide anything. Pass NULL for online when only the generation is wanted.
 */
unsigned int t150_client_state(int *online);

/*
 * Send one frame and wait for its reply. Returns 0 when the daemon answered
 * with OK. A failure here drops the connection rather than retrying, because
 * a half spoken protocol is worse than no force feedback.
 */
int	t150_client_call(uint8_t op, const void *payload, size_t len);

/*
 * The same on the connection there is, never making one, for a thread of
 * the proxy's own: a connection made there would be the process asking for
 * the wheel on a schedule of its own. Returns 0 when the daemon answered OK, 1
 * when it answered an error, -1 when there was no connection or it broke. *gen
 * is the connection it was sent on.
 */
int	t150_client_send(uint8_t op, const void *payload, size_t len,
	    unsigned int *gen);

/*
 * The rev lights. The first is handed every Escape the game sends on the
 * wheel's device and keeps the revs it finds in one; the second starts the
 * thread that says them, once for the process, when a wheel with lights is
 * wrapped. It must be called after a connect, which pins the module the
 * thread runs in. RESEARCH.md G16.
 */
void	t150_leds_escape(const DIEFFESCAPE *esc);
void	t150_leds_start(void);

/*
 * A setting the menu bar application keeps beside the daemon's endpoint,
 * read as one word. 0 when there is one.
 */
int	t150_client_setting(const char *name, char *out, size_t outlen);

/* The wheels this proxy exists for, matched on the product GUID. */
int	t150_is_wheel(const GUID *product);

/* And those of them with rev lights. */
int	t150_has_leds(const GUID *product);

/*
 * The instance GUID a game is given for a wheel, in place of the one
 * DirectInput made up, one per kind of wheel: t150_instance_for gives the
 * one for a product, NULL for anything else. Then the test for one coming
 * back, and the product word it stands for.
 */
extern const GUID t150_instance_guid;
extern const GUID t150_g923_instance_guid;
extern const GUID t150_g29_instance_guid;
const GUID *t150_instance_for(const GUID *product);
int	t150_is_stable_instance(const GUID *instance);
DWORD	t150_stable_product(const GUID *instance);

/*
 * A wrapped device. The effect objects it hands out point back at it.
 *
 * The vtable pointer is first and must stay first: a game holds this as an
 * IDirectInputDevice8 and the whole thing works by the two layouts agreeing
 * at offset zero.
 */
struct t150_device {
	const void		*vtbl;
	IDirectInputDevice8W	*inner;
	LONG			 refs;
	int			 wide;		/* the game asked for the A or W interface */
	/*
	 * Whether the game holds this object acquired (HELD, or TAKEN once
	 * that was found to have been taken from it), and whether it said the
	 * object only reads. A game may have several for one wheel and only
	 * the one that drives the forces ends them by letting go.
	 */
	LONG			 held;
	int			 reads_only;
	LONG			 uses;		/* the game and its effects */
	DWORD			 gain;		/* last DIPROP_FFGAIN seen */
	DWORD			 autocenter;	/* last DIPROP_AUTOCENTER seen */
	/*
	 * The connection each of those two was last told to. A restarted
	 * daemon is a fresh session that starts at full gain and knows nothing
	 * of what the game asked for, and DirectInput gives a game no reason
	 * to set a property twice, so the proxy is the only thing that can say
	 * it again. Each is said again only if the game set it: autocenter
	 * defaults to on here, and saying that unasked would replace the
	 * daemon's own spring with a full one. Each keeps its own connection
	 * because setting one says nothing to a new daemon about the other.
	 * Zero is no connection, which is what a refused one is recorded as:
	 * the daemon does not remember a setting it answers an error to.
	 */
	unsigned int		 gain_gen;
	unsigned int		 autocenter_gen;
	int			 gain_set;
	int			 autocenter_set;
	GUID			 product;	/* which wheel, for its pedals */
	int			 pedal_swap;	/* exchange gas and brake */
	int			 pedal_invert;	/* pedals rest at zero, not max */
	int			 windows;	/* its axes named as on Windows */
	int			 brake_full;	/* percent of its travel to full */
	int			 brake_found;	/* the brake is there */
	int			 gas_found;	/* and the accelerator */
	DWORD			 brake_ofs;	/* the brake in the state, by wheel */
	DWORD			 gas_ofs;	/* and the accelerator */
	DWORD			 df_size;	/* dwDataSize of the game's data format */
	LONG			 range_min[2];	/* dinput's range, brake then gas */
	LONG			 range_max[2];
};

HRESULT	t150_device_wrap(IDirectInputDevice8W *inner, int wide,
	    const GUID *product, void **out);
void	t150_device_unuse(struct t150_device *d);

/*
 * Take and give back one of the wheel's effect slots. Returns -1 when there
 * is no room left. Process wide, not per device: see device.c for why.
 */
int	t150_slot_alloc(void);
void	t150_slot_free(int slot);

HRESULT	t150_effect_create(struct t150_device *dev, REFGUID guid,
	    const DIEFFECT *params, IDirectInputEffect **out);

/*
 * Walk the live effect objects a device created, which is what DirectInput's
 * EnumCreatedEffectObjects is for.
 */
HRESULT	t150_effect_enum(struct t150_device *dev,
	    LPDIENUMCREATEDEFFECTOBJECTSCALLBACK cb, LPVOID ref);

/*
 * Stop the device's own effects, all but one if that is given, and send nothing
 * for those with nothing to stop.
 */
void	t150_effect_stop_of(const struct t150_device *dev,
	    const IDirectInputEffect *but);

/*
 * Stop every effect this process holds, and with a reset release them all as
 * well, which only the device knows of. See held() in effect.c.
 */
void	t150_effect_stop_all(int reset);

/*
 * The same for a pause, which remembers what was running, and the continue
 * that puts it back. DISFFC_PAUSE has no wire opcode, so the proxy stops
 * everything for it and only this can tell a continue what to restart.
 */
void	t150_effect_all_paused(void);
void	t150_effect_all_continued(void);

/*
 * Nothing is to move the wheel, or no longer for this reason: the game turned
 * the actuators off, or the wheel was taken from it. Stops everything and holds
 * back every start.
 */
#define T150_OFF_GAME	1
#define T150_OFF_TAKEN	2
void	t150_effect_actuators(int why, int on);

/*
 * The game was given the wheel. If it had turned the actuators off, that puts
 * them on and leaves nothing playing: the next force it starts is felt, and
 * none that it had before.
 */
void	t150_effect_acquired(void);

/*
 * What this process holds, for the device level status a game can ask for.
 * One walk, because a status that says nothing is downloaded and something is
 * playing describes no state this proxy can be in.
 */
void	t150_effect_survey(int *downloaded, int *playing, int *paused,
	    int *off);

/*
 * And that survey as a DIGFFS_ word. Exposed rather than kept static for the
 * reason t150_effect_convert is: it is a table of rules that can be checked
 * without a wheel, and it was a constant for a long time without anyone
 * noticing.
 */
DWORD	t150_ff_state(int online, int downloaded, int playing, int paused,
	    int off);

/* Say again the device properties this connection has not taken. */
void	t150_device_replay_props(struct t150_device *dev, unsigned int gen);

/*
 * Fold a DIEFFECT into the normalized model, honouring only the fields the
 * flags name and leaving the rest of ef alone. Exposed rather than kept
 * static because it is the fiddliest code in the proxy, and the only part
 * that can be checked without a wheel.
 */
void	t150_effect_convert(struct t150_effect *ef, const DIEFFECT *p,
	    DWORD flags);

/*
 * And the way back: a stored direction in the coordinate system a caller of
 * GetParameters asked for. DirectInput's contract is that the caller names
 * one and the device converts, which is what this is for.
 */
void	t150_direction_out(uint32_t direction, DWORD system, LONG *out,
	    DWORD naxes);

/*
 * Which of our effect kinds a DirectInput effect GUID is, or
 * T150_EFFECT_NONE for one we do not recognise.
 */
uint8_t	t150_kind_from_guid(REFGUID guid);

/* Everything the proxy prints goes through here, and only when asked. */
void	t150_log(const char *fmt, ...);

#endif /* T150_PROXY_H */
