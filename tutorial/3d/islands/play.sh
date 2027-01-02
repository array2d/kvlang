set -euo pipefail
cd "$(dirname "$0")/../../.."
if [[ -n ${KVSPACE:-} ]]; then
    store=$KVSPACE
else
    directory=$(mktemp -d)
    trap 'rm -rf "$directory"' EXIT
    store="shm://$directory/islands"
fi

bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{print,string,math,networld/binary}.kv stdlib/graphics/*.kv stdlib/device/{keyboard,mouse,window}.kv tutorial/3d/islands/{lighting,assets,controls,draw,play}.kv
do
    bin/kvlanglayout "$source" "$store"
done
bin/v9 compile "$store" /lib/surface/triangulate
bin/kvlang run "$store" /lib/islands/play
