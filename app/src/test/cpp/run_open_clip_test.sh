#!/usr/bin/env bash
# Builds the MLV/MCRAW parser for the host with AddressSanitizer and runs
# open_clip_test.c against it. Needs only clang (or CC=gcc).

set -euo pipefail

TEST_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MLV_DIR="$TEST_DIR/../../main/cpp/src/mlv"
CC="${CC:-clang}"
FLAGS=(-std=gnu99 -g -O1 -w -fsanitize=address -fno-sanitize-recover=all -DSTDOUT_SILENT -I"$MLV_DIR")

OUT="$(mktemp -d "${TMPDIR:-/tmp}/open_clip_test.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT

SOURCES=(
    "$MLV_DIR"/{video_mlv,audio_mlv}.c
    "$MLV_DIR"/camid/camera_id.c
    "$MLV_DIR"/liblj92/lj92.c
    "$MLV_DIR"/mcraw/{mcraw,cJSON}.c
    "$MLV_DIR"/llrawproc/{darkframe,dualiso,hist,llrawproc,patternnoise,pixelproc,stripes}.c
)
for source in "${SOURCES[@]}"; do
    "$CC" "${FLAGS[@]}" -Dclose=checked_close -Dfclose=checked_fclose \
        -c "$source" -o "$OUT/$(basename "$source").o"
done
"$CC" "${FLAGS[@]}" "$TEST_DIR"/open_clip_{test,stubs}.c "$OUT"/*.o -lm -lpthread -o "$OUT/open_clip_test"
"$OUT/open_clip_test"
