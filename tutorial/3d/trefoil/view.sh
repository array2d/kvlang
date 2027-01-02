source "$(dirname "$0")/../window.sh"
bin/rwkernelglsl register "$store"
for source in stdlib/graphics/shader/sight.kv tutorial/3d/trefoil/{render,shader,orbit}.kv
do
    bin/kvlanglayout "$source" "$store"
done
bin/rwkernelglsl compile "$store" /lib/trefoil/vertex /lib/trefoil/fragment --write=/knot/
bin/kvlang call "$store" /lib/trefoil/view --read=/knot/
