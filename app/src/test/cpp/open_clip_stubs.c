/* Link-time stand-ins for the caching, debayering and processing code that the
 * host tests do not need. No headers, so the types do not clash. */
#include <stdlib.h>

void setMlvRawCacheLimitMegaBytes(void) {}
/* The CinemaDNG export renders one frame and throws the result away. */
void get_mlv_raw_frame_debayered(void) {}
void applyProcessingObject(void) {}
void processingSetBlackAndWhiteLevel(void) {}
/* 0 pixels decoded, which is how a damaged MCRAW frame looks. */
size_t mr_decode_video_frame(void) { return 0; }
size_t mr_decode_video_frame_parallel(void) { return 0; }

#define UNUSED_STUB(name) void name(void) { abort(); }
UNUSED_STUB(add_mlv_cache_thread)
UNUSED_STUB(processingFindWhiteBalance)
UNUSED_STUB(processingSetCamMatrix)
UNUSED_STUB(processingSetSharpeningBias)
UNUSED_STUB(demosaic)
UNUSED_STUB(processingSetClarity)
UNUSED_STUB(processingSetDCFactor)
UNUSED_STUB(processingSetDCRange)
UNUSED_STUB(processingSetExposureStops)
UNUSED_STUB(processingSetGamut)
UNUSED_STUB(processingSetHighlights)
UNUSED_STUB(processingSetImageProfile)
UNUSED_STUB(processingSetLCFactor)
UNUSED_STUB(processingSetLCRange)
UNUSED_STUB(processingSetLightening)
UNUSED_STUB(processingSetPivot)
UNUSED_STUB(processingSetSaturation)
UNUSED_STUB(processingSetShadows)
UNUSED_STUB(processingSetSharpening)
UNUSED_STUB(processingSetSimpleContrast)
UNUSED_STUB(processingSetTonemappingFunction)
UNUSED_STUB(processingSetTransferFunction)
UNUSED_STUB(processingSetVibrance)
UNUSED_STUB(processingSetWhiteBalance)
