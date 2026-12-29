# What is known, and how

This is the evidence base. Every claim below was checked against source or
official documentation rather than recalled, and carries its citation. A new
session should treat section D as closed: those routes were investigated and
are dead, and re-exploring them wastes days.

Where a claim could not be verified it appears in section E, not in A to C.

**The project's question is answered.** A game drives the wheel: Assetto
Corsa, on hardware, with force feedback its tester compares to the same wheel
on Windows under Thrustmaster's own drivers. Nothing is installed system wide
and nothing needs root. What is left is in the README under "What is left",
and it is short.

**What this file is for now** is the reasoning behind decisions that look
arbitrary from the code, and a record of how often this project's own
conclusions turned out to rest on measurements that did not support them.
A34 forbade the only fix for a real problem for four releases because a null
result from a broken path was written up as a finding. A41's advice was
sound but was judged against a correction that had never worked (A45). A46
cost four releases of looking in the wrong place because the first report
happened to name the wheel's centre. A47 then repeated A34's mistake, one
entry below it and one day later, by crediting a tester with a test he had
not run. **The pattern is always the same: a conclusion written down more
strongly than the measurement behind it.** That is the failure mode this file
exists to catch, and it has caught it more often than it has prevented it.

---

## A. What already works on a stock Mac

**A1. macOS enumerates the wheel as an ordinary joystick with nothing
installed.** Its descriptor contains a Generic Desktop / Joystick application
collection with four 16-bit axes, X over the whole range and Y, Rz and a slider
up to 1023, thirteen buttons and a hat, so the steering and pedals already
reach games.

**The buttons were lost for a long time and A21 showed the wheel was not
to blame.** They are declared, they change on the interrupt IN pipe when
pressed, and for many sessions CrossOver registered none of them. Solved:
on the hidraw route with the B10 knob, all thirteen arrive in the bottle
with their identities intact (A37). The installer now turns hidraw off for
the whole bottle, which defeats that knob, so keeping the route the
thirteen were measured on means unticking its box or passing
`--keep-hidraw` (A25). The remaining pedal mislabel is the
descriptor's own, and the proxy leaves it alone: a game that binds pedals
by asking you to press them resolves the labels itself, and correcting them
underneath twice broke a working setup. `T150_PEDALS` is there for a game
that cannot rebind, and it is off by default (A41).

> Decoded from `t150_driver/traffic/old_caps/hid_report_fw35`. Corroborated
> for Logitech by CrossWheel's troubleshooting page: "macOS recognizes the
> G29 natively as a game controller without any Logitech software".

**A2. An unprivileged process may open a HID device and call setReport.**
`IOHIDLibUserClient::open()` requires only `kIOClientPrivilegeLocalUser` for
unprivileged clients. Admin rights or an entitlement are required only to
seize a keyboard, or for devices carrying `kIOHIDProtectedAccessKey`.

> apple-oss-distributions IOHIDFamily, `IOHIDFamily/IOHIDLibUserClient.cpp`,
> `IOHIDLibUserClient::open()`.

**A3. Force feedback for a Logitech wheel has been done exactly this way on
Apple Silicon, in the open.** `fffb` opens the wheel with `IOHIDDeviceOpen`
and writes Logitech's classic 7-byte force feedback commands with
`IOHIDDeviceSetReport(kIOHIDReportTypeOutput, ...)`. No kext, no root.

> eddieavd/fffb, `include/fffb/hid/report.hxx` and `include/fffb/hid/device.hxx`.
> Note it opens with `kIOHIDOptionsTypeSeizeDevice`, which this project must
> not do. See B6.

**A4. The wheel's physical selector decides which device macOS sees, and only
one of the two is this project's.** Measured on a T150 on macOS, the first
hardware this project has been run against:

| Switch | Enumerates as | Node | Max output |
| --- | --- | --- | --- |
| PS3 | `044f:b65d` "Thrustmaster FFB Wheel" | one, page `0x01` usage `0x05` | 8 |
| PS4 | `044f:b66d` "Thrustmaster Racing Wheel FFB" | page `0x01` usage `0x05` and page `0xfff0` usage `0x40` | 32 |

`b65d` is the boot identity every T-series wheel shares, so the wheel still
needs the C6 mode switch to reach `b677`. `b66d` is a PlayStation 4
personality: a DualShock 4 shaped descriptor with an output report id 5 of 31
bytes and the `0xF0` to `0xF3` authentication feature reports. Both its
product string and `b65d`'s are generic rather than naming a model, so
neither identifies the wheel; only the C6 model query does.

**Everything in this project assumes the PS3 position.** In the PS4 position
there is no `b677`, none of the protocol in PROTOCOL.md applies, and
`probe_setreport` matches nothing.

**It arrives as a fault report about the software, so name it in the UI.**
Reported on 2026-08-17 as a wheel that stayed locked while the menu said no
wheel was found, on 0.2.5, and it was the selector. Those two symptoms are what
the PS4 position looks like from outside: the rigidity is the wheel's own, in
every mode and with no host involved, and a tool matching only `b677` and
`b65d` truthfully reports finding nothing. Together they read as broken
hardware that the software cannot see, which is a diagnosis nobody reaches from
"no wheel found". Anything here that reports the wheel missing should check
`b66d` before it says so, which is why `T150_PID_PS4` exists and what the menu
now does.

> Measured, plus scarburato/t150_driver's README: "For T150, always put the
> switch of your wheel to the `PS3` position before plug it into your
> machine!"

**A5. Two open questions answered, and one still open.** From the same run,
in boot mode: no node carries `ProtectedAccess`, so A2's restricted-device
case does not apply here. Unprivileged `IOHIDDeviceSetReport` of a four byte
unnumbered payload returned `kIOReturnSuccess`, both on an idle desktop and
with Assetto Corsa running in a bottle, so nothing CrossOver does provoked
B6's `kIOReturnExclusiveAccess`.

The wheel did not react: it stayed locked rigid throughout, before, during
and after every write. That is a negative result for those runs and **not**
an answer to E1, for two reasons. They were firmware mode opcodes sent to a
wheel still in boot mode, where nothing obliges the firmware to honour them.
And a wheel that is already held rigid has no room to demonstrate an
autocenter spring or a shorter lock to lock, so the observable the probe
relies on was not visible even in principle.

**So E1 cannot be answered until the wheel is out of boot mode and turning
freely.** Whatever holds it rigid is doing so before any of this project's
code reaches it, so a free wheel is a precondition of the measurement, not
one of its possible outcomes. That makes C6's mode switch, and therefore
`probe_ep0`, the next thing that has to work. It does: see A6.

**A6. The mode switch works, and the model query needs no privilege.**
Measured on the same wheel, in the PS3 position:

- `probe_ep0` as an ordinary user (uid 501), device unopened, returned
  `kIOReturnSuccess` with `49 00 21 00 00 00 06 03 ...`: attachment `0x06`,
  model `0x03`. That is hid-thrustmaster's T150 row, so **the wheel
  identifies itself as a T150** and **E5 is answered: vendor control
  transfers on endpoint 0 are available to an unprivileged process on macOS
  26**, with the device unopened, at step 1 of three.
- `sudo probe_ep0 -w` reported `kIOReturnNotResponding`. That is the
  expected answer rather than a failure: the wheel detaches the instant it
  accepts the switch, so it is gone before the completion can be delivered.
  It re-ran its power-on sequence and came back.
- Afterwards `probe_setreport`, which defaults to `044f:b677`, matched a
  node. **The wheel reaches firmware mode.**

**The switch write also needs no privilege.** A later run performed
`probe_ep0 -w` as uid 501 and the wheel switched. So the whole endpoint 0
path, query and switch, is open to an ordinary user on macOS 26, and the
finished tool never needs a password. E5 is fully answered.

**A7. Firmware mode is not the descriptor PROTOCOL.md describes.** The
`b677` node reports usage page `0x01` **usage `0x04`**, a joystick, where
boot mode reported usage `0x05`, a gamepad. Its `MaxOutputReportSize` is
**15**, not the 14 that C5 decodes from the firmware 3.5 capture.

Fifteen is the length of `ff_commit`, which PROTOCOL.md flags as the one
packet that does not fit a 14-byte report. So either the output report is 14
bytes plus a report id, or it is 15 bytes of payload, and the two readings
imply different framing. **The firmware mode descriptor has not been
dumped**, and doing so is now the cheapest useful measurement left:
`probe_hid -o .` while the wheel is at `b677`.

**A8. In firmware mode every write still returns success and the wheel is
still locked.** Superseded: A15 and A19 explain it. Every run described here
released the autocenter with `-A`, which does nothing, so the wheel was still
holding a full spring throughout and no framing could have shown a difference.
Kept because the framing matrix itself was sound and need not be repeated.

Autocenter on and off, rotation range at both extremes, with
and without report id `0x0A`, padded and unpadded: all `kIOReturnSuccess`,
and the wheel stayed rigid at centre throughout, unable to be turned by hand.

That reading was confounded the first time: every framing variant is the
*autocenter* action, which sets the spring to maximum and enables it, and
nothing disabled it in between, so a wheel obeying perfectly and a wheel
ignoring everything both ended up immovable.

**A third run removed the confound and the answer did not change.** It sent
`-A` first, on a wheel that was already rigid, then worked the whole matrix
with the spring released between each variant, then both rotation range
extremes. Every write returned `kIOReturnSuccess`. The wheel never moved and
never became turnable.

**The confound was not removed, because `-A` does not release the spring.**
That is A15. The matrix ran with the autocenter at maximum from the first
variant onwards, exactly as in the run before it. Substituting `-a 0` is what
made the same tool, on the same wheel, produce A19.

**A9. The wheel is healthy, and rigid is its resting state.** An earlier
reading of this blamed power, on the strength of Thrustmaster documenting a
wheel that fails to calibrate. That is not what is happening: **the wheel
does perform its startup calibration** whenever it has mains power, sweeping
and centring as documented. So the motor drives, the position sensor reads
and the firmware runs. Nothing is broken.

What it does *after* calibrating is hold itself rigid, and it does that in
every mode.

**It is rigid in the PS4 position too**, where the wheel takes no mode
switch, no driver and nothing at all from this project. So the rigidity is
not a response to anything sent: it is what this wheel does on its own once
it has calibrated, in every mode, with no host software involved.

That is worth knowing because it is consistent with the wheel's own default.
`t150_setup_task` in the Linux driver explicitly *disables* the autocenter as
one of the first things it does after probing, which only makes sense if the
wheel powers up with it on. A T150 holding full autocenter is genuinely hard
to move.

**C7 supplied a third and it was wrong.** It held that macOS's
`IOHIDDeviceSetReport` reaches the wheel over the control pipe and that
Thrustmaster firmware acknowledges that pipe and ignores it, on the authority
of an independent macOS driver for the sibling T300RS. A19 measured the
opposite on a T150: an unprivileged `IOHIDDeviceSetReport` changes the
autocenter and the wheel obeys.

**The real answer to this section is A15.** Every attempt that concluded the
wheel ignored us sent `0x04`, the autocenter enable flag, which does nothing
on macOS because the effect is active whenever no application has the input
open. Nothing was ever wrong with either pipe.

The two earlier hypotheses, both also retired by A15 and A19:

1. **HID output never reaches the firmware.** The writes are accepted by
   macOS and discarded, so nothing can change the wheel's resting state. This
   is C3's risk arriving exactly as feared, and it would mean E1 is answered
   no.
2. **The wheel wants something first.** The Linux driver sends a packet on
   the interrupt OUT pipe when the input device is opened, before any setting
   is honoured. This entry said its bytes were not recoverable, because the
   pointer is null at its declaration; A26 found where it is filled in, and
   the packet is `42 04`. Settings turn out not to be gated behind it, since
   they work without. Whether effects are is A26's question and is open.

Both predicted precisely what was measured, which is why neither could be
concluded at the time. Both are now settled and both were wrong: the wheel
frees under `40 03 00 00` on either pipe, so HID output does reach the
firmware and nothing has to be sent first.

The hypothesis that survives from this section is a narrower version of the
second one, and it applies to force feedback rather than to settings. The
autocenter is active "while no input are open", so the firmware does know
whether an input is open, and A20 records what that might mean for effects.

**A10. Two facts bound how rigid the wheel can actually be.**

The wheel calibrates, which means it drives itself through its whole range of
travel moments before it is found immovable. **A mechanical jam in the belt
or gear train is therefore ruled out**: a seized train cannot sweep.

And the T150's motor produces roughly 2 Nm. On a rim of that size it is on
the order of 1.4 kgf at the rim, which two hands beat comfortably. **No
firmware state, however wedged, can make this wheel genuinely immovable.**
Nor can a failed motor bridge: dynamic braking torque is proportional to
speed, so at a standstill it is zero, and a shorted bridge feels like treacle
rather than a wall.

So "cannot be turned" is very likely "very strongly held", which is what a
wheel sitting at maximum autocenter feels like to a light grip. **That is
exactly what it was.** `40 03 00 00` frees the wheel completely, on either
pipe, and the reason nothing this project sent ever persuaded it to stop is
that everything sent was `-A`. A15 and A19.

The electrical against mechanical question this section proposed to settle by
pulling the mains lead is therefore closed, and the answer is neither: the
hold was a firmware setting doing precisely what it was asked to.

> T150 motor output from published reviews; dynamic braking behaviour from
> standard motor control references. The mains-out test is reasoning from the
> T150's two supply rails rather than a documented procedure.

**A11. The wheel behaves identically on Linux, which is the expected result
and not a new fault.** Measured: a stock Linux machine holds the wheel just
as rigidly as macOS does.

That is what stock Linux should do. The kernel ships `hid-thrustmaster`,
which performs the mode switch and nothing else, and `hid-tmff`, which is an
older generic driver that does not speak this protocol. **There is no
in-tree T150 force feedback driver at all**; `scarburato/t150_driver` is out
of tree and has to be installed deliberately. So a stock Linux box reaches
exactly the state this project reaches on macOS: wheel switched to `b677`,
nothing driving it, wheel holding itself.

Two OSes agreeing says the behaviour is not macOS-specific, and it is not a
fault either: the wheel holds a full autocenter until something tells it not
to, and neither OS does on its own. A19.

**This makes the decisive experiment cheap, and it needs no Mac.** Install
`scarburato/t150_driver` on that same Linux machine, which is a DKMS module
with an `install.sh`, and watch the wheel.

- **It releases** — the wheel and the protocol are both fine. This is what
  happened, and it did not need Linux: `40 03 00 00` from macOS does it.
- **It stays rigid** — would have meant the wheel or its firmware revision.
  Did not happen.

And whichever way it goes, the same setup yields something this project has
wanted from the beginning. `usbmon` on that machine captures the exact bytes
a working driver puts on the wire: whether transfers go to the interrupt OUT
pipe or endpoint 0, the real framing behind the 14 against 15 byte question,
and enough traffic to check every encoder in `src/lib/encode.c` against
ground truth rather than against a reading of someone's source.

> `drivers/hid/Makefile` builds `hid-tmff.o` and `hid-thrustmaster.o` and no
> T150 force feedback driver; `scarburato/t150_driver` ships `install.sh`
> and DKMS.

**A12. The interrupt OUT route works mechanically, first time.** `probe_intr`
was run on the wheel and every step of it succeeded: capturing the device
from the HID driver, opening interface 0, finding the pipes, writing, and
handing the wheel back. Autocenter on and off, both rotation extremes and
gain all went out on the pipe and were accepted.

That answers the mechanical question and settles two protocol values that
were guesses:

| | Recorded before | Measured |
| --- | --- | --- |
| Interrupt OUT | `0x02` or `0x01`, unresolved | **`0x01`**, 32-byte packets |
| Interrupt IN | `0x81` | **`0x82`**, 16-byte packets |

The wheel has exactly two pipes on interface 0. The 32-byte maximum means
every packet in PROTOCOL.md fits one transfer, `ff_commit` included at 15.

What this run did **not** record is whether the wheel physically reacted,
which was the only thing E1 needed. Capture, write and release all returning
success says the bytes reached the firmware's doorstep; it does not say the
firmware acted on them. A15 later recorded the reaction, and E1 is answered.

**A13. The wheel is fine, and the initialisation was incomplete.** On a Linux
machine the same wheel switches to `b677`, reports itself as a
`Thrustmaster T150RS`, binds to **`hid-generic`** with no force feedback
driver whatsoever, and **turns freely**.

That is decisive twice over. The wheel is healthy, so nothing mechanical or
electrical is at fault. And nothing on that machine sent it a single setting,
because no T150 driver was loaded, so being free is not something settings
produce: it is what a properly initialised wheel simply is.

The difference is in the initialisation, and it is now identified.
`hid-thrustmaster` calls `thrustmaster_interrupts()` before the model query,
sending five packets on the interrupt OUT endpoint while the wheel is still
at the boot id. This project has only ever sent the two control transfers.
The five packets are recorded in PROTOCOL.md and `probe_intr -I` now sends
them, followed by the switch, without releasing the capture in between so
that nothing re-enumerates between the two.

> **Not needed after all.** Test 13 switched a T150 with the two control
> transfers alone, and settings, force feedback and buttons all worked
> afterwards (PROBES.md question 2). What had held the wheel was its
> autocenter (A15). Whether the five packets change anything on a T150 is
> still open.

> `drivers/hid/hid-thrustmaster.c`, `setup_0` to `setup_4` and
> `thrustmaster_interrupts()`, called from `thrustmaster_probe()` before
> `usb_fill_control_urb()`. The same five packets appear in Akellacom's macOS
> T300RS driver, described as mandatory before the mode switch.

**A14. The initialisation changed the wheel's behaviour.** `probe_intr -I`
was run: all five packets went out on the interrupt OUT pipe at the boot id,
the model query answered `0x06`/`0x03`, the switch went out, and the wheel
re-enumerated as `044f:b677 Thrustmaster T150RS`.

**The wheel then turned.** Against force, springing back to centre, where
before the same wheel from the same starting state was immovable. That is the
first physical change this project has ever produced, and it followed the one
thing that had been missing.

> **It may not have been the packets.** See the note under A13.

The same run finally captured the firmware mode descriptor. Its only output
report is id `0x0A` with 14 bytes of payload, exactly as the firmware 3.5
capture said, and `MaxOutputReportSize` 15 is those 14 plus the report id.
**So `ff_commit`, at 15 bytes of payload, cannot fit the HID output report at
all**, while it fits the interrupt OUT pipe's 32-byte packets easily. That
retires the contradiction PROTOCOL.md carried from the start, in favour of
the interrupt OUT route.

> **It favours neither.** Effects render through the HID path too (A28, A33).
> Whether the fifteenth byte arrives that way is E3.

**A15. The wheel obeys settings sent on the interrupt OUT pipe. E1 is
answered yes for that route.** Measured: `probe_intr -a 0`, which sends
`40 03 00 00` followed by `40 04 01 00`, left the wheel **free to turn with
no resistance at all**, from a state where it had been gripped. That is an
unambiguous physical reaction to bytes this project chose and sent.

It also explains every earlier failure to free it, and the explanation was in
the driver source the whole time. `t150_set_enable_autocenter`'s comment:
"true if the autocenter effect is to be kept enabled when the input is
opened. **The autocentering effect is always active while no input are
open**".

So `0x04` is not an on/off switch. It decides whether the autocenter survives
an application opening the input, and nothing on macOS opens the input the
way a Linux application does, so the autocenter is permanently active and
`0x04` changes nothing observable. Every `-A` sent in every session was a
no-op by design. **Only the force, `0x03`, releases the wheel.**

> **The precondition stopped being true.** "Nothing on macOS opens the input"
> was correct when measured and is not any more: since 0.1.37 the daemon holds
> the wheel's input open for as long as it holds the wheel, because with it
> shut the firmware rests the pedals at maximum. So `0x04` is no longer
> decorative, it is the flag that decides whether a requested centring spring
> survives at all, and the daemon now sends it with the force as `t150ctl`
> always has.
>
> **Unresolved, and the reason this note exists rather than a claim:** with
> the daemon running, a spring set to 25, 50, 75 or 100 all feel the same to
> the person testing it, where A17 measured 10 and 100 as clearly different
> with no daemon at all. Either the flag is not enough to make it survive an
> open input, in which case a centring spring and correct pedals cannot both
> be had this way, or the response saturates so early that everything above
> about 25 feels alike. **The test that separates them is one line: set a
> spring with the daemon stopped, and see whether the levels differ then.**
> Nobody should build anything on either answer until that has been run.

That retires the whole "the wheel is locked" line of investigation. The wheel
was never locked, never faulty, and never ignoring us once the initialisation
was right: it was holding a maximum autocenter that the command we kept
sending was never going to lift.

**A16. Force feedback has not been demonstrated, and has not yet been tested
properly.** Superseded by A20, which tested it properly and got the same
answer. Kept for the reasoning, one part of which did not survive: the HID
path was thought at the time never to have delivered a setting, and A19 later
showed it delivers them fine. The `ff_commit` length objection stands as a
question, since it is 15 bytes against a declared 14-byte report.

The effect upload sequences were sent through `probe_setreport`, the HID
path, and the wheel did not move. That was not evidence about the protocol at
the time, because the pipe then believed to be the only working one was not
used.

The test that would mean something is the whole sequence in **one**
`probe_intr` capture, because the release re-enumerates the device and an
uploaded effect is unlikely to survive it.

> **It does survive.** See the note under A20.

A second session ran the effect sequences again and again saw no movement,
and again sent every packet through `probe_setreport`. That was this
project's fault, not the tester's: PROBES.md and the README both still
prescribed the HID path for force feedback long after the settings
instructions had been corrected. Both now prescribe `probe_intr`.

That run also left the autocenter at maximum force on the interrupt OUT pipe
and never cleared it, so even had the effect packets arrived they would have
been working against a full-strength spring. The corrected sequence clears it
in the same capture.

**A17. Autocenter force has a physical effect, and it is not the effect its
name implies.** Measured: with the force set through the whole range the
wheel's resistance changes, and the change is felt as a stiffening around a
point rather than as a pull back to centre. Releasing the wheel does not
return it to zero.

This is the first time a parameter *value* this project sent has changed how
the wheel feels, as distinct from A15's on-or-off result, and it confirms the
settings transport a second way.

**A later run resolved what shape it is, and it is a spring.** At full force
the wheel is "hard to turn from position 0", which is a spring anchored at
centre resisting movement away from it. At force 10 of 100, `40 03 0a 00`,
there is no perceptible centring but the wheel is stiff for roughly the first
25 degrees. That is the same spring, too weak to overcome the belt and gear
train's own friction, so it resists leaving centre and cannot drag the wheel
back. The earlier "does not restore" reading was the friction, not the
opcode.

A fourth run characterised it further at force 10: past roughly 25 degrees the
wheel gets harder to turn, and on release it returns only part way, to a
smaller angle rather than to centre. From about 120 degrees it returns further.
That is a spring whose restoring torque grows with displacement, working
against a fixed friction it can only overcome once it is wound up far enough.

So `0x03` is a spring force in hardware percent, exactly as PROTOCOL.md
records it, and `t150ctl` can present it as one. A user interface should not
promise that a low setting recentres the wheel, because below roughly a
quarter turn it will not.

**A18. The wheel's buttons do not reach Wine in firmware mode. Cause not yet
established.** Superseded by A21, which established it: the wheel puts them
on the wire, so the loss is above the USB layer. Kept for the descriptor
decode and for what `-R` was built to answer. Observed: with the wheel at `0xb677`, CrossOver's game
controller panel lists the wheel, but no button on it registers.

The wheel's own descriptor does declare them. Report `0x07` carries four
16-bit axes, then 13 buttons, then a hat, and its total matches the reported
`MaxInputReportSize` of 15 exactly. So either the wheel is not putting the
bits on the wire or something above the USB layer is dropping them, and
nothing that reads only HID node properties can tell those apart.

`probe_intr -R` was added for this. It reads the interrupt IN pipe with the
device captured, so what it prints is what the wheel sends with nothing in
between. A button that produces no line there never left the wheel; one that
does means the loss is in macOS, SDL or winebus, and B8 is where to look
next.

Note this is a firmware mode observation. Boot mode declares a completely
different report, buttons first and no report id, and that is the layout
every earlier session saw.

**A19. `IOHIDDeviceSetReport` moves the wheel. C7 is false for the T150, and
the architecture the project was designed around is the right one.**

Measured, unprivileged, unnumbered report id, 4-byte payload, no capture:

| Command | Payload | Observed |
| --- | --- | --- |
| `probe_setreport -a 0` | `40 03 00 00` | free to turn |
| `probe_setreport` | `40 03 64 00` | **hard to turn** |
| `probe_setreport -a 0` | `40 03 00 00` | **free to turn** |

Free, then held, then free, with all three transitions driven through the HID
layer and no `probe_intr` between them. The wheel had been left free by the
preceding interrupt OUT run, so the stiffening is attributable to the HID
write and to nothing else.

**A second setting confirms it independently.** `probe_setreport -r 270` then
`-r 1080`, again unprivileged, and the observation was that "the command for
blocking the wheel at an angle is good and run perfectly": the wheel's end
stops move. So the HID path carries opcode `0x11` as well as `0x03`, and this
is not a quirk of one opcode.

This is the single most valuable result the project has. It means the daemon
can drive settings with a non-seizing `IOHIDDeviceSetReport` while CrossOver
keeps the wheel, so there is no ownership conflict for settings, `t150ctl`
needs no root, and the interrupt OUT route is a fallback rather than the
plan. The design problem recorded here and in the README is withdrawn.

It also says the six sessions of "the firmware ignores the HID layer" were
an artefact of `-A`. Both pipes work. Neither was ever the problem.

**A20. Force feedback has moved nothing yet, and neither run that tried was
capable of showing it.** An earlier draft of this entry concluded that the
effect layout must therefore be wrong. That conclusion is withdrawn: it does
not follow, because both attempts were confounded, each in a different way.

**The interrupt OUT attempt.** All six packets in one capture, autocenter
cleared, gain set, for a constant force and again for a periodic with type
`0x4020`:

```
40 03 00 00 / 43 60 / 02 1c 00 .. 46 54 / 03 0e 00 20 /
01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00 / 41 00 41 01
```

Every write accepted, no movement. But `probe_intr` hands the wheel back the
moment the last packet goes out, and the release is a
`USBDeviceReEnumerate`. **An uploaded effect cannot survive that**, so a
correct upload and a wrong one produce the same silence. `-H` was added to
hold the device open instead, and no run has yet used it.

> **It does survive.** An effect played on through two capture and release
> cycles (A30). This run was silent because nothing had sent `42 04` (A28).

**The HID attempt.** The same four effect packets through `probe_setreport`,
which A19 later showed reaches the firmware. Also silent, and also
confounded: the last autocenter force sent before it was `40 03 64 00`, and
everything after that was `-A`, which clears nothing. **The effect was
working against a full-strength autocenter throughout.**

So the honest position is that force feedback is untested, not that it fails.
The three things to change, all from comparing against Akellacom's T300RS
driver, which does deliver force feedback on macOS:

- **Hold the session open.** Its `thrustmaster_usb_start()` captures the
  wheel, keeps the interface open, and pumps a `ReadPipeAsync` on the IN pipe
  for the life of the session. `probe_intr -H` now does the same.
- **Open force feedback first.** Before range, before gain, before any
  effect, it sends `60 01 05`: report id `0x60`, command `0x01`
  "openClose", argument `0x05`. That is the T300RS analogue of the T150
  driver's input-open callback, which this project had never sent. A26 has
  the T150's own bytes, `42 04`, from the same driver.
- **Pad and pace.** Every packet it sends is zero-padded to 64 bytes with
  `memset` then `WritePipe(..., 64)`, and it sleeps 50 ms between setup
  packets. This project sends bare 2 to 15-byte packets back to back. The
  T150's OUT endpoint maxes at 32, so 32 is the analogue, and `probe_intr -N`
  has always been able to do it.

