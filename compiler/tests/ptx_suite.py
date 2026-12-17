"""The `ptx` suite: compiler/back_ptx.ci, the device code of the gpu-cuda backend (box 11 unit 3).

compiler/tests/ptx.ci builds one module through main.compile and writes the PTX of its
kernels with back_ptx.ci (entries named cint_k_<name>); compiler/tests/ptx_host.c runs it
over every kernel case of conformance/kernel/ and every source of compiler/tests/ptx/ (the
forms and refusals those cases miss), in one process per configuration. A case passes when:

  - its outcome is the one ptx_cases.txt lists: `ptx`, written PTX; `unsupported <cap>`,
    refused with that capability of back_ptx.ci's table (BACK-05); or `stopped`, a
    compile error the case is about;
  - its PTX equals compiler/tests/golden/<name>.ptx byte for byte where ptx_cases.txt
    marks the case `golden`, and is the same on every configuration (BACK-02);
  - when a ptxas is found (CINT_PTXAS, else `ptxas` on PATH), each written module
    assembles with no diagnostic for every target: sm_52, the modules' `.target`, when that
    ptxas generates code for it, else the lowest sm_<n> its --gpu-name option lists (ptxas
    13.x lists none below sm_75), and the targets that CINT_PTXAS_TARGETS adds
    (space-separated, for example `sm_86` on the development machine);
  - when CINT_PTX_DEVICE is 1, in the unsanitized -O2 configurations, the driver loads each
    written module and finds each of its entries through rt/cint_cuda.c
    (compiler/tests/ptx_jit.c): the JIT step, which needs an NVIDIA GPU.

A fault inside the compiler (CINTC-10) or a sanitizer report fails the configuration.

Run `python compiler/tests/ptx_suite.py --torture --leg gcc --cint PATH --out DIR`
to compare the kernel and GT fixtures with sequential outcomes on both CPU paths
and all six CUDA schedules, with a device-buffer copy report for each schedule.
Use --stand-in for a driver simulation of the launches and data movement.
"""
import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
TESTS = ROOT / "compiler" / "tests"
GOLDEN = TESTS / "golden"
REQUIRES = ["compiler/back_ptx.ci", "compiler/tests/ptx.ci", "compiler/tests/ptx_host.c",
            "compiler/tests/ptx_cases.txt", "compiler/tests/ptx_jit.c"]
RECORDS = ("scan_5_Token", "parse_4_Node", "parse_5_Frame", "limits_12_CompilerDiag",
           "resolve_3_Sem", "resolve_3_Sym", "resolve_4_Name", "limits_4_Decl",
           "lowering_3_Sir", "lowering_7_SirFunc", "lowering_7_SirSlot", "lowering_6_LState",
           "back_x5Fc_4_PMod")


def cases() -> list:
    """(relative path, expected outcome, golden) for each line of ptx_cases.txt."""
    out = []
    for line in (TESTS / "ptx_cases.txt").read_text(encoding="ascii").splitlines():
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        golden = fields[-1] == "golden"
        if golden:
            fields = fields[:-1]
        out.append((fields[0], " ".join(fields[1:]), golden))
    return out


def prepare(_):
    listed = {rel for rel, _, _ in cases()}
    sources = [p for d in ("kernel", "gpu_ternary") for p in (ROOT / "conformance" / d).glob("*.ci")]
    sources.extend((TESTS / "ptx").glob("*.ci"))
    missing = sorted({p.relative_to(ROOT).as_posix() for p in sources} - listed)
    if missing:
        raise ValueError("ptx_cases.txt does not list: %s" % ", ".join(missing))
    return cases()


def ptxas_tool():
    given = os.environ.get("CINT_PTXAS")
    if given:
        return given
    return shutil.which("ptxas")


