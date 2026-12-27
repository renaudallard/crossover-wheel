#!/bin/sh
#
# install.sh - put crossover-wheel where macOS and a CrossOver bottle expect it.
#
# Two halves, because the software has two halves. The macOS binaries go
# somewhere on your PATH; the proxy goes inside a bottle, next to the builtin
# it chain-loads, with a registry override telling Wine to prefer it. The
# second half is the part nobody gets right by hand: the file to copy as
# dinput8_orig.dll is CrossOver's builtin and not the placeholder of the same
# name already sitting in system32, and copying the wrong one fails later and
# more confusingly than it fails here.
#
# Written for /bin/sh. macOS ships bash 3.2 and zsh and there is no reason to
# need either.
#
# Copyright (c) 2026 Renaud Allard
# SPDX-License-Identifier: BSD-2-Clause

set -eu

SELF=${0##*/}
PREFIX=${PREFIX:-$HOME/.local}
BOTTLE=""
DLL=""
DRYRUN=0
WANT_BOTTLE=1
WANT_BINARIES=1
WANT_APP=1
WANT_HIDRAW_OFF=1

MACOS_BINARIES="crossover-wheeld crossover-wheelctl t150boot probe_hid
    probe_setreport probe_ep0 probe_intr"

usage()
{
	cat >&2 <<EOF
usage: $SELF [-n] [-p prefix] [-b bottle] [-d dll] [--no-bottle] [--no-binaries]
              [--no-app] [--keep-hidraw]

  -p prefix      where the macOS binaries go (default $HOME/.local)
  -b bottle      which CrossOver bottle to install the proxy into, by name.
                 Without this you are shown a list and asked.
  -d dll         path to t150-dinput8.dll. Found automatically if it is
                 beside this script or under build/bin.
  -n             say what would happen and change nothing
  --no-bottle    install only the macOS binaries and crossover-wheel.app
  --no-binaries  install only the proxy into a bottle
  --no-app       do not install crossover-wheel.app
  --keep-hidraw  leave the bottle's hidraw setting alone. Without this the
                 bottle is told not to use hidraw, which the wheel needs
  -h             this

Environment: PREFIX, CX_ROOT and BOTTLE_ROOT override the paths above, which
is how this is tested on a machine that is not a Mac.
EOF
	exit 2
}

# CrossOver itself, which runs from any folder: the usual one, the person's own,
# or wherever macOS knows it to be. The application runs this script and has no
# way to be told a path.
if [ -z "${CX_ROOT:-}" ]; then
	cx=/Applications/CrossOver.app
	[ -d "$cx" ] || cx=$HOME/Applications/CrossOver.app
	[ -d "$cx" ] || cx=$(mdfind \
	    'kMDItemCFBundleIdentifier == "com.codeweavers.CrossOver"' \
	    2>/dev/null | while IFS= read -r p; do
		[ -d "$p/Contents/SharedSupport/CrossOver" ] || continue
		printf '%s\n' "$p"
		break
	done)
	CX_ROOT=${cx:-/Applications/CrossOver.app}/Contents/SharedSupport/CrossOver
fi

# Where CrossOver keeps its bottles. Its settings can move them, since version
# 24, and BottleDir is the preference CodeWeavers gives for that.
if [ -z "${BOTTLE_ROOT:-}" ]; then
	BOTTLE_ROOT=$(defaults read com.codeweavers.CrossOver BottleDir \
	    2>/dev/null) || BOTTLE_ROOT=
	case $BOTTLE_ROOT in
	"~"/*)	BOTTLE_ROOT=$HOME/${BOTTLE_ROOT#*/} ;;
	"")	BOTTLE_ROOT=$HOME/Library
		BOTTLE_ROOT="$BOTTLE_ROOT/Application Support/CrossOver/Bottles"
		;;
	esac
fi

say()   { printf '%s\n' "$*"; }

# macOS gates an application reaching inside another application's bundle, and
# CrossOver's builtin dinput8.dll is inside CrossOver.app. Blocked, it does not
# announce itself: the file simply cannot be read, which looks exactly like it
# not being there. Saying this is the difference between a person granting one
# permission and a person concluding the installer is broken.
app_management_hint()
{
	warn ""
	warn "If this was run from the crossover-wheel application, macOS has"
	warn "most likely blocked it from reaching inside CrossOver.app."
	warn "Open System Settings, Privacy and Security, App Management, turn"
	warn "on crossover-wheel, and try again."
	warn ""
	warn "Running this script from a terminal instead is the other way"
	warn "round it, since a terminal already has that permission."
}
step()  { printf '\n==> %s\n' "$*"; }
warn()  { printf '%s: %s\n' "$SELF" "$*" >&2; }
die()   { warn "$*"; exit 1; }

