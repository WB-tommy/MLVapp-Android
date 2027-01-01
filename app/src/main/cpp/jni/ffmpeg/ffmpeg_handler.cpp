//
// Created by Sungmin Choi on 2025. 11. 12..
//
// FFmpeg-related encoding/decoding functions extracted from export_handler.
// This file contains video/audio encoding logic using FFmpeg libraries.
//
// Refactored to delegate logic to ffmpeg_presets and ffmpeg_audio.
//

#include "ffmpeg_handler.h"
#include "ffmpeg_color_tags.h"
#include "../export/export_handler.h"
#include "../utils.h"

#include <algorithm>
#include <android/log.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern "C" {
#include "../../src/mlv/macros.h"
#include "../../src/mlv/mlv_object.h"
}

static const char *LOG_TAG = "FFmpegHandler";

static int write_fully(int fd, const uint8_t *buf, int size) {
  int done = 0;
  while (done < size) {
    const ssize_t written =
        write(fd, buf + done, static_cast<size_t>(size - done));
    if (written < 0 && errno == EINTR)
      continue;
    if (written <= 0) {
      const int err = written < 0 ? errno : EIO;
      LOGE(LOG_TAG, "write failed: fd=%d, wrote %d of %d, errno=%d (%s)", fd,
           done, size, err, strerror(err));
      return AVERROR(err);
    }
    done += static_cast<int>(written);
  }
  return 0;
}

static int fd_write_packet(void *opaque, const uint8_t *buf, int buf_size) {
  auto *io = reinterpret_cast<FdIoContext *>(opaque);
  if (!io)
    return AVERROR(EINVAL);
  const int err = write_fully(io->fd, buf, buf_size);
  return err < 0 ? err : buf_size;
}

static int64_t fd_seek_packet(void *opaque, int64_t offset, int whence) {
  auto *io = reinterpret_cast<FdIoContext *>(opaque);
  if (!io)
    return AVERROR(EINVAL);
  if (whence == AVSEEK_SIZE) {
    struct stat st{};
    if (fstat(io->fd, &st) == 0) {
      return st.st_size;
    }
    return AVERROR(errno);
  }
  return lseek(io->fd, offset, whence);
}

std::unique_ptr<FdIoContext> make_fd_io(int fd) {
  const int bufferSize = 32 * 1024;
  auto io = std::make_unique<FdIoContext>();
  io->fd = fd;
  io->buffer = static_cast<uint8_t *>(av_malloc(bufferSize));
  if (!io->buffer) {
    return nullptr;
  }
  io->ctx = avio_alloc_context(io->buffer, bufferSize, 1, io.get(), nullptr,
                               fd_write_packet, fd_seek_packet);
  if (!io->ctx) {
    av_free(io->buffer);
    return nullptr;
  }
  io->ctx->seekable = AVIO_SEEKABLE_NORMAL;
  if (io->ctx->seekable && fd_seek_packet(io.get(), 0, SEEK_CUR) < 0) {
    io->ctx->seekable = 0;
  }
  return io;
}

int free_fd_io(std::unique_ptr<FdIoContext> &io) {
  if (!io)
    return 0;
  int ret = 0;
  if (io->ctx) {
    avio_flush(io->ctx);
    ret = io->ctx->error;
    avio_context_free(&io->ctx);
  }
  if (io->buffer) {
    av_free(io->buffer);
  }
  if (io->fd >= 0 && close(io->fd) != 0) {
    const int err = errno;
    LOGE(LOG_TAG, "close failed: fd=%d, errno=%d (%s)", io->fd, err,
         strerror(err));
    if (ret >= 0)
      ret = AVERROR(err);
  }
  io.reset();
  return ret;
}

// FFmpeg puts the codec config of Android's VP9 encoder in front of the first
// frame, which makes the stream undecodable. The config is a list of id, length,
// value entries. A frame always starts with the bits 10.
static bool drop_vp9_codec_config(AVPacket *pkt) {
  while (pkt->size > 2 && (pkt->data[0] >> 6) != 2) {
    const int entry_size = 2 + pkt->data[1];
    if (entry_size >= pkt->size)
      return false;
    pkt->data += entry_size;
    pkt->size -= entry_size;
  }
  return pkt->size > 0 && (pkt->data[0] >> 6) == 2;
}

