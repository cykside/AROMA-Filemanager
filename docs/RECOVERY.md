# TWRP / PBRP: Android 9–17 compatibility work

This is a native recovery application, not an Android framework app. The target
range is recoveries used with Android 9 through 17; this is **not** a claim of
verified support on every release or device. The updater protocol remains 1/2/3,
not the Android OS version. Stock recovery and fastbootd are not targets.

## Requirements and current limitations

* TWRP or PBRP must allow unsigned legacy update-binary ZIPs and direct display
  and input access. Match the binary ABI to the **recovery**, not the installed OS.
* Display backends are tried in order: the legacy `/dev/graphics/fb0` or
  `/dev/fb0` framebuffer (16/32-bit, including the legacy Qualcomm overlay),
  then DRM/KMS (`/dev/dri/card*`) for DRM-only devices such as msm_drm/SDE
  phones. When neither is usable, startup reports failure instead of
  continuing with an uninitialized graphics context. See **Display backends**
  below.
* Recovery must mount/decrypt storage first. AROMA does not implement FBE/metadata
  decryption, dynamic-partition setup, AVB changes, or logical partition mapping.
  Do not remount system/vendor read-write on modern devices to work around this.
* No Android release check is used: display, kernel, ABI, SELinux policy and
  recovery capabilities determine compatibility. Android 9–17 device testing
  remains required, including touch, orientation, display return and encryption.

## Display backends

`AROMA_DISPLAY_BACKEND` selects the backend: unset or `auto` (default) tries
fbdev first and falls back to DRM/KMS; `fbdev` and `drm` force a single backend.

The DRM/KMS backend (no libdrm dependency; the small kernel uAPI subset is
vendored) has two paths:

* **Borrow — the normal TWRP/PBRP case.** The recovery UI holds DRM master and
  keeps scanning out its own dumb buffer while AROMA runs (the updater
  SIGSTOPs the recovery). AROMA cannot take master, so it maps that live
  scanout buffer (`GETFB2`/`GETFB` + `MAP_DUMB`) and renders directly into it
  without changing the display mode. Exporting the buffer handle requires
  root (`CAP_SYS_ADMIN`), which recovery has. On exit AROMA only drops its
  handle; the recovery redraws its own UI on resume, exactly like the fbdev
  backend. The scanout pixel format comes from `GETFB2` (kernel ≥ 4.15),
  otherwise from the recovery's `ro.minui.pixel_format` property using TWRP's
  mapping (e.g. `RGBX_8888` → `DRM_FORMAT_XBGR8888`), defaulting to XRGB8888.
  Tiled/compressed or multi-plane scanout buffers are rejected with a clear
  error. Command-mode panels that only refresh on explicit uploads may not
  update in this path (`DIRTYFB` needs master); video-mode panels — virtually
  all modern phones — scan out continuously.
* **Master — headless recoveries.** When nothing else holds DRM master, AROMA
  takes it, creates two dumb buffers, modesets the connected connector
  (preferred mode) and page-flips synchronized to vblank events, with a
  synchronous `SETCRTC` fallback. The previous CRTC state is saved and
  restored on exit.

Debug knobs: `AROMA_DRM_DEVICE=/dev/dri/cardN` skips card enumeration;
`AROMA_DRM_FORMAT=xrgb8888|xbgr8888|argb8888|abgr8888|rgba8888|bgra8888|rgb565`
overrides the scanout format when red/blue look swapped on kernels without
`GETFB2` and without the minui property.

The DRM paths are covered by device-free regression tests (pixel layouts,
ioctl sequences, borrow/master selection, failure cleanup, CRTC restoration)
but **still need on-device validation**: launch/exit, recovery display
restoration, colors, touch and keys on each target device.

## Standalone NDK build

Install CMake and an Android NDK with clang. Example for a 64-bit ARM recovery:

```sh
cmake -S . -B build/arm64-v8a \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build/arm64-v8a --parallel
bash tools/android_building.sh "$PWD" "$PWD/build/arm64-v8a" arm64-v8a
```

Use `armeabi-v7a` for 32-bit ARM recovery; build each ABI separately. API 28 is
the Android 9 baseline, not an upper version limit. Static linking avoids needing
the installed system's dynamic linker. The CMake path uses portable C graphics
and compression routines, not ARMv7-only assembly on ARM64.

The ZIP is `build/arm64-v8a/aromafm_arm64-v8a.zip`. Install from TWRP/PBRP's ZIP
installer. Do not flash a host-test ZIP. The legacy Android.mk build is retained;
its NEON assembly is restricted to 32-bit ARM. Packaging preserves the executable
for incremental builds and includes both standard recovery ZIP entries.

## Validation