# What writes goes through here, or asks DRYRUN itself, so a run with -n writes
# nothing. It still prints what every step says, so no step may say that it was
# done.
run()
{
	if [ "$DRYRUN" -eq 1 ]; then
		printf '  would: %s\n' "$*"
		return 0
	fi
	"$@"
}

# Copy $1 beside where it is to go, $2, for a rename to put it there. Written in
# place, a copy that stopped half way left neither the old file nor the new one,
# and one that is a link was written to whatever it leads to.
stage()
{
	cp "$1" "$2.new" && return 0
	rm -f "$2.new"
	return 1
}

# A Wine builtin says so in its DOS stub, starting at byte 64. Reading 128
# bytes covers it; 64 covers nothing on any file, right or wrong.
is_wine_builtin()
{
	head -c 128 "$1" 2>/dev/null | LC_ALL=C grep -a -q 'Wine builtin DLL'
}

# A file Wine put there itself: a builtin, or the placeholder it keeps in
# system32 for one. Every CrossOver has them, so none is worth keeping.
is_wines_own()
{
	head -c 128 "$1" 2>/dev/null |
	    LC_ALL=C grep -a -E -q 'Wine (builtin|placeholder) DLL'
}

# The machine a PE was built for, as four hex digits, or nothing when the file
# cannot be read as one. The DOS header carries the offset of the PE signature
# at byte 60, and the machine word is the first field after that signature.
pe_machine()
{
	off=$(od -An -tu4 -j60 -N4 "$1" 2>/dev/null | tr -d ' ')
	case ${off:-x} in
	''|*[!0-9]*)	return 1 ;;
	esac
	[ "$off" -gt 0 ] || return 1

	od -An -tx2 -j$((off + 4)) -N2 "$1" 2>/dev/null | tr -d ' \n'
}

# Our proxy is a PE, and carries strings no builtin has. Both halves matter:
# this repository's own README mentions T150_ENDPOINT, so the marker alone
# says yes to a text file, and -d pointed at the wrong thing should fail here
# rather than inside a game.
is_our_proxy()
{
	[ "$(head -c 2 "$1" 2>/dev/null)" = "MZ" ] || return 1
	LC_ALL=C grep -a -q 'T150_ENDPOINT' "$1" 2>/dev/null
}

while [ $# -gt 0 ]; do
	case $1 in
	-p)	[ $# -ge 2 ] || usage; PREFIX=$2; shift 2 ;;
	-b)	[ $# -ge 2 ] || usage; BOTTLE=$2; shift 2 ;;
	-d)	[ $# -ge 2 ] || usage; DLL=$2; shift 2 ;;
	-n)	DRYRUN=1; shift ;;
	--no-bottle)	WANT_BOTTLE=0; shift ;;
	--no-binaries)	WANT_BINARIES=0; shift ;;
	--no-app)	WANT_APP=0; shift ;;
	--keep-hidraw)	WANT_HIDRAW_OFF=0; shift ;;
	-h|--help)	usage ;;
	*)	warn "unknown argument: $1"; usage ;;
	esac
done

[ "$WANT_BINARIES" -eq 1 ] || [ "$WANT_BOTTLE" -eq 1 ] ||
    die "--no-bottle and --no-binaries together leave nothing to do"

# Where we were run from, so a release archive and a source tree both work.
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -d "$here/build/bin" ]; then
	SRC=$here/build/bin
	MAN=$here/man
else
	SRC=$here
	MAN=$here
fi

################################################################
# The macOS binaries.
################################################################

# Take away a program or a page an earlier install left under its old name. Left
# there, the old program would go on running for anyone who types it.
remove_renamed()
{
	if [ -f "$1" ] || [ -L "$1" ]; then
		say "  removing $1, now $2"
		run rm -f "$1"
	fi
}

