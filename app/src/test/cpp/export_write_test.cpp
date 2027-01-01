/* Runs whole export jobs and checks that a failed write is reported. A file
 * size limit stands in for a full disk. Built by run_open_clip_test.sh. */
#undef NDEBUG
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "export/export_handler.h"
#include "ffmpeg/ffmpeg_handler.h"
#include "open_clip_test.h"

bool is_export_cancelled() { return false; }

/* The FFmpeg side is not built for the host. */
int export_image_sequence(mlvObject_t *, const export_options_t &,
                          const export_fd_provider_t &, AVCodecID,
                          AVPixelFormat, const char *, void (*)(int)) {
  abort();
}
int export_video_container(mlvObject_t *, const export_options_t &,
                           const export_fd_provider_t &, void (*)(int)) {
  abort();
}
int export_video_container_batch(BatchExportContext &, mlvObject_t *,
                                 const export_options_t &,
                                 const export_fd_provider_t &, void (*)(int)) {
  abort();
}

namespace {
std::string directory;
int frame_flags = O_RDWR;
int last_fd = -1;

int open_frame(void *, uint32_t, const char *) {
  const std::string path = directory + "/frame.dng";
  close(open(path.c_str(), O_CREAT | O_WRONLY, 0600));
  last_fd = open(path.c_str(), frame_flags);
  return last_fd;
}

long size_of(const char *name) {
  struct stat info {};
  const std::string path = directory + "/" + name;
  return stat(path.c_str(), &info) == 0 ? static_cast<long>(info.st_size) : -1;
}

/* limit is the largest file the export can write, 0 for no limit. */
int run_export(mlvObject_t *video, int codec, rlim_t limit, int cut_in = 1) {
  export_options_t options;
  options.codec = codec;
  options.include_audio = codec == EXPORT_CODEC_AUDIO_ONLY;
  options.source_base_name = "clip";
  options.audio_temp_dir = directory;
  options.raw_correction.enabled = false;
  options.cut_in = cut_in;
  export_fd_provider_t provider;
  provider.acquire_frame_fd = open_frame;

  rlimit old_limit{};
  assert(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
  rlimit new_limit = old_limit;
  if (limit)
    new_limit.rlim_cur = limit;
  assert(setrlimit(RLIMIT_FSIZE, &new_limit) == 0);
  const int result = startExportJob(video, options, provider, nullptr);
  assert(setrlimit(RLIMIT_FSIZE, &old_limit) == 0);
  return result;
}

void test_audio() {
  const long header = 1690; /* wave_header_t */
  mlvObject_t *video = open_mlv_with_audio(2, 16, 40000, 0, 10);
  assert(run_export(video, EXPORT_CODEC_AUDIO_ONLY, 0) == EXPORT_SUCCESS);
  const long complete = size_of("clip.wav");
  assert(complete == header + static_cast<long>(video->audio_size));

  /* Cut short in the header, in the middle and in the last bytes. */
  for (long limit : {100L, 20000L, complete - 1}) {
    assert(run_export(video, EXPORT_CODEC_AUDIO_ONLY, limit) ==
           EXPORT_ERROR_IO);
    assert(size_of("clip.wav") == -1);
  }

  assert(run_export(video, EXPORT_CODEC_AUDIO_ONLY, 5000, 2) ==
         EXPORT_ERROR_IO);

  /* 10 frames, but audio only for the first 5: frame 4 has some, 9 has none. */
  assert(run_export(video, EXPORT_CODEC_AUDIO_ONLY, 0, 4) == EXPORT_SUCCESS);
  assert(size_of("clip.wav") ==
         header + static_cast<long>(video->audio_size) - 3 * 7680);
  assert(run_export(video, EXPORT_CODEC_AUDIO_ONLY, 0, 9) == EXPORT_SUCCESS);
  assert(size_of("clip.wav") == header);
  freeMlvObject(video);
}

void test_dng() {
  mlvObject_t *video = open_mlv_with_audio(2, 16, 4000, 0, 1);
  assert(run_export(video, EXPORT_CODEC_CINEMA_DNG, 0) == EXPORT_SUCCESS);
  assert(run_export(video, EXPORT_CODEC_CINEMA_DNG, 1000) == EXPORT_ERROR_IO);

  /* fdopen() refuses to write to a read-only descriptor. */
  frame_flags = O_RDONLY;
  assert(run_export(video, EXPORT_CODEC_CINEMA_DNG, 0) == EXPORT_ERROR_IO);
  assert(fcntl(last_fd, F_GETFD) == -1 && errno == EBADF);
  frame_flags = O_RDWR;
  freeMlvObject(video);

  video = open_good_mcraw();
  assert(run_export(video, EXPORT_CODEC_CINEMA_DNG, 0) ==
         EXPORT_ERROR_FRAME_PROCESSING_FAILED);
  freeMlvObject(video);
}
} // namespace

void test_export_reports_failed_writes() {
  char path[] = "/tmp/export_write_test.XXXXXX";
  assert(mkdtemp(path));
  directory = path;
  signal(SIGXFSZ, SIG_IGN); /* write() then fails with EFBIG */
  test_audio();
  test_dng();
  unlink((directory + "/clip.wav").c_str());
  unlink((directory + "/frame.dng").c_str());
  rmdir(path);
}
