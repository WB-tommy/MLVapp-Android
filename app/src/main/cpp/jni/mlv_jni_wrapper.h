
#ifndef MLV_JNI_WRAPPER_H
#define MLV_JNI_WRAPPER_H

#include "clip/clip_jni.h" // Includes the original mlv_object_t forward declaration
#include <cstdint>
#include <mutex>
#include <shared_mutex>

// A wrapper struct to hold the original mlvObject_t handle
// and our JNI-layer reusable buffers.
//
// Lifetime rule: only touch mlv_object while holding render_mutex or a
// ClipReadLock. closeClip takes both to set it to null, so a holder keeps the
// clip alive and everyone later sees null. The wrapper itself is never deleted
// once its address has been handed to Kotlin, so a stale handle stays readable.
typedef struct JniClipWrapper {
  mlvObject_t *mlv_object;
  uint16_t *processing_buffer_16bit;
  std::mutex render_mutex; // Protects against concurrent render calls
  std::shared_mutex lifetime_mutex; // See ClipReadLock

  // MCRAW decoder timing counters. Access is serialized by render_mutex and
  // the window resets whenever the requested backend changes.
  int mcraw_benchmark_requested_backend = -1;
  int mcraw_benchmark_decoder_threads = -1;
  uint64_t mcraw_benchmark_frames = 0;
  uint64_t mcraw_benchmark_parallel_frames = 0;
  uint64_t mcraw_benchmark_read_ns = 0;
  uint64_t mcraw_benchmark_decode_ns = 0;
  uint64_t mcraw_benchmark_raw_processing_ns = 0;
  uint64_t mcraw_benchmark_total_ns = 0;
  uint64_t mcraw_benchmark_fallbacks = 0;
  // Mirrors the shared native parity state only to avoid duplicate log lines.
  // Decoder selection and fallback live in mlvObject_t for CPU/GPU/export.
  int mcraw_parallel_reported_state = 0;
} JniClipWrapper;

// Keeps the clip alive for entries that must not wait for a frame decode
// (audio, grading setters, metadata). clip is null for a zero or closed handle.
// Never take render_mutex while holding this: closeClip locks it first.
struct ClipReadLock {
  explicit ClipReadLock(jlong handle) {
    if (auto *wrapper = reinterpret_cast<JniClipWrapper *>(handle)) {
      lock = std::shared_lock<std::shared_mutex>(wrapper->lifetime_mutex);
      clip = wrapper->mlv_object;
    }
  }

  std::shared_lock<std::shared_mutex> lock;
  mlvObject_t *clip = nullptr;
};

#endif // MLV_JNI_WRAPPER_H
