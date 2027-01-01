extern "C" {
#include "../../src/mlv/llrawproc/llrawproc.h"
#include "../../src/mlv/mlv_object.h"
#include "../../src/mlv/video_mlv.h"
#include "../../src/processing/raw_processing.h"
}
#include "../ffmpeg/batch_export_context.h"
#include "../ffmpeg/ffmpeg_handler.h"
#include "export_handler.h"
#include <android/log.h>
#include <atomic>
#include <cstring>
#include <jni.h>
#include <string>
#include <unistd.h>

static JavaVM *g_vm = nullptr;
static jobject g_progress_listener = nullptr;
static jmethodID g_on_progress_mid = nullptr;
static jobject g_file_provider = nullptr;
static jmethodID g_open_frame_fd_mid = nullptr;
static jmethodID g_open_container_fd_mid = nullptr;
static jmethodID g_open_audio_fd_mid = nullptr;
static std::atomic<bool> g_cancel_requested{false};
static std::atomic<bool> g_cancel_state_prepared{false};

static std::string jstring_to_string(JNIEnv *env, jstring value) {
  if (!value)
    return {};
  const char *chars = env->GetStringUTFChars(value, nullptr);
  std::string out(chars ? chars : "");
  env->ReleaseStringUTFChars(value, chars);
  return out;
}

static int get_enum_ordinal(JNIEnv *env, jobject enum_obj) {
  if (!enum_obj)
    return 0;
  jclass enumClass = env->GetObjectClass(enum_obj);
  jmethodID ordinalMethod = env->GetMethodID(enumClass, "ordinal", "()I");
  jint ordinal = env->CallIntMethod(enum_obj, ordinalMethod);
  env->DeleteLocalRef(enumClass);
  return ordinal;
}

// Helper to get enum ordinal from a field
static int get_enum_field(JNIEnv *env, jobject obj, jclass clazz,
                          const char *name, const char *sig) {
  jfieldID fid = env->GetFieldID(clazz, name, sig);
  jobject val = env->GetObjectField(obj, fid);
  int ordinal = get_enum_ordinal(env, val);
  env->DeleteLocalRef(val);
  return ordinal;
}

// Helper to get string from a field
static std::string get_string_field(JNIEnv *env, jobject obj, jclass clazz,
                                    const char *name) {
  jfieldID fid = env->GetFieldID(clazz, name, "Ljava/lang/String;");
  jstring val = (jstring)env->GetObjectField(obj, fid);
  std::string result = jstring_to_string(env, val);
  env->DeleteLocalRef(val);
  return result;
}

// Helper to get int from a field
static int get_int_field(JNIEnv *env, jobject obj, jclass clazz,
                         const char *name) {
  jfieldID fid = env->GetFieldID(clazz, name, "I");
  return env->GetIntField(obj, fid);
}

// Helper to get float from a field
static float get_float_field(JNIEnv *env, jobject obj, jclass clazz,
                             const char *name) {
  jfieldID fid = env->GetFieldID(clazz, name, "F");
  return env->GetFloatField(obj, fid);
}

// Helper to get boolean from a field
static bool get_bool_field(JNIEnv *env, jobject obj, jclass clazz,
                           const char *name) {
  jfieldID fid = env->GetFieldID(clazz, name, "Z");
  return env->GetBooleanField(obj, fid);
}

