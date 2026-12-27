#!/bin/sh
#
# install_check.sh - drive install.sh against a synthetic CrossOver tree.
#
# install.sh is the only part of this project that writes into somebody's
# bottle, and it is the part the application calls rather than reimplements,
# so it carries the risk. Until this existed the only thing any build checked
# was that "install.sh -h" prints its usage, and a bottle chooser that aborted
# the whole install unless you picked the last bottle in the list shipped
# behind that.
#
# Nothing here needs a Mac, CrossOver or a wheel: PREFIX, CX_ROOT and
# BOTTLE_ROOT are the three paths install.sh takes from the environment, which
# is what its own usage text says they are for.
#
# Copyright (c) 2026 Renaud Allard
# SPDX-License-Identifier: BSD-2-Clause

set -u

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$root/tmp/install_check.$$
failures=0
# What a test sets for one run. Taken from outside, it would be a real folder.
unset ROOT CX

trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

fail()
{
	printf 'FAIL %s\n' "$*" >&2
	failures=$((failures + 1))
}

# A Wine builtin says so in its DOS stub; the proxy is a PE carrying the
# marker install.sh looks for. Neither has to be a real PE, only to answer the
# questions install.sh asks of them. $2 is the builtin's machine, as make_pe
# takes it, and x86_64 when there is none.
make_builtin()
{
	machine=${2-'\144\206'}
	make_pe "$1" "$machine" 'This is a Wine builtin DLL, not a real one.'
}

make_proxy()
{
	{ printf 'MZ'; printf '\0%.0s' $(seq 1 62); \
	  printf 'not a builtin. T150_ENDPOINT\n'; } > "$1"
}

# CrossOver's own wine, replaced by something that records what it was asked
# to do. Without one install.sh takes its "no wine here" branch and says what
# to run by hand, so until this existed neither registry write was exercised
# by anything: not the dinput8 override, and not the hidraw setting.
make_wine()
{
	cat > "$1" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "${0%/bin/wine}/wine.log"
printf '%s\n' "$CX_BOTTLE_PATH" >> "${0%/bin/wine}/wine.where"
EOF
	chmod 755 "$1"
}

# One CrossOver install and as many bottles as asked for, named in order. The
# xattr is there because only a Mac has one, and install.sh skips a step
# without it. It leaves a file, which is how a test can tell that it ran.
build_tree()
{
	rm -rf "$work"
	mkdir -p "$work/cx/lib/wine/x86_64-windows" "$work/cx/bin" "$work/bin" \
	    "$work/bottles" "$work/src" "$work/home" "$work/stage/build/bin"
	printf '#!/bin/sh\necho "$*" >> "%s"\n' "$work/xattr.log" \
	    > "$work/bin/xattr"
	chmod 755 "$work/bin/xattr"
	make_builtin "$work/cx/lib/wine/x86_64-windows/dinput8.dll"
	make_proxy "$work/src/t150-dinput8.dll"
	make_wine "$work/cx/bin/wine"

	# The script is run from a copy rather than from the repository, so
	# that what it resolves relative to itself is under our control: it
	# takes its binaries, its man pages and the application from there.
	cp "$root/install.sh" "$work/stage/"

	for b in "$@"; do
		mkdir -p "$work/bottles/$b/drive_c/windows/system32" \
		    "$work/bottles/$b/drive_c/windows/syswow64"
		# What the installer reads to tell an x86_64 bottle from an
		# i386 one, so every run here exercises that question.
		make_pe "$work/bottles/$b/drive_c/windows/system32/kernel32.dll" \
		    '\144\206'
		printf '[Bottle]\n"Template" = "win10_64"\n' \
		    > "$work/bottles/$b/cxbottle.conf"
	done
}

# A file with just enough PE about it to carry a machine type: the signature
# offset at byte 60, the signature at 128, and the machine word after it. The 64
# bytes before the signature are the DOS stub, which is $3.
make_pe()
{
	{
		printf 'MZ'
		dd if=/dev/zero bs=1 count=58 2>/dev/null
		printf '\200\000\000\000'
		printf '%-64s' "${3-}"
		printf 'PE\000\000'
		printf "$2"
	} > "$1"
}

# The programs an install copies, and the application beside them.
stage_binaries()
{
	for b in crossover-wheeld crossover-wheelctl t150boot probe_hid \
	    probe_setreport probe_ep0 probe_intr; do
		printf '%s\n' "$b" > "$work/stage/build/bin/$b"
	done
}

stage_app()
{
	mkdir -p "$work/stage/build/bin/crossover-wheel.app/Contents/MacOS"
	printf 'menu bar item\n' > "$work/stage/build/bin/crossover-wheel.app\
/Contents/MacOS/t150menu"
}

stage_pages()
{
	mkdir -p "$work/stage/man"
	for p in crossover-wheelctl.1 crossover-wheel.7 crossover-wheeld.8; do
		printf 'page\n' > "$work/stage/man/$p"
	done
}

# What an install from before two of the programs were renamed has left.
OLD_NAMES="bin/t150d share/man/man8/t150d.8 bin/t150ctl
    share/man/man1/t150ctl.1"

stage_old_names()
{
	mkdir -p "$work/prefix/bin" "$work/prefix/share/man/man1" \
	    "$work/prefix/share/man/man8"
	for old in $OLD_NAMES; do
		printf 'old\n' > "$work/prefix/$old"
	done
}

# Every path in the tree and the sum of every file, but for the output.
tree_sums()
{
	find "$work" ! -path "$work/out" | sort
	find "$work" -type f ! -path "$work/out" -exec cksum {} + | sort
}

