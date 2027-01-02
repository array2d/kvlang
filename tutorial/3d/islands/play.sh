source "$(dirname "$0")/../window.sh"
for source in tutorial/3d/islands/{lighting,assets,controls,draw,play}.kv
do
    bin/kvlanglayout "$source" "$store"
done
bin/kvlang run "$store" /lib/islands/play
