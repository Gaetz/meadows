#!/bin/bash
# The same views of the water, before and after a change (docs/RENDERING.md §9.1).
#
#   tools/scripts/water_views.sh <outDir> [view...]
#   views: lake river fall beach magic        (default: all)
#   HOUR=18.3 tools/scripts/water_views.sh /some/dir lake
#
# One picture or more per view, <view>-<n>.png, and the game's log. The game
# runs in <outDir>/game, a copy: nothing is written in the terrain cache, the
# settings or the shader caches of a real one. GAME names another game folder.
# Places belong to seed 1337, bake 174.
set -u
if [ $# -lt 1 ]; then sed -n '2,12p' "$0"; exit 1; fi
if pgrep -x true-adventurer >/dev/null; then
    echo "a game is open: close it first"; exit 1
fi
root=$(cd "$(dirname "$0")/../.." && pwd)
game=${GAME:-$root/cmake-build-release/game}
mkdir -p "$1"; out=$(cd "$1" && pwd); shift
hour=${HOUR:-10}
copy=$out/game
if [ ! -d "$copy" ]; then
    mkdir -p "$copy/data"
    for d in base cache mods plugins.toml; do
        ln -s "$game/data/$d" "$copy/data/$d"
    done
    # -c: a clone, on the disks that know it.
    cp -Rc "$game/terrain-cache" "$copy/" 2>/dev/null ||
        cp -R "$game/terrain-cache" "$copy/"
fi
cp "$game/true-adventurer" "$copy/"
rm -rf "$copy/data/shaders"; cp -R "$game/data/shaders" "$copy/data/"

# `capture` takes the next frame: the wait after it keeps the view still.
shot() { echo "capture $out/$1.png;wait 0.6"; }
# Fifteen seconds and more after a jump: ground, plants, then the simulation.
views() {
    case $1 in
    lake) secs=26
        echo "tp 1328 3204;look 1328 3204 1.7 1328 3276 1;wait 17;$(shot lake-1);gpuperf" ;;
    river) secs=26
        echo "tp 4500 3519;look 4500 3519 24 4560 3549 6;wait 17;$(shot river-1);gpuperf" ;;
    fall) secs=31
        echo "tp 3118 5130;look 3118 5130 3 3140 5098 6;wait 17;$(shot fall-1);look 3131 5112 2 3138 5100 4;wait 3;$(shot fall-2);gpuperf" ;;
    beach) secs=37
        echo "map -1 -1;wait 5;tp -290 -6368;look -290 -6368 2 -330 -6385 0;wait 18;$(shot beach-1);look -300 -6375 9 -330 -6385 0;wait 4;$(shot beach-2);gpuperf" ;;
    magic) secs=31
        echo "tp 1328 3204;fp aim 180 3;wait 14;spirit cast SpiritWaterJet;spirit throw 4;wait 1.6;$(shot magic-1);wait 3;fp aim 0 -22;spirit cast SpiritWater;spirit throw;wait 4;$(shot magic-2)" ;;
    *) echo "no such view: $1" >&2; return 1 ;;
    esac
}
[ $# -gt 0 ] || set -- lake river fall beach magic
for view in "$@"; do
    secs=0
    views "$view" > "$out/$view.console" || exit 1
    (cd "$copy" && MEADOWS_BOOT=sandbox MEADOWS_BOOT_SECONDS=$secs \
        MEADOWS_BOOT_CONSOLE="settime $hour;tgm;wait 1;$(cat "$out/$view.console")" \
        ./true-adventurer > "$out/$view.log" 2>&1)
    rm -f "$out/$view.console"
    ls "$out/$view"-*.png
    grep -o 'gpuperf -> GPU frame [0-9.]* ms avg' "$out/$view.log" || true
done
