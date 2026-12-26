# Phase 0: the measurements

Nothing else in this repository was worth writing until these questions were
answered on real hardware. On a T150 they all are now, and this file is the
procedure for rerunning one when something changes. Still open are the effects
nobody has felt on a T150, which the README lists, telling the square from the
triangle, at the end of question 5, and what the two Logitech wheels have to
show, which has a section for each.

**The questions that decide the project are answered yes.** The wheel obeys
settings sent through `IOHIDDeviceSetReport`, unprivileged and without taking
the device from CrossOver, and it renders force feedback the same way once
`42 04` has opened its input. This project's own code does both, for a real
game too, which is questions 6b, 7 and 8.
[What is already settled](#what-is-already-settled) lists the answers, so
nothing here has to be run twice.

**Do them in this order.** The wheel rests holding a full autocenter, which
makes it feel locked and made question 4 unanswerable for six sessions: a
wheel that cannot turn cannot show a spring being applied. Release it with
`-a 0` before judging anything, and never with `-A`, which does nothing. The
mode switch is likewise a precondition rather than a follow-up.

Build them first. On the Mac:

```sh
make probes tools daemon
```

or take them from the `macos` artifact of the `build` workflow, or from a
release.

Run everything as your normal user first. Only add `sudo` where a step says
to, and only after the unprivileged run has been recorded.

The command blocks below carry no inline `# comments`, deliberately. macOS's
zsh does not treat `#` as a comment when a line is pasted interactively, so a
trailing comment arrives as arguments, and every tool here rejects unexpected
arguments by printing its usage and exiting without touching the device. A
whole session can look like it ran and have done nothing.

Watch for `no HID node matches` too. `probe_setreport` defaults to the T150's
firmware product id `044f:b677`, so against a wheel still in boot mode, or
against a different model, every run does nothing until `-p` names the id
that `probe_hid` actually reported.

## Before you start

**Put the wheel's switch in the PS3 position before plugging it in.** The
T150 has a physical selector and it decides which device macOS sees. In the
PS3 position the wheel is `044f:b65d`, the shared boot identity, and the mode
switch in question 2 takes it to `044f:b677` where everything in
[PROTOCOL.md](PROTOCOL.md) applies. In the PS4 position it is `044f:b66d`
instead, a DualShock 4 shaped device with a different descriptor and a
different protocol, and nothing here applies to it: `probe_setreport` will
match no node at all. See RESEARCH.md A4.

PS4 mode looks attractive because it needs no mode switch and its force
feedback is better documented than the T150's. It was investigated and
rejected: the steering and pedals are buried in a 54-byte vendor blob that
nothing decodes without replacing the report descriptor, which a kernel
driver may do and this project may not. RESEARCH.md D7 has the evidence.

**Watch the wheel start up.** A healthy T150 sweeps counterclockwise, then
clockwise, then back to centre as soon as it has mains power. If it does not,
Thrustmaster attributes that to power: use a wall outlet directly rather than
a strip or extension, and a USB port on the machine rather than a hub. A
wheel that has not swept has not learned its end stops and nothing below
means anything on one.

**A wheel that sweeps and is then rigid is normal and is not a fault.** The
autocenter is active whenever no application has the wheel's input open, so a
T150 sitting on a macOS desktop holds itself by design. `probe_setreport -a 0`
releases it. Do that before judging anything else, and do not use `-A`, which
is a different flag and does nothing here. RESEARCH.md A15 and A19.

Three more things on macOS 26 will otherwise waste a run:

- **Approve the accessory.** On an Apple Silicon laptop, new USB accessories
  need approval before they connect at all. If the wheel appears nowhere, look
  in System Settings, Privacy and Security, Accessories. Desktop Macs have no
  such pane and are unaffected.
- **Be the console user.** `setReport` is gated on
  `kIOClientPrivilegeConsoleUser`, so it fails from an SSH session, from the
  login window, and from a fast-user-switched session. Sit at the machine.
- **No sandbox.** These tools are not sandboxed and must not become so:
  App Sandbox breaks IOKit HID access silently.

## What is already settled

Measured on a T150 on macOS 26, so these do not need redoing. Full detail in
[RESEARCH.md](RESEARCH.md) A4 to A11 and A15 to A32.

| | |
| --- | --- |
| The switch position decides the device | PS3 gives `044f:b65d`, PS4 gives `044f:b66d` and is out of scope |
| The wheel identifies itself as a T150 | model `0x03`, attachment `0x06` |
| Endpoint 0 needs no privilege at all | both the model query and the mode switch itself succeeded as an ordinary user |
| The mode switch lands | the wheel re-runs its boot sequence and comes back at `b677` |
| Firmware mode is a joystick | usage `0x04`, `MaxOutputReportSize` **15**, where boot mode was usage `0x05` and 8 |
| No node carries `ProtectedAccess` | so the restricted-device path in A2 does not apply |
| CrossOver does not seize the wheel | writes still returned success with a game running |
| The wheel is not broken | it performs its startup calibration sweep whenever it has mains power |
| It rests rigid until told otherwise | the autocenter is active whenever no application has the wheel's input open, which on macOS is until the daemon opens it |
| **`IOHIDDeviceSetReport` moves the wheel** | unprivileged, no capture, `40 03 64 00` holds it and `40 03 00 00` frees it |
| **The interrupt OUT pipe moves it too** | the same bytes through `probe_intr`, so both transports reach the firmware |
| The wheel puts all thirteen buttons on the wire | `probe_intr -R`, and the change mask matches the report descriptor field for field |
| **Force feedback works** | with `42 04` ahead of it to open the wheel's input, on either pipe. Without it nothing renders at all |
| The open outlives its sender | `42 04` persists across process exits and capture cycles until something sends `42 00`, so every sequence that opens must close (A30) |

**What made this look hopeless for six sessions** was `-A`. The autocenter
enable flag decides only whether the effect survives an application opening
the wheel's input; the effect is active whenever nothing has it open. So `-A`
was always a no-op and every "the firmware ignores us" conclusion drawn from
it was wrong, on both pipes. Only the force, `40 03`, releases the wheel.

RESEARCH.md C7 predicted that the HID path could not work. It is **measured
false for this wheel**, and A19 is the measurement.

## The order to run these in

Each of these is a rerun now, worth the time only when something it depends on
has changed. Test 13 spent most of a session re-proving what was already
proven.

1. **Question 1**, what macOS publishes. Always.
2. **Question 2**, the mode switch, if question 1 found `B65D`. `t150boot`,
   one command, no root.
3. **The input path**, solved in test 16 with `SDL_JOYSTICK_HIDAPI=0` in
   the bottle's environment, which belongs in `cxbottle.conf` so it
   cannot be forgotten. RESEARCH.md A35, B10 and B11 if it regresses.
4. **Question 7**, the daemon on its own backend, which is the precondition
   for question 8.
5. **Question 8**, a game reaching the wheel. **Answered: Assetto Corsa
   drives the wheel through the whole chain.** Kept as the procedure for
   any other game, and the cheapest form of it is now the daemon's own log
   rather than the probe: `crossover-wheeld -v` prints `client connected from
   port N` when a proxy reaches it, which needs no bottle setup and cannot be
   spoiled by a launcher.
6. **Question 6**, the buttons on the wire, if the input cleanup work
   needs it reproduced.

The rest are answered and are kept as rerun procedures. Question 6b, the
shipped tools, all outcomes now observed; question 4, the HID path, on a
new machine or after a macOS update; question 3, the interrupt OUT
cross-check, only if the HID path ever stops working; question 5, the force
feedback packets, after any change to `src/lib/encode.c`, plus its one open
item, telling `0x4020` and `0x4021` apart.

Questions 3 and 4 send the same bytes down different pipes, and both work.
Keeping both is what made question 5 interpretable when it was failing: an
effect that moves nothing on either pipe is a layout problem rather than a
transport one. It turned out to be neither, and to be a missing open.

---

## Question 1: is the wheel already in firmware mode?

The T-series enumerates at the shared boot product id `044F:B65D` and only
reveals its real personality after a vendor control transfer flips it to
`044F:B677`. If your wheel is already at `B677` when you plug it in, the
control transfer is not needed at all and question 2 can be skipped.

```sh
system_profiler SPUSBDataType | grep -A5 -i thrustmaster
./build/bin/probe_hid -o .
```

`probe_hid` never opens a device, so it cannot disturb anything and cannot
raise a privacy prompt. Record:

- the product id, `B65D` or `B677`,
- how many HID nodes appear for the one wheel,
- each node's usage page and usage,
- each node's `MaxOutputReportSize`,
- whether `ProtectedAccess` is present on any node.

The node count matters. If the joystick collection and the vendor collection
land on separate `IOHIDDevice` nodes, the daemon has to open the vendor node
for output while CrossOver keeps reading the joystick node. The `.bin`
descriptor dumps written by `-o .` can be parsed offline on Linux with
`hid-tools` and belong in the bug report if anything looks unexpected.

## Question 2: can the wheel be switched to firmware mode?

**Use `t150boot`, which is the shipped tool for this:**

```sh
./build/bin/t150boot
attachment 0x06, model 0x03  T150
switched, the wheel is at 0xb677
```

No `sudo`. It waits for the wheel to reappear at its firmware id before
saying it worked, because the switch transfer's own result cannot say: the
wheel leaves the bus before it completes. It exits 0 when nothing is at the
boot id too, so it is safe to run on every plug-in, and it refuses a wheel
whose model byte is not the T150's rather than sending it another model's
value.

The probe route is the fallback. `probe_intr -I` does the same two transfers
and also sends the five initialisation packets the Linux driver puts on the
interrupt OUT pipe first, which needs the device captured and therefore root:

```sh
sudo ./build/bin/probe_intr -I
./build/bin/probe_hid -o .
```

**Those five packets look unnecessary.** They were adopted to explain a
wheel that came back from the switch apparently blocked, and that turned out
to be the autocenter holding at full strength. Test 13 then switched with
`t150boot` alone, no initialisation packets, and everything afterward
worked: settings, force feedback, buttons on the wire. If a wheel misbehaves
after `t150boot`, try `crossover-wheelctl autocenter 0` before reaching for
`-I`.

`probe_ep0` remains the tool for asking what a wheel is without touching it,
and `t150boot -n` does the same. Its `-w` switch is the same pair of
transfers `t150boot` sends, minus the wait for the wheel to come back, so
there is no reason left to run it; what it established, that the transfers
need no privilege and that `kIOReturnNotResponding` from the switch is the
expected answer rather than a failure, is in the settled table, in
RESEARCH.md A6, and built into `t150boot`.

## Question 3: does the wheel listen on the interrupt OUT pipe?

**The cross-check on question 4, not a replacement for it.** RESEARCH.md C7
predicted that Thrustmaster firmware acknowledges the control SET_REPORT pipe
and ignores it, and that the pipe it listens to is interrupt OUT. Measured
false for this wheel: both pipes work. Keeping this question is still worth
it, because two independent transports agreeing is what makes a force
feedback failure interpretable. `probe_intr` writes on interrupt OUT.

Reaching that pipe means capturing the wheel from macOS, so this one **needs
root**, unlike everything else here. It captures, writes, and hands the wheel
straight back.

```sh
sudo ./build/bin/probe_intr -a 0
```

That sets the autocenter force to zero, which is what actually frees a
gripped wheel. **Not `-A`**: `0x04` only decides whether the autocenter
survives an application opening the input, and while nothing has it open the
autocenter is always on and the flag changes nothing. This has been measured
both ways. A wheel that becomes turnable has proven the pipe; one that does
not has a layout problem rather than a transport one.

Its packets come from `src/lib/encode.c`, the same encoders the daemon uses,
so whatever this proves about the wheel it proves about them too. The
settings sweep that used to follow here is question 6b now:
`crossover-wheelctl` sends the same bytes with no root and no capture, so
running them through a captured device answers nothing extra.

If it is killed between the capture and the release, the wheel stays gone
from macOS until it is unplugged and replugged. That is the cost of this
route, and it is why it can configure a wheel but cannot drive effects during
a game: holding the pipe means owning the device, and CrossOver cannot read a
wheel this tool owns.

## Question 4: does an unprivileged SetReport move the wheel?

**Answered: yes, and it decided the project.** The wheel obeys an
unprivileged `IOHIDDeviceSetReport` with the device left to macOS, which is
E1 answered and the transport the daemon uses. RESEARCH.md A19. Three
commands rerun it on a new machine or a new macOS.

**Establish the baseline first.** Unplug the wheel, plug it back in, do
question 2, and before sending a single byte turn the wheel by hand and note
what you feel. A freshly plugged wheel holds a full autocenter and feels
locked; that is normal. Without a before there is no after: a wheel obeying
perfectly and a wheel ignoring everything are both immovable, which is
exactly how a whole session was once lost.

```sh
./build/bin/probe_setreport -a 0
./build/bin/probe_setreport
./build/bin/probe_setreport -a 0
```

Expect free, then hard to turn, then free. The autocenter is used rather
than the rotation range because its effect is unmistakable and immediate,
with no need to hunt for the end stops.

**A success return is not the answer.** macOS can accept a report the
firmware then ignores; what settles a run is whether the wheel physically
changed. The framing this sends, report id 0 and the payload raw, is the one
the wheel was measured obeying. The declared id `0x0A` report in the
descriptor is a red herring, and `probe_setreport` keeps `-i`, `-P` and `-n`
for a wheel that ever behaves differently.

## Question 5: does the force feedback protocol work too?

**Answered: it works, and `42 04` was the missing packet.** The same upload
moves the wheel with the open ahead of it and does nothing without, on either
pipe, replicated across two sessions and four runs, and test 13 played the
periodic through the HID pipe as well. RESEARCH.md A28, A29 and A31.

What follows is the procedure that established it. It is worth rerunning
after any change to `src/lib/encode.c`, because it is the only thing that
checks those bytes against hardware rather than against golden vectors.

**The open is not optional, and it outlives the tool that sends it.** On macOS
nothing opens the wheel's input but the daemon and a probe told to, so `42 04`
has to lead every sequence here.
It is not undone by the tool exiting, by the device being captured and
released, or by another process opening and closing the wheel's HID node:
only `42 00` ends it, which is why every run here has to finish with the
cleanup block below. Test 13 left a periodic playing for half a session because
nothing sent the close. RESEARCH.md A28 and A30. `probe_intr -O` sends the
open on its own and `-C` the close.

An effect uploads as three packets that correlate through slot keys, then a
fourth starts it. `-x` is repeatable and every packet goes out on one open
handle.

**On the HID path**, no root. The open, the autocenter cleared, the gain set,
then slot 0, a constant force at half level, endless:

```sh
./build/bin/probe_setreport \
    -x "42 04" \
    -x "40 03 00 00" \
    -x "43 60" \
    -x "02 1c 00 00 00 00 00 00 00" \
    -x "03 0e 00 20" \
    -x "01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00" \
    -x "41 00 41 01"
```

**On the interrupt OUT pipe, holding the wheel and hands off.** `-H` keeps
the session open for fifteen seconds and reads the IN pipe while it waits, so
the wheel's own reports show it moving. `-N 32` pads every packet to the
endpoint size, which is what the T300RS driver does. **Take your hands off
the wheel while it runs**: an idle T150 sends about four reports a second and
never changes them, so anything that moves is the wheel moving itself:

```sh
sudo ./build/bin/probe_intr -N 32 -H 15 \
    -x "42 04" \
    -x "40 03 00 00" \
    -x "43 60" \
    -x "02 1c 00 00 00 00 00 00 00" \
    -x "03 0e 00 20" \
    -x "01 00 00 40 ff ff 00 00 00 0e 00 1c 00 00 00" \
    -x "41 00 41 01"
```

The `43 60` is the gain. Without it the effect may render at whatever gain
the wheel powers up with, and nothing has established what that is, so a
silent wheel would be ambiguous.

The level byte is `0x20`, half of the `0x40` a full constant is sent as, where
a periodic goes up to `0x7f`. Thrustmaster's own driver halves a constant on
this model, so `T150_FF_LEVEL_MAX` stays at `0x40` even if `0x7f` feels
stronger (RESEARCH.md A40).

**Hold the wheel or keep a hand on the plug.** A constant force with no
duration limit does not stop on its own, and it does not stop when the tool
exits either, because the open persists. That includes the `-H` form: the
release hands the wheel back with the effect still rendering.

**Leave the wheel safe when you are done.** Stop the effect and close the
input, one line, no root:

```sh
./build/bin/probe_setreport -x "41 00 00 01" -x "42 05" -x "42 05" -x "42 00"
```

The `42 05` pair is what the vendor driver sends before a close (A26); a bare
`42 00` has also worked. And if the effect drove the wheel into its end
stops, its idea of straight ahead has probably moved with it: it will centre
itself somewhere that is visibly not centre. Unplug it from USB, plug it
back and let it run its sweep; that is the recalibration. RESEARCH.md A32.

**Two corrections are folded into the blocks above.** `42 04` opens the
wheel's input, which no run before ever sent, and `ff_first` is nine bytes
rather than eleven: Thrustmaster's own driver ends it at `fade_level`, and
only a condition carries the two extra `46 54` bytes. RESEARCH.md A26 and A27.


If everything above is silent, the remaining unknowns are in the effect
payloads rather than the packet shapes, since A27 confirmed every shape
against Thrustmaster's own driver. The vendor captures are the place to
look, recovered from the driver repository's git history:

```sh
git clone https://github.com/scarburato/t150_driver.git
cd t150_driver
git show $(git log --all --format=%h --diff-filter=A \
    -- traffic/ffb/windows/constant0.pcapng | head -1):traffic/ffb/windows/constant0.pcapng \
    > windows_constant0.pcapng
tshark -r windows_constant0.pcapng -Y usb.capdata -T fields -e usb.capdata
```

### While you are here: the two missing waveforms

**Answered by test 15.** `0x4021` oscillates smoothly, so it is a real
waveform and by feel not a square; `0x4025` renders nothing, measured the
strong way, by being uploaded over a playing effect and stopping it. What
remains is telling `0x4020` and `0x4021` apart, which needs the two played
back to back and compared by feel. Neither is a downgrade any more: A40 took
both codes from Thrustmaster's own effect type table, which is also what
settled `0x4025` as being off the end of that table rather than a waveform.
RESEARCH.md A34 and A40.

The type code lives in the commit packet, the fifteen-byte one starting
`01 00`. Its third and fourth bytes are the code, little endian: `20 40` is
`0x4020`. One second period, half magnitude:

```sh
./build/bin/probe_setreport \
    -x "42 04" \
    -x "40 03 00 00" \
    -x "43 60" \
    -x "02 1c 00 00 00 00 00 00 00" \
    -x "04 0e 00 40 00 00 e8 03" \
    -x "01 00 20 40 ff ff 00 00 00 0e 00 1c 00 00 00" \
    -x "41 00 41 01"
```

Feel it, then stop it:

```sh
./build/bin/probe_setreport -x "41 00 00 01"
```

For the remaining comparison, run it once with `20 40` and once with
`21 40` as those two bytes, changing nothing else and stopping each one.
By the vendor's table the first is the square, which holds one way and then
the other, and the second the triangle, which sweeps steadily between the two.
The same shape twice would mean the table was misread. When you are done,
close the input with the cleanup line above, and remember the wheel may need a
replug before its centre can be trusted.

---

## Question 6: do the wheel's buttons reach the wire?

**Answered twice over.** The wheel sends all thirteen buttons, this run
showed them changing on the wire (RESEARCH.md A21), and the loss above the
USB layer is solved: on the hidraw route every button arrives in the
bottle with its identity intact, paddles, face buttons and hat all named
correctly by the tester (A37). Rerun this only against a different wheel,
or to name which report field is which control, one control at a time,
which is how test 19 unmasked the pedals.

```sh
sudo ./build/bin/probe_intr -R 15
```

That reads the interrupt IN pipe with the device captured, so nothing sits
between the wheel and the output, and it prints only the reports that differ
from the one before because the wheel streams its state continuously. **Work
every button, the hat and the pedals while it runs**, and move the wheel a
little so you can see the stream is live.

It ends with a mask of every bit that moved at any point. That is the line to
read when an analogue pedal jitters at rest and makes almost every report
different: a byte reading `00` in the mask never changed, whatever you
pressed. Report `0x07` puts the thirteen buttons in bytes 11 and 12, counting
the report id as byte 0, so those are the ones to look at. The two bytes before
them, right after the four 16-bit axes, are padding and always read `00`.

| Outcome | Meaning |
| --- | --- |
| A line for each press | **What happened.** The wheel is fine and the loss is in macOS, SDL or winebus, where B8 is the place to look. An input problem, not a force feedback one. |
| No line for any press, stream otherwise changing | Would mean the wheel is not reporting buttons in this mode. Did not happen. |
| Nothing at all | The wheel sends nothing while captured. Check it is still attached, then compare against boot mode, which declares a different report entirely. |
| `the read failed` | The read path itself broke, so the run says nothing either way. Rerun it before concluding anything. |

The reads are asynchronous on a run loop rather than the plain synchronous
call, because IOUSBLib rejects timeouts on an interrupt pipe and the version
without them would block forever on a wheel that reports nothing, which is
one of the outcomes above.

Boot mode puts the buttons first in an unnumbered report, so its layout says
nothing about firmware mode. Run this in whichever mode the question is
about.

---

## Question 6b: do the shipped tools work?

**Answered.** Test 13: `t150boot` switched a real wheel and confirmed it
back at `0xb677`, and `crossover-wheelctl status`, then called `t150ctl`,
identified it while it was mid-effect, through the non-seizing open. The
range, the last outcome this question was waiting on, came later: `range 270`
on its own visibly shortened the wheel's travel and `range 1080` restored it.
RESEARCH.md A31 and A34.

Everything before this is a probe, built to answer a question. These two are
what a user actually runs, and they take the same paths the probes proved.

```sh
./build/bin/crossover-wheelctl status
./build/bin/crossover-wheelctl range 270
./build/bin/crossover-wheelctl range 1080
./build/bin/crossover-wheelctl autocenter 0
```

| Outcome | Meaning |
| --- | --- |
| `range 270` shortens lock to lock and `1080` restores it | The settings path works through the shipped tool, not just the probe. |
| `autocenter 0` leaves the wheel free | Same, and it is the command a user reaches for when a wheel feels stuck. |
| `no wheel found: ...` | The wheel is not plugged in, its selector is at PS4, or it sits in boot mode. For the last, run `t150boot` for a T150, or start the daemon for any of the three. |
| It asks for a password | Something is wrong. Nothing here needs one. |

`t150boot` is question 2. Run it on a wheel that is already switched too: it
should say there is nothing to switch and exit 0, because the daemon or the
application may well have switched it first.

## Question 7: does the daemon reach the wheel?

**Answered.** In test 13 the daemon found the wheel, opened it
unprivileged, printed its startup lines, and on Ctrl-C its shutdown
stopped a runaway effect the probes had left playing, which proves its
packets reach the wheel. It has since rendered effects a client asked for, a
constant force and a damper that were both felt, and then the same for a real
game: Assetto Corsa asks and the wheel answers. RESEARCH.md A31, A43 and A46.

The daemon also scrubs on acquire now: it stops every slot and closes the
input the moment it takes the wheel, then opens the input again and holds it,
because with it shut the firmware rests both pedals at maximum and a game
reads them as pressed. So a wheel
inherited mid-runaway goes quiet at startup rather than at shutdown. The
autocenter release is not optional there, since closing the input re-arms
the wheel's own centring spring and leaves it stiff (A42).

A wheel in boot mode needs no switching first, since the daemon does that
itself:

```sh
./build/bin/crossover-wheeld -v
```

```
crossover-wheeld: wheel autocentre released: sent
crossover-wheeld: wheel 044f:b677 open
crossover-wheeld: listening on 127.0.0.1:<port>, endpoint .../t150ffb/endpoint
crossover-wheeld: backend macOS HID
```

**No `sudo`.** This path needs no privilege, and being asked for one means
something else is wrong.

| Outcome | Meaning |
| --- | --- |
| The four lines above | The backend found the wheel and opened it. |
| `no wheel yet, will keep looking` | Not an error. If a line above it says the wheel was switched out of boot mode, it is picked up a few seconds later. If not, it is absent, its selector is at PS4, or the switch failed and a line says how. |
| `cannot open the wheel 044f:b677: ...` with `something has seized it` | Another process holds the wheel exclusively. Nothing in this project does that; find what does. |
| The wheel vanishes from CrossOver when the daemon starts | Stop. The non-seizing open is the assumption the whole design rests on, and it has failed. |

**Nothing moves, and that is correct.** The daemon opens the wheel's input
when it takes the wheel, and then has nothing to send until a client asks for
something, so with no game connected it prints nothing after those lines.
Silence is health, not a hang. What connects a client is the proxy in a
bottle: question 8, and `install.sh` puts it there.

## Question 8: does a game reach the wheel?

**Start with `probe_dinput`, not with a game.** It has an archive of its own
on the releases page, `crossover-wheel-<version>-bottle-probe.zip`, and
answers from inside the bottle what every confusing session has been guessing
at. Copy it into the bottle first, then:

```sh
"$CX_ROOT/bin/wine" --bottle "<name>" --no-gui --cx-app probe_dinput.exe
"$CX_ROOT/bin/wine" --bottle "<name>" --no-gui --cx-app probe_dinput.exe -i
"$CX_ROOT/bin/wine" --bottle "<name>" --no-gui --cx-app probe_dinput.exe -f
```

Name the executable rather than giving a path to it: the wrapper then
searches the bottle and says `could not find 'probe_dinput.exe'` when it is
not installed, where a drive-letter path is passed to the loader unchecked
and fails less clearly. `--no-gui` puts a wrapper error in the terminal
instead of a dialog box.

The plain run prints the device and every object it declares: each axis and
button with its offset, the axle number a game's configuration records, the
declared range, and whether any axis is marked a force feedback actuator. It
also prints the wheel's DirectInput instance GUID, which is the handle a game
stores to find the wheel again: run this twice with a replug in between and
no proxy in the chain, and two different lines say a game's saved buttons
cannot have survived it. With the proxy in the chain the same two runs print
the same line, because the proxy substitutes one of its own. RESEARCH.md
B14.
It then prints where each control sits in the state struct a game reads.
That second number is not the first one: the enumeration offset is the
device's own, and the state offset is the one `c_dfDIJoystick2` assigns, so
a button enumerated at 84 is `rgbButtons[0]`. Reading a control at the
wrong one of the two is how this tool first reported buttons that were
never pressed.
`-i` works through every control by name, the wheel, the pedals, all
thirteen buttons with the paddles among them, and the hat, one at a
time. It names the
DirectInput object each one turned out to be, records a pedal's rest
position and full travel so an inversion is a number rather than an
impression, asks you to confirm each identification, and prints a table of
the whole wheel at the end with anything you disputed flagged. The
questions wait for you. From a terminal they are asked on it; started from
the CrossOver GUI there is no terminal behind the program, so they arrive
as dialog boxes instead, and each control waits behind an OK so the watch
starts when you are ready. When nothing can ask at all, which is what a
headless CI run looks like, the table says NEVER ANSWERED on every line
rather than pretending someone agreed. `-f` creates a real constant force and a real damper and plays
them with no game involved, which is the one measurement that separates a
game asking wrongly from a chain that does not deliver. **Hold the wheel for
`-f`.** Each effect waits until you say you are ready, and afterwards the
tool asks whether you felt it, through the same channel the identification
questions use, and writes the answer into the log, so the measurement is
recorded rather than left in the room. It takes only y or n there: that
answer is the measurement, so nothing stands in for it.

Every run writes itself to a file under `Z:\tmp`, which is `/tmp` from
macOS, as well as to the screen, so what a session found survives the
terminal it was found in. The name follows the mode,
`probe_dinput-dump.log`, `-controls.log` and `-ffb.log`, so the three runs
above leave three files instead of overwriting one, and `-i -f` in a single
run writes `-controls-ffb.log`. `-o` chooses another path. Each log now names which `dinput8` answered it, so a run can be
attributed without the terminal it came from.

Adding `--dll dinput8=b` to any of those forces CrossOver's builtin instead
of the proxy, so running a pair measures exactly what the proxy changes.

The end to end path, and it has been run: **Assetto Corsa drives the wheel
through it**, and this question is now the procedure for asking the same of
any other game. Installing the proxy is `crossover-wheel.app` or `install.sh`
rather than the hand procedure this used to point at.

**Ask the daemon before reaching for the probe.** `crossover-wheeld -v` prints
`client connected from port N` the moment a proxy reaches it. That needs no
environment variable, no file path and nothing from a game launcher, so
nothing about a launcher's configuration can spoil it, and it is what settled
Dakar Desert Rally: the wheel steers the car and the daemon never sees a
client, so the game does not use DirectInput at all (A48).

**The gate opened in test 16.** With `SDL_JOYSTICK_HIDAPI=0` in the
bottle's environment the wheel is back (A35), and the proxy loaded inside
Assetto Corsa itself. What kept this question unanswered was ordering: the
daemon was stopped before the game started, and the proxy looks for the
endpoint exactly once, when the game creates its device. Start
`crossover-wheeld` first, leave it running, then the game, with `T150_LOG` set
so the proxy is visible through a Steam relaunch.

Run it twice. First with `crossover-wheeld -n`, which prints every packet
instead of sending it, so a fault in the proxy cannot be confused with a fault
at the wheel. Then without, which is the real thing.

**Hold the wheel or keep a hand on the plug on the second pass.** A game
asking for a strong constant force will get one, and a constant force does
not stop on its own.

| Outcome | Meaning |
| --- | --- |
| `write ...` lines appear as the game's force feedback starts, with `-n` | Every layer above the wheel works. |
| The wheel moves, without `-n` | The project does what it was built to do. |
| Packets appear but the wheel does nothing | Compare them against question 5's, which are known to move it. The difference is the bug. |

---

## The Logitech G923: what is still to measure

The daemon switches a PlayStation G923, picks it off the bus and drives it
through its host mixer. The wheel is reported to work as a whole, but the steps
below have no recorded results, and they are what would measure four of the
things that code assumes (RESEARCH.md G6). Run them in order, with nothing else
holding the wheel, and hold the rim lightly through step 4.

```sh
# 1. What macOS publishes for it as it comes up, in PlayStation mode.
./build/bin/probe_hid -v 0x046d -p 0xc267 -o g923-ps

# 2. The switch out of PlayStation mode, report 0x30 (RESEARCH.md G2).
#    probe_setreport does not put a report id at the front of the payload,
#    and hidapi does, so this sends it the way hidapi would. If nothing
#    happens, try the other way: -i 0x30 -x "f8 09 07 01 01 00 00".
./build/bin/probe_setreport -v 0x046d -p 0xc267 -i 0x30 \
    -x "30 f8 09 07 01 01 00 00"

# 3. What it comes back as, a few seconds later.
./build/bin/probe_hid -v 0x046d -p 0xc266 -o g923

# 4. A quarter of full force on the constant slot, then the slot stopped.
#    0x80 is the middle, so 0xa0 pushes one way. Each command is written out
#    to the sixteen byte report, as Linux and the daemon send it
#    (RESEARCH.md G11). Not -P, which takes a byte off for a report id this
#    report does not have.
./build/bin/probe_setreport -v 0x046d -p 0xc266 \
    -x "11 00 a0 00 00 00 00 00 00 00 00 00 00 00 00 00"
./build/bin/probe_setreport -v 0x046d -p 0xc266 \
    -x "13 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00"
```

What each answers, and where the answer goes:

| Step | Question | If the answer is not the expected one |
| --- | --- | --- |
| 1 | Does macOS see it at all without Logitech's software, and as what? | Nothing else here can work. Record what it is seen as. |
| 2 | Does the switch work, and which way of framing a numbered report does macOS want? | The daemon sends it the first way (`report_switch` in `hid_darwin.c`). If only the second works, that function and `raw_write` change together. |
| 3 | Does it come back at `046d:c266`, and is its descriptor the one RESEARCH.md G11 found, with no report id and a sixteen byte output report? | Two owners' dumps say it is. If this one differs, `out_report_id` and `out_report_len` in `wheel_g923.c` follow it, and step 4's commands change length or name the id. |
| 4 | Does the classic constant force move the rim, and **which way does `0xa0` turn it**? | RESEARCH.md G10 traces `0xa0` to the side a positive DirectInput force pushes, the side Linux sends; check it against a game's own centring, and if they disagree the mixer's force byte is mirrored. If nothing moves, check step 3's descriptor before anything else. |

The rev lights, once it is at `046d:c266`, which the daemon lights from a
game's revs (RESEARCH.md G16):

```sh
./build/bin/crossover-wheelctl leds 1
./build/bin/crossover-wheelctl leds 5
./build/bin/crossover-wheelctl leds 0
```

| Question | If the answer is not the expected one |
| --- | --- |
| Does `leds 1` light one light, or a mirrored pair, at the outer ends of the strip, and does `leds 5` light the whole strip? | new-lg4ff fills from bit 0 and names it `RPM1`. If `leds 1` lights the middle instead, the strip fills the other way and `t150_classic_leds` in `wheel_classic.c` reverses the bits. If nothing lights, record that: the command is G7's, read from code and not confirmed here. |

Then the daemon, from a shell: `./build/bin/crossover-wheeld -v`, and once that
works `./build/bin/crossover-wheeld -v -w` as the app runs it. With the wheel
plugged in from cold it should say it switched the wheel at `046d:c267` out of
boot mode, then `wheel 046d:c266 open`. A game in the bottle with `T150_LOG` set
should then log `wrapped the wheel`.

With the daemon running, Assetto Corsa or Competizione on track and
`T150_LOG` set, the proxy log should say it found Assetto Corsa's shared
memory, `crossover-wheeld -v` should say the game is sending its revs, and the
strip should climb with the revs. Record which games log escapes and what
they are: that is how a game other than Assetto Corsa EVO is learnt.

## The Logitech G29: what its first session has to measure

None of this has been run. The G29 speaks the G923's protocol, so its
force steps are the G923's; what is its own is how it is found and switched
(RESEARCH.md G15). Set the switch on its base to PS3 before plugging it in,
and run these in order, with nothing else holding the wheel.

```sh
# 1. What macOS publishes for it as it comes up, at the Driving Force id,
#    VersionNumber above all: 0x135x or 0x89xx is a G29.
./build/bin/probe_hid -v 0x046d -p 0xc294 -o g29-compat

# 2. The switch, two unnumbered commands on one handle, as the daemon sends
#    them: back to this mode on a USB reset, then native mode.
./build/bin/probe_setreport -v 0x046d -p 0xc294 \
    -x "f8 0a 00 00 00 00 00" -x "f8 09 05 01 01 00 00"

# 3. What it comes back as, a few seconds later.
./build/bin/probe_hid -v 0x046d -p 0xc24f -o g29

# 4. A quarter of full force on the constant slot, then the slot stopped,
#    written out to the sixteen byte report as for the G923.
./build/bin/probe_setreport -v 0x046d -p 0xc24f \
    -x "11 00 a0 00 00 00 00 00 00 00 00 00 00 00 00 00"
./build/bin/probe_setreport -v 0x046d -p 0xc24f \
    -x "13 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00"
```

| Step | Question | If the answer is not the expected one |
| --- | --- | --- |
| 1 | Is it at `046d:c294`, and does its `VersionNumber` match a G29's pattern? | The daemon leaves a wheel there alone unless it matches (`g29_release_is_g29` in `include/t150/g29.h`). Record the number; if it is a G29's and does not match, the pattern needs it. If the wheel is elsewhere, record where. |
| 2 | Does the two command switch work on the unnumbered report? | The daemon sends it this way (`report_switch` in `hid_darwin.c`). |
| 3 | Does it come back at `046d:c24f`, with the firmware's descriptor: no report id and a sixteen byte output report? | `out_report_id` and `out_report_len` in `wheel_g29.c` follow what it declares. |
| 4 | Does the constant move the rim, and which way does `0xa0` turn it? | The same question and the same consequence as the G923's step 4. |

Its rev lights take the same command as the G923's, so the G923's
`crossover-wheelctl leds` check applies to it unchanged, at `046d:c24f`.

Then the daemon, as for the G923: `./build/bin/crossover-wheeld -v` should say
it switched the wheel at `046d:c294` out of boot mode, then `wheel 046d:c24f
open`.

---

## What the answers decide

The last column has what a T150 answered.

| Outcome | Consequence | |
| --- | --- | --- |
| Wheel already at `B677` | No control transfer, no root, anywhere. | not seen, it boots at `B65D` |
| `probe_setreport -a 0` frees a rigid wheel | **E1 is answered yes.** The architecture works unprivileged and CrossOver keeps the wheel. Build it. | **measured** |
| `probe_intr -a 0` frees it as well | Both transports reach the firmware, so the interrupt OUT route is a fallback rather than the plan. | **measured** |
| Neither frees it | The transport is not the problem and the packet layout is. | did not happen |
| The switch works without `sudo` | The finished tool never needs a password. | **measured**, and `t150boot` is that tool |
| It moves on an idle desktop but not with a game running | Something in the bottle is seizing the device. Find out what before writing anything. | did not happen: Assetto Corsa drives it (A46) |
| Settings work but the force feedback packets do nothing | The transport is fine and the packet layout is wrong. | superseded: it was the missing `42 04`, not the layout (A28) |
| A contiguous type code plays a waveform | Square or triangle stops being a downgrade. Record which code. | **answered**: `0x4020` square and `0x4021` triangle, both from the vendor's own type table, neither downgraded (A29, A34, A40); `0x4025` is off the end of that table and renders nothing |
| Buttons change on the IN pipe but CrossOver sees none | An input path problem above USB, in macOS HID, SDL or winebus. Not a force feedback problem. | **measured** |
| The daemon opens the wheel and CrossOver keeps it | The non-seizing open holds, which is the assumption the whole design rests on. | **measured**: a game reads the wheel through CrossOver while the daemon drives it (A46) |
| A game's effects reach the wheel and it moves | The project does what it was built for. | **measured**: Assetto Corsa, on a T150 (A46) |
| the switch needs root | One `sudo` per plug-in, and sleep, wake or a replug drops the wheel back to boot mode, so it is a mid-race failure too. | not needed |
| the switch needs `-s` | Reconsider the design before writing more code. | not needed |
