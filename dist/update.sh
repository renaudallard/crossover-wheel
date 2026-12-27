#!/bin/sh
#
# update.sh - swap a new copy of the application in for the running one.
#
# Run by the application as its last act, with its own process id, so this
# waits for it to be gone before touching anything. An application cannot
# replace itself while it is running, but it can ask a shell to do it after.
#
# The new bundle is brought in beside the old one first. That is a copy when the
# application is on another volume, and a copy can fail half way. After it there
# are only renames: the old bundle is moved aside rather than deleted, and only
# removed once the new one is in place. If the move in fails, the old one goes
# back. The failure mode of a self updater has to be "nothing happened", never
# "the application is gone".
#
# Usage: update.sh <new-app> <target-app> <pid>
#
# Copyright (c) 2026 Renaud Allard
# SPDX-License-Identifier: BSD-2-Clause

set -eu

[ $# -eq 3 ] || { echo "usage: $0 <new-app> <target-app> <pid>" >&2; exit 2; }

new=$1
target=$2
pid=$3

[ -d "$new" ] || { echo "no new application at $new" >&2; exit 1; }

# Wait for it to quit. It stops its daemon first, which waits for the wheel to
# take what is queued for it, and one that goes after this has given up is not
# opened again. Not forever though: something has gone wrong if it has not gone
# in ten minutes, and swapping a bundle under a running process is how you get a
# half-updated application.
i=0
while kill -0 "$pid" 2>/dev/null; do
	i=$((i + 1))
	if [ "$i" -gt 3000 ]; then
		echo "it is still running after 10 min, leaving it alone" >&2
		exit 1
	fi
	sleep 0.2
done

# The application has quit by now, so nothing is running and nothing is
# watching stderr. Every way out from here therefore has to end with an
# application on screen again, or the person is left with a machine that has
# the old version on disk, nothing in the menu bar, and no idea why.
reopen()
{
	command -v open >/dev/null 2>&1 || return 0
	[ -d "$1" ] || return 0
	open "$1" || :
}

# A name for a copy beside the application. An earlier update can have left one
# there. mv would move into that directory rather than replace it, so if it
# cannot be deleted this one takes the next free name.
free_name()
{
	rm -rf "$1" "$1".* || :
	name=$1
	n=0
	while [ -e "$name" ]; do
		n=$((n + 1))
		name=$1.$n
	done
	printf '%s\n' "$name"
}

# What was brought in goes again, unless nothing is in place without it. The
# reason comes before the application, which tells it when it starts, and a
# stderr that cannot be written must not end the script there.
give_up()
{
	[ ! -d "$target" ] || rm -rf "$incoming" || :
	trap '' PIPE
	echo "$1" >&2 || :
	reopen "$target"
	exit 1
}

incoming=$(free_name "$target.crossover-wheel-new")
old=$(free_name "$target.crossover-wheel-previous")

if ! mv "$new" "$incoming"; then
	rm -rf "$incoming" || :
	give_up "cannot bring the new application in, nothing was changed"
fi

# Between the two renames no application is in place, so from here to the end
# the usual requests to stop are ignored.
trap '' HUP INT TERM

if [ -d "$target" ] && ! mv "$target" "$old"; then
	give_up "cannot move the old application aside"
fi

if ! mv "$incoming" "$target"; then
	# Put it back. Better the version they had than none at all.
	if [ -d "$old" ]; then
		mv "$old" "$target" || :
	fi
	give_up "cannot move the new application in"
fi

# The new one is in, so an old one that cannot be deleted changes nothing. The
# next update tries again.
rm -rf "$old" || :

# Nothing downloaded by the application carries the quarantine flag a browser
# sets, so this one opens without any of the dialogs the first install needed.
reopen "$target"

exit 0