def baseline(tool) -> str:
    """sm_52, the modules' `.target` (BX11-02), when ptxas generates code for it; else the lowest
    sm_<n> that its --gpu-name option lists."""
    try:
        text = subprocess.run([tool, "--help"], capture_output=True, timeout=120).stdout.decode("utf-8", "replace")
    except (OSError, subprocess.SubprocessError):
        return "sm_52"
    m = re.search(r"--gpu-name.*?Allowed values for this option:(.*?)Default value", text, re.S)
    listed = sorted({int(n) for n in re.findall(r"\bsm_(\d+)(?=['\",.\s])", m.group(1))}) if m else []
    above = [n for n in listed if n >= 52]
    return "sm_52" if not above or above[0] == 52 else "sm_%d" % above[0]


def targets(tool) -> list:
    out = [baseline(tool)]
    for target in os.environ.get("CINT_PTXAS_TARGETS", "").split():
        if target not in out:
            out.append(target)
    return out


def jit(tc, work: pathlib.Path, paths: list, cc) -> tuple:
    """The device step: (the device line, {path: the jit line and its log}), or a failure."""
    try:
        objs = tc.compile([TESTS / "ptx_jit.c", ROOT / "rt" / "cint_cuda.c"], work, "ptx jit")
        exe = tc.link_exe(objs, work / "ptx-jit", "ptx jit")
    except cc.BuildError as e:
        return "build: %s" % " ".join(str(e).split())[:600], None
    env = dict(tc.env)
    env["CUDA_CACHE_DISABLE"] = "1"
    r = subprocess.run([str(exe), *map(str, paths)], cwd=work, env=env, capture_output=True, timeout=600)
    lines = r.stdout.decode("utf-8", "replace").splitlines()
    if r.returncode == 2 or not lines or not lines[0].startswith("device "):
        return "no device: %s" % " ".join(lines)[:400], None
    got, current = {}, None
    for line in lines[1:]:
        named = [str(path) for path in paths if line.startswith("jit %s " % path)]
        if named:
            current = named[0]
            got[current] = line[len("jit %s " % current):]
        elif current is not None:
            got[current] += " | " + line
    return lines[0], got


