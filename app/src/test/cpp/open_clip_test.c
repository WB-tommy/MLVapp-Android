/* Host-side test for opening damaged clips. Run it with run_open_clip_test.sh.
 * Failed writes during export are covered by export_write_test.cpp.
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
#include <time.h>
#include <unistd.h>

#include "video_mlv.h"
#include "llrawproc/llrawproc.h"
#include "mcraw/mcraw.h"
#include "open_clip_test.h"

/* Damaged clips ask for huge buffers. Let malloc fail as it does on a phone. */
const char * __asan_default_options(void) { return "allocator_may_return_null=1"; }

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

/* As long as Android allows, so an unbounded error message would not fit. */
static char * long_name(const char * extension)
{
    static char name[256];
    memset(name, 'n', 255);
    strcpy(name + 255 - strlen(extension), extension);
    return name;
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

    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };
    mlvObject_t * video = new_video();
    assert(openMlvClip(video, &fd, 1, "info.MLV", MLV_OPEN_FULL, error) == MLV_ERR_NONE);
    assert(strnlen(video->INFO_STRING, sizeof(video->INFO_STRING)) == expected_length);
    /* The blocks behind INFO are still found. */
    assert(video->RAWI.xRes == 16 && video->RAWI.yRes == 8);
    assert(video->frames == 1);
    freeMlvObject(video);
    assert_closed(fd);
}

enum damage { EMPTY, SHORT_HEADER, NOT_MLV, BAD_BLOCK_SIZE, BAD_INFO_SIZE, UNKNOWN_BLOCK, TRUNCATED_BLOCK, NO_FRAMES, NOT_READABLE, DAMAGE_COUNT };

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
    if (damage == BAD_INFO_SIZE) fwrite("INFO\17\0\0\0\0\0\0\0\0\0\0\0", 16, 1, out);
    if (damage == UNKNOWN_BLOCK) put_block(out, "JUNK", &block, sizeof(block), 100);
    if (damage == TRUNCATED_BLOCK) fwrite("RAWI\377\0\0\0\0\0\0\0\0\0\0\0", 16, 1, out);
    fclose(out);
    return fd;
}

static void put_item(FILE * out, enum mr_item_type type, const void * data, uint32_t size, uint32_t claimed_size)
{
    mr_item_t item = { type, claimed_size };
    assert(fwrite(&item, sizeof(item), 1, out) == 1);
    assert(fwrite(data, 1, size, out) == size);
}

static const time_t recorded = 1700000000;

/* Zero means undamaged. */
typedef struct
{
    uint32_t camera_metadata_size, frame_metadata_size, audio_size;
    int32_t frame_count;
    int64_t first_frame_offset, audio_count;
    int bad_ident;
} mcraw_damage_t;

static int mcraw_clip(mcraw_damage_t damage)
{
    const char * camera = "{\"deviceSpecificProfile\":{\"deviceModel\":\"Pixel\"},\"whiteLevel\":1023,\"blackLevel\":64,"
                          "\"extraData\":{\"audioChannels\":2,\"audioSampleRate\":48000}}";
    static const char samples[4000];
    char frame[200];
    snprintf(frame, sizeof(frame), "{\"width\":16,\"height\":8,\"compressionType\":7,\"recvdTimestampMs\":%lld}", (long long)recorded * 1000);

    int fd;
    FILE * out = new_clip(&fd);
    mr_hdr_t header = { "MOTION ", MCRAW_CONTAINER_VERSION };
    if (damage.bad_ident) header.ident[0] = 'X';
    fwrite(&header, sizeof(header), 1, out);
    put_item(out, METADATA, camera, strlen(camera), damage.camera_metadata_size ? damage.camera_metadata_size : strlen(camera));
    mr_buffer_offset_t offsets[2];
    for (int i = 0; i < 2; ++i)
    {
        offsets[i] = (mr_buffer_offset_t){ ftell(out), i * 40000000LL };
        put_item(out, BUFFER, "data", 4, 4);
        put_item(out, METADATA, frame, strlen(frame), damage.frame_metadata_size ? damage.frame_metadata_size : strlen(frame));
    }
    /* The parser looks for the audio index behind the last frame. */
    mr_buffer_offset_t audio_offsets[2];
    int64_t audio_start = ftell(out) + sizeof(mr_item_t) + sizeof(mr_audio_index_t) + sizeof(audio_offsets);
    for (int i = 0; i < 2; ++i) audio_offsets[i] = (mr_buffer_offset_t){ audio_start + i * (int64_t)(sizeof(mr_item_t) + sizeof(samples)), 0 };
    mr_audio_index_t audio_index = { damage.audio_count ? damage.audio_count : 2, 0 };
    put_item(out, AUDIO_INDEX, &audio_index, sizeof(audio_index), sizeof(audio_index) + sizeof(audio_offsets));
    fwrite(audio_offsets, sizeof(audio_offsets), 1, out);
    for (int i = 0; i < 2; ++i) put_item(out, AUDIO_DATA, samples, sizeof(samples), damage.audio_size ? damage.audio_size : sizeof(samples));

    mr_buffer_index_t index = { MCRAW_INDEX_MAGIC_NUMBER, damage.frame_count ? damage.frame_count : 2, ftell(out) + sizeof(mr_item_t) };
    if (damage.first_frame_offset) offsets[0].offset = damage.first_frame_offset;
    put_item(out, BUFFER_INDEX_DATA, offsets, sizeof(offsets), sizeof(offsets));
    put_item(out, BUFFER_INDEX, &index, sizeof(index), sizeof(index));
    fclose(out);
    return fd;
}