install_binaries()
{
	step "macOS binaries into $PREFIX"

	missing=
	for b in $MACOS_BINARIES; do
		[ -f "$SRC/$b" ] || missing="$missing $b"
	done
	if [ -n "$missing" ]; then
		warn "not found in $SRC:$missing"
		die "run make first, or run this from an extracted release"
	fi

	run mkdir -p "$PREFIX/bin" "$PREFIX/share/man/man1" \
	    "$PREFIX/share/man/man7" "$PREFIX/share/man/man8"

	# Renamed into place, because one of them may be running: macOS checks
	# a program's signature page by page as it is read, and kills one whose
	# file was written over.
	for b in $MACOS_BINARIES; do
		if [ "$DRYRUN" -eq 1 ]; then
			run cp "$SRC/$b" "$PREFIX/bin/$b"
		elif stage "$SRC/$b" "$PREFIX/bin/$b"; then
			chmod 755 "$PREFIX/bin/$b.new"
			mv -f "$PREFIX/bin/$b.new" "$PREFIX/bin/$b"
		else
			die "could not copy $b, the old one is unchanged"
		fi
		say "  $b"
	done

	# Downloaded through a browser these are quarantined and macOS refuses
	# to run them, because they are not notarized. Harmless where there is
	# no quarantine to clear.
	if command -v xattr >/dev/null 2>&1; then
		say "  clearing the quarantine"
		for b in $MACOS_BINARIES; do
			run xattr -d com.apple.quarantine \
			    "$PREFIX/bin/$b" 2>/dev/null || :
		done
	fi

	# Both were renamed because they no longer serve the T150 alone.
	remove_renamed "$PREFIX/bin/t150d" crossover-wheeld
	remove_renamed "$PREFIX/share/man/man8/t150d.8" crossover-wheeld
	remove_renamed "$PREFIX/bin/t150ctl" crossover-wheelctl
	remove_renamed "$PREFIX/share/man/man1/t150ctl.1" crossover-wheelctl

	for m in "$MAN"/*.1 "$MAN"/*.7 "$MAN"/*.8; do
		[ -f "$m" ] || continue
		case $m in
		*.1) run cp "$m" "$PREFIX/share/man/man1/" ;;
		*.7) run cp "$m" "$PREFIX/share/man/man7/" ;;
		*.8) run cp "$m" "$PREFIX/share/man/man8/" ;;
		esac
	done
	say "  man pages"

	case ":$PATH:" in
	*":$PREFIX/bin:"*)	;;
	*)	say ""
		say "  $PREFIX/bin is not on your PATH. Add this to your shell:"
		say "    export PATH=\"\$PATH:$PREFIX/bin\"" ;;
	esac
}

################################################################
# The proxy, into a bottle.
################################################################

find_dll()
{
	[ -n "$DLL" ] && { [ -f "$DLL" ] || die "no such file: $DLL"; return; }

	for c in "$here/t150-dinput8.dll" "$SRC/t150-dinput8.dll" \
	    "$here/build/bin/t150-dinput8.dll"; do
		if [ -f "$c" ]; then
			DLL=$c
			return
		fi
	done

	warn "t150-dinput8.dll not found beside this script"
	warn "the disk image carries it inside crossover-wheel.app, under"
	warn "Contents/Resources; point at that copy with -d, or build one"
	die "with: make dll   (needs mingw-w64, so not on a Mac)"
}

# Bottles are directories with a cxbottle.conf in them.
choose_bottle()
{
	[ -d "$BOTTLE_ROOT" ] || die "no bottles directory at $BOTTLE_ROOT"

	set --
	for d in "$BOTTLE_ROOT"/*; do
		[ -f "$d/cxbottle.conf" ] || continue
		set -- "$@" "${d##*/}"
	done
	[ $# -gt 0 ] || die "no bottles found under $BOTTLE_ROOT"

	if [ -n "$BOTTLE" ]; then
		for b in "$@"; do
			[ "$b" = "$BOTTLE" ] && return
		done
		# Or the same folder: a name with an accent has two spellings,
		# a Mac finds the folder by both, and the application only ever
		# passes one.
		for b in "$@"; do
			[ "$BOTTLE_ROOT/$b" -ef "$BOTTLE_ROOT/$BOTTLE" ] ||
			    continue
			BOTTLE=$b
			return
		done
		die "no bottle named '$BOTTLE' under $BOTTLE_ROOT"
	fi

	if [ $# -eq 1 ]; then
		BOTTLE=$1
		say "  one bottle found: $BOTTLE"
		return
	fi

	say ""
	say "Which bottle is the game in?"
	i=0
	for b in "$@"; do
		i=$((i + 1))
		printf '  %d) %s\n' "$i" "$b"
	done
	printf 'bottle [1-%d]: ' "$i"

	if ! read -r reply; then
		die "no answer and no -b given, stopping"
	fi
	case $reply in
	''|*[!0-9]*)	die "not a number: $reply" ;;
	esac
	[ "$reply" -ge 1 ] && [ "$reply" -le $# ] || die "out of range: $reply"

	# Stop at the one that was chosen rather than walking past it. Letting
	# the loop run to the end left the function returning the status of the
	# last comparison, which is false for every choice but the last, and
	# set -e turned that into the whole install exiting without a word.
	i=0
	for b in "$@"; do
		i=$((i + 1))
		if [ "$i" -eq "$reply" ]; then
			BOTTLE=$b
			break
		fi
	done
}

# The builtin the proxy can hand over to. A tree may hold one for 32-bit
# programs too, with the same name and the same marker, and a 64-bit DLL cannot
# load that.
is_64bit_builtin()
{
	case $(pe_machine "$1") in
	8664|aa64)	is_wine_builtin "$1" ;;
	*)		return 1 ;;
	esac
}

