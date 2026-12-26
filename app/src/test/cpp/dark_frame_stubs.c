/* Link-time stand-ins for the caching, debayering and processing code that
 * dark_frame_test.c never reaches. No headers, so the types do not clash. */
#include <stdlib.h>

void setMlvRawCacheLimitMegaBytes(void) {}

#define UNUSED_STUB(name) void name(void) { abort(); }
UNUSED_STUB(add_mlv_cache_thread)
UNUSED_STUB(get_mlv_raw_frame_debayered)
UNUSED_STUB(applyProcessingObject)
UNUSED_STUB(processingFindWhiteBalance)
UNUSED_STUB(processingSetBlackAndWhiteLevel)
UNUSED_STUB(processingSetCamMatrix)
UNUSED_STUB(processingSetSharpeningBias)
UNUSED_STUB(mr_decode_video_frame)
UNUSED_STUB(mr_decode_video_frame_parallel)
UNUSED_STUB(demosaic)
