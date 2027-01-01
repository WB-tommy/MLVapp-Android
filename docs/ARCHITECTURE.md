# Architecture

Written from the code at `16422e5` and its git history, with the owner's decisions of 2026-12-27. Some behaviour was checked on an Android 16 emulator, nothing on a phone. "Inferred" marks conclusions that were not traced in code.

This is a native Android port of desktop MLV-App. It can play through the GPU, but that setting is **off** by default, so a fresh install plays through the CPU. Whether that changes is an [open question](#open-questions).

## Design rules

Decided by the owner. Check a change against these first.

1. **Desktop MLV-App is the reference.** When behaviour is unclear, do what desktop does.
2. **Keep changes to the C core small.** Prefer `cpp/jni` or Kotlin. General bug fixes in the core stay in `android_patches` and are not offered upstream for now.
3. **CPU first, then GPU.** Every feature must work on the CPU, because export uses it. A GPU version for live playback comes after that.
4. **Export is CPU-only.** Android has no usable GPU path for ProRes and similar formats. A hardware encoder may still do the encoding.
5. **Paused frames are drawn by the CPU** with the clip's own debayer, so a still looks like the export.
6. **GPU playback must match the export's white level and highlights.** A rougher clarity, shadows and highlights effect is accepted while playing.
7. **Video is the master clock,** on purpose: some MLV clips have no audio.
8. **Dual ISO with highlight reconstruction stays on CPU playback** until a faster version arrives from desktop.
9. **Export must match the clip's settings:** it applies the external dark frame, and it does not switch the focus-pixel fix on when the user turned it off.

Decided but not on `main` yet: matching white level and highlights (6), both parts of 9, and renaming the setting to "GPU playback" without "Experimental".

## What is desktop, what is Android

| Part | Where | Origin |
| --- | --- | --- |
| C core: file parsing, decode, RAW correction, debayer, colour, DNG | `app/src/main/cpp/src` | Desktop MLV-App `877dea2`. 148 of 170 files are byte-identical; 22 are changed for Android |
| JNI bridge, FFmpeg export | `app/src/main/cpp/jni` | Android only |
| Qt slider value to core value | `cpp/jni/grading/desktop_processing_mapping.h` | Android copy of the desktop UI maths, used by both preview and export |
| UI, playback, GL renderer, export service | `app/src/main/java` | Android only |

The Android changes in the core are file descriptor I/O (SAF), the corrected-Bayer output for the GPU, the parallel MCRAW decoder, Dual ISO integration, dark-frame ownership, cache and parameter locking, and DNG output to a descriptor.

**Rule for changing `cpp/src`:** the tree must always equal the desktop baseline plus `android_patches/current_upstream_android_delta.patch.gz`. Any edit there must regenerate that patch and the SHA-256 manifests in the same change, and pass the rehearsal in [android_patches/README.md](../android_patches/README.md). Two branches that both edit the core always conflict in the generated files; the second one regenerates them.

## Playback pipeline

`MlvRenderer.onDrawFrame` ([MLVRenderer.kt](../app/src/main/java/fm/magiclantern/forum/features/player/MLVRenderer.kt)) picks one of two paths for every frame.

- **GPU path:** `fillCorrectedRawBayer16` returns one 16-bit Bayer plane, then shaders do the rest. `fillRawGpuPreviewState` supplies the grading values and tone tables, computed by the C core, whenever a setting changes.
- **CPU path:** `fillFrame16` returns a finished 16-bit RGB frame, which GL only displays.

| Stage | GPU path | CPU path | Export (video, images) |
| --- | --- | --- | --- |
| Read and decode (MCRAW, LJ92, packed) | CPU | CPU | CPU |
| RAW correction: dark frame, stripes, focus and bad pixels, pattern noise, chroma smooth, Dual ISO | CPU | CPU | CPU |
| Black and white level | **GPU** | CPU | CPU |
| Debayer | **GPU**, always bilinear | CPU: bilinear while playing, the clip's algorithm when paused, AMaZE for any cached frame | CPU: clip's or forced algorithm |
| White balance, negative exposure | **GPU** | CPU | CPU |
| Clarity, shadows, highlights, contrast | **GPU**, blur approximated | CPU | CPU |
| Highlight reconstruction | **GPU**, not with Dual ISO | CPU | CPU |
| Camera matrix, gamut, AgX | **GPU** | CPU | CPU |
| Positive exposure, tone curve, dark/light curve | **GPU**, using tables from the core | CPU | CPU |
| Vibrance, saturation | **GPU** | CPU | CPU |
| Sharpening, chroma blur, denoise, grain, LUT, curves, HSL, toning, vignette, gradient, CA | not implemented, falls back to CPU | CPU | CPU, but only sharpening and chroma are passed in |
| Aspect stretch, scaling | GPU | GPU | CPU (`swscale`) |

The last group of effects has no controls in the Android app yet, so users cannot reach it.

## What picks the path

| Setting | Fresh install | Effect |
| --- | --- | --- |
| Experimental RAW GPU Playback | **off** | Off: everything is CPU. On: GPU while playing, scrubbing or changing a setting |
| MotionCam Parallel Playback Decoder | on | Up to 4 decode threads for type-7 MCRAW, on both paths |
| Real-Time Playback | on | On: timed playback with audio. Off: every frame, silent |

With the GPU setting on, the CPU path is still used for:

- **Paused stills.** 250 ms after playback, scrubbing or a slider stops, the frame is redrawn by the CPU with the clip's own debayer. Added in `dfed982`, "use cpu for a still and gpu for liveview".
- **Highlight reconstruction together with Dual ISO,** or any effect from the "not implemented" row.
- **Until the clip's saved settings have been applied** after opening it.
- **After a hard failure:** a shader or texture error, a frame larger than the GL texture limit, a decode error, or classic MLV with a Bayer order other than RGGB. It lasts until another clip is opened or the GL surface is recreated (for example by entering fullscreen); shader setup failures only clear with a new surface.

**Known limit:** the CPU path uses a texture three times the clip width. If that exceeds the GL limit (wider than 2730 pixels on an 8192 device, 5461 on 16384), the picture goes black. This hits paused stills even when the GPU plays the clip fine. (Confirmed on the emulator with a 5600-pixel clip.) A paused frame can also turn black for a moment when the CPU redraw finds the clip busy right after GPU playback; the next redraw corrects it.

### The frame cache

On CPU playback, background threads debayer the start of the clip with AMaZE into 256 to 1536 MiB of memory. The cache is off while the GPU path is active.

- The core code comes from desktop, but desktop never uses it: its menu entry has been hidden since 2017 and it calls `disableMlvCaching` after opening a clip and at every debayer change. Android leaves it on.
- A cached frame is always AMaZE, whatever debayer the clip uses, and not exactly the AMaZE of the export (the cache skips the white-balance step before debayer).
- Changing a RAW correction empties the cache. If it was already full, it is not refilled, and the memory stays in use.

### How it got here

| Date | Commit | Step |
| --- | --- | --- |
| 2026-03-06 | `9122ca0` | CPU path: RGB sent to GL as two bytes per channel |
| 2026-07-13 | `c45a885` | GPU path added for MCRAW, off by default; "plays 4k(2.39:1 ratio) video 60fps on Poco X3 NFC" |
| 2026-07-13 | `4190696`, `ad28b1a` | Extended to classic MLV; decode and RAW correction moved to the CPU ("hybrid approach") |
| 2026-07-13 | `91de73b` | Parallel decoder switched on by default. The GPU setting was not |
| 2026-08-09 | `282aa5a`, `dfed982` | Live view fixed to bilinear; CPU for stills, GPU for live view |

## Where GPU playback and export can disagree

Points 1 and 2 are bugs to fix (rule 6). Points 3 and 4 are accepted.

1. **White level.** The core lowers it to 99.3% before scaling. The GPU path uses the full value, so its linear values are about 0.8% lower (for black 2048, white 15000), and clipped highlights look different.
2. **Highlight reconstruction.** It only acts on fully clipped green, so point 1 makes it act on fewer pixels. Below about -1.2 exposure, rounding can stop it on the GPU for some values (inferred from the arithmetic).
3. **Clarity, shadows, highlights.** The core uses a full-size edge-aware blur in RGB. The shader uses 9 brightness samples at 1/8 size.
4. **Debayer.** Bilinear against AMaZE or the clip's choice: different fine detail and false colour.

The tone tables, matrices, contrast, vibrance, saturation, gamut and AgX steps follow the same formulas as the core.

Independent of the GPU, and against rule 9: export does not apply an external dark frame, and it switches the focus-pixel fix on for cameras that need it even if the user turned it off.

## Export

`ExportService` (foreground) runs `ExportExecutor`, then `exportHandler` in JNI. It opens **its own** native clip from fresh descriptors, disables the frame cache, applies the clip's saved settings and renders each frame with `getMlvProcessedFrame16` on the CPU. FFmpeg converts and encodes it, sometimes with a hardware encoder.

It differs from playback on purpose: export needs the chosen debayer, 16-bit frames and the desktop maths; playback needs speed (`dfed982`). CinemaDNG skips debayer and grading and writes corrected RAW; for MLV the pass-through variant writes the recorded data unchanged.

## Threads and clip lifetime

- **GL thread:** does everything for a frame, including file read and decode. It draws only on request. There is no read-ahead on the GPU path.
- **Settings:** the player and grading view models each use their own single-lane background dispatcher for native calls. Every change raises `processingVersion`, which triggers a redraw.
- **Cache threads:** four or more, CPU playback only.
- **Audio:** the whole track is loaded into memory when the clip opens, and a background coroutine feeds `AudioTrack`.
- **Sync:** video is the master clock (rule 7). Audio is positioned at the start and on seeks, then runs freely. Video advances one frame after each wait of a whole number of milliseconds, and late wake-ups are not made up, so it drifts away from the audio. Desktop works out the frame from the time that has passed and does not drift. Slow frames are skipped because redraw requests merge.
- **Locks:** `render_mutex` covers a whole frame. If it is busy, the renderer keeps the previous picture. `processing_mutex` protects grading and RAW settings.
- **Lifetime:** `openClip` returns a pointer that Kotlin stores as a `Long`; `ActiveClipHolder` publishes the current one. On `main` nothing calls `closeClip`, so every opened clip stays in memory. Pull request #5 fixes this.

## Open questions

1. Should GPU playback be **on** for a fresh install? Undecided: compatibility with other devices was the concern.
2. The CPU frame cache: keep, change or remove? Undecided: the change to the core must be as small as possible.
