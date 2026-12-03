#!/usr/bin/env bash
# Echo cancellation quality at 48 kHz, below and above 8 kHz: the
# full-band canceller, the band-split prototype and WebRTC's AEC3 on the
# scenes of aec_quality.cpp, for each corpus apart.
#
#     tools/compare/aec_quality.sh [synthetic|vctk]...
#
# The vctk corpus is VCTK 0.92 (CC BY 4.0, Centre for Speech Technology
# Research, University of Edinburgh), 11.7 GB, fetched once into
# out/compare/corpus and checked by its hashes; only the talkers the
# scenes use are extracted. Nothing of it is committed. Writes
# out/compare/aec-quality-<corpus>.txt.

set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
out=$root/out/compare
if [ $# -gt 0 ]; then
    corpora=("$@")
else
    corpora=(synthetic vctk)
fi

# The build run.sh configures, WebRTC's module included.
if [ ! -f "$out/build/build.ninja" ]; then
    echo "no build in $out/build: run tools/compare/run.sh once first" >&2
    exit 2
fi
cmake --build "$out/build" --target aec_quality >/dev/null

vctk_url=https://datashare.ed.ac.uk/server/api/core/bitstreams/535f4286-e54c-4038-838c-a02285e32cb2/content
vctk_bytes=11747302977
vctk_md5=8a6ba2946b36fcbef0212cad601f4bfa
vctk_sha256=f96258be9fdc2cbff6559541aae7ea4f59df3fcaf5cf963aae5ca647357e359c
vctk_zip=$out/corpus/VCTK-Corpus-0.92.zip
vctk_dir=$out/corpus/vctk

fetch_vctk() {
    mkdir -p "$out/corpus"
    if [ ! -f "$vctk_dir/.verified" ]; then
        # Resumed where a run stopped; a whole file is not asked for again
        # (the server ignores a range past its end).
        if [ "$(stat -c %s "$vctk_zip" 2>/dev/null || echo 0)" != "$vctk_bytes" ]; then
            curl -sSL -C - --retry 5 -o "$vctk_zip" "$vctk_url"
        fi
        echo "$vctk_md5  $vctk_zip" | md5sum -c --quiet -
        echo "$vctk_sha256  $vctk_zip" | sha256sum -c --quiet -
        mkdir -p "$vctk_dir"
        for talker in p225 p226 p227 p228; do
            unzip -q -o "$vctk_zip" "wav48_silence_trimmed/$talker/*_mic1.flac" -d "$vctk_dir"
        done
        touch "$vctk_dir/.verified"
    fi
}

for corpus in "${corpora[@]}"; do
    results=$out/aec-quality-$corpus.txt
    case $corpus in
    synthetic) "$out/build/aec_quality" synthetic | tee "$results" ;;
    vctk)
        fetch_vctk
        "$out/build/aec_quality" vctk "$vctk_dir/wav48_silence_trimmed" | tee "$results"
        ;;
    *) echo "unknown corpus: $corpus" >&2 && exit 2 ;;
    esac
done
