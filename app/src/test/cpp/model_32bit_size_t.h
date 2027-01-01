/* Included first in audio_mlv.c and open_clip_test.c for a second test build. armeabi-v7a has a 32-bit
 * size_t, so an allocation of 4 GiB + n bytes silently becomes one of n bytes. */
#pragma once
#define MODEL_32BIT_SIZE_T
#include <stdint.h>
#include <stdlib.h>
#undef SIZE_MAX
#define SIZE_MAX UINT32_MAX
#define malloc(size) malloc((uint32_t)(size))
#define calloc(count, size) calloc((uint32_t)(count), (uint32_t)(size))
#define realloc(data, size) realloc(data, (uint32_t)(size))