// Parse RawCorrectionSettings object from Kotlin
static void parse_raw_correction(JNIEnv *env, jobject rawCorrectionObj,
                                 raw_correction_options_t &out) {
  if (!rawCorrectionObj) {
    return; // Use defaults
  }
  jclass cls = env->GetObjectClass(rawCorrectionObj);

  out.enabled = get_bool_field(env, rawCorrectionObj, cls, "enabled");
  out.vertical_stripes =
      get_int_field(env, rawCorrectionObj, cls, "verticalStripes");
  out.focus_pixels = get_int_field(env, rawCorrectionObj, cls, "focusPixels");
  out.fpi_method = get_int_field(env, rawCorrectionObj, cls, "fpiMethod");
  out.bad_pixels = get_int_field(env, rawCorrectionObj, cls, "badPixels");
  out.bps_method = get_int_field(env, rawCorrectionObj, cls, "bpsMethod");
  out.bpi_method = get_int_field(env, rawCorrectionObj, cls, "bpiMethod");
  out.chroma_smooth = get_int_field(env, rawCorrectionObj, cls, "chromaSmooth");
  out.pattern_noise = get_int_field(env, rawCorrectionObj, cls, "patternNoise");
  out.deflicker_target =
      get_int_field(env, rawCorrectionObj, cls, "deflickerTarget");
  out.dual_iso = get_int_field(env, rawCorrectionObj, cls, "dualIso");
  out.dual_iso_forced =
      get_bool_field(env, rawCorrectionObj, cls, "dualIsoForced");
  out.dual_iso_pattern =
      get_int_field(env, rawCorrectionObj, cls, "dualIsoPattern");
  out.dual_iso_match_method =
      get_int_field(env, rawCorrectionObj, cls, "dualIsoMatchMethod");
  out.dual_iso_ev_correction =
      get_float_field(env, rawCorrectionObj, cls, "dualIsoEvCorrection");
  out.dual_iso_black_delta =
      get_int_field(env, rawCorrectionObj, cls, "dualIsoBlackDelta");
  out.dual_iso_interpolation =
      get_int_field(env, rawCorrectionObj, cls, "dualIsoInterpolation");
  out.dual_iso_alias_map =
      get_bool_field(env, rawCorrectionObj, cls, "dualIsoAliasMap");
  out.dual_iso_fr_blending =
      get_bool_field(env, rawCorrectionObj, cls, "dualIsoFrBlending");
  out.dual_iso_white =
      get_int_field(env, rawCorrectionObj, cls, "dualIsoWhite");
  out.dual_iso_black =
      get_int_field(env, rawCorrectionObj, cls, "dualIsoBlack");
  out.dark_frame_file_name =
      get_string_field(env, rawCorrectionObj, cls, "darkFrameFileName");
  out.dark_frame_enabled =
      get_int_field(env, rawCorrectionObj, cls, "darkFrameEnabled");

  env->DeleteLocalRef(cls);
}

// Parse ColorGradingSettings object from Kotlin
static void parse_color_grading(JNIEnv *env, jobject colorGradingObj,
                                color_grading_options_t &out) {
  if (!colorGradingObj) {
    return; // Use defaults
  }
  jclass cls = env->GetObjectClass(colorGradingObj);

  // Basic adjustments
  out.exposure = get_float_field(env, colorGradingObj, cls, "exposure");
  out.contrast = get_int_field(env, colorGradingObj, cls, "contrast");
  out.pivot = get_int_field(env, colorGradingObj, cls, "pivot");
  out.temperature = get_int_field(env, colorGradingObj, cls, "temperature");
  out.tint = get_int_field(env, colorGradingObj, cls, "tint");
  out.saturation = get_int_field(env, colorGradingObj, cls, "saturation");
  out.vibrance = get_int_field(env, colorGradingObj, cls, "vibrance");
  out.clarity = get_int_field(env, colorGradingObj, cls, "clarity");

  // Shadows/Highlights
  out.shadows = get_int_field(env, colorGradingObj, cls, "shadows");
  out.highlights = get_int_field(env, colorGradingObj, cls, "highlights");
  out.ds = get_int_field(env, colorGradingObj, cls, "ds");
  out.dr = get_int_field(env, colorGradingObj, cls, "dr");
  out.ls = get_int_field(env, colorGradingObj, cls, "ls");
  out.lr = get_int_field(env, colorGradingObj, cls, "lr");
  out.lightening = get_int_field(env, colorGradingObj, cls, "lightening");

  // Processing options
  out.sharpen = get_int_field(env, colorGradingObj, cls, "sharpen");
  out.sharpen_masking =
      get_int_field(env, colorGradingObj, cls, "sharpenMasking");
  out.chroma_blur = get_int_field(env, colorGradingObj, cls, "chromaBlur");
  out.highlight_reconstruction =
      get_int_field(env, colorGradingObj, cls, "highlightReconstruction");
  out.cam_matrix_used =
      get_int_field(env, colorGradingObj, cls, "camMatrixUsed");
  out.chroma_separation =
      get_int_field(env, colorGradingObj, cls, "chromaSeparation");

  // Profile
  out.profile_index = get_int_field(env, colorGradingObj, cls, "profileIndex");

  // Tone mapping
  out.tonemap = get_int_field(env, colorGradingObj, cls, "tonemap");
  out.transfer_function =
      get_string_field(env, colorGradingObj, cls, "transferFunction");
  out.gamut = get_int_field(env, colorGradingObj, cls, "gamut");
  out.gamma = get_int_field(env, colorGradingObj, cls, "gamma");
  out.allow_creative_adjustments =
      get_int_field(env, colorGradingObj, cls, "allowCreativeAdjustments");

  // Advanced
  out.exr_mode = get_int_field(env, colorGradingObj, cls, "exrMode");
  out.agx = get_int_field(env, colorGradingObj, cls, "agx");

  env->DeleteLocalRef(cls);
}