# Run install.sh with the synthetic tree, feeding it $1 on stdin.
run_install()
{
	reply=$1
	shift

	# HOME too, so nothing here can reach the real one: install_app writes
	# into $HOME/Applications.
	printf '%s\n' "$reply" | PATH=$work/bin:$PATH HOME=$work/home \
	    PREFIX=$work/prefix CX_ROOT=${CX-$work/cx} \
	    BOTTLE_ROOT=${ROOT-$work/bottles} \
	    sh "$work/stage/install.sh" -d "$work/src/t150-dinput8.dll" "$@" \
	    > "$work/out" 2>&1
}

installed_in()
{
	sys32=$work/bottles/$1/drive_c/windows/system32

	[ -f "$sys32/dinput8.dll" ] && [ -f "$sys32/dinput8_orig.dll" ]
}

# The regression this file was written for. Choosing anything but the last
# bottle used to leave choose_bottle returning the status of a failed test,
# which set -e turned into a silent exit before a single file was copied.
test_every_bottle_in_the_list_can_be_chosen()
{
	n=1
	for want in alpha beta gamma; do
		build_tree alpha beta gamma
		run_install "$n" --no-binaries --no-app
		status=$?
		if [ "$status" -ne 0 ]; then
			fail "choosing bottle $n ($want) exited $status"
			sed 's/^/    /' "$work/out" >&2
		elif ! installed_in "$want"; then
			fail "chose bottle $n but nothing was put in '$want'"
		fi
		n=$((n + 1))
	done
}

# The proxy must go where it was asked and nowhere else.
test_the_choice_installs_into_that_bottle_only()
{
	build_tree alpha beta gamma
	run_install 2 --no-binaries --no-app || :

	installed_in beta || fail "the chosen bottle got nothing"
	if installed_in alpha || installed_in gamma; then
		fail "a bottle nobody chose was written to"
	fi
}

# -b names a bottle instead of being asked, which is how the application
# calls this. Every name in the list has to work, not just the last.
test_naming_a_bottle_works_for_every_name()
{
	for want in alpha beta gamma; do
		build_tree alpha beta gamma
		run_install "" -b "$want" --no-binaries --no-app
		status=$?
		if [ "$status" -ne 0 ]; then
			fail "-b $want exited $status"
			sed 's/^/    /' "$work/out" >&2
		elif ! installed_in "$want"; then
			fail "-b $want put nothing in '$want'"
		fi
	done
}

# A name with an accent has two spellings. A Mac finds the folder by both, and
# the application only ever passes one. Elsewhere they are two names, and the
# one that is not there is left out.
test_an_accented_bottle_is_found_by_both_spellings()
{
	short=$(printf '\303\211t\303\251')
	long=$(printf 'E\314\201te\314\201')

	for made in "$short" "$long"; do
		for want in "$short" "$long"; do
			build_tree alpha "$made"
			[ -d "$work/bottles/$want" ] || continue
			disk=$(ls "$work/bottles" | grep -v '^alpha$')
			if ! run_install "" -b "$want" --no-binaries \
			    --no-app; then
				fail "an accented bottle was not found"
				sed 's/^/    /' "$work/out" >&2
			elif ! installed_in "$made" || installed_in alpha; then
				fail "an accented bottle got nothing"
			elif ! grep -qF -- "--bottle $disk " "$work/cx/wine.log"
			then
				fail "wine was not given the name on the disk"
			fi
		done
	done
}

# CrossOver can keep a link called default beside the bottles, to one of them.
test_a_link_to_a_bottle_does_not_take_its_name()
{
	build_tree steam
	ln -s steam "$work/bottles/default"

	run_install "" -b steam --no-binaries --no-app ||
	    fail "a bottle with a link to it was not found"
	grep -qF -- "--bottle steam " "$work/cx/wine.log" ||
	    fail "wine was given the link instead of the bottle asked for"
}

test_one_bottle_needs_no_question()
{
	build_tree solo

	# Nothing on stdin: with a single bottle it must not ask.
	if ! run_install "" --no-binaries --no-app; then
		fail "a single bottle still asked, or failed"
		sed 's/^/    /' "$work/out" >&2
	elif ! installed_in solo; then
		fail "the only bottle got nothing"
	fi
}

test_bad_answers_are_refused()
{
	build_tree alpha beta

	run_install 9 --no-binaries --no-app &&
	    fail "an out of range answer was accepted"
	grep -q 'out of range' "$work/out" ||
	    fail "an out of range answer did not say so"

	build_tree alpha beta
	run_install nonsense --no-binaries --no-app &&
	    fail "a non-numeric answer was accepted"
	grep -q 'not a number' "$work/out" ||
	    fail "a non-numeric answer did not say so"

	build_tree alpha beta
	run_install 1 --no-binaries --no-app -b nosuch &&
	    fail "a bottle that does not exist was accepted"
	grep -q "no bottle named" "$work/out" ||
	    fail "a missing bottle did not say so"
}

# The builtin is what the proxy chain-loads, and copying the wrong file here
# is the mistake the whole script exists to prevent.
test_the_builtin_is_what_lands_beside_the_proxy()
{
	build_tree alpha
	run_install "" --no-binaries --no-app || :

	sys32=$work/bottles/alpha/drive_c/windows/system32
	head -c 128 "$sys32/dinput8_orig.dll" 2>/dev/null |
	    LC_ALL=C grep -aq 'Wine builtin DLL' ||
	    fail "dinput8_orig.dll is not CrossOver's builtin"
	LC_ALL=C grep -aq 'T150_ENDPOINT' "$sys32/dinput8.dll" 2>/dev/null ||
	    fail "dinput8.dll is not the proxy"
}

