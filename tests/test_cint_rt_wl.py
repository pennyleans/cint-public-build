"""The wl/1 Wayland service rows of rt/cint_wl.c and the output-only damage-rectangle SHA-256
recording and replay of wl/1.present in rt/cint_rec_host.c (OQ-516 B; SPEC-03 H-7, H-8a, H-17;
SPEC-07 SEC-OS-10).

Builds rt/tests/test_wl_record.c with rt/cint_rt.c, rt/cint_state.c and rt/cint_rec.c across each
compiler leg on this host (gcc and clang on Linux; apple-clang on macOS; msvc on Windows) at -O0
and -O2 in both helper modes (and with sanitizers when INTOS_SANITIZE=1), without linking
libwayland-client and without requiring a Wayland display.
"""
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import cint_check as cc  # noqa: E402


def legs():
    if os.name == "nt":
        return ["msvc"]
    if sys.platform == "darwin":
        return ["apple-clang"]
    return [leg for leg in ("gcc", "clang") if shutil.which(leg)]


class WlRuntimeRecordTests(unittest.TestCase):
    def test_wl_service_and_present_recording(self):
        found = legs()
        if not found:
            self.skipTest("no C compiler leg on this host")
        root = cc.build_root() / "rt-wl"
        root.mkdir(parents=True, exist_ok=True)
        sanitize = os.environ.get("INTOS_SANITIZE") == "1"
        env = dict(os.environ)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("NIRI_SOCKET", None)
        env.pop("HYPRLAND_INSTANCE_SIGNATURE", None)
        with tempfile.TemporaryDirectory(prefix="wl-", dir=root) as tmp:
            work = pathlib.Path(tmp)
            for leg in found:
                for opt in ("0", "2"):
                    for helpers in ("portable", "builtin"):
                        name = "%s-O%s-%s" % (leg, opt, helpers)
                        with self.subTest(build=name):
                            out = work / name
                            out.mkdir()
                            tc = cc.Toolchain(leg, opt, helpers, sanitize and leg in ("gcc", "clang"))
                            objs = tc.compile(
                                [ROOT / "rt" / f for f in ("cint_rt.c", "cint_state.c", "cint_rec.c",
                                                           "tests/test_wl_record.c")],
                                out,
                                name,
                            )
                            exe = tc.link_exe(objs, out / "test_wl_record", name)
                            run = subprocess.run([str(exe)], env=env, capture_output=True, timeout=120)
                            self.assertEqual(run.returncode, 0, run.stderr.decode("utf-8", "replace"))
                            self.assertEqual(run.stderr, b"")
                            self.assertIn(b"helper mode: " + helpers.encode("ascii"), run.stdout)
                            self.assertIn(b"failed 0", run.stdout)


if __name__ == "__main__":
    unittest.main()