export_options_t parse_export_options(JNIEnv *env, jobject exportOptions) {
  export_options_t options{};
  jclass cls = env->GetObjectClass(exportOptions);

  options.codec = get_enum_field(
      env, exportOptions, cls, "codec",
      "Lfm/magiclantern/forum/features/export/model/ExportCodec;");
  options.codec_option = get_int_field(env, exportOptions, cls, "codecOption");
  options.naming_scheme = get_enum_field(
      env, exportOptions, cls, "cdngNaming",
      "Lfm/magiclantern/forum/features/export/model/CdngNaming;");
  options.cdng_variant = get_enum_field(
      env, exportOptions, cls, "cdngVariant",
      "Lfm/magiclantern/forum/features/export/model/CdngVariant;");

  // ProRes
  options.prores_profile = get_enum_field(
      env, exportOptions, cls, "proResProfile",
      "Lfm/magiclantern/forum/features/export/model/ProResProfile;");
  options.prores_encoder = get_enum_field(
      env, exportOptions, cls, "proResEncoder",
      "Lfm/magiclantern/forum/features/export/model/ProResEncoder;");

  options.debayer_quality = get_enum_field(
      env, exportOptions, cls, "debayerQuality",
      "Lfm/magiclantern/forum/features/export/model/DebayerQuality;");
  // Per-clip debayer mode (native ID) used when debayerQuality is RECEIPT (0)
  options.clip_debayer_mode =
      get_int_field(env, exportOptions, cls, "clipDebayerMode");
  options.smoothing = get_enum_field(
      env, exportOptions, cls, "smoothing",
      "Lfm/magiclantern/forum/features/export/model/SmoothingOption;");

  options.include_audio =
      get_bool_field(env, exportOptions, cls, "includeAudio");
  options.enable_raw_fixes =
      get_bool_field(env, exportOptions, cls, "enableRawFixes");
  options.frame_rate_override =
      get_bool_field(env, exportOptions, cls, "frameRateOverrideEnabled");
  options.frame_rate_value =
      get_float_field(env, exportOptions, cls, "frameRateValue");
  options.hdr_blending = get_bool_field(env, exportOptions, cls, "hdrBlending");
  options.anti_aliasing =
      get_bool_field(env, exportOptions, cls, "antiAliasing");

  options.source_file_name =
      get_string_field(env, exportOptions, cls, "sourceFileName");
  options.source_base_name = options.source_file_name;
  const size_t dotPos = options.source_base_name.find_last_of('.');
  if (dotPos != std::string::npos) {
    options.source_base_name.erase(dotPos);
  }

  options.clip_uri_path =
      get_string_field(env, exportOptions, cls, "clipUriPath");
  options.audio_temp_dir =
      get_string_field(env, exportOptions, cls, "audioTempDir");
  options.stretch_factor_x =
      get_float_field(env, exportOptions, cls, "stretchFactorX");
  options.stretch_factor_y =
      get_float_field(env, exportOptions, cls, "stretchFactorY");

  options.stretch_factor_y =
      get_float_field(env, exportOptions, cls, "stretchFactorY");

  // Benchmark flags
  options.force_hardware =
      get_bool_field(env, exportOptions, cls, "forceHardware");
  options.force_software =
      get_bool_field(env, exportOptions, cls, "forceSoftware");

  // Cut In / Cut Out (1-based frame numbers)
  options.cut_in = get_int_field(env, exportOptions, cls, "cutIn");
  options.cut_out = get_int_field(env, exportOptions, cls, "cutOut");

  // Raw correction settings (full object)
  jfieldID rawCorrectionField = env->GetFieldID(
      cls, "rawCorrection",
      "Lfm/magiclantern/forum/domain/model/RawCorrectionSettings;");
  jobject rawCorrectionObj =
      env->GetObjectField(exportOptions, rawCorrectionField);
  parse_raw_correction(env, rawCorrectionObj, options.raw_correction);
  env->DeleteLocalRef(rawCorrectionObj);
  options.dark_frame_fd = get_int_field(env, exportOptions, cls, "darkFrameFd");

  // Color grading settings (full object)
  jfieldID colorGradingField = env->GetFieldID(
      cls, "colorGrading",
      "Lfm/magiclantern/forum/domain/model/ColorGradingSettings;");
  jobject colorGradingObj =
      env->GetObjectField(exportOptions, colorGradingField);
  parse_color_grading(env, colorGradingObj, options.color_grading);
  env->DeleteLocalRef(colorGradingObj);

  // Codec usage
  options.h264_quality = get_enum_field(
      env, exportOptions, cls, "h264Quality",
      "Lfm/magiclantern/forum/features/export/model/H264Quality;");
  options.h264_container = get_enum_field(
      env, exportOptions, cls, "h264Container",
      "Lfm/magiclantern/forum/features/export/model/H264Container;");

  options.h265_bitdepth = get_enum_field(
      env, exportOptions, cls, "h265BitDepth",
      "Lfm/magiclantern/forum/features/export/model/H265BitDepth;");
  options.h265_quality = get_enum_field(
      env, exportOptions, cls, "h265Quality",
      "Lfm/magiclantern/forum/features/export/model/H265Quality;");
  options.h265_container = get_enum_field(
      env, exportOptions, cls, "h265Container",
      "Lfm/magiclantern/forum/features/export/model/H265Container;");

  options.png_bitdepth = get_enum_field(
      env, exportOptions, cls, "pngBitDepth",
      "Lfm/magiclantern/forum/features/export/model/PngBitDepth;");
  options.dnxhr_profile = get_enum_field(
      env, exportOptions, cls, "dnxhrProfile",
      "Lfm/magiclantern/forum/features/export/model/DnxhrProfile;");
  options.dnxhd_profile = get_enum_field(
      env, exportOptions, cls, "dnxhdProfile",
      "Lfm/magiclantern/forum/features/export/model/DnxhdProfile;");
  options.vp9_quality = get_enum_field(
      env, exportOptions, cls, "vp9Quality",
      "Lfm/magiclantern/forum/features/export/model/Vp9Quality;");

  // Resize settings
  jfieldID resizeField = env->GetFieldID(
      cls, "resize",
      "Lfm/magiclantern/forum/features/export/model/ResizeSettings;");
  jobject resizeObj = env->GetObjectField(exportOptions, resizeField);
  if (resizeObj) {
    jclass resizeClass = env->GetObjectClass(resizeObj);
    options.resize_enabled =
        get_bool_field(env, resizeObj, resizeClass, "enabled");
    options.resize_width = get_int_field(env, resizeObj, resizeClass, "width");
    options.resize_height =
        get_int_field(env, resizeObj, resizeClass, "height");
    env->DeleteLocalRef(resizeClass);
  }
  env->DeleteLocalRef(resizeObj);

  env->DeleteLocalRef(cls);
  return options;
}

