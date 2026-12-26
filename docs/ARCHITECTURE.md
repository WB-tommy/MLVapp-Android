# Architecture

First draft, written from the code at `16422e5` and its git history. Nothing was run on a device. "Inferred" marks conclusions that were not traced in code. Please correct it: the [questions](#questions-for-the-owner) at the end matter most.

**Design intent (from the owner):** this is a native Android port of desktop MLV-App, and playback goes through the GPU.
**Code today:** the GPU path exists and works that way, but it is switched **off** by default and labelled "Experimental". A fresh install plays through the CPU.

## What is desktop, what is Android

| Part | Where | Origin |
| --- | --- | --- |
| C core: file parsing, decode, RAW correction, debayer, colour, DNG | `app/src/main/cpp/src` | Desktop MLV-App `877dea2`. 148 of 170 files are byte-identical; 22 are changed for Android |
| JNI bridge, FFmpeg export | `app/src/main/cpp/jni` | Android only |
| Qt slider value to core value | `cpp/jni/grading/desktop_processing_mapping.h` | Android copy of the desktop UI maths, used by both preview and export |
| UI, playback, GL renderer, export service | `app/src/main/java` | Android only |

The Android changes in the core are file descriptor I/O (SAF), the corrected-Bayer output for the GPU, the parallel MCRAW decoder, Dual ISO integration, dark-frame ownership, cache and parameter locking, and DNG output to a descriptor.

**Rule for changing `cpp/src`:** the tree must always equal the desktop baseline plus `android_patches/current_upstream_android_delta.patch.gz`. Any edit there must regenerate that patch and the SHA-256 manifests in the same change, and pass the rehearsal in [android_patches/README.md](../android_patches/README.md). If a fix can live in `cpp/jni`, put it there (inferred from how the code is laid out). Two branches that both edit the core always conflict in the generated files; the second one regenerates them.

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

- **Paused stills.** 250 ms after playback, scrubbing or a slider stops, the frame is redrawn by the CPU with the clip's own debayer. This is deliberate (`dfed982`, "use cpu for a still and gpu for liveview").
- **Highlight reconstruction together with Dual ISO,** or any effect from the "not implemented" row.
- **Until the clip's saved settings have been applied** after opening it.
- **After a hard failure:** a shader or texture error, a frame larger than the GL texture limit, a decode error, or classic MLV with a Bayer order other than RGGB. It lasts until another clip is opened or the GL surface is recreated (for example by entering fullscreen); shader setup failures only clear with a new surface.

**Known limit:** the CPU path uses a texture three times the clip width. If that exceeds the GL limit (wider than 2730 pixels on an 8192 device, 5461 on 16384), the picture goes black. This hits paused stills even when the GPU plays the clip fine.

The background frame cache debayers the start of the clip with AMaZE on CPU threads (256 to 1536 MiB). It is on for CPU playback and switched off whenever the GPU path is active.

### How it got here

| Date | Commit | Step |
| --- | --- | --- |
| 2026-03-06 | `9122ca0` | CPU path: RGB sent to GL as two bytes per channel |
| 2026-07-13 | `c45a885` | GPU path added for MCRAW, off by default; "plays 4k(2.39:1 ratio) video 60fps on Poco X3 NFC" |
| 2026-07-13 | `4190696`, `ad28b1a` | Extended to classic MLV; decode and RAW correction moved to the CPU ("hybrid approach") |
| 2026-07-13 | `91de73b` | Parallel decoder switched on by default. The GPU setting was not |
| 2026-08-09 | `282aa5a`, `dfed982` | Live view fixed to bilinear; CPU for stills, GPU for live view |

## Where GPU playback and export can disagree

1. **White level.** The core lowers it to 99.3% before scaling. The GPU path uses the full value, so its linear values are about 0.8% lower (for black 2048, white 15000), and clipped highlights look different.
2. **Highlight reconstruction.** It only acts on fully clipped green, so point 1 makes it act on fewer pixels. Below about -1.2 exposure, rounding can stop it on the GPU for some values (inferred from the arithmetic).
3. **Clarity, shadows, highlights.** The core uses a full-size edge-aware blur in RGB. The shader uses 9 brightness samples at 1/8 size.
4. **Debayer.** Bilinear against AMaZE or the clip's choice: different fine detail and false colour.

The tone tables, matrices, contrast, vibrance, saturation, gamut and AgX steps follow the same formulas as the core.

Independent of the GPU: export does not apply an external dark frame, and it switches the focus-pixel fix on for cameras that need it even if the user turned it off.

## Export

`ExportService` (foreground) runs `ExportExecutor`, then `exportHandler` in JNI. It opens **its own** native clip from fresh descriptors, disables the frame cache, applies the clip's saved settings and renders each frame with `getMlvProcessedFrame16` on the CPU. FFmpeg converts and encodes it, sometimes with a hardware encoder.

It differs from playback on purpose: export needs the chosen debayer, 16-bit frames and the desktop maths; playback needs speed (`dfed982`). CinemaDNG skips debayer and grading and writes corrected RAW; for MLV the pass-through variant writes the recorded data unchanged.

## Threads and clip lifetime

- **GL thread:** does everything for a frame, including file read and decode. It draws only on request. There is no read-ahead on the GPU path.
- **Settings:** the player and grading view models each use their own single-lane background dispatcher for native calls. Every change raises `processingVersion`, which triggers a redraw.
- **Cache threads:** four or more, CPU playback only.
- **Audio:** the whole track is loaded into memory when the clip opens, and a background coroutine feeds `AudioTrack`.
- **Sync:** audio is positioned at the start and on seeks. Video then runs on its own frame timer; the audio clock is never read back. Slow frames are skipped because redraw requests merge.
- **Locks:** `render_mutex` covers a whole frame. If it is busy, the renderer keeps the previous picture. `processing_mutex` protects grading and RAW settings.
- **Lifetime:** `openClip` returns a pointer that Kotlin stores as a `Long`; `ActiveClipHolder` publishes the current one. On `main` nothing calls `closeClip`, so every opened clip stays in memory. Pull request #5 fixes this.

## Questions for the owner

Reply with the number and a letter or yes/no.

1. Should GPU playback be **on** for a fresh install? (This also turns it on for users who never touched the switch.)
2. The switch in Settings: **A** keep it as "Experimental", **B** keep it but rename it "GPU playback", **C** remove it and fall back automatically?
3. Paused frames are redrawn by the CPU with the clip's debayer. Keep that?
4. Should GPU playback match the export's white level and highlights, so nothing shifts on pause?
5. Is a rougher clarity, shadows and highlights effect acceptable while playing?
6. Dual ISO with highlight reconstruction: **A** slow CPU playback (today), **B** GPU playback without the reconstruction, **C** build it for the GPU?
7. New effects such as LUT, sharpening or curves: **A** must work on the GPU before release, **B** may start with CPU playback?
8. The CPU frame cache: **A** keep it for the fallback, **B** remove it once GPU is the default?
9. A cached frame shows AMaZE even if the clip uses another debayer. Is that intended?
10. Should export stay CPU-only?
11. Real-Time Playback does not follow the audio clock. Should it?
12. Should export apply the external dark frame?
13. Export forces the focus-pixel fix on for cameras that need it. Intended?
14. General bug fixes in the C core: **A** keep them only in `android_patches`, **B** also offer them to desktop MLV-App?
