#!/bin/sh
# Run inside the SP-16 toolchain image with the QEMU 7.x plug-in header in QEMU_PLUGIN_INCLUDE.
set -eu
cd "$(dirname "$0")/.."
if [ "$#" -eq 0 ]; then
    echo "usage: QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh PLUGIN.clap [PLUGIN.clap ...]" >&2
    exit 2
fi
mkdir -p build
cc -O2 -fPIC -shared -I"${QEMU_PLUGIN_INCLUDE:-build}" tools/qemu-callback-count.c -o build/qemu-callback-count.so
arm-linux-gnueabi-g++ -std=c++17 -O2 -Wno-psabi -march=armv7-a -no-pie -DREVERIE_SP16 -DREVERIE_PROFILE_CALLBACKS \
    -Ithird_party/clap/include tests/fingerprint.cpp -static-libgcc -static-libstdc++ -ldl -o build/sp16-callback-bench
markers=$(arm-linux-gnueabi-nm build/sp16-callback-bench | awk '
    $3=="bench_begin" {b=$1} $3=="bench_end" {e=$1}
    END {if (!b || !e) exit 1; print "begin=" b ",end=" e}')
report=$(mktemp)
trap 'rm -f "$report"' EXIT
for plugin do
    for mode in pad layered worst storm burst automation split-1f split-2f split-3f split-4f split-7f split-15f; do
        case "$mode" in
            split-*) expected=56 ;;
            *) expected=297 ;;
        esac
        echo "$plugin $mode"
        FINGERPRINT_ONLY="unit-$mode" qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot \
            -plugin "./build/qemu-callback-count.so,$markers" build/sp16-callback-bench "$plugin" tests/fingerprint-sp16.txt > "$report" 2>&1 || {
                cat "$report" >&2
                exit 1
            }
        cat "$report"
        # A run only measures this scene if both its audio hash and its complete callback window were observed.
        awk -v scene="unit-$mode" -v blocks="$expected" '
            $1 == scene { hashes++ }
            /^Guest instructions per process call:/ {
                reports++
                if ($(NF-1) == "(" blocks && $NF == "blocks)") complete++
            }
            END { exit !(hashes == 1 && reports == 1 && complete == 1) }
        ' "$report" || { echo "Incomplete callback measurement for $mode (expected $expected blocks)" >&2; exit 1; }
    done
done
