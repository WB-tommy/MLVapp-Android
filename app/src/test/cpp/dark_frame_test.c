/* Host-side test for the external dark frame of an open clip: loading, bad
 * files, mode switches, closing. Run it with run_dark_frame_test.sh. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "video_mlv.h"
#include "llrawproc/darkframe.h"
#include "llrawproc/llrawproc.h"

enum { WIDTH = 16, HEIGHT = 8, PIXELS = WIDTH * HEIGHT, BPP = 14, BLACK = 2048, LIGHT = 5000 };

/* Adding the pixel index shows a dark frame that is shifted or cut. */
static int dark_value(int level, int pixel) { return level + pixel; }

static void put_block(FILE * out, const char * type, void * block, uint32_t header_size, uint32_t payload_size)
{
    uint32_t block_size = header_size + payload_size;
    memcpy(block, type, 4);
    memcpy((uint8_t *)block + 4, &block_size, 4);
    assert(fwrite(block, header_size, 1, out) == 1);
}

/* 14 bit samples, high bits first in little endian 16 bit words */
static void put_pixels(FILE * out, int level, int slope, uint32_t size)
{
    uint8_t packed[PIXELS * BPP / 8] = { 0 };
    for (int bit = 0; bit < PIXELS * BPP; ++bit)
    {
        int value = level + slope * (bit / BPP);
        int set = value >> (BPP - 1 - bit % BPP) & 1;
        packed[(bit / 8) ^ 1] |= set << (7 - bit % 8);
    }
    assert(size <= sizeof(packed) && fwrite(packed, size, 1, out) == 1);
}

enum kind { VALID, WRONG_SIZE, LOSSLESS, SHORT_FRAME, HUGE_FRAME_SPACE, CUT_FRAME, NO_FRAME, NOT_MLV, EMPTY, KIND_COUNT };

/* The file is unlinked right away, only its descriptor is used. */
static int new_mlv(enum kind kind, int level, int slope, int internal_level, uint32_t internal_size)
{
    char path[] = "/tmp/dark_frame_test.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE * out = fdopen(dup(fd), "wb");
    assert(out);
    unlink(path);

    const uint32_t frame_size = PIXELS * BPP / 8;
    if (kind == NOT_MLV) for (int i = 0; i < 4096; ++i) fputc(i * 7, out);
    if (kind == NOT_MLV || kind == EMPTY)
    {
        fclose(out);
        return fd;
    }

    mlv_file_hdr_t mlvi = { .videoClass = 1, .videoFrameCount = 1, .sourceFpsNom = 25, .sourceFpsDenom = 1 };
    if (kind == LOSSLESS) mlvi.videoClass |= MLV_VIDEO_CLASS_FLAG_LJ92;
    put_block(out, "MLVI", &mlvi, sizeof(mlvi), 0);
    mlv_rawi_hdr_t rawi = { .xRes = WIDTH, .yRes = HEIGHT };
    if (kind == WRONG_SIZE) rawi.yRes /= 2;
    rawi.raw_info.bits_per_pixel = BPP;
    rawi.raw_info.black_level = BLACK;
    rawi.raw_info.white_level = 16383;
    put_block(out, "RAWI", &rawi, sizeof(rawi), 0);
    if (internal_level)
    {
        mlv_dark_hdr_t dark = { .xRes = WIDTH, .yRes = HEIGHT, .bits_per_pixel = BPP, .black_level = BLACK };
        put_block(out, "DARK", &dark, sizeof(dark), internal_size);
        put_pixels(out, internal_level, 1, internal_size);
    }
    if (kind != NO_FRAME)
    {
        /* The frame ends the file, as in an averaged MLV. */
        mlv_vidf_hdr_t vidf = { .frameSpace = kind == HUGE_FRAME_SPACE ? frame_size + 1 : 0 };
        uint32_t size = kind == SHORT_FRAME ? frame_size / 2 : frame_size;
        put_block(out, "VIDF", &vidf, sizeof(vidf), size);
        put_pixels(out, level, slope, kind == CUT_FRAME ? size / 2 : size);
    }
    fclose(out);
    return fd;
}

