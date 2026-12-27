#!/bin/sh
#
# update_check.sh - drive dist/update.sh against synthetic application bundles.
#
# update.sh is the only code in this project whose failure mode is that the
# person has no application at all. It does its work unattended on every user's
# machine, once the application has quit, with nothing watching stderr, which
# is the reason its own comment gives for every exit having to end with
# something back on screen. It has already had one fault of exactly that shape,
# and a regression of it is invisible: the swap still works, and only the
# person whose swap failed ever finds out.
#
# Nothing here needs a Mac. The bundles are directories, told apart by a file
# inside them, and "open" is a script on PATH that records what it was asked to
# open, which is the only externally visible thing update.sh does on its way
# out.
#
# Copyright (c) 2026 Renaud Allard
# SPDX-License-Identifier: BSD-2-Clause

set -u

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$root/tmp/update_check.$$
script=$root/dist/update.sh
failures=0

trap 'chmod -R u+w "$work" 2>/dev/null; rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

fail()
{
	printf 'FAIL %s\n' "$*" >&2
	failures=$((failures + 1))
}

# One case below keeps a copy from being deleted by taking write permission off
# a directory, and root ignores directory write permission, so there it would
# report a failure of update.sh where the only thing that failed is the way
# the case sets itself up. Skipped out loud rather than left to pass or fail
# by accident: a build as root is an ordinary thing in a container.
as_root=0
[ "$(id -u)" = 0 ] && as_root=1

skip()
{
	printf 'SKIP %s\n' "$*" >&2
}

# A bundle is a directory with a name inside it, which is how a swap that put
# the wrong one in place is told from one that worked.
make_bundle()
{
	mkdir -p "$1/Contents/MacOS"
	printf '%s\n' "$2" > "$1/Contents/version"
}

bundle_is()
{
	[ -f "$1/Contents/version" ] &&
	    [ "$(cat "$1/Contents/version")" = "$2" ]
}

# A fresh tree, and an "open" that records rather than opening. update.sh
# resolves it with command -v, so putting it first on PATH is enough.
#
# The "mv" beside it fails the move of $fail_move and every move to $fail_to,
# and does the others. A move out of staged stands for one to another volume,
# where mv copies: one that fails leaves the half it copied, which is what a
# full disk does. A move within apps is a rename and leaves nothing.
build_tree()
{
	rm -rf "$work"
	mkdir -p "$work/bin" "$work/staged" "$work/apps"
	cat > "$work/bin/open" <<'EOF'
#!/bin/sh
printf '%s\n' "$1" >> "$OPEN_LOG"
cat "$ERR_LOG" > "${OPEN_LOG%.log}.saw"
EOF
	cat > "$work/bin/mv" <<'EOF'
#!/bin/sh
[ "$1" = "$FAIL_MOVE" ] || [ "$2" = "$FAIL_TO" ] || exec /bin/mv "$@"
case $1 in
*/staged/crossover-wheel.app)
	mkdir -p "$2/Contents/MacOS" ;;
esac
exit 1
EOF
	chmod +x "$work/bin/open" "$work/bin/mv"
	fail_move=
	fail_to=
	close_stderr=
	: > "$work/open.log"
	: > "$work/err.log"
	make_bundle "$work/apps/crossover-wheel.app" old
	make_bundle "$work/staged/crossover-wheel.app" new
}

run_update()
{
	(
		[ -z "$close_stderr" ] || exec 2>&-
		PATH="$work/bin:$PATH" OPEN_LOG="$work/open.log" \
		    FAIL_MOVE="$fail_move" FAIL_TO="$fail_to" \
		    ERR_LOG="$work/err.log" \
		    sh "$script" "$@"
	) 2>>"$work/err.log"
}

# A process that has already gone, which is what the application is by the time
# this runs. $$ of a subshell that has exited is not reliably free, so a real
# one is started and waited for.
dead_pid()
{
	sh -c 'exit 0' &
	p=$!
	wait "$p" 2>/dev/null
	printf '%s\n' "$p"
}

test_a_swap_that_works()
{
	build_tree
	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" ||
	    fail "a swap that should work reported failure"

	bundle_is "$work/apps/crossover-wheel.app" new ||
	    fail "the new application is not at the target"
	[ ! -e "$work/apps/crossover-wheel.app.crossover-wheel-previous" ] ||
	    fail "the old application was left beside the new one"
	[ ! -e "$work/staged/crossover-wheel.app" ] ||
	    fail "the staged copy was left behind"
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back on screen after a successful swap"
}