# The wheel does not appear inside a bottle unless this is 0, so the check
# has to be about the value. Matching the name alone reported success for a
# line saying the opposite, and for the PS3 and PS4 suffixed variables.
test_the_hidapi_setting_is_matched_by_value()
{
	conf=$work/bottles/alpha/cxbottle.conf

	build_tree alpha
	run_install "" --no-binaries --no-app || :
	grep -q '"SDL_JOYSTICK_HIDAPI" = "0"' "$conf" ||
	    fail "the variable was not added to a bottle without it"

	# Already correct: left alone, and said to be.
	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_HIDAPI" = "0"\n' \
	    >> "$work/bottles/alpha/cxbottle.conf"
	run_install "" --no-binaries --no-app || :
	grep -q 'already 0' "$work/out" ||
	    fail "a bottle that already has it was not recognised"

	# A different variable whose name starts the same must not count.
	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_HIDAPI_PS3" = "0"\n' \
	    >> "$work/bottles/alpha/cxbottle.conf"
	run_install "" --no-binaries --no-app || :
	grep -q '"SDL_JOYSTICK_HIDAPI" = "0"' "$conf" ||
	    fail "the PS3 variable was mistaken for this one"

	# Present with the wrong value: the bottle cannot see the wheel at all,
	# so the install has to fail rather than report success for something
	# that cannot work. Refused before anything is copied, so the promise
	# that nothing was left half done still holds.
	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_HIDAPI" = "1"\n' \
	    >> "$work/bottles/alpha/cxbottle.conf"
	run_install "" --no-binaries --no-app &&
	    fail "a bottle that cannot see the wheel was reported installed"
	grep -q 'something other than 0' "$work/out" ||
	    fail "a wrong value was not reported"
	installed_in alpha && fail "it was written to anyway"
}

# The second variable, held to the same rules as the first. The case that
# matters most is a bottle installed before it existed: that one already has
# the HIDAPI line, and the MFI line has to be added beside it rather than the
# whole bottle being reported as already done.
test_the_mfi_setting_is_matched_by_value()
{
	conf=$work/bottles/alpha/cxbottle.conf

	build_tree alpha
	run_install "" --no-binaries --no-app || :
	grep -q '"SDL_JOYSTICK_MFI" = "0"' "$conf" ||
	    fail "the MFI variable was not added to a bottle without it"

	# An earlier install: HIDAPI there, MFI not.
	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_HIDAPI" = "0"\n' \
	    >> "$conf"
	run_install "" --no-binaries --no-app || :
	grep -q '"SDL_JOYSTICK_MFI" = "0"' "$conf" ||
	    fail "an earlier install did not get the MFI variable"
	[ "$(grep -c '"SDL_JOYSTICK_HIDAPI" = "0"' "$conf")" -eq 1 ] ||
	    fail "the HIDAPI variable was written twice"
	[ "$(grep -c '^\[EnvironmentVariables\]' "$conf")" -eq 1 ] ||
	    fail "a second EnvironmentVariables section was made"

	# Both there: nothing to write, so no rewrite and no backup.
	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_HIDAPI" = "0"\n"SDL_JOYSTICK_MFI" = "0"\n' \
	    >> "$conf"
	run_install "" --no-binaries --no-app || :
	[ -f "$conf.crossover-wheel.bak" ] &&
	    fail "a bottle needing nothing was rewritten"

	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_MFI_X" = "0"\n' \
	    >> "$conf"
	run_install "" --no-binaries --no-app || :
	grep -q '"SDL_JOYSTICK_MFI" = "0"' "$conf" ||
	    fail "a longer name was mistaken for the MFI variable"

	build_tree alpha
	printf '[EnvironmentVariables]\n"SDL_JOYSTICK_MFI" = "1"\n' \
	    >> "$conf"
	run_install "" --no-binaries --no-app &&
	    fail "a bottle with MFI on was reported installed"
	grep -q 'SDL_JOYSTICK_MFI is set to something other than 0' \
	    "$work/out" || fail "a wrong MFI value was not reported"
	installed_in alpha && fail "it was written to anyway"
}

# The bottle is told not to use hidraw: with it on the wheel has been measured
# missing from the bottle entirely (RESEARCH.md A25). It is one registry value,
# and what proves it is what wine was asked to write.
test_hidraw_is_turned_off_in_the_bottle()
{
	log=$work/cx/wine.log

	build_tree alpha
	run_install "" --no-binaries --no-app || :
	key='HKLM\System\CurrentControlSet\Services\WineBus'
	grep -Fq "reg.exe add $key /v DisableHidraw /t REG_DWORD /d 1 /f" \
	    "$log" || fail "hidraw was not turned off in the bottle"

	# The override the same missing wine had left untested since it was
	# written, checked here because this is where wine can be watched.
	key='HKCU\Software\Wine\DllOverrides'
	grep -Fq "reg.exe add $key /v dinput8 /t REG_SZ /d native,builtin /f" \
	    "$log" || fail "the dinput8 override was not set"

	# --keep-hidraw writes nothing at all, rather than a 0 over whatever
	# CrossOver's own settings window put there.
	build_tree alpha
	run_install "" --no-binaries --no-app --keep-hidraw || :
	grep -q DisableHidraw "$log" &&
	    fail "--keep-hidraw wrote the setting anyway"
	grep -q 'left as this bottle has it' "$work/out" ||
	    fail "--keep-hidraw did not say the setting was left alone"

	# And nothing else. Every update the application runs passes it, so
	# the rest of the install has to happen as it does without it.
	cmp -s "$work/src/t150-dinput8.dll" \
	    "$work/bottles/alpha/drive_c/windows/system32/dinput8.dll" ||
	    fail "--keep-hidraw left the proxy out"
	grep -Fq "reg.exe add $key /v dinput8 /t REG_SZ /d native,builtin /f" \
	    "$log" || fail "--keep-hidraw left the dinput8 override out"
	for v in SDL_JOYSTICK_HIDAPI SDL_JOYSTICK_MFI; do
		grep -q "\"$v\" = \"0\"" "$work/bottles/alpha/cxbottle.conf" ||
		    fail "--keep-hidraw left $v out"
	done
}

