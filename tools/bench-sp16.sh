#!/bin/sh
# Run inside the SP-16 toolchain image with the QEMU 7.x plug-in header in QEMU_PLUGIN_INCLUDE.
set -eu
cd "$(dirname "$0")/.."
usage () {
    echo "usage: QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh PLUGIN.clap [PLUGIN.clap ...]" >&2
    echo "       QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh --cache BASELINE.clap CANDIDATE.clap" >&2
    echo "       QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh --passage BASELINE.clap CANDIDATE.clap" >&2
    exit 2
}
build_fixture () {
    fixture=$1
    shift
    arm-linux-gnueabi-g++ -std=c++17 -O2 -Wno-psabi -march=armv7-a -no-pie -DREVERIE_SP16 -DREVERIE_PROFILE_CALLBACKS \
        "$@" -Ithird_party/clap/include tests/fingerprint.cpp -static-libgcc -static-libstdc++ -ldl -o "$fixture"
}
find_markers () {
    arm-linux-gnueabi-nm "$1" | awk '
        $3=="bench_begin" {b=$1} $3=="bench_end" {e=$1}
        END {if (!b || !e) exit 1; print "begin=" b ",end=" e}'
}

[ "$#" -gt 0 ] || usage
mkdir -p build
if [ "$1" = "--cache" ] || [ "$1" = "--passage" ]; then
    [ "$#" -eq 3 ] || usage
    comparison=$1
    shift
    work=$(mktemp -d build/sp16-cache.XXXXXX)
    trap 'rm -rf "$work"' EXIT
    qemu=$(command -v qemu-arm)
    if [ "$comparison" = "--passage" ]; then
        cc -O2 -Wall -Wextra -Werror -fPIC -shared -DREVERIE_BENCH_PASSAGE -I"${QEMU_PLUGIN_INCLUDE:-build}" \
            tools/qemu-callback-count.c -o "$work/count.so"
        build_fixture "$work/bench" -DREVERIE_BENCH_PASSAGE
        echo 'extended-chords fc2f083db7ad5d9c' > "$work/expected.txt"
    else
        cc -O2 -Wall -Wextra -Werror -fPIC -shared -I"${QEMU_PLUGIN_INCLUDE:-build}" tools/qemu-callback-cache.c -o "$work/cache.so"
        build_fixture "$work/bench"
    fi
    markers=$(find_markers "$work/bench")
    for plugin do
        # A/B loads the same guest filename, with a fixed guest environment for each layout.
        cp -- "$plugin" "$work/Reverie.clap"
        checksum=$(sha256sum "$work/Reverie.clap")
        printf '%s  %s\n' "${checksum%% *}" "$plugin"
        if [ "$comparison" = "--passage" ]; then
            (cd "$work" && env -i FINGERPRINT_ONLY=extended-chords "$qemu" -cpu cortex-a9 -L /opt/sp16/sysroot \
                -plugin "./count.so,$markers" ./bench ./Reverie.clap expected.txt) > "$work/report" 2>&1 || {
                    cat "$work/report" >&2
                    exit 1
                }
            cat "$work/report"
            awk '
                $0 == "extended-chords fc2f083db7ad5d9c" { hashes++ }
                /^Guest instructions per process call: average [0-9]+[.][0-9], max [1-9][0-9]* \(3467 blocks\)$/ { totals++ }
                /^Follow-up callbacks: 64, p95 [1-9][0-9]*, max [1-9][0-9]*$/ { hits++ }
                END { exit !(hashes == 1 && totals == 1 && hits == 1) }
            ' "$work/report" || { echo "Incomplete 192-chord passage measurement" >&2; exit 1; }
            continue
        fi
        for layout in short long; do
            case "$layout" in
                short) padding=reverie ;;
                long) padding=reverie-model-with-a-second-guest-stack-alignment-for-the-matched-callback-comparison ;;
            esac
            for mode in burst hit-dense hit-offset; do
                case "$mode" in burst) expected=297 ;; *) expected=145 ;; esac
                echo "$layout $mode"
                (cd "$work" && env -i CACHE_LAYOUT="$padding" FINGERPRINT_ONLY="unit-$mode" \
                    "$qemu" -cpu cortex-a9 -L /opt/sp16/sysroot -plugin "./cache.so,$markers" \
                    ./bench ./Reverie.clap ../../tests/fingerprint-sp16.txt) > "$work/report" 2>&1 || {
                        cat "$work/report" >&2
                        exit 1
                    }
                cat "$work/report"
                awk -v scene="unit-$mode" -v blocks="$expected" '
                    $1 == scene && NF == 2 && length($2) == 16 && $2 ~ /^[[:xdigit:]]+$/ { hashes++ }
                    $1 == 128 {
                        rows++
                        if (NF != 6 || $6 != blocks) exit 1
                        for (i=2; i<=6; ++i) if ($i !~ /^[0-9]+$/ || $i < 1) exit 1
                    }
                    END { if (rows != 1 || hashes != 1) exit 1 }
                ' "$work/report" || { echo "Incomplete cache measurement for $mode (expected $expected blocks)" >&2; exit 1; }
            done
        done
    done
    exit 0
fi
cc -O2 -fPIC -shared -I"${QEMU_PLUGIN_INCLUDE:-build}" tools/qemu-callback-count.c -o build/qemu-callback-count.so
build_fixture build/sp16-callback-bench
markers=$(find_markers build/sp16-callback-bench)
report=$(mktemp)
trap 'rm -f "$report"' EXIT
for plugin do
    for mode in pad layered worst storm burst automation hit-default hit-cold hit-held hit-offset hit-dense split-1f split-2f split-3f split-4f split-7f split-15f; do
        case "$mode" in
            hit-*) expected=145 ;;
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