# CrossOver can move its builtins with DllPath in cxbottle.conf, so look
# rather than assume. It holds a list of folders, which may name ${CX_ROOT} and
# ${HOME}, and Wine looks for its 64-bit DLLs both in x86_64-windows under each
# and in the folder itself.
find_builtin()
{
	list=$(sed -n 's/^"*DllPath"* *= *"*\([^"]*\)"*.*/\1/p' \
	    "$1/cxbottle.conf" 2>/dev/null | head -1)
	asked=$list

	while [ -n "$list" ]; do
		d=${list%%:*}
		case $list in
		*:*)	list=${list#*:} ;;
		*)	list= ;;
		esac
		case $d in
		'')		continue ;;
		'${CX_ROOT}'*)	d=$CX_ROOT${d#'${CX_ROOT}'} ;;
		'${HOME}'*)	d=$HOME${d#'${HOME}'} ;;
		"~"/*)		d=$HOME/${d#*/} ;;
		esac
		for c in "$d/x86_64-windows/dinput8.dll" "$d/dinput8.dll"; do
			if [ -f "$c" ] && is_64bit_builtin "$c"; then
				printf '%s\n' "$c"
				return 0
			fi
		done
	done
	if [ -n "$asked" ]; then
		warn "this bottle's DllPath, $asked,"
		warn "leads to no 64-bit builtin dinput8.dll,"
		warn "taking the one of CrossOver itself"
	fi

	c=$CX_ROOT/lib/wine/x86_64-windows/dinput8.dll
	if [ -f "$c" ] && is_64bit_builtin "$c"; then
		printf '%s\n' "$c"
		return 0
	fi

	found=$(find "$CX_ROOT" -name dinput8.dll 2>/dev/null | while read -r f; do
		is_64bit_builtin "$f" && { printf '%s\n' "$f"; break; }
	done)
	[ -n "$found" ] || return 1
	printf '%s\n' "$found"
}

# The bottle's environment has to hold both of these at 0, each for a
# different way SDL can lose the wheel. SDL_JOYSTICK_HIDAPI, RESEARCH.md
# B11: SDL's HIDAPI layer claims a Thrustmaster wheel and then drops it.
# SDL_JOYSTICK_MFI, E9: SDL hands any device Apple's GameController framework
# says it supports to a backend that has no racing wheels, which is the
# suspected reason the wheel is gone on macOS 27.
BOTTLE_ENV="SDL_JOYSTICK_HIDAPI SDL_JOYSTICK_MFI"

# Whether the bottle's own setting rules the install out, asked without
# writing anything so that it can be asked before anything has been.
#
# The value is the whole point, so match the value. Grepping for the name alone
# said "already set, left alone" for a line that says the opposite, and for
# SDL_JOYSTICK_HIDAPI_PS3, and for a commented out one. At anything but 0 the
# variable does what it is listed for above, so reporting success there is
# reporting success for an install that cannot work.
env_already_zero()
{
	grep -Eq "^[[:space:]]*\"?$2\"?[[:space:]]*=[[:space:]]*\"?0\"?[[:space:]]*\$" \
	    "$1" 2>/dev/null
}