# Another tool's dinput8.dll is about to be overwritten, and the backup is the
# only copy of it. Skipping the backup because a stale one existed destroyed it
# on the second run.
test_a_third_party_wrapper_is_never_lost()
{
	sys32=$work/bottles/alpha/drive_c/windows/system32

	build_tree alpha
	printf 'MZ some other dinput8 wrapper\n' > "$sys32/dinput8.dll"
	run_install "" --no-binaries --no-app || :
	grep -aq 'some other dinput8 wrapper' \
	    "$sys32/dinput8.dll.crossover-wheel.bak" ||
	    fail "the wrapper was not kept on the first run"

	# A second wrapper appears, with the first run's backup still there.
	printf 'MZ a second wrapper nobody else has\n' > "$sys32/dinput8.dll"
	run_install "" --no-binaries --no-app &&
	    fail "overwriting a wrapper with a stale backup was allowed"
	grep -q 'move ' "$work/out" ||
	    fail "it did not say what to do about it"
	grep -aq 'a second wrapper nobody else has' "$sys32/dinput8.dll" ||
	    fail "the second wrapper was destroyed"
}

# What a bottle has in system32 before the first install is Wine's placeholder,
# and an update of CrossOver may put a different one back. Neither is anybody's
# work, so neither is kept nor stands in the way.
test_wines_placeholder_is_not_taken_for_a_wrapper()
{
	build_tree alpha
	sys32=$work/bottles/alpha/drive_c/windows/system32
	for n in one two; do
		make_pe "$sys32/dinput8.dll" '\144\206' 'Wine placeholder DLL'
		echo "$n" >> "$sys32/dinput8.dll"
		cp "$sys32/dinput8.dll" "$sys32/dinput8_orig.dll"
		if ! run_install "" --no-binaries --no-app; then
			fail "Wine's placeholder, number $n, was refused"
			sed 's/^/    /' "$work/out" >&2
		fi
	done
	for f in "$sys32"/*.crossover-wheel.bak; do
		[ -e "$f" ] && fail "a placeholder was kept as ${f##*/}"
	done
	installed_in alpha || fail "nothing replaced Wine's placeholder"
	cmp -s "$sys32/dinput8_orig.dll" \
	    "$work/cx/lib/wine/x86_64-windows/dinput8.dll" ||
	    fail "a placeholder was left as the builtin"

	# One kept by a version that did gives way to a wrapper, which is.
	make_pe "$sys32/dinput8.dll.crossover-wheel.bak" '\144\206' \
	    'Wine placeholder DLL'
	echo 'MZ a wrapper of its own' > "$sys32/dinput8.dll"
	run_install "" --no-binaries --no-app ||
	    fail "a placeholder kept earlier stood in the way of an install"
	grep -aq 'a wrapper of its own' \
	    "$sys32/dinput8.dll.crossover-wheel.bak" ||
	    fail "a wrapper was not kept in place of a placeholder"
}

# Putting the backup back by hand is how a person undoes an install, and the
# file is no other than the one that is kept already.
test_a_backup_put_back_is_installed_over_again()
{
	sys32=$work/bottles/alpha/drive_c/windows/system32

	build_tree alpha
	for f in dinput8.dll dinput8_orig.dll; do
		printf 'MZ somebody else wrote this %s\n' "$f" > "$sys32/$f"
	done
	run_install "" --no-binaries --no-app || fail "a wrapper was refused"
	for f in dinput8.dll dinput8_orig.dll; do
		cp "$sys32/$f.crossover-wheel.bak" "$sys32/$f"
	done
	run_install "" --no-binaries --no-app ||
	    fail "an install over a backup put back was refused"
	grep -aq T150_ENDPOINT "$sys32/dinput8.dll" ||
	    fail "the proxy is not in place after it"
	for f in dinput8.dll dinput8_orig.dll; do
		grep -aq "somebody else wrote this $f" \
		    "$sys32/$f.crossover-wheel.bak" ||
		    fail "the backup of $f was lost"
	done

	# Another file under the second name is refused as under the first.
	printf 'MZ a second wrapper\n' > "$sys32/dinput8_orig.dll"
	run_install "" --no-binaries --no-app &&
	    fail "a stale backup of dinput8_orig.dll let another be lost"
	grep -aq 'a second wrapper' "$sys32/dinput8_orig.dll" ||
	    fail "the second dinput8_orig.dll was destroyed"
}

# The proxy and the builtin copied beside it are both x86_64, so a 32-bit
# bottle cannot use either. What says which it is, is the architecture of what
# is already in system32.
test_a_32_bit_bottle_is_refused()
{
	build_tree alpha
	make_pe "$work/bottles/alpha/drive_c/windows/system32/kernel32.dll" \
	    '\114\001'

	run_install "" --no-binaries --no-app &&
	    fail "a 32-bit bottle was installed into"
	grep -q 'is 32-bit' "$work/out" ||
	    fail "it did not say why"
	installed_in alpha && fail "a 32-bit bottle was written to anyway"
}