**None of the T300RS bytes transfer.** Its command set is different
throughout: everything carries a `0x60` report id prefix and the commands are
`0x01`, `0x02`, `0x08`, `0x6A`, `0x89`, where the T150 uses `0x40`, `0x43`,
`0x02`, `0x03`, `0x41`. What transfers is the shape: open first, pad, pace,
hold.

> Akellacom/thrustmaster_t300rs_gt_macos_driver,
> `Sources/CUSBModeSwitch/CUSBModeSwitch.c` `thrustmaster_usb_start()` and
> `ff_constant_inner()`, and `Sources/ThrustmasterWheel/T300RSProtocol.swift`
> `SetupCommand.openClose` and `openCommand`.

Only after all three, and only if it is still silent, is the layout the
suspect. The answer then is a `usbmon` capture on the Linux machine with
`scarburato/t150_driver` driving the wheel, which shows the real bytes rather
than anyone's reading of the source. A26 has since recovered the open
packet from the source itself, so the capture is no longer needed for that.

**A23. An idle T150 is completely static on the wire, which is the control an
effect test needs.** Measured: `probe_intr -R 15` with nothing touched
returned **61 reports, 1 of them different from the one before**. So the wheel
emits roughly four reports a second at rest and its report never changes.

That makes `-H` decisive when it is run properly. If an effect renders, the
steering bytes move with nobody touching the wheel, against a baseline that is
otherwise flat. Nothing else this project can measure separates "the effect
did nothing" from "the effect was never running".

**A24. Force feedback through the HID path, properly run, moved nothing.**
The first genuinely clean effect test. `probe_setreport` with all six packets
on one open handle, the autocenter cleared first and the gain set:

```
40 03 00 00 / 43 60 / 02 1c 00 .. 46 54 / 03 0e 00 20 /
01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00 / 41 00 41 01
```

Every write accepted, the wheel did not move. None of A20's confounds apply
to this one: the autocenter was at zero, the gain was set, all six packets
went out, and the HID path does not re-enumerate the wheel. The one thing it
does do is close the handle immediately afterwards, and whether an effect
survives an `IOHIDDeviceClose` is unknown.

> **It does** (A30). Nothing had opened the wheel's input here either (A28).

**The interrupt OUT run alongside it is still not readable**, for a reason
that is this project's fault again. `-H` reused the reader's own instructions,
which tell the tester to work every button and pedal, so the wheel was being
handled throughout its fifteen seconds and its five thousand changing reports
say nothing about the effect. Fixed, and the retest is one command.

So the position is: **one clean negative on the HID path, none yet on the
interrupt OUT pipe.** What has still never been tried is the open command.
The T300RS driver sends `60 01 05` before any effect (A20) and the T150 driver
has an equivalent, `42 04`, which A26 recovered from the same source. No run
here has ever sent it. That is now the leading explanation, ahead of the
layout.

**A25. Enabling winebus's hidraw backend makes the wheel vanish from
CrossOver entirely.** Measured: with hidraw and SDL both enabled in
CrossOver's controller settings the wheel is not listed at all; with either
off it is listed. In every combination CrossOver registers no button and no
axis movement.

That is a real datum for B8 rather than a workaround: the hidraw path is the
one that would carry the wheel's own report descriptor into the bottle, and it
drops the device instead of describing it. Whatever is losing the buttons is
in that neighbourhood. (By the source the arbitration drops the IOHID copy
of a wheel on none of winebus's hidraw lists, but then `Enable SDL`=0 alone
would drop the wheel as well (D5), so the SDL-off cell does not fit, and
what else that bottle had set, or whether it was restarted between cells,
is not recorded. With B10's per-device value set, A37 had that path
describe the wheel whole.)

**What the installer does with it.** `install.sh` writes `DisableHidraw`=1
under `HKLM\System\CurrentControlSet\Services\WineBus` in the bottle it
installs into, and the application's setup window carries that as a checkbox,
ticked. `--keep-hidraw`, or unticking it, leaves the value alone rather than
writing a 0 over it, because CrossOver's own settings window is the other
thing that writes there. An update the menu offers hides the box and passes
`--keep-hidraw` for every bottle it covers, so only an install writes the
value.

Three consequences, from the source rather than from this measurement.
`is_hidraw_enabled()` tests `options.disable_hidraw` before the per-device
list and before `EnableHidraw`, so this defeats B10's knob and any
`EnableHidraw` entry; whenever it is set it is the one
setting that decides the route, and A37's thirteen buttons are on the other
side of it. `bus_options_init()` runs when winebus starts, so a bottle
already running keeps the route it started with. And what only the IOHID
copy carried has no other route: with it set, `iohid_driver_init()` never
starts the IOHID bus and the arbitration keeps SDL's copy of every device
SDL sees, so a device SDL cannot see is lost entirely, and a wheelbase
carrying its own PID collection loses the force feedback B12 credits to
that path.

> CrossOver 26.3.0 `dlls/winebus.sys/main.c`, `is_hidraw_enabled()`,
> `load_device_options()`, `bus_options_init()` and `iohid_driver_init()`.

**A26. The packet that opens the wheel's input is recoverable after all, and
this project has never sent it.** A20 and earlier entries said its bytes were
left null in the published source. That was a misreading: the pointer is null
at its declaration and `t150_init()` allocates and fills it.

```
42 04   open the input
42 05   sent twice, immediately before the close
42 00   close the input
```

Two bytes each, built as little-endian `uint16` `0x0442`, `0x0542`, `0x0042`,
so the opcode leads on the wire. Sent with `usb_interrupt_msg()` on `pipe_out`
with length 2, the open before `hid_hw_open()` and the other two after
`hid_hw_close()`.

**Why this is the leading explanation for A24.** The firmware knows whether an
application has the input open; that is established, not inferred, because
`t150_set_enable_autocenter`'s comment says the autocenter "is always active
while no input are open" and this project measured exactly that behaviour for
six sessions. Nothing on macOS opens the input, and no run here has ever sent
`42 04`, so on every effect test so far the wheel had no application attached
as far as it was concerned.

Akellacom's T300RS driver sends its own open, `60 01 05`, before range, gain
or any effect (A20). Same shape, one wheel family over, and it delivers force
feedback.

The test is one command, and it needs `-H` beside it because nothing holds the
input open once the tool exits:

```sh
sudo probe_intr -N 32 -H 15 -x "42 04" -x "40 03 00 00" -x "43 60" \
    -x "02 1c 00 00 00 00 00 00 00 46 54" -x "03 0e 00 20" \
    -x "01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00" -x "41 00 41 01"
```

> **The input stays open** when the tool exits (A30), so this does not need
> `-H`.

> `hid-t150/hid-t150.c` `t150_init()`, and `hid-t150/input.c`
> `t150_input_open()` and `t150_input_close()`.

**A27. The driver repository ships packet captures, including from
Thrustmaster's own Windows driver, and they settle five things.** Readable
with `tshark -r f -Y usb.capdata -T fields -e usb.capdata`. The vendor ones
are `traffic/ffb/windows/*.pcapng`, which are **not in the working tree**: they
were deleted in commit `7c1f80e` and have to be recovered from git history.

**`42 04` is on the wire**, which confirms A26 independently of the source.
Thrustmaster's own constant-force capture opens like this:

```
42 04                                  <- open the input
40 04 00 00                            <- autocenter enable = 0
40 03 0d 00                            <- autocenter force 13
43 80                                  <- gain, full scale
```

Note it clears the enable flag and sets a low force, where this project sends
force then enable. And `43 80` is full gain, which is A28's evidence too.

**The complete vendor upload**, and it is the sequence this project sends
except for one packet:

```
42 04
02 1c 00 e8 03 02 e8 03 01                     <- ff_first, NINE bytes
03 0e 00 3e                                    <- ff_update constant, 4 bytes
01 00 00 40 c4 09 00 00 00 0e 00 1c 00 00 00   <- ff_commit, 15 bytes
   ... slots 1 to 5 the same ...
41 00 41 01                                    <- play slot 0
41 01 41 01
```

So `ff_update` at 4 bytes for a constant, `ff_commit` at 15 and the control
packet `[0x41, slot, 0x41, 0x01]` are all confirmed exactly as documented.

**`ff_first` is nine bytes for a constant or a periodic, and this project has
been sending eleven.** The vendor ends it at `fade_level`. The two extra bytes
this project appends, `46 54`, sit at the head of every effect upload it has
ever tried. Together with the missing `42 04` that is two concrete reasons
force feedback has never worked.

**The trailer belongs to conditions only, and is not one constant pair.**
Spring uploads end `46 54`, damper uploads end `64 64`:

```
05 1c 00 00 00 00 00 00 00 46 54     spring ff_first
05 1c 00 00 00 00 00 00 00 64 64     damper ff_first
```

`0x54` and `0x64` are exactly the spring and damper saturation maxima this
project already records, so the trailer reads as a saturation hint keyed to
the effect type rather than the magic numbers the Linux driver hardcodes. That
driver sends `46 54` for both, which is why PROTOCOL.md called them
"unexplained".

**One earlier reading of this was wrong and is withdrawn.** An earlier version
of this entry cited `traffic/sine0_linux.json` as evidence that no capture
contains `46 54`. That capture is nine bytes because it predates the fields:
it was added on a side branch forked the day before `f2`/`f3` were introduced,
and `git show fa59bba:t150/forcefeedback.h` shows `struct ff_first` ending at
`fade_level`. It says nothing about the vendor. The vendor captures above do,
and they happen to agree for class `0x02`.

**A28. Force feedback works. The missing piece was `42 04`.** Measured on a
T150, and the project's first moving wheel.

Two runs, identical but for one packet:

```
sudo probe_intr -N 32 -H 15 \
    -x "40 03 00 00" -x "43 60" \
    -x "02 1c 00 00 00 00 00 00 00" -x "03 0e 00 20" \
    -x "01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00" -x "41 00 41 01"
                                          -> nothing

sudo probe_intr -N 32 -H 15 \
    -x "42 04" \
    ... the same six packets ...
                                          -> "it turn the wheel to the max
                                             left and next it have the max
                                             force to prevent i turn it"
```

So the wheel does render effects, and it renders them only once something has
opened its input. That is A26's packet, recovered from the driver's own
source after four sessions of assuming its bytes were unrecoverable.

**The tool confirmed it independently.** `-H` reads the interrupt IN pipe
while it holds the wheel, and that run returned 829 reports, 784 of them
different, with this mask:

```
00 ff ff 00 00 00 00 00 00 00 00 00 00 00 00
```

Only bytes 1 and 2 moved, which is the steering axis. No button, no pedal, no
hat. The wheel was turning under its own power with nobody touching it, which
is exactly what `-H` was built to make visible and what an idle T150 never
does (A23: 61 reports, one of them different).

**Periodics work too, and on the HID path.** A later run through
`probe_setreport`, with no capture and no root, played a periodic and the
wheel "turn right left indefinitely". So both transports carry effects, and
the earlier `42 04` was still in force across a release and re-enumeration.
Whether the open survives a replug is untested.

**`0x4020` is a real waveform.** That periodic committed with type `0x4020`,
which PROTOCOL.md lists as a guess: the codes are contiguous around the known
periodics and `0x4020`, `0x4021` and `0x4025` "may be the missing waveforms".
One of them is. It oscillates. Which waveform it is, square or triangle,
needs a run that compares it against `0x4021` by feel, and until then the
downgrade table stays as it is.

> **The square**, by Thrustmaster's own type table, and neither is downgraded
> any more (A40).

**A first reading of this entry called the force wrong, and that was a
mistake.** It said a constant at level `0x20` driving the wheel to full left
lock and holding it there meant the direction or level scaling was broken. It
does not. A DirectInput constant force is a steady torque, and a free wheel
under a steady torque travels to its stop and stays pressed against it. That
is the effect behaving correctly.

Two further reasons the reading was unfounded. The packet was typed by hand
from the procedure, so it never went through `src/lib/encode.c` and said
nothing about this project's arithmetic either way. And a sweep of that
encoder afterwards produces exactly the sine projection and linear scaling it
should: `0`, `±45`, `±64` across the compass at full magnitude, and 64, 32,
16, 0 down the magnitude range, symmetric in sign. `tests/encode_check.c`
`test_constant_level()` now pins all of it.

**What is genuinely untested is everything except a constant and one
periodic.** Springs, dampers, envelopes, ramps and per-effect gain have never
reached hardware, and each is arithmetic derived from a driver rather than
measured. The vendor captures in A27 are the reference to check against, and
their constant sends level `0x3e` against this project's ceiling of `0x40`,
which is the one number that has independent support.

> **Superseded for the damper by A46.** A damper has since been driven on
> hardware across its whole coefficient range and judged as a damper, light
> when the wheel is turned slowly and heavy when it is spun fast, and a
> damper and a constant have been rendered together. The sine, both
> sawtooths, springs, envelopes, ramps and per-effect gain are still untested.

**A29. A28 replicated, two for two, and the force is a force rather than a
lock.** A single session ran the same upload four times, twice without the
open packet and twice with it:

| run | transport | `42 04` | observed |
| --- | --- | --- | --- |
| 1 | HID | no | nothing |
| 2 | interrupt OUT, held | no | nothing; "i've only turn the wheel" |
| 3 | interrupt OUT, held | **yes** | "turn to max left automatically and make force to stay in this position" |
| 4 | interrupt OUT, held | **yes** | "it turn with force to max left" |

That is the cleanest evidence the project has. The `-H` reads back it up: all
three held runs changed only the steering bytes, `00 ff ff 00 ...`, but in run
2 the person was moving the wheel and in runs 3 and 4 it moved itself.

**The force is moderate and a person overpowers it.** "I've turn it to max
right with hands", and on the next run three full turns of it. So level
`0x20`, half the documented ceiling, is a real half-scale torque. This is what
settles the claim withdrawn above: a constant force reaching the stop is the
effect working, and the wheel is not being commanded to a position.

**The stop packet releases it.** `41 00 00 01` gave "unlock the force that
force to stay max anti-clockwise".

**A periodic oscillates and drifts.** `04 0e 00 40 00 00 e8 03` committed as
type `0x4020`, so magnitude 64 of a possible 127, no offset, no phase, a one
second period. The wheel swung through roughly 90 degrees and kept going
indefinitely, but travelled further anticlockwise than clockwise each cycle.

**Do not read that drift as a protocol fault yet, because the wheel's centre
has moved.** The same session reports the end stops at about 170 degrees left
and 190 degrees right from one position, which puts the sensor's idea of
centre roughly ten degrees off. A symmetric torque about a centre that is
itself displaced looks exactly like a drifting one. Re-seat the wheel by
unplugging it from mains and USB, let it calibrate, and repeat before
suspecting the waveform.

**Autocenter returns the wheel in steps.** "Perfect center, but the steering
wheel returns in several stages, gradually, with more stages depending on the
angle." That fits A17's progressive spring: the restoring torque grows with
displacement, so from far out it moves, stalls against friction, and moves
again, more times the further it started.

**CrossOver still sees no button and no axis**, in either its DirectInput or
its XInput view, on a wheel that is at that moment being driven by this
project. A21 and A25 stand.

**A30. The input open outlives everything except the close.** Test 13
settled how long `42 04` lasts: until something sends `42 00`, and nothing
else ends it. Not the exit of the process that sent it, not the device being
captured and released, not another process opening and closing the wheel's
HID node.

The evidence is a chain with no other explanation:

- The question 5 HID sequence, sent before any open had ever been sent, did
  nothing: "i've see no change". A28, as expected.
- Two interrupt sessions then sent `42 04`, held the wheel, released it and
  exited.
- The same upload as a periodic, through `probe_setreport`, from a fresh
  process, with no `42 04` of its own, swung the wheel left and right
  indefinitely. The only open it could have been riding was one a dead
  process had sent, across the other pipe.
- The oscillation survived that tool's own close of the HID node, two further
  capture and release cycles, and the rest of the session, until `t150d` was
  interrupted. Its shutdown sends `42 00`; the rendering stopped there.

Three consequences. Every sequence that opens the input must close it, or it
leaves a wheel rendering whatever was last started, indefinitely, with
nothing visibly attached to it; PROBES.md question 5 now ends with a cleanup
block. The daemon cannot assume a fresh wheel, since it may inherit one whose
input a dead process left open with an effect still playing, so it stops
every slot and closes the input when it takes the wheel. And the earlier
claim that the open "lasts only as long as the session" is withdrawn: it was
an inference, never a measurement, and the measurement says otherwise.

**A31. `t150boot`, `t150ctl` and `t150d` all touched hardware for the first
time, and all worked.** Test 13 again.

- `t150boot` switched the wheel out of boot mode and confirmed it back at
  `0xb677`. Question 2 is now closed by the tool a user would actually run,
  not just by the probe.
- `t150ctl status` identified the wheel correctly, through a non-seizing open
  taken while the wheel was mid-runaway. `range 270`, `range 1080` and
  `autocenter 0` all ran without error, but nobody recorded whether lock to
  lock actually shortened, so question 6b's decisive outcome is still
  unobserved.
- `t150d -v` found the wheel, opened it unprivileged and printed its three
  startup lines. On interrupt, its safe state did something better than any
  staged test: it ended a runaway effect it had never been told about. The
  panic only stops slots in the daemon's own table and this periodic was in
  none of them, so what stopped the rendering was the `42 00` its session end
  sends. A rescue by close, on hardware, of exactly the failure A30
  describes.

The periodic also rendered through the HID pipe, the same `0x4020` upload as
A29's. `0x4021` and `0x4025` remain untried: the session ran the `20 40`
commit twice rather than editing it, so square and triangle are still open.

> **Both answered since.** `range 270` on its own visibly shortened the
> wheel's travel (A34), and by Thrustmaster's own table `0x4020` is the square
> and `0x4021` the triangle (A40).

**A32. Driving the wheel into its stops moves its idea of centre.** After
the runaway periodic had worked against the left stop for a long stretch, the
wheel came to rest "not at position 0... only the more nearby from the max
left": it straightened itself to a centre that was visibly wrong. The T150
has no absolute reference, it calibrates by sweeping its end stops at
power-on, so lost steps accumulate into a shifted zero and every angle after
that is read through the shift. Unplug the wheel from USB, plug it back and
let it sweep before trusting any measurement that involves position. A29's
drift note already suspected this; test 13 watched it happen.

One loose end from the same moment, recorded rather than concluded: the
daemon's panic zeroes the autocenter force before its close, yet the wheel
straightened itself after the close, which reads as the firmware restoring
its own autocenter once the input shuts. Whether `42 00` resets the
commanded force is unmeasured, and nothing yet depends on it.

**A33. The proxy loads in a real bottle and chain-loads CrossOver's
builtin.** Test 14, on CrossOver 26.3.0, in a Steam bottle, with
`regsvr32.exe dinput8.dll` and `+loaddll` tracing. The passing run shows
`dinput8.dll` as `native`, which is the proxy, then the builtin's own
imports loading, `hid.dll`, `setupapi.dll`, `comctl32.dll`, `oleaut32.dll`,
then `dinput8_orig.dll` as `builtin`, then a clean unload and no failure
from regsvr32. The proxy executed, resolved the file beside it, and
forwarded a call into CrossOver's own implementation. M4's chain-load
question is answered; what has still never run is the force feedback path,
because the game launch that followed lost `$CX_ROOT` and never started.

The failure the day before is instructive and is why the loaddll tag
matters more than the file listing: both `dinput8.dll` and
`dinput8_orig.dll` were the proxy, byte for byte, so the chain-load found a
real PE, loaded it as `native`, and `DllRegisterServer` failed downstream.
The tag comes from the file's own bytes, `Wine builtin DLL` at offset 64,
which also means a `head -c 64` can never show it: the check in the README
stopped one byte short of the signature and printed nothing on every file.

Two more firsts from the same session's warm-up. The question 5 HID block
with its own `42 04` drove the constant to the stop through nothing but
`probe_setreport`, so both effect classes now render on both pipes with the
open sent on the same pipe. And the stop plus `42 05 42 05 42 00` cleanup
line freed the wheel as designed. One observation recorded rather than
concluded: after the stop, with the input open, the last 45 degrees or so
before each end stop turned hard, which reads like a firmware soft stop.
Still untried after three sessions: `0x4021` and `0x4025`, because the
waveform run used `20 40` again, and an isolated, felt `range 270`.

**A34. `0x4021` is a waveform and `0x4025` is not, and the game cannot see
the wheel at all.** Test 15.

- **`0x4021` renders and oscillates.** "Wheel turn smooth": no hard flips,
  so by feel it is not a square. Whether it is a triangle or another
  sine-alike needs a back-to-back comparison against `0x4020`, so the
  square and triangle downgrades stay until then.

  > **The triangle**, by Thrustmaster's own type table, and both downgrades
  > are gone (A40).
- **`0x4025` renders nothing, and the evidence is unusually clean.** The
  stop between blocks was skipped, so the `0x4025` upload went into slot 0
  over the still-playing `0x4021` and the motion ceased: a type that
  replaces a running effect and produces no force is a type the firmware
  does not render.
- **WITHDRAWN: "the shipped range change is felt".** This entry claimed
  `range 270` then `range 1080`, "both runs perfectly", closed question
  6b's last outcome. It did not, and the same paragraph six lines above
  had listed an isolated, felt `range 270` as the thing still untried.
  The two commands were sent back to back, so the 270 was overwritten by
  the 1080 before anybody turned the wheel, and "both runs perfectly"
  reads at least as naturally as the commands exiting cleanly. Test 14
  ran the identical pair and drew "nothing to see". Test 31 set 270, 900
  and 1080 in a game and reported no change from any of them.

  **Nobody has ever felt a rotation range on this wheel, through any
  path.** `README.md`'s line, "the range change has run but nobody felt
  it yet", was the accurate one all along. What an isolated felt 270
  would establish is still open, and until it is, nothing should be built
  on the assumption that the range reaches the wheel at all.

  > **Answered since, twice, and the conclusion drawn from this entry was
  > wrong.** An isolated `t150ctl range 270` visibly shortened the wheel's
  > travel and `range 1080` restored it, by hand with no game, which is
  > the test this entry asked for. And a range set to match a game's own
  > rotation setting fixed a mismatch between the driver's hands and the
  > on-screen wheel: "the range is good".
  >
  > The damage was in what got built on it. "Test 31 set 270, 900 and 1080
  > in a game and reported no change" became a documented warning, in bold
  > in both `README.md` and `t150d(8)`, telling people not to use `-r`
  > with a game. That is the opposite of the truth: DirectInput has no
  > property for wheel rotation, so a game cannot set the wheel, so the
  > wheel must be set by hand to whatever the game is configured for or
  > the two disagree. Test 31 measured a range that was not arriving, and
  > a warning was written as though it measured one that arrives and is
  > unwelcome. See A47.
- The regsvr32 chain-load check passed again after re-copying the builtin.

**The blocker moved.** With the daemon on `-n` and on its real backend,
"assetto corsa didn't see the wheel on both": the wheel does not appear
inside the bottle at all, so no DirectInput device exists for the proxy to
wrap and question 8 cannot start. The input-path problem, called separate
and non-blocking in every document since A21, now gates the project's goal.
Note the regression shape: A1-era sessions had steering and pedals working
in games, so the wheel did reach the bottle once on this machine and does
not now. B8 and B9 were researched assuming the wheel arrives without
force feedback; the measured reality is that nothing arrives. Resolved in
test 16: A35.

**A35. The wheel is back in the bottle, and the proxy has run inside a
real game.** Test 16.

- **`SDL_JOYSTICK_HIDAPI=0` restored the wheel.** The tester reports every
  earlier step succeeding, and Assetto Corsa listed the wheel with live
  axes. B11's mechanism, inferred from source, is confirmed by experiment,
  and the variable belongs in the bottle's `cxbottle.conf` permanently.
- **The proxy loaded inside `acs.exe`, on both of the game's launches**,
  `DINPUT8.dll` as native then `dinput8_orig.dll` as builtin, the whole
  chain-load inside the real game this time, with live dinput traffic
  after it. A 32-bit Steam helper got the plain builtin fallback, which is
  the 64-bit-only design behaving as documented. One lesson for log
  readers: the game asks for `DINPUT8.dll` in upper case, so a
  case-sensitive search misses the most important line in the file.
- **No force feedback was possible, and the reason is ordering, not a
  defect.** The daemon had been stopped before the game started, in both
  passes; the one `t150d -v` run began after the game was already up. The
  proxy looks for the endpoint once, when the game creates its DirectInput
  device, and a daemon that appears later is invisible to a game already
  running. The daemon must be running before the game starts, and stay
  running.
- **The proxy was silent throughout, which is its own finding.** A
  Steam-relaunched game's stderr goes nowhere, so every `T150_DEBUG` line
  was lost. `T150_LOG` now appends the same lines to a file from every
  process, and `--debugmsg +debugstr` surfaces the `OutputDebugString`
  copies in a terminal run.
- **Input arrives but rough**: pedals inverted, which is pedals resting at
  max, phantom throttle and clutch, the in-game wheel drifting from the
  real one, steering sometimes ignored. Three suspects, none yet tested:
  Assetto Corsa has never been through its per-axis setup wizard for this
  device; Steam Input may be re-exporting the wheel as its own virtual pad
  on top of it, since Steam runs inside the bottle; and the SDL-synthesised
  descriptor is the low-fidelity route, with the B10 `Hidraw` knob as the
  A/B against the wheel's own descriptor.

**A36. The proxy missed the daemon by one path, and its new log caught the
bug on its first run.** Test 17's `proxy.log`, three times over:

```
t150-dinput8: no endpoint at Z:\Users\crossover\Library\Application
Support\t150ffb\endpoint, staying out of the way
```

The proxy built its default endpoint path from the bottle's `USERNAME`,
and a CrossOver bottle names its Windows user `crossover` whoever owns the
Mac, so every bottle's proxy looked in a home that does not exist while
the daemon published under the real one. The proxy behaved exactly as
designed around a wrong assumption of its own: nothing was wrapped, the
game was left alone, and without `T150_LOG` this would have read as yet
another silent failure. Fixed by checking the guess against the
filesystem and then trying every home under `Z:\Users`; with a 0.1.3 or
older proxy, `T150_ENDPOINT` set explicitly does the same.

**The `Hidraw` A/B came back in favour of the wheel's own descriptor.**
With the B10 knob on, "minus problems as before": the phantom
acceleration is gone except in neutral, and steering stays consistent.
Pedals remain inverted, which is the game's own axis setup, still never
run. One observation recorded with a question mark rather than a
conclusion: under the hidraw route the tester reports "no ffb no
autocenter", a limp wheel, and nothing known sends the input-open on that
path; it may be a leftover open from the session's earlier tools, and the
next session with the daemon connected makes it moot, since the daemon
owns the input state.

The end to end join is now blocked by nothing measured: the wheel is in
the bottle, the proxy runs in the game and logs what it does, the daemon
drives the wheel, and the one wrong path between them is fixed.

**A37. The pedals are labelled backwards in the wheel's own descriptor,
and the hidraw route delivers every button correctly.** Test 19, one
pedal at a time under `probe_intr -R`, hands off the rim:

- accelerator: report bytes 5 and 6, the second pedal field, usage
  **Rz**, DirectInput axis 2
- brake: report bytes 3 and 4, the first pedal field, usage **Y**,
  DirectInput axis 1
- hands off: "nothing ever changed"