# The application stops its daemon before it goes, and that waits for the wheel.
# The "sleep" here takes no time and ends the process at the 150th one, which is
# half a minute of the real one.
test_it_waits_for_one_that_is_slow_to_quit()
{
	build_tree
	sleep 60 &
	live=$!
	cat > "$work/bin/sleep" <<EOF
#!/bin/sh
printf x >> "$work/naps"
[ "\$(wc -c < "$work/naps")" -ne 150 ] || kill $live
EOF
	chmod +x "$work/bin/sleep"

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$live" ||
	    fail "an application that took its time to quit was given up on"
	kill "$live" 2>/dev/null

	bundle_is "$work/apps/crossover-wheel.app" new ||
	    fail "the swap did not wait for an application slow to quit"
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back on screen after a slow quit"
}

# One that does not go is left alone in the end, after ten minutes: 3000 times a
# "sleep" that takes no time here. The process ends at the 3300th, so that a
# script that goes on waiting is found swapping it.
test_it_gives_up_on_one_that_does_not_quit()
{
	build_tree
	sleep 300 &
	live=$!
	echo 0 > "$work/naps"
	cat > "$work/bin/sleep" <<EOF
#!/bin/sh
read n < "$work/naps"
echo \$((n + 1)) > "$work/naps"
[ "\$n" -lt 3300 ] || kill $live 2>/dev/null || :
EOF
	chmod +x "$work/bin/sleep"

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$live" &&
	    fail "an application that never quit was swapped"
	kill "$live" 2>/dev/null

	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "an application that never quit was touched"
	[ "$(cat "$work/naps")" -ge 3000 ] ||
	    fail "an application was given up on before ten minutes"
}

# The application on another volume, and no room there for the new one. What was
# copied has to go, and must never be what is put back on screen.
test_half_a_copy_changes_nothing()
{
	build_tree
	fail_move=$work/staged/crossover-wheel.app

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "half a copy of the new application reported success"

	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "half a copy is where the old application was"
	[ "$(ls "$work/apps")" = crossover-wheel.app ] ||
	    fail "half a copy was left beside the old application"
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back on screen after half a copy"

	# With no application there either, half a copy is still of no use.
	rm -rf "$work/apps/crossover-wheel.app"
	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "half a copy with nothing to replace reported success"
	[ -z "$(ls "$work/apps")" ] ||
	    fail "half a copy was left where there was no application"
}

test_a_failed_move_aside_changes_nothing()
{
	build_tree
	fail_move=$work/apps/crossover-wheel.app

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "a swap that could not move the old one aside reported success"

	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "a failed move aside disturbed the target"
	[ "$(ls "$work/apps")" = crossover-wheel.app ] ||
	    fail "the new application was left beside the old one"
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back on screen after a failed move aside"
}

# Saying what went wrong can fail too, and the application matters more.
test_a_reason_that_cannot_be_written_still_opens_the_application()
{
	build_tree
	fail_move=$work/staged/crossover-wheel.app
	close_stderr=1

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "a failure that could not be written reported success"

	[ "$(ls "$work/apps")" = crossover-wheel.app ] ||
	    fail "half a copy was left when the reason could not be written"
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back when the reason could not be written"
}

# The same with nobody left to read it, which ends a script by a signal.
test_a_reason_nobody_reads_still_opens_the_application()
{
	build_tree
	fail_move=$work/staged/crossover-wheel.app
	pid=$(dead_pid)

	PATH="$work/bin:$PATH" OPEN_LOG="$work/open.log" \
	    FAIL_MOVE="$fail_move" FAIL_TO= ERR_LOG="$work/err.log" \
	    sh "$script" "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$pid" 2>&1 >/dev/null | true
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back when nobody read the reason"
}

# The application that comes back tells the reason, so it is there by then.
test_the_reason_is_there_before_the_application()
{
	build_tree
	fail_move=$work/staged/crossover-wheel.app

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "a move in that failed reported success"
	grep -q "nothing was changed" "$work/open.saw" ||
	    fail "the application was opened before the reason was written"
}

# The one branch that can lose the application: the old one is already aside
# when the new one does not go in.
test_a_failed_move_in_puts_the_old_one_back()
{
	build_tree
	fail_move=$work/apps/crossover-wheel.app.crossover-wheel-new

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "a swap that could not move the new one in reported success"

	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "the old application did not come back to the target"
	[ "$(ls "$work/apps")" = crossover-wheel.app ] ||
	    fail "a copy was left beside the old application"
	grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
	    fail "nothing was put back on screen after a failed swap"
}

