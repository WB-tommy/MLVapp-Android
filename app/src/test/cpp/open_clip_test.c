/* Host-side test for opening damaged clips. Run it with run_open_clip_test.sh.
 *
 * The parser is built with close() and fclose() renamed to the checked_*
 * versions below, so closing the same descriptor twice aborts the test. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "video_mlv.h"
#include "llrawproc/llrawproc.h"

int checked_close(int fd)
{
    int ret = close(fd);
    assert(ret == 0);
    return ret;
}

int checked_fclose(FILE * file)
{
    int ret = fclose(file);
    assert(ret == 0);
    return ret;
}

/* Every fixture file is unlinked right away, only its descriptor is used. */
static FILE * new_clip(int * fd)
{
    char path[] = "/tmp/open_clip_test.XXXXXX";
    *fd = mkstemp(path);
    assert(*fd >= 0);
    FILE * out = fdopen(dup(*fd), "wb");
    assert(out);
    unlink(path);
    return out;
}

static void put_block(FILE * out, const char * type, void * block, uint32_t header_size, uint32_t payload_size)
{
    uint32_t block_size = header_size + payload_size;
    memcpy(block, type, 4);
    memcpy((uint8_t *)block + 4, &block_size, 4);
    assert(fwrite(block, header_size, 1, out) == 1);
    for (uint32_t i = 0; i < payload_size; ++i) assert(fputc('A', out) != EOF);
}

static void put_file_header(FILE * out)
{
    mlv_file_hdr_t mlvi = { .videoClass = 1, .sourceFpsNom = 25, .sourceFpsDenom = 1 };
    put_block(out, "MLVI", &mlvi, sizeof(mlvi), 0);
}

static void put_info_rawi_frame(FILE * out, uint32_t info_size)
{
    mlv_info_hdr_t info = { 0 };
    put_block(out, "INFO", &info, sizeof(info), info_size);
    mlv_rawi_hdr_t rawi = { .xRes = 16, .yRes = 8 };
    rawi.raw_info.bits_per_pixel = 14;
    rawi.raw_info.black_level = 2048;
    rawi.raw_info.white_level = 16383;
    put_block(out, "RAWI", &rawi, sizeof(rawi), 0);
    mlv_vidf_hdr_t vidf = { 0 };
    put_block(out, "VIDF", &vidf, sizeof(vidf), 16 * 8 * 14 / 8);
}

static int good_clip(void)
{
    int fd;
    FILE * out = new_clip(&fd);
    put_file_header(out);
    put_info_rawi_frame(out, 10);
    fclose(out);
    return fd;
}

static void assert_closed(int fd)
{
    errno = 0;
    assert(fcntl(fd, F_GETFD) == -1 && errno == EBADF);
}

static mlvObject_t * new_video(void)
{
    mlvObject_t * video = initMlvObject();
    video->stop_caching = 1;
    return video;
}

static void test_info_block(uint32_t info_size, size_t expected_length)
{
    int fd;
    FILE * out = new_clip(&fd);
    put_file_header(out);
    put_info_rawi_frame(out, info_size);
    fclose(out);

    char error[256] = { 0 };
    mlvObject_t * video = new_video();
    assert(openMlvClip(video, &fd, 1, "info.MLV", MLV_OPEN_FULL, error) == MLV_ERR_NONE);
    assert(strnlen(video->INFO_STRING, sizeof(video->INFO_STRING)) == expected_length);
    /* The blocks behind INFO are still found. */
    assert(video->RAWI.xRes == 16 && video->RAWI.yRes == 8);
    assert(video->frames == 1);
    freeMlvObject(video);
    assert_closed(fd);
}

enum damage { EMPTY, SHORT_HEADER, NOT_MLV, BAD_BLOCK_SIZE, UNKNOWN_BLOCK, TRUNCATED_BLOCK, NO_FRAMES, NOT_READABLE, DAMAGE_COUNT };

static int damaged_clip(enum damage damage)
{
    if (damage == NOT_READABLE) return open("/dev/null", O_WRONLY); /* fdopen(fd, "rb") fails */

    int fd;
    FILE * out = new_clip(&fd);
    mlv_hdr_t block = { 0 };
    if (damage == SHORT_HEADER) fputs("MLVI", out);
    else if (damage == NOT_MLV) put_block(out, "JUNK", &block, sizeof(block), 100);
    else if (damage != EMPTY) put_file_header(out);

    if (damage == BAD_BLOCK_SIZE) fwrite("RAWI\1\0\0\0\0\0\0\0\0\0\0\0", 16, 1, out);
    if (damage == UNKNOWN_BLOCK) put_block(out, "JUNK", &block, sizeof(block), 100);
    if (damage == TRUNCATED_BLOCK) fwrite("RAWI\377\0\0\0\0\0\0\0\0\0\0\0", 16, 1, out);
    fclose(out);
    return fd;
}

static void test_failed_open_closes_every_fd(enum damage damage)
{
    char error[256] = { 0 };

    /* NO_FRAMES only fails when no chunk has a frame, so open it alone. */
    int alone = damaged_clip(damage);
    mlvObject_t * video = new_video();
    assert(openMlvClip(video, &alone, 1, "alone.MLV", MLV_OPEN_FULL, error) != MLV_ERR_NONE);
    freeMlvObject(video);
    assert_closed(alone);

    if (damage != NO_FRAMES)
    {
        int fds[3] = { good_clip(), damaged_clip(damage), good_clip() };
        video = new_video();
        assert(openMlvClip(video, fds, 3, "chunks.MLV", MLV_OPEN_FULL, error) != MLV_ERR_NONE);
        freeMlvObject(video);
        for (int i = 0; i < 3; ++i) assert_closed(fds[i]);
    }

    int mcraw = damaged_clip(damage);
    video = new_video();
    assert(openMcrawClip(video, mcraw, "clip.mcraw", MLV_OPEN_FULL, error) != MLV_ERR_NONE);
    freeMlvObject(video);
    assert_closed(mcraw);

    int dark = damaged_clip(damage);
    video = new_video();
    video->llrawproc->dark_frame_fds[0] = dark;
    assert(llrpValidateExtDarkFrame(video, "dark.MLV", error) != 0);
    freeMlvObject(video);
    assert_closed(dark);
}

int main(void)
{
    test_info_block(10, 10);
    test_info_block(255, 255);
    test_info_block(256, 255);
    test_info_block(1000000, 255);
    for (int damage = 0; damage < DAMAGE_COUNT; ++damage) test_failed_open_closes_every_fd(damage);
    puts("open_clip_test: OK");
    return 0;
}
