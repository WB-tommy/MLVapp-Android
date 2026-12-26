/* Shared by open_clip_test.c and export_write_test.cpp. */
#pragma once
#include "mlv_object.h"

#ifdef __cplusplus
extern "C" {
#endif
/* One audio block at time 0, then 16x8 frames 40 ms apart. */
mlvObject_t * open_mlv_with_audio(int channels, int bits, uint32_t audio_size, uint64_t video_timestamp, int frames);
mlvObject_t * open_good_mcraw(void);
void test_export_reports_failed_writes(void);
#ifdef __cplusplus
}
#endif