# Between the two renames there is no application in place, which is where the
# "mv" here sends the signal. To itself as well: bash ends on an INT only when
# what it waits for did.
test_a_signal_does_not_end_it_between_the_renames()
{
	for sig in HUP INT TERM; do
		build_tree
		cat > "$work/bin/mv" <<EOF
#!/bin/sh
/bin/mv "\$@" || exit 1
case \$2 in
*-previous)
	kill -$sig "\$PPID" "\$\$" ;;
esac
EOF

		run_update "$work/staged/crossover-wheel.app" \
		    "$work/apps/crossover-wheel.app" "$(dead_pid)" ||
		    fail "$sig between the renames ended the swap"

		bundle_is "$work/apps/crossover-wheel.app" new ||
		    fail "$sig between the renames left no application"
		grep -q "^$work/apps/crossover-wheel.app$" "$work/open.log" ||
		    fail "nothing was put back on screen after $sig"
	done
}

# Neither goes in, so there is nothing to open. Both have to be there still.
test_when_neither_goes_in_both_are_kept()
{
	build_tree
	app=$work/apps/crossover-wheel.app
	fail_to=$app

	run_update "$work/staged/crossover-wheel.app" "$app" "$(dead_pid)" &&
	    fail "a swap that put nothing in place reported success"

	bundle_is "$app.crossover-wheel-previous" old ||
	    fail "the old application is gone with nothing in its place"
	bundle_is "$app.crossover-wheel-new" new ||
	    fail "the new application is gone with nothing in its place"
}

# A previous run that died on its way leaves the old one or the new one beside
# the application. They have to be cleared rather than block the swap.
test_a_stale_previous_copy_does_not_block_the_swap()
{
	build_tree
	make_bundle "$work/apps/crossover-wheel.app.crossover-wheel-previous" \
	    stale
	make_bundle "$work/apps/crossover-wheel.app.crossover-wheel-new" stale

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" ||
	    fail "a stale previous copy stopped a swap that should work"

	bundle_is "$work/apps/crossover-wheel.app" new ||
	    fail "the new application is not at the target after a stale copy"
	[ "$(ls "$work/apps")" = crossover-wheel.app ] ||
	    fail "a stale copy survived the swap"
}

# The two together, which is the combination that can nest the application one
# directory deeper than its own path and so lose it.
#
# A stale copy left by an earlier run is a directory, and mv moves a source
# into a directory that already exists rather than renaming onto it. So a swap
# that does not clear the stale copy first puts the old bundle at
# $old/crossover-wheel.app, and the recovery that follows a failed move in
# brings that back to $target, leaving the application at
# $target/crossover-wheel.app where nothing looks for it.
test_a_stale_copy_and_a_failed_move_in_still_restore_the_application()
{
	build_tree
	make_bundle "$work/apps/crossover-wheel.app.crossover-wheel-previous" \
	    stale
	fail_move=$work/apps/crossover-wheel.app.crossover-wheel-new

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "a swap that could not move the new one in reported success"

	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "the old application is not back at its own path"
	[ ! -e "$work/apps/crossover-wheel.app/crossover-wheel.app" ] ||
	    fail "the old application came back nested inside its own path"
}