def run(tc, tools, work: pathlib.Path, emitted: dict, prepared, cc) -> tuple:
    import table_capacity_suite  # the record ids of the tables, as table_capacity.ci reads them
    total = len(prepared)
    c_file = work / "ptx.c"
    code, err = cc.run_seed(tools["seed"], ROOT / "compiler", "tests/ptx.ci", c_file)
    if code != 0 or cc.sanitizer_reports(err):
        return 0, total, ["seed: exit %d: %s" % (code, " ".join(err.split())[:400])]
    text = c_file.read_bytes()
    digest = hashlib.sha256(text).hexdigest()
    if b"\r" in text:
        return 0, total, ["emitted C holds a CR byte"]
    if emitted.setdefault("tests/ptx.ci", digest) != digest:
        return 0, total, ["emitted C differs from the first configuration's"]
    try:
        # table_capacity also names the wide value stack's record, which ptx.ci keeps local.
        assert table_capacity_suite.RECORDS[:len(RECORDS)] == RECORDS
        ids = table_capacity_suite.records(text.decode("ascii"))[:len(RECORDS)]
        objs = tc.compile([c_file, TESTS / "ptx_host.c"], work, "ptx")
        exe = tc.link_exe(objs + [tools["rt_obj"]], work / "ptx-host", "ptx")
    except (cc.BuildError, ValueError) as e:
        return 0, total, ["build: %s" % " ".join(str(e).split())[:600]]
    out_dir = work / "ptx-out"
    out_dir.mkdir(exist_ok=True)
    listing = work / "ptx.list"
    outputs = {rel: out_dir / (pathlib.Path(rel).stem + ".ptx") for rel, _, _ in prepared}
    for path in outputs.values():
        if path.exists():
            path.unlink()
    listing.write_bytes("".join("%s\t%s\n" % (ROOT / rel, outputs[rel]) for rel, _, _ in prepared)
                        .encode("utf-8"))
    env = dict(tc.env)
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=0"
    env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
    r = subprocess.run([str(exe), *ids, str(listing)], cwd=work, env=env, capture_output=True)
    stderr = r.stderr.decode("utf-8", "replace")
    if r.returncode != 0 or cc.sanitizer_reports(stderr):
        return 0, total, ["host exit %d: %s %s" % (r.returncode, " ".join(stderr.split())[:400],
                                                    r.stdout.decode("utf-8", "replace")[-400:])]
    got, current = {}, None
    for line in r.stdout.decode("utf-8", "replace").splitlines():
        if line.startswith("file "):
            current = pathlib.Path(line[5:]).resolve().relative_to(ROOT).as_posix()
        elif current is not None:
            got[current] = line
    tool = ptxas_tool()
    assemble = targets(tool) if tool else []
    passed, failures = 0, []
    device, loaded = None, None
    if os.environ.get("CINT_PTX_DEVICE") == "1" and tc.opt == "2" and not tc.sanitize:
        device, loaded = jit(tc, work, [outputs[rel] for rel, want, _ in prepared
                                        if want == "ptx" and outputs[rel].exists()], cc)
        if loaded is None:
            return 0, total, ["ptx jit: %s" % device]
    for rel, want, golden in prepared:
        line = got.get(rel, "no output")
        fields = line.split()
        problem = None
        if want == "ptx":
            if not fields or fields[0] != "ptx":
                problem = "want ptx, got %s" % line
        elif want == "stopped":
            if not fields or fields[0] != "stopped":
                problem = "want a compile error, got %s" % line
        elif not line.startswith(want + " ") and line != want:
            problem = "want %s, got %s" % (want, line)
        if problem is None and want == "ptx":
            data = outputs[rel].read_bytes()
            key = "ptx:" + rel
            if b"\r" in data:
                problem = "PTX holds a CR byte"
            elif emitted.setdefault(key, hashlib.sha256(data).hexdigest()) != hashlib.sha256(data).hexdigest():
                problem = "PTX differs from the first configuration's"
            elif golden and not (GOLDEN / (pathlib.Path(rel).stem + ".ptx")).is_file():
                problem = "no golden/%s.ptx" % pathlib.Path(rel).stem
            elif golden and data != (GOLDEN / (pathlib.Path(rel).stem + ".ptx")).read_bytes():
                problem = "PTX differs from golden/%s.ptx" % pathlib.Path(rel).stem
            else:
                refused = []
                for target in assemble:
                    a = subprocess.run([tool, "--gpu-name", target, "-o", os.devnull, str(outputs[rel])],
                                       capture_output=True)
                    if a.returncode != 0 or a.stdout or a.stderr:
                        refused.append("ptxas %s: exit %d: %s" % (target, a.returncode, " ".join(
                            (a.stdout + a.stderr).decode("utf-8", "replace").split())[:300]))
                if refused:
                    problem = "; ".join(refused)
            if problem is None and loaded is not None:
                result = loaded.get(str(outputs[rel]), "no jit line")
                if not result.isdigit():
                    problem = "jit: %s" % result[:600]
        if problem is None:
            passed += 1
        else:
            failures.append("%s: %s" % (rel, problem))
    print("ptx: ptxas %s" % ("%s for %s" % (tool, " ".join(assemble)) if tool else "not found; PTX not assembled"))
    if device is not None:
        print("ptx: %s; %d modules loaded" % (device, sum(1 for v in loaded.values() if v.isdigit())))
    return passed, total, failures


GT = ROOT / "conformance" / "gpu_ternary"
ORDERS = ("ascending", "descending", "permuted")


