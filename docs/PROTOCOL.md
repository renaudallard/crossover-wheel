# Thrustmaster T150 protocol

Every constant in `include/t150/t150.h` comes from one of these sources.
Nothing here is inferred, and the points that remain unconfirmed against
real hardware are called out as such.

Sources:

- [scarburato/t150_driver](https://github.com/scarburato/t150_driver), the
  Linux T150 driver, for the settings and force feedback opcodes.
- [scarburato/hid-tminit](https://github.com/scarburato/hid-tminit) and the
  in-tree `drivers/hid/hid-thrustmaster.c`, for the boot to firmware switch.
- [Kimplul/hid-tmff2](https://github.com/Kimplul/hid-tmff2), for the
  contrast with the newer T300 family.

## USB identity

| State | VID | PID |
| --- | --- | --- |
| Boot, shared by every T-series wheel | `044F` | `B65D` |
| Firmware, T150 | `044F` | `B677` |

## Boot to firmware switch

Two control transfers on endpoint 0 take the wheel out of boot mode, and they
are all that `t150boot`, the daemon and the application send. The Linux driver
sends five packets on the interrupt OUT pipe before them. An earlier version of
this document said that leaving those out is what leaves a wheel blocked. It is
not: a T150 switched without them takes settings, renders force feedback and
reports its buttons ([PROBES.md](PROBES.md) question 2), and what had held it
was its autocenter (RESEARCH.md A15).

### The five packets the Linux driver sends first

They go out while the wheel is still at `B65D`, on endpoint `0x01`:

```
42 01 00 00 00 00 00 00 00
0a 04 90 03 00 00 00 00
0a 04 00 0c 00 00 00 00
0a 04 12 10 00 00 00 00
0a 04 00 06 00 00 00 00
```

Source: `drivers/hid/hid-thrustmaster.c`, `setup_0` to `setup_4`, sent by
`thrustmaster_interrupts()` which `thrustmaster_probe()` calls **before** the
model query. Its comment explains them as a crash fix for the T300RS and
notes they harm no other wheel. Akellacom's macOS T300RS driver ships the
same five and states they "MUST be sent before the mode switch".

They are sent on `cur_altsetting->endpoint[1]`, which on the measured T150 is
the interrupt OUT endpoint `0x01`. `probe_intr -I` sends them too, as root.
Whether they change anything on a T150 is unsettled.

### The two control transfers

Both are vendor requests on endpoint 0.

1. Model query: `bmRequestType 0xC1`, `bRequest 73`, `wValue 0`, `wIndex 0`,
   `wLength 16`. Response byte 6 is the attachment, byte 7 is the model.
2. Mode switch: `bmRequestType 0x41`, `bRequest 83`, `wValue` = the
   per-model switch value, no data stage.

For the T150: model `0x03`, attachment `0x06`, switch value `0x0006`.

The wheel then detaches and re-enumerates at `B677`.

Both requests carry recipient = interface with `wIndex` 0, which is the
interface macOS's HID driver owns. Whether they can be issued at all from
macOS userspace, and with what privilege, is what `probe_ep0` measures.

## USB endpoints in firmware mode

| Direction | Address | Max packet |
| --- | --- | --- |
| Interrupt IN | `0x82` | 16 |
| Interrupt OUT | `0x01` | 32 |

**Measured**, by `probe_intr` enumerating the pipes on interface 0. The wheel
has exactly these two.

This settles the disagreement recorded here before. `t150_driver` discovers
the OUT endpoint at runtime, its own `traffic/old_caps/t150_test.py` writes
to `0x01`, and macoswheels recorded `0x02`: it is **`0x01`**. The IN address
was written down here as `0x81` on nothing better than assumption, and is
**`0x82`**.

The 32-byte maximum matters for the force feedback packets: `ff_commit` is
15 bytes, so everything in this document fits in one transfer.

## HID report descriptor

**Confirmed on current hardware.** `probe_hid` dumped the firmware mode
descriptor, 130 bytes, and its output report is exactly what the firmware 3.5
capture said: report id `0x0A`, vendor usage page, 14 bytes.

macOS reports `MaxOutputReportSize` 15, which is those 14 bytes plus the
report id byte. **`ff_commit` is 15 bytes of payload, so it does not fit the
declared report**, while it fits the interrupt OUT pipe's 32-byte maximum
with room to spare.

That looked decisive for the transport question and was not: the settings
packets are 2 to 4 bytes, fit either way, and were later measured to work on
both. The objection to `ff_commit` specifically was settled the same way, by
hardware: a 15-byte unnumbered payload is accepted and the effect it carries
is felt, which is what A43 and everything since rest on. Note macOS accepted a
15-byte unnumbered payload without complaint, so if the report length is the
problem the firmware is where it is enforced, not the HID stack.

The firmware mode descriptor also differs from boot mode in ways worth
knowing: the top level usage is Joystick (`0x04`) rather than Gamepad, X is
16 bits where boot mode had 12, and there are input reports `0x02` and `0x14`
that boot mode does not declare.

The original derivation, which the measurement confirms:

```
85 0A           Report ID (0x0A)
06 00 FF        Usage Page (vendor 0xFF00)
09 0A           Usage (0x0A)
75 08 95 0E     Report Size 8, Report Count 14
26 FF 00        Logical Maximum 255
46 FF 00        Physical Maximum 255
91 02           Output (Data, Var, Abs)
```

The descriptor also declares a Generic Desktop Joystick application
collection with a 16-bit X axis, an 8-bit Y, Rz and slider, thirteen buttons
and a hat, which is why macOS already exposes the wheel as a working
joystick with nothing installed. There is no Physical Interface Device
collection anywhere in it, which is why games see no force feedback.

**Resolved: the firmware accepts both.** The descriptor declares a 14-byte
output report, and the Linux driver ignores the HID layer entirely, writing
2 to 4 raw bytes straight to the interrupt OUT pipe with no report id prefix.
That looked like a contradiction Phase 0 had to settle, and it was settled
in the HID layer's favour as well: `probe_setreport`, sending an unnumbered
4-byte payload through `IOHIDDeviceSetReport`, changes the autocenter and the
wheel obeys. `probe_intr` does the same on the interrupt OUT pipe. So the
settings packets below reach the firmware either way. RESEARCH.md A19.

That matters because only one of them costs anything: the HID path needs no
root and leaves the device with macOS, so CrossOver keeps the wheel while the
daemon writes to it.

The newer T300 family was the reason to think this possible: `hid-tmff2`'s
`t300rs_send_buf()` ends in `hid_hw_request(hdev, report,
HID_REQ_SET_REPORT)`, so Thrustmaster firmware is capable of accepting HID
output reports. The older T150 turns out to be as well.

**Force feedback was a separate question and is answered.** The effect packets
below were sent on both pipes with the autocenter cleared and the gain set and
the wheel did not move (RESEARCH.md A20), until A28 found what was missing:
the firmware renders nothing at all while no application holds the wheel's
input open, and macOS never opens it. The daemon does, and with the input open
the effects below drive a game's force feedback on real hardware.

## Opening and closing the wheel's input

Two bytes each, on the interrupt OUT endpoint:

```
[0x42, 0x04]      open the input
[0x42, 0x05]      sent twice, immediately before the close
[0x42, 0x00]      close the input
```

The driver builds each as a little-endian `uint16`, `0x0442`, `0x0542` and
`0x0042`, so the opcode is the low byte and leads on the wire. It sends them
with `usb_interrupt_msg()` on `pipe_out` with length 2: the open from
`t150_input_open()` before `hid_hw_open()`, and after `hid_hw_close()` the
`0x05` packet twice followed by the close.

**Nothing is rendered until the input is open, and this is what opens it.**
Measured: the same effect upload moves the wheel with `42 04` ahead of it and
does nothing without. RESEARCH.md A28.

**The firmware tracks whether an application has the input open**, and that is
not a guess: `t150_set_enable_autocenter`'s comment says the autocentering
effect "is always active while no input are open", which is exactly what this
project measured before it understood why. On macOS an application that opens
the wheel does not open its input, so unless something sends `42 04`, as the
daemon does, the wheel believes no application is there.

Force feedback is gated the same way. That was the open question and it is
answered: it explains every silent effect run this project ever made.
Akellacom's T300RS driver sends its own open command, `60 01 05`, before
range, gain or any effect, which is the same shape one wheel family over.
See RESEARCH.md A26 and A28.

> `hid-t150/hid-t150.c` `t150_init()` for the three values, `hid-t150/input.c`
> `t150_input_open()` and `t150_input_close()` for how they are sent.

## Settings packets

All except gain share one form, and reach the firmware on either
transport:

```
[0x40, op, arg_lo, arg_hi]      little-endian uint16 argument
```

| op | Meaning | Argument |
| --- | --- | --- |
| `0x03` | Autocenter spring force | 0..100, a hardware percent |
| `0x04` | Keep the autocenter once an application opens the input | 0 off, 1 on |
| `0x11` | Rotation range | `degrees * 0xFFFF / 1080` |

**`0x04` is not an on/off switch, and reading it as one wastes days.** The
driver's own comment is explicit: it means "the autocenter effect is to be
kept enabled when the input is opened", and "the autocentering effect is
always active while no input are open".

So while nothing has the input open, which on macOS is until the daemon opens
it, the autocenter is always on and `0x04` changes nothing observable. **The
only way to free the wheel then is to set its force to zero with `0x03`.**
Measured: `40 04 00 00` leaves a wheel gripped, and `40 03 00 00` releases it
completely. With the input open the flag should decide whether the spring
survives, so the daemon sends it with the force, but no wheel has confirmed
that (RESEARCH.md A15).

Gain is two bytes with a different opcode:

```
[0x43, gain]
```

**Full scale is `0x80`, not `0xff`.** The driver's original setter documented
"a value between 0x00 and 0x80 where 0x80 is 100% gain" and passed `0x66` as
its "~80%" default, which is 102/128 = 79.7%, and the one capture of a working
session sets `43 80`. Three independent agreements.

An earlier version of this document said the opposite, on the strength of the
current driver assigning a `uint16` straight into a `uint8` slot, and called
the narrowing "behaviour, not a bug to fix". It is a bug. Commit `0e7c85f`,
February 2025, widened the parameter to 0..0xffff for the Linux force feedback
API without changing the assignment, so its own "~75%" default of `0xbffe`
truncates to `0xfe` on the wire, nearly double full scale. Do not reproduce
it.

The driver's force feedback path has a second, three-byte form,
`struct ff_change_gain { uint8_t f0; uint16_t gain; }` giving
`[0x43, lo, hi]`. No capture contains it and this project does not send it.

Rotation range is clamped to 270..1080 by `t150_driver` before scaling. The
vendor's own driver does not scale at all: it switches on six discrete ranges
and stores a literal token beside the degrees it means. At `0x14004a8f5` in
`tmHidUsb.sys` that pair is `mov eax, 0xd555` and then `mov [rsi+0x68c],
0x384`, which is 900. The three tokens visible as literals are `0x3fff` for
270, `0x5555` for 360 and `0xd555` for 900.

The Linux driver's scaling agrees with two of those and misses the third: 900
is exactly 54612.5 parts of `0xffff`, and truncating gives `0xd554`. Rounding
instead would fix 900 and break 270. So `t150_range_arg` carries the vendor's
tokens for the ranges the vendor names and scales anything else, and whether
the firmware accepts a range outside the six is not known. This
document previously attributed that clamp to the firmware, which the driver
source does not support and no measurement here has tested. The scaling in
`t150_range_arg()` is checked against recorded values in
`tests/header_check.c`.

## Force feedback upload

This is what `src/lib/encode.c` emits and what a game's forces travel as. Every
field below is transcribed from `t150_driver`'s
`hid-t150/forcefeedback.h` structures and the functions in
`hid-t150/forcefeedback.c` that fill them. All structures are `__packed` and
every multi-byte field is little-endian.

Each effect uploads as three packets, sent on the interrupt OUT endpoint in
this order. `slot` below is the driver's `effect->id`.

The whole set goes whenever `ff_first` or `ff_commit` changes, because those
carry the envelope, the duration and the effect's type: the effect is being
redefined rather than moved. A change to `ff_update` alone is a level moving,
and that goes on its own, which is what Thrustmaster's own driver does.
`tmp/oldffb/directX_constforce.pcapng` uploads an effect once and then
modulates it with twenty four bare `ff_update` packets, never re-stating the
pair around them. A bare `ff_first` or a bare `ff_commit` is never sent: no
wheel has been seen receiving one. `crossover-wheeld -t` restores the old
behaviour of sending all three on any change, and nothing at all is sent when
nothing changed. See THE EMITTER in
[`crossover-wheeld(8)`](../man/crossover-wheeld.8).

**1. `ff_first`, 9 bytes, or 11 for a condition.** Envelope and the first slot
key.

```
f0  pk_id0:u16  attack_length:u16  attack_level  fade_length:u16  fade_level
                                                          [ f2  f3 ]  <- condition only
```

`f0` is the effect class, not a fixed opcode: `0x02` for constant and for
periodic, `0x05` for spring and damper.
`pk_id0 = slot * 0x1C + 0x1C`, little-endian and sixteen bits wide: the byte
after it is the key's high half rather than a pad, which matters from slot 9
on, where the key passes 0xFF. RESEARCH.md A40. Lengths are milliseconds.

**A constant or a periodic ends at `fade_level`.** Measured in Thrustmaster's
own driver: `02 1c 00 e8 03 02 e8 03 01`, nine bytes and no trailer. This
document previously said eleven for every class, on the strength of the Linux
driver's struct, and that put two spurious bytes at the head of every effect
upload this project sent.

**A condition carries a two-byte trailer, and it is not one constant pair.**
Spring uploads end `46 54`, damper uploads end `64 64`. `0x54` and `0x64` are
exactly the spring and damper saturation maxima in the table below, so the
trailer reads as a saturation hint keyed to the effect type. The Linux driver
hardcodes `46 54` for both, which is why this document once called the values
"unexplained".

The driver's own comment marks the two level fields as wrong, and it fills
`fade_length` from the attack length, which is a bug in that driver and must
not be copied. It also leaves the envelope fields uninitialised for
conditions, so its condition `ff_first` puts stack bytes on the wire; the
vendor sends zeros there.

> `traffic/ffb/windows/constant0.pcapng` and `windows/spring0.pcapng` for the
> vendor, `traffic/ffb/damper0.pcapng` for the damper trailer. None are in the
> working tree: they were deleted in commit `7c1f80e` and have to be recovered
> from git history. RESEARCH.md A27.

**2. `ff_update`, 4, 8 or 11 bytes.** The effect-class parameters.

```
class  pk_id1:u16  <class-specific payload>
```

`pk_id1 = slot * 0x1C + 0x0E`, little-endian and sixteen bits wide like the
other key. The class byte here uses a
different set from `ff_first`:

| class | payload | bytes |
| --- | --- | --- |
| `0x03` constant | `level:i8` | 4 |
| `0x04` periodic | `magnitude:i8 offset:i8 phase:u8 period:u16` | 8 |
| `0x05` condition | `right_coeff:i8 left_coeff:i8 center:i16 deadband:i16 right_sat:u8 left_sat:u8` | 11 |

**3. `ff_commit`, 15 bytes.** Correlates the other two through both slot keys
and declares the effect type, duration and start delay.

```
f0  id  effect_type:u16  length:u16  f1:u16  f2  pk_id1:u16  pk_id0:u16  delay:u16
```

`f0` is `0x01`, `id` is the slot, and `f1` and `f2` are 0. `length` is the
duration in milliseconds, with `0xFFFF` meaning endless; a finite length that
scales to `0xFFFF` is capped one millisecond short, so that it cannot be read
as endless. `delay` is a 16-bit little-endian millisecond value in the last two
bytes. Fifteen bytes in total.

| `effect_type` | Effect |
| --- | --- |
| `0x4000` | constant |
| `0x4020` | **square** |
| `0x4021` | **triangle** |
| `0x4022` | sine |
| `0x4023` | sawtooth up |
| `0x4024` | sawtooth down |
| `0x4040` | spring |
| `0x4041` | damper |

**All eight come from Thrustmaster's own driver.** Its HID PID report
descriptor declares the effect type array as constant, square, triangle,
sine, sawtooth up, sawtooth down, spring, damper, and the driver indexes a
nine-byte table with that position to get the low byte: `00 00 20 21 22 23
24 40 41`. Six of the eight are codes this project had already; the two new
ones are square and triangle, in an order that is not numeric and could not
have been guessed. RESEARCH.md A40.

That also settles `0x4025`, which renders nothing on hardware (A34): the
table has no ninth entry, so it is not a waveform at all.

**Effect control**, 4 bytes, starts or stops an uploaded effect:

```
[0x41, slot, mode, times]
// mode: 0x41 play, 0x00 stop
// times: repeat count when playing, 0x01 when stopping
```

There is no erase packet. The driver's `t150_ff_erase()` sends nothing and
just frees the slot, having observed that the Windows driver does the same.

### Converting DirectInput units to the wire

The driver converts from Linux `ff_effect` units. Ours arrive in DirectInput
units instead, so both are recorded here; the divisors are the wheel's, the
input ranges are not.

| Field | From Linux `ff_effect` | Wire range |
| --- | --- | --- |
| periodic magnitude, offset | `value >> 8` | `int8` |
| periodic phase | `phase / ((360 * 100) / 0xFF)` | 0..255 = 0..360 degrees |
| periodic period | milliseconds, unscaled | `uint16` |
| constant level | direction-projected, then `/ 0x01FF` | `int8` |
| condition coefficients | `/ 0x147` | -100..+100 |
| condition centre | `/ (0x7FFF / 0x01F4)` | -500..+500 |
| condition deadband | `/ (0xFFFF / 0x03E8)` | 0..1000 |
| spring saturation | `/ 0x030C` | 0..0x54 |
| damper saturation | `/ 0x028F` | 0..0x64 |
| autocenter force | `round(force * 100 / 0xFFFF)` | 0..100 |
| gain | `value * 0x80 / full scale` | 0..0x80 |

Three of those are worth flagging rather than trusting.

The **constant level stops at 64** while a periodic magnitude reaches 127.
The condition divisors all land exactly on maxima the driver's own struct
comments document, which is good evidence the derivation is sound, but no
comment documents a constant's ceiling. It may just be conservative.
`probe_setreport` can compare `0x40` against `0x7f` directly.

The **envelope levels run to 127.** The Linux driver divides by `0x1fff`,
which would give a range of 0 to 4, and its own comment says the field is
wrong; this project guessed the full byte, 255. Both are wrong. The vendor's
descriptor declares attack level and fade level as logical maximum 127
against a physical maximum of 10000, and that is what the encoder now uses.

The **start delay is a whole 16-bit millisecond field.** It was read here as
a single high byte, making the unit 256 ms, which meant every delay under
25.6 seconds was sent as zero. The descriptor declares 16 bits and a vendor
capture carries a 100 ms delay as `64 00` in the last two bytes.

One more asymmetry, in the encoder rather than the protocol: the direction is
projected onto the X axis for a constant force and ignored for everything
else, because that is what the driver does. A periodic arguably deserves the
same treatment. Left alone until hardware can say.

Note that `ff_commit` is 15 bytes while the declared output report is 14.
Both framings are known to reach the firmware for settings, so that no longer
picks a winner. macOS accepted a 15-byte unnumbered payload without
complaint, but nothing confirms all 15 bytes arrived, and no effect has yet
rendered on either transport. This is the one place the length question could
still bite.

## Effect coverage

| DirectInput effect | T150 hardware | Plan |
| --- | --- | --- |
| Constant | yes | pass through |
| Sine, sawtooth up, sawtooth down | yes | pass through |
| Spring | yes | pass through |
| Damper | yes | pass through |
| Square | yes, `0x4020` | pass through |
| Triangle | yes, `0x4021` | pass through |
| Friction | no | downgrade to damper |
| Inertia | no | downgrade to damper |
| Ramp | not in the protocol | synthesize as a time-sliced constant |

Square and triangle went back and forth here: recorded as native, then
withdrawn because `t150_driver` supports neither and no type code was known,
now native again on the vendor's own authority. The Linux driver's list
(`FF_GAIN`, `FF_PERIODIC`, `FF_SINE`, `FF_SAW_UP`, `FF_SAW_DOWN`,
`FF_CONSTANT`, `FF_SPRING`, `FF_DAMPER`) is a limit of that driver, not of
the firmware.

Downgrading rather than refusing is deliberate: a game that gets
`DIERR_UNSUPPORTED` from `CreateEffect` may disable force feedback outright,
which is a worse outcome than an approximated waveform.
