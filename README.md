<p align="center">
  <img src="docs/banner.svg" width="880"
       alt="crossover-wheel. Force feedback for the Thrustmaster T150 in games
            running under CrossOver on macOS: no kext, no DriverKit extension,
            no SIP change, no root. A game in the bottle reaches the
            t150-dinput8.dll proxy over DirectInput 8. The proxy passes
            everything but force feedback through to CrossOver's own dinput8,
            and sends the force feedback to the crossover-wheeld daemon on
            127.0.0.1, which writes it to the wheel with SetReport."/>
</p>

<p align="center">
  <a href="https://github.com/renaudallard/crossover-wheel/releases/latest">
    <img src="https://img.shields.io/github/v/release/renaudallard/crossover-wheel?label=version&style=flat-square&sort=semver" alt="Latest release"/>
  </a>
  <a href="https://github.com/renaudallard/crossover-wheel/releases">
    <img src="https://img.shields.io/github/downloads/renaudallard/crossover-wheel/total?style=flat-square&label=downloads" alt="Downloads"/>
  </a>
  <a href="https://github.com/renaudallard/crossover-wheel/actions/workflows/build.yml">
    <img src="https://img.shields.io/github/actions/workflow/status/renaudallard/crossover-wheel/build.yml?style=flat-square&label=build" alt="Build"/>
  </a>
  <a href="https://github.com/renaudallard/crossover-wheel/releases/latest">
    <img src="https://img.shields.io/badge/macOS-Apple%20Silicon-000000?logo=apple&logoColor=white&style=flat-square" alt="macOS, Apple Silicon"/>
  </a>
  <a href="https://www.codeweavers.com/crossover">
    <img src="https://img.shields.io/badge/CrossOver-26%2B-5c8a3c?style=flat-square" alt="CrossOver 26 or newer"/>
  </a>
  <a href="./LICENSE">
    <img src="https://img.shields.io/github/license/renaudallard/crossover-wheel?style=flat-square" alt="License"/>
  </a>
  <a href="https://www.paypal.me/RenaudAllard">
    <img src="https://img.shields.io/badge/PayPal-Donate-blue.svg?logo=paypal&style=flat-square" alt="PayPal"/>
  </a>
</p>

<p align="center">
  <b>Force feedback for the Thrustmaster T150 in games running under CrossOver
  on macOS.</b><br/>
  The Logitech G923 PlayStation edition is tested and works. Support for the
  Logitech G29 is written and has not yet run on one.<br/>
  No kext, no DriverKit system extension, no SIP change, no AMFI change, no
  system extension approval, and nothing that runs as root.
</p>

---

## Status

**It works, in a game, on real hardware.** Assetto Corsa drives a T150 through
this, with force feedback the tester describes as *"similar to the normal T150
in Assetto Corsa on Windows with the official drivers"* — the vendor's own
setup as the benchmark.

