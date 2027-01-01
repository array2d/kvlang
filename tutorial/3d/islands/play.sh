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
for source in stdlib/{print,string,graphics,gltf}.kv stdlib/device/*.kv tutorial/3d/knot.kv tutorial/3d/islands/{camera,assets,controls,draw,play}.kv
do
    bin/kvlanglayout "$source" "$store"
done
bin/v9 compile "$store" /lib/surface/grid
bin/kvlang run "$store" /lib/islands/play
