#!/usr/bin/env bash
# Builds the MLV/MCRAW parser and the export job for the host with
# AddressSanitizer and runs open_clip_test.c and export_write_test.cpp against
# them. Needs only clang (or CC=gcc CXX=g++). On Linux it also reports leaks.
# Also available as ./gradlew :app:hostNativeTest

set -euo pipefail

TEST_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CPP_DIR="$TEST_DIR/../../main/cpp"
MLV_DIR="$CPP_DIR/src/mlv"
CC="${CC:-clang}"
CXX="${CXX:-clang++}"
FLAGS=(-g -O1 -w -fsanitize=address -fno-sanitize-recover=all -DSTDOUT_SILENT -I"$MLV_DIR")
CFLAGS=(-std=gnu99 "${FLAGS[@]}")
CXXFLAGS=(-std=gnu++17 "${FLAGS[@]}" -I"$TEST_DIR/include" -I"$CPP_DIR/jni" -I"$CPP_DIR/src" -I"$CPP_DIR/include")
CHECKED=(-Dclose=checked_close -Dfclose=checked_fclose)

OUT="$(mktemp -d "${TMPDIR:-/tmp}/open_clip_test.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT

SOURCES=(
    "$MLV_DIR"/video_mlv.c
    "$MLV_DIR"/camid/camera_id.c
    "$MLV_DIR"/liblj92/lj92.c
    "$MLV_DIR"/mcraw/{mcraw,cJSON}.c
    "$MLV_DIR"/llrawproc/{darkframe,dualiso,hist,llrawproc,patternnoise,pixelproc,stripes}.c
)
JOBS=()
wait_for_jobs() {
    for job in "${JOBS[@]}"; do wait "$job"; done
    JOBS=()
}

for source in "${SOURCES[@]}"; do
    "$CC" "${CFLAGS[@]}" "${CHECKED[@]}" -c "$source" -o "$OUT/$(basename "$source").o" & JOBS+=($!)
done
"$CC" "${CFLAGS[@]}" -c "$CPP_DIR/src/dng/dng.c" -o "$OUT/dng.o" & JOBS+=($!)
"$CC" "${CFLAGS[@]}" -c "$TEST_DIR/open_clip_stubs.c" -o "$OUT/stubs.o" & JOBS+=($!)
"$CXX" "${CXXFLAGS[@]}" -c "$CPP_DIR/jni/export/export_handler.cpp" -o "$OUT/export_handler.o" & JOBS+=($!)
"$CXX" "${CXXFLAGS[@]}" -c "$TEST_DIR/export_write_test.cpp" -o "$OUT/export_write_test.o" & JOBS+=($!)
wait_for_jobs

build_and_run() {
    local round="$OUT/$1"
    shift
    mkdir "$round"
    "$CC" "${CFLAGS[@]}" "$@" -c "$MLV_DIR/audio_mlv.c" -o "$round/audio_mlv.o"
    "$CC" "${CFLAGS[@]}" "$@" -c "$TEST_DIR/open_clip_test.c" -o "$round/open_clip_test.o"
    "$CXX" -fsanitize=address "$OUT"/*.o "$round"/*.o -lm -lpthread -o "$round/open_clip_test"
    "$round/open_clip_test"
}
build_and_run size_t & JOBS+=($!)
# Models the 32-bit size_t of armeabi-v7a in audio_mlv.c.
build_and_run size_t_32bit -include "$TEST_DIR/model_32bit_size_t.h" & JOBS+=($!)
wait_for_jobs
