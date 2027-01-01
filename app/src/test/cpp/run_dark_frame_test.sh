#!/usr/bin/env bash
# Builds the MLV core for the host with AddressSanitizer and runs
# dark_frame_test.c against it. Needs only clang (or CC=gcc).

set -euo pipefail

TEST_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="$TEST_DIR/../../main/cpp/src"
MLV_DIR="$SRC_DIR/mlv"
CC="${CC:-clang}"
FLAGS=(-std=gnu99 -g -O1 -w -fsanitize=address -fno-sanitize-recover=all -DSTDOUT_SILENT -I"$MLV_DIR")

OUT="$(mktemp -d "${TMPDIR:-/tmp}/dark_frame_test.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT

"$CC" "${FLAGS[@]}" \
    "$TEST_DIR"/dark_frame_{test,stubs}.c \
    "$SRC_DIR"/dng/dng.c \
    "$MLV_DIR"/{video_mlv,audio_mlv}.c \
    "$MLV_DIR"/camid/camera_id.c \
    "$MLV_DIR"/liblj92/lj92.c \
    "$MLV_DIR"/mcraw/{mcraw,cJSON}.c \
    "$MLV_DIR"/llrawproc/{darkframe,dualiso,hist,llrawproc,patternnoise,pixelproc,stripes}.c \
    -lm -lpthread -o "$OUT/dark_frame_test"
"$OUT/dark_frame_test"