def frozen(gt):
    """Pin every entry, including multiple exports of a single source."""
    entries = sorted(gt.glob("*.expect"))
    digest = "".join("%s  %s\n" % (hashlib.sha256(f.read_bytes()).hexdigest(), f.name) for f in entries)
    if not entries or digest.encode("ascii") != (gt / "oracle.sha256").read_bytes():
        raise ValueError("GT expectation digest or inventory differs from oracle.sha256")
    programs = {"gpu_ternary/" + p.stem for p in gt.glob("*.ci")}
    names = ["gpu_ternary/" + p.stem.split(".")[0] for p in entries]
    if set(names) != programs:
        raise ValueError("GT program and expectation inventories differ")
    return names


def raw_bytes(cc, leg, work):
    """Typed kernels cannot construct noncanonical PT4 or invalid PT5 bytes."""
    subprocess.run([sys.executable, str(ROOT / "ref/tests/test_packed_trits.py"), "Storage"], check=True)
    tc = cc.Toolchain(leg, "2", "builtin", False)
    objs = tc.compile([ROOT / "rt/cint_rt.c", ROOT / "conformance/ternary/packed/bytes.c"],
                      work, "packed bytes")
    exe = tc.link_exe(objs, work / "bytes", "packed bytes")
    subprocess.run([str(exe)], cwd=work, env=tc.env, check=True)


def inventory():
    """Include compile errors in comparisons, counting device programs separately."""
    kernel = ROOT / "conformance" / "kernel"
    sources = {p.stem for p in kernel.glob("*.ci")}
    cases = sorted(kernel.glob("*.expect"))
    if not sources or sources != {p.stem for p in cases}:
        raise ValueError("kernel program and expectation inventories differ")
    stopped = {"kernel/" + p.stem for p in cases if "source compile-error" in p.read_text().splitlines()}
    stopped.update("gpu_ternary/" + p.stem.split(".")[0] for p in GT.glob("*.expect")
                   if "source compile-error" in p.read_text().splitlines())
    return frozen(GT) + ["kernel/" + p.stem for p in cases], stopped


def check_leg(report, entries, block, order, stand_in, stopped=frozenset()):
    outcome = report["outcome"]
    skipped = {item["case"] for item in outcome["not_compared"]["unsupported"]}
    expected = [case for case in entries if case not in skipped]
    if (not outcome["pass"] or outcome["conformance"]["cases"] != len(entries)
            or not skipped <= set(entries) - stopped
            or outcome["agreement"].get("compile_errors", 0) != len(stopped)
            or not expected or outcome["agreement"]["agree"] != len(expected)):
        raise ValueError("incomplete GT comparisons")
    if block is None:
        if skipped:
            raise ValueError("CPU executor refused a GT program")
    else:
        gpu = report["observations"]["gpu"]
        if (gpu["block"], gpu["order"]) != (block, order) or (
                report["identity"].get("cuda_driver") == "stand-in") != stand_in:
            raise ValueError("unexpected GPU schedule or driver")
        if not stand_in and not (isinstance(gpu["device"], dict) and gpu["device"].get("name")):
            raise ValueError("physical CUDA device was not identified")
        if outcome["device_programs"] != len(set(expected) - stopped):
            raise ValueError("missing GPU programs")
    return outcome["conformance"]["suite_sha256"]


def check_launches(gpu, tier, stand_in):
    """B-19a. The GT matrix must launch at the requested tier. A PTX array,
    an empty dispatch or the stand-in cannot establish physical MMA execution."""
    programs = gpu["programs"]
    if (gpu["requested_tier"] != (tier or "auto") or
            gpu["executed_programs"] != sum(bool(p["launches"]) for p in programs.values())):
        raise ValueError("inconsistent CUDA launch observations")
    for name, program in programs.items():
        if not re.fullmatch("[0-9a-f]{64}", program["build_sha256"]):
            raise ValueError("missing CUDA build digest for " + name)
        for row in program["launches"]:
            selected = row["selected_tier"]
            if (row["ptx_version"] != {52: "6.0", 61: "6.0", 80: "7.0"}.get(selected) or
                    row["block"] != gpu["block"] or not row["reason"] or
                    row["launches"] < 1 or not re.fullmatch("[0-9a-f]{64}", row["ptx_sha256"])):
                raise ValueError("invalid CUDA launch for " + name)
            for site in row["dot_sites"]:
                lowering = site["lowering"]
                if ((tier and selected != tier) or
                        (lowering == "mma" and (stand_in or selected != 80)) or
                        (lowering == "scalar") != (selected == 52)):
                    raise ValueError("unexpected CUDA dot lowering for " + name)
    check_projections(gpu, tier, stand_in)


