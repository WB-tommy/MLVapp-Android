#ifndef _video_mlv_
#define _video_mlv_

#include "raw.h"
#include "mlv.h"
#include "../processing/raw_processing.h"

/* mlvObject_t */
#include "mlv_object.h"

/* Usefull macros */
#include "macros.h"

/* All functions in one */
mlvObject_t * initMlvObjectWithClip(int * fds, int numFds, char * mlvPath, int preview, int * err, char * error_message);
mlvObject_t * initMlvObjectWithMcrawClip(int fd, char * mlvPath, int preview, int * err, char * error_message);

/* Initialises an MLV object. That's all you need to know */
mlvObject_t * initMlvObject();

/* Prints everything you'll ever need to know */
void printMlvInfo(mlvObject_t * video);

/* Reads an MLV file in to a video object(mlvObject_t struct)
 * only puts frame indexes and metadata in to the mlvObject_t, 
 * no debayering or processing */
/* error_message must hold at least MLV_ERROR_MESSAGE_SIZE bytes, longer messages are cut */
#define MLV_ERROR_MESSAGE_SIZE 256
int openMlvClip(mlvObject_t * video, int * fds, int numFds, char * mlvPath, int open_mode, char * error_message);
int openMcrawClip(mlvObject_t * video, int fd, char * mcrawPath, int open_mode, char * error_message);

/* return error codes of and open modes of openMlvClip() */
enum mlv_err { MLV_ERR_NONE, MLV_ERR_OPEN, MLV_ERR_IO, MLV_ERR_CORRUPTED, MLV_ERR_INVALID };
enum open_mode { MLV_OPEN_FULL, MLV_OPEN_MAPP, MLV_OPEN_PREVIEW };

/* Functions for saving cut or averaged MLV */
int saveMlvHeaders(mlvObject_t * video, FILE * output_mlv, int export_audio, int export_mode, uint32_t frame_start, uint32_t frame_end, const char * version, char * error_message);
int saveMlvAVFrame(mlvObject_t * video, FILE * output_mlv, int export_audio, int export_mode, uint32_t frame_start, uint32_t frame_end, uint32_t frame_index, uint64_t * avg_buf, char * error_message);
enum export_mode { MLV_FAST_PASS, MLV_COMPRESS, MLV_DECOMPRESS, MLV_AVERAGED_FRAME, MLV_DF_INT };
/* from darkframe.c */
extern int df_init(mlvObject_t * video);

/* Frees all memory and closes file */
void freeMlvObject(mlvObject_t * video);

/* To enable and disable caching */
void disableMlvCaching(mlvObject_t * video);
void enableMlvCaching(mlvObject_t * video);
/* Reset cache, to recache all frames, clears simgle frame cache too */
void resetMlvCache(mlvObject_t * video);
/* For setting how much can be cached - "MegaBytes" == MebiBytes (thanks dmilligan) */
void setMlvRawCacheLimitMegaBytes(mlvObject_t * video, uint64_t megaByteLimit);
void setMlvRawCacheLimitFrames(mlvObject_t * video, uint64_t frameLimit);

/* Links processing settings() with an MLV object */
void setMlvProcessing(mlvObject_t * video, processingObject_t * processing);
/* Function for WB Picker */
void findMlvWhiteBalance(mlvObject_t * video, uint64_t frameIndex, int posX, int posY, int *wbTemp, int *wbTint, int mode);

/* Functions for getting processed MLV frames - uses the 'processing' module,
 * Avalible in 8 and 16 bit! Neither is faster as processing for both is done in 16 bit,
 * only use more than one thread in threads argument for speedier preview, not for export
 * as it may have minor artifacts (though I haven't found them yet) */
void getMlvProcessedFrame8(mlvObject_t * video, uint64_t frameIndex, uint8_t * outputFrame, int threads);
void getMlvProcessedFrame16(mlvObject_t * video, uint64_t frameIndex, uint16_t * outputFrame, int threads);

/* Unpacks the bits of a frame to get a bayer B&W image (without black level correction)
 * Needs memory sized: sizeof(uint16_t) * getMlvHeight(video) * getMlvWidth(video).
 * Output remains at the file's native sensor-code scale; RAW corrections are not applied. */
int getMlvRawFrameUint16(mlvObject_t * video, uint64_t frameIndex, uint16_t * unpackedFrame);
/* Decoder selection applies only to MCRAW payloads. */
enum mcraw_decoder_backend
{
    MCRAW_DECODER_BASELINE = 0,
    MCRAW_DECODER_ROW_PARALLEL = 1
};

