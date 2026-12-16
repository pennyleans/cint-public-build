"""B-20 through B-21a. Write a JSON report for the 40-step device run."""

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(RT.parent / "tools"))
import cint_check as cc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cint", type=Path, required=True)
    parser.add_argument("--leg", choices=("gcc", "clang", "msvc"), default="gcc")
    parser.add_argument("--block", type=int, choices=(32, 256), default=256)
    parser.add_argument("--order", choices=("ascending", "descending", "permuted"), default="ascending")
    parser.add_argument("--stand-in", action="store_true")
    parser.add_argument("--ubsan", action="store_true")
    args = parser.parse_args()
    if args.ubsan and args.leg == "msvc":
        parser.error("--ubsan needs gcc or clang")
    with tempfile.TemporaryDirectory(prefix="cint-storage-") as tmp:
        work = Path(tmp)
        shutil.copyfile(RT / "tests" / "storage.ci", work / "storage.ci")
        subprocess.run([args.cint.resolve(), "emit-c", "--root", ".", "--out", "out", "storage.ci"],
                       cwd=work, check=True, stdout=subprocess.DEVNULL)
        stage = work / (work / "out" / "MANIFEST.ref").read_text().split()[0]
        tc = cc.Toolchain(args.leg, "0", "builtin", False)
        flags = ["-fsanitize=undefined", "-fno-sanitize-recover=all"] if args.ubsan else []
        tc.flags.extend(flags)
        defines = ["CINT_GPU_CUDA", "CINT_CUDA_BLOCK=%du" % args.block]
        if args.order != "ascending":
            defines.append("CINT_CUDA_DIAGNOSTIC_ORDER=%d" % (1 if args.order == "descending" else 2))
        driver = []
        if args.stand_in:
            objs = tc.compile(cc.STAND_IN_SOURCES, work, "stand-in driver", ["CINT_FAKE_PTX"])
            driver.append(str(tc.link_shared(objs, work / "cuda-stand-in", "stand-in driver", flags)))
            tc.env["CINT_CUDA_DRIVER"] = driver[0]
            tc.env["CINT_FAKE_ORDER"] = "asc"
            defines.append("CINT_CUDA_TESTING")
        sources = [RT / "cint_rt.c", RT / "cint_state.c", RT / "cint_rec.c", *cc.CUDA_SOURCES,
                   RT / "tests/test_cuda_storage.c", stage / "storage.c", stage / "cint-program.c"]
        objs = tc.compile(sources, work, "storage", defines)
        exe = tc.link_exe(objs, work / "test_cuda_storage", "storage", flags)
        subprocess.run([str(exe), *driver], cwd=work, env=tc.env, check=True)


if __name__ == "__main__":
    main()