static int write_video_packet(AVFormatContext *fmt_ctx,
                              const AVCodecContext *codec_ctx,
                              const AVStream *video_stream, AVPacket *pkt) {
  if (codec_ctx->codec_id == AV_CODEC_ID_VP9 && !drop_vp9_codec_config(pkt)) {
    LOGE(LOG_TAG, "%s returned a packet that is not a VP9 frame",
         codec_ctx->codec->name);
    av_packet_unref(pkt);
    return EXPORT_ERROR_FRAME_PROCESSING_FAILED;
  }
  // time_base is one frame. Without a duration the last frame has no length and
  // players leave it out.
  if (pkt->duration == 0)
    pkt->duration = 1;
  pkt->stream_index = video_stream->index;
  av_packet_rescale_ts(pkt, codec_ctx->time_base, video_stream->time_base);
  pkt->pos = -1;
  const int ret = av_interleaved_write_frame(fmt_ctx, pkt);
  av_packet_unref(pkt);
  return ret < 0 ? EXPORT_ERROR_IO : EXPORT_SUCCESS;
}

// Drains the encoder and writes the trailer. MOV/MP4 keep their index in the
// trailer, so the file is unplayable if any of this fails.
static int finish_container(AVFormatContext *fmt_ctx, AVCodecContext *codec_ctx,
                            AVStream *video_stream, AVPacket *pkt) {
  if (avcodec_send_frame(codec_ctx, nullptr) < 0)
    return EXPORT_ERROR_FRAME_PROCESSING_FAILED;
  while (true) {
    const int enc_ret = avcodec_receive_packet(codec_ctx, pkt);
    if (enc_ret == AVERROR(EAGAIN) || enc_ret == AVERROR_EOF)
      break;
    if (enc_ret < 0)
      return EXPORT_ERROR_FRAME_PROCESSING_FAILED;
    const int write_ret =
        write_video_packet(fmt_ctx, codec_ctx, video_stream, pkt);
    if (write_ret != EXPORT_SUCCESS)
      return write_ret;
  }
  return av_write_trailer(fmt_ctx) < 0 ? EXPORT_ERROR_IO : EXPORT_SUCCESS;
}