# The proxy can hand over to a 64-bit builtin of Wine's and to nothing else. Not
# to one for 32-bit programs, to one that is cut short before it says what it
# was built for, or to a DLL that is not Wine's: not from where DllPath points,
# not when they are all there is, and not in place of the right one, whichever
# the search meets first.
test_only_a_64_bit_builtin_is_taken()
{
	build_tree alpha
	wine=$work/cx/lib/wine
	sys32=$work/bottles/alpha/drive_c/windows/system32
	mkdir "$wine/i386-windows" "$wine/aarch64-windows" "$wine/cut-short" \
	    "$wine/not-wine"
	make_builtin "$wine/i386-windows/dinput8.dll" '\114\001'
	printf '"DllPath" = "%s"\n' "$wine/i386-windows" \
	    >> "$work/bottles/alpha/cxbottle.conf"
	make_pe "$wine/not-wine/dinput8.dll" '\144\206'
	head -c 128 "$wine/x86_64-windows/dinput8.dll" \
	    > "$wine/cut-short/dinput8.dll"
	rm "$wine/x86_64-windows/dinput8.dll"

	run_install "" --no-binaries --no-app &&
	    fail "a DLL that the proxy cannot hand over to was installed"
	grep -q "cannot find CrossOver's 64-bit builtin" "$work/out" ||
	    fail "it did not say that there is no builtin to use"
	[ -e "$sys32/dinput8_orig.dll" ] &&
	    fail "such a DLL was copied into the bottle"

	make_builtin "$wine/aarch64-windows/dinput8.dll" '\144\252'
	run_install "" --no-binaries --no-app ||
	    fail "the 64-bit builtin beside them was not found"
	cmp -s "$wine/aarch64-windows/dinput8.dll" "$sys32/dinput8_orig.dll" ||
	    fail "the builtin installed is not the 64-bit one"
}

# What -d names has to be the proxy, and what it hands over to must not be.
test_the_two_dlls_cannot_be_mistaken()
{
	build_tree alpha
	wine=$work/cx/lib/wine/x86_64-windows/dinput8.dll
	was=$(tree_sums)

	run_install "" --no-binaries --no-app -d "$wine" &&
	    fail "a DLL that is not the proxy was installed as the proxy"
	grep -q "does not look like the t150 proxy" "$work/out" ||
	    fail "it did not say that the DLL is not the proxy"

	make_pe "$work/both.dll" '\144\206' \
	    'This is a Wine builtin DLL, with T150_ENDPOINT.'
	cp "$wine" "$work/was.dll"
	cp "$work/both.dll" "$wine"
	run_install "" --no-binaries --no-app &&
	    fail "the proxy was installed to hand over to itself"
	cp "$work/was.dll" "$wine"
	rm "$work/both.dll" "$work/was.dll"

	[ "$(tree_sums)" = "$was" ] || fail "a refused DLL changed something"
}

# A rewrite of the bottle's own configuration that stops half way leaves the one
# that was there.
test_a_configuration_is_rewritten_whole_or_not()
{
	build_tree alpha
	conf=$work/bottles/alpha/cxbottle.conf
	cp "$conf" "$work/was.conf"
	{
		printf '#!/bin/sh\n[ "$1" = -v ] || exec %s "$@"\n' \
		    "$(command -v awk)"
		printf 'echo "[Bot"\nexit 1\n'
	} > "$work/bin/awk"
	chmod 755 "$work/bin/awk"

	run_install "" --no-binaries --no-app &&
	    fail "a configuration that was not rewritten was not reported"
	cmp -s "$conf" "$work/was.conf" ||
	    fail "a rewrite that stopped half way changed the configuration"
	[ -e "$conf.crossover-wheel.new" ] &&
	    fail "half a configuration was left beside it"
}

# The mode somebody gave the configuration is still there afterwards, and one
# that cannot be written to is rewritten a second time as well.
test_a_configuration_keeps_its_mode()
{
	conf=$work/bottles/alpha/cxbottle.conf
	mask=$(umask)
	umask 022
	for mode in 600 444 640 664; do
		build_tree alpha
		echo old > "$conf.crossover-wheel.bak"
		chmod 644 "$conf.crossover-wheel.bak"
		chmod "$mode" "$conf"
		was=$(ls -l "$conf" | cut -c1-10)
		for n in first second; do
			run_install "" --no-binaries --no-app ||
			    fail "the $n install failed with mode $mode"
			[ "$(ls -l "$conf" | cut -c1-10)" = "$was" ] ||
			    fail "the $n install changed mode $mode"
			[ "$(ls -l "$conf.crossover-wheel.bak" |
			    cut -c1-10)" = "$was" ] ||
			    fail "the $n install kept a copy not of mode $mode"
			grep -q MFI "$conf" ||
			    fail "the $n install did not write mode $mode"
			grep -v MFI "$conf" > "$work/less"
			cp -f "$work/less" "$conf"
			chmod "$mode" "$conf"
		done
	done
	umask "$mask"
}

# A cp that fails half way through one file, as on a full disk, and is the real
# one for every other.
make_failing_cp()
{
	{
		printf '#!/bin/sh\ncase $1 in\n'
		printf '*/%s) head -c 5 "$1" > "$2"; exit %s ;;\nesac\n' \
		    "$1" "${2-1}"
		printf 'exec %s "$@"\n' "$(command -v cp)"
	} > "$work/failing_cp"
	mv "$work/failing_cp" "$work/bin/cp"
	chmod 755 "$work/bin/cp"
}

# A copy that stops half way leaves the bottle as it was: the proxy and the
# builtin of the install before, and nothing beside them. Whether cp says so or
# not.
test_a_copy_that_fails_changes_nothing()
{
	build_tree alpha
	run_install "" --no-binaries --no-app || fail "the first install failed"
	s32=$work/bottles/alpha/drive_c/windows/system32
	cp "$s32/dinput8.dll" "$work/was.dll"
	cp "$s32/dinput8_orig.dll" "$work/was_orig.dll"

	for bad in "dinput8.dll 1" "t150-dinput8.dll 1" "dinput8.dll 0" \
	    "t150-dinput8.dll 0"; do
		make_failing_cp "${bad% *}" "${bad#* }"
		run_install "" --no-binaries --no-app &&
		    fail "a copy of $bad that failed was reported as installed"
		grep -q "nothing in the bottle was changed" "$work/out" ||
		    fail "a failed copy of $bad did not say what it left"
		cmp -s "$s32/dinput8.dll" "$work/was.dll" &&
		    cmp -s "$s32/dinput8_orig.dll" "$work/was_orig.dll" ||
		    fail "a failed copy of $bad changed the bottle"
		for f in dinput8.dll.new dinput8_orig.dll.new; do
			[ -e "$s32/$f" ] && fail "$f was left behind"
		done
	done
}