mlvObject_t * open_good_mcraw(void)
{
    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };
    mlvObject_t * video = new_video();
    assert(openMcrawClip(video, mcraw_clip((mcraw_damage_t){ 0 }), "clip.mcraw", MLV_OPEN_FULL, error) == MLV_ERR_NONE);
    return video;
}

/* The decoder context is freed by the open. Only a leak checker sees that:
 * AddressSanitizer has one on Linux, on macOS use the leaks tool. */
static void test_mcraw_open(void)
{
    mlvObject_t * video = open_good_mcraw();
    assert(video->frames == 2 && video->video_index[1].block_offset > video->video_index[0].block_offset);
    assert(video->RAWI.xRes == 16 && video->RAWI.yRes == 8);
    assert(strcmp((char *)video->IDNT.cameraName, "Pixel") == 0);
    assert(getMlvTmMin(video) == localtime(&recorded)->tm_min);
    assert(video->audios == 2 && video->audio_data && video->audio_buffer_size >= 8000);
    /* The file itself has to stay open for reading frames. */
    assert(fseek(video->file[0], 0, SEEK_SET) == 0 && fgetc(video->file[0]) == 'M');
    int fd = fileno(video->file[0]);
    freeMlvObject(video);
    assert_closed(fd);
}

static void test_mcraw_rejected(mcraw_damage_t damage)
{
    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };
    for (int preview = 0; preview < 2; ++preview)
    {
        int fd = mcraw_clip(damage);
        mlvObject_t * video = new_video();
        assert(openMcrawClip(video, fd, "clip.mcraw", preview ? MLV_OPEN_PREVIEW : MLV_OPEN_FULL, error) != MLV_ERR_NONE);
        freeMlvObject(video);
        assert_closed(fd);
    }
}

/* Damaged audio must not take the video with it. */
static void test_mcraw_without_audio(mcraw_damage_t damage)
{
    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };
    mlvObject_t * video = new_video();
    assert(openMcrawClip(video, mcraw_clip(damage), "clip.mcraw", MLV_OPEN_FULL, error) == MLV_ERR_NONE);
    assert(video->frames == 2 && video->audio_data == NULL);
    freeMlvObject(video);
}

static void put_audio(FILE * out, uint32_t size, uint32_t frame_space)
{
    mlv_audf_hdr_t audf = { .frameSpace = frame_space };
    put_block(out, "AUDF", &audf, sizeof(audf), size);
}

static void put_audio_clip_start(FILE * out, int channels, int bits)
{
    mlv_file_hdr_t mlvi = { .videoClass = 1, .audioClass = 1, .sourceFpsNom = 25, .sourceFpsDenom = 1 };
    put_block(out, "MLVI", &mlvi, sizeof(mlvi), 0);
    mlv_wavi_hdr_t wavi = { .format = 1, .channels = channels, .samplingRate = 48000, .bitsPerSample = bits };
    put_block(out, "WAVI", &wavi, sizeof(wavi), 0);
}

static mlvObject_t * open_audio_clip(FILE * out, int fd)
{
    fclose(out);
    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };
    mlvObject_t * video = new_video();
    assert(openMlvClip(video, &fd, 1, "audio.MLV", MLV_OPEN_FULL, error) == MLV_ERR_NONE);
    return video;
}

mlvObject_t * open_mlv_with_audio(int channels, int bits, uint32_t audio_size, uint64_t video_timestamp, int frames)
{
    int fd;
    FILE * out = new_clip(&fd);
    put_audio_clip_start(out, channels, bits);
    put_audio(out, audio_size, 0);
    put_info_rawi_frame(out, 0);
    fseek(out, -(long)(sizeof(mlv_vidf_hdr_t) + 16 * 8 * 14 / 8), SEEK_CUR);
    for (int i = 0; i < frames; ++i)
    {
        mlv_vidf_hdr_t vidf = { .timestamp = video_timestamp + i * 40000, .frameNumber = i };
        put_block(out, "VIDF", &vidf, sizeof(vidf), 16 * 8 * 14 / 8);
    }
    return open_audio_clip(out, fd);
}

static void test_mlv_audio(void)
{
    mlvObject_t * video = open_mlv_with_audio(2, 16, 4000, 0, 1);
    assert(video->audio_data && video->audio_data[0] == 'A' && video->audio_data[3999] == 'A');
    freeMlvObject(video);

    /* 4 bits are 0 bytes per sample. */
    video = open_mlv_with_audio(2, 4, 4000, 0, 1);
    assert(video->audio_data == NULL);
    freeMlvObject(video);

    /* 64 channels need a block of 128 KiB, which does not fit into 16 bits. */
    video = open_mlv_with_audio(64, 16, 4000, 0, 1);
    assert(video->audio_data && video->audio_buffer_size == 128 * 1024 && video->audio_data[3999] == 'A');
    freeMlvObject(video);

    /* 30 ms are 5760 bytes, more than there is audio. */
    video = open_mlv_with_audio(2, 16, 4000, 30000, 1);
    assert(video->audio_data && video->audio_size > 0 && video->audio_data[0] == 0);
    freeMlvObject(video);
}