extern "C" JNIEXPORT void JNICALL
Java_fm_magiclantern_forum_nativeInterface_NativeLib_prepareExport(
    JNIEnv *, jobject /*thiz*/) {
  g_cancel_requested.store(false, std::memory_order_relaxed);
  g_cancel_state_prepared.store(true, std::memory_order_release);
}

extern "C" JNIEXPORT void JNICALL
Java_fm_magiclantern_forum_nativeInterface_NativeLib_cancelExport(
    JNIEnv *, jobject /*thiz*/) {
  g_cancel_requested.store(true, std::memory_order_relaxed);
}

bool is_export_cancelled() {
  return g_cancel_requested.load(std::memory_order_relaxed);
}

void reset_export_cancel_flag() {
  g_cancel_requested.store(false, std::memory_order_relaxed);
}

static void prepare_cancel_state_for_export() {
  if (!g_cancel_state_prepared.exchange(false, std::memory_order_acq_rel)) {
    reset_export_cancel_flag();
  }
}

static void progress_callback(int progress) {
  if (g_cancel_requested.load(std::memory_order_relaxed)) {
    return;
  }
  if (!g_progress_listener || !g_on_progress_mid || !g_vm) {
    return;
  }
  JNIEnv *env = nullptr;
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
    return;
  }
  env->CallVoidMethod(g_progress_listener, g_on_progress_mid, progress);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
  }
}