# Nor does the configuration change when the copy of it fails.
test_a_configuration_that_cannot_be_copied_stays()
{
	build_tree alpha
	conf=$work/bottles/alpha/cxbottle.conf
	cp "$conf" "$work/was.conf"
	make_failing_cp cxbottle.conf
	run_install "" --no-binaries --no-app &&
	    fail "a configuration that was not copied was reported as done"
	grep -q "cxbottle.conf, which is unchanged" "$work/out" ||
	    fail "a configuration that was not copied was not said to be"
	cmp -s "$conf" "$work/was.conf" ||
	    fail "a configuration that was not copied was changed"
	for f in "$conf".*; do
		[ -e "$f" ] && fail "${f##*/} was left behind"
	done
}

# A bottle's dinput8.dll may be a link, to a copy several bottles share. What it
# leads to is not this bottle's to change.
test_a_link_in_the_bottle_is_replaced_not_followed()
{
	build_tree alpha
	s32=$work/bottles/alpha/drive_c/windows/system32
	make_builtin "$work/shared.dll"
	cp "$work/shared.dll" "$work/was.dll"
	ln -s "$work/shared.dll" "$s32/dinput8.dll"

	run_install "" --no-binaries --no-app ||
	    fail "a link stopped the install"
	installed_in alpha || fail "nothing was installed over a link"
	cmp -s "$work/shared.dll" "$work/was.dll" ||
	    fail "the file a link leads to was overwritten"
	[ -L "$s32/dinput8.dll" ] && fail "the link is still there"
}

# DllPath holds a list of folders and may name CX_ROOT, and what it leads to is
# what goes beside the proxy. A bottle where it leads nowhere is told so.
test_every_folder_of_dllpath_is_looked_in()
{
	sys32=$work/bottles/alpha/drive_c/windows/system32
	mine=$work/cx/my-wine/x86_64-windows/dinput8.dll

	for p in '${CX_ROOT}/my-wine' '${HOME}/none:${CX_ROOT}/my-wine:/none' \
	    '~/none::${CX_ROOT}/my-wine/x86_64-windows' "$work/cx/my-wine"; do
		build_tree alpha
		mkdir -p "${mine%/*}"
		make_builtin "$mine"
		echo 'another build of it' >> "$mine"
		printf '"DllPath" = "%s"\n' "$p" \
		    >> "$work/bottles/alpha/cxbottle.conf"
		run_install "" --no-binaries --no-app ||
		    fail "DllPath $p stopped the install"
		cmp -s "$mine" "$sys32/dinput8_orig.dll" ||
		    fail "the builtin DllPath $p leads to was not taken"
	done

	build_tree alpha
	echo '"DllPath" = "${LOST}/wine"' >> "$work/bottles/alpha/cxbottle.conf"
	run_install "" --no-binaries --no-app ||
	    fail "a DllPath that leads nowhere stopped the install"
	grep -qF 'DllPath, ${LOST}/wine,' "$work/out" ||
	    fail "a DllPath that leads nowhere was ignored without a word"
	cmp -s "$work/cx/lib/wine/x86_64-windows/dinput8.dll" \
	    "$sys32/dinput8_orig.dll" ||
	    fail "CrossOver's own builtin was not taken in its place"
}

# CrossOver's settings can move the bottles, and the old folder may still be
# there with a bottle of the same name. Both halves of an install go to the one
# CrossOver uses.
test_a_bottles_folder_that_was_moved_is_found()
{
	build_tree alpha
	old="$work/home/Library/Application Support/CrossOver/Bottles"
	mkdir -p "$old"
	cp -R "$work/bottles/alpha" "$old/alpha"
	printf '#!/bin/sh\n[ "$*" = "read %s BottleDir" ] && echo "%s"\n' \
	    com.codeweavers.CrossOver "$work/bottles" > "$work/bin/defaults"
	chmod 755 "$work/bin/defaults"

	ROOT=
	run_install "" --no-binaries --no-app ||
	    fail "a bottles folder that was moved stopped the install"
	installed_in alpha || fail "the bottle in the folder in use got nothing"
	[ -e "$old/alpha/drive_c/windows/system32/dinput8.dll" ] &&
	    fail "the bottle in the old folder was installed into"
	[ "$(sort -u "$work/cx/wine.where")" = "$work/bottles" ] ||
	    fail "wine was not told where the bottle is"

	# One under the home directory, and none at all.
	printf '#!/bin/sh\necho "~/moved"\n' > "$work/bin/defaults"
	mv "$old" "$work/home/moved"
	run_install "" --no-binaries --no-app ||
	    fail "a bottles folder under ~ was not found"
	mkdir -p "${old%/*}"
	mv "$work/home/moved" "$old"
	printf '#!/bin/sh\nexit 1\n' > "$work/bin/defaults"
	run_install "" --no-binaries --no-app ||
	    fail "the default bottles folder was not found"
	unset ROOT
}

