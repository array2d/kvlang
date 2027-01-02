set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."
if [[ -n ${KVSPACE:-} ]]; then
    store=$KVSPACE
else
    directory=$(mktemp -d)
    trap 'rm -rf "$directory"' EXIT
    store="shm://$directory/window"
fi

bin/rwkernellayout "$store" clang rwkernel/_*.c rwkernel/*/_*.c rwkernel/*/*/_*.c
for source in stdlib/{stdio/print,print,string/manipulation,math,networld/fs/binary,graphics/camera,gltf/gltf,graphics/material,graphics/render,surface/surface,graphics/transform,keyboard/keyboard,mouse/mouse,window/window,graphics/mesh,graphics/orbit}.kv
do
    bin/kvlanglayout "$source" "$store"
done
bin/v9 compile "$store" /lib/surface/triangulate