|  |  |
| --- | --- |
| Force feedback in a game | **works** |
| Unplug and replug mid race | **works** |
| Restarting the daemon under a running game | the proxy reconnects and says the effects again, never felt on hardware |
| Pedals, steering range, boot mode, sleep and wake | **works** |
| A small knock when the wheel is left standing at four positions | the wheel's own damper loop, [A46](docs/RESEARCH.md) |
| Logitech G923 PlayStation edition | **works**; the rev lights are not confirmed: see [Scope](#scope) |
| Logitech G29 | written and tested in simulation, never run on one: see [Scope](#scope) |
| The application, when you click it | **no automated test can, and its faults come from use** |

That last line is meant literally. Nothing on a build machine can press a menu
bar item, so no test here exercises the application the way a person does, and
that is where its faults have come from instead: they have been found by
somebody using it, such as Stop followed by Start not starting.

What it does rather than what it shows is checked. Everything it does to a
bottle happens through `install.sh`, and the self updater through
`dist/update.sh`, and both are driven against synthetic trees on every build.
`make check-mac` compiles the application's own source against stub frameworks,
so at least it cannot reach a release with a warning in it.

**Picking this up?** [`docs/RESEARCH.md`](docs/RESEARCH.md) is the evidence
behind every claim here, including the routes that were investigated and are
dead, and the several times this project's own conclusions turned out to rest
on a measurement that did not support them.

## Install

<img src="dist/icons/crossover-wheel-256.png" alt="" width="96" align="right">

**Needs macOS 26 or newer, on Apple Silicon.** That is the oldest release any
of this has been measured on, and the measurements are the design.

**One download.** Get `crossover-wheel-<version>.dmg` from the
[releases page](https://github.com/renaudallard/crossover-wheel/releases),
open it, and **drag the app onto the Applications shortcut** next to it.

Then launch it from Applications. **macOS blocks the first launch**, because it
marks everything a browser downloads and nothing here is signed by a paid
developer identity. Right-click Open stopped getting past that in macOS 15.
Press **Done** in the warning, not Move to Trash. Then open System Settings,
Privacy and Security, scroll down, press **Open Anyway** and confirm with your
login password. The button is there for about an hour after the launch that was
blocked. You do this once, and the application itself never asks for a
password. Apart from the application, nothing is installed outside your own
account.

When it opens it asks which CrossOver bottle your game is in, and puts the
proxy there, along with the registry override and the two settings without
which the wheel does not appear inside a bottle at all. That is the only
thing it installs.

**"Turn hidraw off in this bottle" is ticked, and should stay ticked.** With
hidraw on, the wheel has been measured missing from the bottle entirely
(RESEARCH.md A25), so that tick is one registry value telling CrossOver's
winebus not to use that route. It is the whole bottle rather than the wheel:
untick it if something else in that bottle needs hidraw, such as a wheelbase
with its own force feedback, which reaches it that way and no other. The
bottle picks it up the next time it starts. An update of the install does
not show the box and leaves each bottle's hidraw setting as it is.

Afterwards it lives in the menu bar as a small steering wheel. Start and stop
the daemon there, see whether the wheel is connected and whether a program in a
bottle has it, and switch on **Start at login** to never think about it again.
That switch takes effect at once in both directions: turning it on hands the
daemon to launchd and starts it now, turning it off stops the one that is
running. Only one daemon runs at a time, so if one was started some other way
the menu says so and leaves it alone rather than starting a second beside it.
The program that has the wheel is usually the game, but anything that opens it
through DirectInput counts, such as a launcher or CrossOver's game controller
panel, so it does not prove the game itself has the wheel; the log names each
one by the port it connected from. None of them can take the wheel from a game
that is driving it, but a game started while another program is driving it
gets no force feedback until it is restarted with the other one quiet.

**Start at login brings this application up as well as the daemon**, and it
used to bring up only the daemon. The wheel worked and there was no menu bar
icon to see it with, no status line, no *Copy the log*, and no way to change
the rotation, which is the whole of what somebody who logs in and finds
nothing there means by "start at login does not work". They are two launchd
jobs, because they run two different programs: the daemon's carries
`KeepAlive` so a death is repaired, and this application's carries none,
because an application you quit has to stay quit. The daemon's also says
`ProcessType` `Interactive`, without which macOS runs it at a low priority and
a force can wait behind the game's own work on a busy machine. An item written
before it said so is brought up to date when the application runs, which counts
from the next time the daemon starts. The daemon
starts the moment you tick the row; the menu bar item is already running, so it
starts itself from the next login rather than opening a second copy beside this
one.
macOS remembers a job that was switched off, and ticking the row tells it that
both are wanted again. If one is still off in System Settings, under Login
Items, switch it on there.

**A login item from before the daemon was renamed moves by itself.** The
daemon was `t150d` until it drove more than the T150, and a login item written
then starts it under that name. The first time the application runs from
Applications after the update, it writes the item again under the new name,
`crossover-wheeld`, and says so in the log. The daemon that item already
started is then replaced like any other an update leaves running, once no game
has the wheel: see *Updates install themselves* below.

**Tick it from a copy in Applications**, not from the disk image. The item
records where this bundle is, and macOS runs an app that is still in the
folder it was downloaded to from a temporary place of its own that is gone
before the next login. Ticking the row from either now says so and does
nothing, rather than writing an item that can never start anything and a tick
that looks exactly like one that works. Opening such a copy leaves the item of
the installed one alone. If launchd refuses the item for any
other reason the row goes back off and says so, and any daemon that was
running is left running.

**A daemon that dies rather than being stopped leaves the wheel holding its
last force**, because putting the wheel back into a safe state is something it
does on its way out and a death is exactly the exit that does not. The menu
starts another one and says so in the log, since taking the wheel scrubs every
effect slot and that is the whole recovery. Once only: if the second one dies
too it says that and leaves it stopped, because a daemon that cannot stay up
is a fault to read rather than a loop to run. A replacement that has stayed
up for a minute earns the allowance back.

| icon | meaning |
| --- | --- |
| thin hub | the daemon is stopped, or the wheel is not one it can drive yet: unplugged, still starting up, another model, in the PS4 position, or found and not to be opened |
| filled hub | the daemon is running and a wheel it can drive is connected |
| full hub | a program in a bottle has connected to the daemon, usually the game |

**Wait for "wheel connected" before launching a game.** A wheel that has just
been plugged in, or that has just come back from sleep, is at the generic boot
identity every T-series wheel shares rather than at its own, and a game that
enumerates it there sees a different device: the buttons you mapped are mapped
against something it can no longer find. The menu says *wheel starting up, not
ready for a game* until the switch has happened, which takes a few seconds and
which the app and the daemon both do by themselves. A G923 in PlayStation mode
reads the same way, and only the daemon switches that one, once it runs. A G29
reads as no wheel until the daemon has switched it, because the id it comes
up at is shared with other wheels and the app does not tell them apart.

**Your button mapping now survives a replug.** It did not, and the way it
failed was hard to read: the wheel came back under its own name, the game
found it, and every button had to be mapped again. DirectInput builds a
joystick's instance GUID, which is what a game stores to find its device
again, out of the order that device arrived in the bottle, so the same wheel
gets a different one every time it leaves and returns, and this wheel returns
whenever it is replugged, wakes up, or makes its own switch out of boot mode
while the bottle is already running. The proxy hands games one GUID for the
wheel and translates it back on the way in, so the wheel is the same device
every launch. RESEARCH.md B14.

That costs you one last remap, on the first launch after this version,
because what the game has saved is the old kind. And it is only the mapping:
a game that was already running when the wheel left the bus still has to be
restarted, because it is bound to a device that has gone.

A T300RS, a TMX or another wheel of the family comes up at that same shared
identity and stays there, since only a T150 is switched. The menu calls it *a
Thrustmaster wheel this cannot drive*.

**The menu names the PS4 position too**, as *wheel in the PS4 position: set its
switch to PS3 and replug*. That state is a wheel plugged in, findable at
`044f:b66d` and rigid, at an identity nothing here drives, and the only fix is
the selector on the base of the wheel. It used to read *no wheel found*, which
was honest about the two ids the app asked after and wrong about the wheel in
front of you, and it sent one person hunting for a fault in the software instead
of looking at the switch.

*Wheel found, but the daemon cannot open it* is another program keeping the
wheel to itself, or another person logged in at the screen. A game started then
gets no force feedback. The daemon goes on trying, and the log has the reason
macOS gave.

**Copy the log** puts what the daemon has printed on the clipboard, whether or
not a window is open to show it. A long tail of it rather than the whole
history, which is what the session you are describing needs. That log is how
nearly every fault in this project was found, so if something looks wrong it
is the thing worth sending. It works in either mode: a daemon the app started
is read from its pipe, and one started at login is read from
`~/Library/Logs/crossover-wheeld.log`, which is where the login item sends it,
or from `t150d.log` beside it until a login item from before the rename has
started the daemon under its new name. Both of the daemon's output streams go
there, so that file opens with the port it is listening on and the backend it
got, which are the two lines that say it started at all; with only one stream
captured, a login daemon that came up perfectly and one that was never spawned
left the same empty file. Nothing else would ever shorten that file,
so the application empties it once it passes a few megabytes: what a log is
for here is the session you are about to describe.

**Updates install themselves.** With *Check for updates automatically* ticked
in the menu, which it is unless you untick it, the application looks for a new
release every time it starts, when you tick it, and then once a day for as
long as it runs, and says nothing unless there is one. When there is, the menu
bar icon gets a small arrow and the menu a row, *Version … is available*, and
pressing that row asks whether to install it. It used to ask by itself, in a
dialog that could open behind the windows of whatever was in front. An
automatic check that could not reach the releases page is tried again within
the hour. Unticked, it never asks by itself and shows neither the arrow nor
the row. *Check for updates* asks on demand either way, and does answer when
there is nothing new. Once you agree there is nothing more to press: the menu
shows that it is downloading, and the application closes and starts again when
none of its dialogs is open. While one is, the menu asks you to close it.
Installing one downloads the disk image, checks it against the checksum
published beside it under that image's own name, verifies its signature and
that it identifies itself as this application, then replaces itself and starts
again. Without that checksum, or when it cannot be fetched, it leaves the
version you have alone, and so it does when the new one needs a newer macOS
than this Mac has. Nothing it downloads carries the quarantine flag a
browser sets, so an update needs neither the Open Anyway nor the dragging the
first install did. The new copy is brought in beside the old one first, and the
old one is only removed once the new one is in its place, so a failure, a full
disk included, leaves the version you had rather than nothing at all, and that
one says why when it comes back. A copy that cannot be replaced, the one on the
disk image for example, says so instead of offering the update. An update
and an install into a bottle never run at the same time, since the install runs
from inside the application the update replaces: whichever is asked for second
says so and does not start. A daemon the menu
started stops for the swap and starts again in whichever copy comes back; it
used to stay stopped, so a game launched after an update got no force
feedback, and one that lists only force feedback devices did not see the wheel
at all.

**One that *Start at login* runs is restarted after the update.** It belongs to
launchd and nothing ended it before the next logout, so a Mac that is seldom
logged out went on running the daemon of weeks ago under an application that
had been updated several times. The daemon now writes its release in its
endpoint file, and an application that finds another than its own there, or
none, restarts the daemon some five seconds after it starts, which also covers
an update dragged into Applications by hand. While a game or any other program
in a bottle has the wheel it waits, and restarts it five seconds after the last
of them has gone. A launcher can be one of them, so quit that too if the log
goes on saying that the daemon is still the one from before the update. A game
that only reads the wheel, and gets no force feedback from here, is not seen:
its pedals can read wrong while the daemon restarts. A daemon you started
yourself is left alone. If launchd does not take the daemon back, the
application runs one itself until it quits, and says so.

**Going back to an older release is not supported.** Switch *Start at login*
off before trying it: an older version does not know the login item under the
daemon's new name and cannot remove it.

**An update replaces the application and not the bottle.** The proxy lives
inside CrossOver and only the install puts it there, so the menu checks: when a
bottle holds a proxy that is not the one in the application, or is missing a
line the install writes in its `cxbottle.conf`, it offers *Update the install
in* those bottles, by name. That is the install you already know, in
a window that says it is an update and names them rather than asking which
bottle the game is in, and one press does every one of them, one after
another. It leaves each bottle's hidraw setting as that bottle has it. It
stops at the first that fails and says which were not tried.

**The row appears when the bottle needs it, with two exceptions below.** It
used to appear after every application update, for two reasons. The proxy
carried a build string that was the release: 0.3.0 and 0.3.1 have not one
commit between them under `src/dll`, and the menu still offered to replace the
one in the bottle, the install still replaced it, and nothing about the game
changed. The string now names the last commit that touched what the proxy is
built from. And the linker wrote the time of each build into the file, so a
proxy built from the same source still differed in a few bytes and the row
came back anyway, as it did from 0.3.3 to 0.3.4. The proxy is now linked
without that time, and CI checks that two builds come out the same, so
releases that leave the proxy alone ship the same bytes as long as the
compiler that builds them stays the same. The first release built that way,
0.3.10, still differed from the proxy already in bottles, so it offered the
row once more. The other reason the row appears is the bottle's environment: a
bottle installed before `SDL_JOYSTICK_MFI` was added holds the current proxy
and still needs that line.

The exceptions are a change of compiler, and a commit that touches what the
proxy is built from without changing what the proxy does, such as a comment in
a header it shares with the daemon. The build string then names that commit, so
the file is another one and the row appears once. That is the case from 0.4.7
to 0.5.0.

**Two settings the wheel keeps for itself** are in that menu too, because no
game can ask for either as you want it. DirectInput has no property for a
wheel's rotation at all, and its centring spring property is only on or off,
with no strength. On Windows both live in the vendor's control panel.

- **Rotation** sets lock to lock: 270, 360, 540, 720, 900 or 1080 degrees. Set
  it to whatever your game's own steering setting says. **1080 is the T150's
  own**, which is where it powers up (A49), so that row is how you get back to
  standard travel. A G923 or a G29 turns no further than 900, so with one of
  those connected the rows stop at 900, and a 1080 picked for a T150, or
  never changed, is 900 on it. Every row sends its number, because a wheel
  keeps a range until it is unplugged and there is no packet meaning "forget
  what I told you"; whatever is chosen is put back after a replug by the time
  a game has the wheel.
- **Centring spring** is for games that send **no** force feedback at all,
  where the wheel would otherwise stay limp. Off by default, because a game
  that does send forces has the spring fighting them. A game that turns the
  spring off holds it off for as long as it is connected, since that much
  DirectInput does have; the setting here is what the wheel returns to once
  the game lets go.

With two wheels plugged in, both settings go to the one the daemon is
driving, and the status line describes that one. The daemon keeps the wheel
it took until that wheel is unplugged, so a T150 plugged in beside a G923
it already drives waits, and the menu learns which one it took from the
daemon's own log. Until the daemon has said, or for a daemon started by hand
whose log the menu cannot read, it goes by the order the daemon looks in: a
T150, then a G923, then a G29. A daemon started at login before 0.4.5 is
restarted for a setting, and the new one takes the first in that order: with a
G923 driven and a T150 beside it, the setting reaches the G923 and the daemon
then moves to the T150. A daemon from 0.4.5 on takes the change without a
restart and keeps the wheel it has.

Both are written straight to the wheel and remembered, because the wheel
forgets them when it is unplugged and the daemon is the only thing that
notices a replug. The menu keeps every setting in a file beside the daemon's
endpoint, `settings`, which the daemon is started with (`-c`) and reads again
when the menu signals it, so a change reaches the daemon at once, during a
game too, with no restart. A daemon started at login before 0.4.5
does not read that file; it is restarted once, at the first change, at once
with no game connected or a few seconds after the game lets go of the wheel,
and the one that comes back does. The spring is
also what the wheel returns to whenever a game lets go, rather than being
released outright: that used to undo the setting on the first game that
exited, so it survived one game at most.

**More settings the vendors' software has** besides those two, all but
Pedals and Brake applied by the daemon rather than kept by the wheel:

- **Strength** scales the strength the game asks for, from 100%, which
  leaves it as the game sets it, down to 30%. A game with its own strength
  setting keeps it in proportion. The daemon does not scale the centring
  spring; whether a T150's own gain also weakens its spring has not been
  measured.
- **Effect strengths** sets each family of force on its own, as
  Thrustmaster's control panel does: constant force, vibrations, spring and
  damper, each from 100% down to off. Friction and inertia go with the
  damper, which is what both wheels render for them. Like Strength, they
  scale what the game asks for. A G923 or a G29 renders three springs and
  dampers at a time, and one that is off leaves its place to another.
- **Pedals**: *Windows layout* puts each pedal on the axis it has on Windows,
  for a game that comes with its own profile for the wheel. *Swapped* and
  *Inverted* act on the accelerator and the brake, for a game that assumes the
  common layout and cannot rebind them. A game that has you press the pedals
  to bind them is better left at *As the wheel reports them*. The choice is
  for every game, and pedals bound under one are wrong under another. See the
  proxy's environment below.
- **Brake** gives full braking at 90%, 80%, 70% or 60% of the pedal's travel,
  for a brake that is heavy to push all the way. A game with a brake
  saturation setting of its own does the same, so use one of the two.
- **Rev lights**, on a G923 or a G29: *Bar* fills the strip from half the
  redline to the redline, and *Shift lights* keeps it dark until the game's
  own first shift light, or 85% of the redline for a game that names none.
  *Flash at the redline* makes the full strip flash there, five times a
  second, until the revs drop.
  Which games light them is under [Scope](#scope).

The daemon's ones reach it at once, during a game too, as above. Pedals and
Brake are read by the proxy when a game creates the wheel, so they take effect
from the next game started with the daemon running.

**Made a new bottle since?** *Install into a bottle…* in that menu puts the
proxy into it, and that is the only thing the application ever installs. The
list is re-read every time it opens, so a bottle made five minutes ago is in
it, and a second bottle costs one dialog.

**The application needs nothing on your PATH.** It carries the daemon it was
built against and runs that one, so the two always match.
`crossover-wheelctl`, `t150boot` and the probes are for people who want them:
`./install.sh` from a source tree puts them in `~/.local/bin`, takes away what
an older one left there as `t150d` or `t150ctl`, and nothing in the menu bar
route depends on that having happened.

**If it says it was "prevented from modifying apps on your Mac"**, turn on
crossover-wheel under System Settings, Privacy and Security, **App
Management**, and press Install again. Nothing here modifies an application:
what it needs is to *read* CrossOver's own `dinput8.dll`, which lives inside
`CrossOver.app`, and macOS gates reaching into another app's bundle behind
that same switch. Running `install.sh` from a terminal is the other way round
it, because a terminal already holds that permission.

**If macOS says the app is damaged**, the copy you have is older than 0.1.34.
That message means the bundle carried no signature at all, and it is a dead
end: it has no button to go on. The bundle is ad-hoc signed now, which turns
it into the ordinary warning about an unverified developer, and Open Anyway
does answer that one. Ad-hoc is not a paid identity and never clears
Gatekeeper by itself; that is the one thing missing, and it costs $99 a year.

### From a source tree, or without the installer

```sh
make            # build and test
make install    # the same work, from a terminal
make app        # just the application
make dmg        # the disk image
```

`install.sh` is the script the application runs from inside its own bundle, so
both routes do exactly the same thing to your bottle. `./install.sh -n` shows
what it would do and changes nothing; `-b` names the bottle so it asks
nothing; `--no-bottle`, `--no-binaries` and `--no-app` each do less;
`--keep-hidraw` is the checkbox above, unticked. Both look for the bottles where
CrossOver's own settings say they are, so a bottle folder on another drive
needs nothing here.

### Once it is installed

```sh
t150boot          # only before the daemon runs: it does this itself afterwards
crossover-wheeld -v -w       # start before the game, leave it running
```

None of that is needed if you use the menu bar item.

**Set the game's own steering rotation to 1080 degrees**, which is what a
T150 is, or set the wheel to whatever the game is at with **Rotation** in the
menu. A G923 or a G29 turns no further than 900. No game can tell a wheel
what range to be at, so the two have to be made to agree by hand, and a game
left at its default of 900 against a wheel at 1080 steers by 900/1080 of what
it means to.

If the game calibrates and reports about 1030 rather than 1080, that is
expected and needs no correcting. The wheel's limit is a force rather than a
stop, so a calibration always ends a little short of the nominal figure, and a
game that measured 1030 scales itself to 1030 and is right. A49.

**Sit at the machine.** Writing to the wheel is gated on being the console
user, so this fails over SSH and from a fast-user-switched session. On an
Apple Silicon laptop, approve the wheel in System Settings, Privacy and
Security, Accessories.

## Why this exists

A T150 on a Mac is already half working, and it is worth being precise about
which half.

**Already works, with nothing installed.** macOS enumerates the wheel as an
ordinary joystick once it is in firmware mode, and early sessions had
CrossOver passing it into the bottle, steering and pedals working in games.

**Broke, was diagnosed, and works again: the wheel in the bottle.**
Test 15 measured the wheel absent from the bottle entirely, axes included
(A34). The cause was read out of the shipped software: the SDL that
CrossOver 26 bundles, 2.30.12, is the last release whose HIDAPI layer
still claims every Thrustmaster device as a possible PlayStation pad
and drops it. `SDL_JOYSTICK_HIDAPI=0` in the bottle's environment fixes
it, confirmed on hardware in test 16, and belongs in `cxbottle.conf`
so every launch gets it. On macOS 27 the wheel went missing from the
bottle again with that line in place and nothing else changed; the
suspect is SDL leaving any device Apple's GameController framework
claims to a backend with no racing wheels, so the install also writes
`SDL_JOYSTICK_MFI=0`. That one is not yet confirmed on hardware (E9). The
install also turns hidraw off in that bottle, because with hidraw on
the wheel has been measured missing from it altogether (A25), and that
pins the wheel to the SDL route. The thirteen buttons A37 named whole
were named on the other route, which needs B10's per-device `Hidraw`
value for `044f/b677` as well as hidraw left on: the box unticked or
`--keep-hidraw` on a new install, `DisableHidraw` deleted on one already
done, as "Installing the proxy into a bottle" shows. The one remaining
input fault was measured to its cause: the T150's own descriptor labels
the pedals backwards, which `T150_PEDALS` can correct for a game that
needs it. [`docs/RESEARCH.md`](docs/RESEARCH.md) B10, B11, A25, A35,
A37 and E9.

**Does not work: force feedback, because the T150 brings no PID
descriptor.** Wine's DirectInput sets `DIDC_FORCEFEEDBACK` only from a
Physical Interface Device collection it finds in a descriptor, and the
T150's declares none. This is precise, not general: by CrossOver's source, a
wheelbase that does carry a PID collection should get native untranslated
force feedback on macOS through the hidraw path, which Wine's allowlist
already selects for four Simucube models (RESEARCH.md B12). No such wheelbase
has been tested here. The Fanatec entry on that list is a set of ClubSport
pedals, which render nothing. The T150
gets no force feedback from that path, because the descriptor the path
carries is the wheel's own, which has no PID collection (RESEARCH.md B1 and
A40). On the SDL path it arrives without one as well: the SDL backend
synthesises one only for a device SDL calls haptic, and SDL's macOS haptic
backend is `ForceFeedback.framework`, which reaches only devices whose
driver published a plug-in. No wheel vendor ships one.

**Cannot be fixed at the macOS layer.** Presenting the wheel to macOS as a
force feedback device is closed off for reasons unrelated to code signing.
`ForceFeedback.framework` only reaches devices whose driver published an
`IOCFPlugInTypes` plug-in, and `IORegistryEntry::setProperties` returns
`kIOReturnUnsupported`, so userspace cannot inject one.
`IOHIDUserDeviceCreate` needs `com.apple.developer.hid.virtual.device`, the
same restricted-entitlement wall as DriverKit.

So the force feedback device gets presented **inside the bottle** instead.

## How it works

```
game (in the bottle)
  |  DirectInput 8
  v
t150-dinput8.dll   proxy, forwards everything except force feedback
  |  normalized effects over 127.0.0.1
  v
crossover-wheeld              macOS daemon, unprivileged, no entitlement
  |  IOHIDDeviceSetReport
  v
the wheel
```

The wheel still reaches the game through the normal path for input, so there
is no synthetic device, no descriptor splicing and no duplicate wheel to
hide. See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md), including why an
in-bottle bus driver was considered and rejected.

## What exists today

| Component | State |
| --- | --- |
| `probe_hid`, `probe_ep0` | working, macOS only |
| `probe_setreport`, the HID writer | working, macOS only, no root. **The wheel obeys it** |
| `probe_intr`, the interrupt OUT writer and pipe reader | working, macOS only, needs root. The wheel obeys it too |
| `include/t150/*.h` shared contracts | written, compiled and tested on Linux |
| `src/lib/encode.c` wire encoders | written, golden-vector tested on Linux |
| `src/lib/proto.c` DLL to daemon protocol | written, round-trip tested on Linux |
| `src/lib/revs.c` an engine's revs, and the rev lights they light | written and tested on Linux; not confirmed on a G923 or a G29 |
| `crossover-wheeld` protocol, slots, downgrades, watchdog | written and tested on Linux |
| `src/t150d/wirequeue.c` the writer's coalescing queue | written and tested on Linux; the threading around it is macOS only |
| `src/t150d/wheel_*.c` the wheel descriptors | written and tested on Linux: the T150's, the G923's and the G29's, the last two sharing the classic Logitech commands in `wheel_classic.c` |
| `src/t150d/mixer.c` the G923 and G29 host mixer | written and tested on Linux, and driven by the session; the daemon picks a G923 at `046d:c266` or a G29 at `046d:c24f` off the bus, with or without `-w`; tested on a G923 and works, never run on a G29 |
| `crossover-wheeld` macOS HID backend | working: drives a real wheel unprivileged under a running game, survives unplug and replug, and its shutdown stops a runaway effect |
| `t150-dinput8.dll` the in-bottle proxy | working: Assetto Corsa drives the wheel through it, and it reconnects by itself to a restarted daemon. What it says to the daemon is run on Windows by `proxy_check`. What it reads for the rev lights is run on Linux against fake Windows by `leds_check`, and is not confirmed in a bottle |
| `probe_dinput.exe` the in-bottle probe | run on hardware in test 27: it mapped the wheel, walked all twenty one controls with a person answering, and played two effects that were felt. Also runs under Wine in CI against a wheel shaped uinput device |
| build, CI, docs, man pages | working |
| `install.sh` | installs both halves, tested against a synthetic CrossOver tree; the bottle half has only been run for real by hand |
| `crossover-wheel.app` | the menu bar item and graphical installer. **Compiled by CI, and no test presses any of it**: what it does to a bottle goes through `install.sh`, which is tested, but running and restarting the daemon, the login items, the boot switch and the self update are its own |
| `crossover-wheelctl`, `t150boot` | working on hardware, including the rotation range, which visibly shortens and restores the wheel's travel. `crossover-wheelctl` also sets a G923 or a G29 and lights their rev lights, which is not confirmed on either |

The encoders turn a normalized effect into the wheel's packets and are, with
the mixer of the G923 and the G29, the only code that knows both DirectInput
units and wheel units. They do no I/O, so `make test` checks every byte they
produce against vectors derived from `docs/PROTOCOL.md`, on any machine.

The daemon listens, speaks the protocol, keeps the slot table, downgrades the
effects the wheel cannot render, slides ramps, and runs the watchdog. On macOS
its packets go to the wheel through `IOHIDDeviceSetReport`; `-n` swaps in the
logging backend instead, which is the only behaviour anywhere else and is what
lets the whole stack be driven from a test with no Mac and no wheel. A frame
sets what a slot should hold and a
rate-limited pass puts on the wheel whatever actually changed, so a game
re-sending an effect it has not touched costs a comparison rather than three
writes. That is enough to drive the whole stack from a test
without a Mac, which is what `socket_check` does, including holding a socket
open and going quiet to prove the wheel gets released.

The proxy is written and cross builds to an x86_64 PE with the right five
exports and no import of `dinput8` to recurse into. It has now executed on
hardware: it wrapped the wheel, claimed force feedback and carried two
effects to the daemon that were felt (A43). There is no Wine on the
development machine and no Mac here, so
the checks that exist run in CI. On Windows they unit test the DirectInput
conversion, then load the DLL with a copy of the system `dinput8` beside it
and confirm both entry points chain-load. Under Wine on Linux they go
further: the proxy is installed over a prefix's `dinput8` with the builtin
renamed beside it, exactly as a bottle has it, a daemon is started, and the
run has to show the proxy wrapping a wheel and claiming force feedback. A
scripted sequence of effects then goes through that proxy and the daemon's
packets are checked against what the sequence asked for.

A real bottle resolved it first, in test 14 (A33), and the whole path has
since run from a game on hardware.

The wheel agrees with the settings bytes and with force feedback, on both
pipes. [`docs/PROBES.md`](docs/PROBES.md) is the procedure that established
it and the thing to rerun after any change to the encoders.

## What is left

The goal is met: a game drives the wheel, and the parts that used to need a
person babysitting them, replug, daemon restarts, boot mode, do it themselves
now. What follows is what is genuinely unfinished, and it is short.

**macOS 27.** The wheel went missing from the bottle there with nothing else
changed. The install now writes `SDL_JOYSTICK_MFI=0` for the suspected reason.
With that line in place, two traces have the wheel in the bottle and one
report had it missing, so nothing shows yet whether the line helps
([`docs/RESEARCH.md`](docs/RESEARCH.md) E9).

**The two Logitech wheels.** No G29 has run with this yet. On a G923 the rev
lights and the pedal, brake and layout choices are not confirmed (G16 to G19).
[PROBES.md](docs/PROBES.md) has what to measure first on each.

**The knock at four positions.** With a condition effect running, the wheel
gives a small knock when it is left standing at 0, 135, 270 and 405 degrees,
an eighth of its travel apart. This is the wheel and not this software:
[`docs/RESEARCH.md`](docs/RESEARCH.md) A46 reproduces it with `probe_setreport`
and one raw packet, with no game, no daemon and no proxy running. Holding the
coefficient at 80 of 100 turns a sustained buzz into that knock; going lower
buys less each step and costs real damping. What the eighth-of-a-turn spacing
actually is has never been explained, and if a cap ever turns out not to be
enough, that periodicity is the only handle anybody has.

**A range shorter than the wheel's own, under a running game.** Setting the
range to 1080 does nothing, because the wheel already powers up at its
maximum, so `-r 1080` is pointless (A49). What has never been measured is
moving the wheel to something *narrower* underneath a game, which is the only
case where `-r` has anything to do. A47.

**Nothing measures the range as 1080, and nothing will.** The limit is a force
rather than a stop: the wheel pushes back at the end of its travel and can be
pushed past it, so a game's calibration always reads short. Assetto Corsa
measures about 1030. Tell a game the number it measured rather than the number
the wheel claims, and do not add a correction to make them agree, because the
shortfall depends on how hard the wheel was pushed. A49.

**Effects nobody has felt on a T150.** A constant, a damper and two
periodics, the square and the triangle, have moved one. The sine, both
sawtooths, springs, envelopes, ramps and per-effect gain have still never been
played on one. The encoding of all but the last two is checked against
Thrustmaster's own Windows driver (A40), and `probe_setreport -x` plays any of
those in one line.

**Playing `0x4020` and `0x4021` back to back**, the one check left on which is
which. Thrustmaster's own table has the first as the square and the second as
the triangle (A40), and each has moved a wheel, but nobody has felt one right
after the other. `0x4025` is settled: it renders nothing, because that table
has no ninth entry.

**Not blocking, and not planned:** an ARM64EC build for CrossOver 27's
bottles, and an SCS telemetry plugin, which is the only route by which a
native macOS game could ever be reached.

## Using a release

Prebuilt binaries are on the
[releases page](https://github.com/renaudallard/crossover-wheel/releases),
built by CI from the tagged commit. Two archives:

| File | For |
| --- | --- |
| `crossover-wheel-<v>.dmg` | **everyone.** The application and a shortcut to Applications. The application carries the daemon, the man pages, the proxy and `install.sh` inside its own bundle |
| `crossover-wheel-<v>-bottle-probe.zip` | almost nobody: `probe_dinput.exe`, a diagnostic for when something looks wrong inside a bottle |

Both are built by rules, `make dmg` and `make probe-zip`, so that each
archive's README is the file in `dist/` rather than something assembled by
hand at release time.

**The `.dmg` is the only thing to download.** Everything is inside it,
including the proxy that goes into the bottle, because that bottle is on the
same Mac. Nothing needs to be kept afterwards, and nothing in it asks for a
password: the application is the only thing installed, into Applications, by
you dragging it there.

The probe is published separately because it is a measurement instrument
rather than part of the software, and because the question it used to be the
answer to now has a cheaper one: `crossover-wheeld -v` prints `client
connected from port N` when a game reaches the daemon, which needs no bottle
setup at all.
What the probe still does that nothing else can is show what DirectInput
itself sees: every axis and button with the offset a game reads it at, and
effects played with no game running.

Each archive carries a short README; those are `dist/README.macos` and
`dist/README.probe` in this repository, packaged verbatim at release time
so they cannot drift from what is written here.

Apple Silicon only, and there is no Intel build. Verify what you downloaded
before running it:

```sh
shasum -a 256 -c SHA256SUMS --ignore-missing
```

**Nothing here is signed by a paid developer identity or notarized.** That is
why the first launch needs Open Anyway. The bundle is ad-hoc signed, which is
what makes that warning answerable rather than the dead end macOS shows for an
unsigned one. Fetching with `curl` rather than a browser avoids the mark being
set at all.

Two more things will otherwise cost you a session, both of them macOS rather
than this project:

- **Sit at the machine.** `IOHIDDeviceSetReport` is gated on being the
  console user, so `probe_setreport` and `crossover-wheeld` fail over SSH,
  from the login window, and from a fast-user-switched session.
- **Approve the wheel.** On an Apple Silicon laptop, System Settings, Privacy
  and Security, Accessories. Until you do, the wheel appears nowhere and
  `probe_hid` reports no matches.

Commands below are written as `./build/bin/...` because that is where a source
build puts them. `install.sh` puts them in `$PREFIX/bin`, which is
`~/.local/bin` unless you say otherwise, and tells you how to add that to your
PATH if it is not already there, which on macOS it is not. Once it is,
`crossover-wheeld` and `crossover-wheelctl` work as written without a path at
all.

## Building

On Linux, which builds and tests everything portable:

```sh
make
```

On macOS the same `make` additionally builds the four probes and the two
command line tools, because the default target names them there.

`make strict` is the same with warnings as errors, and is what CI runs. On
macOS it also builds `crossover-wheel.app`, deliberately: compiling that
Objective-C is the whole of the automated confidence in the application.
`make help` lists the targets.

`make check-mac` syntax checks every macOS only source against the fake
headers in `tests/stubs`: the application, the daemon's HID backend, the boot
switch, `crossover-wheelctl`, `t150boot` and all four probes. It needs clang,
it is not part of `all` or `strict`, and it proves only that those files parse
and are warning clean under the same flags: nothing at all about behaviour. It
exists because they were otherwise checked by being read, and reading does not
find what `-Werror` finds. A change that leaves a parameter unused is a hard
failure of the macOS job, and therefore of the release that job builds, and
one reached that job once.

The stubs declare only what those files name, and they are written from the
real headers rather than from the code. That direction matters: a stub loose
enough to accept whatever the code does turns this check into a mirror, which
is worse than having no check, because it passes. If one drifts, `check-mac`
goes quiet rather than wrong. `tests/stubs/README` says which parts are
hand-written and why the macOS job remains the authority.

Development happens on Linux; the Mac is only needed to run the probes and
the daemon. Because the probe sources cannot be compiled on Linux, CI builds
them on `macos-26` on every push and attaches them as an artifact, so a Mac
is not needed to get a binary either. That runner is named rather than
`macos-latest` because it is also the release the binaries are built for, and
CI checks that the bundle's `LSMinimumSystemVersion` and every binary's
deployment target agree with `MACOS_MIN`.

CI also runs the in-bottle probe rather than only compiling it. It runs on
`windows-latest` against a real loader, and on `ubuntu-latest` under Wine,
which is what a CrossOver bottle is. The Wine job creates a uinput device
carrying the wheel's own USB ids, `tests/fake_wheel.c`, so the probe has
something to enumerate: without one it stops at "no T150 found" and the half
of it that has actually been wrong never runs. With the device present it
enumerates every object, maps each one into the state struct and walks all
twenty one controls, and the job fails if a control does not land where the
data format puts it. That check exists because the probe first shipped
reading buttons at their enumeration offset, which is a different number and
can be negative.

The Wine job also builds and runs the daemon, so the proxy has something to
answer, and the job fails if the proxy does not wrap the wheel. Two things
follow from that. It drives a scripted sequence of real effects through the
proxy and checks the daemon's own packet log against what the sequence asked
for, which is the only place the bytes that reach a wheel are checked by
anything. And it runs the proxy once with nothing telling it where the daemon
is, so the search through `Z:\Users` that a bottle falls back on is
exercised rather than assumed: that path has failed in the field, and its
symptom is a game that runs perfectly while nobody anywhere has force
feedback.

## Setting the wheel up

**Put the wheel's switch in the PS3 position before plugging it in.** The
selector decides which device macOS sees, and it is not a preference: PS3
gives `044f:b65d`, the shared boot identity that `t150boot` takes to
`044f:b677`, which is what this project drives. PS4 gives `044f:b66d`, a
DualShock 4 shaped device running a different protocol that nothing here
applies to. A wheel in the PS4 position is not a wheel this software can drive,
but the menu does recognise it there and says so rather than reporting an empty
bus.

**A Logitech G29 needs the switch on its base at PS3 as well**, for its own
reason: in that position it comes up at the old Driving Force id and the
daemon switches it to its native one, while the PS4 position gives an id
nothing here knows.

**Watch it calibrate.** A healthy T150 sweeps counterclockwise, then
clockwise, then back to centre as soon as it has mains power. If it does not,
Thrustmaster attributes that to power: wall outlet directly rather than a
strip, and USB into the machine rather than a hub.

Two small tools, both macOS only and neither needing root.

**A game must not see the wheel in boot mode.** DirectInput builds a device's
identity out of its vendor and product ids, so the same wheel is two different
devices to a game depending on which one it was enumerated at: `044f:b65d`
comes up as *Thrustmaster FFB Wheel*, the generic boot identity every T-series
wheel shares, and `044f:b677` as the T150. **A game started before the switch
binds to the wrong one, and every button mapped against the other is against
a device it can no longer see** — which looks like the wheel randomly needing
its whole controller configuration done again.

Nothing in the bottle can fix that afterwards: CrossOver carries in whatever
macOS enumerated. The answer is to make sure the switch has happened first.
The application does it, on its own timer and again the moment it starts, so
leaving it running in the menu bar is enough; the daemon does it too on its
own scan. From a terminal it is `t150boot`, before the game rather than after.

**`t150boot`** takes the wheel out of boot mode, which is where it starts and
where sleep, wake and every replug put it back. Nothing else works until that
switch has happened, which is not the same as needing this: the daemon sends
it on every acquire and on its own rescan, and the application on its timer
and on wake, so this is the terminal route rather than a required step:

```sh
./build/bin/t150boot
attachment 0x06, model 0x03  T150
switched, the wheel is at 0xb677
```

It exits 0 when there is nothing at the boot id too, because that is the
ordinary state once a wheel has been switched, so it is safe to run on every
plug-in from a LaunchAgent.

**`crossover-wheelctl`**, which was called `t150ctl` up to version 0.4.7, sets
what the wheel keeps for itself, and does not take it away from a running game.
It sets a T150, or a G923 or a G29 when no T150 is there, a Logitech wheel
taking 40 to 900 degrees and no gain:

```sh
./build/bin/crossover-wheelctl range 270     # three quarters of a turn
./build/bin/crossover-wheelctl autocenter 0  # let go of the wheel completely
./build/bin/crossover-wheelctl leds 5        # every rev light on a G923 or G29
./build/bin/crossover-wheelctl status
```

Autocenter is a progressive spring rather than a constant pull, so a low
setting stiffens the wheel without recentring it. Only `autocenter 0` releases
it; see [`crossover-wheelctl(1)`](man/crossover-wheelctl.1) for why the
protocol's separate enable flag releases nothing.

What `crossover-wheelctl` sets by hand lasts until the daemon states its own.
It states its `-a` spring every time it takes the wheel and every time a game
lets go of it, and its `-r` range, when it was given one, every time a game
connects and after a replug while one is connected. Those two are what the
menu's rows set, so they are what a game finds the wheel at. The rev lights
stay as `crossover-wheelctl` left them until a game connects and says its revs,
or the number the daemon itself last lit changes: it compares with what it
wrote, not with what `crossover-wheelctl` did.

## Running the daemon

`make` builds `build/bin/crossover-wheeld`, which was called `t150d` until it
drove more than the T150. **On macOS it drives the wheel**, through
`IOHIDDeviceSetReport` with a non-seizing open, so CrossOver keeps reading it
throughout:

```sh
./build/bin/crossover-wheeld -v
crossover-wheeld: wheel autocentre released: sent
crossover-wheeld: wheel 044f:b677 open
crossover-wheeld: listening on 127.0.0.1:49713, endpoint .../t150ffb/endpoint
crossover-wheeld: backend macOS HID
```

It does not need root and it does not need the wheel to be plugged in when it
starts: if the wheel is absent, or still at the boot product id, it keeps
looking and picks one up when it appears. **That includes the boot mode
switch**, which it sends itself when it finds nothing at the firmware id, so
`t150boot` is only needed before the daemon is running rather than on every
plug-in.

It does refuse to start beside another daemon already holding the same
endpoint, and refuses before it touches the wheel: taking the wheel scrubs
every effect slot, so a second daemon would do that to a running game before
discovering it was not wanted. Give each one its own `-e` to run two on
purpose.

`crossover-wheel.app` starts and stops the same daemon from the menu bar, with
`-v -w -c` and the settings file the Rotation, Centring spring, Strength,
Effect strengths and Rev lights rows are kept in, and
shows what it knows as an icon. The two halves of that come from different
places: whether the wheel is there it finds out itself, by the same IOKit
lookup `t150boot` uses, on its own timer; whether a program has it is read
from what the daemon prints. It runs the daemon as its own child rather
than connecting to it, because a second client can displace the first and that
would throw a game off the wheel.

`-n` drives nothing and prints every packet instead, as the hex bytes it
would have written, which can be compared with what `probe_setreport` sends.
That is the only behaviour anywhere but macOS.

**A replug takes a few seconds, and most of that is the wheel.** The daemon
notices it has gone, finds it at the boot id, sends the switch and picks it up
again, each step on a half-second scan, so roughly a second and a half is
this software. The rest is the T150: a switched wheel leaves the bus,
enumerates again under its firmware id and runs its own calibration sweep
before it answers anything. Scanning faster would shave a fraction off the
smaller half and burn CPU waiting on the larger one.

**A wheel unplugged mid game comes back on its own.** It returns at the boot
product id, which is where sleep, wake and every replug leave it, so the
daemon switches it the same way `t150boot` does and picks it up on the next
scan. Nothing has to be run by hand any more, and nothing needs a password.
Any model but the T150 is refused rather than sent the T150's switch value;
use `t150boot -V` for those.

**Restarting the daemon under a running game recovers by itself.** The proxy
reconnects on its next force feedback call, at most once a second, and the
first effect the game sends after that brings every other one that was playing
back with it. Before
this, a restarted `crossover-wheeld` cost the game its force feedback until
the game was restarted too, because nothing reachable from a device the game
already holds ever reconnected.

**And a re-start the new daemon refuses is no longer reported as playing.** The
replay used to throw that answer away, so an effect the daemon had never been
told to play was marked as running and every later Download was skipped against
a slot that held nothing. A refusal now clears what the skip compares against
and leaves the start owed, and every start in the proxy goes through the one
place that knows what a refusal means.

**A start the daemon never got is sent by the next upload.** The proxy used to
drop it: `SetParameters` answered the game before it looked at `DIEP_START`, so
one refused upload cost that force for the rest of the run, and nothing
anywhere would ever say it again. It is remembered instead, and paid by the
first upload that reaches the daemon. That memory is the thing that could start
a force the player has since turned off, so it is dropped by everything that
means the game no longer wants it: a stop, an unload, a device reset, a
stop-everything and a pause. It carries which of those it was taken on and how
long ago, so one arriving while the debt was being raised drops it rather than
racing it, and a debt nothing has been able to pay for two seconds is dropped
too. A force arriving late is one thing; a force arriving in a different corner
is another. Only a force without an end that the proxy itself was starting
again, after a pause or for a new daemon, waits for as long as it takes: the
game believes that one is on.

**With the actuators off, a start waits for them.** A game that turns them off
(`DISFFC_SETACTUATORSOFF`) wants a still wheel, and its effects run on without
being felt. The proxy stopped what was playing and then let the next start move
the wheel. What still plays when the game turns them on again is started then.
Being given the wheel again turns them on as well, as it does in DirectInput,
and is felt from the next force the game starts, which is then the only one.
A start during a pause does play, and the device then no longer says it is
paused, so a game that never sends the continue keeps its forces.

**A game that loses the wheel with its window gets a still wheel.** One that
asked for the wheel only while it is in front has it taken away when another
window comes forward, and DirectInput ends the forces with it. Nothing told the
proxy, and the last force stayed on. It now finds out from the game's next read
of the wheel, holds every force back until the game has the wheel again, and
starts what is playing by then. Whether switching away from a game on a Mac
gets as far as this has not been seen.

**A client taking the wheel sets its device gain to full.** The wheel keeps a
gain of its own, nothing here ever set it, and so every force was scaled by
whatever the wheel powered up with or whatever the last process left behind.
Full means do not attenuate, which is also DirectInput's own default, so the
strength ends up where the game's settings put it. A game that wants less
says so with `DIPROP_FFGAIN`, and on a T150 `crossover-wheelctl gain` still
overrides it by hand. The menu's *Strength*, the daemon's `-s`, scales whatever
the game asks for, full included.
Once a game has asked, that is the value put back whenever the wheel is
re-acquired: the proxy sends `DIPROP_FFGAIN` when the game sets it and again
only after it has had to reconnect or was answered an error, so restoring full
scale after a replug used to undo the driver's chosen strength for the rest of
the session, silently. A daemon restarted under a running game is the proxy's
to repair: at its next effect upload to the new daemon it says again whichever
of the gain and the autocenter the game set, and it goes on saying one that
was refused at each upload until it is taken. The game is not told of the
refusal: a game built on SDL would take the wheel for one without a gain.

**The rotation range is `-r`, because no game can ask for it, and the game's
setting and the wheel's own range have to be the same number.** DirectInput
has no property for wheel rotation: on Windows it is set in the vendor's
control panel and a game assumes the wheel is already there, so a game whose
settings say 900 degrees reaches nothing and scales its steering for a range
the wheel is not at. **The T150 is 1080 degrees and Assetto Corsa defaults to
900**, so out of the box they disagree, and the car responds to a given
movement of the hands by 900/1080 of what the game intends.

**Set the game to 1080.** That costs one setting and needs nothing from this
daemon. Measured: the tester did exactly that and reported "the range is
good, it's similar to the normal T150 in Assetto Corsa on windows with the
official drivers", and Assetto Corsa Competizione then detected 1080.

`-r`, and `crossover-wheelctl range`, are the other direction, for driving at a
shorter range than the wheel's own: set the game to 540 and the wheel to 540
and they agree there too. A daemon with a `-r`, which the menu always gives it,
says that one again whenever a game takes the wheel, so with the menu running
pick the range there. **That direction has not been tested under a game.**
The wheel was left at its own 1080 in every session that produced the result
above.

`-r` takes any number one of the daemon's wheels takes, 40 to 1080, because
which wheel is attached is not known when it is read. A number the wheel
found does not take is brought to the nearest it does, with a line saying so
under `-v`: a T150 takes 270 to 1080 and a G923 or a G29 40 to 900, so
`-r 100` gives a T150 its 270 rather than stopping the daemon at startup as
it used to, and `-r 1080` gives the other two their 900.

This README said the opposite until 0.1.27, in bold: do not use `-r` with a
game. That rested on a test which set 270, 900 and 1080 under a game and felt
no difference from any of them, run before the range had ever been confirmed
to reach the wheel at all. It measured a range that was not arriving, not one
that arrives and is unwelcome.

**An upload is answered when it is accepted, not when it reaches the wheel.**
The daemon keeps what each slot should hold and writes it out from a pass
that runs at most once every 4 ms on a T150, and every 2 ms on a G923 or a
G29 while its mixer has something changing, so a game updating a force faster
than that has the superseded values dropped rather than queued, and a game
re-sending an effect it has not changed writes nothing at all.

**`-E` lets that floor be skipped while the writer's queue is empty, and it is
off.** The floor is there to keep a game's frame out of a burst of synchronous
USB transfers, and a writer thread paces itself, so against an empty queue the
floor only delays a force the wheel could have taken now. That was the default
from 0.2.2 to 0.2.5 and is not now: it is the only change to how this
daemon drives the wheel in about thirty releases, and force feedback began
stopping mid session in the release that introduced it, with the wheel found
back at its boot identity, which is what a device does when it resets itself.
Nothing proves the two are connected and the measurement to settle it has not
been made. But nobody has ever felt the early pass help either, so it is not
worth carrying that suspicion by default. See
[A51](docs/RESEARCH.md).

Only effect parameters are treated this way. Starts, stops, resets, the
settings and every path that makes the wheel safe are written the moment they
arrive, because those are things that happen rather than values that hold. With
`-w` one still waiting to go out gives way to a newer one for the same thing. A
write that fails is reported on the next upload, which is the only frame that
can carry it: an error answered to a keepalive would make the proxy drop its
connection for an error that is not one. It is also why the proxy will not skip
an upload once the last one is `ASSUME_MS` old: skipping delays
that report and nothing else carries it. The proxy sends no upload of its own,
so the report waits on the game asking for one.

**The game does not wait for an update of a force that plays.** An answer from
the daemon costs half a millisecond of the thread that asks under Wine, and to
an update it hardly ever says anything, so the proxy sends those from a thread
of its own, always the newest. For a new effect, a start from rest, a stop, a
pause or a reset the game still waits, and the daemon hears of it after every
earlier update of the effects it concerns. The game is not told that an update
was refused, but the next one goes from its own thread, puts right what was
lost, and is answered.

**The proxy skips an upload that would carry what the daemon already has.**
Every `Start` uploads first, so a game that starts an effect as often as it
draws a frame would have two round trips made for one of them to do anything,
and the daemon answers the first by comparing the same bytes and sending the
wheel nothing. It is bounded, and each bound is there for a
reason found the hard way: only while the connection is up and is the one the
effect was uploaded to, only if the game has not reset the device since, only
if nothing has been refused since, never for a ramp, and only while that upload
is younger than `ASSUME_MS`. A ramp is the interesting
one: the wheel has none, so the daemon renders it as a constant it recomputes
as the ramp slides, and for a ramp the bytes being equal does not mean the
daemon's slot is. The daemon puts the level back itself when a ramp is
started, so a skip could no longer strand one; the proxy keeps the exemption
because the two halves ship separately and this one may be talking to a daemon
that still needs it.

One consequence is visible in `-n`: a steady force prints three lines and
then nothing, where it used to print three per update.

**`-w` writes to the wheel from a thread of its own, and that is what the CPU
warning was.** Without it every packet goes out on the thread that also
answers the proxy, so while the daemon sits inside a synchronous
`IOHIDDeviceSetReport` the game was blocked waiting for a reply, on its own
main thread. The tester's overlay showed that thread swinging to 96% while
the physics thread sat flat at 20%, and with `-w` his `CPU OCCUPANCY` warning
is gone. Since then the update of a force that plays waits on a thread of the
proxy's instead, and all else a game asks for still waits on its own.

**The writer's queue coalesces, because the wheel is slower than the
daemon.** The emitter flushes up to four dirty slots, at most once every 4 ms,
and a constant costs two packets, since Thrustmaster's own driver pairs each
update with a control, so a game holding three effects asks for at least 1250
packets a second. The fastest that same driver ever puts two packets on the
wire, in a capture of it playing a DirectX constant force, is 1.344 ms apart:
about 740 a second.
A queue that merely stored the difference spent the session full and delivered
every force a fifth of a second late, which the tester felt as a wheel with no
resistance to a quick turn. So a packet still waiting when a newer one arrives
for the same parameter is replaced by it, where it stands. The wheel holds one
value per parameter and the one it never rendered could not be felt. A play and
a stop for one slot are different parameters that never merge, and only the
newest packet waiting for a given target is merged into, so a repeat cannot
overtake something queued behind it: a stop, a play and a stop for one slot
stay three packets in that order. Three packets are barriers as well, because
they address a slot without sharing its parameters' keys: no parameter packet
merges past a stop that is still waiting, no commit passes the first and
update it belongs behind, and no play passes the parameters it starts. Without
the first a level re-uploaded after a stop reached the wheel ahead of the stop,
a kick in the new direction; without the second a redefinition's commit arrived
before the packets that define it, which is a sequence no wheel has been seen
receiving; without the third a level could reach the wheel with no play after
it, which was felt as a worse force. A play is not a barrier for the levels
behind it, so a modulated constant still coalesces. A G923's or G29's commands
merge by a rule of their own: a command for one of its four slots merges only
into the newest waiting for that slot, a repeated stop is dropped, a stop takes the
place of the force before it, a force of the same kind takes the place of the
one before it, and a load takes the place of a stop only behind another stop,
so the wheel is never handed a new kind of effect over one it still renders
and a slot waits as two commands at most. Its rev lights take the place of the
rev lights waiting, since nothing else addresses them, so a strip changing
faster than the wheel takes writes is one packet waiting. `-v` prints the
merged and refused
counts on
the way out, and after coalescing a refusal means the wheel stopped taking
writes altogether. The first refusal is said when it happens too, because a log
copied off a machine that is still running never reaches the line on the way
out. A refusal is reported to the session as a failed write, so
the effect stays owed and goes again on the next pass; the queue never discards
a packet it has already accepted, because accepting one is what tells the
session it need not keep a copy. The device settings have no copy to keep, so
a refusal the writer counts also has the session state them again: the gain
and the range a game is owed, and the centring spring the wheel should hold,
which is `-a` whenever no game's own is in force. A gain the wheel refused used
to stay wrong for the rest of the session. The gain and the range wait while a
game is quiet, the spring does not, and each goes at most once every 500
milliseconds within a session, so a wheel refusing everything is sent them
about twice a second rather than on every frame. A stop is owed again as well,
for every slot whose last stop the wheel has not been seen to take, at most
every 100 ms: the refusal does not say which packet it was, and a lost stop
used to leave the wheel pulling after the game had gone. A spring still owed
when a game goes is owed by the next one to connect, like a stop the wheel
would not take, and keeps its limit across the change.

That queue is `src/t150d/wirequeue.c`, kept apart from the macOS backend that
uses it so `tests/wirequeue_check.c` can drive every rule in it on a machine
with no wheel and no Mac.

**`-v` says what the game asks for, once a second.** Nothing in this project
recorded that for its whole life; only the bytes going out. A constant gives
its magnitude, direction and gain, and a condition gives its centre,
coefficients, saturations and deadband:

```
crossover-wheeld: slot 2 constant: magnitude -8670, direction 9000, gain 10000
crossover-wheeld: slot 3 damper: centre 0, coeff 9998/9998, saturation 10000/10000, deadband 0
```

A condition is named as the **spring** or **damper** it is rather than as a
condition, because the two are different forces and this line could not tell
them apart. Those are Assetto Corsa's real numbers: a damper at 9998 of
10000, which is the maximum, and the wheel is unstable there. See
[`docs/RESEARCH.md`](docs/RESEARCH.md) A46. The kind shown is what the wheel
was given, after any downgrade, which is reported on its own line. The
autocentre release is logged the same way the gain and the range are, so a
report can tell a packet that was refused from one that was never sent.

A slot that starts or stops says so too, **once per transition rather than
once per call**, because a game may start an already playing slot on every
frame and Assetto Corsa does. What that answers is whether a slot was ever
started at all: an effect uploaded and never started renders nothing, and from
the daemon's side that looks exactly like one the wheel ignores. Both lines are
said after the write and say which way it went, so neither can stand in a
report as evidence for something that never left the daemon, and every release
says which slots it took rather than only the game's own stop.

**A start the daemon turns away says so as well, and that is the half that was
missing.** One hardware report came down to a game whose constant force was
uploaded all session and never played, and the log could not say whether the
game never asked or whether it asked and was refused for a slot the daemon no
longer held. The two were byte for byte identical from here. A refusal now
names the slot and the reason, once for each answer rather than once per call,
so the next report of that shape carries the half the daemon can see. So does a
game changing the device gain, which is the one call that silences every force
on the wheel while leaving a log that looks perfectly healthy. See
[`docs/RESEARCH.md`](docs/RESEARCH.md) A52. The watchdog
carries the silence it measured with it, in milliseconds, which is the only
duration anywhere in an untimestamped log. It separates a game that hitched
just past the deadline from one that stopped for seconds, which read the same
without it.

**A condition's coefficient is held at 80% of what the wheel takes, and this
is the one place the daemon knowingly gives a game less than it asked for.**
The T150's own condition loop is unstable at the top of its range. Measured by
hand with no game, no daemon and no proxy: a damper at 100 makes the wheel buzz
where it is left standing, 99 still buzzes, 90 buzzes more slowly, 80 is
quiet. Not everywhere, and the pattern is the interesting part: it was found
at 0, 135, 270 and 405 degrees, an eighth of the wheel's nominal travel apart,
three of them unprompted and the fourth confirmed when asked (A46). An
oscillation that slows as the gain falls is the wheel fighting itself, not a
resonance.

The encoding is not what is wrong; Thrustmaster's own divisor reaches 100 for
the same request, so the wheel dislikes a value that is faithfully encoded.
What justifies overriding a game here is that nobody can work around it
themselves: Assetto Corsa asks for 9998 of 10000 and its force feedback page
has no damping control at all. The coefficient is **clamped rather than
rescaled**, so a game asking for half strength still gets half strength and
only the top of the range is flattened. The tester's verdict on the difference
at full request: *"about the same, maybe a little less hard"*. See
[`docs/RESEARCH.md`](docs/RESEARCH.md) A46.

**The daemon holds the wheel's input open for as long as it holds the wheel,
client or not.** The firmware renders no effect while no input is open, which
is what [`docs/RESEARCH.md`](docs/RESEARCH.md) A28 established, so the daemon
sends `42 04` whenever it takes the wheel, and again on hello. It sends `42 00`
only on its own way out, not when a client goes: with the input shut the
firmware rests both pedals at maximum, so closing it after every game left the
next one calibrating them fully pressed and reading every press backwards. The
open also outlives the process that sent it (A30), so the moment it takes the
wheel the daemon stops every slot, releases the autocenter and closes the
input before opening it again: a wheel inherited from a crashed daemon, or
from a probe that never cleaned up, arrives still rendering its last effect
and goes quiet at startup rather than at shutdown. The autocenter release is
part of that, because closing the input re-arms the wheel's own centring
spring and would otherwise leave it stiff (A42).

**A game that comes back after the watchdog has fired gets its forces back.**
The watchdog cannot tell a game that has gone from a game that went quiet, so
it assumes the first and makes the wheel limp; a frame arriving afterwards
proves the guess wrong, and the effects it stopped are started again on the
next pass. Nothing did that until now, and nothing else could: the daemon only
ever answers a frame, so no proxy is ever told its slots were released, and a
game that starts an effect once and then only modulates it — which is every
road force — never asks for a start again. Half a second of silence therefore
cost force feedback for the rest of the session, with the daemon still
accepting and writing effect parameters and every layer reporting success. The
recovery is deliberately narrow: only an effect the game had running, only for
a client that speaks again, and never one whose own duration ran out while it
was quiet. See [`docs/RESEARCH.md`](docs/RESEARCH.md) A53.
A centring spring the game had set comes back the same way, at that first
frame: the safe state leaves the wheel at `-a`, so a game that had turned the
spring off used to drive the rest of the session against it.

**A game stuck at full force does not hold the wheel to one side for good.**
Assetto Corsa has done it at a change of online session: it went on asking for
exactly full force one way for nearly six minutes, until it was quit, and
unplugging the wheel did not help because the game asked for the same again. A
constant force that stays at full strength for 15 seconds without any change is
now taken off the wheel until the game asks for a different one. The other
effects stay. The game may still be stuck, so leaving the server or quitting it
is what brings its force feedback back. In five and a half hours of driving in
the log this comes from, no other full force lasted longer than 6 seconds, but
a game that means to hold one for 15 loses it too.

See [`crossover-wheeld(8)`](man/crossover-wheeld.8) for the endpoint file,
the watchdog and the effect downgrades.

## Installing the proxy into a bottle

**`./install.sh` does all of this**, and the rest of this section is what it
does and why, for anyone debugging an install or doing it by hand.

`make dll` cross builds the proxy, and needs `gcc-mingw-w64-x86-64`. It has to
go in the bottle's `system32` rather than beside a game, because SDL reaches
DirectInput through `CoCreateInstance`, which the loader resolves to an
absolute `system32` path and never to a game directory.

Written against CrossOver 26.3.0, which is Wine 11. The paths and the loader
behaviour below were read out of that release rather than remembered.

**It serves 64-bit games only.** The proxy is an x86_64 PE, and a 32-bit
process has its `system32` redirected to `syswow64`, where this is not, and
Wine skips a file whose machine does not match in any case. `file "<game>.exe"`
says which one you have. There is no i386 build.

Two files, two registry values and two lines in the bottle's own configuration:

```sh
CX_ROOT="/Applications/CrossOver.app/Contents/SharedSupport/CrossOver"
SYS32="$HOME/Library/Application Support/CrossOver/Bottles/<name>/drive_c/windows/system32"

# the real implementation, under the name the proxy chain-loads
cp "$CX_ROOT/lib/wine/x86_64-windows/dinput8.dll" "$SYS32/dinput8_orig.dll"

# the proxy, under the name the game and SDL ask for
cp build/bin/t150-dinput8.dll "$SYS32/dinput8.dll"

# the override, once, in the bottle's registry
"$CX_ROOT/bin/wine" --bottle "<name>" --cx-app reg.exe add \
    'HKCU\Software\Wine\DllOverrides' /v dinput8 /t REG_SZ /d native,builtin /f

# and hidraw off for that bottle, read by winebus when the bottle next starts
"$CX_ROOT/bin/wine" --bottle "<name>" --cx-app reg.exe add \
    'HKLM\System\CurrentControlSet\Services\WineBus' \
    /v DisableHidraw /t REG_DWORD /d 1 /f
```

With the bottles moved to another folder, `SYS32` is under that one, and
CrossOver's `wine` has to be told of it: put
`CX_BOTTLE_PATH="<that folder>"` in front of each of the two commands, and of
the one further down that takes the second value out again.

From a release, the proxy is inside the application, at
`crossover-wheel.app/Contents/Resources/t150-dinput8.dll`, in place of
`build/bin/t150-dinput8.dll`. `install.sh` and the application also find a
CrossOver kept in `~/Applications`, or wherever Spotlight knows of one; by
hand, `CX_ROOT` is inside that one. A bottle can move the builtin
directory with `DllPath` in its `cxbottle.conf`, and
`find "$CX_ROOT" -name dinput8.dll` says where it went. One in `i386-windows`
is for 32-bit programs, and the proxy cannot load it.

**Copy CrossOver's builtin, and only that, as `dinput8_orig.dll`.** The
`dinput8.dll` already in `system32` is a placeholder carrying no
implementation, and Wine will not fall back to one; copying the proxy twice
is the other measured mistake, and it fails later and more confusingly.
Check what you copied:

```sh
head -c 128 "$SYS32/dinput8_orig.dll" | strings | head -1
```

`Wine builtin DLL` is right; `Wine placeholder DLL` or a fragment of
`This program cannot be run in DOS mode` is the mistake. It has to be
`-c 128`: the signature starts at byte 64, so `-c 64` shows nothing on any
file, right or wrong.

**Override `dinput8` and nothing else.** The copy still carries the builtin
signature, and Wine refuses a builtin file whose load order says native only,
so an override for `dinput8_orig` breaks the chain-load that no entry at all
resolves correctly.

**Turning hidraw off is the whole bottle, not the wheel.**
`is_hidraw_enabled()` reads `DisableHidraw` before anything else, so it
overrides both the per-device `Hidraw` value under
`...\Services\WineBus\Devices\044f/b677` and the `EnableHidraw` list. With it
set, winebus also never starts its IOHID bus, so every device whose only copy
would have come from that bus is missing from the bottle. A pad SDL enumerates
as well stays, through SDL's copy instead, but loses what only the hidraw route
gives it: for a wheelbase that carries its own PID collection that should be
native force feedback, by the source and not yet tested on one (RESEARCH.md
B12), and the T150's own report descriptor, which
A37 measured all thirteen buttons through, arrives by that route too once the
per-device value above is set or the `EnableHidraw` list names it; without
either, the T150 takes SDL whatever hidraw is set to. `--keep-hidraw`, or
unticking the box, is how a bottle keeps the route open. To undo it afterwards:

```sh
"$CX_ROOT/bin/wine" --bottle "<name>" --cx-app reg.exe delete \
    'HKLM\System\CurrentControlSet\Services\WineBus' /v DisableHidraw /f
```

winebus reads the value in `bus_options_init()` when the bottle boots, so
either way a bottle that is already running keeps the route it started with.

**For one run rather than for good**, pass `--dll dinput8=n,b` instead of
touching the registry. Exporting `WINEDLLOVERRIDES` does nothing: CrossOver's
wine wrapper deletes it from the environment and honours only `--dll`.

**The proxy's environment.** `T150_DEBUG=1` makes it say what it is doing
on stderr, `T150_DEBUG=0` is the same as leaving it out, and `T150_ENDPOINT` points it at the daemon's endpoint file.
Unset, the proxy finds the file itself: it tries
`Library\Application Support\t150ffb\endpoint` in the home folder Wine says
it runs in, then in `Z:\Users\<USERNAME>` and then in every home under
`Z:\Users`, because a CrossOver bottle's Windows user is
named `crossover` whoever owns the Mac, which is exactly how test 17's
proxy missed a running daemon (A36). A proxy from release 0.1.3 or older
only tries `Z:\Users\<USERNAME>`, so with one of those, set `T150_ENDPOINT`
explicitly.

Stderr goes nowhere when Steam relaunches the game, which test 16 showed is
where the interesting lines vanish. `T150_LOG` names a file the proxy
appends the same lines to, from every process, so a Steam-launched game
leaves a trace:

```ini
[EnvironmentVariables]
"SDL_JOYSTICK_HIDAPI" = "0"
"SDL_JOYSTICK_MFI" = "0"
"T150_DEBUG" = "1"
"T150_LOG" = "Z:\\Users\\<you>\\Library\\Application Support\\t150ffb\\proxy.log"
```

On a G923 or a G29, the same log names the first sixteen `Escape` calls a game
makes on the wheel that are not its revs, command, sizes and the start of the
data, and says when it finds a game's revs, so a log from a game nobody has
looked at yet says which way, if any, it would light the rev lights.

That is the bottle's `cxbottle.conf`, which every launch reads, including
from the CrossOver window; from a terminal, `--env` sets the same things for
one run. The `SDL_JOYSTICK_HIDAPI` line is what puts the wheel in the bottle
at all, and `install.sh` writes it and the `SDL_JOYSTICK_MFI` line for you,
keeping a `.crossover-wheel.bak` beside the file; the SDL that CrossOver 26
bundles drops Thrustmaster wheels without the first (RESEARCH.md B11). The
second is for the wheel missing on macOS 27, suspected and not yet confirmed
(E9). It also turns off SDL's GameController backend for every pad in that
bottle. By the source, that costs a pad Apple supports its rumble there,
except a DualShock 4 or DualSense in a bottle that keeps hidraw on, which
comes in through hidraw instead. It costs an Xbox One or Series controller
its place in the bottle altogether: SDL's IOKit backend refuses those, and
SDL's HIDAPI layer, which the first line has turned off, takes only
Bluetooth ones. Neither has been seen on hardware.

**Leave `T150_DEBUG` and `T150_LOG` off unless you are diagnosing
something.** With logging on the proxy writes a line for every
`GetCapabilities` a game makes, which is one per poll: test 30 produced 84146
lines in a session (A41).

The proxy's `OutputDebugString` lines also surface in a terminal run with
`--debugmsg +debugstr`.

`T150_PEDALS` turns on the pedal corrections, and the default is none of
them: input is forwarded untouched. The T150 labels its pedals against the
common convention and rests them at maximum, but a game that binds pedals
by asking you to press them resolves both by itself, and correcting them
underneath such a game re-crosses what it got right. Set `swap` for the
labels, `invert` for the rest position or `full` for both, in a game that
assumes the convention and cannot rebind. The proxy logs its version and
these settings when it wraps the wheel.

On a G923 or a G29 the same words act on the accelerator and the brake and
leave the clutch alone. That is worked out from the wheels' descriptors and
has not been tried on either ([`docs/RESEARCH.md`](docs/RESEARCH.md) G17).

`windows` is for a game that comes with its own profile for the wheel and
looks for the pedals where Windows has them:

| | accelerator | brake | clutch |
|---|---|---|---|
| G923, G29 | Y | Rz | first slider |
| T150 | Rz | Y | first slider |

A bottle has most of them on other axes, so without it such a profile for a
G923 or a G29 finds the clutch where it looks for the accelerator. It holds
for every game that shares the setting: one whose pedals were bound before can
look for the accelerator on an axis that is gone, which reads as pressed or
half pressed, until they are bound again. The G29's layout is the one games
ship for it, and the G923's is taken to be the same. The T150's is the least
certain: the one usable source found for it has the accelerator and the clutch
the other way round. No wheel has been tried with it
([`docs/RESEARCH.md`](docs/RESEARCH.md) G19).

`T150_BRAKE` ends the brake's travel early: at `70` the game reads full
braking at 70% of it, and in proportion before that. It takes a whole number
from 10 to 100, and anything else is the whole travel, which is the default.
It is for any of the three wheels, and has been tried on none of them yet
([`docs/RESEARCH.md`](docs/RESEARCH.md) G18).

The menu's *Pedals* and *Brake* rows set the two for every bottle at once:
each is kept in a file, `pedals` or `brake`, beside the daemon's endpoint,
where each bottle's proxy finds it the way it finds the endpoint, so nothing
is written into a bottle. A bottle whose own settings name `T150_PEDALS` or
`T150_BRAKE` keeps that one. They are read when a game creates the wheel, so
they take effect from the next game started with the daemon running; without
it the proxy leaves the wheel alone. A bottle's proxy from before a row
ignores it until *Update the install in* has brought that bottle up to date.
A game that reads the wheel in a data format of its own gets the Windows
layout, but not the other corrections or *Brake*, and the proxy's log says so
when one does.

**Check the install without a game:**

```sh
"$CX_ROOT/bin/wine" --bottle "<name>" --debugmsg +loaddll --env "T150_DEBUG=1" \
    --cx-app regsvr32.exe dinput8.dll
```

`regsvr32` calls `DllRegisterServer`, which the proxy forwards, so this loads
the whole chain and nothing else. Two lines say it worked: `dinput8.dll` as
`native`, which is the proxy, and `dinput8_orig.dll` as `builtin`, which is
the implementation behind it, with the builtin's own imports (`hid.dll`,
`setupapi.dll`, `comctl32.dll`, `oleaut32.dll`) loading between the two. That
is exactly
what a passing run printed on real hardware in test 14.

The failure signature is `dinput8_orig.dll` loading as `native`: the tag
comes from the file's own bytes, so `native` there means the wrong file is
beside the proxy, whatever the file listing claims. And a
`Failed to register` from regsvr32 with both lines present would be a
registration problem, not a chain-load one; without the `dinput8_orig.dll`
line it is the chain-load, and `T150_DEBUG=1` names it on stderr.

Exporting `WINEDEBUG` does nothing either. The wrapper sets `WINEDEBUG=-all`
unless it is given `--debugmsg` or finds `CX_DEBUGMSG` in the environment, so
a silent run is the wrapper and not the loader.

**A CrossOver upgrade leaves the proxy in place**, because Wine only
overwrites `system32` files that are still placeholders. `dinput8_orig.dll`
stays at the Wine version it was copied from, so copy it again after an
upgrade.

All of this has run in a real bottle, with a game driving a wheel through it,
and CI resolves the same chain in a Wine prefix on every push.

## Scope

The Thrustmaster T150, on macOS 26 or newer, on Apple Silicon, and two
Logitech wheels that speak the classic Logitech protocol, the G923
PlayStation edition, which is tested and works, and the G29, whose support is
written and tested in simulation but has never run on one. Other Thrustmaster
wheels, and the Logitech wheels that speak HID++, the G923 Xbox edition and
the G920 among them, are out of scope by choice, not by accident. The HID++
wheels and Thrustmaster's T300 family use different wire protocols. The TMX
takes the T150's packets, going by the Linux driver that serves both, but
nobody has tried one here. Section G of
[`docs/RESEARCH.md`](docs/RESEARCH.md) records what the G923's two editions
and the G29 need, and why the two editions of the G923 need different work.

The daemon switches a G923 from the `046d:c267` it comes up as to
`046d:c266`, picks it off the bus there, preferring a T150 when both are
there as it looks, and drives it through a host mixer, with or without `-w`,
so the menu bar app drives one too, and the proxy wraps it. A G923 has been
tested and works, but which of these paths that covered is not recorded, nor
any measurement: [PROBES.md](docs/PROBES.md) has the ones still worth taking.

The Logitech G29 speaks the same protocol and is driven the same way. With
the switch on its base at PS3 it comes up as `046d:c294`, the old Driving
Force id, which other Logitech wheels share; the daemon tells a G29 there by
its release number, switches it, and drives it at `046d:c24f`, and the proxy
wraps it under an instance GUID of its own. The PS4 position is not handled.
No G29 has been near this: PROBES.md has its first session
(RESEARCH.md G15).

Both have five rev lights, which DirectInput has no call for, so the proxy
reads the engine's revs where a game leaves them and the daemon lights the
strip as they climb to the redline, as a bar or as shift lights (the menu's
*Rev lights*). Two places are read: the
`Escape` a game sends on the wheel's device for Logitech's driver, which
another project measured Assetto Corsa EVO sending on another Logitech wheel,
and the shared memory Assetto Corsa and Competizione publish. A game that
says its revs neither way leaves the strip dark. None of this is confirmed on
either wheel, nor in any game here (RESEARCH.md G16).

In the bottle, DirectInput 8 games and SDL games both count: SDL implements
Windows force feedback over DirectInput 8, so the same proxy serves both, as
long as it is installed where SDL's `CoCreateInstance` will find it.

XInput does not count, and cannot: it carries two rumble motors rather than
force feedback effects, so a wheel offered there would get none. None of the
three wheels is offered there in any case. By its source, CrossOver 26.3.0's
winebus gives XInput only Microsoft's pads, what SDL takes for a game
controller and not a wheel, and what has six axes and at least fourteen
buttons. SDL lists all three as wheels, and they have four axes (B15).

**A game that does not load `system32`'s `dinput8.dll` is out of reach, and an
absent proxy log is how you find out.** With `T150_LOG` set, a game that never
writes a line never loaded the proxy, and no amount of daemon work will reach
it. That test costs one launch and is worth running before investigating any
game's force feedback.

**The cheapest form of that test is the daemon's own log, not the proxy's.**
`crossover-wheeld -v` prints `client connected from port N` whenever a proxy
reaches it, and that needs no environment variable, no file path and nothing
from a game launcher, so nothing about a launcher's configuration can spoil
it.

**Dakar Desert Rally is out of reach, and this is now measured rather than
suspected.** It steers the car, so the wheel reaches it, and the daemon
records no connection at all while it runs. It is in the same bottle as
Assetto Corsa, which drives the wheel through the same proxy, and Heroic
launches it with CrossOver's own Wine rather than its own. So the proxy is
present and working in that prefix and the game simply never loads
`dinput8.dll`: it asks for its wheel some other way, and neither of the other
ways carries DirectInput force feedback. No work here reaches it.
[`docs/RESEARCH.md`](docs/RESEARCH.md) A48.

Native macOS games are close to unreachable: no public API drives an
arbitrary HID wheel, and library validation blocks injecting into signed
games. The one exception is Euro Truck Simulator 2 and American Truck
Simulator, which load third-party telemetry plugins, and even there the game
sends no forces, so any plugin has to invent them from telemetry.

The T150 renders constant force, square, triangle, sine, both sawtooths,
spring and damper in hardware, all eight named by Thrustmaster's own Windows
driver. Friction, inertia and ramp are not in its protocol. Those are
downgraded rather than refused, because a game that gets a refusal from
`CreateEffect` may disable force feedback altogether.

## Prior art

- [scarburato/t150_driver](https://github.com/scarburato/t150_driver) and
  [hid-tminit](https://github.com/scarburato/hid-tminit), **where nearly every
  wire constant here comes from**. This project did not work the T150's
  protocol out; it read it there, checked it against Thrustmaster's own
  Windows driver, and found four things to correct
  ([`docs/RESEARCH.md`](docs/RESEARCH.md) A40). The exceptions are two
  waveform type codes that neither Linux driver has: `0x4020` and `0x4021`
  were inferred from being contiguous with the codes that are known, and both
  have since oscillated on hardware. The effect table in Thrustmaster's driver
  says which is which: `0x4020` is the square and `0x4021` the triangle.

Work on other wheels, including the commercial product that ships this same
architecture, is in [`docs/RESEARCH.md`](docs/RESEARCH.md) section F.

## Support

This is unpaid work on hardware nobody else supports on this platform, and it
exists because one person kept plugging a wheel in and reporting what happened.
If it saved you an evening:

<a href="https://www.paypal.me/RenaudAllard">
  <img src="https://img.shields.io/badge/PayPal-Donate-blue.svg?logo=paypal&style=for-the-badge" alt="Donate with PayPal"/>
</a>

A bug report with a log in it is worth just as much.

## License

BSD-2-Clause. See [`LICENSE`](LICENSE).