# The old copy can hold something this user may not delete. The new application
# is in place by then, so it has to be opened all the same, and the copy that
# stays must not stop the next update, which has to clear it once it can.
test_an_old_copy_that_cannot_be_deleted()
{
	if [ "$as_root" = 1 ]; then
		skip "an old copy that cannot be deleted: root can delete it"
		return
	fi

	build_tree
	app=$work/apps/crossover-wheel.app
	previous=$app.crossover-wheel-previous
	chmod a-w "$app/Contents"

	run_update "$work/staged/crossover-wheel.app" "$app" "$(dead_pid)" ||
	    fail "a swap that left the old copy behind reported failure"
	[ -d "$previous" ] ||
	    fail "the old copy could be deleted, so this case tests nothing"
	bundle_is "$app" new ||
	    fail "the new application is not in place of one that stays"
	grep -q "^$app$" "$work/open.log" ||
	    fail "nothing was put back on screen when the old copy stayed"

	# From here on a new one that never went in stays as well.
	: > "$work/open.log"
	make_bundle "$app.crossover-wheel-new" stale
	chmod a-w "$app.crossover-wheel-new/Contents"
	make_bundle "$work/staged/crossover-wheel.app" newer
	run_update "$work/staged/crossover-wheel.app" "$app" "$(dead_pid)" ||
	    fail "a copy that cannot be deleted stopped the next update"
	bundle_is "$app" newer ||
	    fail "the next update did not get past the copy that stayed"
	grep -q "^$app$" "$work/open.log" ||
	    fail "nothing was put back on screen after the next update"
	[ ! -e "$previous.1" ] ||
	    fail "the next update left a copy of its own behind"
	[ ! -e "$app.crossover-wheel-new.1" ] ||
	    fail "the next update left its new copy behind"

	# Again with a failed move in, which must bring back the application
	# and not the copy that stayed.
	: > "$work/open.log"
	make_bundle "$work/staged/crossover-wheel.app" newest
	fail_move=$app.crossover-wheel-new.1
	run_update "$work/staged/crossover-wheel.app" "$app" "$(dead_pid)" &&
	    fail "a failed move in beside a copy that stayed reported success"
	bundle_is "$app" newer ||
	    fail "a failed move in did not bring back the application"
	grep -q "^$app$" "$work/open.log" ||
	    fail "nothing was put back on screen beside a copy that stayed"

	fail_move=
	chmod u+w "$previous/Contents" "$app.crossover-wheel-new/Contents"
	make_bundle "$previous.1" stale
	make_bundle "$work/staged/crossover-wheel.app" newest
	run_update "$work/staged/crossover-wheel.app" "$app" "$(dead_pid)" ||
	    fail "an update that can clear the copies reported failure"
	bundle_is "$app" newest ||
	    fail "the update that can clear the copies did not go in"
	[ "$(ls "$work/apps")" = crossover-wheel.app ] ||
	    fail "copies that can be deleted again were left behind"
}

# Nothing to install is not a reason to touch what is there.
test_a_missing_new_application_changes_nothing()
{
	build_tree
	rm -rf "$work/staged/crossover-wheel.app"

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$(dead_pid)" &&
	    fail "a missing new application reported success"

	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "a missing new application disturbed the target"
	[ ! -s "$work/open.log" ] ||
	    fail "a missing new application still moved the target aside"
}

test_the_arguments_are_checked()
{
	build_tree
	if run_update "$work/staged/crossover-wheel.app"; then
		fail "one argument was accepted"
	fi

	# set -eu ends the script on an unset $2 whether or not the guard is
	# there, so a non-zero exit proves nothing about the guard. Only its
	# own message does.
	grep -q "^usage: " "$work/err.log" ||
	    fail "one argument was refused by set -u rather than by the check"
}

# It must not swap while the application it is replacing is still running: a
# bundle moved under a live process is how a half updated application happens.
test_it_waits_for_the_process_to_go()
{
	build_tree
	sleep 2 &
	live=$!

	run_update "$work/staged/crossover-wheel.app" \
	    "$work/apps/crossover-wheel.app" "$live" &
	updater=$!

	sleep 1
	bundle_is "$work/apps/crossover-wheel.app" old ||
	    fail "the swap happened while the application was still running"

	wait "$updater" 2>/dev/null
	bundle_is "$work/apps/crossover-wheel.app" new ||
	    fail "the swap did not happen once the application had gone"
}

test_a_swap_that_works
test_it_waits_for_one_that_is_slow_to_quit
test_it_gives_up_on_one_that_does_not_quit
test_half_a_copy_changes_nothing
test_a_failed_move_aside_changes_nothing
test_a_reason_that_cannot_be_written_still_opens_the_application
test_a_reason_nobody_reads_still_opens_the_application
test_the_reason_is_there_before_the_application
test_a_failed_move_in_puts_the_old_one_back
test_a_signal_does_not_end_it_between_the_renames
test_when_neither_goes_in_both_are_kept
test_a_stale_previous_copy_does_not_block_the_swap
test_a_stale_copy_and_a_failed_move_in_still_restore_the_application
test_an_old_copy_that_cannot_be_deleted
test_a_missing_new_application_changes_nothing
test_the_arguments_are_checked
test_it_waits_for_the_process_to_go

if [ "$failures" -ne 0 ]; then
	printf 'update_check: %d failure(s)\n' "$failures" >&2
	exit 1
fi

printf 'update_check: ok\n'