# CrossOver need not be in /Applications. A machine that has one there is no
# place to test the rest of the search.
test_a_crossover_kept_elsewhere_is_found()
{
	[ -e /Applications/CrossOver.app ] && return
	CX=

	# Never the system's own, which would find a real one and run it.
	build_tree alpha
	printf '#!/bin/sh\n' > "$work/bin/mdfind"
	chmod 755 "$work/bin/mdfind"
	run_install "" --no-binaries --no-app &&
	    fail "an install without a CrossOver was reported as done"
	grep -q 'CrossOver not found at /Applications' "$work/out" ||
	    fail "a missing CrossOver was not said to be"

	app=$work/home/Applications/CrossOver.app
	mkdir -p "$app/Contents/SharedSupport"
	mv "$work/cx" "$app/Contents/SharedSupport/CrossOver"
	run_install "" --no-binaries --no-app ||
	    fail "a CrossOver in ~/Applications was not found"

	mkdir "$work/a disk"
	mv "$app" "$work/a disk/CrossOver 26.app"
	mkdir "$work/broken.app"
	printf '#!/bin/sh\ncase $1 in *%s*) printf "%%s\\n" "%s" "%s" "%s" ;; esac\n' \
	    com.codeweavers.CrossOver "$work/broken.app" \
	    "$work/a disk/CrossOver 26.app" "$work/a disk/CrossOver 26.app" \
	    > "$work/bin/mdfind"
	rm -f "$work/bottles/alpha/drive_c/windows/system32/dinput8.dll"
	run_install "" --no-binaries --no-app ||
	    fail "a CrossOver macOS knows of was not found"
	installed_in alpha || fail "nothing was installed from it"
	unset CX
}

# A wine that fails, or is not there, stops the install with words of its own
# and the command to do it by hand.
test_a_wine_that_fails_is_said()
{
	conf=$work/bottles/alpha/cxbottle.conf

	for how in fails missing half; do
		build_tree alpha
		bad="dinput8 DisableHidraw"
		case $how in
		fails)	printf '#!/bin/sh\nexit 3\n' ;;
		half)	bad=DisableHidraw
			echo '#!/bin/sh'
			echo 'case $* in *Hidraw*) exit 3 ;; esac' ;;
		esac > "$work/cx/bin/wine"
		[ "$how" = missing ] && rm "$work/cx/bin/wine"

		run_install "" --no-binaries --no-app &&
		    fail "wine $how: reported as an install"
		for v in $bad; do
			grep -q "/v $v /t" "$work/out" ||
			    fail "wine $how: no way given to set $v by hand"
		done
		grep -q "/v dinput8 /t" "$work/out" && [ "$how" = half ] &&
		    fail "wine $how: told to set what was set"
		grep -q SDL_JOYSTICK "$conf" ||
		    fail "wine $how: the rest was not done"
	done
}

# And that command can be pasted, whatever the bottle is called.
test_the_command_to_run_by_hand_works()
{
	name="Bob's \"fast\" \$HOME game"
	build_tree "$name"
	mv "$work/cx/bin/wine" "$work/wine"
	run_install "" --no-binaries --no-app &&
	    fail "no wine, and reported as an install"
	mv "$work/wine" "$work/cx/bin/wine"

	sed -n '/^  CX_BOTTLE_PATH=/,/ \/f$/p' "$work/out" > "$work/by-hand"
	sh "$work/by-hand" || fail "the commands to run by hand do not run"
	cp "$work/cx/wine.log" "$work/by-hand.log"
	rm "$work/cx/wine.log"
	run_install "" --no-binaries --no-app || fail "wine is back but refused"
	cmp -s "$work/cx/wine.log" "$work/by-hand.log" ||
	    fail "the commands to run by hand are not what the install runs"
	[ "$(sort -u "$work/cx/wine.where")" = "$work/bottles" ] ||
	    fail "the commands to run by hand name another bottles folder"
}

# And the absence of syswow64 says nothing: it is where a prefix keeps its
# 32-bit DLLs, and a bottle that needs none has none. Refusing on that blocked
# the install outright for every bottle built without 32-bit support.
test_a_bottle_without_syswow64_is_still_installed_into()
{
	build_tree alpha
	rmdir "$work/bottles/alpha/drive_c/windows/syswow64"

	run_install "" --no-binaries --no-app ||
	    fail "a 64-bit bottle with no syswow64 was refused"
	installed_in alpha ||
	    fail "nothing was installed into it"
}

# The bundle is built into build/bin, and this looked for it beside the script
# instead, so it returned at once on every route that exists and --no-app
# switched off something that never ran.
test_the_application_is_installed_when_it_is_there()
{
	app=$work/home/Applications/crossover-wheel.app

	build_tree alpha
	stage_binaries
	stage_app

	run_install "" --no-bottle || :
	[ -f "$app/Contents/MacOS/t150menu" ] ||
	    fail "the application was not installed"

	# And --no-app has something to switch off. Nor does it go with the
	# proxy alone, which is what --no-binaries asks for.
	rm -rf "$work/home/Applications"
	run_install "" --no-bottle --no-app || :
	[ -d "$app" ] && fail "--no-app installed it anyway"
	run_install "" --no-binaries || fail "the proxy alone was not installed"
	[ -d "$app" ] && fail "--no-binaries installed it anyway"

	# A newer one takes the place of the old, and is not put inside it nor
	# inside a copy that was cut short.
	run_install "" --no-bottle || fail "the application was not installed"
	mkdir -p "$app.new/Contents"
	echo newer > "$work/stage/build/bin/crossover-wheel.app/Contents/\
MacOS/t150menu"
	run_install "" --no-bottle ||
	    fail "the application was not installed again"
	grep -q newer "$app/Contents/MacOS/t150menu" ||
	    fail "installing again kept the old application"
	[ "$(ls "$app")" = Contents ] ||
	    fail "something was left inside the application"
	[ -e "$app.new" ] && fail "a copy was left beside the application"
}

# What the application runs is the script in its own Resources, with the proxy
# beside it, no build folder and no -d.
test_the_applications_own_copy_finds_its_proxy()
{
	build_tree alpha
	mkdir "$work/Resources"
	mv "$work/stage/install.sh" "$work/src/t150-dinput8.dll" \
	    "$work/Resources/"
	if ! PATH=$work/bin:$PATH HOME=$work/home CX_ROOT=$work/cx \
	    BOTTLE_ROOT=$work/bottles sh "$work/Resources/install.sh" \
	    -b alpha --no-binaries --no-app > "$work/out" 2>&1; then
		fail "the application could not install its proxy"
		sed 's/^/    /' "$work/out" >&2
	fi
	installed_in alpha || fail "the application installed nothing"
}

