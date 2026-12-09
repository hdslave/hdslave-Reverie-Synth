#!/bin/sh
# Run inside the SP-16 toolchain image with the QEMU 7.x plug-in header in QEMU_PLUGIN_INCLUDE.
# Proposes an order for the audio thread's functions (the REVERIE_PLACE_* numbers in src/fx.h) after their sizes
# change: it lists the code that callback 128 of each scene runs, then searches the order that leaves the fewest
# code lines past four in a set of the instruction cache. Paste the table it prints into src/fx.h, rebuild, and
# confirm with tools/bench-sp16.sh --cache.
set -eu
cd "$(dirname "$0")/.."
rounds=${1:-8000}
mkdir -p build
make build/Reverie-sp16.clap build/Reverie-sp16-symbols.clap build/reverie-sp16.o
work=$(mktemp -d build/sp16-order.XXXXXX)
trap 'rm -rf "$work"' EXIT
cc -O2 -Wall -Wextra -Werror -fPIC -shared -I"${QEMU_PLUGIN_INCLUDE:-build}" tools/qemu-callback-lines.c -o "$work/lines.so"
arm-linux-gnueabi-g++ -std=c++17 -O2 -Wno-psabi -march=armv7-a -no-pie -DREVERIE_SP16 -DREVERIE_PROFILE_CALLBACKS \
    -Ithird_party/clap/include tests/fingerprint.cpp -static-libgcc -static-libstdc++ -ldl -o "$work/bench"
markers=$(arm-linux-gnueabi-nm "$work/bench" | awk '
    $3=="bench_begin" {b=$1} $3=="bench_end" {e=$1}
    END {if (!b || !e) exit 1; print "begin=" b ",end=" e}')
qemu=$(command -v qemu-arm)
# The stripped clap runs, under the name the cache comparison gives it.
cp build/Reverie-sp16.clap "$work/Reverie.clap"
reports=
# Sustained scenes count double: their callbacks are the ones that repeat.
for scene in pad:2 layered:2 worst:2 storm:1 burst:1 automation:1 hit-default:1 hit-held:1 hit-offset:1 hit-dense:1; do
    mode=${scene%%:*}
    (cd "$work" && env -i CACHE_LAYOUT=reverie FINGERPRINT_ONLY="unit-$mode" "$qemu" -cpu cortex-a9 -L /opt/sp16/sysroot \
        -plugin "./lines.so,$markers" ./bench ./Reverie.clap ../../tests/fingerprint-sp16.txt) > "$work/$mode.lines" 2>&1 || {
            cat "$work/$mode.lines" >&2
            exit 1
        }
    grep -q "^unit-$mode [[:xdigit:]]\{16\}$" "$work/$mode.lines" || { echo "No audio hash for $mode" >&2; exit 1; }
    reports="$reports $work/$mode.lines:${scene##*:}"
done
# shellcheck disable=SC2086
python3 tools/sp16-code-order.py build/reverie-sp16.o build/Reverie-sp16-symbols.clap src/fx.h "$rounds" $reports