`joy.cpl` inside the bottle shows the same, axis 1 brake and axis 2
accelerator, so the mapping survives to DirectInput unchanged. The common
convention games and presets are built for, the G29 family and the
corrected T300RS layout hid-tmff2 ships, is the opposite: **Y gas, Rz
brake**. So a stock game brakes on the accelerator and reads the brake,
resting at 1023, as a throttle held open, which is tests 16 and 17's
"accelerates alone" and "accelerator is brake" in one mislabel. The vendor
driver was taken to relabel the fields on Windows, which G19 finds no sign of
for the brake; in the bottle the proxy now does, swapping the Y and Rz values
in the stock joystick data formats and relabelling buffered events to match.
`T150_PEDALS=raw` turns it off, and a custom data format is left untouched
with a log line saying so.

**The buttons are whole.** On the hidraw route the tester named every
one: both paddles, the PS-layout face buttons, Share and Options, R2, L2,
L3, R3, PS, and the hat "good". A21's loss, open since the first session,
was an SDL-path casualty; the wheel's own descriptor carries all thirteen
into the bottle correctly.

**A38. The join carried live force feedback, and the pedals need the
direction fix too.** Test 20, with the 0.1.5 proxy confirmed in the
bottle.

- **The proxy connected to the daemon and wrapped the wheel in Assetto
  Corsa**, three times across two daemon instances, the last on the live
  daemon's port, and the tester's screen recording shows the game's own
  force feedback meter alive and swinging between roughly 5 and 65
  percent while driving. The game generated effects into a wrapped,
  daemon-connected wheel. Whether the wheel pushed back in the tester's
  hands went unrecorded, which is the one question left.
- **The pedal symptoms decode as the swap working against a stale game
  config.** Assetto Corsa's `controls.ini` still carried the pre-swap
  assignment, throttle on the Rz object and brake on the Y object, so the
  swap re-crossed them: the game's throttle read the physical brake,
  resting at max, "release and it accelerates", and the physical
  accelerator fed the game's brake, "press it and the car stops". The
  recording's pedal bars agree, the brake bar never lighting and the
  throttle bar full at rest.
- **Rest-at-max is a fault of its own.** With bindings refreshed the car
  still drives itself, so the game does not rest-calibrate, and the
  earlier read that direction was not the problem is withdrawn: the
  perception changed with the config underneath it. The proxy now mirrors
  the pedal values inside the game's own axis range, tracked from
  `DIPROP_RANGE`, so a released pedal reads zero. `T150_PEDALS` accepts
  `raw`, `swap` or `invert` for less than both corrections.
- **Two proxy builds were indistinguishable in the log**, which cost this
  test its interpretation until the tester confirmed the version by hand.
  The proxy now logs `git describe` and its pedal settings at wrap time,
  and CI fetches tags so release builds stamp a real version.

After the DLL update, the game's pedals must be reassigned once, since
every stored binding predates the corrected layout.

**A39. The 0.1.6 inversion default was wrong twice over, and is
withdrawn.** Within an hour of release a tester had both pedals showing
pressed at rest, the brake dead and the throttle backwards, a clean
regression from 0.1.5.

- **The mirror used the wrong range.** It mirrored inside ranges shadowed
  from the game's `SetProperty(DIPROP_RANGE)` calls, tracked for
  device-wide and by-offset addressing but not by object id, which is how
  this game addresses its axes. The mirror then reflected real values
  inside a stale default range and produced values outside the axis
  entirely, clamped at the pressed end: both pedals full at rest, exactly
  as reported. Fixed by asking DirectInput for the axis's effective range
  instead of shadowing, `GetProperty(DIPROP_RANGE)` by offset, cached and
  asked again on any range change, which no addressing mode can bypass.
- **The default was built on a misread.** A38 took "it accelerates alone"
  as evidence that games do not handle the rest position; the regression
  shows this game corrects pedal direction itself when the pedals are
  bound fresh, so inverting under it re-breaks what the game fixed. The
  earlier report is better explained by stale bindings than by a missing
  mirror.

So the default is the swap alone, the one correction measured beyond
doubt, and the mirror is opt-in: `T150_PEDALS=full` for a game that does
not handle direction itself, `raw` and `invert` for diagnosis. The A/B
that should have preceded the 0.1.6 default is now the procedure: bind
fresh on the swap default, and only if the car still drives itself with
feet off, switch to `full` and bind fresh again.

**A21. The wheel puts all thirteen buttons on the wire. Whatever loses them
is above the USB layer.** A18 is answered, and against the wheel.

`probe_intr -R` read the interrupt IN pipe with the device captured. The mask
of bits that ever moved lines up with the report descriptor field for field,
which is also the strongest evidence available that the tool is right:

| Bytes | Field | Mask | |
| --- | --- | --- | --- |
| 0 | report id `0x07` | `00` | constant, as declared |
| 1-2 | X, 16-bit | `ff ff` | steering |
| 3-4 | Y, 10-bit | `ff 03` | pedal, to its logical maximum |
| 5-6 | Rz, 10-bit | `ff 03` | pedal |
| 7-8 | slider, 10-bit | `00 00` | no third pedal on a stock T150 |
| 9-10 | padding | `00 00` | constant, as declared |
| 11 | buttons 1-8 | `ff` | all eight |
| 12 | buttons 9-13 | `1c` | plus its three padding bits at zero |
| 13 | padding | `00` | constant, as declared |
| 14 | hat | `0f` | four bits |

Three runs cross-validate it. The first worked every button except the
paddles and the PS button and reported buttons 3 to 12. The second added
exactly those controls and reported buttons 1, 2 and 13 on top, so the paddles
are buttons 1 and 2 and PS is button 13. A third worked everything at once and
returned byte 11 `ff`, byte 12 `1f`: **all thirteen buttons in a single run**,
with byte 12's three padding bits still at zero.

Meanwhile CrossOver's controller panel registers no button at all, in either
its DirectInput or its XInput view. The wheel is therefore fine and this is
an input path problem in macOS HID, SDL or winebus. B8 is where to look, and
it is independent of force feedback.

**And it may be worse than buttons.** The most recent report is "no button or
axis functional in crossover game controllers menu with DInput and XInput",
where earlier ones said the wheel was listed and its axes worked. Nothing
here explains the difference and the wheel had been through several captures
and a mode switch by then, so it needs a clean check before it is treated as
a fact: replug the wheel, switch it with `probe_intr -I`, touch nothing else,
and open the panel.

**A22. Gain has no perceptible effect on its own, which is expected.**
Measured: `43 80` and `43 00` on the interrupt OUT pipe felt the same. Gain
scales force feedback effects, and no effect has ever rendered, so there is
nothing for it to scale. This is not evidence that the opcode is wrong, and
it will only become a real test once something moves the wheel.

Everything below was written when the wheel was believed to be at fault, and
is kept because the reasoning still holds if the wheel turns out not to obey
settings.

**The wheel stays blocked, as of before that initialisation existed.**

Put the whole record together and it does not describe a protocol problem:

- It calibrates, sweeping under its own power, so the belt and gear train
  are not jammed and the motor drives.
- It is blocked in boot mode, in firmware mode, and in the PS4 position where
  nothing from this project reaches it.
- It is blocked on a stock Linux machine as well as on macOS.
- Writes through the HID layer and writes on the interrupt OUT pipe, the one
  the Linux driver uses, both leave it blocked.

A wheel that drives itself through a full sweep and then cannot be turned by
hand is not being held by anything a host has said to it, because in the PS4
position no host has said anything at all. **Nothing further can be learned
about the protocol from this wheel in this state**, and no result obtained
from it should be treated as evidence about E1 in either direction.

**The one test never yet run separates the two remaining explanations.**
Pull the mains lead and leave USB connected: the motor rail comes from mains
and the logic rail from USB, so with mains out the motor cannot hold
anything. If the wheel becomes turnable, the hold is being produced
electrically and the hardware is sound. If it stays immovable with no motor
power, the cause is mechanical and nothing in software will ever address it.

After that, the reference test is the wheel on a Windows machine with
Thrustmaster's own driver, or on Linux with `scarburato/t150_driver`
installed. Those are the only setups known to drive this model, and if the
wheel stays blocked under one of them the answer is the wheel.

Nothing in the project should be changed until that is known. The transport
facts stand on their own either way, because none of them depend on the
motor: the descriptors read, the endpoint 0 path works unprivileged,
`setReport` is accepted, no node is protected and CrossOver does not seize.

> Thrustmaster T150 help centre, sections 1.1, 2.1 and 2.2, plus the PS4
> position observation.

> Measured. Boot mode publishes an unnumbered 8-byte vendor output report
> (usage `0x2621`) and a matching feature report, not the id `0x0A` 14-byte
> report C5 decodes from a firmware 3.5 capture. That descriptor describes
> firmware mode, which this wheel has not yet been switched into.

**A42. The daemon's own startup scrub left the wheel stiff, and A17 said so
in advance.** Reported alongside A41: with `t150d` on its real backend, as
distinct from `-n`, "the wheel is hard to turn and without return to
centre."

That is A17's description of the wheel's built-in autocenter, word for
word: a spring "felt as a stiffening around a point rather than as a pull
back to centre", where "releasing the wheel does not return it to zero".
And the daemon was arming it. The acquire scrub added for A30 stops every
slot and then closes the wheel's input, which is right for ending an
inherited effect, but A15 established that the firmware runs its autocenter
whenever no application has the input open. Closing the input therefore
switches the spring back on at whatever force the wheel still had stored,
which on this tester's wheel was not zero.

The symptom only appears on the real backend because `-n` sends nothing,
which is what named the cause: no other difference between the two modes
touches the wheel.

Fixed by releasing the autocenter force in the same scrub, so that acquire
and the session's safe state mean the same thing by the same definition:
effects stopped, autocenter zero, wheel limp. The enable flag is not sent
with it because A15 measured it a no-op; only the force decides the
strength.

> **It has been sent since 0.1.40.** The daemon has held the wheel's input open
> since 0.1.37, and with it open the flag should be what decides whether the
> spring survives (A15). How strong it is remains up to the force.

Worth noting what this cost. The scrub was added to fix a real problem, a
wheel inherited mid-runaway, and it introduced a smaller one by adopting
half of the safe state rather than all of it. The session's panic had the
complete definition already, and the two paths should have shared it.

**A41. Correcting the pedals by default was wrong, and the tester's own
history says so.** Reported after 0.1.7: the car still accelerates by
itself and the brake does nothing, and "it was working better yesterday
morning."

Yesterday morning is test 17, and what it ran was the hidraw route with a
proxy from before the swap existed. Its verdict then was the best this
project has had: "minus problems as before... no acceleration without i
press buttons except in N position." Test 20's capture of Assetto Corsa's
`controls.ini` explains why. It reads `THROTTLE AXLE=2` and `BRAKES
AXLE=1`, which against the raw wheel is Rz for the accelerator and Y for
the brake, exactly what A37 measured. **The game was already correct**,
because it binds pedals by asking the player to press them, and a
detection binding resolves the labels and the direction together without
knowing or caring what the descriptor claims.

So each correction this project added underneath re-crossed a correct
binding. 0.1.5's swap moved the brake onto the axis the game reads as
throttle, and a released brake rests at maximum, which is the car
accelerating by itself. 0.1.6's mirror compounded it. 0.1.7 removed the
mirror and kept the swap, which is why the symptom survived.

The lesson is the same one A39 recorded, one layer up, and it is now taken
properly: **the proxy forwards input untouched by default.** It is a force
feedback proxy, its own file header says everything else is forwarded
straight through, and twice it has broken a working setup by not meaning
it. `T150_PEDALS` keeps swap, invert and full for a game that assumes the
common convention and offers no way to rebind, which is a real case and a
different one.

A37 stands as a measurement: the descriptor really does label the pedals
against the convention. What was wrong was concluding that this project
should be the one to fix it, unasked, for every game.

**Unrelated, and worth recording so it is not chased twice.** The same
report mentions a warning about 100 percent CPU. That is Assetto Corsa's
own "CPU OCCUPANCY > 99%" banner and it is visible in every frame of the
video recorded during test 20, before any of these changes, so it is the
game under CrossOver on Rosetta rather than anything this project does.

**This dismissal is too broad, and test 32 showed how.** Asked whether
the banner appears with a gamepad instead of the wheel, in the same game
on the same machine, the tester's answer was that it does not: "the 99%+
CPU usage issue doesn't happen when I play with a controller, so it must
be caused by the wheel, the daemon, or a related process". It also
appears in Assetto Corsa Competizione. So the banner is the game's, and
the game is under Rosetta, but something in the wheel path is what tips
it over, and this entry has twice been quoted as though it closed the
question. It closes only test 20's instance of it.

What has never been measured is which process the time goes to while the
wheel is in use. Test 30's `top` put `AssettoCorsa.exe` at 85.5 percent
and `t150d` at 3.3, which rules out the daemon and rules in nothing else;
its `sample` capture was of the wrong process on the wrong run and cannot
be read. The second clause below is separately stale: `T150_DEBUG` and
`T150_LOG` now write a line per `GetCapabilities` and a line per refused
op, which in test 30 was 84146 lines into the game's own address space.

The proxy's per-poll work is a two-value swap, and its log file is written
at connect and wrap only, six lines in a whole session.

**A40. Thrustmaster's own Windows driver, decompiled, confirms the encoders
and corrects four things.** The T150's Windows package, `2026_TTRS_1.exe`,
is an InstallShield v31 installer whose payload splits into a header
cabinet and two data volumes; `unshield` extracts 252 files from it. The
force feedback stack for `USB\VID_044f&PID_b677` is `tmPID64.DLL`, a COM
in-proc server implementing `IDirectInputEffectDriver`, over `tmHidUsb.sys`.

**The find that made the rest possible is a report descriptor.**
`tmHidUsb.sys` carries an 891-byte HID **Physical Interface Device**
descriptor at file offset `0x81670`, opening `05 0f 09 21 a1 02 85 0b`.
The wheel exposes no PID collection itself, which is this project's founding
measurement; Thrustmaster keeps one driver-side and it names every field
this project reverse engineered. Its report lengths are 15, 9, 4, 8, 11 and
4, exactly our `T150_FF_COMMIT_LEN`, `FIRST_LEN`, `UPDATE_LEN_CONSTANT`,
`_PERIODIC`, `_CONDITION` and `CONTROL_LEN`, and its report ids 0x0b to 0x0f
map to our wire classes 0x01 to 0x05 by the driver's own `sub dl,0xa`.

**Confirmed, first-hand rather than transcribed.** The four divisors this
header cites from the Linux driver appear as literal constants in the
vendor's DLL, `mov edx,0x147`, `mov edx,0x30c`, `mov edx,0x28f` and
`0x1ff`. The descriptor independently declares the coefficient as -100 to
100, the centre as -500 to 500, the deadband as 0 to 1000, the phase as 0
to 255, the damper saturation as 0 to 100 and the gain as 0 to 0x80 against
10000. Every packet length and class byte matches. So do the condition
bytes: `05 1c 00 00 00 00 00 00 00 46 54` for a spring and `64 64` for a
damper come out of our encoder byte for byte, and `tests/encode_check.c`
now pins them to the vendor's captures.

**Corrected, four of them.**

- **Start delay is a whole 16-bit millisecond field**, not the high byte of
  one. This project read the Linux driver as making the unit 256 ms, so
  every delay under 25.6 seconds was sent as zero. The descriptor declares
  16 bits and `multiple_saw_down.pcapng` carries a 100 ms delay as
  `01 05 24 40 88 13 00 00 00 9a 00 a8 00 64 00`.
- **Envelope levels run to 127**, not 255. `09 5b 25 7f 75 08` for attack
  level and `09 5d 25 7f 75 08` for fade level, logical maximum 127 against
  a physical maximum of 10000. Our 0xff was a guess and this header said so.
- **Square is `0x4020` and triangle is `0x4021`, both native.** The
  descriptor's effect type array is constant, square, triangle, sine,
  sawtooth up, sawtooth down, spring, damper, and the driver indexes a
  nine-byte table with that position for the low byte: `00 00 20 21 22 23 24
  40 41`. Six of the eight were already ours, under an ordering that is not
  numeric and could not have been guessed. Both downgrades are removed. This
  also settles A34's puzzle: `0x4025` renders nothing because the table has
  no entry for it.
- **The slot keys are sixteen bits.** They are parameter block offsets, 28
  bytes per slot, declared report size 16 and stored by the driver as words.
  Ours returned `uint8_t`, which is invisible through slot 8, the highest
  any capture reaches, and wraps from slot 9: 0x11a became 0x1a, a slot 0
  key, so two live effects would have addressed the same block.

**Explained rather than changed.** The constant level stopping at 64 while a
periodic reaches 127 is not a field limit: both are one signed byte. The
vendor halves constant force on this model before it reaches the wire, and
`constant0.pcapng` steps 0x40, 0x20, 0x10 for 100, 50 and 25 percent. Our
64 reproduces the vendor's bytes and stays.

**Also corrected in the model, not the bytes.** The 11-byte condition
packet's last two bytes are not a trailer keyed to the effect type: they are
the positive and negative saturation of the parameter block the packet
addresses, and a condition is two such packets rather than an envelope plus
a trailer. `damper0.pcapng` shows the pair varying across slots, which no
fixed trailer could do. The emitted values are unchanged.

**Left alone deliberately.** The vendor converts a DirectInput ramp into a
sawtooth periodic and folds per-effect gain into magnitudes; this project
slices a ramp into constants and keeps gain separate because the wheel has
one device gain. Both are defensible and neither is a defect. Spring
saturation is the one genuine unknown left: the descriptor declares 0 to
100 for both conditions, while the vendor's spring captures never exceed
0x54 and its damper captures reach 0x64, so our asymmetric maxima
reproduce observed traffic and may still be a driver-side ratio rather than
a firmware limit.

> **Wrong about the gain.** This project folds a per-effect gain into the
> magnitudes too, in `scale_effect()`, and did when this was written. Only the
> device gain has a packet of its own.

> `2026_TTRS_1.exe`, InstallShield v31, extracted with `unshield` built from
> source. `FFB_Drivers_Win10/amd64/tmPID64.DLL` and `tmHidUsb.sys`, the
> latter's descriptor at file `0x81670` and effect type table at `0x81548`.
> Captures as in A40's vectors. The exercise ran 93 agents and refuted 52 of
> 86 candidate findings; what survived was re-verified by hand before any
> code changed.

**A43. The chain delivered a force to the wheel, with no game involved.**
Test 27, on hardware, with the 0.1.12 probe. The daemon running, the proxy
connected to it on port 54127, wrapped the wheel and claimed
`DIDC_FORCEFEEDBACK`; `CreateEffect` and `Start` both returned `DI_OK` for a
constant force and for a damper, and the person holding the wheel answered
yes to both questions: it pulled to one side, and it was heavier to turn.
The daemon's own log agrees from the far end, `wheel 044f:b677 open`,
`backend macOS HID`, a client connected, and the safe state reached when it
went away.

That is the end to end path this project exists for, and every layer of it
is now measured rather than argued: encoders to daemon to wheel, and game
to proxy to daemon. What remains for a game is the game's own configuration.

**The control map, confirmed by a person rather than by the tool.** The same
test walked all twenty one controls with the answers actually given, one
skip for the clutch this wheel does not have:

- wheel: **X**, axle 0, rest 32767
- accelerator: **Z**, axle 2, offset 8, rest 65535 and falls when pressed
- brake: **Y**, axle 1, offset 4, rest 65535 and falls when pressed
- Rx, axle 3: nothing moves it, the third pedal a T150RS does not ship
- thirteen buttons at `rgbButtons[0]` through `[12]`, in the order the walk
  names them, paddles first
- hat: up 0, right 9000, down 18000, left 27000

Those readings are the raw wheel: the walk ran with no daemon, so the proxy
stayed out of the way, which the log says in as many words. That is also the
first hardware confirmation that it does stay out of the way.

**A37 named the accelerator by its descriptor usage, `Rz`, and by its
DirectInput axle, 2. Only the second survives contact with the bottle**:
Wine puts that axis at `DIJOFS_Z`, offset 8. A44 is what that cost.

**A44. `T150_PEDALS` never touched the accelerator.** The transform read and
wrote offsets 4 and 20, `lY` and `lRz`, from the first swap commit onward.
Offset 4 is the brake and is right. Offset 20 is an axis this wheel does not
publish: A43's dump has X, Y, Z and Rx and nothing else, and the accelerator
is Z at offset 8. So `swap` exchanged the real brake with an empty field,
and `invert` mirrored the brake correctly, left the accelerator exactly as
the wheel reports it, and flipped the absent `lRz` through its default range
from 0 to 65535, publishing a phantom axis pinned at maximum.

The mistake is one word wide. A37 recorded both the descriptor usage, `Rz`,
and the DirectInput axle, 2, and the code took the usage. Wine does not
place a HID usage at the state offset of the same name: it assigns the axes
in enumeration order, so this wheel's second pedal is `DIJOFS_Z`. The axle
number in A37 was correct all along, and matches the `THROTTLE AXLE=2` that
test 20 read out of Assetto Corsa's own configuration.

**This unsettles A41's mechanism, though not its conclusion.** A41 explains
the 0.1.5 symptom, a car that accelerates by itself and a brake that does
nothing, as the swap moving the brake onto the axis the game reads as
throttle. It cannot have done that: the swap never touched the throttle
axis. The dead brake is explained, it was reading an empty field, but the
self-accelerating car is not, and the phantom full-throttle `lRz` is the
obvious new suspect. Nobody should re-enable a correction on the strength of
A41's mechanism until that is measured. A41's conclusion is untouched and
was always the right one for a different reason: the proxy should not
transform input it was not asked to transform.

Fixed by aiming the pair at offsets 4 and 8, and by refusing to transform
at all when an axis it expects reports no range, which is exactly what an
absent axis does. The default remains off. A G923 and a G29 have their brake
elsewhere, which is G17.

**A45. The pedals are inverted and nothing is crossed, and A44's fix is
what made `invert` mean anything.** Test 28, on hardware with 0.1.13.

The walk was run twice, once bare and once with `T150_PEDALS=invert`, and
the pair of logs is the measurement A44 predicted:

| | accelerator, Z at offset 8 | brake, Y at offset 4 |
| --- | --- | --- |
| bare | rest 65535, falls when pressed | rest 65535, falls when pressed |
| `invert` | rest 0, rises when pressed | rest 0, rises when pressed |

On every build before 0.1.13 the accelerator column could not have
differed between those two rows, because the transform reached offsets 4
and 20 and the accelerator is at 8. So `invert` corrected the brake, left
the accelerator alone, and produced a half-corrected pedal set: one pedal
right, one wrong, which is worse to drive than either extreme and worse to
diagnose than both.

**The symptom, in the words of the person driving it:** press the
accelerator and it decelerates, press the brake and it stops braking. That
is exactly what an axis resting at its maximum does to a game. A released
accelerator reads as floored, so the car drives itself; pressing it drops
the value, which reads as lifting off. It is the same fault A41 recorded as
"the car still accelerates by itself and the brake does nothing", described
from the other end.

**Nothing is crossed.** Pressing one pedal at a time moved one axis at a
time, brake on the lower axle and accelerator on the higher, which is the
order a PlayStation pad uses for L2 before R2. The wheel is a PlayStation
device and its own convention numbers the sticks 0 to 3 and the two
triggers 4 and 5; this wheel publishes four axes, so its pedals land in
the two slots a game reads as right-hand stick axes rather than in the
trigger slots. That is worth knowing before anyone reads a game's binding
file, and it is not a defect in what the wheel reports.

**What this does to A41.** A41 concluded the proxy should not correct
pedals unasked, and that conclusion stands on its own reasoning: a game
that binds by detection resolves label and direction together and does not
need help. What A41 could not have known is that the correction it was
judging never worked. Both A39's inversion default and A41's swap were
measured through a transform that reached one pedal out of two, so no
conclusion drawn from how they felt describes what a working correction
does. The question of whether `invert` belongs on by default is open again,
and this time it can be answered by trying it.

**A46. The wheel's own damper is unstable at maximum coefficient, and that
is the vibration this project spent four releases blaming on itself.** The
hand tests that followed test 40, on hardware, with `probe_setreport` and
raw packets.

**No game, no daemon, no proxy.** That is the whole value of this run. Every
previous report of the vibration arrived with a game running and this
project's own code in the path, so every explanation reached for was a
software one. One raw packet sent by hand reproduces it.

**What was sent.** A damper in slot 0 at maximum, `05 0e 00 64 64 00 00 00
00 64 64`, after `42 04` and `43 80`, committed and played. Then a constant
in slot 1 alongside it.

**Three things the wheel does correctly, none of which had been measured
before:**

- **The damper works, and works as a damper.** "A little hard but good"
  turned slowly, "harder" spun fast. Resistance that rises with speed and
  not with displacement is what a damper is, and this is the first time one
  has been judged against that standard on this wheel.
- **The constant works.** "It turn left slowly."
- **The wheel renders a constant and a condition at the same time.** With
  both playing, "the wheel is still hard if i spin fast". Nothing in this
  project had ever tested simultaneous effects; A43's damper and every other
  success used one effect alone. A game runs both, so this mattered and was
  assumed rather than known.

**The vibration, and its shape.** With the damper alone at maximum, the
wheel buzzes when left standing at:

```
0     135     270     405     degrees
0     1x135   2x135   3x135
```

The tester found 0, 135 and 405 unprompted and confirmed 270 when asked. The
spacing is an eighth of the wheel's nominal 1080 degree travel. That reading
assumes the wheel was at its default range during the test, which was not
verified, and the same tester reports separately that the range a game asks
for does not reach the wheel, so the assumption is worth checking before
anything is built on the eighth.

**Zero is not special.** Every release from 0.1.23 to 0.1.26 reasoned about
"a force that changes sign across zero with nothing to hold it", because the
first report said the wheel vibrates at centre with the car stopped. Centre
was simply the first of four evenly spaced positions anybody happened to
notice, and three explanations were built on top of it: a missing deadband,
a delayed restoring force, and the wheel's own autocentre spring near A17's
120 degree threshold. All three are dead.

**The coefficient is the trigger, and the threshold is low.** Same effect,
same positions, changing only the coefficient byte:

| coefficient | byte | result |
| --- | --- | --- |
| 100, the maximum | `64` | buzzes |
| 99 | `63` | buzzes |
| 90 | `5a` | buzzes, **more slowly** |
| 80 | `50` | quiet |
| 64, 32, 16 | `40` `20` `10` | quiet |

**The buzz slows as the gain falls**, which is what a gain dependent limit
cycle does and what a fixed mechanical resonance does not. So this is the
wheel's damper loop fighting itself, and the periodicity is most likely
something in the position or velocity signal it derives its force from.

**This is not an encoding error, and that was checked before it was
believed.** `scale_signed` rounds, so DirectInput 9998 becomes 100 where
truncation would give 99, and an off-by-one there would have been the happy
answer. It is not one: the vendor's own divisor from A40, `0x147` on a 32767
scale, takes 9998 to 32760 and then to 100 as well. Thrustmaster's driver
sends 100 for the same request. The wheel dislikes a value that is correctly
encoded.

