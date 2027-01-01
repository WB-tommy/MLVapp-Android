/* Link-time stand-ins for the caching, debayering and processing code that
 * open_clip_test.c never reaches. No headers, so the types do not clash. */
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
UNUSED_STUB(dng_compress_image)
UNUSED_STUB(dng_decompress_image)
UNUSED_STUB(dng_pack_image_bits)
UNUSED_STUB(dng_unpack_image_bits)
UNUSED_STUB(mr_decode_video_frame)
UNUSED_STUB(mr_decode_video_frame_parallel)
UNUSED_STUB(demosaic)