int export_image_sequence(mlvObject_t *video, const export_options_t &options,
                          const export_fd_provider_t &provider,
                          AVCodecID codec_id, AVPixelFormat dst_format,
                          const char *extension,
                          void (*progress_callback)(int progress)) {
  if (!provider.acquire_frame_fd) {
    return -1;
  }

  const int src_w = getMlvWidth(video);
  const int src_h = getMlvHeight(video);
  int dst_w = 0;
  int dst_h = 0;
  compute_dimensions(options, src_w, src_h, dst_w, dst_h);

  const int scale_flags = select_scale_flags(options.resize_algorithm);
  SwsContext *sws_ctx =
      sws_getContext(src_w, src_h, AV_PIX_FMT_RGB48LE, dst_w, dst_h, dst_format,
                     scale_flags, nullptr, nullptr, nullptr);
  if (!sws_ctx) {
    LOGE(LOG_TAG, "sws context is null.");
    return -1;
  }
  // Set correct RGB→YUV matrix based on processing gamut
  auto img_tags = resolve_color_tags(options.color_grading.gamut,
                                     options.color_grading.tonemap,
                                     options.color_grading.transfer_function);
  apply_sws_color_matrix(sws_ctx, img_tags);

  // Find encoder once for all frames
  const AVCodec *codec = avcodec_find_encoder(codec_id);
  if (!codec) {
    LOGE(LOG_TAG, "Failed to find encoder for codec_id=%d", codec_id);
    sws_freeContext(sws_ctx);
    return -1;
  }

  AVCodecContext *codec_ctx = avcodec_alloc_context3(codec);
  if (!codec_ctx) {
    sws_freeContext(sws_ctx);
    return -1;
  }

  codec_ctx->codec_id = codec_id;
  codec_ctx->pix_fmt = dst_format;
  codec_ctx->width = dst_w;
  codec_ctx->height = dst_h;
  codec_ctx->time_base = AVRational{1, 25};
  codec_ctx->framerate = AVRational{25, 1};

  if (avcodec_open2(codec_ctx, codec, nullptr) < 0) {
    LOGE(LOG_TAG, "Failed to open encoder for codec_id=%d", codec_id);
    avcodec_free_context(&codec_ctx);
    sws_freeContext(sws_ctx);
    return -1;
  }

  AVFrame *frame = av_frame_alloc();
  if (!frame) {
    avcodec_free_context(&codec_ctx);
    sws_freeContext(sws_ctx);
    return -1;
  }
  frame->format = dst_format;
  frame->width = dst_w;
  frame->height = dst_h;
  if (av_frame_get_buffer(frame, 0) < 0) {
    LOGE(LOG_TAG, "failed to get a image buffer.");
    av_frame_free(&frame);
    avcodec_free_context(&codec_ctx);
    sws_freeContext(sws_ctx);
    return -1;
  }

  std::vector<uint16_t> src_buffer(static_cast<size_t>(src_w) * src_h * 3);
  const int total_frames = getMlvFrames(video);

  // Resolve cut range
  uint32_t startFrame = 0, endFrame = static_cast<uint32_t>(total_frames);
  resolve_cut_range(options, static_cast<uint32_t>(total_frames), startFrame, endFrame);
  const uint32_t framesToExport = endFrame - startFrame;

  int ret = 0;

  // Allocate packet once for the whole sequence
  AVPacket *pkt = av_packet_alloc();
  if (!pkt) {
    LOGE(LOG_TAG, "Failed to allocate packet");
    av_frame_free(&frame);
    avcodec_free_context(&codec_ctx);
    sws_freeContext(sws_ctx);
    return -1;
  }

  for (uint32_t i = startFrame; i < endFrame; ++i) {
    if (is_export_cancelled()) {
      ret = EXPORT_CANCELLED;
      break;
    }

    const uint32_t frame_number = getMlvFrameNumber(video, i);
    char relative_name[256];
    snprintf(relative_name, sizeof(relative_name), "%s_%06u%s",
             options.source_base_name.c_str(), frame_number, extension);

    const int fd = provider.acquire_frame_fd(
        provider.ctx, static_cast<uint32_t>(i), relative_name);

    if (fd < 0) {
      LOGE(LOG_TAG, "Failed to acquire frame fd for %s", relative_name);
      ret = -1;
      break;
    }

    // Process frame
    getMlvProcessedFrame16(video, i, src_buffer.data(), getMlvCpuCores(video));
    uint8_t *src_data[4] = {reinterpret_cast<uint8_t *>(src_buffer.data()),
                            nullptr, nullptr, nullptr};
    int src_linesize[4] = {src_w * 3 * static_cast<int>(sizeof(uint16_t)), 0, 0,
                           0};

    av_frame_make_writable(frame);
    sws_scale(sws_ctx, src_data, src_linesize, 0, src_h, frame->data,
              frame->linesize);
    frame->pts = i - startFrame;

    // Encode frame
    int enc_ret = avcodec_send_frame(codec_ctx, frame);
    if (enc_ret < 0) {
      LOGE(LOG_TAG, "Failed to send frame %d to encoder", i);
      close(fd);
      ret = -1;
      break;
    }

    while (true) {
      enc_ret = avcodec_receive_packet(codec_ctx, pkt);
      if (enc_ret == AVERROR(EAGAIN) || enc_ret == AVERROR_EOF) {
        break;
      }
      if (enc_ret < 0) {
        LOGE(LOG_TAG, "Failed to receive packet for frame %d", i);
        ret = -1;
        break;
      }

      // Write packet data directly to file descriptor (bypass muxer!)
      if (write_fully(fd, pkt->data, pkt->size) < 0) {
        LOGE(LOG_TAG, "Failed to write image data for frame %d", i);
        ret = EXPORT_ERROR_IO;
      }
      av_packet_unref(pkt);
      break; // For image codecs, there's only one packet per frame
    }

    if (close(fd) != 0 && ret == 0) {
      LOGE(LOG_TAG, "Failed to close image file for frame %d, errno=%d (%s)", i,
           errno, strerror(errno));
      ret = EXPORT_ERROR_IO;
    }

    if (ret != 0) {
      break;
    }

    if (progress_callback) {
      progress_callback(static_cast<int>((i - startFrame + 1) * 100.0f / framesToExport));
    }
  }

  av_packet_free(&pkt);
  av_frame_free(&frame);
  avcodec_free_context(&codec_ctx);
  sws_freeContext(sws_ctx);
  return ret;
}

