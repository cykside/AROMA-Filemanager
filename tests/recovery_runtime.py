#!/usr/bin/env python3
"""Run fixture tests, optionally sandboxing static Android binaries with QEMU.

QEMU mode needs root for chroot; never bind-mount host /dev or recovery storage.
No production sources are replaced by mocks to make a test pass.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import zipfile


def fixtures(path):
    path.mkdir()
    with zipfile.ZipFile(path / "valid.zip", "w") as archive:
        archive.writestr("stored.txt", b"recovery-test\n", compress_type=zipfile.ZIP_STORED)
        archive.writestr("deflated.txt", b"recovery-test\n", compress_type=zipfile.ZIP_DEFLATED)
        archive.writestr("empty.txt", b"", compress_type=zipfile.ZIP_DEFLATED)
    data = (path / "valid.zip").read_bytes()
    (path / "corrupt-crc.zip").write_bytes(data.replace(b"recovery-test\n", b"Recovery-test\n", 1))
    (path / "truncated.zip").write_bytes(data[:20])
    (path / "garbage.zip").write_bytes(b"not a ZIP\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--qemu", type=Path, help="Static qemu-arm/aarch64 executable")
    parser.add_argument("--package", type=Path, help="Test the actual packaged update-binary")
    parser.add_argument("--report", type=Path, required=True)
    args = parser.parse_args()
    results = []
    report = args.report.resolve()
    report.parent.mkdir(parents=True, exist_ok=True)

    def check(name, command, code, contains=None, env=None):
        start = time.monotonic()
        run_env = dict(os.environ, **env) if env else None
        try:
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, errors="replace", timeout=20, env=run_env)
            output = result.stdout
            passed = result.returncode == code and (contains is None or contains in output)
            actual = result.returncode
        except subprocess.TimeoutExpired as exc:
            output = str(exc)
            passed, actual = False, "timeout"
        except FileNotFoundError as exc:
            output = str(exc)
            passed, actual = False, "missing-binary"
        results.append(dict(name=name, passed=passed, expected_exit=code, actual_exit=actual,
                            seconds=round(time.monotonic() - start, 3), output=output))
        print(f"{'PASS' if passed else 'FAIL'} {name}", flush=True)
        if not passed:
            print(output, flush=True)
            message = (name + ": " + str(actual) + " / " + output[-6000:])
            message = message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
            print("::error::" + message, flush=True)

    try:
        with tempfile.TemporaryDirectory(prefix="aroma-runtime-") as temp:
            root = Path(temp)
            fixtures(root / "fixtures")
            native = args.build_dir.resolve() / "recovery_native_tests"
            drm_tests = args.build_dir.resolve() / "drm_backend_tests"
            if not args.qemu:
                check("native archive and PTY regression", [str(native), str(root / "fixtures")],
                      0, "PASS pty:")
                check("DRM backend ioctl regression", [str(drm_tests), str(root / "fixtures")],
                      0, "ALL DRM BACKEND CHECKS PASSED")
            else:
                if os.geteuid() != 0 or not args.package:
                    parser.error("QEMU mode requires root and --package")
                # A new, disposable filesystem with NO framebuffer, block devices,
                # host /proc, host mounts, or recovery data. chroot is isolation
                # for these trusted binaries, not a sandbox for untrusted code.
                (root / "tmp").mkdir(mode=0o700)
                shutil.copy2(args.qemu.resolve(), root / "qemu")
                shutil.copy2(native, root / "native-tests")
                shutil.copy2(drm_tests, root / "drm-tests")
                with zipfile.ZipFile(args.package) as archive:
                    binary = archive.read("META-INF/com/google/android/update-binary")
                if binary != (args.build_dir / "aroma_filemanager").read_bytes():
                    raise RuntimeError("Packaged executable differs from build output")
                (root / "updater").write_bytes(binary)
                (root / "updater").chmod(0o755)
                shutil.copy2(args.package, root / "package.zip")
                base = [shutil.which("chroot") or "/usr/sbin/chroot", str(root), "/qemu"]
                check("emulated archive and missing-PTY regression",
                      base + ["/native-tests", "/fixtures"], 0, "PASS pty: missing device handled")
                check("emulated DRM backend ioctl regression",
                      base + ["/drm-tests", "/fixtures"], 0, "ALL DRM BACKEND CHECKS PASSED")
                check("missing updater arguments", base + ["/updater"], 1)
                for api in ("0", "4", "17", "", "3junk"):
                    check(f"reject updater API {api!r}", base + ["/updater", api, "1", "/package.zip"], 2)
                for fd in ("-1", "not-a-number", "1junk", "", "999999999999999999999999"):
                    check(f"reject output fd {fd!r}",
                          base + ["/updater", "3", fd, "/package.zip"],
                          2, "Invalid recovery output pipe")
                for archive in ("missing.zip", "fixtures/garbage.zip", "fixtures/truncated.zip"):
                    check(f"reject archive {archive}", base + ["/updater", "3", "1", "/" + archive],
                          1, "ui_print")
                for api in ("1", "2", "3"):
                    check(f"updater API {api}: safe framebuffer failure",
                          base + ["/updater", api, "1", "/package.zip"],
                          1, "AROMA: framebuffer unavailable")
                    if (root / "tmp/aroma-fm").exists():
                        raise RuntimeError("Startup failure left temporary recovery data behind")
                # Without any display device the forced backends must also
                # fail cleanly (no /dev/graphics/fb0 and no /dev/dri/card*).
                for backend in ("fbdev", "drm"):
                    check(f"forced {backend} backend: safe display failure",
                          base + ["/updater", "3", "1", "/package.zip"],
                          1, "AROMA: framebuffer unavailable",
                          env={"AROMA_DISPLAY_BACKEND": backend})
                    if (root / "tmp/aroma-fm").exists():
                        raise RuntimeError("Startup failure left temporary recovery data behind")
                check("forced DRM device path: safe display failure",
                      base + ["/updater", "3", "1", "/package.zip"],
                      1, "AROMA: framebuffer unavailable",
                      env={"AROMA_DISPLAY_BACKEND": "drm",
                           "AROMA_DRM_DEVICE": "/nonexistent-drm-card"})
                if (root / "tmp/aroma-fm").exists():
                    raise RuntimeError("Startup failure left temporary recovery data behind")
    finally:
        report.write_text(json.dumps(results, indent=2) + "\n")
    if not results or not all(result["passed"] for result in results):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