typedef struct
{
    uint64_t read_ns;
    uint64_t decode_ns;
    uint64_t raw_processing_ns;
    int requested_backend;
    int actual_backend;
    int decoder_threads;
    int fallback_count;
} mcraw_decode_metrics_t;

typedef struct
{
    float black_level;
    float white_level;
    uint32_t cfa_pattern;
    int sample_bit_depth;
} mlv_corrected_raw_info_t;

/* Prepare one playback Bayer frame using the same CPU-side low-level RAW
 * correction path as normal preview, but stop before levels, white balance,
 * and demosaic. Output is canonical RGGB at full 16-bit code scale so GLES can
 * apply levels/WB and bilinear demosaic consistently for MLV and MCRAW. */
int getMlvRawFrameCorrectedUint16(mlvObject_t * video, uint64_t frameIndex,
                                  uint16_t * correctedFrame,
                                  int requested_backend,
                                  int decoder_threads,
                                  mcraw_decode_metrics_t * metrics,
                                  mlv_corrected_raw_info_t * corrected_info);
/* Decode native-scale Bayer with the clip's configured MCRAW policy while
 * preserving the recorded CFA for native-CFA/DNG export consumers. */
int getMlvRawFrameNative(mlvObject_t * video, uint64_t frameIndex,
                         uint16_t * unpackedFrame);
/* Configure the shared MCRAW policy. Unsupported formats continue to use their
 * built-in decoder. The row-parallel worker count is clamped internally. */
void setMlvMcrawDecoder(mlvObject_t * video, int decoder_backend,
                        int decoder_threads);
int getMlvMcrawParallelValidationState(const mlvObject_t * video);
void getMlvRawFrameFloat(mlvObject_t * video, uint64_t frameIndex, float * outputFrame);

/* Gets a debayered 16 bit frame */
void getMlvRawFrameDebayered(mlvObject_t * video, uint64_t frameIndex, uint16_t * outputFrame);

/* For processing only, no use to average library user ;) Camera RGB -> sRGB */
void getMlvCameraTosRGBMatrix(mlvObject_t * video, double * outputMatrix); /* Still havent had any success here */

/* Gets image aspect ratio according to RAWC block info, calculating from binnin + skipping values */
float getMlvAspectRatio(mlvObject_t * video);

/* Set imaginary lossless bit depth value */
void setMlvLosslessBpp(mlvObject_t * video);

/******************************** 
 ********* PRIVATE AREA *********
 ********************************/

/* Add as many of these as you want :) */
void an_mlv_cache_thread(mlvObject_t * video);

/* Marks all frames as not cached */
void mark_mlv_uncached(mlvObject_t * video);

/* Clears cache by freeing then reallocating (RAM usage down until frames written) */
void clear_mlv_cache(mlvObject_t * video);

/* Returns 1 on success, or 0 if all are cached */
int find_mlv_frame_to_cache(mlvObject_t * video, uint64_t *index,
                            uint64_t *generation); /* Outputs claimed frame + generation */

/* Adds one thread, active total can be checked in mlvObject->cache_thread_count */
void add_mlv_cache_thread(mlvObject_t * video);

/* OLD DEPRACTEDFSDJKHJKLAJSKDLJ KLSDJKL AJSD LKSAJDLKSAJDLK DKJS */
void cache_mlv_frames(mlvObject_t * video);

/* Gets a debayered frame; how is it different from getMlvRawFrameDebayered?... it doesn't get it from cache ever
 * also you must allocate it some temporary memory because that's how it works and you shouldnt be looking anyway */
void get_mlv_raw_frame_debayered(mlvObject_t * video,
                                  uint64_t frame_index,
                                  float * temp_memory,
                                  uint16_t * output_frame,
                                  int debayer_type,
                                  llrpFrameResult_t *frame_result ); /* Debayer type: 0=bilinear 1=amaze */

/* Produces a corrected float RAW frame and its exact low-level result without
 * publishing either into the shared frame cache. Cache callers commit the
 * pair only after validating their cache generation. */
llrpFrameResult_t get_mlv_raw_frame_float_result(
    mlvObject_t *video, uint64_t frame_index, float *output_frame);

/* Thumbnail Creation with a downscaled raw image sub-sampling algorithm is used. */
void get_sub_sampling_downscale_thumnail(mlvObject_t *video, uint8_t *out_buffer, int downscale_factor, int threads);

/* Thumbnail Creation with full debayer, but downscaled image processing */
void get_area_average_downscale_thumnail(mlvObject_t *video, uint8_t *out_buffer, int downscale_factor, int threads);

#endif
