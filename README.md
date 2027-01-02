# LSFG Android — actively developed fork

**Lossless Scaling frame generation for Android, focused on real-world gaming, live controls, and smoother high-refresh-rate output.**

This is my ongoing fork of **LSFG Android**. I'm using it to experiment with and improve Android frame generation, with a particular focus on usability, frame pacing, and rooted devices. The goal is to make it easy to enable LSFG on the app you're already using, without interrupting gameplay or repeatedly configuring target applications.

This is a community development project, **not an official Lossless Scaling release**. I hope to propose improvements back upstream where appropriate. The fork is still evolving, and not every feature or device is guaranteed to work.

## Latest demonstration: Conker at 120 FPS

[![Conker: Live & Reloaded — LSFG Android live controls and 120 FPS showcase](https://img.youtube.com/vi/e5hUBkd8RfY/hqdefault.jpg)](https://youtu.be/e5hUBkd8RfY)

**[Watch the full gameplay and live-controls demonstration](https://youtu.be/e5hUBkd8RfY)**

**Jump to the relevant moments:** [60 → 120 FPS gameplay](https://youtu.be/e5hUBkd8RfY?t=10) · [Quick Settings toggle](https://youtu.be/e5hUBkd8RfY?t=72) · [redesigned in-game side panel](https://youtu.be/e5hUBkd8RfY?t=81).

These timestamps are taken from the uploaded demonstration; the side-panel view shows the game continuing behind the controls.


The January 2027 video shows *Conker: Live & Reloaded* on **hakuX**, running on a **Retroid Pocket Nova** with the **Standard** performance profile.

| Setting | Demonstrated configuration |
| --- | --- |
| Game / emulator | Conker: Live & Reloaded / hakuX |
| Device | Retroid Pocket Nova |
| Performance profile | Standard |
| Internal resolution | 2× |
| Anti-aliasing | FXAA enabled |
| Game frame rate | ~60 FPS |
| LSFG output counter | ~120 FPS total |

The overlay reports approximately **60 real FPS → 120 total FPS**, with little to no visible stuttering in this particular run at the higher-resolution settings. The recording is itself **60 FPS**, so the video cannot convey how 120 Hz motion feels on the device. Look at the on-screen FPS counter for the reported real and generated totals. Recording overhead may introduce occasional dips.

## What's different in this fork?

### Turn LSFG on or off while a game is running

The latest workflow is built around **the currently running foreground app**:

- Open Android **Quick Settings** and toggle LSFG while you're already in a game.
- **No game restart** is needed just to toggle frame generation.
- **No manual target-app selection** is needed for this foreground-app workflow.
- LSFG works with the current app rather than requiring a separate app-picking step.

### Updated in-game side panel

The redesigned drawer lets you adjust LSFG without leaving gameplay. The showcase demonstrates the side panel over Conker, with the game still visible alongside the controls.

Visible controls include **LSFG Frame Gen**, **Performance mode**, **HDR mode**, **Anti-artifacts**, and **Automatic multiplier**. The FPS HUD distinguishes **real** frames from **total** output frames.

### Frame pacing and high-fidelity testing

A big focus is generating smoother output from a stable base frame rate, rather than chasing a higher number on the counter alone. The Conker demo is one example of approximately **60 → 120 FPS** while keeping the game at **2× resolution with FXAA**.

Results depend on hardware, game, emulator, configuration, and capture conditions. Generated frames are not additional game simulation frames and do not reduce the underlying game-input latency to that of native 120 FPS.

## Requirements and getting started

> [!IMPORTANT]
> **This fork is developed primarily around rooted Android devices.** Root is recommended for the intended experience showcased here. Do not assume identical features or performance on an unrooted device. **Sideload only**; this is not a Play Store application.

1. Use a compatible Android device with suitable Vulkan hardware support. Recent Adreno devices are the primary known-good hardware family in the existing implementation notes.
2. Obtain or build an APK from this project. There is **no bundled commercial Lossless Scaling DLL**.
3. Supply your own **`Lossless.dll` from a legitimately purchased Steam copy of Lossless Scaling** when the application requests it.
4. Grant the Android permissions required by your build and capture/overlay configuration. Root-related setup may differ by build.
5. Launch a game, use the current foreground-app workflow, and enable or disable LSFG from Quick Settings. Open the in-game controls to tune settings and monitor FPS.

**Compatibility caveat:** The underlying code also contains older MediaProjection and optional accessibility/Shizuku paths. The latest root-focused workflow, device coverage, and permission behavior are still being iterated on; the video demonstrates one working configuration rather than a universal installation guarantee.

### Build from source

The repository is an Android Studio / Gradle project. With the required Android SDK, JDK, NDK, CMake, and companion native frame-generation sources available:

```bash
./gradlew :app:assembleDebug
```

The debug APK is normally generated at `app/build/outputs/apk/debug/`. The native source and toolchain requirements are described in [technical notes](docs/TECHNICAL_NOTES.md). A successful build also depends on the external native dependencies being present.

## Current priorities

- More consistent **frame pacing** and fewer visible stutters.
- Smoother **live enable/disable** behavior and reliable foreground-app detection.
- Better **side-panel controls**, overlay behavior, and usability.
- Continued testing across games, emulators, GPUs, and Android devices.
- Improving performance and compatibility without compromising image quality.

**Experimental / not yet complete:** The source contains groundwork for additional GPU, CPU, and NPU post-processing. These are not advertised here as finished user-facing features.

## Feedback and contributions

This fork is a work in progress. Game-specific results, bug reports, device/GPU information, and reproducible steps are useful, especially when they include the base FPS, generated FPS, emulator, and settings. Please avoid sharing private information in screenshots or logs.

I intend to share improvements with the original project where practical. This repository represents **my ongoing development work**, not an official replacement or a claim about the current maintenance status of upstream.

## Technical background

The application integrates an Android capture/overlay pipeline with a patched Vulkan LSFG frame-generation library. It also includes controls for pacing, rendering, and overlay presentation. For the deeper architecture, JNI/native paths, permissions, project structure, and historical implementation notes, see **[Technical notes](docs/TECHNICAL_NOTES.md)**.

Those notes include earlier workflows and should be cross-checked against current source code; the README above is the high-level description of the fork being showcased.

## Licensing and attribution

This Android application uses the repository's **[Custom License: No Play Store, No Commercial Use](LICENSE)**. Personal non-commercial use and qualifying non-commercial modification/redistribution are subject to that license's terms and attribution requirements; publishing to commercial app marketplaces and commercial use are not permitted.

The related patched `lsfg-vk-android` / upstream `lsfg-vk` components have their **own separate license terms**. See their respective license files. **Lossless Scaling and `Lossless.dll` remain the property of their rights holder**; the DLL and extracted proprietary shaders are not included in this repository and must not be redistributed with it.

This fork builds on earlier LSFG Android and `lsfg-vk` work. Credit and licensing from those projects remain applicable.