**The user cannot avoid it.** Assetto Corsa asks for 9998 of 10000 and its
force feedback settings page has no damping control of any kind: gain,
filter, minimum force, kerb, road, slip and ABS, and nothing else
(screenshot, test 40's session). So the 100 percent damper is not a slider
anybody chose and not one anybody can move.

**How a fix here must be done.**

- **The cap must be 80 or below.** 99 was tried first precisely because a
  one percent trim would have cost nothing, and it buzzes. Anything between
  81 and 89 is unmeasured; 90 is known bad.
- **It is a workaround, not a correction.** It gives a game less than it
  asked for, which is what A41 warns against. What distinguishes it from
  A41's case is that the value is unreachable from the game's own settings,
  so no user can work around it and no user chose it. Say so wherever it is
  documented rather than presenting the wheel as doing what was asked.
- **Do not ship it without knowing what it costs.** The tester confirmed 80
  is quiet. Whether 80 still feels damped when the wheel is spun fast is
  open, and a cap that trades a buzz for slack force feedback is not
  obviously the better complaint. That question is asked and unanswered.
- **The eighth-of-a-turn spacing is unexplained and worth keeping.** If a
  future fix has to be something other than a cap, the periodicity is the
  only handle anybody has on the mechanism.

**Shipped as 0.1.27, and what it actually did.** The cap costs nothing
anybody can feel, which is what the third point above was waiting on: hand
comparison of maximum against 80, "about the same, maybe a little less
hard", and in a real session afterwards "other than that, it's good".

**It does not remove the buzz, it damps it.** In a game, with the daemon
driving, which is the first time any of this was tested that way: "I always
have a little shock when i'm on the position 0, etc, but it's not a big
deal", and asked whether that was the same buzzing or a new single bump, "a
little buzz but shorter and weaker like a bump with one knock".

So the limit cycle is still there at 80 and merely decays fast enough to
read as a knock. That is consistent with a gain dependent oscillation rather
than a threshold: the cap moved the wheel down its own instability curve
instead of off it. **Anyone tempted to cap lower should know it buys
diminishing returns and costs damping linearly**, and that the tester's
verdict at 80 was already "not a big deal".

**A47. The rotation range must be set to match the game, and this project
documented the exact opposite in bold.** Reported after the hand tests of
A46, on hardware.

**The symptom, unprompted:** "if I change the in-game range for the wheel,
this doesn't apply to my physical wheel. And when I turn, I see that there
is a difference between the turn I made and the turn I see on the game car's
wheel."

**Both halves of that are expected and only one of them is a problem.**
DirectInput has no property for wheel rotation. On Windows the number lives
in the vendor's control panel and a game merely assumes the wheel is already
at whatever its own setting says, so a game's rotation setting reaching
nothing is correct behaviour rather than a fault. What follows from it is the
fault: a game configured for 900 degrees against a wheel at its own 1080
turns further than the car does, and the on-screen wheel lags the driver's
hands by exactly that ratio.

**The fix is that the two numbers must be the same**, and either one can be
moved to the other. The measured values: Assetto Corsa defaults to 900, the
T150's own range is 1080, and nothing in this project had set a range in any
of the tester's sessions, every one of which logs "no rotation range given".
So the two disagreed by 900 against 1080 the entire time.

**He fixed it from the game's side, not the wheel's.** He set Assetto Corsa
to 1080 to match the wheel, and reported "the range is good. It's similar to
the normal T150 in Assetto Corsa on windows with the official drivers" —
which is the vendor's own setup as a reference, and the closest thing to a
control this project has. Assetto Corsa Competizione then "detected that's
1080".

**So the simplest advice is the game side.** The T150 is 1080 and games
default to less, so setting the game to 1080 costs one setting and needs no
daemon option at all. `-r` is for the other direction, for somebody who wants
a shorter range and needs the wheel moved to it.

> **Not confirmed: `-r` under a game.** This entry first said the fix was to
> set the wheel to the game's number with `-r` or `t150ctl range`, and cited
> "the range is good" for it. He never did that. He changed the game. The
> reasoning that the numbers must agree is sound and independent of which
> side moves, but moving the wheel under a running game has still never been
> measured, and that distinction is exactly what A34 got wrong one entry
> above. Citing a tester for a test he did not run is the same fault in a
> different direction.

**What this project had written instead.** A34's "test 31 set 270, 900 and
1080 in a game and reported no change from any of them" became a documented
warning against ever using `-r` with a game, in bold, in `README.md` and in
`t150d(8)`, reasoned as "a game sends the maximum range and scales its own
steering for it". A game sends no range at all, which A34 itself records six
lines earlier.

**The lesson is about which measurement a conclusion rests on.** Test 31 ran
before any range had been confirmed reaching the wheel, so it measured a
range that was not arriving. The warning was written as though it had
measured one that arrives and is unwelcome, and it then forbade the only
available fix for a real symptom for four releases. A null result from a path
that is broken says nothing about that path working.

**Still open:** whether `-r` does the same job from the wheel's side under a
running game. Everything above was measured with the wheel left at its own
1080 throughout.

> **Answered by A49 for 1080, and narrowed.** Setting 1080 explicitly changed
> nothing, because the wheel already powers up at its maximum. What remains
> untested is a range *shorter* than the wheel's own under a running game.

**A50. A replug recovers unattended, and takes a few seconds because the
wheel does.** Reported on hardware: "you need to wait a few seconds for
everything to work again".

That is the whole of the remaining cost and it is worth writing down, because
"it did not work" and "it had not finished yet" look identical to somebody
holding a wheel.

Four steps, each gated on the daemon's half-second scan: notice the wheel has
gone, find it at the boot id, send the switch, pick it up when it returns.
Three of those are bounded by `RESCAN_MS` and total about 1.5 seconds. The
remainder is the wheel: a switched T150 leaves the bus, enumerates again under
`0xb677` and runs its own calibration sweep before it answers anything.

**Do not shorten `RESCAN_MS` to chase this.** It would shave a fraction off
the software half and spend CPU polling IOKit through the hardware half, which
is the larger one and cannot be hurried. The same reasoning as the emitter's
4 ms floor: the bound that matters is the device's, not the loop's.

**A48. Dakar Desert Rally does not use DirectInput, and the daemon's own log
is the cheapest way to find that out.** Measured on hardware, closing a
question that had been open and guessed at since 0.1.19.

**The measurement.** `t150d -v -w` running and visible, Dakar launched, driven.
The daemon prints two lines whenever a client connects:

```
t150d: client connected from port 55437
t150d: port 55437 said hello, the wheel is its own now
```

Neither appeared. **The wheel steers the car**, so the game has the wheel
through CrossOver's ordinary input path and only force feedback is missing.

**Everything that could have confounded it was ruled out first, and each cost
a mail:**

- **Same bottle as a game that works.** The proxy is installed in the bottle
  named `Steam`, and Assetto Corsa is in that same bottle and drives the wheel
  through it. So the proxy is present and functional in the very prefix Dakar
  runs in.
- **Heroic uses CrossOver's own Wine**, not its own. Its `launch.log` says
  `"name": "CrossOver - 26.3", "type": "crossover"` and
  `[cli] INFO: Using CrossOver Bottle "Steam"`. So the builtin behind the
  proxy matches, and `cxbottle.conf` is read, which is why the wheel is in the
  bottle at all.
- **The environment reached the game.** `WINEDEBUG=+loaddll` appears in the
  launch command line in that log.

**So the game never loads `system32`'s `dinput8.dll`.** It asks for its wheel
some other way, SDL or XInput, and neither carries DirectInput force feedback
to a device this proxy can wrap. **No work in this project reaches this game.**

> **Not XInput, by B15.** CrossOver offers it none of these wheels.

**Two method notes, both of which cost time here.**

- **The daemon's connection log is the test, not `T150_LOG`.** It needs no
  environment variable, no file path and nothing from a launcher, so it cannot
  be spoiled by any of them. Three mails were spent chasing a proxy log
  through Heroic's settings before this was reached.
- **A `T150_LOG` path must be the `Z:` form.** The proxy opens it with plain
  `fopen`, which Wine resolves as a Windows path, so `/Users/...` becomes
  `C:\Users\...` *inside the bottle* and writes a log nobody looks at. An
  absent log at a unix path is not evidence of anything.

**A49. The rotation range is enforced by a force, not by a stop, so no
measurement of it reads the nominal number.** Measured on hardware after A47.

**Setting the range explicitly changed nothing.** With `t150ctl range 1080`,
"the max is always to one turn plus this". So the wheel powers up at its
maximum and `-r 1080` under a game buys nothing at all. Every session in this
project's history logged `no rotation range given`, and every one of them was
therefore already at the wheel's widest.

**And the limit is not a limit.** In the tester's words: *"the wheel can turn
more but i must turn with more force to turn it more."* The firmware pushes
back at the end of the range rather than stopping the shaft, so how far the
wheel turns depends on how hard it is pushed.

**Which explains a discrepancy this project met twice and dismissed once.** A
game's calibration asks a person to turn to the stops; they stop when it gets
hard, which is short of where the force would eventually win. Assetto Corsa
measured 1030 against a nominal 1080, about four and a half percent, and the
same shortfall appears "in any games".

**It is not an encoding error, and that was checked before this was written.**
`t150_range_arg` is linear against all three of the vendor's own tokens:
`270 -> 0x3fff`, `360 -> 0x5555`, `900 -> 0xd555`, each exactly its fraction
of 1080, and 1080 sends `0xffff`, the maximum by definition.

**How to act on this.** Tell the game the number it measured, not the number
the wheel claims. A game that calibrates does this by itself and needs no
help. **Do not add a correction that scales the range to make the numbers
agree**: the shortfall is not a constant, it depends on how hard the wheel was
pushed during calibration, so any fixed correction is wrong for the next
person. This is the same trap as A41's pedals, where a correction aimed at
something the game had already resolved made it worse.

**A51. The wheel returned to the boot identity during a session, which
nothing had recorded it doing.** Reported on hardware 2026-08-16: force
feedback stopped after some time, the application had to be started more than
once before it worked again, and the wheel's name had changed to "Thrustmaster
FFB Wheel".

That name is the observation. It is the product string of `044f:b65d`, the
boot identity every T-series wheel shares (see the enumeration table at the
top of this section), so the wheel was no longer at `0xb677` when force
feedback stopped. Everything else in the report follows from that without
needing another cause: the device the daemon holds had gone, so its writes had
nowhere to land; the daemon re-sends the switch on its own scan and the
application on its timer, but the wheel takes seconds to come back (A50), so a
restart that lands inside those seconds looks like a failure and the next one
works.

**The game does not recover with it.** A game binds to the device it
enumerated, and a wheel that leaves the bus and returns is a new one, so
force feedback cannot come back to a game that was already running however
well the daemon recovers. Restarting the application is not enough; the game
has to go too. That is the same fault the README warns about for a wheel
plugged in after a game starts, arriving in the middle of a session instead.

**Why it fell back is not known, and that is the open question.** Sleep, wake
and a replug are the three causes on record and any of them would explain it.
What has to be ruled out before anything is built on this is whether the
daemon provokes it: 0.2.2 let the emitter run at a game's own rate rather than
at its four millisecond floor, the rate this wheel sustains has never been
measured, and every hardware session before that one was paced slower. **Until
that is settled, nothing here should be treated as a hardware quirk rather than
as something this software may be doing.**

**The fallback was reported again on 0.2.5, so 0.2.6 puts the floor back as the
default and the early pass behind `-E`.** That is not a fix and it is not a
diagnosis, and it should not be written up as either: the comparison that would
settle it is one person running the same game on both settings for long enough
to be sure, and it has not been run. It is a choice about which way round to
carry an unresolved suspicion. The early pass costs at most four milliseconds
on a force the wheel could take at once, nobody has ever reported feeling it,
and it is the only change to how this daemon drives the wheel in about thirty
releases; the fault it is suspected of takes the wheel out of a session
entirely. A change nobody can feel is not worth defending against a fault
everybody can, so it went back to off. If the fallback happens on 0.2.6 as
well, that rules the emitter out and the question is open again with the
default already where it should be.

**A52. A game's road force was uploaded all session and never played, and the
log could not say why.** Reported on hardware 2026-08-28: the wheel "stopped
working in the middle of a game". The daemon log covers one complete session
from launch, about two and a half minutes, and it holds 147 parameter lines
for a constant on slot 2 with magnitudes to plus and minus 10000, and not one
"slot 2 constant started".

In the daemon that produced this log the started line was printed above the
write, on the transition, and `sl->playing` was set one line below it, so the
absence is real rather than a gap in the logging. Both of those moved after
this report; the reasoning below is about the daemon that wrote the log.

An effect that is uploaded and never played renders nothing: play is a separate
control packet, and the vendor's own `spring0` capture commits nine effects
into nine slots and sends exactly one play packet, which would be absurd if
committing were enough. So no road force reached the wheel at any point, and
the report's "stopped" is not the moment anything changed on slot 2.

**What the wheel actually rendered is not known, and an earlier draft of this
entry got that wrong.** It said the wheel rendered the damper on slot 1 for the
whole session. That does not follow, and it contradicts the paragraph above it:
in the daemon that wrote this log the `started` line was printed above the
write that carries the play packet, so those seven lines record intent and not
delivery. A play the writer's queue refused printed exactly the same line and
nothing else, and this log ends mid-session, so the queue's own tally never
ran. Absence of the line is evidence, presence of it is not, and the entry used
the same lines to both standards. Nothing in a daemon log can say what the
wheel did, because the daemon never reads anything back from it.

**The damper's duty cycle was small in any case.** Its transitions bound it to
between fourteen and twenty-three seconds of the sixty-five in which the game
asked for any force, in one eleven second block and four blips under three
seconds each. A damper resists velocity and not displacement, so it produces no
torque at all on a wheel being held still.

**The watchdog fired once, about seventy-two seconds in, and it is not the
cause.** It cleared every slot with the connection still up, which silently
un-played the damper; the game started that again twenty-two seconds later,
which is why the log has two "damper started" lines with nothing between them.
Slot 2 had no start to lose.

**The tester was asked what it felt like and answered "no force feedback at all
on the wheel, it was free", 2026-08-29.** That is what this reading predicts
rather than evidence against it: the daemon releases the wheel's own centring
spring on every acquire (hid_darwin.c, "a wheel this daemon holds should be
limp rather than fighting whoever turns it"), so with no road force the wheel
has nothing centring it and nothing pushing it. It does not distinguish a wheel
that rendered a damper in bursts from one that rendered nothing at all, and a
prediction made here that he would report a heavy or damped wheel was made
without reading that first log line.

**Why no start arrived cannot be answered from a daemon log, and that is the
finding.** Three explanations survive and they are byte for byte identical from
this side:

1. the game never called Start at all;
2. it asked with a bare start and was refused because the daemon did not hold
   the slot, which `do_start` answered in silence;
3. it asked and the proxy never put a start on the wire, because
   `eff_SetParameters` answered `DIERR_NOTDOWNLOADED` the moment the upload
   failed and never looked at `DIEP_START`.

`do_start` printed nothing on either refusal, `do_reset` printed nothing at
all, and a dropped packet sets `io_err` in silence, so none of them could be
told from the others. `do_setting` printed on no path either, which matters
more than it looks: a game that sets `DIPROP_FFGAIN` to zero silences every
force the wheel renders and leaves a log character for character identical to a
healthy one. A22 records that a gain of zero has never been tested against an
effect that was actually rendering, so that it silences everything is expected
rather than measured. The third was a real defect and is fixed, which removes
it from any future report but not from this one, since the proxy in that bottle
is not identified by anything on the wire.

The daemon lines that close the second went in after this report. What still
separates the first from the third is the proxy's own log, which needs
`T150_LOG` in the bottle's environment with a `Z:` path (see A48) and which
nothing shipped can turn on.

**A53. The wheel latches the last force it was given, and in the Assetto Corsa
Competizione report the force feedback does not come back. proto.h predicted the
latch.** Reported on hardware 2026-08-30, after being asked what the failure felt
like: playing Assetto Corsa Competizione for a long time, "at one point the wheel
applies a lot of force to one side and then suddenly there is no FFB, even when I
restart the Crossover Wheel app and the daemon". Separately, in an online session
of the first Assetto Corsa through Content Manager, after qualifying and at the
start of the race "the wheel turned to the maximum left or right (I don't know
which) and forced to stay in that position", and only disconnecting and
reconnecting to the server fixed it. The second recovered inside the process; only
the first says the force feedback stays gone.

**Whether A52's log is the aftermath of this cannot be decided from the port
numbers, and an earlier draft of this entry said it could.** The daemon binds
`sin_port = 0`, so both ports come from one ephemeral sequence and the client's is
always the higher. That draft read the gap of one in A52's log, 63343 against
63344, as a proxy that was already running and waiting. The repo refutes it. A gap
of one does appear where the client was already up, at
`tmp/mail13/test37-t150.txt:174-176`, 55170 against 55171, where the daemon was
restarted under a running game. But it also appears on a freshly launched client,
at `tmp/t28/test28-t150.txt:726-728`, 56434 against 56435, against gaps of 8 to 75
for his other launches. The gap counts ephemeral ports allocated in between, not
time, and nothing constrains that to be large. It discriminates nothing.

**The alternative that reading has to beat is A52's own third explanation**, a
proxy that answered `DIERR_NOTDOWNLOADED` and never looked at `DIEP_START`. That
defect was real, is fixed, and produces the same log in a session that started
fresh. Two facts bound it. Slot 2 is never started anywhere in that log, including
before the safe state at its line 83, so the log's silence on slot 2 is not caused
by anything the log shows happening. And its safe state says `no frame within the
watchdog`, the pre-v0.3.3 wording, so the daemon that wrote it was v0.3.2 or
older: the daemon's version is legible from a log even though the proxy's is not.

**The latch.** The daemon is edge driven: `flush_slot` writes only when the
freshly encoded bytes differ from what the slot last put on the wire.
`slot_expired` returns 0 outright for a duration of `T150_DURATION_INFINITE` or of
0, and the tick's end of duration stop is gated on it, so a slot uploaded either
way is never stopped there. A road force is taken to be uploaded that way, and
that is the one unmeasured link in the chain: the daemon logs no duration and
nothing here records what either game sends. A game that stops feeding its force
feedback loop while its process stays alive therefore leaves the wheel rendering
the last level it was given, with no timeout anywhere. At full scale that is a
wheel driven to the end of its range and held there against whoever is holding it,
which is the shape he describes; A49 records that the end of the range is itself a
force rather than a stop.

The watchdog does not end it, because the proxy's keepalive thread runs on a timer
of its own and every frame it sends stamps `last_frame_ms`. **This is written down
in advance**, above `T150_WATCHDOG_MS` in `include/t150/proto.h`: "A game whose
logic thread deadlocks therefore keeps the watchdog fed for as long as the process
is scheduled, and whatever force it had commanded stays on the wheel", closing
with "pulling the plug on a hung game is what a person still has to do". The
comment calls it a trade rather than an oversight and names the regression on the
other side of it, a game holding one steady force and calling nothing otherwise.
What he reports has the shape that comment predicted, which is the new fact. That
either game's logic thread actually deadlocked is not established: he never
reports the game freezing, and in the Content Manager case reconnecting to the
server fixed it, which is a game that was still running.

**The silence that follows.** Either the stall exceeds `T150_WATCHDOG_MS` and the
safe state stops every slot and memsets the ones whose stop the wheel took,
keeping `stop_owed` on the rest, which needs the keepalive to have stopped as well
since it otherwise feeds the watchdog for the life of the process; or the game
sends an Unacquire or `DISFFC_RESET`, which the proxy turns into `T150_OP_RESET`,
or a `DISFFC_STOPALL`, or a `DISFFC_PAUSE` or `DISFFC_SETACTUATORSOFF`, which it
turns into `T150_OP_STOP_ALL`. The first branch is not hypothetical on his
hardware: A52's log has a safe state at its line 83, mid session with the
connection still up, so his keepalive has already gone quiet for half a second at
least once.

**Why it does not come back.** Nothing tells the proxy that any of that happened:
the daemon only ever answers a frame, and the one opcode that could carry it,
`T150_OP_STATE` with its "wheel present, firmware mode, slot map" at proto.h:79,
is declared and implemented in no `.c` file in the tree. The game keeps calling
SetParameters, the proxy keeps uploading, `do_upload` re-creates the slot with
`was_playing` read from a slot the safe state had already memset, and the
emitter's re-play of a moved level is gated on `sl->playing`. So parameters flow
for the rest of the session and no play packet is ever sent for that effect again:
147 rate limited parameter lines for slot 2 and not one start on it, while slot
1's damper is started seven times in the same log.

**Which branch he hits is an inference, not a measurement, and it is testable.**
The path that would repair this without the game asking again is the proxy's
reconnect replay, gated on `e->playing`; the game calling Start itself repairs it
too, which is what slot 1's damper does seven times in A52's own log. A watchdog
fire leaves the flag set, so a daemon restart would have repaired it. A reset or a
stop-all clears it in `t150_effect_all_stopped`, so nothing can. A pause clears it
in `t150_effect_all_paused` instead and `t150_effect_all_continued` puts it back,
so a pause whose continue never arrives is a third branch and the same test
separates it. He reports that restarting the application and the daemon does not
help, which points away from the watchdog. **But A51 already explains that same
observation with no part of this**: a wheel that went back to the boot identity is
a new device to a game that has bound one, and A51 says in terms that restarting
the application is not enough and the game has to go too.

**What v0.3.3 does and does not do for this.** It makes a start the proxy tried
and failed to deliver self healing. It does nothing here, because the proxy never
learns the effect was un-played and therefore never believes a start is owed. A
daemon log covering a whole failure would settle the branch outright. That a safe
state fired at all has been in the log since v0.3.0 and is in A52's own; v0.3.3
added how long the client was quiet, which slots the safe state took, and the
refusal line for a start on a slot holding nothing; v0.3.4 adds the line for a
game setting its own device gain. All three are new relative to the log he has
already sent. **Not known**: which proxy was in his bottle during either incident,
since nothing on the wire names it and the proxy updates separately from the
application.

**The watchdog branch is now closed, on the daemon's side alone.** The reasoning
above says the proxy cannot learn that the slots were released, and that is still
true: `T150_OP_STATE` is still implemented nowhere. So the repair was put where
the knowledge already is. The watchdog's stop no longer erases what the game had
asked for: a slot it takes keeps that intent in `restart_owed`, and the next frame
from the same client, a bare keepalive included, restores it and asks for the
replay the tick already owns. A client that never comes back gets nothing, and an
effect whose own window passed while it was quiet is not put back either. This
needs no protocol change and no version gate, so it repairs a bottle whose proxy
was copied in months ago, which the other shape would not have. Measured against
`session.c`: before it, five frames after a safe state produced five parameter
writes and no play packet; after it, each carries one. `daemon_check` holds the
four rules as tests.

**What it does not settle.** Whether either incident was the watchdog branch at
all is still the inference this entry opens with, and the Content Manager case
recovered inside the process, which the watchdog branch would not have needed. A
daemon log covering a whole failure is still the measurement that would decide it.

**The online case is now measured, and it is the game.** Reported 2026-12-29 on a
T150: an online session of the first Assetto Corsa, the wheel full to the right
and held there, a replug no help, quitting the game the cure. This time there is
the daemon's log and the game's own, and they were laid over each other by the
replug and by the end of the game, which are in both. The force was 0 while the
car stood in the pits. It went to exactly -10000 within a second of the game's own
line for the change to the Qualify session and never moved again: not through the
change to Race, two spawns, the replug, nor the 348 seconds to the end.

**It is not the latch described above.** The daemon says what a game asks for only
when an upload arrives, and it went on saying it once a second to the end, so the
game was still sending the same number. Nothing on the way cuts a number to
-10000: the proxy copies the magnitude and the daemon only scales it. The wheel's
input was fine, by the game's log. Why the game does this is not known. A sum that
has gone wrong and is then limited would look like it, and that is a guess.

**What was done about it.** `T150_FULL_FORCE_MS`: a constant at full strength that
nothing changes for 15 seconds is sent at no strength until the game asks for
another. In the same log, five and a half hours of driving sampled once a second,
no other full force lasted longer than 6 seconds. It covers the latch as well, but
only at full scale: a game that hangs at any lesser force still leaves it on the
wheel. **Not measured**: the let go itself on a wheel, any other game, and what
length Assetto Corsa gives the effect, which is why one of a stated length is not
excepted.

---

## B. How CrossOver handles HID and force feedback

Verified against CrossOver 26.3.0's own published sources, not only upstream
Wine.

**B1. The macOS HID backend is a raw pass-through.** `bus_iohid.c` implements
`raw_device_vtbl`, not `hid_device_vtbl`. It copies the device's real report
descriptor out of `kIOHIDReportDescriptorKey` and hands it to the bottle
unchanged. But see B8: for this wheel that backend's device is normally
discarded before the bottle ever sees it.

> `dlls/winebus.sys/bus_iohid.c`, `iohid_device_vtbl` and
> `iohid_device_get_report_descriptor()`.

**B2. It does support output reports, straight to IOKit.**
`iohid_device_set_output_report()` is a direct call to
`IOHIDDeviceSetReport(impl->device, kIOHIDReportTypeOutput,
packet->reportId, packet->reportBuffer, packet->reportBufferLen)`.

> Same file. Feature reports both ways are implemented the same way.

**B3. It implements no force feedback of its own.** None of
`haptics_start`, `haptics_stop`, `physical_device_control`,
`physical_device_set_gain`, `physical_effect_control` or
`physical_effect_update` appear, and it never calls
`hid_device_add_physical()`. The Linux evdev backend does exactly the
opposite: `lnxev_device_vtbl` is a `hid_device_vtbl` and synthesises a PID
descriptor from evdev capabilities. This is true of the file and irrelevant
to the outcome, because of B8 and B9.

> `bus_iohid.c` versus `bus_udev.c:1093` and `bus_udev.c:624`.

**B4. DirectInput derives force feedback capability purely from a PID
descriptor.** `guidFFDriver` is set only when
`HidP_GetSpecificButtonCaps(HidP_Output, HID_USAGE_PAGE_PID, 0,
PID_USAGE_DC_DEVICE_RESET, ...)` returns a hit, and `DIDC_FORCEFEEDBACK` only
when a PID Device Control Report collection was found. A wheel whose
descriptor has no PID collection gets no force feedback, and there is no
other path.

> `dlls/dinput/joystick_hid.c`, `hid_joystick_device_try_open()` and
> `hid_joystick_create()`.

**B5. `dinput8.dll` is a self-contained PE with no unix library.** It is a
full build of the `dinput` sources (`PARENTSRC = ../dinput`) importing only
PE modules. This is what makes the proxy approach mechanically possible: a
renamed copy can be loaded as an ordinary PE.

> `dlls/dinput8/Makefile.in`.

**B6. Seizing breaks everything else.** `setReport` carries an
`fClientSeized` check: the moment any other process seizes the device, every
`setReport` from a non-seizing client returns `kIOReturnExclusiveAccess`. Not
seizing yourself is not sufficient protection, and seizing yourself would
take input away from CrossOver. The same check, and the console user one in
B7, also gate reading an element's value, which is how SDL's IOKit backend
reads the wheel, so a seize or a failed console check would cost the bottle
its input as well as the daemon its writes.

This entry used to say macOS 26 added the check. It did not: the check is in
every IOHIDFamily from 1892.40.8, which shipped with macOS 13.0, and absent
from 1787.140.2 and older, so only sources from before macOS 13 read the
other way. Apple's release manifests put 2222.0.24 to 2222.80.22 in macOS
26.0 to 26.3 and 2238.100.59 and 2238.120.5 in 26.4 and 26.5, and nothing on
the open, seize, `setReport` or privilege path changes across them. No
macOS 27 source has been published.

> IOHIDFamily rel/IOHIDFamily-2238,
> `IOHIDFamily/IOHIDLibUserClient.cpp:1994-1996`; `open()` sets
> `fClientSeized = ret == kIOReturnExclusiveAccess`.
> `updateElementValues()`, 2238.100.59 lines 1652-1655, the same gates.
> The history from IOHIDFamily-1446.140.2 to 2238.120.5, and the version
> mapping from apple-oss-distributions/distribution-macOS release manifests
> for macOS 13.0 to 26.5.

**B7. setReport requires the console user.** Its `fValid` gate is
`clientHasPrivilege(fClient, kIOClientPrivilegeConsoleUser)`. Fast user
switching, the login window, or an SSH-only session therefore turn every
write into `kIOReturnNotPermitted`.

> Same file, `resourceNotificationGated()`. Practical consequence: the write
> path cannot be tested from a headless or SSH session, and macOS CI cannot
> cover it.

**B8. By default the wheel does not reach the bottle through `bus_iohid.c`.**
winebus creates one device per backend and then arbitrates between them.
`bus_iohid.c` marks everything it creates `is_hidraw = TRUE`, and on
`BUS_EVENT_TYPE_DEVICE_CREATED` the main loop removes any device whose
`is_hidraw` flag disagrees with `is_hidraw_enabled()`. For a Generic Desktop
joystick or gamepad that function returns a `prefer_hidraw` default of FALSE
unless the VID:PID is on a hardcoded list or in the `EnableHidraw` registry
value, and `DisableHidraw` (A25) and a per-device `Hidraw` value (B10) are
read before that default. The T150's `044f:b677` is on neither list: the
Thrustmaster entries are the T-Rudder `b679`, the TWCS Throttle `b687` and the
T.16000M `b10a`. `Enable SDL` defaults to 1. So the IOHID instance is
discarded and the SDL one is what the bottle sees.

> `dlls/winebus.sys/main.c`, `bus_options_init()`, `is_hidraw_enabled()` and
> the `BUS_EVENT_TYPE_DEVICE_CREATED` case; `bus_iohid.c`, the
> `.is_hidraw = TRUE` initialiser. Checked against Wine master.

**B9. So the absent PID collection is SDL's doing, not the descriptor's.**
`bus_sdl.c` is a `hid_device_vtbl` and does synthesise a PID collection, but
only inside `if (impl->effect_support & EFFECT_SUPPORT_PHYSICAL)`, and
`descriptor_add_haptic()` sets `effect_support` to 0 whenever
`SDL_JoystickIsHaptic()` is false or `SDL_HapticOpenFromJoystick()` fails.
SDL's macOS haptic backend is `ForceFeedback.framework`, which by D1 only
sees devices whose driver published an `IOCFPlugInTypes` plug-in, so a wheel
with no macOS driver is never haptic there.

Worth noticing what this means: winebus already passes `force = TRUE` for a
device whose usage is `HID_USAGE_SIMULATION_AUTOMOBILE_SIMULATION_DEVICE`,
which declares every `PID_USAGE_ET_*` effect type rather than only the ones
SDL reports. The descriptor machinery is present and willing. It is the
capability query underneath it that returns nothing.

> `dlls/winebus.sys/bus_sdl.c`, `descriptor_add_haptic()` and its wheel
> caller; SDL `src/haptic/darwin/SDL_syshaptic.c`, the `FFIsForceFeedback()`
> gate.

B4 still decides the outcome and the design is unaffected, because the proxy
sits above DirectInput and never reads a descriptor. One practical
consequence though: unless `DisableHidraw` is set (A25) or the wheel's
per-device `Hidraw` value (B10) is 0, putting `044f:b677` in `EnableHidraw`
routes the wheel back through `bus_iohid.c`, and the bottle then sees the
wheel's own descriptor instead of SDL's synthesised one. That is an input
fidelity knob, not a force feedback fix. Since A34, that knob has become the
leading candidate fix for the whole input problem: see B10.

**B10. CrossOver 26.3.0's own winebus, read from CodeWeavers' published
source, and why a missing wheel means the SDL chain.** A34 measured the
wheel absent from the bottle entirely, which B8 and B9, researched against
upstream Wine, did not predict. CodeWeavers publishes CrossOver's modified
Wine tree, and 26.3.0's `dlls/winebus.sys/` says the following.

- **CrossOver runs four buses, not three, but on a current Mac at most two
  carry a pad.** SDL, udev, iohid, and a CodeWeavers-only `bus_xbox360.c`
  (2019, Aric Stewart), an IOKit USB backend for wired Xbox 360 pads. udev
  is not compiled into the Mac build, and the Xbox bus turns itself off on
  macOS 15 and later, where CodeWeavers leave those pads to
  GameController.framework; the tester's macOS 27 trace shows its loop
  exiting as soon as it starts. DualShock and DualSense ride the iohid bus
  through a hidraw allowlist while hidraw is on (A25). **So a dead SDL
  chain blanks the generic HID joystick, which is what a T150 is, every
  Xbox pad except, before macOS 15, a wired Xbox 360 one, and with hidraw
  off DualShock and DualSense too.** This bullet first said Xbox pads never
  depend on the SDL bus, which held only for wired Xbox 360 pads, and only
  before macOS 15.
- **The arbitration matches upstream.** `is_hidraw_enabled()` has the same
  Thrustmaster allowlist as upstream, `b679`, `b687`, `b10a`, not `b677`, so
  with nothing else set the wheel's iohid copy is discarded and the SDL copy
  is the only one the bottle can receive. No CrossOver-specific filter drops
  it: `sdl_add_device()` treats wheels as plain joysticks, and deliberately
  so, with an explicit `joystick_type != SDL_JOYSTICK_TYPE_WHEEL` guard
  keeping wheels out of the game-controller mapping.
- **So the fault is in the SDL chain**: winebus's `dlopen` of CrossOver's
  own `lib64/libSDL2-2.0.0.dylib`, `SDL_Init`, or SDL's macOS HID
  enumeration inside the bottle's processes, which carry CrossOver.app's
  TCC identity rather than Terminal's, where every working tool in this
  project runs. B11 names the leading suspect inside that chain, read out
  of the exact SDL version CrossOver ships.

Two experiments decide it, both cheap:

1. **Make winebus talk.** Quit CrossOver fully, then start the bottle from
   a terminal with `--debugmsg +hid` and the wheel plugged in, and run
   `control.exe joy.cpl` for DirectInput's view. The trace prints the SDL
   bus starting or failing to load libSDL2, and either
   `creating non-hidraw device 044f:b677` or nothing at all. One log names
   the broken link. **The channel is `hid`.** Every winebus source file
   that logs uses it, except the Xbox bus, which logs on `plugplay`, and no
   file in the tree declares a `winebus` channel. This step first named
   `+winebus`, and test 16's instructions used it in two steps. Those runs
   could print winebus's errors and fixmes, which Wine leaves on for every
   channel not named, but none of the trace and warn lines this step reads,
   so there is no winebus trace from macOS 26. The first is the tester's of
   2026-10-04, on macOS 27.
2. **Reroute around SDL.** `HKLM\System\CurrentControlSet\Services\WineBus\
   Devices\044f/b677` with DWORD `Hidraw` = 1, read at bottle boot, sends
   the wheel through `bus_iohid.c` instead, which passes the wheel's own
   descriptor into the bottle, buttons and all (B1, B8). If the wheel then
   appears, the input problem is solved better than SDL ever solved it,
   force feedback unaffected since the proxy sits above DirectInput. If it
   does not appear through IOHID either, the fault is process-level, TCC
   or the device, not SDL. `DisableHidraw`, which the installer writes by
   default (A25), overrides this value and keeps that bus from starting,
   so the knob needs it unset.

> `sources/wine/dlls/winebus.sys/` in
> `crossover-sources-26.3.0.tar.gz` from media.codeweavers.com:
> `main.c` `bus_options_init()`, `load_device_options()`,
> `is_hidraw_enabled()`, the `IRP_MN_START_DEVICE` case starting all four
> buses; `bus_sdl.c` `sdl_bus_init()`, `sdl_add_device()`;
> `bus_xbox360.c` `sequoia_or_later()`, `xbox_bus_init()`,
> `xbox_device_start()`; `bus_udev.c` `udev_bus_init()`,
> which the Mac build replaces with a stub. The shipped Mac package carries
> `lib64/libSDL2-2.0.0.dylib` and the winebus allowlists verbatim.
> Channels: `WINE_DEFAULT_DEBUG_CHANNEL(hid)` in `main.c`, `hid.c` and the
> SDL, udev and iohid buses, `plugplay` in `bus_xbox360.c`, none in
> `unixlib.c`, which logs nothing, and no `winebus` channel declared
> anywhere in the tarball's `sources/wine/`. `dlls/ntdll/unix/debug.c`
> `parse_options()` stores any channel name without checking it, and
> `default_flags` leaves `err` and `fixme` on for channels not named.

**B11. The suspect, verified in the shipped bits and then by experiment:
SDL 2.30.12's HIDAPI layer claims Thrustmaster devices and the IOKit
backend then skips them.** Test 16 confirmed it on hardware:
`SDL_JOYSTICK_HIDAPI=0` put the wheel back in the bottle (A35). CrossOver 26.3.0's `libSDL2-2.0.0.dylib` identifies itself as
`SDL-release-2.30.12`, extracted from CodeWeavers' own Mac package and read
directly. In that exact release, every link of the following chain is in
the source:

- `SDL_HIDAPI_DEFAULT` is `SDL_TRUE` on macOS, and winebus sets no hint
  against it, so SDL's HIDAPI joystick drivers are active inside the
  bottle.
- `HIDAPI_SupportsPlaystationDetection()` in 2.30.12 has
  `case USB_VENDOR_THRUSTMASTER: return SDL_TRUE;`. The exclusion for
  Thrustmaster, with its comment "Most of these are wheels", exists only in
  SDL releases after 2.30.12. CrossOver ships the last version that still
  probes them.
- The PS3 third-party HIDAPI driver therefore claims a T150 at enumeration,
  "might be supported by this driver, enumerate and find out", and probes
  it with a Sony third-party feature report query, against a wheel whose
  firmware mode descriptor declares no feature report at all.
- Meanwhile the IOKit joystick backend's device-arrival callback finds
  `HIDAPI_IsDevicePresent()` true, comments "The HIDAPI driver is taking
  care of this device", and returns without adding it. When HIDAPI's probe
  then rejects the wheel, no new arrival event replays, so the wheel ends
  on no SDL path at all, which is what winebus sees and what A34 measured.

The static links are all read from source; the dynamic ordering, HIDAPI's
claim landing before IOKit's callback, is the one inferred step, and the
env-var test below settles it on hardware.

**The sibling wheel confirms it from the outside.** Akellacom's T300RS
driver, the same project C7 cites, instructs launching CrossOver with
`SDL_JOYSTICK_HIDAPI=0`, "forces SDL to use IOKit so the wheel appears in
DirectInput", and its troubleshooting entry for a missing or wrong wheel is
that variable being forgotten. An independent project hit this exact
mechanism on the T300RS and shipped the workaround.

Their CrossOver mode, read from `main.swift` rather than the README, sends
exactly three packets before idling: the T300RS force feedback open
`60 01 05`, the range and the gain, left on the wheel through the same
persistence A30 measured on the T150. The baseline spring and damper and
the telemetry-driven effects run only in their native capture mode, which
needs SIP and AMFI disabled for the virtual device, the path D-section
rejected. What force feedback their CrossOver users get from games is the
subject of B12, which corrects an overstatement this entry briefly made.

So the experiment order for the bottle, cheapest and most likely first:

1. `SDL_JOYSTICK_HIDAPI=0` in the bottle's environment. Proven on the
   sibling wheel. It costs HIDAPI-based Bluetooth pad rumble in that
   bottle, which is why winebus set the PS4 and PS5 rumble hints; the
   narrower `SDL_JOYSTICK_HIDAPI_PS3=0` would spare those and is the
   refinement to try once the broad form is proven.
2. The `Hidraw` knob from B10, which bypasses SDL entirely and carries the
   wheel's own descriptor, buttons included, so it may fix A21 too. It
   needs `DisableHidraw` unset (A25).
3. The `+hid` trace from B10, if neither works, to see what the bus
   actually said.

> The dylib: `lib64/libSDL2-2.0.0.dylib` in `crossover-26.3.0.zip`, string
> `SDL-release-2.30.12-0-g8236e01a9`. SDL 2.30.12:
> `src/joystick/hidapi/SDL_hidapijoystick.c`
> `HIDAPI_SupportsPlaystationDetection()`,
> `src/joystick/hidapi/SDL_hidapi_ps3.c`
> `HIDAPI_DriverPS3ThirdParty_IsSupportedDevice()`,
> `src/joystick/darwin/SDL_iokitjoystick.c` the `HIDAPI_IsDevicePresent`
> skip, `src/joystick/hidapi/SDL_hidapijoystick_c.h` `SDL_HIDAPI_DEFAULT`.
> Akellacom/thrustmaster_t300rs_gt_macos_driver README, the CrossOver
> section and its troubleshooting entry; its `Sources/ThrustmasterWheel/
> main.swift` for what the CrossOver mode actually sends.

**B13. The proxy's DirectInput surface, audited against Wine's own, and the
uncomfortable finding that the failure has never been observed.** With the
chain proven end to end and still no force felt, the proxy's answers to
DirectInput were audited surface by surface against Wine's implementation,
which is what would be answering if the proxy were not there.

**The first finding was that nothing can see the failure.** The proxy logged
at two points in the whole DLL, neither on a force feedback path, and the
daemon logs an effect only when it downgrades one, which a spring never is.
So four different worlds were indistinguishable: the game never calls
`CreateEffect`; it calls it with a degenerate payload; it calls it correctly
and the wheel is written; or the write fails. Every candidate fix was a bet
on which. The instrumentation went in first for that reason, and it changes
no behaviour.

**The leading candidate, and why it is only a candidate.** `GetCapabilities`
claims `DIDC_FORCEFEEDBACK` while `EnumObjects` is forwarded untouched, so
not one axis carries `DIDFT_FFACTUATOR`. Wine sets that flag only for axes
named in a PID Set Effect report, and the T150 has no PID collection at all.
The consequence is exact for SDL: `naxes` stays 0, a condition effect gets
`cbTypeSpecificParams` 0, the proxy's own size gate discards it, and a
spring uploads with every coefficient zero. `CreateEffect` returns `DI_OK`,
`Start` returns `DI_OK`, the wheel does nothing, which is the symptom. It is
also why the Windows.Gaming.Input RacingWheel tab is empty: Wine's WGI wants
exactly one actuator axis.

But Assetto Corsa does not use SDL's haptic backend, and a plain DirectInput
game is unaffected by this: the proxy's own effect path never reads `cAxes`.
So the most concrete failure story available may not be the one happening.

**A real bug found on the way.** `EnumEffects` tested `type != DIEFT_ALL`
before reducing `type`, so a caller passing `DIEFT_ALL` with any flag bit
set matched nothing and got an empty enumeration returned as `DI_OK`. SDL
treats no supported effects as fatal. No known caller passes that
combination, so it is a latent hole rather than the blocker, and it is one
line.

**Two memory-safety defects, unrelated to force feedback.**
`GetCapabilities` wrote three fields at offsets 24, 28 and 40 into a struct
a caller may legally declare as 24 bytes, and `GetParameters` wrote
`dwStartDelay` past the end of a `DIEFFECT_DX5` while the inbound path
guarded the identical field with a comment naming the hazard. Both fixed.

**What the audit deliberately did not change.** Marking an actuator axis
touches `EnumObjects`, which is how SDL and every action-mapping game
discovers axes, and this project has already broken working pedal input
twice by improving it unasked. It waits for evidence. So do
`DI8DEVTYPE_DRIVING`, `DIPROP_FFLOAD` and `guidFFDriver`, none of which has
a demonstrated victim.

**The actuator now has one, and it is worse than a silent spring.** Read
against the SDL the bottle actually ships, `release-2.30.12`, the zero axis
count does three things rather than one. `SDL_SYS_ToDIEFFECT` sets
`dest->cAxes = haptic->naxes`, which is 0 because `DI_DeviceObjectCallback`
counts an axis only `if ((dev->dwType & DIDFT_AXIS) && (dev->dwFlags &
DIDOI_FFACTUATOR))`. Then:

- a condition effect gets `cbTypeSpecificParams` of `sizeof(DICONDITION) *
  0`, and uploads with every coefficient zero, which is the silent spring
  already described
- `SDL_SYS_SetDirection` returns early on `naxes == 0` leaving
  `rglDirection` NULL, so `direction_of` in `effect.c` falls back to 9000
  and every constant, ramp and periodic effect plays the same way round
  regardless of what the game asked for. This one is felt, which makes it
  harder to spot than the silence
- `condition = SDL_malloc(sizeof(DICONDITION) * dest->cAxes)` is
  `SDL_malloc(0)`, and `SDL_malloc` raises a zero size to 1 rather than
  returning NULL, so the `if (!condition)` guard passes and the next line
  memsets 24 bytes into a one-byte allocation. A 23-byte heap overflow in
  the game's own process, on a path this proxy is the only reason to reach

The third is the argument that ends the wait. A device that claims force
feedback and marks no actuator is a shape no PID wheel produces, so callers
are within their rights not to defend against it. Fixed by marking X, the
wheel axis and the only one this project can move, in both `EnumObjects` and
`GetObjectInfo`, and by answering a caller that enumerates actuators
specifically, which the device below would answer with nothing.

**And the direction fix this section warned about, which the marking made
necessary.** `direction_of` treated every one-axis effect as degenerate and
returned due east. That is true of the cartesian form, whose array holds a
single component with the side in its sign, and false of polar and
spherical, which carry an absolute angle that means the same thing on one
axis as on three. It was invisible while nothing was marked, because SDL
then sent no direction at all and every effect was due east for the earlier
reason. Marking an axis makes SDL send one axis and a real polar angle, so
the shortcut would have swallowed it and the symptom would have survived the
fix that was supposed to end it. A plain DirectInput game passing polar with
`cAxes` 1 was losing its direction the whole time.

> SDL `release-2.30.12`, `src/haptic/windows/SDL_dinputhaptic.c`
> `DI_DeviceObjectCallback`, `SDL_SYS_SetDirection`, `SDL_SYS_ToDIEFFECT`,
> and `src/stdlib/SDL_malloc.c` `SDL_malloc`. The overflow is present in
> SDL 3 as well, where the allocation became `SDL_calloc(dest->cAxes,
> sizeof(DICONDITION))` and the unconditional memset went away, so only the
> first two consequences remain there.

Three things the audit caught that a careless fix would have got wrong.
Rewriting `dwDevType` in the enumeration thunk is dead code, because Wine
returns before invoking the callback for a driving-class filter. A one-shot
"mark exactly one axis" flag must be scoped to the enumeration rather than
the device, because WGI enumerates twice. And the moment one axis is marked,
`direction_of`'s `cAxes <= 1` shortcut fires before the polar branch, so
every constant force would play due east; that fix has to ship in the same
commit.

> The audit ran 52 agents over six surfaces against CrossOver 26.3.0's own
> Wine sources and SDL 2.30.12, and refuted 20 of its 45 findings.

**B12. CrossOver on macOS should deliver game force feedback, for hardware
that brings a PID descriptor, and the chain is already verified piecewise
in this file.** Piecewise only: no wheelbase with a PID collection has been
tried here, so the whole chain is unmeasured. An earlier draft of B11 said
Wine force feedback on macOS "is none". That is wrong as a general
statement, and the correction matters because it strengthens the B10 knob.

The chain, every link measured or read from CrossOver 26.3.0's source:

- `bus_iohid.c` passes the device's own report descriptor into the bottle
  unchanged (B1).
- `bus_iohid.c` implements `set_output_report` as a straight
  `IOHIDDeviceSetReport(kIOHIDReportTypeOutput, ...)`, verified again in
  the 26.3.0 tree, so what a game writes reaches the hardware (B2).
- DirectInput derives force feedback capability purely from a PID
  descriptor and speaks PID output reports to it (B4).

So a wheelbase whose firmware carries a real PID collection, routed
through the hidraw bus, should get **native, untranslated DirectInput force
feedback** in CrossOver on macOS: dinput builds PID reports, hidclass
hands them to winebus, `bus_iohid` writes them with the same call this
project's daemon uses. `is_hidraw_enabled()`'s allowlist, which CrossOver
takes unchanged from Wine 11.0, has four Simucube models, Fanatec ClubSport
pedals and VKB sticks on it. It does not say which of them carry a PID
collection.

Three consequences:

- **"Whatever FF Wine supports" on macOS should mean: full pass-through for
  PID hardware routed over hidraw, nothing for descriptor-less wheels.** The
  T150 declares no PID collection, which is this project's founding
  measurement, so it can never get force feedback that way, and neither can
  the T300RS. The proxy and daemon remain the only route for them, and the
  niche is real but narrower than "no force feedback in CrossOver on
  macOS": it is force feedback for wheels PID left behind.
- **The B10 `Hidraw` knob is not a hack but Wine's own route for listed
  devices**, missing only the allowlist entry for `044f:b677`. Which also
  suggests the durable fix to offer upstream: adding the T150 to the same
  list its T-Rudder and T.16000M siblings are already on. Both need hidraw
  on: in a bottle where `DisableHidraw` is set, as this project's installer
  sets it by default, neither the knob nor a list entry routes the wheel
  (A25).
- **If Thrustmaster firmware ever exposed a PID mode, this project would
  be obsolete for it.** It does not; that is D6 and C5's territory and
  nothing new.

> `sources/wine/dlls/winebus.sys/bus_iohid.c`,
> `iohid_device_set_output_report()`; B1, B2, B4 for the measured links;
> `main.c` `is_hidraw_enabled()` for the allowlist.

**B14. A game's saved button mapping cannot survive a replug, because
DirectInput derives the wheel's instance GUID from the order it arrived
in.** Reported on hardware: from time to time the wheel is not recognised the
same way and every button has to be mapped again, with the name still
Thrustmaster T150. That last clause is what rules A51 out: A51 is the wheel
falling back to the boot identity, where the name changes to "Thrustmaster
FFB Wheel". Here it does not, so the wheel is at `044f:b677` and it is the
bottle's view of it that moved.

Read out of CrossOver's own tree, `dlls/dinput/joystick_hid.c`:

```c
instance->guidInstance = hid_joystick_guid;
instance->guidInstance.Data1 ^= handle;    /* IOCTL_HID_GET_WINE_RAWINPUT_HANDLE */
instance->guidProduct  = dinput_pidvid_guid;
instance->guidProduct.Data1 = MAKELONG( attrs->VendorID, attrs->ProductID );
```

and `dlls/hidclass.sys/pnp.c`:

```c
static UINT32 alloc_rawinput_handle(void)
{
    static LONG counter = WINE_KEYBOARD_HANDLE + 1;   /* 3, 4, 5, ... */
    return InterlockedIncrement(&counter);
}
```

**So `guidInstance` is a fact about arrival order and nothing else.**
`guidProduct` stays `044f:b677` and the product string stays whatever SDL
reports, which is why the name never changes. A game stores `guidInstance` to
find its device again, so a wheel that came back at a different handle is a
device it has never seen: `hid_joystick_device_open()` matches a GUID against
`guidProduct` or `guidInstance` and against nothing else.

**The counter is initialised to 3 and `InterlockedIncrement` returns the
incremented value, so the first joystick in a bottle is handle 4.** Mouse and
keyboard collections take the fixed 1 and 2 by usage and never touch it. The
handle is stamped in `create_child_pdos()`, which runs under
`IRP_MN_START_DEVICE`, so it is one per collection per arrival.

**And this wheel arrives more than once.** A replug, a wake, and the switch
out of the boot identity (A4, A50) are each a removal and a creation as far as
the bottle is concerned, so the handle advances and never returns to a
previous value inside one bottle session. It goes back to the start only when
winedevice does, which is a full bottle shutdown. **That is what makes it
intermittent rather than permanent**: somebody who restarts the game without
restarting the bottle gets a new instance GUID, and somebody who restarts the
bottle gets the old one back, so a saved binding alternately matches and does
not. "From time to time" is exactly what that produces.

**Do not attribute the extra arrival to the boot identity's own device.**
Whether `044f:b65d` reaches the bottle at all and takes a handle of its own is
untested here, and it does not need to be true: the guaranteed term is the
`044f:b677` device's own removal and recreation. What is settled is that the
route cannot be the difference. winebus creates one device per backend and
discards the copy whose `is_hidraw` disagrees, and the discard in the
`BUS_EVENT_TYPE_DEVICE_CREATED` case happens before `bus_create_hid_device()`,
so a rejected copy takes no handle, whichever copy wins. Several registry
values can decide which, and in the tester's bottle two do.
`is_hidraw_enabled()` leaves `prefer_hidraw` false for `044f:b677`, which is
on none of its lists, so in a bottle with nothing else set the wheel comes
through SDL either way, as B8 and B10 said. But B10's per-device `Hidraw`
value is read before that default, and only `DisableHidraw` overrides it
(A25): `is_hidraw_enabled()` tests it first, and with it set the IOHID bus
never starts at all. The tester's Steam bottle has carried that value since
the test 17 A/B (A36), and the 2026-10-04 trace prints both settings:
`load_device_options - 044f/b677: enabling hidraw`, and `UDEV hidraw devices
disabled in registry`, which is `DisableHidraw` whatever the message says. It
has no IOHID main loop line, and SDL's copy is created despite the per-device
value, which is that first test at work. Without `DisableHidraw` that bottle
would keep the IOHID copy and drop the SDL one, the route tests 17 and 19 ran
on macOS 26 (A36, A37), still one copy and one handle, because the wheel's own
descriptor has one top-level collection.

**This is generic Wine behaviour that every wheel in every bottle has.** What
this project adds is extra arrivals, by switching the wheel out of boot mode
and by recovering it after a replug.

**This is CrossOver's design and not a fault, so the fix belongs in the
proxy.** `enum_thunk` already hands the game a rewritten `DIDEVICEINSTANCE`,
because a game that checks `guidFFDriver` would otherwise skip the wheel. It
now substitutes a constant `guidInstance` as well, and `CreateDevice`,
`GetDeviceStatus` and `FindDevice` translate that constant back into whatever
DirectInput calls the wheel at the moment of the call. `EnumDevicesBySemantics`
is left alone: a game mapping that way is handed its devices rather than
looking them up.

**Two things this does not do**, and neither should be written up as though it
did. A mapping saved against the old, unstable GUID is still lost once, at the
upgrade; and a game bound to a device that has left the bus does not get force
feedback back when it returns, which is A51's second paragraph and is not
about GUIDs at all. What this fixes is the mapping, from the next launch
onwards.

**The last link is assumed and not measured, and should stay written down as
assumed.** That the game in the report stores `guidInstance` rather than the
name or the product GUID is the conventional reading, because `guidInstance`
is the documented handle to pass to `CreateDevice`, but it is an assumption
about somebody else's software. A51's boot identity fallback produces the same
complaint from the person's side and is told apart only by which name they
read. `probe_dinput` now prints the instance GUID beside the product name,
which is what settles it: run it twice with a replug in between and no proxy
in the chain, and two different lines are the measurement. With the proxy in
the chain the same two runs should print the same line, which is the other
half.

> `sources/wine/dlls/dinput/joystick_hid.c`,
> `hid_joystick_device_try_open()`; `dlls/hidclass.sys/pnp.c`,
> `alloc_rawinput_handle()` and the `IRP_MN_START_DEVICE` case;
> `dlls/winebus.sys/main.c`, `is_hidraw_enabled()`, `load_device_options()`,
> `iohid_driver_init()` and the `BUS_EVENT_TYPE_DEVICE_CREATED` case. Read in
> CrossOver's published sources, not only upstream Wine. The tester's `+hid`
> trace of 2026-10-04 for the two settings, and the wheel's 130-byte report
> descriptor (PROTOCOL.md) for its single top-level collection.

**B15. None of the three wheels is offered to XInput.** XInput looks only at
what `winexinput.sys` makes, and that driver takes only a device to which
winebus gave one more compatible id. winebus does that when the bus that found
the device marked it a gamepad. On a Mac, CrossOver 26.3.0 has three buses
that can:

- the SDL bus marks what SDL takes for a game controller, unless SDL types it
  as a wheel or a flight stick, and whatever else has exactly six axes and at
  least fourteen buttons;
- the IOHID bus and the Xbox bus, which is off on macOS 15 and later (B10),
  mark the ids on one list and no others, and every id on it is Microsoft's.

SDL 2.30.12 tells a wheel by a list of ids of its own, which has all three, and
all three have four axes (A18, G17). This is read from source. The tester's
trace of 2026-10-04 bears it out for the T150, with `is_gamepad 0`; there is
none of a Logitech wheel.

> `sources/wine/dlls` in `crossover-sources-26.3.0.tar.gz`. `winebus.sys`:
> `main.c`, `get_compatible_ids()`; `bus_sdl.c`, `sdl_add_device()`;
> `bus_iohid.c`, `handle_DeviceMatchingCallback()`; `bus_xbox360.c`,
> `process_IOService_Device()`; `unixlib.h`, `is_xbox_gamepad()`. Above it:
> `winexinput.sys/winexinput.inf`, the one id it takes; `hidclass.sys/pnp.c`,
> `driver_add_device()`, the interface its devices get; `xinput1_3/main.c`,
> `update_controller_list()`, which looks for that interface alone. SDL
> `release-2.30.12`, `src/joystick/SDL_joystick.c`, `initial_wheel_devices[]`,
> `SDL_GetJoystickGUIDType()` and `SDL_JoystickGetType()`.

---

## C. How these wheels are actually driven

**C1. Logitech force feedback is a plain HID output report.** `new-lg4ff`
fills a 7-byte report and calls `hid_hw_request(entry->hid, entry->report,
HID_REQ_SET_REPORT)`. It validates the device has a 7-byte output report
first.

> berarma/new-lg4ff `hid-lg4ff.c:493`, `:511`, `:2299`.

**C2. The T300 family also goes through the HID layer.** `hid-tmff2`'s
`t300rs_send_buf()` fills the report's field values and ends in
`hid_hw_request(t300rs->hdev, t300rs->report, HID_REQ_SET_REPORT)`. Vendor
control transfers are used only for mode switching, firmware version and
attachment detection.

> Kimplul/hid-tmff2 `src/tmt300rs/hid-tmt300rs.c:457-474` and
> `t300rs_switch_mode()`.

**C3. The T150 does not.** Its Linux driver bypasses the HID layer entirely
and writes raw on the interrupt OUT pipe. `grep` for `hid_hw_request` across
the whole driver returns nothing.

> scarburato/t150_driver `hid-t150/settings.c:18`, `:137`,
> `forcefeedback.c:32`, `input.c:27`; pipe built at `hid-t150.c:77` with
> `usb_sndintpipe()`. Its own `traffic/old_caps/t150_test.py` does the same
> from userspace with libusb, claiming interface 0 and writing to `0x01`.
>
> **This was the single biggest risk in the project, and A19 retired it.** C2
> proves Thrustmaster firmware can accept HID output reports, C3 meant nobody
> had demonstrated that the T150's does, and now someone has.

**C4. On Linux, a SET_REPORT on an output report goes out the interrupt OUT
endpoint** when the device has one, falling back to the control pipe only
when it does not. So C1 and C2 are interrupt OUT traffic, framed as HID.

> linux `drivers/hid/usbhid/hid-core.c`, `__usbhid_submit_report()`.

**C5. The T150 declares a usable output report.** Report id `0x0A`, vendor
usage page `0xFF00`, 14 bytes, `Output (Data, Var, Abs)`. So
`IOHIDDeviceSetReport` has something valid to address, even though C3's
driver never uses it.

> `t150_driver/traffic/old_caps/hid_report_fw35`, bytes
> `85 0A 06 00 FF 09 0A 75 08 95 0E 26 FF 00 46 FF 00 91 02`. Firmware 3.5,
> not current hardware.

**C6. The boot to firmware switch is two ep0 vendor control transfers.**
`bmRequestType 0xC1 / bRequest 73` to read model and attachment, then
`0x41 / 83` with a per-model switch value.

> linux `drivers/hid/hid-thrustmaster.c`. Both are recipient = interface with
> `wIndex` 0, that is, directed at the interface macOS's HID driver owns.

**C7. A macOS implementation reports that Thrustmaster firmware ACKs the
control SET_REPORT and ignores it. Measured false for the T150, see A19.**
It held the project's architecture hostage for six sessions and it does not
apply to this wheel: `IOHIDDeviceSetReport` was later shown to change the
T150's autocenter, from an ordinary unprivileged process, with CrossOver
free to keep reading the wheel.

The reason it looked true is recorded in A15: every HID attempt until then
sent `-A`, the autocenter enable flag, which is a no-op on macOS by design.
The transport was never the thing that was broken.

What follows is kept as written, because it is still an accurate account of
a T300RS implementation and of why the hypothesis was reasonable.

`Akellacom/thrustmaster_t300rs_gt_macos_driver` is a userspace macOS driver
for the T300RS on Apple Silicon. Its wheel configuration code carries this
comment, and its implementation follows it:

> Linux hid-tmff2 sends via interrupt OUT (usbhid_submit_report to urbout).
> **SET_REPORT control pipe is ACKed but IGNORED by T300RS firmware.**
> macOS IOHIDDeviceSetReport clips data to original descriptor (62 bytes),
> but firmware needs 63 bytes (per Linux fixed descriptor).
> Solution: USBInterfaceOpenSeize to take interface from HID driver,
> write 63 bytes via WritePipe to interrupt OUT, then release.

So an independent implementation, on the same operating system, concluded
that `IOHIDDeviceSetReport` does not reach a Thrustmaster wheel's firmware,
and took the device away from the HID driver to write on the interrupt OUT
pipe instead. It also confirms E3's 62-byte clip, which until now rested on a
single second-hand report.

That was precisely the shape of what had been measured here at the time:
every write accepted, nothing ever happening. It looked like C3 arriving as
feared, one layer further out than expected. It was not. Every one of those
runs tried to release the wheel with `-A`, which cannot, so an obedient
firmware and a deaf one produced identical results. A15 and A19.

**Two things stop this being conclusive for this project.** It is a T300RS
finding, not a T150 one, and the T150's protocol and firmware differ. And the
project has not itself demonstrated which pipe `IOHIDDeviceSetReport` uses on
macOS 26; the claim that it is the control pipe is Akellacom's, inferred from
behaviour rather than from Apple's sources, which are closed.

It was the best available explanation of A8 at the time, and it was wrong.
A19 measured `IOHIDDeviceSetReport` moving this wheel, and A8's real cause
was `-A`, which is A15.

> `Sources/CUSBModeSwitch/CUSBModeSwitch.c`, the comment above
> `thrustmaster_configure_wheel()`, and its use of `USBInterfaceOpenSeize`
> and `WritePipe` throughout.

**And it does deliver force feedback**, which is worth stating plainly
because it proves the motor is drivable from macOS userspace at all. It does
so by two paths, and the difference between them is the whole question for
this project:

- **`thrustmaster_configure_wheel()`**, the path its CrossOver mode uses.
  Captures the device with `USBDeviceOpenSeize` and
  `USBDeviceReEnumerate(kUSBReEnumerateCaptureDeviceMask)`, writes a handful
  of 64-byte packets to the interrupt OUT pipe, then releases and
  re-enumerates so the HID driver reclaims the wheel. Its README calls this
  "configures the wheel then leaves it for Wine". Needs root, needs no SIP or
  AMFI change, and coexists with CrossOver because it does not stay.
- **`thrustmaster_usb_start()` and the `thrustmaster_ff_*` family**, marked
  "Direct USB I/O (replaces HID driver entirely)". Captures the device and
  keeps it, reading input on interrupt IN and writing effects on interrupt
  OUT. This is where spring, damper, constant, sine, play and stop live. It
  is continuous, game or telemetry driven, and the wheel belongs to it alone
  for the duration.

So force feedback on macOS is demonstrated, and the price is stated: the
second path owns the device. Its native and ETS2 modes additionally need SIP
and AMFI disabled, but only because they publish a virtual HID device, which
this project does not do (D2).

**What that means here, with the parts that have since been measured:**

- **The settings half of this project is unblocked, and more cheaply than
  this suggested.** Rotation range, gain and autocenter are exactly what
  `thrustmaster_configure_wheel()` sets, by briefly capturing the wheel and
  letting it go, and `t150ctl` could be built that way. It does not have to
  be: A19 showed the same settings work through `IOHIDDeviceSetReport` with
  no capture and no root at all.
- **The prediction written here was wrong, and expensively so.** It said
  sending `40 04 00 00` down the interrupt OUT pipe should release the
  autocenter and free the wheel. `0x04` is the enable flag and frees nothing;
  `40 03 00 00` is what does. Following it cost several sessions. See A15.
- **The game-driven half is still open, but not for the reason given.** The
  claim was that continuous writes need the interrupt OUT pipe held, and that
  holding it takes the wheel from CrossOver. The first half no longer follows
  now that the HID path is known to carry settings; whether it carries
  effects is untested, because no effect has been made to render on any pipe.
  A20 is where that stands.

> **Closed since.** Effects render on both pipes once `42 04` has opened the
> wheel's input (A28, A33), and a game plays them over the HID one (A46).

**C8. The same project shows what a T-series wheel wants before it will
behave.** `T300RSProtocol.swift` carries a set of pre-initialisation packets
"sent to endpoint 1" which "MUST be sent before the mode switch to prevent
crashes":

```
42 01 00 00 00 00 00 00 00
0a 04 90 03 00 00 00 00
0a 04 00 0c 00 00 00 00
0a 04 12 10 00 00 00 00
0a 04 00 06 00 00 00 00
```

They go to the interrupt OUT endpoint, not through the HID layer, which is
the same conclusion as C7 reached from the other direction. Their model table
also lists the T150 as `0x0603`, the same two bytes the probes read here in
the other order.

This was the initialisation this project had never sent and had no route to
send. `probe_intr -I` now sends exactly these five packets before the mode
switch, in one capture, which is A13. Whether the T150 needs an
equivalent is unknown; that it exists for a sibling wheel makes the question
worth settling rather than assuming.

> **It does not.** See the note under A13.

> `Sources/ThrustmasterWheel/T300RSProtocol.swift`, `T300RSInit.setupPackets`.

**C9. Reading a Thrustmaster wheel from macOS userspace is uncontroversial.**
`lockieluke/Thrustmaster4Mac` opens a T300RS with `hidapi`, explicitly
non-exclusively (`set_open_exclusive(false)`), reads pedal and wheel state,
and forwards it to an Assetto Corsa Lua plugin over a websocket. No force
feedback, no privilege, no capture.

It is worth noting only for the contrast: input from these wheels is easy and
needs nothing special, which is consistent with A1 and with this project's
whole premise. It is output that is the problem.

> `src/main.rs`.

---

---

## D. Dead ends. Do not re-explore these

**D1. Presenting a force feedback device to macOS.**
`ForceFeedback.framework` is a CFPlugIn architecture: it can only reach a
device whose *driver* published an `IOCFPlugInTypes` property (type UUID
`F4545CE5-BF5B-11D6-A4BB-0003933E3E3E`). Userspace cannot inject that
property, because `IORegistryEntry::setProperties` returns
`kIOReturnUnsupported` by default and `IOHIDDevice` does not override it.
The framework is not deprecated; the blocker is the missing plug-in, and
supplying one requires the kext or dext this project exists to avoid.

> `ForceFeedback.framework/Headers/IOForceFeedbackLib.h`; IOKitUser
> `IOCFPlugIn.c`; xnu `iokit/Kernel/IORegistryEntry.cpp`.

**D2. Virtual HID devices.** `IOHIDUserDeviceCreate` requires
`com.apple.developer.hid.virtual.device`, a restricted entitlement. Same wall
as DriverKit.

> Akellacom's macOS T300RS driver ships exactly that entitlement and its
> README states it bypasses the requirement by disabling SIP and AMFI.

**D3. SDL virtual joysticks as an injection point.** Refuted twice over.
CrossOver's `bus_sdl.c` contains zero references to `AttachVirtual`, so
winebus would not enumerate a virtual joystick even if one existed in
process; and SDL's virtual joystick registry is a process-local static
(`static joystick_hwdata *g_VJoys`), so no external program can inject one
into `winedevice.exe`.

> CrossOver 26.3.0 `dlls/winebus.sys/bus_sdl.c`; SDL `src/joystick/virtual/`.

**D4. `com.apple.vm.device-access` as a way to avoid root for USB capture.**
Restricted entitlements must be authorised by a distribution provisioning
profile, and a plain command line tool cannot carry one. Apple has separately
told the libusb project that this is not the right entitlement anyway.

> libusb wiki FAQ, quoted by maintainer mcuee in libusb issue #1851
> (2026-06-10); Apple, "Creating distribution-signed code for the Mac".

**D5. An in-bottle WDM bus driver, as the starting point.** It is not
impossible, and it would cover more than DirectInput 8, but five seams were
confirmed against CrossOver's sources and all of them vanish under the proxy
design. Reconsider only if a target game turns out not to use DirectInput 8.

- `hidclass.sys` unconditionally marks the write IRP pending, and
  DirectInput's `WriteFile` waits `INFINITE` on winedevice's single request
  thread, so any blocking send freezes the game rather than degrading.
  > `dlls/hidclass.sys/device.c:517-520`; `dlls/kernelbase/file.c:4030-4034`.
- `hidclass.sys` silently drops input reports shorter than the declared
  `InputLength`, with only an ERR line to show for it.
  > `dlls/hidclass.sys/device.c:349-352`.
- `hid_device_thread` abandons a pending `IOCTL_HID_READ_REPORT` IRP without
  cancelling it when the device halts, and `IRP_MN_REMOVE_DEVICE` then waits
  for that IRP to complete before it frees the buffer. So a minidriver has to
  complete its pending read on removal, or the removal waits for it with no
  timeout, and since a removal its bus reports runs on ntoskrnl's one
  enumeration thread, every later device change in that winedevice waits
  behind it. winebus completes it, with `STATUS_DELETE_PENDING`. This bullet
  first called it a use after free, which CrossOver 26.3.0's remove path
  does not bear out.
  > `dlls/hidclass.sys/device.c:336-342`, `pnp.c:402-411`;
  > `dlls/winebus.sys/main.c` `remove_pending_irps()`;
  > `dlls/ntoskrnl.exe/pnp.c` `handle_bus_relations()`,
  > `device_enum_thread_proc()`.
- Nothing tells a minidriver that a game exited: `hidclass` consumes
  `IRP_MJ_CLOSE` at the PDO and never forwards it.
  > `dlls/hidclass.sys/device.c:783-813`, `pdo_close()`.
- Hiding the native copy of the wheel through the registry needs three values
  as an atomic set, with `DisableHidraw` unset (A25). SDL's own
  `SDL_GAMECONTROLLER_IGNORE_DEVICES=0x044f/0xb677` hides it from winebus's
  SDL bus without them, but every SDL in the bottle reads it, a game's own
  included. `Hidraw`=0 alone removes only the IOHID copy and leaves SDL's
  copy, whenever SDL has one, in place. `Enable SDL`=0 without
  `DisableInput`=1, which is all joy.cpl's Enable SDL checkbox writes, drops
  from the bottle every Generic Desktop joystick or gamepad except those
  `is_hidraw_enabled()` prefers for hidraw: its built-in vendor cases,
  DualShock 4 and DualSense, `EnableHidraw`, or a nonzero per-device `Hidraw`.
  Xbox pads go with the rest, since CodeWeavers' Xbox bus enumerates nothing
  on macOS 15 and later, where with `DisableHidraw` set as well no joystick is
  left at all.
  > CrossOver 26.3.0 `dlls/winebus.sys/main.c:518-598`, `:964`, `:1246`,
  > `:1271`, `:1305`; `bus_iohid.c:274`; `bus_xbox360.c:603-631`;
  > `dlls/joy.cpl/main.c:388-391`, `joy.rc:51-52`;
  > `dlls/ntdll/unix/env.c:351-359`. SDL 2.30.12 `SDL_ShouldIgnoreJoystick()`,
  > which the IOKit backend checks on every arrival, and `SDL_getenv()`.

**D6. Reusing the predecessor project's PID descriptor.** Not applicable to
the current design, but recorded so it is not repeated: `macoswheels`'
`Sources/DEXT/HIDDescriptor.cpp` declares PID Device Control (`0x96`) and
Effect Type (`0x25`) as 8-bit `Output(Data,Var,Abs)` scalars, where Wine's
generator emits inner Logical collections containing usage arrays, and it
never declares `PID_USAGE_DC_DEVICE_RESET` (`0x9A`) at all. Wine's hidparse
flags a cap as a button only when `bit_size == 1` or the item is an array, so
`guidFFDriver` would never be set while `DIDC_FORCEFEEDBACK` still would.
That failure presents as a force feedback tab that exists and does nothing.

> Verified directly in `Sources/DEXT/HIDDescriptor.cpp:148-156` and `:16`
> against `dlls/winebus.sys/hid.c`, `hid_device_add_physical()`.

---

**D7. Driving the wheel in its PS4 position instead.** Tempting, and wrong,
though not for the reason it looks.

The attraction is real. In the PS4 position the wheel is `044f:b66d` with no
mode switch needed, so the whole endpoint 0 question in C6 disappears, along
with any privilege it might have demanded. Its force feedback is also better
understood than the T150's: `hid-tmff2` binds `0xb66d` in the same case group
as the PS3 ids and drives it through `hid_hw_request(HID_REQ_SET_REPORT)`
with a flat 31-byte packet, the same command set as PS3 mode with only the
buffer length differing. Nothing in that driver ever touches the `0xF0` to
`0xF3` authentication reports, so the PlayStation handshake does not gate
force feedback.

What kills it is input, not output. In PS4 mode the wheel presents a
DualShock 4 shaped descriptor whose Generic Desktop axes are the pad's dead
sticks; the steering and pedals live inside a 54-byte vendor blob that
nothing interprets. `hid-tmff2` fixes this by **substituting a whole report
descriptor**, which a kernel driver may do and this project may not.

> Kimplul, hid-tmff2 issue #30: "the buttons from the wheel worked just fine
> but pedals and wheel rotation didn't. Seems that the wheel uses a 54 byte
> input section marked as `Vendor defined 1` usage page, which means that
> Linux doesn't know how to interpret the data it gets. I modified the
> `rdesc` to get input based on what I saw with my own wheel." The same
> 54-byte section is visible in the descriptor measured in A4:
> `06 00 ff 09 21 95 36 81 02`.

That breaks the premise this whole design rests on, that input already works
and only the force feedback channel is missing (see ARCHITECTURE.md). Wine
passes the descriptor into the bottle verbatim (B1), so a game would see
dead sticks and no steering. Recovering it means the daemon streaming input
reports and the proxy synthesising a DirectInput device, which is D5's
rejected bus driver arriving through a side door.

So: **worse target, kept as the fallback.** If C6's mode switch turns out to
be impossible on macOS, PS4 mode is where this goes next, and the cost is
an input path the architecture does not currently have. Note also that
`hid-tmff2` supports no T150 at all, so that its packet set works on this
wheel is likely rather than known.

One free diagnostic in the meantime: the PS4 position needs no
initialisation, so if the wheel turns freely there and is rigid in the PS3
position, the motor is healthy and the rigidity is the uninitialised boot
state rather than a fault.

> **It says nothing.** The wheel was rigid in the PS4 position too (A22), and
> what holds it in the PS3 one is its autocenter (A15).

---

## E. Open questions. Only the Mac can answer these

In rough order of how much they matter. The first five are answered and are
kept here with their answers, because each was once the thing the project
turned on.

1. **Answered yes.** Does an unprivileged, non-seizing `IOHIDDeviceSetReport`
   physically move the T150? It does: A19. C3 and C5 argued this was genuinely
   uncertain rather than merely unconfirmed, and they were right to; the
   answer came out the good way.
2. **Answered: unnumbered and unpadded works.** Which framing does the
   firmware honour? A19 used report id 0, payload `40 03 64 00`, no padding.
   Whether the others also work is untested and no longer interesting for
   settings. It may yet matter for `ff_commit`, which is 15 bytes against a
   declared 14-byte report.
3. Does macOS clip an output report to the descriptor-declared maximum? One
   first-hand report on a T300RS on Apple Silicon says it clips at 62 bytes.
   No open source shows a clip; the decision happens inside the closed
   `AppleUserUSBHostHIDDevice` dext. Still open, and still relevant only to
   `ff_commit`: a 15-byte payload was accepted without complaint, but nothing
   confirms all 15 bytes arrived.
4. **Answered: `B65D`.** The wheel comes up at the boot id in the PS3
   position and needs the mode switch.
5. **Answered yes, unprivileged.** The ep0 vendor requests work against the
   HID-claimed interface with no capture and no root: A6.
6. **Answered: one node is enough on this wheel.** The daemon narrows its
   match to the joystick node, generic desktop usage page 1 usage 4, and
   writes only there, and that drives a game's force feedback on hardware.
   CrossWheel's two-node note describes a G29 and does not generalise to the
   T150.
7. **Answered: x86_64.** CrossOver 26 bottles run x86_64 under Rosetta, and
   the x86_64 proxy loads and serves games in them. CrossOver 27's ARM64EC
   bottles still load an x86_64 PE, so the same build covers both; a native
   ARM64EC build remains an optimisation nobody needs.
8. **Answered, and it is what `install.sh` does.** The builtin lives in
   `$CX_ROOT/lib/wine/x86_64-windows/dinput8.dll`, a renamed copy loads
   perfectly well as `dinput8_orig.dll`, and the `dinput8.dll` already in a
   bottle's `system32` is a placeholder that must not be copied. A bottle can
   move the builtin directory with `DllPath` in `cxbottle.conf`, so the
   installer reads that first and falls back to searching, passing over the
   copy for 32-bit programs. The check that tells the builtin from the
   placeholder is the `Wine builtin DLL` signature at byte 64.
9. **Open.** Does macOS 27's GameController framework claim the T150, and is
   that why the wheel is gone from the bottle? Reported on 2026-10-03: on
   macOS 27, with CrossOver 26.3 unchanged, `"SDL_JOYSTICK_HIDAPI" = "0"`
   still in the bottle and everything reinstalled, the wheel is missing from
   CrossOver's controller list while the application still sets its
   rotation. That goes through `t150ctl`, which opens only `044f:b677`, so
   macOS has the wheel in firmware mode and it is lost between macOS and the
   bottle. macOS 26 to 27 is the only change.

   One mechanism read from source does exactly this. SDL 2.30.12's IOKit
   backend asks `[GCController supportsHIDDevice:]` in
   `JoystickAlreadyKnown()` and skips any device the framework says yes to,
   leaving it to the MFI backend, which knows only `GCController` pads and
   has no racing wheel support at all. If the framework says yes for
   `044f:b677`, the wheel reaches no SDL path, the same end as B11 by a
   different road. `SDL_JOYSTICK_MFI=0` makes `IOS_SupportedHIDDevice()`
   answer no and `IOS_JoystickInit()` start nothing, so the IOKit backend
   keeps the wheel. CrossOver's winebus sets no such hint, only the PS4 and
   PS5 rumble ones, so the bottle's environment decides it. Nothing found
   says Apple added Thrustmaster wheels on 27: this is a mechanism, not a
   measurement.

   `install.sh` writes `"SDL_JOYSTICK_MFI" = "0"` beside the HIDAPI line on
   that basis, since on macOS 26 it changes nothing for the T150. It costs
   the whole bottle SDL's GameController backend. By the source, an Xbox One
   or Series pad then does not arrive at all, hidraw on or off: SDL 2.30.12's
   IOKit backend refuses any device `SDL_IsJoystickXboxOne()` matches, its
   HIDAPI layer takes only Bluetooth ones on macOS and is off already,
   CrossOver's Xbox bus is off on macOS 15 and later (B10), and winebus
   prefers no hidraw for them, so their IOHID copy is discarded, or never
   made with `DisableHidraw` set. With hidraw on, an `EnableHidraw` entry or
   a nonzero per-device `Hidraw` keeps that copy instead (D5). Other pads
   Apple supports arrive through plain IOKit instead and lose what only
   GameController gave them with HIDAPI off, such as rumble, except that
   with hidraw on DualShock 4 and DualSense ride the IOHID bus (B10), which
   the line does not touch. Neither the fix nor the cost is measured.

   The wheel has been in the bottle on macOS 27 since, though not every time.
   The tester's `+hid` traces of 2026-10-04 and 2026-10-06, each a cold start
   from Terminal, have SDL adding `044f:b677` in the Steam bottle. Earlier on
   2026-10-04 the tester had seen no controller; where was not recorded. The
   line was in place all three times, so nothing says yet whether it is why.
   Open until a run without it does.

   > SDL `release-2.30.12`: `src/joystick/darwin/SDL_iokitjoystick.c`
   > `JoystickAlreadyKnown()`, and `GetDeviceInfo()`, which returns before
   > adding a pad `SDL_IsJoystickXboxOne()` matches;
   > `src/joystick/controller_list.h`, which types the Bluetooth Xbox ids as
   > `k_eControllerType_XBoxOneController` too;
   > `src/joystick/hidapi/SDL_hidapi_xboxone.c`
   > `HIDAPI_DriverXboxOne_IsSupportedDevice()`, Bluetooth only on macOS;
   > `src/joystick/iphoneos/SDL_mfijoystick.m`
   > `IOS_SupportedHIDDevice()` and `IOS_JoystickInit()`;
   > `include/SDL_config_macosx.h`, `SDL_JOYSTICK_MFI 1`; `src/SDL_hints.c`,
   > the environment read in `SDL_GetHint()`.
   > `sources/wine/dlls/winebus.sys/bus_sdl.c` in
   > `crossover-sources-26.3.0.tar.gz`, `sdl_bus_init()`, where the two
   > rumble hints are the only `SDL_SetHint()` calls; `main.c`
   > `is_hidraw_enabled()`, with no case for an Xbox One or Series pad and
   > one for DualShock 4 and DualSense.

Probes 1 to 6 are what `src/probe/` exists to answer. See
[PROBES.md](PROBES.md).

---

## F. Prior art

- **CrossWheel** (crosswheel.seastian.com), commercial, closed source. Ships
  this exact architecture: a proxy DLL in the CrossOver bottle forwarding
  DirectInput force feedback calls to a macOS app that writes HID output
  reports. Covers the full DirectInput effect set with a 500 Hz mixer.
  Logitech is stable; its Thrustmaster beta targets the T300RS protocol, not
  the T150's. Useful as proof the shape works, and as an oracle: if it drives
  a wheel on your Mac, the macOS half is possible there.
- **fffb** (eddieavd/fffb), open source, see A3. Drives Logitech force
  feedback from unprivileged userspace on Apple Silicon with
  `IOHIDDeviceSetReport`, which is the evidence that the macOS half of this
  design was possible at all before anybody here had tried it.
- **Kimplul/hid-tmff2**, the newer Thrustmaster family on Linux. Useful for
  contrast rather than for constants: it drives its wheels through the HID
  layer, which the T150 driver does not.
- **Akellacom/thrustmaster_t300rs_gt_macos_driver**, userspace macOS T300RS
  driver. Its CrossOver mode needs neither SIP nor AMFI off, but it needs
  sudo, and it does not deliver game-driven force feedback into Wine at all.
- **Oversteer** (berarma), contributes nothing portable: it is a GTK front end
  over python-evdev and the sysfs attributes the Linux drivers export.
- **CodeWeavers** has no wheel force feedback solution. Staff answer on the
  "Logitech G923 Wheel Force Feedback not working through Crossover" thread,
  2021-12-23.

---

## G. The Logitech G923 and G29, driven, and only the G923 tested

The daemon drives a G923 in its PlayStation edition and a G29. The G923 has
since been tested and works, as reported on 2026-12-25, but no measurement
or log of it was recorded, and no G29 has been near it: everything here is
read from the Linux drivers, the G29's firmware or Logitech's own software,
never measured on a Mac. This section records what those sources say, so
that whoever brings up either wheel starts from them rather than from
memory. G1 to G4 are read from the drivers' code, and in one place from
new-lg4ff's README, which is quoted where it is used; G6 is what only a G923
on a Mac can answer, and it is open in the sense section E uses. G5's second
half and G7 to G9, the Xbox mode switch, the rev lights, the settings and
TrueForce, rest partly on a third party driver and a Windows plugin whose
findings come from owners' hardware reports and Windows captures rather than
from Logitech, so their "hardware verified" labels are their own reports.
Each entry says which of its claims are read from code and which are
reported.

The seam is `struct t150_wheel` in `src/t150d/t150d.h`: it holds a wheel's
identity, boot switch, rotation bounds and the packets for its scrub,
centring spring, input, gain and range, and the backend and session read
those from it. It also says which effect path the session takes, the T150's
upload or the host mixer in `src/t150d/mixer.c`, which renders what G3
describes and is what both Logitech wheels take. The Xbox edition is out of
scope: G4's effects would need a path of their own.

Sources, fetched 2026-12-09: berarma/new-lg4ff at commit `2092db1`
(2025-05-28), and Linux `master` of the same day for
`drivers/hid/hid-ids.h`, `drivers/hid/hid-logitech-hidpp.c` and
`drivers/hid/usbhid/hid-core.c`. For G5 and G7 to G9 also
mescon/logitech-trueforce-linux-driver at `537098b` (2026-12-08) with its
wiki at `e738eab`, and toncek37/Trueforce-For-All (TF4ALL, a Windows plugin)
at `edf7282` (2026-08-10).

**G1. There are two G923s, and their force feedback shares nothing.**

| Edition | Plugs in as | After its switch | Force feedback protocol | Linux driver |
| --- | --- | --- | --- | --- |
| PlayStation and PC | `046d:c267` | `046d:c266` | classic Logitech, 7 byte output reports | new-lg4ff only, not mainline |
| Xbox and PC | `046d:c26d` | `046d:c26e` | HID++ 2.0 feature `0x8123` | mainline `hid-logitech-hidpp` |

Supporting "the G923" therefore means supporting one of these, and the
choice decides almost everything: the mode switch, the encoder and the shape
of the daemon's session all differ. A G923 in the wrong edition is a
different device from this project's point of view, the way a T150 in its
PS4 position is (A4).

> new-lg4ff `hid-ids.h:828-830`; Linux `hid-ids.h:963`, which has `c26e`
> and no PlayStation id; new-lg4ff `README.md`, "not compatible with the
> Logitech G920 Driving Force and XBOX/PC version of the Logitech G923
> (046d:c26d, 046d:c26e). Both wheels use the HID++ protocol and are
> supported by the HID++ driver as of kernel 6.3."

**G2. The PlayStation edition switches with one output report.** It comes up
at `c267` and is moved to `c266` with report id `0x30`, payload
`f8 09 07 01 01 00 00`. new-lg4ff does it on probe unless told not to, and the
wheel re-enumerates. It asks the HID layer for a SET_REPORT, which on Linux
puts an output report on the interrupt OUT endpoint when the device has one
(C4), not on the control pipe; every other command new-lg4ff sends goes the
same way. Compare the T150, whose switch is two vendor control transfers on
endpoint 0 (PROTOCOL.md): this one is an ordinary output report, so
`IOHIDDeviceSetReport` should be able to send it, though that is G6 and not
measured.

new-lg4ff binds only interface 0 of either PlayStation id.

> new-lg4ff `hid-lg4ff.c:416-421` (`lg4ff_mode_switch_30_g923`),
> `:1577-1598` (`lg4ff_switch_from_ps_mode`, through
> `lg4ff_send_cmd_with_id` at `:480`, which ends in `hid_hw_request(...,
> HID_REQ_SET_REPORT)`), `:2244-2263` (the automatic switch);
> `hid-lg.c:770-777`. Linux `drivers/hid/usbhid/hid-core.c`, `usbhid_request`
> at `:1303` and `__usbhid_submit_report` at `:525-535`, which queue an output
> report on the interrupt OUT URB whenever one exists.

**G3. The PlayStation edition renders four things and the host computes the
rest.** The wheel has four force slots. Slot 0 is a constant force, and
slots 1 to 3 each take one condition: spring (`0x0b`) or damper (`0x0c`).
Inertia is cast to damper, as the Windows driver does, and on this wheel so is
friction: the friction opcode (`0x0e`) is only used for wheels with the
friction capability, and new-lg4ff gives the G923 none, as it gives the G29
none. A fourth simultaneous condition is not rendered at all. Periodic effects,
ramps and envelopes have no slot: new-lg4ff evaluates every running constant,
ramp and periodic effect on a timer, 2 ms by default, sums them, and writes
the sum into slot 0 whenever it changed.

**This is the opposite of the T150**, which is given an effect once and
renders it itself (PROTOCOL.md, "Force feedback upload"). A daemon driving
this wheel needs a mixer that runs as long as anything plays and writes at up
to 500 Hz. t150d's emitter (`T150_EMIT_MS` in `t150d.h`) does not do that:
it coalesces packets a game caused, and computes no force of its own. Its
idle sleep, its watchdog arithmetic and every rule about when a packet is
owed were written against a wheel that needs nothing while nothing changes,
which is why the mixer below is a path of its own beside it.

**The mixer exists, and the session drives it.** `src/t150d/mixer.c`
computes the sum and the three condition slots from the session's effects
and the time, and returns the slot commands that changed, checked by
`tests/mixer_check.c` in simulated time. It is this project's own code, not a
port, because new-lg4ff is GPL. On a wheel whose descriptor sets
`host_mixer`, `t150_wheel_g923`, the session keeps each slot's play state
itself, runs a pass for every start and stop, and passes again no sooner
than every 2 ms and only when what it renders will change, or when a pass
left work for the next. Each condition keeps its wheel slot while it runs,
and a slot is stopped before anything else is loaded into it. The constant
slot is stopped whenever the sum rounds to the middle byte `0x80`, and
loaded again with the next force, because that byte is the least force
there is on the G29 (G14) and Logitech's driver stops the slot at a total of
zero (G12).
`tests/daemon_check.c` drives that through the watchdog and its recovery, a
replug, a failed write, a refused stop, a reset and stops inherited by a
displacing session, as it does the T150's. The macOS backend picks that
descriptor when a wheel at `046d:c266` is on the bus and no T150 is, at
either of its ids, and a swap of wheels under a session reaches it as a
re-acquire. A G923 found at `046d:c267` is switched with G2's report 0x30
through IOHID, the buffer beginning with the id as hidapi's macOS
`set_report` sends a numbered report, and the proxy wraps a wheel at
`046d:c266` under an instance GUID of its own. With `-w` the write queue
merges the classic commands by a rule of their own: a command for a slot
merges only into the newest waiting for that slot, a repeated stop is
dropped, a stop takes the place of the force before it, a force of the same
kind takes the place of the one before it, and a load takes the place of a
stop only behind another stop, so a reload never loses the stop before it
and a slot waits as at most two commands, a stop and one force or two stops.
And a wheel the
writer finds is only proposed:
the session's thread adopts it, and until then the writer drops what was
queued for the old wheel and refuses more. What no source settles is in
G6: chiefly whether macOS takes the switch's numbered report the way hidapi
frames it. The classic commands' framing is settled by G11, and which way a
constant force byte above `0x80` turns the rim is traced in G10.

> new-lg4ff `hid-lg4ff.c:89` (`DEFAULT_TIMER_PERIOD 2`), `:516-617`
> (`lg4ff_update_slot`, the opcodes and the per slot constant byte),
> `:797-967` (`lg4ff_timer`, the sum into `parameters[0]`), `:996-1019`
> (`lg4ff_init_slots`, four slots, slot 0 constant), `:1094-1112` (the
> condition slot search and the inertia and friction casts), `:254-255`
> (the G923 entry, capabilities 0).

**G4. The Xbox edition renders effects itself, and answers.** HID++ feature
`0x8123` has download, set state (play, stop, pause), destroy, reset all,
global gain and aperture (range) commands, and native types for constant,
the five periodics, spring, damper, friction, inertia and ramp. That maps
onto the session's upload, start and stop far better than G3 does.

**But the wheel picks the slot, and says which in its reply.** A download is
sent and its response read synchronously, and the slot the effect landed in
is `response.fap.params[0]`; later commands address that slot. t150d has
never read anything back from a wheel (the T150 assigns nothing and
acknowledges nothing), so a HID++ backend needs an input report path the
daemon does not have, and the effect id the game knows can no longer be the
wheel's slot number.

Mainline also flags this wheel `HIDPP_QUIRK_FORCE_OUTPUT_REPORTS`, which
sends its HID++ requests with `hid_hw_output_report`, the interrupt OUT
path, instead of a SET_REPORT control request. Which of the two
`IOHIDDeviceSetReport` uses for it on macOS is not known.

> Linux `hid-logitech-hidpp.c:2366-2391` (commands and effect types),
> `:2472-2530` (`hidpp_ff_work_handler`, the synchronous send and the slot
> taken from the response), `:274-280` (what the quirk changes),
> `:4904-4906` (the `c26e` entry and its quirks); `usbhid/hid-core.c`
> `usbhid_set_raw_report` at `:914-948`, the control transfer the quirk
> avoids, and `usbhid_output_report` at `:950`, the interrupt write it uses.

**G5. Nothing in the kernel moves the Xbox edition out of Xbox mode.** At
`c26d` it is an Xbox accessory rather than a HID device, and no kernel file
read for this section contains the switch to `c26e`: the HID++ driver binds
`c26e` only. On Linux that step belongs to userspace; on a Mac it is what
Logitech's own software does.

**The message itself is known, from userspace.** The mescon driver ships a
script that sends `0f 00 01 01 42` with usb_modeswitch to endpoint `0x01`,
reads the answer on `0x81`, and expects the wheel back as a HID class device.
The script says only that this is the Windows driver's own sequence. The
udev rule that runs it adds that it is the message the G920 has long used to
go from `c261` to `c262`, and credits batocera and a community G923
installer for applying it to this wheel. Both files call it a control
message or transfer, but usb_modeswitch's `-M` with `-m 01` writes it to
endpoint 1, so read from those flags it is an OUT transfer on the console
interface, not a HID report and not a control request. On a Mac it would
mean opening a USB interface rather than a HID device. Whatever already holds
that interface has to let go first: on Linux the script unbinds the Xbox
driver. The wheel forgets the switch at every unplug.

TF4ALL's wheel table disagrees about `c26d`: it calls it the Xbox edition's
primary id with force feedback on HID++, and `c26e` a firmware variant. That
contradicts the mescon driver's "no HID++ interface at all" in console mode.
TF4ALL's own decode of that force path was taken from a `c26e` trace, which
weakens its label, but nothing read here settles it.

> Linux `hid-ids.h` has no `c26d`; `hid-logitech-hidpp.c` matches only
> `c26e`. mescon `tools/xbox-modeswitch.sh:5-8` (no HID++ in console
> mode), `:44-47` and `:101` (the message), `:84-98` (the unbinding), and
> the comment in `udev/73-logitech-xbox-modeswitch.rules`, lines 9-11 for
> the forgotten switch and the paragraph after them for the sources it
> names. TF4ALL `src/TrueforceForAll.Core/WheelDiscovery.cs:42-49` and
> `UsbPcapFfbTap.cs:1190`.

**G6. Open. Only a G923 on a Mac can answer these.** PROBES.md has the
commands for a first session, in the order to run them. A PlayStation edition
works with this project, but that was reported as a whole and not question by
question, so these stay open until each is measured.

1. Does macOS enumerate either edition as a HID game controller with no
   Logitech software installed, and at which product id? CrossWheel's claim
   for the G29 (A1) says nothing about the G923.
2. PlayStation edition: does a non-seizing `IOHIDDeviceSetReport` of report
   `0x30` from an unprivileged process switch it to `c266`, and does the
   switch survive until the next unplug?
3. Xbox edition: what moves it from `c26d` to `c26e` on macOS, and does it
   need anything A2 does not grant?
4. Does CrossOver carry the switched wheel into the bottle, with the
   `SDL_JOYSTICK_HIDAPI=0` and hidraw settings the installer applies for the
   T150 (B11, A25)? Those were chosen for a Thrustmaster wheel.
5. Does the firmware need anything opened or enabled before it renders, the
   way the T150 renders nothing until an application opens its input (A28)?
   Nothing new-lg4ff sends looks like such an open: its setup is a fixed
   loop command (`0x0d`) and the four slots, and its other commands set
   autocentre, range and LEDs, switch modes, and stop everything (`0xf3`).
   That is a reason to expect no, not a measurement.
6. Xbox edition: does anything on macOS hold the console interface at
   `c26d` the way Linux's Xbox driver does, and can an unprivileged process
   open it to send G5's message?
7. Both editions: does a non-seizing open reach the TrueForce interface G9
   describes, while CrossOver holds the wheel's joystick interface?
8. PlayStation edition: does macOS want a numbered report's id at the front
   of the buffer? Only the switch is numbered, as G11 found the classic
   commands' report is not. The daemon puts the id in front, as hidapi sends
   it; `probe_setreport` does not.
9. Which way does a constant force byte above `0x80` turn the rim? G10
   traces it through Wine, SDL and new-lg4ff to the side Linux sends for the
   same force, which a real G923 has been reported to feel correctly, and
   G12 finds Logitech's own G29 driver sending the same side; this project
   has not measured it.

**G7. The rev lights: five LEDs, and a different command on each edition.**

- **PlayStation edition**: one classic output report, `f8 12 MM 00 00 00
  00`, where the low five bits of `MM` light the five LEDs. It goes out like
  every other classic command (G2). new-lg4ff gives LEDs to the G27, the G29
  and the G923 alone, and switches them all off at probe. Read from code. The
  mescon wiki adds that each of the five is a mirrored pair of a ten LED
  strip filling from the outside in, and reports that a sweep lit the strip
  on a `c266`.
- **Xbox edition**: HID++ feature `0x807A`. The level command is a short
  `fn2` followed by a long `fn6` carrying `00 01 00 NN 00 LL`, where `NN` is
  the strip length and `LL` the level as a fraction of it. From an owner's
  capture and reports (issue #27): the G923 reports `NN` as 5 in `fn0`'s
  second parameter. The protocol document says the Xbox edition lit nothing
  when sent 10, while the driver's comments say a wrong length halves what
  the strip shows; mescon disagrees with itself there. Reported as verified
  on both editions: a wheel whose `fn2` answers 0 is showing nothing and
  refuses every level until `fn3` with `0x02` starts the display. Any `fn3`,
  that one included, replaces whatever effect is showing, the built-in
  sweeps and the owner's custom slots alike, so the driver sends it only
  when `fn2` has just said 0. Level writes are paced: that they must be
  comes from TF4ALL's testing, and the floor of one per 10 ms from a
  direct-drive wheel's G HUB capture at about 60 Hz, not from a G923.
- **A possible hazard on the Xbox edition, reported by two third parties as
  an observation with no mechanism**: while force is present on the HID++
  endpoint, a write to it that is not force appears to cut the force. The
  original case was a G PRO on Windows under DirectInput. The same document
  records counter evidence it cannot explain: in a capture of Logitech's own
  stack, `0x8123` force and `0x807A` level writes 37 ms apart showed no
  degradation. In the mescon Linux driver the Xbox edition is, by default,
  the one wheel whose force rides HID++ (G4), the direct-drive wheels'
  going to their stream endpoint, so there rev lights on it may cost force
  feedback while they update. An opt in module parameter moves its force
  off HID++ too. The mescon feature scan also shows the PlayStation edition at
  `c266` answering for `0x807A`, so it has a HID++ interface too, though its
  lights are driven the classic way.

> new-lg4ff `hid-lg4ff.c:2044-2062` (`lg4ff_set_leds`), `:2117-2131`,
> `:2400-2409`. mescon `mainline/hid-logitech-hidpp.c:12983` (the pacing
> floor, and `:12965-12970` for TF4ALL's part), `:12985-12991` (the
> display effect, confirmed on both editions), `:13023-13027` and
> `:13425-13428` (a wrong length halves the fill), `:13029-13061` (the
> level command), `:13245-13299` (the arming, and `:13275-13281` on why
> `fn3` is sent only after `fn2`); `:13403-13450` (`fn0` and the strip
> length); `:316-319` (`g923_xbox_dd_engine`);
> `docs/PROTOCOL_SPECIFICATION.md:1280-1305`, `:1284-1287` (TF4ALL's own
> figure, called wrong), `:2318-2370` (the hazard and its counter
> evidence) and `:2395-2415`, with `:2399-2402` for lighting nothing at 10;
> `docs/FEATURE_MATRIX.md:34-53`;
> wiki `G923.md:56-61` and `:76` (the strip on the PlayStation edition).

**G8. The settings: few of them are on the wire, and differently per
edition.**

| Setting | PlayStation edition | Xbox edition |
| --- | --- | --- |
| Rotation range | classic `f8 81 LL HH 00 00 00`, degrees little endian, 40 to 900 | `0x8123` `SET_APERTURE` |
| Strength (gain) | not on the wire: new-lg4ff scales its own sum (G3) | `0x8123` `SET_GLOBAL_GAINS` |
| Centring spring | classic `fe 0d AA AA BB 00 00` then `14 00 00 00 00 00 00`, off with `f5 00 00 00 00 00 00` | a spring effect downloaded into its own slot |
| TrueForce strength | no feature for it | not known |

The mescon scan of `c266` also finds three HID++ pages for settings.
`0x80A3` is a legacy response curve, and G18 has what is known of it. `0x80D0`
is combined pedals, a boolean set with `fn1` and read with `fn0`, decoded on
the direct-drive wheels. `0x8127` is the dual clutch, whose functions came
from an owner listening to an Xbox edition: the wheel sets the bite point
itself from buttons on the rim, and the host can only read it. The same
scan finds neither `0x8123` nor `0x8139` `TRUE_FORCE`, the page the
direct-drive wheels keep their TrueForce intensity in. So the PlayStation
edition has no base device setting for it: a strength would be either the
host scaling what it streams or one of the stream's own parameter uploads,
whose meanings are undecoded (one is guessed to be a gain). No scan of the
Xbox edition was found, so not even that much can be said of it. Read from
code for the classic commands and mainline's HID++ ones; reported for the
HID++ scan.

> new-lg4ff `hid-lg4ff.c:1379-1398` (`lg4ff_set_range_g25`, the G923's
> range function in `lg4ff_devices` at `:254-255`), `:1287-1350`
> (`lg4ff_set_autocenter_default`), `:1457-1468` (`lg4ff_set_gain`, which
> sends nothing), `:827-912` (where the gain is applied). Linux
> `hid-logitech-hidpp.c:2737-2757` (the autocentre spring), `:2759`
> (`hidpp_ff_set_gain`), `:2784-2798` (the range). mescon
> `docs/FEATURE_MATRIX.md:34-105` (the scan covers the RS50 and `c266`
> only), `docs/PROTOCOL_SPECIFICATION.md:879-884` (`0x80D0`);
> `docs/TRUEFORCE_PROTOCOL.md:108-131` (the parameter table).

**G9. TrueForce is a separate 1 kHz stream that takes the motor over.** The
mescon driver documents it from Windows captures of the direct-drive wheels.
For the G923 its own logi-tf-sim tone confirmed the stream on a `c266`, one
owner's Windows capture showed it on the Xbox edition, and TF4ALL's captures
of the PlayStation edition agree. Everything in this entry is mescon's or
TF4ALL's, not measured here.

- **Where**: its own HID interface, vendor page `0xFFFD` usage `0xFD01`,
  report id `0x01`, 64 byte reports, on interface 2 of the PlayStation
  edition and interface 1 of the Xbox edition, the interface after the one
  with HID++. The mescon documents record endpoints `0x03` out and `0x83` in
  on the direct-drive wheels, and TF4ALL's note on its PlayStation G923
  captures names `ep3` as well.
- **How**: 68 packets of initialisation sent twice, captured from G HUB and
  replayed with only the sequence byte rewritten, then a type `0x01` packet
  every millisecond. The wheel answers the initialisation, each parameter
  upload with its current value, and G HUB waits for each answer;
  libtrueforce sends it blind and reports that this works. Each stream
  packet carries `cur`, a sixteen bit offset binary torque target, and up to
  thirteen audio samples played on top of it. By mescon's reading of the
  Windows captures, `cur` carries a TrueForce game's own force and the
  samples are Logitech's driver synthesising texture from the game's
  telemetry, because AC EVO never calls the SDK's texture functions.
- **It overrides the other force path on a G923.** mescon reports from its
  own `c266`: while a stream runs, the motor follows `cur` and stops
  answering its classic force commands, so a streamer must carry the force
  feedback in `cur`. For the Xbox edition its wiki states that on the stock
  `0x8123` path force feedback and TrueForce are mutually exclusive. One
  owner's Windows capture of the Xbox edition under Automobilista 2 shows
  its force arriving on the stream, 17597 packets against 24 HID++ commands
  of setup. TF4ALL lists Automobilista 2 among the native TrueForce titles,
  while adding that its TrueForce was "never really there", so that capture
  shows a TrueForce title's route and says nothing about a game without it.
- **One writer at a time**, which mescon measured on an RS50: two programs
  streaming at once alternate every millisecond, a 500 Hz square wave on the
  motor.
- **A latch**, which mescon observed on the direct-drive wheels and nobody
  has reported on a G923: a session killed before its teardown reaches the
  wheel leaves the next one silent until the base is power cycled.
- **Where the content comes from**: a game with TrueForce support calls
  Logitech's SDK. On Linux, mescon reports, the unmodified SDK DLLs run in
  Wine and reach the wheel through Wine's raw HID path with no G HUB at all,
  verified on an RS50, and its wiki reports the same for the Xbox G923 with
  SDK files from a G HUB install. The same wiki says the SDK route does not
  work for the PlayStation G923 and explains it by the SDK handing the
  haptics to G HUB, an explanation its other documents do not support, so
  why that edition fails is open. The raw HID route is the one this
  project's installer turns off by default in the bottle (A25). What mescon
  calls simulated TrueForce synthesises the texture from game telemetry,
  which by its reading is what Logitech's driver does too; what it cannot
  supply is a TrueForce game's own force in `cur`.

What this means here, as findings rather than a plan: a daemon that only
sends force feedback can ignore TrueForce entirely on the PlayStation
edition, since the classic path works without it, provided nothing else
streams to the wheel while it runs. A game's own TrueForce would need the
raw HID route the installer disables, which is not in reach of a
DirectInput proxy, and on the PlayStation edition even that route is
reported not to work.

> mescon `docs/TRUEFORCE_PROTOCOL.md:5` (the SDK DLLs in Wine, no G HUB),
> `:14-40` (the transport and the G923 coverage, `:24` and `:39` for the
> `c266` tone, `:28` for the Xbox capture), `:53-60`, `:72` (the sequence
> byte), `:88-131` (the initialisation), `:133-167` (the wheel's answers),
> `:169-216` (the stream, and `:192-204` on whose force and texture the
> captures carry), `:218-268` (one writer), `:335-360` (the latch);
> `sdk/README.md:121`; `mainline/hid-logitech-hidpp.c:9763-9790` (the
> stream interface follows the HID++ one, and the Xbox edition's two
> interface layout) and `:19018-19032` (the PlayStation edition's three
> interfaces); `userspace/libtrueforce/src/session.c:171-183` (the blind
> initialisation); `userspace/libtrueforce/src/tf_init_data.h` (the 68
> packets); wiki `G923.md:127-131` (the PlayStation SDK route and its
> explanation), `:197-201` (the Xbox edition's mutual exclusion) and
> `:223-232` (its SDK route); `docs/PROTOCOL_SPECIFICATION.md:2342-2348`.
> TF4ALL `src/TrueforceForAll.Core/WheelDiscovery.cs:42-49` and
> `README.md:392-411` (Automobilista 2 among the native TrueForce titles,
> and `:396-398` for the caveat).

**G10. The force direction, traced: the mixer sends a G923 the byte Linux
sends it.** A positive DirectInput force on the steering axis goes out as a
constant force byte above `0x80`, and the chain that does the same on Linux
is one a real G923 has been reported to feel correctly. Read from code, end to
end, with the one hardware report named where it comes in.

How a Wine game's force reaches a G923 on Linux:

1. **dinput** turns the effect's direction into the PID report's. A polar
   direction D becomes D minus 9000 in spherical form and has 9000 added back
   when it is written, so the PID direction is D. A one-axis cartesian
   effect, the usual form for a wheel, has its sign in the magnitude and gets
   the spherical 0, so the PID direction is 9000.
2. **winebus** declares that direction in hundredths of a degree, 0 to 35900.
   Its evdev backend maps it straight onto Linux's 0 to 0xffff with
   `* 0x800 / 1125`. Its SDL backend hands SDL D minus 9000 as a spherical
   direction, and SDL 2.30.12's Linux haptic code adds the 9000 back before
   the same scaling, so both backends give Linux the same direction. Both
   pass the constant level through unchanged but for the gain. SDL also names
   `0x4000` as the direction of a steering axis effect.
3. **new-lg4ff** multiplies the level by the sine of that direction, which is
   +1 at `0x4000`, and encodes the sum as `(level + 0x8000) >> 8`. A positive
   level is a byte above `0x80`. mescon's driver ports that encoding verbatim
   and reports constant force feeling correct in Assetto Corsa Competizione on
   a real `c266`, which is the hardware evidence for the whole chain.

This daemon takes the same DirectInput effect from the proxy, projects it
with the sine of its direction and sends `0x80 + level * 128 / 10000`. The
proxy gives a polar direction as it is, a spherical one plus 9000 as Wine
does, and a one-axis cartesian one as 9000, or 27000 when its one component is
negative (`direction_of` in `src/dll/effect.c`). For the same force the two
chains therefore send the same side of `0x80`, with one exception: Wine
ignores the sign of a one-axis cartesian direction and the proxy follows it,
as DirectInput defines it. A game that keeps the side in the magnitude, which
is the usual form, is sent the same byte by both. So the direction is no
longer a guess, though nothing here has measured it on a G923: PROBES.md's
step 4 is the check.

The conditions agree too: a DirectInput positive coefficient is the Linux
right coefficient, which new-lg4ff puts in the spring's high nibble beside the
higher edge, and a centre maps onto the eleven bit travel the same way round in
both.

> CrossOver 26.3.0 sources: `dlls/dinput/joystick_hid.c:2300-2336`
> (`convert_directions_to_spherical`, `:2316` and `:2320` for the cartesian
> and polar cases) and `:3068` (the 9000 added when the report is written);
> `dlls/winebus.sys/hid.c:618-640` (the direction's unit and range),
> `bus_udev.c:1016-1018` and `:1061`, `bus_sdl.c:665-667` and `:729-732`.
> SDL `release-2.30.12` `src/haptic/linux/SDL_syshaptic.c:654-666` (spherical
> to polar), `:690-692` (the steering axis) and `:735` (the level). new-lg4ff
> `hid-lg4ff.c:621` (the sine of the direction), `:639` (applied to the
> level) and `:566` (the byte); mescon `mainline/dd-lg4ff.c:51` and `:423`,
> wiki `G923.md:75-76`. This project's `src/t150d/mixer.c`, `project` and
> `force_byte`, and `src/dll/effect.c:600-630` (`direction_of`).

**G11. The PlayStation edition's descriptors: unnumbered sixteen bytes in
native mode, report 0x30 in PlayStation mode.** Two dumps of the joystick
interface at `046d:c266`, from two owners and two tools, agree byte for byte,
130 bytes. One joystick collection, no report id anywhere, a twelve byte
input report, and one output report: sixteen bytes on vendor page `0xff01`,
unnumbered. Decoded here with a parser of this project's own.

So the classic commands go out unnumbered, as `out_report_id` 0 has them,
and sixteen bytes long. new-lg4ff writes the seven command bytes into that
report's first field and nothing else, and the Linux HID layer sends the
whole report, so the wheel is given the command followed by nine zeros. The
daemon now pads to sixteen the same way (`out_report_len`). The T150 is not
padded, because it was measured to take its packets unpadded (A19).

At `046d:c267` every report is numbered, DualShock 4 style, and the seven
byte vendor output on page `0xff01` is report `0x30`, which is the report G2's
switch is sent as.

What this leaves of G6's question 8 is the numbered form alone, which only
the switch uses: whether macOS wants the id at the front of the buffer, as
hidapi sends it and the daemon does.

> `046d:c266`: sonik-br/lgff_wheel_adapter issue 8, a TinyUSB host's log of
> a real wheel (`serial_monitor_output_3.txt`, which also shows `bcdDevice`
> 3800 and twelve byte input reports with no id), and
> mescon/logitech-trueforce-linux-driver issue 67, an owner's
> `report_descriptor` dump through `xxd` (2026-08-19). Neither names the
> interface; the block is identified by its content, the TrueForce and HID++
> interfaces' descriptors following it in the second dump.
> `046d:c267`: the same TinyUSB logs, and `usbhid-dump` with an hid-tools
> decode in ZRtmWrJqXcjbqBLIMBYMCeUw/Logitech-G923-Linux-Kernel-Driver issue
> 2, identical, 193 bytes. new-lg4ff `hid-lg4ff.c:480-513`
> (`lg4ff_send_cmd`, which sets the first seven values of the report's
> first field).

**G12. Logitech's own G29 driver agrees on the framing and the sign.**
Logitech Gaming Software 9.02.65's DirectInput force feedback driver for the
G29, `LGJoyFrc.dll`, was disassembled for this, with the user's say so, for
interoperability; nothing of it was run, and nothing of it is in this
project. LGS predates the G923, so this is the G29, the same classic
protocol's other wheel, and not a G923.

- **Framing.** Its one HID write puts the report id in the buffer's first
  byte, then writes `OutputReportByteLength` bytes, the whole report. The id
  comes from a shared mapping whose byte nothing in the G29's path sets but
  the initialisation's 0, and every command is built at offset one with
  offset zero left 0: `00 f3 ...` to stop everything, `00 11 08 XX YY ...` for
  the force. So unnumbered and the whole report long, which is G11's
  sixteen bytes and what the daemon now sends.
- **Sign.** The summed force along X, clamped to plus or minus 127, has
  `0x80` added to it: a positive DirectInput force is a byte above `0x80`,
  `0x80 + 127 * magnitude / 10000`. That is the side G10 traced through
  Linux, and the side the mixer sends. That the G29's steering is
  DirectInput's X axis is the reading of the code, not something it states.
- **A difference.** LGS sends a constant force as kind `0x08` with two
  bytes, `11 08 XX YY`, the second `0x80` less a Y force, where new-lg4ff, and
  so this mixer, send kind `0x00` with one, `11 00 XX`. Both are in use on a
  G29, and the second is the one reported working on a G923 (G10). A total of
  zero LGS stops the slot rather than holding it at `0x80`.

> LGS 9.02.65 x64, the official `download01.logi.com` copy as archived on
> the Wayback Machine, 125871888 bytes, MD5
> `d6b42ce958780c9fa554df6524929669`, equal to the S3 ETag the archive
> recorded from Logitech's server. `LGJoyHid.inf` binds the G29's interface 0
> and names the force feedback class `LGJoyFrc.dll` serves. In
> `LGJoyFrc.dll`: the write at RVA `0x9c20` (`call [rax+0xd0]` then
> `mov [r14],al`, the id), the length from `HidP_GetCaps`'s
> `OutputReportByteLength` (`0x7da0`), the force command at `0xb2c8`, the
> `add sil,0x80` at `0xb229`, the stop of everything at `0xa362`.

**G13. The G29's own firmware: the same report, the same commands; the
G923's PlayStation edition's is not to be had.** Logitech's G HUB update
server lists the depots it installs from in a public, unauthenticated
manifest, and three of them were fetched, all wheel firmware in the clear:
the G29's, the G920's, and the G923 Xbox edition's. The firmware images are
plain ARM Cortex-M Thumb code. Disassembled here for interoperability, with
the user's say so; nothing was run or flashed, and nothing of it is in this
project.

None is the G923 PlayStation edition's, and Logitech no longer offers a
standalone updater for it. The manifests say so outright, in every one the
server still gives out, six builds from 104662 to 894862 (`ghub7` to
`ghub13` but `ghub11`, which is refused like the older names, and the
Wayback Machine has none of them): `g923_xbox` depends on a firmware depot,
`g923_xbox_dfu` and later `g923_pc_xb_dfu`, and `g923_ps4` never does. It
depends on drivers or nothing, and holds four product images and two
metadata files, the 89.6 MB of the oldest build being the same images as
PNG. Not for want of the means: the same manifests carry
`pro_racing_wheel_playstation_dfu`, firmware for another wheel's PlayStation
edition. G HUB has no firmware to give this one.

In the G29's, firmware 164.01.11, for `046d:c24f`:

- **The report.** Its native joystick descriptor declares one output
  report, no report id, sixteen bytes on vendor page `0xff00`. The G923's
  (G11) is the same shape on page `0xff01`.
- **The settings.** A byte `0xf8` first selects the settings commands, the
  second byte choosing among `01 02 03 04 07 09 0a 10 12 13 15 81`. For `81`
  the range is the third byte plus the fourth shifted eight, which is G8's
  `f8 81 LL HH`; for `12` the low five bits of the third byte are kept, which
  is G7's rev lights.

What it does not settle: anything the G923 adds, the force commands' kinds
(dispatched further on, not followed here), and whether a seven byte write
would be taken in place of the sixteen. The G923 Xbox edition's image has no
such `0xf8` dispatch, which fits it speaking HID++ (G4) and says nothing
about the PlayStation edition.

> Manifests: `updates.ghub.logitechg.com/pipeline/v2/update/ghubN/win/public/details.json`
> for N of 7, 8, 9, 10, 12 and 13, the rest answering 403,
> depots at `updates.ghub.logitechg.com/depots/<uuid>/<name>.depot`, each
> one's SHA-256 matching the manifest's. Depot `g29_dfu`, image
> `fw_u164-01-11.dfu`, SHA-256 `adc11995...3e8c8b2f` as its `dfu.json`
> states, loaded at `0x08003000`. The descriptor at image file offset
> `0x9fa5`, decoded here with a parser of this project's own; the dispatch
> at `0x08009442`, the range at `0x080094be`, the lights at `0x08009496`.

**G14. The G29's firmware on the force commands: the layouts agree, and
three things the mixer did not know.** Read in the same image as G13, as
the code runs a command and then each slot every tick. The G29, not the
G923.

- **The command.** The first byte's low nibble picks the operation from a
  table: `0`, `1` and `c` load the slot (`0` without playing it, `1` and `c`
  playing it), `2` plays and `3` stops, `4` and `5` turn the autocentre
  spring on and off, `e` sets its parameters, and `8` and `b` change a mode
  bit. The high nibble is the slots, bit 4 the first, each with nine bytes of
  state, so `f3` stops all four. The kind in byte 1 indexes two tables of
  fifteen, one to load and one to run each tick: `0` constant, `1` `b`
  spring, `3` `d` autocentre spring (sharing the spring's code), `2` `c`
  damper, `4` to `9` and `a` the timed kinds, `e` friction.
- **Constant.** Slot n takes its level from byte `2 + n`, so `11 00 XX` from
  byte 2, and nothing else in the command. Each tick a byte of `0x80` or
  more sets a direction bit with magnitude `(XX - 0x7f) * 2`, and one below
  clears it with `(0x7f - XX) * 2`, either held at 254. **Zero is `0x7f`**:
  `0x80`, which new-lg4ff sends for no force, is the smallest force there
  is, two out of 254, held for as long as the slot plays. The mixer stops
  the slot instead, as Logitech's driver stops it at a total of zero (G12).
  It keeps `0x80` as the middle of its byte otherwise, as new-lg4ff does,
  so its first negative step, `0x7f`, is no force on a G29, where its first
  positive step, `0x81`, is four out of 254.
- **Spring.** Byte 2 and byte 3 are the low and high edges' top eight bits,
  byte 5 bits 1 to 3 and 5 to 7 their low three, byte 4's low and high
  nibbles the two slopes, byte 5 bits 0 and 4 the two signs, byte 6 the
  clip: the mixer's layout (`spring()` in `mixer.c`), side for side. Below
  the low edge the force is `(edge * 32 - position) * k >> 12` with the
  direction bit the low side's sign; above the high edge, the same with the
  high side's, its sign inverted. So an ordinary spring pushes back down
  with the direction bit set, and the bit a constant byte above `0x80` sets
  is the same push. A clip of 0 is no force.
- **Damper.** Byte 2 and byte 4 are the slopes, bytes 3 and 5 the signs,
  byte 6 the clip, as the mixer sends them. **A clip of 0 or 1 is no clip
  at all**, full force, where a spring's clip of 0 is no force and one of 1
  the least. Logitech's driver
  sends the damper 1 every time, and sets its strength by the slopes alone.
  The mixer sends neither: a clip of 0 stops the slot, and one of 1 goes out
  as 2.
- **The slopes are not linear.** The four bit slope indexes a table. The
  spring's runs 32, 48, 64 to 128 in steps of 16, then 160 to 320 in 32s,
  then 384, 448, 512: index 0 is the weakest real spring, as the mixer
  assumes, and index 7 is 31 percent of full where sixteenths say half. The
  damper's runs 0, 1000, 2000, 3000, 4500, 6000, 8000, 10000, then 15000 to
  45000 in 5000s, then 65500: index 0 is none, and index 8 is 23 percent.
  new-lg4ff maps a coefficient onto the index linearly, as the mixer does,
  and so does Logitech's own driver (G12's `LGJoyFrc.dll`, which sends each
  side `MulDiv(|coefficient|, 15, 10000)` for both kinds), so the curve is
  taken as the feel the firmware means a linear index to have. **The mixer
  stays linear**, the user's decision of 2026-12-10, for a G923 that feels
  as it does under Logitech's software. Its steps differ from that driver's
  by at most one for the damper and two for the spring: it truncates
  sixteenths where the driver rounds fifteenths, and like new-lg4ff it
  gives the spring's weakest step to a sixteenth, dropping one, where the
  driver sends a coefficient of 0 as step 0.

What it leaves open is what matters most: whether the G923's firmware has
the same zero, clip rule and tables. Its PlayStation edition's image is not
to be had (G13). And which way the rim turns for the direction bit is the
motor's business, below anything read here; the spring only says the bit
means the same for every kind.

> `fw_u164-01-11.dfu` as in G13. The operation table at `0x08009790`, the
> load handlers at `0x0800d5dc` and the tick handlers at `0x0800d5a0`; the
> constant's load at `0x0800868c` and tick at `0x08008888`, the conditions'
> load at `0x08008474` and decode at `0x08008b08`, the spring's tick at
> `0x08008d64`, the damper's at `0x08008558` with its clip test at
> `0x080085c8`, the slope tables at `0x0800d540` and `+0x20`.

**G15. The G29: the G923's PlayStation edition's protocol, behind another
switch.** The daemon drives a G29 now, through the same host mixer, the same
classic commands and the same sixteen byte report as the G923 (G3, G8, G13,
G14). What differs is how it is found and switched, and that is all read
from new-lg4ff and the G29's firmware; no G29 has been near any of it.

- **Where it comes up.** new-lg4ff supports a G29 only with the switch on
  its base at PS3, and switches it automatically only from `046d:c294`, the
  old Driving Force id, which other Logitech wheels share in their
  compatibility modes. Its native id is `046d:c24f`. What id the PS4
  position gives is in nothing read here, so that position is not handled.
- **How it is told.** At `c294` a wheel is a G29 when its release number,
  the device descriptor's `bcdDevice`, matches `0x1350` under the mask
  `0xfff8` or `0x8900` under `0xff00`. Anything else there is left alone:
  the G923's `0x38xx`, the G27's `0x1230`, a plain Driving Force. On a Mac
  the daemon reads it as the HID device's `VersionNumber`. That this is
  `bcdDevice` is not stated by any Apple source read here; it is how Wine
  takes it, which gives the same field the HID property on its IOHID
  backend and the USB device's release number on its Xbox 360 one, and how
  SDL takes it for its device GUIDs.
- **How it is switched.** Two commands on the output report, one after the
  other: `f8 0a 00 00 00 00 00`, so the wheel returns to its compatibility
  mode after a USB reset, then `f8 09 05 01 01 00 00`, the switch, after
  which it re-enumerates at `c24f`. The G29's firmware has four joystick
  descriptors besides its native one, for its compatibility modes, and
  every one declares a single unnumbered seven byte output report on page
  `0xff00`, so each command is one whole report, sent with no id byte in
  front. Its settings handler takes `f8 09`, branching on the third byte
  (G13).
- **Its bounds.** 40 to 900 degrees, as new-lg4ff gives it, the same range
  command and the same centring spring as the G923's.

> new-lg4ff `hid-lg4ff.c:252-253` (the G29's range), `:327-340` (its two
> release patterns), `:351-352` (the order they are tried in),
> `:392-396` (`lg4ff_mode_switch_ext09_g29`), `:498-514` (`lg4ff_send_cmd`,
> the report's first field), `:2209-2240` (`lg4ff_handle_multimode_wheel`,
> switching only from `c294`), `:2386-2396` (the centring spring, the same
> for every wheel but the Formula Force EX); `README.md:18` ("switch in PS3
> mode"). The firmware's descriptors at image file offsets `0xa074`,
> `0xa134`, `0xa1de` and `0xa28c`, decoded here as G13's. Apple
> IOHIDFamily `IOHIDDeviceKeys.h` (`kIOHIDVersionNumberKey`); CrossOver
> 26.3.0's winebus `bus_iohid.c:286` and `bus_xbox360.c:546-547`; SDL
> 2.30.12 `SDL_iokitjoystick.c:475`.

**G16. The rev lights: what lights them, and where the revs come from.**
Both classic wheels take G7's `f8 12 MM`, and new-lg4ff names the five bits
`RPM1` to `RPM5` from bit 0 up and fills its own level meter on them as 1,
3, 7, 15 and 31, so the strip fills from bit 0. Read from code, and not
confirmed on a G923 or a G29. The hard part is the revs, because DirectInput
has no call for a wheel's lights and so no game can say them the way it says
a force.

- **An Escape, measured in one game.** mescon's dinput8 proxy logged
  Assetto Corsa EVO calling `IDirectInputDevice8::Escape` on an RS50 at 187
  calls a second, command 0, twenty bytes: the block's size (20), a type
  (always 1), then three floats, the engine's revs, the revs where the
  dash's first shift light comes on and the redline, the last two checked
  against the in-game dash. The game sends it with Logitech's SDK not loaded
  at all, so it is the game's own call rather than anything the SDK makes.
  On Windows DirectInput hands it to Logitech's force feedback driver; Wine
  answers `DI_OK` and drops it. So it reaches this project's proxy on every
  call, which used to pass it to Wine and nothing else, and now reads it on
  the way. That EVO sends it to a G923 or a G29 as it does to an RS50, and
  that any other title sends it, is not measured anywhere; what Assetto
  Corsa and Competizione send is not known either, which is why the
  proxy's log records the first escapes of any other shape it sees.
- **Shared memory, for Assetto Corsa and Competizione.** Both publish
  `Local\acpmf_physics` and `Local\acpmf_static`. `rpms` is the sixth field
  of the first, at offset 20, after `packetId`, which counts physics steps.
  `maxRpm` is at offset 412 of the second, behind two `wchar_t[15]`, two
  ints, five `wchar_t[33]` and an int and two floats, packed to four, and is
  where it is only if the game wrote 16-bit characters: so the block is
  read only when it opens with two printable UTF-16 units, its version
  string. `src/lib/revs.c` declares both structs and the compiler checks
  the two offsets. The field order agrees in mescon's decoder and in the MIT
  licensed mdjarv/assettocorsasharedmemory. That Competizione keeps the same
  names and offsets is mescon's statement, not checked here against Kunos's
  documentation for it. Neither names a first light. EVO renamed its blocks
  and moved its redline, and is not read from shared memory here: its
  Escape is.
- **What the daemon makes of them, chosen without hardware.** The first
  LED where the strip starts, one more at each quarter of the way to the
  redline and all five at it. Where it starts is `-l`: a
  bar, the default, from half the redline whatever the game says, which
  keeps an idling engine dark; shift lights from the game's own first
  light, or from 85% of the redline with no first light, which is every
  Assetto Corsa reading. With `-f` the full strip flashes, 100 ms on and
  100 ms off, for as long as the revs are at the redline, and through dips
  below it of less than two flashes, which is an engine on its limiter. All three numbers
  are choices, not anything a game or Logitech publishes.
- **How the proxy reads them, chosen without hardware.** On a thread of
  its own, started only for a G923 or a G29, every 20 ms, preferring an
  Escape seen in the last half second, and taking the shared memory as
  stale once its packet counter has not moved for half a second, which a
  paused game also does. It says the revs to the daemon when they have
  moved by a 256th of the redline, no more often than every 40 ms, and once
  a second regardless, so a wheel that lost them gets them back. The revs
  share the game's connection and its lock, and a strip of five has no use
  for every rpm; a bar's lights come on at whole eighths of the redline,
  which are steps, so none comes on late.

> mescon `docs/DINPUT_ESCAPE.md:20` (RS50 in AC EVO, 2026-08-11), `:58-83`
> (the escape, its rate, the dash checks, sent with no SDK loaded, and
> Wine's `DI_OK`), `:86-102` (Logitech's driver as its Windows destination),
> `:397-415` (command 5, the range, on a G923 Xbox edition);
> `tools/dinput8-escape-proxy.cpp:1510-1530` (the decode, command 0 and 20
> bytes). mescon `crates/logi-tf-relay/src/assettocorsa.rs:84-92` (the
> shared names for Competizione), `:95-108` and `:144` (the names and offsets),
> `:168-176` (the UTF-16 guard), `:102` (EVO's renamed block). mdjarv
> `Physics.cs:28-38` and `StaticInfo.cs:20-48` (the field order, `Pack = 4`
> and `CharSet.Unicode`). new-lg4ff `hid-lg4ff.c:2044-2062`
> (`lg4ff_set_leds`), `:936-960` (the level meter's fill), `:2143` (the
> `RPM` names).

**G17. The pedals: the clutch of a G923 and a G29 is where a T150 has its
brake.** `T150_PEDALS` worked on Y and Z whichever wheel was wrapped (A44).
On these two that is the clutch and the accelerator, so `swap` exchanged
those, and `invert` turned both round and left the brake as it was. It takes
the accelerator and the brake now. All of this is read from descriptors and
source; no wheel has confirmed it.

- **What the wheels declare.** X for the steering in two bytes, then Z, Rz
  and Y in one byte each, the same on both. They are the accelerator, the
  brake and the clutch: the mescon driver names them so on a G923, and
  new-lg4ff joins the same bytes on both wheels when it combines pedals.
- **Where they land in a bottle.** The accelerator is Z, offset 8, and the
  clutch Y, offset 4, by either route in. The brake depends on the route.
  SDL sorts a device's axes by usage and Wine calls them X, Y, Z and Rx by
  number, which is how A43 found a T150's, so through SDL it is Rx, offset
  12. Straight from HID, Wine's DirectInput keeps the usage, so it is Rz,
  offset 20. The proxy asks which of the two is there, and with neither it
  touches nothing. By the same reading a T150 straight from HID has its
  accelerator on Rz, where the proxy does not look, so there its corrections
  stay off.
- **Neither gives the layout a game expects of these wheels.** On Windows,
  programs written against Logitech's SDK read the accelerator on Y, the
  brake on Rz and the clutch on the first slider. In a bottle a game's own
  profile for either wheel would find the clutch where it expects the
  accelerator, and no slider at all. Binding the pedals by pressing them gets
  round that, and G19's layout is for a game where that is no use. The walk
  in `probe_dinput` would name the axis each pedal moves, but the probe takes
  nothing but a T150.

> The G923's descriptor from two owners at `046d:c266`: issue 67 of mescon's
> logitech-trueforce-linux-driver, and issue 8 of sonik-br's
> lgff_wheel_adapter, `serial_monitor_output_3.txt`. The G29's from G13's
> image, file offset `0x9fa5`. mescon
> `crates/logi-wheel-core/src/evtest.rs:412-428` (the pedals by name, the
> accelerator and the brake reported there as confirmed on hardware).
> new-lg4ff `hid-lg4ff.c:1215-1248` and `README.md:204-207`. SDL 2.30.12
> `SDL_iokitjoystick.c:383-400`. CrossOver 26.3.0's winebus
> `bus_sdl.c:262-296` and dinput `joystick_hid.c:529-574`. The layout on
> Windows: the Logitech plugin in CARLA, `LogitechWheelInputDevice.cpp:113-123`,
> read in OpenHUTB/hutb.

**G18. The brake: no force setting was found on a G923, and G HUB's slider
would not make its pedal lighter.** So `T150_BRAKE` and the menu's *Brake* row
do it in the proxy. Read from other projects and from source; no wheel has
been tried with it.

- **On the wheel.** The mescon scan of `c266` finds no `0x8134`, the page an
  RS50 keeps its brake force in. It does find `0x80A3`, the legacy response
  curve. OpenGHub's author reads two numbers from it for each of four axes,
  X, Y, Z and Rz, `(100, 50)` as it comes, and can set both up to 100. On a
  PlayStation edition the wheel kept what was set and its report did not
  change. That was at `046d:c267`. The daemon runs the wheel at `c266`, where
  no test of it was found, and a direct-drive wheel sends nothing while an
  axis is held still, so a pedal held through a change may prove nothing.
- **G HUB's slider.** Its curve, as captured from an RS50's steering, is a
  cubic Bezier from (0, 0) to (1, 1) with the control points (1-s, s) and
  (s, 1-s), where s is the slider over 100. That is the same on both sides of
  the middle, so half the travel stays half wherever the slider is, and full
  stays the end of the travel. It changes how braking builds up and not how
  far the pedal has to go. OpenGHub describes G HUB's pedal panel with a dead
  zone at both ends as well, and one at the pressed end would do what
  `T150_BRAKE` does.
- **What the proxy does.** At 70 the brake reads fully pressed at 70% of its
  travel and in proportion before that. It counts from the top of the range,
  where a released pedal rests: measured on a T150 (A37), reported for a G923
  and a G29. It comes before the pedal corrections, and like them it works
  only in the two stock data formats. It needs the brake alone, so it works on
  a T150 straight from HID too, where the corrections stay off (G17). A G923
  and a G29 send a pedal in 256 steps, so at 60 all of the braking is in about
  150 of them.

> mescon `docs/FEATURE_MATRIX.md:34-53` (the scan),
> `docs/PROTOCOL_SPECIFICATION.md:572-589` (`0x8134`) and `:873-876` (nothing
> sent while an axis is still), `docs/SYSFS_API.md:1608` (a G923's pedals at
> 255 released and 0 pressed), `mainline/hid-logitech-hidpp.c:10998-11019`
> (the slider's curve and its capture). OpenGHub, Slyvan25/OpenGHub,
> `docs/wheels.md:54-63` and `:72-75` (the pedal panel). new-lg4ff pull
> request 146 (a G29's pedals at rest, by what inverting them gives).

**G19. The layout on Windows, and the choice that gives it in a bottle.** A
game's own profile for a wheel looks for each pedal on the axis Windows has
it on. `T150_PEDALS=windows`, the menu's *Windows layout*, puts them there.
The layouts come from what games and tools ship; no wheel has been tried
with it.

- **A G29.** The accelerator on Y, the brake on Rz and the clutch on the
  first slider. American Truck Simulator's own presets have them on `y`,
  `rz` and `sl1`, and count sliders from one. Content Manager's file for the
  wheel has them at 1, 5 and 6. A cabinet tool's list from a PC with G HUB
  has an object called Accelerator at offset 4, one called Brake at 20 and
  the clutch at 24. G17's plugin reads the same three. The wheel itself
  declares Z, Rz and Y, so the renaming is Logitech's driver's. A G25 and a
  G27 have the clutch on the second slider.
- **A G923.** Taken to be the same as a G29's. It declares its pedals in the
  same bytes (G17) and is read through the same SDK. RetroBat's mapping for
  TeknoParrot has it on Y and Rz too, but so does its entry for a wheel it does
  not know, so that says little.
- **A T150.** The brake on Y, the accelerator on Rz and a third pedal on the
  slider, as its descriptor has them (A37). This is the least certain of the
  three. The one usable source that names the wheel's DirectInput axes is
  Content Manager's file. It had this layout for two weeks in 2018, and since
  then the accelerator on the slider and the clutch on Rz, changed by the same
  contributor with no reason given. If that is right, the accelerator is on
  the wrong axis here.
  - For the layout chosen: Content Manager has it for a T300RS and a T500RS,
    and Rewired's raw input map of a T300RS has the same axes, so that wheel
    has them under the same names in both.
  - Rewired's map of the T150 has these axes too, but only for raw input, and
    for a G27 that is not what DirectInput has.
  - RetroBat has the accelerator on Y and the brake on Z for all nine of its
    Thrustmaster wheels, the T300RS and the T500RS among them, and says some
    of its profiles were never tried on the wheel. It is left out.
  - The rest have the brake on Y, so nothing shows the vendor's driver
    relabelling it, as A37 had it.
- **How the proxy does it.** No value is moved. A game's data format says by
  name which axis it wants at each offset, so the proxy passes it on with the
  names the bottle has, and DirectInput puts each pedal in its place: in the
  state, in the events and for a property set by offset, in a format of the
  game's own as well. The axes are listed under their Windows names too, for
  a game that looks for an axis before it reads one, as that simulator's
  `<1>.y?0` does. Their numbers stay the bottle's, for a game hands those
  back to name the same axis. A name the wheel has only in a bottle, such as
  Z, finds nothing.
- **What was checked.** The proxy over the DirectInput of Wine 11.0, whose
  `device.c` and `joystick_hid.c` are the ones in CrossOver 26.3.0, with a
  stand-in for each of the three wheels by each route in: the state, the
  events, ranges and dead zones set by offset, and the names, in both stock
  formats and in one of a game's own. That is neither a wheel nor a game.

> IDeserveToBeWrited/defATS at 8c4bb6a, `def/def/default_input_setup.sii`,
> `:503-545` and `:1037-1047` (a G29's), `:586-597` and `:1059-1069` (a
> G27's). gro-ove/actools-data, `Controllers/`: `C24F046D`, `C29B046D`,
> `C299046D`, `B66E044F` and `B65E044F`, and `B677044F` at d090b75 and at
> a6333be, the T150 before and after. jlvandusen/ZStudio-ArcadeMaster at
> e7d7014, `tools/wheelmap/profiles/G29.json`, marked unconfirmed for nobody
> pressed a pedal. MaturuturuStudios/Drop at fd269b0, Rewired's
> `ThrustMasterT150.asset`, `ThrustmasterT300RS_PS3.asset` and
> `LogitechG27.asset`; the axis numbers are read off its DualShock 4 and
> Extreme 3D Pro. RetroBat-Official/retrobat at fa66f68,
> `system/resources/inputmapping/wheels/teknoparrot_wheels.yml`. CrossOver
> 26.3.0's dinput, `device.c:231-310` and `:792-812`.
