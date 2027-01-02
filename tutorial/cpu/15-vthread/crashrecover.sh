#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
export DYLD_LIBRARY_PATH="$PWD/lib${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}"
export LD_LIBRARY_PATH="$PWD/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
directory=$(mktemp -d)
trap 'rm -rf "$directory"' EXIT
export KVSPACE="shm://$directory/library"
bin/rwkernellayout "$KVSPACE" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
bin/kvlanglayout stdlib/stdio/print.kv "$KVSPACE" >/dev/null
bin/kvlanglayout stdlib/print.kv "$KVSPACE" >/dev/null
bin/kvlanglayout tutorial/cpu/15-vthread/02-crashrecover.kv "$KVSPACE"
bin/kvlang run "$KVSPACE" --executionreportdescriptor=3 /lib/init >"$directory/before" 3>"$directory/report" &
worker=$!
for ((attempt=0; attempt<200; attempt++)); do
    if grep -qx 'step 3' "$directory/before"; then
        break
    fi
    sleep 0.01
done
sleep 0.04
kill -KILL "$worker"
exitcode=0
wait "$worker" 2>/dev/null || exitcode=$?
[[ $exitcode == 137 ]]
printf 'step 1\nstep 2\nstep 3\n' | diff - "$directory/before"
identifier=$(sed -n 's/^started \([0-9][0-9]*\)$/\1/p' "$directory/report")
[[ -n $identifier ]]
bin/kvlanglayout /dev/stdin "$KVSPACE" <<EOF
lib progress/ {
    step:int64 = /crashtest/step
    println(step)
    frames:[]char/utf32 = kvlang/_printstack(uint64($identifier))
    print(frames)
}
lib completed/ {
    done:int64 = /crashtest/done
    println(done)
}
EOF
bin/kvlang run "$KVSPACE" /lib/progress/init >"$directory/stopped"
grep -qx '3' "$directory/stopped"
grep -qx "vthread $identifier status=host frames=2" "$directory/stopped"
grep -q '^pc: stackid=2 s0=' "$directory/stopped"
grep -q 'cur = rwkernel:networld/proc/_exec' "$directory/stopped"
[[ $(bin/kvspace list /crashtest/ | cut -f1) == step ]]
bin/kvlang resume "$KVSPACE" "$identifier" >"$directory/after"
printf 'step 4\nstep 5\ncomplete final= 5\n' | diff - "$directory/after"
bin/kvlang run "$KVSPACE" /lib/progress/init >"$directory/finished"
grep -qx '5' "$directory/finished"
grep -qx "vthread $identifier status=done frames=1" "$directory/finished"
[[ $(bin/kvlang run "$KVSPACE" /lib/completed/init) == 1 ]]
cat "$directory/before" "$directory/after"