static int acquire_frame_fd(void *, uint32_t frame_index,
                            const char *relative_name) {
  if (!g_file_provider || !g_open_frame_fd_mid || !g_vm) {
    return -1;
  }
  JNIEnv *env = nullptr;
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
    return -1;
  }
  jstring jName = env->NewStringUTF(relative_name);
  jint fd = env->CallIntMethod(g_file_provider, g_open_frame_fd_mid,
                               static_cast<jint>(frame_index), jName);
  env->DeleteLocalRef(jName);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    return -1;
  }
  return fd;
}

static int acquire_container_fd(void *, const char *relative_name) {
  if (!g_file_provider || !g_open_container_fd_mid || !g_vm) {
    return -1;
  }
  JNIEnv *env = nullptr;
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
    return -1;
  }
  jstring jName = env->NewStringUTF(relative_name);
  jint fd = env->CallIntMethod(g_file_provider, g_open_container_fd_mid, jName);
  env->DeleteLocalRef(jName);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    return -1;
  }
  return fd;
}

static int acquire_audio_fd(void *, const char *relative_name) {
  if (!g_file_provider || !g_open_audio_fd_mid || !g_vm) {
    return -1;
  }
  JNIEnv *env = nullptr;
  if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
    return -1;
  }
  jstring jName = env->NewStringUTF(relative_name);
  jint fd = env->CallIntMethod(g_file_provider, g_open_audio_fd_mid, jName);
  env->DeleteLocalRef(jName);
  if (env->ExceptionCheck()) {
    env->ExceptionDescribe();
    env->ExceptionClear();
    return -1;
  }
  return fd;
}

// Loads the dark frame the way the preview's setDarkFrameFile does.
// apply_raw_correction switches the mode on once the frame is decoded.
static bool load_external_dark_frame(mlvObject_t *video, int fd) {
  // llrawproc closes the descriptor it is given, so hand it a duplicate.
  video->llrawproc->dark_frame_fds[0] = dup(fd);
  char file_name[1] = "";
  char error[256] = {};
  if (llrpValidateExtDarkFrame(video, file_name, error) == 0) {
    return true;
  }
  __android_log_print(ANDROID_LOG_ERROR, "ExportHandler",
                      "Could not load the external dark frame: %s", error);
  return false;
}