check_bottle_env()
{
	conf=$1

	for v in $BOTTLE_ENV; do
		env_already_zero "$conf" "$v" && continue
		grep -Eq "^[[:space:]]*\"?$v\"?[[:space:]]*=" \
		    "$conf" 2>/dev/null || continue

		warn "$v is set to something other than 0 in"
		warn "  $conf"
		die "the wheel can be missing from the bottle without it at 0. Change that line, or delete it and run this again"
	done
}

# A copy of the bottle's configuration with the mode it has: one that only its
# owner could read came back readable by everybody. Never into a file that is
# there, whose own mode would stay, and not with cp -p, which on macOS copies
# the lock Finder can put on a file as well.
copy_conf()
{
	rm -f "$2"
	(umask 0; cp "$1" "$2") && return
	rm -f "$2"
	return 1
}

# Every variable of BOTTLE_ENV that is not already 0 goes in
# [EnvironmentVariables], in one rewrite. Runs last, with check_bottle_env
# having already ruled out the one value this cannot put right: the writing
# has to stay after the copies, or a run that stops at one of them would leave
# the bottle's own configuration edited while saying nothing was changed in it.
set_bottle_env()
{
	conf=$1
	missing=

	for v in $BOTTLE_ENV; do
		if env_already_zero "$conf" "$v"; then
			say "  $v is already 0, left alone"
		else
			missing="$missing $v"
		fi
	done
	[ -n "$missing" ] || return 0

	if [ "$DRYRUN" -eq 1 ]; then
		for v in $missing; do
			say "  would add $v=0 to $conf"
		done
		return
	fi

	# Written beside it and renamed over it, never in place. A redirection
	# truncates the target before awk has read a byte, so anything that
	# stopped awk part way through left the bottle's own configuration as a
	# fragment: measured under /bin/sh, an awk that exits non-zero after one
	# line leaves a nine byte cxbottle.conf and set -e ends the script
	# without a word about it. rename is what makes it all or nothing.
	copy_conf "$conf" "$conf.crossover-wheel.bak" &&
	    copy_conf "$conf" "$conf.crossover-wheel.new" &&
	    chmod u+w "$conf.crossover-wheel.new" ||
	    die "could not copy $conf, which is unchanged"
	awk -v vars="$missing" '
		function add(	n, i, v) {
			n = split(vars, v, " ")
			for (i = 1; i <= n; i++)
				print "\"" v[i] "\" = \"0\""
		}
		/^\[EnvironmentVariables\]/ {
			print; add()
			done = 1; next
		}
		{ print }
		END {
			if (!done) {
				print ""
				print "[EnvironmentVariables]"
				add()
			}
		}
	' "$conf.crossover-wheel.bak" > "$conf.crossover-wheel.new" || {
		rm -f "$conf.crossover-wheel.new"
		die "could not rewrite $conf, which is unchanged"
	}
	[ -w "$conf" ] || chmod u-w "$conf.crossover-wheel.new"
	mv -f "$conf.crossover-wheel.new" "$conf"
	for v in $missing; do
		say "  $v=0 added"
	done
	say "  (old file kept as .crossover-wheel.bak)"
}

# Keep a file nobody else has a copy of before it is replaced, and refuse when
# another one was kept before it. The same one put back by hand is no other, and
# nor is one of Wine's, which earlier versions of this kept.
keep_backup()
{
	if ! [ -f "$1.crossover-wheel.bak" ] ||
	    is_wines_own "$1.crossover-wheel.bak"; then
		say "  keeping the old ${1##*/} as .crossover-wheel.bak"
		if [ "$DRYRUN" -eq 1 ]; then
			run cp "$1" "$1.crossover-wheel.bak"
		elif stage "$1" "$1.crossover-wheel.bak"; then
			mv "$1.crossover-wheel.bak.new" \
			    "$1.crossover-wheel.bak"
		else
			die "could not keep $1, which is unchanged"
		fi
	elif cmp -s "$1" "$1.crossover-wheel.bak"; then
		say "  the old ${1##*/} is already kept as .crossover-wheel.bak"
	else
		warn "${1##*/} is neither the proxy nor one of Wine's, and a"
		warn "backup of an earlier one already exists. Overwriting it"
		warn "would lose a file nobody else has a copy of."
		die "move $1 aside yourself first"
	fi
}

