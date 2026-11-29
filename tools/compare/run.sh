#!/usr/bin/env bash
# Builds maul-audio and its rivals (tools/compare/CMakeLists.txt) and
# measures each case two ways: its time per 10 ms block, the best of five
# runs on the host clock, with its share of one core; and its
# instructions per frame, counted by callgrind on the blocks alone.
# Linux only. Run it on an idle machine; timings are never a CI gate.
#
#     tools/compare/run.sh [case-pattern]
#
# Writes out/compare/results.txt: case, us per block, share of a core
# in %, instructions per frame. The device path's cases run against a
# private PipeWire daemon and its PulseAudio server, which it starts and
# stops with tools/pipewire_daemon.sh; they have no instruction count,
# since callgrind's slowdown would starve the stream.

set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
out=$root/out/compare
pattern=${1:-.}
mkdir -p "$out"

# WebRTC's audio processing module, v2.1 of the freedesktop.org build,
# with Meson from a virtual environment of its own.
webrtc_commit=846fe90a289f58b7c9303a635142aa2c7caa93e5 # v2.1
meson_version=1.6.1
prefix=$out/prefix
if [ ! -f "$prefix/.webrtc-$webrtc_commit" ]; then
    python3 -m venv "$out/venv"
    "$out/venv/bin/pip" install --quiet "meson==$meson_version"
    rm -rf "$out/webrtc"
    git init --quiet "$out/webrtc"
    git -C "$out/webrtc" fetch --quiet --depth 1 \
        https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing.git "$webrtc_commit"
    git -C "$out/webrtc" checkout --quiet FETCH_HEAD
    CC=clang-20 CXX=clang++-20 "$out/venv/bin/meson" setup "$out/webrtc/build" "$out/webrtc" \
        --buildtype=release --prefix="$prefix" --libdir=lib -Ddefault_library=shared
    "$out/venv/bin/meson" install -C "$out/webrtc/build" >/dev/null
    touch "$prefix/.webrtc-$webrtc_commit"
fi

abseil=("$out"/webrtc/subprojects/abseil-cpp-*/)
CC=clang-20 CXX=clang++-20 PKG_CONFIG_PATH=$prefix/lib/pkgconfig \
    cmake -S "$root/tools/compare" -B "$out/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCOMPARE_ABSEIL_INCLUDE="${abseil[0]}" >/dev/null
cmake --build "$out/build" --target compare_spatial compare_voice compare_device >/dev/null

results=$out/results.txt
: >"$results"
for harness in compare_spatial compare_voice; do
    binary=$out/build/$harness
    for case in $("$binary" list | grep -E "$pattern"); do
        # A case its library refuses (a missing data file, a context that
        # does not start) or that fails is reported, and the run goes on.
        if ! timed=$("$binary" time "$case"); then
            printf '%-34s %s\n' "$case" "$([[ $timed == *refused ]] && echo refused || echo failed)" |
                tee -a "$results"
            continue
        fi
        micro=$(echo "$timed" | awk '{print $3}')
        share=$(echo "$timed" | awk '{print $5}')
        valgrind --tool=callgrind --toggle-collect=Measured --callgrind-out-file="$out/$case.cg" \
            "$binary" count "$case" >"$out/$case.count" 2>/dev/null
        blocks=$(awk '{print $3}' "$out/$case.count")
        frames=$(awk '{print $5}' "$out/$case.count")
        ir=$(callgrind_annotate "$out/$case.cg" 2>/dev/null | awk '/PROGRAM TOTALS/ {gsub(",", "", $1); print $1}')
        per=$(awk -v ir="$ir" -v b="$blocks" -v f="$frames" 'BEGIN {printf "%.1f", ir / (b * f)}')
        printf '%-34s %10s us %8s %% %10s instructions a frame\n' "$case" "$micro" "$share" "$per" |
            tee -a "$results"
    done
done

# The device path, 20 s a case against the private server.
server=$out/sound-server
rm -rf "$server"
mkdir -p "$server"
"$root/tools/pipewire_daemon.sh" start "$server" >/dev/null
trap '"$root/tools/pipewire_daemon.sh" stop "$server" >/dev/null' EXIT
for case in maul-pipewire maul-pulse miniaudio-pulse; do
    if ! echo "device.$case" | grep -qE "$pattern"; then
        continue
    fi
    if ! measured=$(XDG_RUNTIME_DIR=$server/run "$out/build/compare_device" "$case" 20); then
        printf '%-34s %s\n' "device.$case" \
            "$([[ $measured == *refused ]] && echo refused || echo failed)" |
            tee -a "$results"
        continue
    fi
    micro=$(echo "$measured" | awk '{print $3}')
    share=$(echo "$measured" | awk '{print $5}')
    printf '%-34s %10s us %8s %% %10s\n' "device.$case" "$micro" "$share" "-" | tee -a "$results"
done