def check_projections(gpu, tier, stand_in):
    """Require the positive-K paths as well as the zero and replay cases."""
    programs = gpu["programs"]
    block, order = gpu["block"], gpu["order"]
    for program in programs.values():
        for row in program["launches"]:
            axes = [row["items"]]
            if row["entry"].startswith("cint_mma_"):
                axes = [row["rows"], row["cols"]]
                if min(axes) <= 0 or axes[0] * axes[1] != row["items"]:
                    raise ValueError("invalid cooperative dimensions")
            schedule = {"extents": axes, "order": order}
            if order == "permuted":
                schedule["rotate"] = [extent // 2 for extent in axes]
            if schedule != row["schedule"]:
                raise ValueError("incorrect CUDA work assignment")

    def rows(case):
        return programs["gpu_ternary/" + case]["launches"]

    active = tier or max(row["selected_tier"] for row in rows("gt_mma"))
    tiled = active == 80 and not stand_in
    fast = tiled and block == 256 and order == "ascending"
    expected = "mma" if tiled else "dp4a" if active >= 61 else "scalar"

    def sites(case, items, inner, path, aligned=False):
        result = []
        for row in rows(case):
            if row["items"] != items or (inner is not None and row["inner"] != inner):
                continue
            for site in row["dot_sites"]:
                group = site["group"]
                if site["lowering"] != path:
                    raise ValueError("wrong projection path in " + case)
                if path == "mma":
                    name = "cint_mma_tile"
                    if fast and aligned:
                        name = {1: "cint_mma_fast_i8", 4: "cint_mma_fast_pt4", 5: "cint_mma_fast_pt5",
                                10: "cint_mma_fast_pt5x2"}[group]
                    if row["entry"] != name:
                        raise ValueError("wrong projection entry in " + case)
                result.append((group, site["result_bits"]))
        return sorted(result)

    required = [(g, bits) for g in (1, 4, 5) for bits in (32, 64)]
    if sites("gt_mma", 187, 37, expected) != required:
        raise ValueError("incomplete positive-K projection evidence")
    if sites("gt_mma", 16384, 64, expected, True) != [(1, 32), (4, 32)]:
        raise ValueError("missing aligned projection launches")
    # GT2-2: PT5x2 rows are group 10; the aligned tile crosses every PT5 digit.
    if (sites("gt2_mma", 187, 37, expected) != [(10, 32), (10, 64)] or
            sites("gt2_mma", 16384, 256, expected, True) != [(5, 32), (10, 32)]):
        raise ValueError("missing PT5 or PT5x2 projection launches")
    if (sites("gt_mma_limits", 9, 131072, expected) != [(1, 32)] or
            sites("gt_mma_limits", 1, 131073, expected) != [(1, 32), (1, 64)]):
        raise ValueError("missing overflow or cancellation launches")
    if sites("projections", 33, None, expected) != [(1, 32), (4, 32), (5, 64)]:
        raise ValueError("missing multi-store projection")
    fallback = "dp4a" if active >= 61 else "scalar"
    if (sites("gt_mma_fuel", 187, 65, fallback) != [(1, 32)] or
            (tiled and rows("gt_mma_fuel")[0]["reason"] != "fuel")):
        raise ValueError("missing fuel-limited scalar replay")


def torture(args, work):
    sys.path.insert(0, str(ROOT / "tools"))
    import cint_check as cc

    entries, stopped = inventory()
    raw_bytes(cc, args.leg, work)
    runs = [("cpu-c17", "T2", [], None, None), ("cpu-sir-interp", "T4", ["--interp"], None, None)]
    for block in ([args.block] if args.block else (32, 256)):
        for order in ([args.order] if args.order else ORDERS):
            tag = "%s-b%d-%s" % ("stand-in" if args.stand_in else "cuda", block, order)
            flags = ["--backend", "gpu-cuda", "--block", str(block), "--order", order]
            if args.tier:
                flags.extend(["--tier", str(args.tier)])
            if args.stand_in:
                flags.append("--stand-in")
            runs.append((tag, "T3", flags, block, order))

    suites = set()
    for tag, stage, flags, block, order in runs:
        receipt = args.out / (tag + ".json")
        cmd = [sys.executable, "tools/cint_check.py", "--leg", args.leg, "--opt", "0",
               "--helpers", "builtin", "--compiler", "b1", "--cint", str(args.cint),
               "--quick", "--only", "kernel/", "--only", "gpu_ternary/",
               "--required", "conformance/required/%s.txt" % stage,
               "--out", str(work / tag), "--emit-cache", str(work / "cache"),
               "--receipt", str(receipt), *flags]
        subprocess.run(cmd, cwd=ROOT, check=True, env=dict(os.environ, CINT_FAKE_ORDER="asc"))
        report = json.loads(receipt.read_bytes())
        suites.add(check_leg(report, entries, block, order, args.stand_in, stopped))
        if block is not None:
            if args.tier and (report["identity"].get("cuda_dot_tier") != args.tier or
                              report["observations"]["gpu"]["dot_tier"] != args.tier):
                raise ValueError("CUDA dot profile differs")
            check_launches(report["observations"]["gpu"], args.tier, args.stand_in)
            storage = [sys.executable, str(ROOT / "rt/tests/test_cuda_storage.py"),
                       "--leg", args.leg, "--cint", str(args.cint), "--block", str(block), "--order", order]
            result = subprocess.check_output(storage + (["--stand-in"] if args.stand_in else []), cwd=ROOT)
            copies = json.loads(result)
            if copies["dispatches"] != 40 or copies["swaps"] != 40 or any(
                    copies[key] for key in ("program_h2d", "program_d2h", "program_d2d", "fault_readback")):
                raise ValueError("device publication or transfer counts differ")
            (args.out / (tag + "-copies.json")).write_bytes(result)
    if len(suites) != 1 or (entries, stopped) != inventory():
        raise ValueError("GT suite changed during torture run")
    print("PASS GT: %d records, %d schedules (%s), suite %s" % (
        len(entries), len(runs) - 2, "stand-in" if args.stand_in else "CUDA device", suites.pop()))


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="GT CPU and GPU order invariance")
    ap.add_argument("--torture", action="store_true", required=True)
    ap.add_argument("--leg", choices=("gcc", "clang", "msvc"), required=True)
    ap.add_argument("--cint", type=pathlib.Path, required=True, help="B1 compiler built from this tree")
    ap.add_argument("--out", type=pathlib.Path, required=True, help="receipt directory outside the repository")
    ap.add_argument("--block", type=int, choices=(32, 256))
    ap.add_argument("--order", choices=ORDERS)
    ap.add_argument("--tier", type=int, choices=(52, 61, 80), help="pin the CUDA dot profile")
    ap.add_argument("--stand-in", action="store_true", help="use cuda_fake instead of the physical device")
    ns = ap.parse_args()
    ns.out, ns.cint = ns.out.resolve(), ns.cint.resolve()
    if ns.out == ROOT or ROOT in ns.out.parents:
        ap.error("--out must be outside the repository")
    ns.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ns.out, prefix="build-") as tmp:
        torture(ns, pathlib.Path(tmp))