extern "C" JNIEXPORT void JNICALL
Java_fm_magiclantern_forum_nativeInterface_NativeLib_exportHandler(
    JNIEnv *env, jobject /* thiz */, jlong cacheSize, jint cores,
    jintArray clipFds, jobject exportOptions, jobject progressListener,
    jobject fileProvider) {
  env->GetJavaVM(&g_vm);

  g_progress_listener = env->NewGlobalRef(progressListener);
  jclass progressClazz = env->GetObjectClass(g_progress_listener);
  g_on_progress_mid = env->GetMethodID(progressClazz, "onProgress", "(I)V");
  env->DeleteLocalRef(progressClazz);

  if (fileProvider) {
    g_file_provider = env->NewGlobalRef(fileProvider);
    jclass providerClazz = env->GetObjectClass(g_file_provider);
    g_open_frame_fd_mid = env->GetMethodID(providerClazz, "openFrameFd",
                                           "(ILjava/lang/String;)I");
    g_open_container_fd_mid = env->GetMethodID(providerClazz, "openContainerFd",
                                               "(Ljava/lang/String;)I");
    g_open_audio_fd_mid =
        env->GetMethodID(providerClazz, "openAudioFd", "(Ljava/lang/String;)I");
    env->DeleteLocalRef(providerClazz);
  } else {
    g_file_provider = nullptr;
    g_open_frame_fd_mid = nullptr;
    g_open_container_fd_mid = nullptr;
    g_open_audio_fd_mid = nullptr;
  }

  export_options_t options = parse_export_options(env, exportOptions);
  prepare_cancel_state_for_export();

  jstring jFileName = env->NewStringUTF(options.source_file_name.c_str());
  mlvObject_t *video =
      getMlvObject(env, clipFds, jFileName, cacheSize, cores,
                   /*useParallelMcrawDecoder=*/true, /*isFull=*/true);
  env->DeleteLocalRef(jFileName);
  if (!video) {
    env->DeleteGlobalRef(g_progress_listener);
    g_progress_listener = nullptr;
    if (g_file_provider) {
      env->DeleteGlobalRef(g_file_provider);
      g_file_provider = nullptr;
    }
    jclass exceptionCls = env->FindClass("java/lang/RuntimeException");
    if (exceptionCls) {
      env->ThrowNew(exceptionCls,
                    "Export failed: Unable to open the source clip.");
    }
    return;
  }

  setMlvProcessing(video, video->processing);
  disableMlvCaching(video);

  export_fd_provider_t provider = {};
  if (g_file_provider) {
    provider.acquire_frame_fd =
        g_open_frame_fd_mid ? acquire_frame_fd : nullptr;
    provider.acquire_container_fd =
        g_open_container_fd_mid ? acquire_container_fd : nullptr;
    provider.acquire_audio_fd =
        g_open_audio_fd_mid ? acquire_audio_fd : nullptr;
    provider.ctx = nullptr;
  }

  int result = EXPORT_ERROR_DARK_FRAME;
  if (options.dark_frame_fd < 0 ||
      load_external_dark_frame(video, options.dark_frame_fd)) {
    result = startExportJob(video, options, provider, progress_callback);
  }

  // Free the clip first: freeMlvObject() stops cache threads that read processing.
  processingObject_t *processing = video->processing;
  freeMlvObject(video);
  freeProcessingObject(processing);

  env->DeleteGlobalRef(g_progress_listener);
  g_progress_listener = nullptr;
  if (g_file_provider) {
    env->DeleteGlobalRef(g_file_provider);
    g_file_provider = nullptr;
  }

  if (result == EXPORT_CANCELLED) {
    jclass cancellationCls =
        env->FindClass("kotlin/coroutines/CancellationException");
    if (!cancellationCls) {
      env->ExceptionClear();
      cancellationCls =
          env->FindClass("java/util/concurrent/CancellationException");
    }
    if (!cancellationCls) {
      env->ExceptionClear();
      cancellationCls = env->FindClass("java/lang/RuntimeException");
    }
    if (cancellationCls) {
      env->ThrowNew(cancellationCls, "Export cancelled");
    } else {
      env->ExceptionClear();
    }
    return;
  }

  if (result != EXPORT_SUCCESS) {
    jclass exceptionCls = env->FindClass("java/lang/RuntimeException");
    if (exceptionCls) {
      const char *errorMessage;
      switch (result) {
      case EXPORT_ERROR_CODEC_UNAVAILABLE:
        errorMessage =
            "Export failed: No suitable video encoder available. "
            "Both hardware and software encoders failed to initialize.";
        break;
      case EXPORT_ERROR_INSUFFICIENT_MEMORY:
        errorMessage =
            "Export failed: Insufficient memory to complete the operation.";
        break;
      case EXPORT_ERROR_IO:
        errorMessage =
            "Export failed: I/O error occurred while writing output file.";
        break;
      case EXPORT_ERROR_INVALID_PARAMETERS:
        errorMessage =
            "Export failed: Invalid export parameters or configuration.";
        break;
      case EXPORT_ERROR_ENCODER_INIT_FAILED:
        errorMessage = "Export failed: Unable to initialize video encoder.";
        break;
      case EXPORT_ERROR_FRAME_PROCESSING_FAILED:
        errorMessage = "Export failed: Error processing video frames.";
        break;
      case EXPORT_ERROR_DARK_FRAME:
        errorMessage = "Export failed: The external dark frame could not be "
                       "read or does not match the clip.";
        break;
      default:
        errorMessage =
            "Export failed: An unknown error occurred during export.";
        break;
      }
      env->ThrowNew(exceptionCls, errorMessage);
    }
  }
}