# $1 as a shell reads it, whatever is in it.
quoted()
{
	printf "'%s'" "$(printf '%s\n' "$1" | sed "s/'/'\\\\''/g")"
}

# One value in the bottle's registry: the key, the name, the type and the value,
# and what to say once it is there. One that cannot be set does not stop the
# rest, so that whoever finishes by hand has only this left to do.
# CrossOver's wine looks for the bottle in the default folder, which is not
# where it is once the folder was moved, and an old one of the same name may
# still be there.
set_reg()
{
	if ! [ -x "$CX_ROOT/bin/wine" ]; then
		warn "no wine at $CX_ROOT/bin/wine"
	elif run env CX_BOTTLE_PATH="$BOTTLE_ROOT" "$CX_ROOT/bin/wine" \
	    --bottle "$BOTTLE" --cx-app reg.exe add "$1" /v "$2" /t "$3" \
	    /d "$4" /f; then
		say "  $5"
		return
	else
		warn "CrossOver could not set $2 in the bottle's registry"
	fi

	unfinished=1
	warn "To set $2 by hand:"
	printf '  %s \\\n' "CX_BOTTLE_PATH=$(quoted "$BOTTLE_ROOT")" \
	    "  $(quoted "$CX_ROOT/bin/wine") --bottle $(quoted "$BOTTLE")" \
	    "  --cx-app reg.exe add $(quoted "$1")" >&2
	printf '    /v %s /t %s /d %s /f\n' "$2" "$3" "$4" >&2
}

