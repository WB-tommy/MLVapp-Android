# MLV-App Android

MLV-App Android brings the [MLV-App](https://github.com/ilia3101/MLV-App) RAW processing core to Android phones and tablets. Import Magic Lantern or MotionCam footage, preview it with audio, adjust the grade, and export a frame range or a batch of clips.

## Working with footage

| Workflow | In the app | Implementation |
| --- | --- | --- |
| Import | Select one or more `.MLV` or MotionCam `.mcraw` files. For a split Magic Lantern recording, select the base file and its matching `.M00`, `.M01`, and later chunks. You can add the parts in any order. The importer groups them and drops duplicate chunks. | [File roles](app/src/main/java/fm/magiclantern/forum/utils/MlvFileRoles.kt) · [Import grouping](app/src/main/java/fm/magiclantern/forum/features/clips/viewmodel/ClipListViewModel.kt) |
| Preview and trim | Scrub the timeline or play in fullscreen. Real-Time Playback can skip frames to stay in sync with recorded audio. Turn it off to preview each frame silently. Cut-in and cut-out markers set the inclusive range for playback, video and image-sequence export. | [Player controls](app/src/main/java/fm/magiclantern/forum/features/player/ui/NavigationBar.kt) · [Audio playback](app/src/main/java/fm/magiclantern/forum/features/player/AudioPlaybackController.kt) |
| Grade | Choose a profile, pick white balance by tapping the image, or adjust temperature and tint manually. Exposure and white balance stay available across profiles. Enable **Allow Creative Adjustments** for contrast, pivot, clarity, vibrance, highlights and shadows. RAW corrections include dark-frame subtraction, focus-dot correction and Dual ISO. | [Grading controls](app/src/main/java/fm/magiclantern/forum/features/grading/ui) · [White balance picker](app/src/main/java/fm/magiclantern/forum/features/player/ui/VideoPlayerScreen.kt) |
| Export | Select clips, configure the format, and choose a writable output folder. If a focus-pixel map is missing, you can download it or skip it before export. The foreground service reports progress, and you can cancel from the progress screen. | [Export screens](app/src/main/java/fm/magiclantern/forum/features/export/ui) · [Export service](app/src/main/java/fm/magiclantern/forum/features/export/ExportService.kt) |

Export formats include H.264, H.265/HEVC, ProRes, DNxHR, DNxHD and VP9/WebM, plus CinemaDNG, TIFF, PNG and JPEG 2000 image sequences and audio-only WAV output. Audio-only export writes the full audio track. Options depend on the format. For example, HEVC offers a bit-depth choice, while CinemaDNG can use DaVinci Resolve filenames inside each clip’s folder. For formats with a debayer setting, **Receipt** uses each clip’s own debayer selection. Overriding the video frame rate disables audio. [Format options](app/src/main/java/fm/magiclantern/forum/features/export/model/ExportSettings.kt) · [Export settings policy](app/src/main/java/fm/magiclantern/forum/features/export/ExportSettingsPolicy.kt)

## Playback and native processing

The Kotlin and Jetpack Compose interface uses ViewModels, StateFlow and Hilt. NativeLib connects it through JNI to the C/C++ `mlvcore` library. The native build links the bundled FFmpeg shared libraries for both supported ARM ABIs. [App entry point](app/src/main/java/fm/magiclantern/forum/MainActivity.kt) · [JNI bridge](app/src/main/java/fm/magiclantern/forum/NativeInterface/NativeLib.kt) · [CMake configuration](app/src/main/cpp/CMakeLists.txt)

In Settings, **Experimental RAW GPU Playback** enables a hybrid path for MotionCam and uncompressed or LJ92-compressed MLV. The CPU applies RAW corrections, then the GPU handles levels, white balance, bilinear demosaicing and grading during playback. The renderer uses the CPU path for settled stills and for processing combinations such as Dual ISO with highlight reconstruction. **MotionCam Parallel Playback Decoder** is on by default and enables up to four workers for type-7 MotionCam footage. [Playback settings](app/src/main/java/fm/magiclantern/forum/features/settings/ui/SettingScreen.kt) · [OpenGL renderer](app/src/main/java/fm/magiclantern/forum/features/player/MLVRenderer.kt)

Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) before changing playback, grading, export or the C core.

## Build and run

The app targets ARM devices running Android 10 (API 29) or newer and packages `arm64-v8a` and `armeabi-v7a` native libraries.

1. Open the repository root in Android Studio. In SDK Manager, install Android SDK Platform 36, NDK (Side by side) `30.0.16248370`, and CMake `3.22.1`. The app pins these versions in [app/build.gradle.kts](app/build.gradle.kts).
2. Sync Gradle with Android Studio’s bundled JDK. The [Gradle daemon configuration](gradle/gradle-daemon-jvm.properties) requests JetBrains JDK 21. From a terminal, set `JAVA_HOME` to that JDK and configure the Android SDK location.
3. Build the debug APK from the repository root. Gradle invokes CMake automatically.

   ```sh
   ./gradlew :app:assembleDebug
   ```

4. Connect a supported device, select it in Android Studio, and press **Run**.

The checkout already contains the Android-modified RAW core. When refreshing it from desktop MLV-App, use the [shared-native patch instructions](android_patches/README.md).

The repository pins its [Gradle distribution](gradle/wrapper/gradle-wrapper.properties) and [plugin and dependency versions](gradle/libs.versions.toml).

## Demo

[![Watch the demo](https://i.vimeocdn.com/video/2071071018-a9a18f2566d4ef25d51b96d7afacd29fd551b26bac0b96ba7e145db0dd90889b-d_270X534)](https://vimeo.com/1128103176)

## Contributing

Create a feature branch, run the relevant checks, and open a pull request describing the change. Follow the existing feature-based Kotlin package layout and use descriptive commit messages.

```sh
./gradlew test
./gradlew connectedAndroidTest  # requires a connected device or emulator
```

## License and credits

Distributed under the [GNU General Public License v3.0](LICENSE). Credits go to [ilia3101 and the MLV-App contributors](https://github.com/ilia3101/MLV-App) for the desktop application and RAW processing core, [FFmpeg](https://ffmpeg.org/) for media encoding, and the Android Open Source Project for the Android platform and tools.
