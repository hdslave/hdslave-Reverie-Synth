#!/bin/sh
# Run inside the SP-16 toolchain image with the QEMU 7.x plug-in header in QEMU_PLUGIN_INCLUDE.
set -eu
cd "$(dirname "$0")/.."
usage () {
    echo "usage: QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh PLUGIN.clap [PLUGIN.clap ...]" >&2
    echo "       QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh --cache BASELINE.clap CANDIDATE.clap" >&2
    echo "       QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh --passage BASELINE.clap CANDIDATE.clap" >&2
    echo "       QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh --presets BASELINE.clap CANDIDATE.clap" >&2
    echo "       QEMU_PLUGIN_INCLUDE=dir tools/bench-sp16.sh --pressure BASELINE.clap CANDIDATE.clap" >&2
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
if [ "$1" = "--pressure" ]; then
    # Prefix hashes for comparison so awk cannot round numeric-looking hex strings.
    # Include the first block, peak and the worst consecutive runs of steals.
    [ "$#" -eq 3 ] || usage
    work=$(mktemp -d build/sp16-pressure.XXXXXX)
    trap 'rm -rf "$work"' EXIT
    cc -O2 -Wall -Wextra -Werror -fPIC -shared -DREVERIE_BENCH_PRESSURE -I"${QEMU_PLUGIN_INCLUDE:-build}" \
        tools/qemu-callback-count.c -o "$work/count.so"
    build_fixture "$work/bench" -DREVERIE_BENCH_PRESSURE
    markers=$(find_markers "$work/bench")
    sha256sum "$2" "$3"
    for mode in double fast move release strum layers retrig sync switch bursts polar; do
        for side in base trial; do
            file=$2
            if [ "$side" = trial ]; then file=$3; fi
            cp -- "$file" "$work/Reverie.clap"
            (cd "$work" && FINGERPRINT_ONLY="pressure-$mode" qemu-arm -cpu cortex-a9 -L /opt/sp16/sysroot \
                -plugin "./count.so,$markers" ./bench ./Reverie.clap) > "$work/$side" 2>&1 || {
                    cat "$work/$side" >&2
                    exit 1
                }
        done
        awk -v scene="pressure-$mode" '
            FNR == 1 { side++ }
            $1 == scene && NF == 2 && length($2) == 16 && $2 ~ /^[[:xdigit:]]+$/ { hash[side] = $2; hashes[side]++ }
            $1 == "block" {
                if (NF != 3 || $2 !~ /^[0-9]+$/ || $2 != n[side]+0 || $3 !~ /^[0-9]+$/ || $3 < 1) bad = 1
                i = n[side]++
                cost[side,i] = $3
                total[side] += $3
                for (width=1; width<=8; width*=2) {
                    rolling[side,width] += $3
                    if (i >= width) rolling[side,width] -= cost[side,i-width]
                    if (rolling[side,width] > peak[side,width]) peak[side,width] = rolling[side,width]
                }
            }
            END {
                if (bad || n[1] != 311 || n[2] != 311 || hashes[1] != 1 || hashes[2] != 1 || ("h" hash[1]) != ("h" hash[2])) {
                    print scene ": incomplete run or different audio"; exit 1
                }
                for (s=1; s<=2; ++s)
                    printf "%s %s %s first %d mean %.1f peak %d pair %d four %d eight %d\n", scene, \
                        (s == 1 ? "base" : "trial"), hash[s], cost[s,0], total[s]/n[s], peak[s,1], peak[s,2], peak[s,4], peak[s,8]
            }
        ' "$work/base" "$work/trial"
    done
    exit 0
fi
if [ "$1" = "--presets" ]; then
    # Every factory sound with all its voices sounding and struck: the mean and the peak of each, and the same audio.
    [ "$#" -eq 3 ] || usage
    work=$(mktemp -d build/sp16-presets.XXXXXX)
    trap 'rm -rf "$work"' EXIT
    cc -O2 -Wall -Wextra -Werror -fPIC -shared -I"${QEMU_PLUGIN_INCLUDE:-build}" tools/qemu-callback-count.c -o "$work/count.so"
    build_fixture "$work/bench" -DREVERIE_BENCH_PRESETS
    markers=$(find_markers "$work/bench")
    mkdir "$work/base" "$work/cand"
    cp -- "$2" "$work/base/Reverie.clap"
    cp -- "$3" "$work/cand/Reverie.clap"
    (cd "$work" && sha256sum base/Reverie.clap cand/Reverie.clap)
    sed -n 's/^ *REVERIE_PRESET ("\([a-z0-9-]*\)",.*/\1/p' src/presets.h > "$work/keys"
    [ -s "$work/keys" ] || { echo "no presets found in src/presets.h" >&2; exit 1; }
    qemu=$(command -v qemu-arm)
    # shellcheck disable=SC2016
    (cd "$work" && awk '{ print "base/" $1; print "cand/" $1 }' keys | xargs -P "${BENCH_JOBS:-4}" -I{} sh -c '
        env -i FINGERPRINT_ONLY="preset-${1#*/}" "$2" -cpu cortex-a9 -L /opt/sp16/sysroot -plugin "./count.so,$3" \
            ./bench "./${1%/*}/Reverie.clap" > "$1.txt" 2>&1 || echo "FAIL $1" >> "$1.txt"' sh {} "$qemu" "$markers")
    failed=0
    printf '%-18s %10s %10s %8s %10s %10s %8s\n' preset 'mean' 'cand' '%' 'peak' 'cand' '%'
    while read -r key; do
        # Both runs need the scene's audio hash and all 642 callbacks after the warm-up. The hashes must be equal.
        awk -v key="$key" '
            FNR == 1 { side = NR == 1 ? "b" : "c" }
            $1 == "preset-" key && $2 ~ /^[[:xdigit:]]+$/ && length($2) == 16 { hash[side] = $2 }
            /^Guest instructions per process call: average [0-9.]+, max [0-9]+ \(642 blocks\)$/ {
                mean[side] = $7 + 0; peak[side] = $9 + 0
            }
            /^FAIL/ { bad = 1 }
            END {
                if (bad || !("b" in hash) || !("c" in hash) || !mean["b"] || !mean["c"]) { print key ": incomplete measurement"; exit 1 }
                printf "%-18s %10.0f %10.0f %+7.2f%% %10d %10d %+7.2f%%%s\n", key, mean["b"], mean["c"],
                    100 * (mean["c"] / mean["b"] - 1), peak["b"], peak["c"], 100 * (peak["c"] / peak["b"] - 1),
                    ("h" hash["b"]) == ("h" hash["c"]) ? "" : "  AUDIO DIFFERS " hash["b"] " " hash["c"]
                exit (("h" hash["b"]) != ("h" hash["c"]))
            }' "$work/base/$key.txt" "$work/cand/$key.txt" || failed=$((failed + 1))
    done < "$work/keys"
    count=$(wc -l < "$work/keys")
    [ "$failed" -eq 0 ] || { echo "$failed of $((count)) presets failed" >&2; exit 1; }
    echo "$((count)) presets, equal audio"
    exit 0
fi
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
        echo 'extended-chords cdce9dc4f656a8a8' > "$work/expected.txt"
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
                $0 == "extended-chords cdce9dc4f656a8a8" { hashes++ }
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
    for mode in pad layered worst storm burst automation hit-default hit-cold hit-held hit-offset hit-dense tails-64 split-1f split-2f split-3f split-4f split-7f split-15f; do
        case "$mode" in
            hit-*) expected=145 ;;
            split-*) expected=56 ;;
            tails-*) expected=779 ;;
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