install_proxy()
{
	unfinished=
	step "the proxy into a bottle"

	[ -d "$CX_ROOT" ] || die "CrossOver not found at $CX_ROOT, set CX_ROOT"
	find_dll
	is_our_proxy "$DLL" || die "$DLL does not look like the t150 proxy"
	choose_bottle

	bdir=$BOTTLE_ROOT/$BOTTLE
	sys32=$bdir/drive_c/windows/system32
	[ -d "$sys32" ] || die "no system32 in bottle '$BOTTLE'"

	# The proxy is an x86_64 PE and so is the builtin copied beside it, so a
	# 32-bit bottle takes both without complaint and can load neither.
	#
	# Asked of what is already in system32, rather than of whether syswow64
	# is there. syswow64 is where a prefix keeps its 32-bit DLLs, and this
	# refused any bottle that had none: CrossOver 27 has no 32-bit bottles
	# at all, so a directory that exists to support them is not the thing
	# that says whether an x86_64 DLL can go in. Refusing on the absence of
	# something optional blocks the install outright; refusing on the
	# presence of an i386 PE is the same answer with nothing inferred.
	# The list is a list because a candidate may be there and still not
	# answer: truncated, replaced by something that is not a PE, or a
	# broken link. Stopping at the first that merely exists made the other
	# two dead in the one case they are for, so the loop ends on an answer
	# rather than on a file. No answer at all leaves the bottle accepted,
	# which is the safe way to be wrong here.
	for c in kernel32.dll ntdll.dll user32.dll; do
		machine=$(pe_machine "$sys32/$c") || continue
		[ -n "$machine" ] || continue
		if [ "$machine" = "014c" ]; then
			die "bottle '$BOTTLE' is 32-bit, and the proxy is an x86_64 DLL"
		fi
		break
	done

	# Asked before anything is copied, because a bottle whose own setting
	# rules the wheel out cannot use it however well the rest of the
	# install goes, and refusing after the copies would report failure for
	# a run that had already changed the bottle. Only asked here: the
	# writing waits until the end, so that the paths below which say
	# nothing was changed are telling the truth when they say it.
	check_bottle_env "$bdir/cxbottle.conf"

	if ! builtin=$(find_builtin "$bdir"); then
		warn "cannot find CrossOver's 64-bit builtin dinput8.dll under"
		warn "  $CX_ROOT"
		app_management_hint
		die "nothing was changed in the bottle"
	fi
	say "  builtin: $builtin"

	# The one mistake worth refusing outright. Copying the proxy, or the
	# placeholder already in system32, as dinput8_orig.dll gives a chain
	# that loads and then does nothing.
	is_our_proxy "$builtin" &&
	    die "that is the proxy, not CrossOver's builtin. Refusing."

	# The same rule the dinput8_orig.dll branch below applies, and for the
	# same reason. A dinput8.dll that is neither the proxy nor Wine's own is
	# another wrapper somebody installed, and it is about to be overwritten.
	# Skipping the backup because one already existed meant the second run
	# destroyed it: the .bak held whatever was there the first time,
	# normally Wine's placeholder, and the file nobody else has a copy of
	# was gone. Wine's placeholder is not kept at all, or the one of the
	# next CrossOver would look like a second file to lose.
	if [ -f "$sys32/dinput8.dll" ] && ! is_our_proxy "$sys32/dinput8.dll" &&
	    ! is_wines_own "$sys32/dinput8.dll"; then
		keep_backup "$sys32/dinput8.dll"
	fi

	# Look at dinput8_orig.dll before overwriting it, because it is not
	# necessarily ours. Three things it can be, and only one of them is
	# safe to replace without saying anything:
	#
	#   Wine's own       ours, or the same file from an older CrossOver.
	#                    Replacing it is the documented thing to do after a
	#                    CrossOver upgrade, since it stays at the version it
	#                    was copied from.
	#   our proxy        somebody, possibly an earlier run of this, copied
	#                    the wrong file here. That is the exact mistake this
	#                    installer exists to prevent, and replacing it with
	#                    the real builtin is the repair.
	#   anything else    another dinput8 wrapper chain-loads through this
	#                    name too. Overwriting it silently would break that
	#                    tool and lose a file nobody else has a copy of.
	if [ -f "$sys32/dinput8_orig.dll" ]; then
		if is_our_proxy "$sys32/dinput8_orig.dll"; then
			say "  dinput8_orig.dll was the proxy, not the builtin:"
			say "  replacing it with the real one, which repairs it"
		elif is_wines_own "$sys32/dinput8_orig.dll"; then
			say "  dinput8_orig.dll was already Wine's, refreshing"
		else
			keep_backup "$sys32/dinput8_orig.dll"
			say "  If another tool put it there, it chain-loads"
			say "  through this name too and the two cannot both"
			say "  use it."
		fi
	fi

	# Reading this file means reaching inside CrossOver.app, and macOS
	# gates that: an application which touches another application's
	# bundle is refused until it is allowed under App Management, and the
	# refusal arrives as an ordinary permission error. Saying so here is
	# the difference between a person granting one permission and a person
	# concluding the installer is broken.
	if [ "$DRYRUN" -eq 0 ] && ! cat "$builtin" >/dev/null 2>&1; then
		warn "could not read CrossOver's builtin:"
		warn "  $builtin"
		app_management_hint
		die "nothing was changed in the bottle"
	fi

	# Both beside their places first, so neither is replaced unless both
	# can be. The proxy last: it is of no use without the other.
	if [ "$DRYRUN" -eq 1 ]; then
		run cp "$builtin" "$sys32/dinput8_orig.dll"
		run cp "$DLL" "$sys32/dinput8.dll"
	elif stage "$builtin" "$sys32/dinput8_orig.dll" &&
	    stage "$DLL" "$sys32/dinput8.dll" &&
	    is_wine_builtin "$sys32/dinput8_orig.dll.new" &&
	    is_our_proxy "$sys32/dinput8.dll.new"; then
		mv -f "$sys32/dinput8_orig.dll.new" "$sys32/dinput8_orig.dll"
		mv -f "$sys32/dinput8.dll.new" "$sys32/dinput8.dll"
	else
		rm -f "$sys32/dinput8_orig.dll.new" "$sys32/dinput8.dll.new"
		warn "could not copy both files into"
		warn "  $sys32"
		die "nothing in the bottle was changed"
	fi
	say "  dinput8_orig.dll  <- CrossOver's builtin"
	say "  dinput8.dll       <- the proxy"
	[ "$DRYRUN" -eq 1 ] || say "  both files verified"

	step "the registry override"
	set_reg 'HKCU\Software\Wine\DllOverrides' dinput8 REG_SZ \
	    native,builtin "dinput8 = native,builtin"

	# Which of winebus's two routes carries the wheel into the bottle.
	# hidraw hands the bottle the wheel's own report descriptor, SDL one
	# synthesised from what SDL saw, and winebus keeps whichever the route
	# rules pick and discards the other copy. This turns hidraw off for the
	# whole bottle, the same switch CrossOver's own controller settings
	# offer, because with it on the wheel has been measured absent from the
	# bottle entirely (RESEARCH.md A25).
	#
	# winebus reads it in bus_options_init() when the bottle boots, so a
	# bottle that is already running keeps the route it started with and
	# saying so is the difference between waiting and reinstalling.
	#
	# The cost is that it is the bottle and not the wheel. winebus never
	# starts its IOHID bus, so a device SDL cannot see is missing, a pad
	# SDL enumerates too stays on SDL's copy, and a wheelbase carrying its
	# own PID collection loses the native force feedback that route should
	# give it (RESEARCH.md B12), which is the bottle --keep-hidraw is for.
	#
	# --keep-hidraw changes nothing rather than writing 0. The other writer
	# of this value is CrossOver's own settings window, and overwriting a
	# deliberate setting on every install is worse than not undoing ours.
	step "the bottle's hidraw setting"
	if [ "$WANT_HIDRAW_OFF" -eq 0 ]; then
		say "  left as this bottle has it"
	else
		set_reg 'HKLM\System\CurrentControlSet\Services\WineBus' \
		    DisableHidraw REG_DWORD 1 \
		    "DisableHidraw = 1, from the bottle's next start"
	fi

	step "the bottle's environment"
	set_bottle_env "$bdir/cxbottle.conf"

	if [ -n "$unfinished" ] && [ "$DRYRUN" -eq 0 ]; then
		warn "The wheel will not work in '$BOTTLE' without what could"
		warn "not be set. Open the bottle in CrossOver once and run"
		die "this again, or use the commands above"
	fi
}