```sh
cmake -S . -B build/host
cmake --build build/host --parallel
python3 -m unittest discover -s tests -v
```

Host compilation and packaging tests do not validate Android linking or hardware.
Before publishing device builds, test each ABI on real TWRP and PBRP devices:
launch/exit, restoration of recovery display, touch and keys, terminal, mounted
storage browsing, and copy/delete operations on disposable files only. Verify
that a missing framebuffer reports an error without stopping the recovery UI.

## GitHub Actions

The **Recovery build** workflow runs on pushes, pull requests and manual
`workflow_dispatch` runs. It builds and tests on Linux, then builds separate
`armeabi-v7a` and `arm64-v8a` packages with pinned NDK `27.2.12479018` (API 28).
Each Android job checks that no ELF interpreter is required, validates the ZIP,
and uploads the ZIP plus `SHA256SUMS` as a 14-day artifact. Download the artifact
for your recovery ABI from the Actions run and extract it to obtain the flashable
ZIP; do not flash the outer artifact download. CI success is not hardware or
Android 9–17 compatibility certification.

## Device-free runtime testing

CI now enables `AROMA_BUILD_TESTS` and runs:

* Native archive regression: stored/deflated/empty entries, CRC corruption,
  truncated/invalid/missing archives, entry bounds, too-small buffers and actual
  file extraction. Checked arithmetic is exercised at signed/unsigned limits.
* Native pseudo-terminal creation and data transfer (with a bounded select).
* DRM backend regression: the production DRM driver runs against an emulated
  kernel DRM interface (a FIFO stands in for the card, ioctls/mmap are
  linker-wrapped), covering the borrow and master paths, RGB565 conversion
  for every supported scanout layout, failure cleanup and CRTC restoration.
  No `/dev/dri` or display hardware is touched, so it also runs in the QEMU
  chroot. Forced `fbdev`/`drm` startup with no display device must fail
  cleanly with the recovery error message.
* The same native test executable under QEMU ARM and AArch64, statically linked
  against Android libc. In the device-less root, PTY absence must fail cleanly.
* The **actual update-binary extracted from the generated ZIP**, byte-compared
  against the build output, under both QEMU emulators. Cases cover missing
  arguments, invalid updater API values, invalid pipe descriptors, bad archives,
  and valid updater protocol 1/2/3 reaching a controlled framebuffer failure.
* Native regression with AddressSanitizer, leak detection, and
  UndefinedBehaviorSanitizer configured to stop on errors.

QEMU tests run in a disposable `chroot` without host `/dev`, `/proc`, block
devices, or storage mounts. They never enter the graphical UI: no framebuffer is
present. Every invocation has a 20-second timeout. Test reports contain exit
codes, durations and captured output; CI uploads these even on test failures.
Recovery ZIP artifacts are uploaded only after all tests for that ABI pass.

For local native regression (not the full updater):

```sh
cmake -S . -B build/host -DAROMA_BUILD_TESTS=ON
cmake --build build/host --parallel
python3 tests/recovery_runtime.py --build-dir build/host --report build/native-runtime.json
```

For QEMU, use a disposable Linux environment with `qemu-user-static`, root/chroot
privileges and an Android NDK build with `-DAROMA_BUILD_TESTS=ON`:

```sh
sudo python3 tests/recovery_runtime.py --build-dir build/arm64-v8a \
  --package build/arm64-v8a/aromafm_arm64-v8a.zip \
  --qemu /usr/bin/qemu-aarch64-static --report build/qemu-runtime.json
```

This is **not** a full-system TWRP/PBRP boot or a simulation of Android versions
9–17. It does not validate successful graphical startup, rendering, touch/input
hardware, SELinux, encryption, dynamic partitions, or restoration of the real
recovery display. Those still require compatible recovery images or hardware.

## Manual release build

In **Actions → Recovery build → Run workflow**, select the intended branch/ref:

* Leave `publish_release` off for a manual build/test with downloadable artifacts only.
* Enable `publish_release` and enter a **new** `release_tag`, for example
  `v1.92-recovery.1`, to publish a GitHub Release after host and both Android/QEMU
  jobs succeed. Existing tags are rejected; no release assets are overwritten.
* `prerelease` defaults to **true**, recommended until hardware validation is done.

The release job downloads only the packages from that same workflow run, checks
per-ABI checksums and ZIP integrity again, then attaches both ABI ZIPs and combined
`SHA256SUMS`. It creates a draft with the assets before publishing. If publication
fails after draft creation, inspect/remove the draft and its tag before retrying,
or use a new tag. Ordinary pushes and pull requests never publish releases.
Only the publication job receives `contents: write`; build/test jobs remain read-only.