int export_video_container(mlvObject_t *video, const export_options_t &options,
                           const export_fd_provider_t &provider,
                           void (*progress_callback)(int progress)) {
  if (!provider.acquire_container_fd) {
    LOGE(LOG_TAG, "Export error: No file descriptor provider available");
    return EXPORT_ERROR_INVALID_PARAMETERS;
  }

  VideoPreset preset = select_video_preset(options);
  if (preset.codec_id == AV_CODEC_ID_NONE) {
    LOGE(LOG_TAG, "Export error: Invalid codec selected");
    return EXPORT_ERROR_INVALID_PARAMETERS;
  }

  const int src_w = getMlvWidth(video);
  const int src_h = getMlvHeight(video);
  int dst_w = 0;
  int dst_h = 0;
  compute_dimensions(options, src_w, src_h, dst_w, dst_h);
  if (preset.requires_even_dimensions) {
    if (dst_w & 1)
      ++dst_w;
    if (dst_h & 1)
      ++dst_h;
  }

  AVRational fps = select_fps(options, getMlvFramerate(video));

  const std::string output_name = options.source_base_name + preset.extension;
  int container_fd =
      provider.acquire_container_fd(provider.ctx, output_name.c_str());
  if (container_fd < 0) {
    LOGE(LOG_TAG, "Export error: Failed to acquire output file descriptor");
    return EXPORT_ERROR_IO;
  }

  auto io = make_fd_io(container_fd);
  if (!io) {
    close(container_fd);
    LOGE(LOG_TAG, "Export error: Failed to create I/O context");
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  AVFormatContext *fmt_ctx = nullptr;
  if (avformat_alloc_output_context2(
          &fmt_ctx, nullptr, preset.container_format.c_str(), nullptr) < 0 ||
      !fmt_ctx) {
    free_fd_io(io);
    LOGE(LOG_TAG, "Export error: Failed to allocate format context");
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }
  fmt_ctx->pb = io->ctx;
  fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;

  AVStream *video_stream = avformat_new_stream(fmt_ctx, nullptr);
  if (!video_stream) {
    avformat_free_context(fmt_ctx);
    free_fd_io(io);
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  AVCodecContext *codec_ctx = try_open_encoder_with_fallback(
      preset, dst_w, dst_h, fps, getMlvCpuCores(video), fmt_ctx, video_stream,
      options.color_grading.gamut, options.color_grading.tonemap,
      options.color_grading.transfer_function);

  if (!codec_ctx) {
    avformat_free_context(fmt_ctx);
    free_fd_io(io);
    LOGE(LOG_TAG, "Export error: All encoder candidates failed");
    return EXPORT_ERROR_CODEC_UNAVAILABLE;
  }

  const bool uses_hw_frames = codec_context_uses_hw_frames(codec_ctx);
  AVPixelFormat upload_pix_fmt = codec_context_upload_format(codec_ctx);
  if (preset.codec_id == AV_CODEC_ID_HEVC) {
    video_stream->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
  }

  AudioCopyContext audio_ctx{};
  AudioTranscodeContext audio_transcode_ctx{};
  const bool use_opus = (options.codec == EXPORT_CODEC_VP9);
  const bool use_aac = (options.codec == EXPORT_CODEC_H264 ||
                        options.codec == EXPORT_CODEC_H265);
  const bool transcode_audio = use_opus || use_aac;

  if (options.include_audio && !options.audio_path.empty()) {
    if (transcode_audio) {
      if (init_audio_transcode(options.audio_path, fmt_ctx, audio_transcode_ctx,
                               use_opus, use_aac) != 0) {
        LOGW(LOG_TAG, "Audio transcode init failed, continuing without audio");
        cleanup_audio_transcode(audio_transcode_ctx);
      }
    } else {
      if (init_audio_copy(options.audio_path, fmt_ctx, audio_ctx) != 0) {
        LOGW(LOG_TAG, "Audio init failed, continuing without audio");
        cleanup_audio_copy(audio_ctx);
      }
    }
  }

  int ret = avformat_write_header(fmt_ctx, nullptr);
  if (ret < 0) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(ret, errbuf, sizeof(errbuf));
    LOGE(LOG_TAG, "Failed to write header: %s", errbuf);
    cleanup_audio_copy(audio_ctx);
    cleanup_audio_transcode(audio_transcode_ctx);
    avcodec_free_context(&codec_ctx);
    avformat_free_context(fmt_ctx);
    return free_fd_io(io) < 0 ? EXPORT_ERROR_IO : ret;
  }

  if (audio_transcode_ctx.input_ctx) {
    ret = transcode_audio_packets(audio_transcode_ctx, fmt_ctx);
  } else if (audio_ctx.input_ctx) {
    ret = copy_audio_packets(audio_ctx, fmt_ctx);
  }

  // --- Main Video Export Loop ---
  const int total_frames = getMlvFrames(video);

  // Resolve cut range
  uint32_t startFrame = 0, endFrame = static_cast<uint32_t>(total_frames);
  resolve_cut_range(options, static_cast<uint32_t>(total_frames), startFrame, endFrame);
  const uint32_t framesToExport = endFrame - startFrame;

  const int scale_flags = select_scale_flags(options.resize_algorithm);
  SwsContext *sws_ctx =
      sws_getContext(src_w, src_h, AV_PIX_FMT_RGB48LE, dst_w, dst_h,
                     upload_pix_fmt, scale_flags, nullptr, nullptr, nullptr);

  // Set correct RGB→YUV matrix based on processing gamut
  if (sws_ctx) {
    auto vid_tags = resolve_color_tags(options.color_grading.gamut,
                                       options.color_grading.tonemap,
                                       options.color_grading.transfer_function);
    apply_sws_color_matrix(sws_ctx, vid_tags);
  }

  if (!sws_ctx) {
    ret = EXPORT_ERROR_GENERIC;
  }

  AVFrame *frame = nullptr;
  AVFrame *hardware_frame = nullptr;
  if (sws_ctx) {
    frame = av_frame_alloc();
    if (frame) {
      frame->format = upload_pix_fmt;
      frame->width = dst_w;
      frame->height = dst_h;
      if (av_frame_get_buffer(frame, 0) < 0) {
        av_frame_free(&frame);
      }
    }
    if (uses_hw_frames) {
      hardware_frame = av_frame_alloc();
    }
  }

  // Allocate packet once
  AVPacket *pkt = av_packet_alloc();
  if (!pkt) {
    ret = EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  if (!frame || !pkt || (uses_hw_frames && !hardware_frame)) {
    if (sws_ctx)
      sws_freeContext(sws_ctx);
    if (frame)
      av_frame_free(&frame);
    if (hardware_frame)
      av_frame_free(&hardware_frame);
    if (pkt)
      av_packet_free(&pkt);
    cleanup_audio_transcode(audio_transcode_ctx);
    cleanup_audio_copy(audio_ctx);
    avcodec_free_context(&codec_ctx);
    avformat_free_context(fmt_ctx);
    free_fd_io(io);
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  std::vector<uint16_t> src_buffer(static_cast<size_t>(src_w) * src_h * 3);
  uint32_t frame_idx = startFrame;
  int64_t pts = 0;

  for (; frame_idx < endFrame; ++frame_idx) {
    if (is_export_cancelled()) {
      ret = EXPORT_CANCELLED;
      break;
    }

    getMlvProcessedFrame16(video, frame_idx, src_buffer.data(),
                           getMlvCpuCores(video));
    const uint8_t *src_data[4] = {
        reinterpret_cast<const uint8_t *>(src_buffer.data()), nullptr, nullptr,
        nullptr};
    int src_linesize[4] = {src_w * 3 * static_cast<int>(sizeof(uint16_t)), 0, 0,
                           0};

    if (av_frame_make_writable(frame) < 0) {
      ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
      break;
    }

    sws_scale(sws_ctx, src_data, src_linesize, 0, src_h, frame->data,
              frame->linesize);
    frame->pts = pts++;

    AVFrame *encoder_frame = nullptr;
    int enc_ret =
        prepare_encoder_input_frame(codec_ctx, frame, hardware_frame,
                                    &encoder_frame);
    if (enc_ret < 0) {
      ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
      break;
    }

    enc_ret = avcodec_send_frame(codec_ctx, encoder_frame);
    if (enc_ret < 0) {
      ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
      break;
    }

    while (true) {
      enc_ret = avcodec_receive_packet(codec_ctx, pkt);
      if (enc_ret == AVERROR(EAGAIN)) {
        break;
      }
      // Includes AVERROR_EOF: ending before the flush means frames are lost.
      if (enc_ret < 0) {
        char errbuf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(enc_ret, errbuf, sizeof(errbuf));
        LOGE(LOG_TAG,
             "avcodec_receive_packet failed for frame %d with error %d: %s",
             frame_idx, enc_ret, errbuf);
        ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
        av_packet_unref(pkt);
        break;
      }

      ret = write_video_packet(fmt_ctx, codec_ctx, video_stream, pkt);
      if (ret != EXPORT_SUCCESS)
        break;
    }
    if (ret != EXPORT_SUCCESS)
      break;

    if (progress_callback)
      progress_callback(
          static_cast<int>((frame_idx - startFrame + 1) * 100.0f / framesToExport));
  }

  // Flush
  if (ret == EXPORT_SUCCESS) {
    ret = finish_container(fmt_ctx, codec_ctx, video_stream, pkt);
  }

  av_packet_free(&pkt); // Free the shared packet
  av_frame_free(&hardware_frame);
  av_frame_free(&frame);
  sws_freeContext(sws_ctx);
  cleanup_audio_transcode(audio_transcode_ctx);
  cleanup_audio_copy(audio_ctx);
  avcodec_free_context(&codec_ctx);
  avformat_free_context(fmt_ctx);
  if (free_fd_io(io) < 0 && ret != EXPORT_CANCELLED)
    ret = EXPORT_ERROR_IO;

  return ret;
}

// Batch video container export - uses shared encoder context
int export_video_container_batch(BatchExportContext &batch_ctx,
                                 mlvObject_t *video,
                                 const export_options_t &options,
                                 const export_fd_provider_t &provider,
                                 void (*progress_callback)(int progress)) {

  if (!provider.acquire_container_fd) {
    LOGE(LOG_TAG, "Export error: No file descriptor provider available");
    return EXPORT_ERROR_INVALID_PARAMETERS;
  }

  // Use preset from batch context (computed once for all clips)
  const VideoPreset &preset = batch_ctx.preset;
  if (preset.codec_id == AV_CODEC_ID_NONE) {
    LOGE(LOG_TAG, "Export error: Invalid codec in batch context");
    return EXPORT_ERROR_INVALID_PARAMETERS;
  }

  const int src_w = getMlvWidth(video);
  const int src_h = getMlvHeight(video);
  int dst_w = 0;
  int dst_h = 0;
  compute_dimensions(options, src_w, src_h, dst_w, dst_h);
  if (preset.requires_even_dimensions) {
    if (dst_w & 1)
      ++dst_w;
    if (dst_h & 1)
      ++dst_h;
  }

  AVRational fps = select_fps(options, getMlvFramerate(video));

  const std::string output_name = options.source_base_name + preset.extension;
  int container_fd =
      provider.acquire_container_fd(provider.ctx, output_name.c_str());
  if (container_fd < 0) {
    LOGE(LOG_TAG, "Export error: Failed to acquire output file descriptor");
    return EXPORT_ERROR_IO;
  }

  auto io = make_fd_io(container_fd);
  if (!io) {
    close(container_fd);
    LOGE(LOG_TAG, "Export error: Failed to create I/O context");
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  AVFormatContext *fmt_ctx = nullptr;
  if (avformat_alloc_output_context2(
          &fmt_ctx, nullptr, preset.container_format.c_str(), nullptr) < 0 ||
      !fmt_ctx) {
    free_fd_io(io);
    LOGE(LOG_TAG, "Export error: Failed to allocate format context");
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }
  fmt_ctx->pb = io->ctx;
  fmt_ctx->flags |= AVFMT_FLAG_CUSTOM_IO;

  AVStream *video_stream = avformat_new_stream(fmt_ctx, nullptr);
  if (!video_stream) {
    avformat_free_context(fmt_ctx);
    free_fd_io(io);
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  // Use batch context to get codec (with caching)
  AVCodecContext *codec_ctx =
      get_batch_codec_context(batch_ctx, dst_w, dst_h, fps,
                              getMlvCpuCores(video), fmt_ctx, video_stream,
                              options.color_grading.gamut,
                              options.color_grading.tonemap,
                              options.color_grading.transfer_function);

  if (!codec_ctx) {
    avformat_free_context(fmt_ctx);
    free_fd_io(io);
    LOGE(LOG_TAG, "Export error: All encoder candidates failed");
    return EXPORT_ERROR_CODEC_UNAVAILABLE;
  }

  const bool uses_hw_frames = codec_context_uses_hw_frames(codec_ctx);
  AVPixelFormat upload_pix_fmt = codec_context_upload_format(codec_ctx);
  if (preset.codec_id == AV_CODEC_ID_HEVC) {
    video_stream->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
  }

  // Audio handling (same as non-batch version)
  AudioCopyContext audio_ctx{};
  AudioTranscodeContext audio_transcode_ctx{};
  const bool use_opus = (options.codec == EXPORT_CODEC_VP9);
  const bool use_aac = (options.codec == EXPORT_CODEC_H264 ||
                        options.codec == EXPORT_CODEC_H265);
  const bool transcode_audio = use_opus || use_aac;

  if (options.include_audio && !options.audio_path.empty()) {
    if (transcode_audio) {
      if (init_audio_transcode(options.audio_path, fmt_ctx, audio_transcode_ctx,
                               use_opus, use_aac) != 0) {
        LOGW(LOG_TAG, "Audio transcode init failed, continuing without audio");
        cleanup_audio_transcode(audio_transcode_ctx);
      }
    } else {
      if (init_audio_copy(options.audio_path, fmt_ctx, audio_ctx) != 0) {
        LOGW(LOG_TAG, "Audio init failed, continuing without audio");
        cleanup_audio_copy(audio_ctx);
      }
    }
  }

  int ret = avformat_write_header(fmt_ctx, nullptr);
  if (ret < 0) {
    char errbuf[AV_ERROR_MAX_STRING_SIZE];
    av_strerror(ret, errbuf, sizeof(errbuf));
    LOGE(LOG_TAG, "Failed to write header: %s", errbuf);
    cleanup_audio_copy(audio_ctx);
    cleanup_audio_transcode(audio_transcode_ctx);
    avcodec_free_context(&codec_ctx);
    avformat_free_context(fmt_ctx);
    return free_fd_io(io) < 0 ? EXPORT_ERROR_IO : ret;
  }

  if (audio_transcode_ctx.input_ctx) {
    ret = transcode_audio_packets(audio_transcode_ctx, fmt_ctx);
  } else if (audio_ctx.input_ctx) {
    ret = copy_audio_packets(audio_ctx, fmt_ctx);
  }

  // --- Main Video Export Loop ---
  const int total_frames = getMlvFrames(video);

  // Resolve cut range
  uint32_t startFrame = 0, endFrame = static_cast<uint32_t>(total_frames);
  resolve_cut_range(options, static_cast<uint32_t>(total_frames), startFrame, endFrame);
  const uint32_t framesToExport = endFrame - startFrame;

  const int scale_flags = select_scale_flags(options.resize_algorithm);
  SwsContext *sws_ctx =
      sws_getContext(src_w, src_h, AV_PIX_FMT_RGB48LE, dst_w, dst_h,
                     upload_pix_fmt, scale_flags, nullptr, nullptr, nullptr);

  // Set correct RGB→YUV matrix based on processing gamut
  if (sws_ctx) {
    auto batch_tags = resolve_color_tags(options.color_grading.gamut,
                                         options.color_grading.tonemap,
                                         options.color_grading.transfer_function);
    apply_sws_color_matrix(sws_ctx, batch_tags);
  }

  if (!sws_ctx) {
    ret = EXPORT_ERROR_GENERIC;
  }

  AVFrame *frame = nullptr;
  AVFrame *hardware_frame = nullptr;
  if (sws_ctx) {
    frame = av_frame_alloc();
    if (frame) {
      frame->format = upload_pix_fmt;
      frame->width = dst_w;
      frame->height = dst_h;
      if (av_frame_get_buffer(frame, 0) < 0) {
        av_frame_free(&frame);
      }
    }
    if (uses_hw_frames) {
      hardware_frame = av_frame_alloc();
    }
  }

  AVPacket *pkt = av_packet_alloc();
  if (!pkt) {
    ret = EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  if (!frame || !pkt || (uses_hw_frames && !hardware_frame)) {
    if (sws_ctx)
      sws_freeContext(sws_ctx);
    if (frame)
      av_frame_free(&frame);
    if (hardware_frame)
      av_frame_free(&hardware_frame);
    if (pkt)
      av_packet_free(&pkt);
    cleanup_audio_transcode(audio_transcode_ctx);
    cleanup_audio_copy(audio_ctx);
    avcodec_free_context(&codec_ctx);
    avformat_free_context(fmt_ctx);
    free_fd_io(io);
    return EXPORT_ERROR_INSUFFICIENT_MEMORY;
  }

  std::vector<uint16_t> src_buffer(static_cast<size_t>(src_w) * src_h * 3);
  uint32_t frame_idx = startFrame;
  int64_t pts = 0;

  for (; frame_idx < endFrame; ++frame_idx) {
    if (is_export_cancelled()) {
      ret = EXPORT_CANCELLED;
      break;
    }

    getMlvProcessedFrame16(video, frame_idx, src_buffer.data(),
                           getMlvCpuCores(video));
    const uint8_t *src_data[4] = {
        reinterpret_cast<const uint8_t *>(src_buffer.data()), nullptr, nullptr,
        nullptr};
    int src_linesize[4] = {src_w * 3 * static_cast<int>(sizeof(uint16_t)), 0, 0,
                           0};

    if (av_frame_make_writable(frame) < 0) {
      ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
      break;
    }

    sws_scale(sws_ctx, src_data, src_linesize, 0, src_h, frame->data,
              frame->linesize);
    frame->pts = pts++;

    AVFrame *encoder_frame = nullptr;
    int enc_ret =
        prepare_encoder_input_frame(codec_ctx, frame, hardware_frame,
                                    &encoder_frame);
    if (enc_ret < 0) {
      ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
      break;
    }

    enc_ret = avcodec_send_frame(codec_ctx, encoder_frame);
    if (enc_ret < 0) {
      ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
      break;
    }

    while (true) {
      enc_ret = avcodec_receive_packet(codec_ctx, pkt);
      if (enc_ret == AVERROR(EAGAIN)) {
        break;
      }
      // Includes AVERROR_EOF: ending before the flush means frames are lost.
      if (enc_ret < 0) {
        char errbuf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(enc_ret, errbuf, sizeof(errbuf));
        LOGE(LOG_TAG,
             "avcodec_receive_packet failed for frame %d with error %d: %s",
             frame_idx, enc_ret, errbuf);
        ret = EXPORT_ERROR_FRAME_PROCESSING_FAILED;
        av_packet_unref(pkt);
        break;
      }

      ret = write_video_packet(fmt_ctx, codec_ctx, video_stream, pkt);
      if (ret != EXPORT_SUCCESS)
        break;
    }
    if (ret != EXPORT_SUCCESS)
      break;

    if (progress_callback)
      progress_callback(
          static_cast<int>((frame_idx - startFrame + 1) * 100.0f / framesToExport));
  }

  // Flush encoder
  if (ret == EXPORT_SUCCESS) {
    ret = finish_container(fmt_ctx, codec_ctx, video_stream, pkt);
  }

  av_packet_free(&pkt);
  av_frame_free(&hardware_frame);
  av_frame_free(&frame);
  sws_freeContext(sws_ctx);
  cleanup_audio_transcode(audio_transcode_ctx);
  cleanup_audio_copy(audio_ctx);
  // Note: codec_ctx is managed by batch context, but for per-file output
  // we need to free it here since each file needs its own context
  avcodec_free_context(&codec_ctx);
  avformat_free_context(fmt_ctx);
  if (free_fd_io(io) < 0 && ret != EXPORT_CANCELLED)
    ret = EXPORT_ERROR_IO;

  return ret;
}