################################################################

################################################################
# The application, when there is one beside us.
################################################################

# A downloaded app carries com.apple.quarantine, and macOS blocks its first
# launch, because nothing here is signed by a paid developer identity. The
# person gets past that with Open Anyway in System Settings, or never meets it
# where the attribute is cleared. The app cannot do this for itself, which is
# why it is worth doing from here.
install_app()
{
	dst=$HOME/Applications/crossover-wheel.app

	# Where the binaries come from, then beside this script. Only the
	# second was looked at, and no route puts a bundle there: make builds
	# it into build/bin, and the disk image carries install.sh inside the
	# application rather than next to it. So this returned immediately
	# every time and --no-app switched off something that never ran.
	for src in "$SRC/crossover-wheel.app" "$here/crossover-wheel.app"; do
		[ -d "$src" ] && break
		src=
	done
	[ -n "$src" ] || return 0

	step "the application into ~/Applications"
	run mkdir -p "$HOME/Applications"

	# Into place beside the old one and then swapped, rather than removing
	# the old one first: a copy that fails part way through must not be
	# able to leave the person with neither. dist/update.sh takes the same
	# care for the same reason.
	run rm -rf "$dst.new"
	run cp -R "$src" "$dst.new"
	run rm -rf "$dst"
	run mv "$dst.new" "$dst"

	if command -v xattr >/dev/null 2>&1; then
		say "  clearing the quarantine, so it opens by double-click"
		run xattr -dr com.apple.quarantine "$dst" 2>/dev/null || :
	fi
	say "  $dst"
}

[ "$WANT_BINARIES" -eq 1 ] && install_binaries
[ "$WANT_BINARIES" -eq 1 ] && [ "$WANT_APP" -eq 1 ] && install_app
[ "$WANT_BOTTLE" -eq 1 ] && install_proxy

# After a dry run there is nothing to start.
if [ "$DRYRUN" -eq 1 ]; then
	step "nothing was changed"
	exit 0
fi

step "done"

# Name them by path only if this run is what put them there.
if [ "$WANT_BINARIES" -eq 1 ]; then
	boot=$PREFIX/bin/t150boot
	daemon=$PREFIX/bin/crossover-wheeld
else
	boot=t150boot
	daemon=crossover-wheeld
fi

cat <<EOF

Start the daemon before the game, and leave it running. The proxy looks for
it when the game creates its wheel. If it is not there then, that game has
the wheel directly and starting the daemon afterwards will not reach it. A
daemon restarted under a game that did find one is picked up by itself.

  $boot          # only before the daemon runs: it does this itself afterwards
  $daemon -v -w       # start before the game, leave it running

Set the game's own steering rotation to the wheel's: 1080 degrees on a T150,
unless Rotation in the application's menu says another. A G923 or a G29 turns no
further than 900. A T150 at 1080 under a game left at its default of 900 steers
by 900/1080 of what it means to, because no game can ask the wheel for a range.

Sit at the machine: writing to the wheel is gated on being the console user
and fails over SSH.
EOF