// Batch export handler - processes multiple clips with shared encoder context
extern "C" JNIEXPORT void JNICALL
Java_fm_magiclantern_forum_nativeInterface_NativeLib_exportBatchHandler(
    JNIEnv *env, jobject /* thiz */, jlong cacheSize, jint cores,
    jobjectArray clipDataArray, jobject exportOptions, jobject progressListener,
    jobject fileProvider) {

  env->GetJavaVM(&g_vm);

  // Setup progress listener
  g_progress_listener = env->NewGlobalRef(progressListener);
  jclass progressClazz = env->GetObjectClass(g_progress_listener);
  g_on_progress_mid = env->GetMethodID(progressClazz, "onProgress", "(I)V");
  env->DeleteLocalRef(progressClazz);

  // Parse export options once for the entire batch
  export_options_t baseOptions = parse_export_options(env, exportOptions);
  prepare_cancel_state_for_export();

  // Initialize batch context with export options
  BatchExportContext batch_ctx;
  init_batch_context(batch_ctx, baseOptions);

  int clipCount = env->GetArrayLength(clipDataArray);
  int lastResult = EXPORT_SUCCESS;

  // Get ClipExportData class and field IDs
  jclass clipDataClass = env->FindClass(
      "fm/magiclantern/forum/features/export/model/ClipExportData");
  jfieldID fdsFieldId = env->GetFieldID(clipDataClass, "fds", "[I");
  jfieldID fileNameFieldId =
      env->GetFieldID(clipDataClass, "fileName", "Ljava/lang/String;");
  jfieldID baseNameFieldId =
      env->GetFieldID(clipDataClass, "baseName", "Ljava/lang/String;");
  jfieldID clipUriPathFieldId =
      env->GetFieldID(clipDataClass, "clipUriPath", "Ljava/lang/String;");
  jfieldID stretchXFieldId =
      env->GetFieldID(clipDataClass, "stretchFactorX", "F");
  jfieldID stretchYFieldId =
      env->GetFieldID(clipDataClass, "stretchFactorY", "F");
  jfieldID rawCorrectionFieldId = env->GetFieldID(
      clipDataClass, "rawCorrection",
      "Lfm/magiclantern/forum/domain/model/RawCorrectionSettings;");
  jfieldID colorGradingFieldId = env->GetFieldID(
      clipDataClass, "colorGrading",
      "Lfm/magiclantern/forum/domain/model/ColorGradingSettings;");

  for (int i = 0; i < clipCount; ++i) {
    if (is_export_cancelled()) {
      lastResult = EXPORT_CANCELLED;
      break;
    }

    jobject clipData = env->GetObjectArrayElement(clipDataArray, i);

    // Get clip-specific data
    jintArray clipFds = (jintArray)env->GetObjectField(clipData, fdsFieldId);
    jstring fileName = (jstring)env->GetObjectField(clipData, fileNameFieldId);
    jstring baseName = (jstring)env->GetObjectField(clipData, baseNameFieldId);
    jstring clipUriPath =
        (jstring)env->GetObjectField(clipData, clipUriPathFieldId);
    jfloat stretchX = env->GetFloatField(clipData, stretchXFieldId);
    jfloat stretchY = env->GetFloatField(clipData, stretchYFieldId);
    jobject rawCorrectionObj =
        env->GetObjectField(clipData, rawCorrectionFieldId);

    // Create per-clip options
    export_options_t clipOptions = baseOptions;
    clipOptions.source_file_name = jstring_to_string(env, fileName);
    clipOptions.source_base_name = jstring_to_string(env, baseName);
    clipOptions.clip_uri_path = jstring_to_string(env, clipUriPath);
    clipOptions.stretch_factor_x = stretchX;
    clipOptions.stretch_factor_y = stretchY;
    parse_raw_correction(env, rawCorrectionObj, clipOptions.raw_correction);

    jobject colorGradingObj =
        env->GetObjectField(clipData, colorGradingFieldId);
    parse_color_grading(env, colorGradingObj, clipOptions.color_grading);
    env->DeleteLocalRef(colorGradingObj);

    // Setup file provider for this clip
    if (fileProvider) {
      g_file_provider = env->NewGlobalRef(fileProvider);
      jclass providerClazz = env->GetObjectClass(g_file_provider);
      g_open_frame_fd_mid = env->GetMethodID(providerClazz, "openFrameFd",
                                             "(ILjava/lang/String;)I");
      g_open_container_fd_mid = env->GetMethodID(
          providerClazz, "openContainerFd", "(Ljava/lang/String;)I");
      g_open_audio_fd_mid = env->GetMethodID(providerClazz, "openAudioFd",
                                             "(Ljava/lang/String;)I");
      env->DeleteLocalRef(providerClazz);
    }

    // Open clip
    mlvObject_t *video =
        getMlvObject(env, clipFds, fileName, cacheSize, cores,
                     /*useParallelMcrawDecoder=*/true, /*isFull=*/true);

    if (video) {
      setMlvProcessing(video, video->processing);
      disableMlvCaching(video);

      export_fd_provider_t provider = {};
      if (g_file_provider) {
        provider.acquire_frame_fd =
            g_open_frame_fd_mid ? acquire_frame_fd : nullptr;
        provider.acquire_container_fd =
            g_open_container_fd_mid ? acquire_container_fd : nullptr;
        provider.acquire_audio_fd =
            g_open_audio_fd_mid ? acquire_audio_fd : nullptr;
        provider.ctx = nullptr;
      }

      // Use batch export job (encoder caching)
      lastResult = startBatchExportJob(batch_ctx, video, clipOptions, provider,
                                       progress_callback);

      // Free the clip first: freeMlvObject() stops cache threads that read processing.
      processingObject_t *processing = video->processing;
      freeMlvObject(video);
      freeProcessingObject(processing);
    } else {
      lastResult = EXPORT_ERROR_GENERIC;
    }

    // Cleanup per-clip resources
    if (g_file_provider) {
      env->DeleteGlobalRef(g_file_provider);
      g_file_provider = nullptr;
    }
    env->DeleteLocalRef(clipFds);
    env->DeleteLocalRef(fileName);
    env->DeleteLocalRef(baseName);
    env->DeleteLocalRef(clipUriPath);
    if (rawCorrectionObj)
      env->DeleteLocalRef(rawCorrectionObj);
    env->DeleteLocalRef(clipData);

    if (lastResult != EXPORT_SUCCESS) {
      break;
    }
  }

  // Cleanup batch context
  cleanup_batch_context(batch_ctx);

  // Cleanup globals
  env->DeleteLocalRef(clipDataClass);
  env->DeleteGlobalRef(g_progress_listener);
  g_progress_listener = nullptr;

  // Handle errors
  if (lastResult == EXPORT_CANCELLED) {
    jclass cancellationCls =
        env->FindClass("kotlin/coroutines/CancellationException");
    if (!cancellationCls) {
      env->ExceptionClear();
      cancellationCls =
          env->FindClass("java/util/concurrent/CancellationException");
    }
    if (!cancellationCls) {
      env->ExceptionClear();
      cancellationCls = env->FindClass("java/lang/RuntimeException");
    }
    if (cancellationCls) {
      env->ThrowNew(cancellationCls, "Export cancelled");
    }
  } else if (lastResult != EXPORT_SUCCESS) {
    jclass exceptionCls = env->FindClass("java/lang/RuntimeException");
    if (exceptionCls) {
      const char *errorMessage;
      switch (lastResult) {
      case EXPORT_ERROR_CODEC_UNAVAILABLE:
        errorMessage = "Export failed: No suitable video encoder available.";
        break;
      case EXPORT_ERROR_INSUFFICIENT_MEMORY:
        errorMessage = "Export failed: Insufficient memory.";
        break;
      case EXPORT_ERROR_IO:
        errorMessage = "Export failed: I/O error.";
        break;
      default:
        errorMessage = "Export failed: An unknown error occurred.";
        break;
      }
      env->ThrowNew(exceptionCls, errorMessage);
    }
  }
}