/* An internal_level of 0 leaves out the DARK block. */
static mlvObject_t * open_clip(int internal_level, uint32_t internal_size)
{
    int fd = new_mlv(VALID, LIGHT, 0, internal_level, internal_size);
    char error[256] = { 0 };
    mlvObject_t * video = initMlvObject();
    video->stop_caching = 1;
    assert(openMlvClip(video, &fd, 1, "clip.MLV", MLV_OPEN_FULL, error) == MLV_ERR_NONE);
    llrpSetFixRawMode(video, FR_ON);
    llrpSetVerticalStripeMode(video, 0);
    llrpSetBadPixelMode(video, 0);
    return video;
}

/* The same steps as setDarkFrameFile() in raw_correction.cpp */
static int choose_dark_frame(mlvObject_t * video, int fd)
{
    char error[256] = { 0 };
    video->llrawproc->dark_frame_fds[0] = fd;
    int ret = llrpValidateExtDarkFrame(video, "", error);
    if (ret == 0) llrpSetDarkFrameMode(video, DF_EXT);
    else assert(error[0]);

    errno = 0;
    assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
    assert(video->llrawproc->dark_frame_fds[0] == -1);
    return ret;
}

/* Renders the only frame. A level of 0 means that nothing is subtracted. */
static void assert_subtracted(mlvObject_t * video, int level)
{
    uint16_t frame[PIXELS];
    assert(getMlvRawFrameUint16(video, 0, frame) == 0);
    applyLLRawProcObject(video, frame, sizeof(frame));
    for (int i = 0; i < PIXELS; ++i)
        assert(frame[i] == (level ? LIGHT - dark_value(level, i) + BLACK : LIGHT));
}

static int valid_dark_frame(int level) { return new_mlv(VALID, level, 1, 0, 0); }

static void test_choose_and_switch(void)
{
    enum { INTERNAL = 2200, FIRST = 2100, SECOND = 2300 };
    mlvObject_t * video = open_clip(INTERNAL, PIXELS * BPP / 8);
    assert_subtracted(video, 0);

    assert(choose_dark_frame(video, valid_dark_frame(FIRST)) == 0);
    assert_subtracted(video, FIRST);
    llrpSetDarkFrameMode(video, DF_OFF);
    assert_subtracted(video, 0);
    llrpSetDarkFrameMode(video, DF_EXT);
    assert_subtracted(video, FIRST);

    assert(choose_dark_frame(video, valid_dark_frame(SECOND)) == 0);
    assert_subtracted(video, SECOND);
    /* A bad choice keeps the active dark frame. */
    for (enum kind kind = VALID + 1; kind < KIND_COUNT; ++kind)
    {
        assert(choose_dark_frame(video, new_mlv(kind, FIRST, 1, 0, 0)) != 0);
        assert_subtracted(video, SECOND);
    }

    llrpSetDarkFrameMode(video, DF_INT);
    assert_subtracted(video, INTERNAL);
    llrpSetDarkFrameMode(video, DF_OFF);
    assert_subtracted(video, 0);
    /* The app loads the file again when it returns to the external mode. */
    assert(choose_dark_frame(video, valid_dark_frame(FIRST)) == 0);
    assert_subtracted(video, FIRST);
    freeMlvObject(video);
}

static void test_bad_first_choice(void)
{
    for (enum kind kind = VALID + 1; kind < KIND_COUNT; ++kind)
    {
        mlvObject_t * video = open_clip(0, 0);
        assert(choose_dark_frame(video, new_mlv(kind, 2100, 1, 0, 0)) != 0);
        assert_subtracted(video, 0);
        freeMlvObject(video);
    }
}

static void test_short_internal_dark_frame(void)
{
    mlvObject_t * video = open_clip(2200, 10);
    llrpSetDarkFrameMode(video, DF_INT);
    assert_subtracted(video, 0);
    freeMlvObject(video);
}

int main(void)
{
    test_choose_and_switch();
    test_bad_first_choice();
    test_short_internal_dark_frame();
    puts("dark_frame_test: OK");
    return 0;
}