#ifdef MODEL_32BIT_SIZE_T
/* Sizes that add up to a little more than 4 GiB, see run_open_clip_test.sh. */
static void test_audio_larger_than_size_t(void)
{
    int fd;
    FILE * out = new_clip(&fd);
    put_audio_clip_start(out, 2, 16);
    put_audio(out, 4000, 4000 + 0x100);  /* 4000 - frameSpace wraps to 0xFFFFFF00 */
    put_audio(out, 0x110, 0);
    put_info_rawi_frame(out, 0);
    mlvObject_t * video = open_audio_clip(out, fd);
    assert(video->audio_data == NULL);
    freeMlvObject(video);

    test_mcraw_without_audio((mcraw_damage_t){ .audio_size = 0x55555560 }); /* three times this is 4 GiB + 32 */
}
#endif

/* No known block within the 128 MiB that are searched. The file is sparse. */
static void test_unknown_block_before_long_gap(void)
{
    int fd;
    FILE * out = new_clip(&fd);
    put_file_header(out);
    mlv_hdr_t block = { 0 };
    put_block(out, "JUNK", &block, sizeof(block), 0);
    fclose(out);
    assert(ftruncate(fd, 129 * 1024 * 1024) == 0);
    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };
    mlvObject_t * video = new_video();
    assert(openMlvClip(video, &fd, 1, "gap.MLV", MLV_OPEN_FULL, error) == MLV_ERR_CORRUPTED);
    freeMlvObject(video);
}

static void test_failed_open_closes_every_fd(enum damage damage)
{
    char error[MLV_ERROR_MESSAGE_SIZE] = { 0 };

    /* NO_FRAMES only fails when no chunk has a frame, so open it alone. */
    int alone = damaged_clip(damage);
    mlvObject_t * video = new_video();
    assert(openMlvClip(video, &alone, 1, long_name(".MLV"), MLV_OPEN_FULL, error) != MLV_ERR_NONE);
    freeMlvObject(video);
    assert_closed(alone);

    if (damage != NO_FRAMES)
    {
        int fds[3] = { good_clip(), damaged_clip(damage), good_clip() };
        video = new_video();
        assert(openMlvClip(video, fds, 3, long_name(".MLV"), MLV_OPEN_FULL, error) != MLV_ERR_NONE);
        freeMlvObject(video);
        for (int i = 0; i < 3; ++i) assert_closed(fds[i]);
    }

    int mcraw = damaged_clip(damage);
    video = new_video();
    assert(openMcrawClip(video, mcraw, long_name(".mcraw"), MLV_OPEN_FULL, error) != MLV_ERR_NONE);
    freeMlvObject(video);
    assert_closed(mcraw);

    int dark = damaged_clip(damage);
    video = new_video();
    video->llrawproc->dark_frame_fds[0] = dark;
    assert(llrpValidateExtDarkFrame(video, long_name(".MLV"), error) != 0);
    freeMlvObject(video);
    assert_closed(dark);
}

int main(void)
{
    test_info_block(0, 0);
    test_info_block(10, 10);
    test_info_block(255, 255);
    test_info_block(256, 255);
    test_info_block(1000000, 255);
    test_mcraw_open();
    /* The two frame sizes made size + size / 4 wrap to 0 and to 64. */
    test_mcraw_rejected((mcraw_damage_t){ .camera_metadata_size = 0xFFFFFFFF });
    test_mcraw_rejected((mcraw_damage_t){ .frame_metadata_size = 0xCCCCCCCD });
    test_mcraw_rejected((mcraw_damage_t){ .frame_metadata_size = 0xCCCCCD00 });
    test_mcraw_rejected((mcraw_damage_t){ .frame_count = -1 });
    test_mcraw_rejected((mcraw_damage_t){ .frame_count = 1000000 });
    test_mcraw_rejected((mcraw_damage_t){ .first_frame_offset = 1LL << 40 });
    test_mcraw_rejected((mcraw_damage_t){ .bad_ident = 1 });
    test_mcraw_without_audio((mcraw_damage_t){ .audio_count = 1LL << 40 });
    test_mcraw_without_audio((mcraw_damage_t){ .audio_count = -1 });
    test_mcraw_without_audio((mcraw_damage_t){ .audio_count = 1000000 });
    test_mlv_audio();
#ifdef MODEL_32BIT_SIZE_T
    test_audio_larger_than_size_t();
#endif
    test_unknown_block_before_long_gap();
    for (int damage = 0; damage < DAMAGE_COUNT; ++damage) test_failed_open_closes_every_fd(damage);
    test_export_reports_failed_writes();
    puts("open_clip_test: OK");
    return 0;
}