# The daemon was t150d and crossover-wheelctl was t150ctl before they were
# renamed. An install from then has them in the prefix under those names with
# their pages, and installing again has to take all four away rather than leave
# the old programs running for anyone who types them.
test_the_old_names_are_replaced()
{
	build_tree alpha
	stage_binaries
	stage_pages
	stage_old_names

	run_install "" --no-bottle --no-app ||
	    fail "installing the binaries failed: $(cat "$work/out")"
	for new in bin/crossover-wheeld share/man/man8/crossover-wheeld.8 \
	    bin/crossover-wheelctl share/man/man1/crossover-wheelctl.1; do
		[ -f "$work/prefix/$new" ] || fail "$new was not installed"
	done
	for old in $OLD_NAMES; do
		[ -e "$work/prefix/$old" ] && fail "$old was left behind"
	done
}

# A program that is running goes on with the file it was started from, and one
# that cannot be copied leaves the old one there.
test_a_program_is_replaced_and_not_written_over()
{
	build_tree alpha
	stage_binaries
	run_install "" --no-bottle --no-app || fail "the first install failed"
	ln "$work/prefix/bin/crossover-wheeld" "$work/running"
	echo 'a newer one' > "$work/stage/build/bin/crossover-wheeld"

	run_install "" --no-bottle --no-app || fail "installing again failed"
	grep -q newer "$work/running" &&
	    fail "the program was written over in place"
	grep -q newer "$work/prefix/bin/crossover-wheeld" ||
	    fail "the program was not replaced"
	[ -x "$work/prefix/bin/crossover-wheeld" ] ||
	    fail "the program cannot be run"

	make_failing_cp crossover-wheeld
	run_install "" --no-bottle --no-app &&
	    fail "a program that could not be copied was reported as installed"
	grep -q newer "$work/prefix/bin/crossover-wheeld" ||
	    fail "a copy that failed ruined the program"
	[ -e "$work/prefix/bin/crossover-wheeld.new" ] &&
	    fail "a copy that failed was left behind"
}

# -n has to be honest: it says what it would do, writes nothing, and does not
# say that anything was done. Everything an install writes to or removes is
# there, since each step has a guard and words of its own.
test_dry_run_changes_nothing()
{
	build_tree alpha
	stage_binaries
	stage_pages
	stage_app
	stage_old_names
	mkdir -p "$work/home/Applications/crossover-wheel.app" \
	    "$work/home/Applications/crossover-wheel.app.new"
	for f in dinput8.dll dinput8_orig.dll; do
		printf 'somebody else wrote this\n' \
		    > "$work/bottles/alpha/drive_c/windows/system32/$f"
	done
	before=$(tree_sums)

	run_install "" -n || fail "-n exited nonzero"
	[ "$(tree_sums)" = "$before" ] || fail "-n changed something"
	grep -q 'would' "$work/out" || fail "-n said nothing about what it would do"
	for f in bin/t150d 'mkdir.*Applications' crossover-wheel.app \
	    com.apple.quarantine dinput8.dll DisableHidraw; do
		grep -q "would: .*$f" "$work/out" || fail "-n left $f out"
	done
	# Without the paths, which can hold any word.
	sed "s|$work||g" "$work/out" |
	    grep -E 'removed|cleared|kept|^==> done' &&
	    fail "-n said that something was done"
	grep -q '^==> nothing was changed' "$work/out" ||
	    fail "-n did not say that nothing was changed"

	# Nor does it fail for a wine that is not there.
	rm "$work/cx/bin/wine"
	run_install "" -n || fail "-n without a wine exited nonzero"
	grep -q 'no wine at' "$work/out" || fail "-n hid the missing wine"
}

test_every_bottle_in_the_list_can_be_chosen
test_the_choice_installs_into_that_bottle_only
test_naming_a_bottle_works_for_every_name
test_an_accented_bottle_is_found_by_both_spellings
test_a_link_to_a_bottle_does_not_take_its_name
test_one_bottle_needs_no_question
test_bad_answers_are_refused
test_the_builtin_is_what_lands_beside_the_proxy
test_the_hidapi_setting_is_matched_by_value
test_the_mfi_setting_is_matched_by_value
test_hidraw_is_turned_off_in_the_bottle
test_a_third_party_wrapper_is_never_lost
test_wines_placeholder_is_not_taken_for_a_wrapper
test_a_backup_put_back_is_installed_over_again
test_a_32_bit_bottle_is_refused
test_only_a_64_bit_builtin_is_taken
test_every_folder_of_dllpath_is_looked_in
test_a_bottles_folder_that_was_moved_is_found
test_a_crossover_kept_elsewhere_is_found
test_a_wine_that_fails_is_said
test_the_command_to_run_by_hand_works
test_the_two_dlls_cannot_be_mistaken
test_a_configuration_is_rewritten_whole_or_not
test_a_configuration_keeps_its_mode
test_a_copy_that_fails_changes_nothing
test_a_configuration_that_cannot_be_copied_stays
test_a_link_in_the_bottle_is_replaced_not_followed
test_a_bottle_without_syswow64_is_still_installed_into
test_the_application_is_installed_when_it_is_there
test_the_applications_own_copy_finds_its_proxy
test_the_old_names_are_replaced
test_a_program_is_replaced_and_not_written_over
test_dry_run_changes_nothing

if [ "$failures" -ne 0 ]; then
	printf 'install_check: %d failure(s)\n' "$failures" >&2
	exit 1
fi

printf 'install_check: ok\n'
