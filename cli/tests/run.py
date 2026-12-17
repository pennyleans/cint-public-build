"""task 2.12 run/channel/status/receipt checks; run on each leg after bootstrap."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import unittest

import parity

ROOT = pathlib.Path(__file__).resolve().parents[2]
CONFIG = None

# What cli/tests/fixtures/extern_host.c prints against a library built from
# compiler/tests/golden/externs.ci (test_build_lib_externs): each export's status and result,
# the fault of a host refusal (host.error.pull, status CINT_BUSY 3) and of a result outside
# the declared type (host.result.pull), the host's own output, two refused tables, and the
# fault of an unresolved call (host.call) when no descriptor is passed.
EXTERN_HOST_STDOUT = (b"imports 5 modules 1\n"
                      b"total 5: 0 24\n"
                      b"pulled 4: 0 41\n"
                      b"pulled 0: 0 -1\n"
                      b"pulled -1: 1\n"
                      b"fault 10 host.error.pull 3\n"
                      b"pulled -2: 1\n"
                      b"fault 10 host.result.pull\n"
                      b"put done\n"
                      b"sync\n"
                      b"flush: 0 pulls 4\n"
                      b"short table: 2\n"
                      b"other class: 2\n"
                      b"no imports: 0\n"
                      b"unresolved total: 1\n"
                      b"fault 10 host.call\n")


def canonical(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=True,
                      separators=(",", ":")).encode("ascii")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def sir17_revision(path, sir):
    """SPEC-09 SIR-17 and SPEC-01 IM-157, assembled here from the canonical SIR text of a
    one-module program (the compiler's `.sites` output): the `sites` line and each
    ` @<path>:<line>:<column>` removed, then the domain string, profile, runtime contract
    version, module count, path and encoded SIR, hashed with SHA-256."""
    lines = sir.split(b"\n")
    if len(lines) < 2 or not lines[1].startswith(b"sites "):
        raise ValueError("no sites line")
    del lines[1]
    encoded = b"\n".join(re.sub(rb"(#[0-9]+) @[^ ]+:[0-9]+:[0-9]+$", rb"\1", line) for line in lines)
    text = lambda value: struct.pack("<I", len(value)) + value
    data = (text(b"cint-core-1/revision/v1") + text(b"cint-core-1") + text(b"cint-rt-3") + struct.pack("<I", 1) +
            text(path.encode("utf-8")) + struct.pack("<Q", len(encoded)) + encoded)
    return hashlib.sha256(data).hexdigest()


def reference_fuel(root, relative):
    """The `fuel-consumed` line of `python -m cint_ref run` for the module, as a string."""
    result = subprocess.run([sys.executable, "-m", "cint_ref", "run", "--path", relative, str(root / relative)],
                            cwd=ROOT / "ref", env=dict(os.environ, PYTHONPATH=str(ROOT / "ref")),
                            capture_output=True, check=False, timeout=120)
    for line in result.stdout.decode("ascii", "replace").splitlines():
        if line.startswith("fuel-consumed "):
            return line.split(" ", 1)[1]
    raise RuntimeError("cint_ref gave no fuel-consumed line for %s: %r" % (relative, result.stderr[-400:]))


def toolchain(path):
    data = path.read_bytes()
    if not data.startswith(b"cint-toolchain-1\n"):
        raise ValueError("toolchain must start with its 16 byte LF header")
    rows = [line.split(" ", 1) for line in data.decode("utf-8").splitlines()[1:]
            if " " in line]
    return rows


class RunTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.exe = CONFIG.exe.resolve()
        cls.out = CONFIG.run_out
        cls.rows = toolchain(cls.exe.with_name("cint.toolchain"))
        cls.values = dict(cls.rows)
        cls.env = os.environ.copy()
        for key, value in cls.rows:
            if key == "env":
                name, text = value.split("=", 1)
                cls.env[name] = text
        cls.serial = 0
        helper = cls.out / ("fake host.exe" if os.name == "nt" else "fake host")
        flags = [value for key, value in cls.rows if key == "flag"]
        command = [cls.values["cc"], *flags,
                   str(ROOT / "cli/tests/fixtures/fake_host.c")]
        if CONFIG.leg == "msvc":
            command += ["/Fe" + str(helper), "/Fo" + str(cls.out / "fake_host.obj")]
        else:
            command += ["-o", str(helper)]
        build = subprocess.run(command, cwd=cls.out, env=cls.env, capture_output=True,
                               check=False, timeout=60)
        (cls.out / "fixture-build.stdout").write_bytes(build.stdout)
        (cls.out / "fixture-build.stderr").write_bytes(build.stderr)
        if build.returncode != 0:
            raise RuntimeError("fake host fixture build failed: " +
                               (build.stdout + build.stderr).decode("utf-8", "replace"))
        cls.helper = helper
        unit = cls.out / ("cli_unit.exe" if os.name == "nt" else "cli_unit")
        build_dir = pathlib.Path(cls.values["runtime_object"]).parent.parent
        suffix = ".obj" if CONFIG.leg == "msvc" else ".o"
        objects = [build_dir / "s1" / ("main" + suffix)] + [
            build_dir / "rt" / (name + suffix) for name in ("cint_rt", "cint_bridge", "cint_build")]
        macro = ('/D' if CONFIG.leg == "msvc" else '-D') + 'CINT_COMPILER_SOURCE_IDENTITY="' + sha(
            pathlib.Path(cls.values["compiler_sources"]).read_bytes()) + '"'
        include = ("/I" if CONFIG.leg == "msvc" else "-I") + cls.values["include"]
        proc = "cint_proc_win.c" if CONFIG.leg == "msvc" else "cint_proc_posix.c"
        command = [cls.values["cc"], *flags, macro, include,
                   str(ROOT / "cli/tests/fixtures/cli_unit.c"), str(ROOT / "cli" / proc),
                   *map(str, objects)]
        if CONFIG.leg == "msvc":
            command += ["/Fe" + str(unit), "/Fo" + str(cls.out) + os.sep]
        else:
            command += ["-o", str(unit)]
        build = subprocess.run(command, cwd=cls.out, env=cls.env, capture_output=True,
                               check=False, timeout=90)
        (cls.out / "unit-build.stdout").write_bytes(build.stdout)
        (cls.out / "unit-build.stderr").write_bytes(build.stderr)
        if build.returncode != 0:
            raise RuntimeError("cli unit fixture build failed: " +
                               (build.stdout + build.stderr).decode("utf-8", "replace"))
        cls.unit = unit

    def invoke(self, args, *, tc=None, env=None, input_bytes=None, cache=None):
        type(self).serial += 1
        name = "%03d-%s" % (self.serial, self._testMethodName)
        options = ["--cache", str(cache or self.out / "cache")]
        if tc is not None:
            options += ["--toolchain", str(tc)]
        command = [str(self.exe), "run", *options, *map(str, args)]
        # An empty stdin unless the test gives one: a run with no --grant hands the program
        # cint's stdin (RT-OQ-80), which reads as end of file here.
        result = subprocess.run(command, cwd=ROOT, env=env or self.env,
                                input=b"" if input_bytes is None else input_bytes, capture_output=True,
                                check=False, timeout=120)
        (self.out / (name + ".stdout")).write_bytes(result.stdout)
        (self.out / (name + ".stderr")).write_bytes(result.stderr)
        (self.out / (name + ".json")).write_bytes(canonical({
            "command": command, "exit_status": result.returncode,
            "stdout_sha256": sha(result.stdout), "stderr_sha256": sha(result.stderr)}) + b"\n")
        return result

    def clone_toolchain(self, cc, name="custom.toolchain", overrides=None):
        path = self.out / name
        changes = {"cc": str(cc), **(overrides or {})}
        rows = [(key, str(changes.get(key, value))) for key, value in self.rows]
        path.write_bytes(("cint-toolchain-1\n" + "".join(
            "%s %s\n" % row for row in rows)).encode("utf-8"))
        return path

    def one_json(self, result, schema, status):
        self.assertEqual(result.returncode, status, result.stderr)
        lines = result.stderr.splitlines()
        self.assertEqual(len(lines), 1, result.stderr)
        record = json.loads(lines[0])
        self.assertEqual(record["schema"], schema)
        self.assertNotIn(b"receipt:", result.stderr)
        return record

    def tool_error(self, result, status):
        record = self.one_json(result, "CINT-TOOL-1", status)
        self.assertEqual(record["exit_status"], status)
        self.assertEqual(record["category"], {4: "usage", 5: "environment", 7: "internal"}[status])
        self.assertIsInstance(record["message"], str)
        self.assertTrue(record["message"])
        return record

    def check_receipt(self, path, stdout, status, source, module, fuel="1"):
        raw = path.read_bytes()
        receipt = json.loads(raw)
        self.assertEqual(raw, canonical(receipt) + b"\n")
        identity = receipt["identity"]
        outcome = receipt["outcome"]
        self.assertEqual(identity["schema"], "cint-receipt-1/run")
        self.assertEqual(identity["kind"], "run")
        self.assertEqual(identity["identities"], {"build": None, "execution": None,
                         "meaning": None, "revision": None, "source_map": None})
        self.assertEqual(identity["source"]["files"][module], sha(source.read_bytes()))
        self.assertEqual(identity["method"], {"depth_limit": 256, "frame_arena_bytes": 16777216,
                         "fuel_budget": "none", "fuel_model": "fuel-v1", "grants": [], "stdin": "null"})
        self.assertEqual(outcome["exit_status"], status)
        self.assertEqual(outcome["fuel_consumed"], fuel)
        self.assertEqual(outcome["stdout"], {"bytes": len(stdout), "sha256": sha(stdout)})
        self.assertEqual(receipt["observations"]["receipt_identity_sha256"],
                         sha(canonical({"identity": identity, "outcome": outcome})))
        for key, value in self.rows:
            if key == "runtime_source":
                path_ = pathlib.Path(value)
                self.assertEqual(identity["runtime"]["files"][path_.name], sha(path_.read_bytes()))
        archive = pathlib.Path(self.values["compiler_sources"]).read_bytes()
        self.assertEqual(identity["tool"]["compiler_source_identity"], sha(archive))
        self.assertTrue(archive.startswith(b"CISRC001"))
        at = 8
        count, = struct.unpack_from("<I", archive, at)
        at += 4
        paths = []
        for _ in range(count):
            size, = struct.unpack_from("<H", archive, at)
            at += 2
            relative = archive[at:at + size].decode("utf-8")
            at += size
            content_size, = struct.unpack_from("<Q", archive, at)
            at += 8
            digest = archive[at:at + 32]
            at += 32
            content = (ROOT / relative).read_bytes()
            self.assertEqual(content_size, len(content))
            self.assertEqual(digest, hashlib.sha256(content).digest())
            paths.append(relative)
        self.assertEqual(at, len(archive))
        self.assertEqual(paths, sorted(set(paths), key=lambda value: value.encode("utf-8")))
        self.assertIn("compiler/main.ci", paths)
        generated = identity["generated"]
        if generated is not None:
            cachedir = pathlib.Path(receipt["observations"]["cache"])
            reference = (cachedir / "out/MANIFEST.ref").read_text().split(" ", 1)[0]
            stage = cachedir / reference
            manifest = stage / "MANIFEST"
            self.assertEqual(generated["manifest"], sha(manifest.read_bytes()))
            for relative, digest in generated["files"].items():
                self.assertEqual(digest, sha((stage / relative).read_bytes()))
        executables = receipt["observations"]["executables"]
        self.assertEqual(executables["cint"], sha(self.exe.read_bytes()))
        self.assertEqual(executables["runtime"], sha(pathlib.Path(self.values["runtime_object"]).read_bytes()))
        if status in (0, 1):
            program = pathlib.Path(receipt["observations"]["cache"]) / "bin" / (
                "program.exe" if CONFIG.leg == "msvc" else "program")
            self.assertEqual(executables["program"], sha(program.read_bytes()))
        return receipt

    def test_simd_toolchain_and_receipt_identity(self):
        body = self.values.get("simd")
        options = ["--simd", body] if body else []
        for name in ("cint.toolchain", "cint-bootstrap.toolchain"):
            tc = self.exe.with_name(name)
            rows = toolchain(tc)
            self.assertEqual([v for k, v in rows if k == "simd"], [body] if body else [])
            prefix = "/D" if CONFIG.leg == "msvc" else "-D"
            self.assertEqual([v for k, v in rows if k == "flag" and "CINT_SIMD_BODY_" in v],
                             [prefix + "CINT_SIMD_BODY_" + body.upper()] if body else [])
            receipt = self.out / (name + ".json")
            r = self.invoke([*options, "--receipt", receipt, "examples/hello.ci"], tc=tc)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout, (ROOT / "examples/hello.stdout").read_bytes())
            runtime = self.receipt_of(receipt, "run")["identity"]["runtime"]
            self.assertEqual("simd" in runtime, body is not None)
            self.assertEqual(runtime.get("simd"), body)
            self.assertIn("cint_simd.h", runtime["files"])
        bootstrap = json.loads(self.exe.with_name("bootstrap.json").read_bytes())
        self.assertEqual("simd" in bootstrap["identity"], body is not None)
        self.assertEqual(bootstrap["identity"].get("simd"), body)
        self.assertEqual(bootstrap["identity_sha256"],
                         sha(canonical({k: bootstrap[k] for k in ("identity", "outcome")})))

    def test_simd_rejects_missing_or_conflicting_selection(self):
        body = self.values.get("simd")
        other = "portable" if body != "portable" else "sse2"
        args = ["--json", "examples/hello.ci"]
        self.tool_error(self.invoke(["--simd", "native", *args]), 4)
        self.tool_error(self.invoke(["--simd", other, "--simd", other, *args]), 4)
        self.tool_error(self.invoke(["--simd", other, *args]), 5)
        tc = self.out / "simd-mismatch.toolchain"
        clean = [(k, v) for k, v in self.rows if k != "simd" and "CINT_SIMD_BODY_" not in v]
        flag = ("/D" if CONFIG.leg == "msvc" else "-D") + "CINT_SIMD_BODY_" + other.upper()
        altered = [clean + [("simd", "native")], clean + [("simd", other)], clean + [("flag", flag)],
                   clean + [("simd", other), ("flag", flag)],
                   self.rows + [("simd", other), ("simd", other)], self.rows + [("flag", flag)]]
        if body:
            altered.append(clean)
        for rows in altered:
            tc.write_bytes(("cint-toolchain-1\n" + "".join(f"{k} {v}\n" for k, v in rows)).encode())
            self.tool_error(self.invoke(args, tc=tc), 5)

    def test_simd_checks_actual_program_and_library_objects(self):
        body = self.values.get("simd")
        obj = self.out / "wrong-runtime.o"
        for key, options in (("runtime_object", []), ("runtime_library_object", ["--lib"])):
            raw = pathlib.Path(self.values[key]).read_bytes()
            if body:
                raw = raw.replace(b"cint-simd-body-1:", b"cint-simd-body-0:")
            else:
                raw += b"cint-simd-body-1:sse2\0"
            obj.write_bytes(raw)
            tc = self.clone_toolchain(self.values["cc"], overrides={key: obj})
            result = self.command("build", ["--json", *options, "examples/hello.ci"], tc=tc)
            self.assertIn("SIMD body mismatch", self.tool_error(result, 5)["message"])

    def test_hello_no_implicit_receipt(self):
        cwd = self.out / "no implicit receipt"
        cwd.mkdir(exist_ok=True)
        before = set(cwd.rglob("*"))
        result = subprocess.run([str(self.exe), "run", "--cache", str(self.out / "cache"),
                                 str(ROOT / "examples/hello.ci")], cwd=cwd, env=self.env,
                                capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.assertEqual(len(result.stdout), 23)
        self.assertEqual(result.stderr, b"")
        self.assertEqual(set(cwd.rglob("*")), before)

    def test_hello_through_symlink(self):
        """Launched through a symlink in another directory, cint still finds cint.toolchain and lib/
        beside the real executable (macOS took the launch path from _NSGetExecutablePath)."""
        with tempfile.TemporaryDirectory(prefix="cint-symlink-") as temp:
            link = pathlib.Path(temp) / self.exe.name
            try:
                os.symlink(self.exe, link)
            except OSError as error:
                if os.name == "nt":
                    self.skipTest("symlinks are unavailable here: %s" % error)
                raise
            result = subprocess.run([str(link), "run", "--cache", str(self.out / "cache"),
                                     str(ROOT / "examples/hello.ci")], cwd=temp, env=self.env,
                                    capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.assertEqual(result.stderr, b"")

    def test_hello_human_receipt(self):
        receipt = self.out / "hello human.json"
        result = self.invoke(["--receipt", receipt, "examples/hello.ci"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.assertEqual(result.stderr, ("receipt: %s\n" % receipt).encode("utf-8"))
        self.check_receipt(receipt, result.stdout, 0, ROOT / "examples/hello.ci", "hello.ci")

    def test_hello_json_receipt(self):
        receipt = self.out / "hello json.json"
        result = self.invoke(["--json", "--receipt", receipt, "examples/hello.ci"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.assertEqual(result.stderr, b"")
        self.check_receipt(receipt, result.stdout, 0, ROOT / "examples/hello.ci", "hello.ci")

    def git_command(self, directory, *arguments):
        executable = shutil.which("git", path=self.env.get("PATH"))
        if executable is None:
            self.skipTest("git is unavailable for repository metadata fixtures")
        type(self).serial += 1
        name = "%03d-%s-git" % (self.serial, self._testMethodName)
        command = [str(pathlib.Path(executable).resolve()), "-C", str(directory), *arguments]
        result = subprocess.run(command, env=self.env, capture_output=True, check=False, timeout=30)
        (self.out / (name + ".stdout")).write_bytes(result.stdout)
        (self.out / (name + ".stderr")).write_bytes(result.stderr)
        (self.out / (name + ".json")).write_bytes(canonical({"command": command,
                                                            "exit_status": result.returncode}) + b"\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def source_repository(self):
        directory = self.out / (self._testMethodName + "-repo")
        directory.mkdir()
        source = directory / "hello.ci"
        source.write_bytes((ROOT / "examples/hello.ci").read_bytes())
        self.git_command(directory, "init", "-q")
        self.git_command(directory, "config", "core.autocrlf", "false")
        self.git_command(directory, "add", "-f", "hello.ci")
        self.git_command(directory, "-c", "user.name=cli test", "-c", "user.email=cli-test@example.invalid",
                         "-c", "commit.gpgsign=false", "commit", "-qm", "source fixture")
        revision = self.git_command(directory, "rev-parse", "--verify", "HEAD").decode("ascii")
        return directory, source, revision

    def test_receipt_source_git_clean_dirty_untracked(self):
        directory, source, revision = self.source_repository()
        original = source.read_bytes()
        # dirty covers the compiled source only (D-19 as amended by the M1 review): an unrelated
        # untracked file, such as a receipt written into the tree, leaves it false.
        for state in ("clean", "unrelated", "dirty", "untracked"):
            with self.subTest(state=state):
                if state == "unrelated":
                    (directory / "run-receipt.json").write_bytes(b"{}\n")
                elif state == "dirty":
                    source.write_bytes(original + b"\n")
                elif state == "untracked":
                    source.write_bytes(original)
                    source = directory / "untracked.ci"
                    source.write_bytes(original)
                dirty = bool(self.git_command(directory, "status", "--porcelain=v1", "--untracked-files=normal",
                                              "--", source.name))
                self.assertEqual(dirty, state not in ("clean", "unrelated"))
                receipt = self.out / ("source-%s.json" % state)
                result = self.invoke(["--json", "--receipt", receipt, "--root", directory, source.name])
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
                self.assertEqual(result.stderr, b"")
                record = self.check_receipt(receipt, result.stdout, 0, source, source.name)
                self.assertEqual(record["identity"]["source"]["revision"], revision)
                self.assertEqual(record["identity"]["source"]["dirty"], dirty)

    def test_receipt_source_outside_git(self):
        directory = self.out / "outside_git"
        directory.mkdir()
        source = directory / "hello.ci"
        source.write_bytes((ROOT / "examples/hello.ci").read_bytes())
        receipt = self.out / "outside-git.json"
        result = self.invoke(["--json", "--receipt", receipt, "--root", directory, source.name])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.assertEqual(result.stderr, b"")
        record = self.check_receipt(receipt, result.stdout, 0, source, source.name)
        self.assertIsNone(record["identity"]["source"]["revision"])
        self.assertIsNone(record["identity"]["source"]["dirty"])

    def test_receipt_source_missing_git_continues(self):
        directory, source, _ = self.source_repository()
        missing_path = self.out / "empty_path"
        missing_path.mkdir()
        tc = self.clone_toolchain(self.helper, "missing_git.toolchain")
        with tc.open("ab") as stream:
            stream.write(("env PATH=%s\n" % missing_path).encode("utf-8"))
        receipt = self.out / "missing-git.json"
        env = dict(self.env, CINT_TEST_MODE="stdin", PATH=str(missing_path))
        result = self.invoke(["--json", "--receipt", receipt, "--root", directory, source.name],
                             tc=tc, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"stdin:null\n")
        self.assertEqual(result.stderr, b"")
        record = self.check_receipt(receipt, result.stdout, 0, source, source.name, fuel="0")
        self.assertIsNone(record["identity"]["source"]["revision"])
        self.assertIsNone(record["identity"]["source"]["dirty"])

    def generated_sir(self, receipt):
        """The module's canonical SIR text (`<P>.sites`) of the run's committed output set."""
        record = json.loads(receipt.read_bytes())
        cachedir = pathlib.Path(record["observations"]["cache"])
        stage = cachedir / (cachedir / "out/MANIFEST.ref").read_text().split(" ", 1)[0]
        names = [name for name in record["identity"]["generated"]["files"]
                 if name.endswith(".sites") and name != "cint-program.sites"]
        self.assertEqual(len(names), 1, names)
        return (stage / names[0]).read_bytes()

    def frozen_fault(self, relative, stdout):
        source = ROOT / "conformance" / relative
        fields = {}
        operands = []
        for line in source.with_suffix(".expect").read_text().splitlines():
            key, _, value = line.partition(" ")
            if key == "fault.operand":
                tag, number = value.split(" ", 1)
                operands.append({"t": tag, "v": number})
            else:
                fields[key] = value
        self.assertEqual(len(stdout), int(fields["stdout-bytes"]))
        self.assertEqual(sha(stdout), fields["stdout-sha256"])
        receipt = self.out / (source.stem + ".json")
        result = self.invoke(["--json", "--root", ROOT / "conformance", "--receipt", receipt, relative])
        self.assertEqual(result.stdout, stdout)
        fault = self.one_json(result, "CINT-FAULT-1", 1)
        self.assertEqual(fault.pop("noncanonical", None), {"fuel_consumed": fields["fuel-consumed"]})
        path, line, column = fields["fault.position"].rsplit(":", 2)
        expected = {"code": fields["fault.code"], "operation": fields["fault.operation"],
                    "file": path, "line": int(line), "column": int(column), "operands": operands,
                    "exact": {"t": "Z", "v": fields["fault.exact"]},
                    "limit": dict(zip(("t", "v"), fields["fault.limit"].split(" ", 1))),
                    "address": None, "stack": [], "revision": fault["revision"],
                    "schema": "CINT-FAULT-1", "severity": "fault", "source_map": None}
        self.assertEqual(fault, expected)
        record = self.check_receipt(receipt, stdout, 1, source, relative, fuel=fields["fuel-consumed"])
        self.assertEqual(record["outcome"]["fault"], fault)
        self.assertEqual(fault["revision"], sir17_revision(relative, self.generated_sir(receipt)))
        human = self.invoke(["--root", ROOT / "conformance", relative])
        self.assertEqual(human.returncode, 1, human.stderr)
        self.assertEqual(human.stdout, stdout)
        self.assertIn(b"fault[E_OVERFLOW]", human.stderr)
        self.assertIn(fields["fault.position"].encode(), human.stderr)
        for operand in operands:
            self.assertIn(("operand: %s %s" % (operand["t"], operand["v"])).encode(), human.stderr)
        self.assertIn(("exact:   %s" % fields["fault.exact"]).encode(), human.stderr)
        self.assertIn(("limit:   %s" % fields["fault.limit"]).encode(), human.stderr)
        self.assertNotIn(b"receipt:", human.stderr)
        self.assertIn(("= revision: %s" % fault["revision"]).encode(), human.stderr)
        self.assertIn(("= fuel-consumed: %s " % fields["fuel-consumed"]).encode(), human.stderr)

    def test_print_then_fault(self):
        self.frozen_fault("control/print_no_newline_then_fault.ci", b"partial: big=9223372036854775807")

    def test_hole_fault_partial(self):
        self.frozen_fault("control/print_hole_fault_partial.ci", b"start ")

    def test_example_overflow(self):
        result = self.invoke(["--json", "examples/hello_overflow.ci"])
        self.assertEqual(result.stdout, b"counting past the largest I64\nbig=9223372036854775807\n")
        fault = self.one_json(result, "CINT-FAULT-1", 1)
        self.assertEqual(fault["noncanonical"], {"fuel_consumed": reference_fuel(ROOT, "examples/hello_overflow.ci")})
        self.assertEqual((fault["code"], fault["operation"], fault["line"], fault["column"]),
                         ("E_OVERFLOW", "add.checked.i64", 4, 16))
        self.assertEqual(fault["exact"], {"t": "Z", "v": "9223372036854775808"})

    def test_usage_json(self):
        for arguments in (["--json"], ["--json", "--bogus"],
                          ["--json", "--receipt"], ["--json", "a.ci", "b.ci"]):
            with self.subTest(arguments=arguments):
                result = self.invoke(arguments)
                self.assertEqual(result.stdout, b"")
                self.tool_error(result, 4)

    def test_environment_escaped_path(self):
        hostile = 'missing "quote"\\tab\tline\n.ci'
        result = self.invoke(["--json", "--root", self.out, hostile])
        self.assertEqual(result.stdout, b"")
        record = self.tool_error(result, 5)
        self.assertIn("missing", record["message"])
        self.assertIn(b"\\\"", result.stderr)
        self.assertIn(b"\\t", result.stderr)
        self.assertIn(b"\\n", result.stderr)

    def test_missing_host_compiler(self):
        tc = self.clone_toolchain(self.out / "missing compiler.exe")
        result = self.invoke(["--json", "examples/hello.ci"], tc=tc)
        self.assertEqual(result.stdout, b"")
        record = self.tool_error(result, 5)
        self.assertEqual(record["tool"], str(self.out / "missing compiler.exe"))

    def test_toolchain_archive_mismatch_is_environment_error(self):
        archive = self.out / "tampered.cisrc"
        data = bytearray(pathlib.Path(self.values["compiler_sources"]).read_bytes())
        data[-1] ^= 1
        archive.write_bytes(data)
        tc = self.clone_toolchain(self.values["cc"], "tampered.toolchain",
                                  {"compiler_sources": archive})
        result = self.invoke(["--json", "examples/hello.ci"], tc=tc)
        self.assertEqual(result.stdout, b"")
        self.tool_error(result, 5)

    def test_toolchain_executable_mismatch_is_environment_error(self):
        tc = self.clone_toolchain(self.values["cc"], "executable_bad.toolchain",
                                  {"executable_sha256": "0" * 64})
        result = self.invoke(["--json", "examples/hello.ci"], tc=tc)
        self.assertEqual(result.stdout, b"")
        self.tool_error(result, 5)

    def test_receipt_destination_is_environment_error(self):
        directory = self.out / "receipt_directory"
        directory.mkdir(exist_ok=True)
        result = self.invoke(["--json", "--receipt", directory, "examples/hello.ci"])
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.tool_error(result, 5)

    def test_bridge_rejects_parent_path(self):
        result = self.invoke(["--json", "--root", ROOT / "examples", "../examples/hello.ci"])
        self.assertEqual(result.stdout, b"")
        self.tool_error(result, 5)

    def test_output_not_writable(self):
        blocker = self.out / "cache is file"
        blocker.write_bytes(b"x")
        result = self.invoke(["--json", "examples/hello.ci"], cache=blocker)
        self.assertEqual(result.stdout, b"")
        self.tool_error(result, 5)

    def test_compile_diagnostic_channels(self):
        source = self.out / "invalid.ci"
        source.write_bytes(b"I64 x = ;\n")
        result = self.invoke(["--json", source])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b"")
        records = [json.loads(line) for line in result.stderr.splitlines()]
        self.assertTrue(records)
        for record in records:
            self.assertEqual(record["schema"], "CINT-DIAG-1")
            self.assertRegex(record["code"], r"^C\d{4}$")
            self.assertGreater(record["line"], 0)
            self.assertGreater(record["column"], 0)
        self.assertEqual(records, sorted(records, key=lambda r: (r["file"].encode(), r["line"], r["column"], r["code"])))
        human = self.invoke([source])
        self.assertEqual(human.returncode, 2, human.stderr)
        self.assertEqual(human.stdout, b"")
        self.assertIn(records[0]["code"].encode(), human.stderr)

    def test_compiler_out_of_range_literal_is_c2003(self):
        source = self.out / "literal_bad.ci"
        source.write_bytes(b'I8 x = 256;\n"x={x}\\n";\n')
        result = self.invoke(["--json", source])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b"")
        records = [json.loads(line) for line in result.stderr.splitlines()]
        self.assertTrue(any(r.get("code") == "C2003" for r in records), result.stderr)

    def test_compiler_script_note_only_on_module_initializer(self):
        # SPEC-04 LS-312: of the C6004 diagnostics, only a module-level initializer's carries
        # the script-mode note (G-C2 review COR-9).
        module_note = "this file is a module, not a script, because every top-level item is a declaration (LS-218)"
        cases = ((b'I64 f() {\n    return 1;\n}\nI64 g = f();\n\nvoid main() {\n    "{g}\\n";\n}\n', 4, 9,
                  [{"text": module_note}]),
                 (b"void main() {\n    I64 x = 1;\n    static_assert(x == 1);\n}\n", 3, 19, None),
                 (b"const I64 K = 2;\nvoid main() {\n    I64 x = 1;\n    const I64 y = x + K;\n}\n", 4, 19, None))
        for k, (text, line, column, notes) in enumerate(cases):
            with self.subTest(k=k):
                source = self.out / ("script_note_%d.ci" % k)
                source.write_bytes(text)
                result = self.invoke(["--json", source])
                self.assertEqual(result.returncode, 2, result.stderr)
                records = [json.loads(line_) for line_ in result.stderr.splitlines()]
                self.assertEqual([(r["code"], r["line"], r["column"], r.get("notes")) for r in records],
                                 [("C6004", line, column, notes)], result.stderr)

    def test_compiler_type_mismatch_is_c2001(self):
        source = self.out / "type_bad.ci"
        source.write_bytes(b'I8 marker = 1;\nI64 x = true;\n"{x}\\n";\n')
        result = self.invoke(["--json", source])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b"")
        records = [json.loads(line) for line in result.stderr.splitlines()]
        self.assertTrue(any(r.get("code") == "C2001" for r in records), result.stderr)

    def test_compiler_import_of_no_module(self):
        # C3009 names the import token; C3030 names the rejected candidate's 1:1.
        cases = ((b"import gone.away;\n", "C3009", "imports_fold.ci", 1, 8),
                 (b"// x\nimport lib.aux;\n", "C3030", "lib/aux.ci", 1, 1),
                 (b"import Imports_fold;\n", "C3030", "Imports_fold.ci", 1, 1))
        for k, (text, code, path, line, column) in enumerate(cases):
            with self.subTest(code=code, k=k):
                source = self.out / "imports_fold.ci"
                source.write_bytes(text + b"export I64 run() {\n    return 1;\n}\n")
                result = self.invoke(["--json", source])
                self.assertEqual(result.returncode, 2, result.stderr)
                records = [json.loads(line) for line in result.stderr.splitlines()]
                self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                                 [(code, path, line, column)], result.stderr)

    def test_compiler_case_fold_uses_loaded_paths(self):
        # CINTC-12 and OQ-178: a reached target joins the path set before its own imports.
        project = self.out / "loaded-paths"
        (project / "lib").mkdir(parents=True)
        (project / "lib" / "math.ci").write_bytes(b"export const I64 SCALE = 1;\n")
        (project / "lib" / "dep.ci").write_bytes(b"import lib.math;\nexport I64 value() { return math.SCALE; }\n")
        cases = ((b"import lib.dep;\nimport lib.Math;\n", "C3009", "main.ci", 2, 8),
                 (b"import lib.math;\nimport lib.Math;\n", "C3030", "lib/Math.ci", 1, 1),
                 (b"import lib.dep;\nimport lib.math;\nimport lib.Math;\n", "C3030", "lib/Math.ci", 1, 1),
                 (b"import Main;\n", "C3030", "Main.ci", 1, 1))
        for k, (imports, code, path, line, column) in enumerate(cases):
            with self.subTest(k=k):
                source = project / "main.ci"
                source.write_bytes(imports + b"export I64 run() { return 0; }\n")
                ref = subprocess.run([sys.executable, "-m", "cint_ref", "run", str(source),
                                      "--entry", "run", "--path", "main.ci"], cwd=ROOT / "ref",
                                     env=dict(os.environ, PYTHONPATH=str(ROOT / "ref")),
                                     capture_output=True, check=False, timeout=120)
                self.assertEqual(ref.returncode, 0, ref.stderr)
                fields = dict(v.split(" ", 1) for v in ref.stdout.decode("ascii").splitlines() if " " in v)
                self.assertEqual((fields["diagnostic.code"], fields["diagnostic.position"]),
                                 (code, "%s:%d:%d" % (path, line, column)))
                out = self.out / ("loaded-paths-%d" % k)
                result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(project),
                                         "--out", str(out), "lib/math.ci", "lib/dep.ci", "main.ci"],
                                        cwd=self.out, env=self.env, capture_output=True, check=False, timeout=120)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, b"")
                records = [json.loads(v) for v in result.stderr.splitlines()]
                self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                                 [(code, path, line, column)], result.stderr)

    def test_compiler_unreached_import_path_keeps_manifest_validation(self):
        # Explicit inputs outside the root's import graph keep their existing validation.
        project = self.out / "unreached-paths"
        (project / "lib").mkdir(parents=True)
        (project / "lib" / "math.ci").write_bytes(b"export const I64 SCALE = 1;\n")
        (project / "lib" / "bad.ci").write_bytes(b"import lib.Math;\n")
        (project / "main.ci").write_bytes(b"export I64 run() { return 0; }\n")
        result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(project),
                                 "--out", str(self.out / "unreached-paths-out"),
                                 "lib/math.ci", "lib/bad.ci", "main.ci"],
                                cwd=self.out, env=self.env, capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b"")
        records = [json.loads(v) for v in result.stderr.splitlines()]
        self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                         [("C3030", "lib/Math.ci", 1, 1)], result.stderr)

    def test_emit_c_reads_unlisted_imports_from_root(self):
        # Issue #511: an import the command line leaves out is read from --root as `cint build`
        # reads it, before its first importer; an import no file answers stays C3009.
        project = self.project("emit-unlisted", {
            "lib/a.ci": b"export I64 f() {\n    return 1;\n}\n",
            "lib/b.ci": b"import lib.a;\n\nexport I64 g() {\n    return a.f() + 1;\n}\n",
            "main.ci": b"import lib.b;\nimport lib.a;\n\nvoid main() {\n    _ = b.g() + a.f();\n}\n",
            "gone.ci": b"import lib.zz;\n\nvoid main() {\n}\n"})
        for listed, status in ((["main.ci"], 0), (["lib/b.ci", "main.ci"], 0), (["gone.ci"], 2)):
            with self.subTest(listed=listed):
                result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(project),
                                         "--out", str(self.out / "emit-unlisted-out"), *listed],
                                        cwd=self.out, env=self.env, capture_output=True, check=False, timeout=120)
                self.assertEqual(result.returncode, status, result.stderr)
                if status == 2:
                    records = [json.loads(v) for v in result.stderr.splitlines()]
                    self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                                     [("C3009", "gone.ci", 1, 8)], result.stderr)

    def test_keyword_path_segment(self):
        # OQ-326 A (SPEC-04I.19 LS-225): a keyword spells any segment of an import but the last.
        root = self.project("keyword-path", {
            "kernel/out/adder.ci": b"export I64 two() {\n    return 2;\n}\n",
            "main.ci": b'import kernel.out.adder;\n\nvoid main() {\n    I64 v = adder.two();\n    "{v}\\n";\n}\n'})
        result = self.command("run", ["--root", root, "main.ci"])
        self.assertEqual((result.returncode, result.stdout), (0, b"2\n"), result.stderr)
        result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(root), "--out",
                                 str(self.out / "keyword-path-out"), "main.ci"],
                                cwd=self.out, env=self.env, capture_output=True, check=False, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_compiler_names_keyword_or_built_in_name(self):
        # Issues #458 and #502: the code and position are unchanged, and the message names the word.
        cases = ((b"void main() {\n    I64 out = 0;\n}\n", "C4012", 2, 5,
                  "`out` is a keyword (SPEC-04 LS-18) and cannot name a variable", 9),
                 (b"void main() {\n    I64 kernel = 0;\n}\n", "C4012", 2, 5,
                  "`kernel` is a keyword (SPEC-04 LS-18) and cannot name a variable", 9),
                 (b"void main() {\n    I64 len = 0;\n}\n", "C3001", 2, 9,
                  "`len` is a built-in name (SPEC-04 LS-145) and cannot be declared", None),
                 (b"import a.kernel;\n\nvoid main() {\n}\n", "C1050", 1, 10,
                  "`kernel` is a keyword (SPEC-04 LS-18), and a name is expected here", None))
        for k, (text, code, line, column, message, note_column) in enumerate(cases):
            with self.subTest(k=k):
                source = self.out / ("named_word_%d.ci" % k)
                source.write_bytes(text)
                result = self.invoke(["--json", source])
                self.assertEqual(result.returncode, 2, result.stderr)
                records = [json.loads(v) for v in result.stderr.splitlines()]
                self.assertEqual([(r["code"], r["line"], r["column"], r["message"]) for r in records],
                                 [(code, line, column, message)], result.stderr)
                notes = records[0].get("notes")
                self.assertEqual(None if notes is None else notes[0]["column"], note_column, result.stderr)

    def test_compiler_import_diagnostic_candidate_paths(self):
        # CINTC-12 diagnoses the candidate filename, including paths absent from the manifest.
        project = self.out / "candidate-paths"
        (project / "lib").mkdir(parents=True)
        (project / "lib" / "math.ci").write_bytes(b"export const I64 SCALE = 1;\n")
        device_rule = "a segment of a module path is not a Windows device name (SPEC-09 CINTC-12)"
        collision_rule = "two module paths of one program are equal under ASCII case folding (SPEC-09 CINTC-12)"
        cases = (("lib.aux", False, "C3030"), ("Com1.math", False, "C3030"),
                 ("lib.Math", True, "C3030"), ("Lib.math", True, "C3030"),
                 ("a" * 256, False, "C1012"), (".".join(["a" * 50] * 6 + ["aux"]), False, "C3030"))
        for k, (candidate, prior, code) in enumerate(cases):
            with self.subTest(candidate=candidate):
                source = project / "main.ci"
                text = ("import lib.math;\n" if prior else "") + "import " + candidate + ";\n"
                source.write_bytes((text + "export I64 run() { return 0; }\n").encode("ascii"))
                ref = subprocess.run([sys.executable, "-m", "cint_ref", "run", str(source),
                                      "--entry", "run", "--path", "main.ci"], cwd=ROOT / "ref",
                                     env=dict(os.environ, PYTHONPATH=str(ROOT / "ref")),
                                     capture_output=True, check=False, timeout=120)
                self.assertEqual(ref.returncode, 0, ref.stderr)
                fields = dict(v.split(" ", 1) for v in ref.stdout.decode("ascii").splitlines() if " " in v)
                path = candidate.replace(".", "/") + ".ci" if code == "C3030" else "main.ci"
                column = 1 if code == "C3030" else 8
                expected = (code, path, 1, column)
                self.assertEqual((fields["diagnostic.code"], fields["diagnostic.position"]),
                                 (code, "%s:1:%d" % (path, column)))
                command = [str(self.exe), "emit-c", "--root", str(project),
                           "--out", str(self.out / ("candidate-path-out-%d" % k)), "lib/math.ci", "main.ci"]
                for json_mode in (True, False):
                    result = subprocess.run(command + (["--json"] if json_mode else []), cwd=self.out,
                                            env=self.env, capture_output=True, check=False, timeout=120)
                    (self.out / ("candidate-%d-%s.stderr" % (k, json_mode))).write_bytes(result.stderr)
                    self.assertEqual(result.returncode, 2, result.stderr)
                    self.assertEqual(result.stdout, b"")
                    if json_mode:
                        records = [json.loads(v) for v in result.stderr.splitlines()]
                        self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                                         [expected], result.stderr)
                        if code == "C3030":
                            self.assertEqual(records[0]["message"], collision_rule if prior else device_rule)
                    else:
                        self.assertIn(("--> %s:1:%d" % (path, column)).encode("ascii"), result.stderr)
                        self.assertIn(("error[" + code + "]").encode("ascii"), result.stderr)
                        if code == "C3030":
                            self.assertIn((collision_rule if prior else device_rule).encode("ascii"), result.stderr)

    def test_compiler_listed_path_rules(self):
        # CINTC-12 reports the rejected rule before reading a listed module.
        project = self.out / "listed-path-rules"
        project.mkdir()
        cases = (("lib/bad-name.ci", "every segment of a module path, without the final .ci, is an identifier "
                  "(SPEC-04 LS-15) (SPEC-09 CINTC-12)"),
                 ("lib/aux.ci", "a segment of a module path is not a Windows device name (SPEC-09 CINTC-12)"),
                 ("lib/Math.ci", "two module paths of one program are equal under ASCII case folding "
                  "(SPEC-09 CINTC-12)"))
        for k, (path, rule) in enumerate(cases):
            for json_mode in (True, False):
                with self.subTest(path=path, json_mode=json_mode):
                    command = [str(self.exe), "emit-c", "--root", str(project),
                               "--out", str(self.out / ("listed-path-out-%d" % k)), "lib/math.ci", path, "main.ci"]
                    result = subprocess.run(command + (["--json"] if json_mode else []), cwd=self.out,
                                            env=self.env, capture_output=True, check=False, timeout=120)
                    self.assertEqual(result.returncode, 2, result.stderr)
                    self.assertEqual(result.stdout, b"")
                    if json_mode:
                        records = [json.loads(v) for v in result.stderr.splitlines()]
                        self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                                         [("C3030", path, 1, 1)], result.stderr)
                        self.assertEqual(records[0]["message"], rule)
                    else:
                        self.assertIn(("--> %s:1:1" % path).encode("ascii"), result.stderr)
                        self.assertIn(rule.encode("ascii"), result.stderr)

    def test_compiler_import_diagnostic_path_in_receipt(self):
        source = self.out / "path_receipt.ci"
        source.write_bytes(b"import lib.aux;\n")
        receipt = self.out / "path-receipt.json"
        result = self.invoke(["--json", "--receipt", receipt, source])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b"")
        records = [json.loads(v) for v in result.stderr.splitlines()]
        self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records],
                         [("C3030", "lib/aux.ci", 1, 1)], result.stderr)
        saved = json.loads(receipt.read_bytes())
        self.assertEqual(saved["outcome"]["diagnostics"],
                         [{"code": "C3030", "column": 1, "file": "lib/aux.ci", "line": 1}])

    def test_compiler_import_cycle_and_order(self):
        # G-C1 findings COR-3, COR-8, FX-1 (compiler/OPEN.md CINTC-OQ-50): imports are resolved
        # against every path of the build after the last discovery call. A cycle is C3003 at
        # the import that closes it, depth first from the root (cint_ref's position, in either
        # module order); an import of a module listed after its importer is C9102
        # U_IMPORT_ORDER at the import, not a false C3009.
        project = self.out / "import-order"
        shutil.rmtree(project, ignore_errors=True)
        (project / "lib").mkdir(parents=True)
        (project / "lib" / "a.ci").write_bytes(b"import lib.b;\n\nexport I64 fa() {\n    return 1;\n}\n")
        (project / "lib" / "b.ci").write_bytes(b"import lib.a;\n\nexport I64 fb() {\n    return 2;\n}\n")
        (project / "lib" / "c.ci").write_bytes(b"export I64 fc() {\n    return 3;\n}\n")
        (project / "m.ci").write_bytes(b"import lib.a;\n\nexport I64 run() {\n    return a.fa();\n}\n")
        (project / "n.ci").write_bytes(b"import lib.c;\n\nexport I64 run() {\n    return c.fc();\n}\n")
        cases = ((("lib/a.ci", "lib/b.ci", "m.ci"), ("C3003", "lib/b.ci", 1, 8)),
                 (("lib/b.ci", "lib/a.ci", "m.ci"), ("C3003", "lib/b.ci", 1, 8)),
                 (("n.ci", "lib/c.ci"), ("C9102", "n.ci", 1, 8)))
        for k, (rels, want) in enumerate(cases):
            with self.subTest(k=k):
                out = self.out / ("import-order-%d" % k)
                result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(project), "--out", str(out),
                                         *rels], cwd=self.out, env=self.env, capture_output=True, check=False,
                                        timeout=120)
                self.assertEqual(result.returncode, 2, result.stderr)
                records = [json.loads(line) for line in result.stderr.splitlines()]
                got = [(r["code"], r["file"], r["line"], r["column"]) for r in records if "code" in r][:1]
                self.assertEqual(got, [want], result.stderr)
        out = self.out / "import-order-ok"
        result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(project), "--out", str(out),
                                 "lib/c.ci", "n.ci"], cwd=self.out, env=self.env, capture_output=True, check=False,
                                timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_compiler_public_names(self):
        directory = self.out / "public-names"
        directory.mkdir()
        rows = [("_module.ci", "safe", "C5051", 1), ("safe.ci", "_bad", "C5051", 12),
                ("safe.ci", "x" * 233, None, None), ("safe.ci", "x" * 234, "C9002", 12),
                ("a/b.ci", "safe", None, None), ("a_b.ci", "safe", None, None)]
        symbols = []
        for index, (relative, name, code, column) in enumerate(rows):
            with self.subTest(relative=relative, length=len(name)):
                path = directory / relative
                path.parent.mkdir(exist_ok=True)
                path.write_text("export I64 %s() { return 1; }\n" % name, encoding="ascii")
                out = directory / ("out%d" % index)
                result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(directory),
                                         "--out", str(out), relative], cwd=directory, env=self.env,
                                        capture_output=True, timeout=120)
                self.assertEqual(result.returncode, 2 if code else 0, result.stderr)
                if code:
                    record = json.loads(result.stderr.splitlines()[0])
                    self.assertEqual((record["code"], record["line"], record["column"]), (code, 1, column))
                else:
                    stage = directory / (out / "MANIFEST.ref").read_text().split()[0]
                    data = (stage / relative).with_suffix(".c").read_bytes()
                    symbol = re.search(rb"cint_status (cx\w+)\(", data).group(1)
                    symbols.append(symbol)
                    if index == 2:
                        self.assertEqual(len(symbol), 247)
        self.assertNotEqual(symbols[-1], symbols[-2])
        self.assertIn(b"_x2F", symbols[-2])
        self.assertIn(b"_x5F", symbols[-1])

    def test_compiler_public_views_through_harness(self):
        sys.path.insert(0, str(ROOT / "tools"))
        sys.path.insert(0, str(ROOT / "compiler/tests"))
        import cint_check as cc
        import golden_suite
        for name, dependencies, expected in (("public_views", [], 35),
                                              ("public_records", ["record_lib.ci", "record_mid.ci"], 30)):
            with self.subTest(name=name):
                directory = self.out / name
                directory.mkdir()
                result = subprocess.run([str(self.exe), "--json", "emit-c", "--root",
                                         str(ROOT / "compiler/tests/golden"), "--out", str(directory / "out"),
                                         *dependencies, name + ".ci"], cwd=directory, env=self.env, capture_output=True, timeout=120)
                self.assertEqual(result.returncode, 0, result.stderr)
                files = golden_suite.output_set(directory / "out")
                sources = []
                for relative, data in files.items():
                    if relative.endswith(".c"):
                        path = directory / relative
                        if relative == "cint-program.c":
                            data = b"#define cint_observer_desc cg_original_observer\n" + data
                        path.write_bytes(data)
                        sources.append(path)
                adapter = directory / "adapter.c"
                adapter.write_text('#define %s_ADAPTER\n#include "%s"\n' %
                                   (name.upper(), (ROOT / ("compiler/tests/" + name + "_host.c")).as_posix()), encoding="ascii")
                tool = cc.Toolchain(CONFIG.leg, "0", "portable", False)
                objects = tool.compile(sources + [adapter], directory, name)
                library = tool.link_shared(objects + [pathlib.Path(self.values["runtime_object"])],
                                           directory / name, name)
                objects = tool.compile([ROOT / "harness/cint_harness.c"], directory, "harness")
                harness = tool.link_exe(objects + [pathlib.Path(self.values["runtime_object"])],
                                        directory / "harness", "harness")
                cases = directory / "cases.txt"
                cases.write_bytes((name + " check\n").encode("ascii"))
                result = subprocess.run([str(harness), str(library), "--cases", str(cases)],
                                        cwd=directory, env=tool.env, capture_output=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stderr, b"")
                self.assertIn(("return I64 %d" % expected).encode("ascii"), result.stdout)

    def test_compiler_missing_import_before_dependency_check(self):
        # Decision 27, item 3 (compiler/OPEN.md CINTC-OQ-50): the discovery pass resolves
        # every import of the build before any module is checked, so a missing import in the
        # root is reported before the type error of the module it imports, which compiles
        # first, as cint_ref does; the code and position of each come from cint_ref.
        project = self.out / "discovery"
        (project / "lib").mkdir(parents=True, exist_ok=True)
        (project / "main.ci").write_bytes(b"import lib.dep;\nimport gone.away;\n\n"
                                          b"export I64 run() {\n    return dep.f();\n}\n")
        (project / "lib" / "dep.ci").write_bytes(b"export I64 f() {\n    I64 x = true;\n    return x;\n}\n")

        def reference(relative, entry):
            result = subprocess.run([sys.executable, "-m", "cint_ref", "run", "--entry", entry, "--path", relative,
                                     str(project / relative)], cwd=ROOT / "ref", capture_output=True, check=False,
                                    env=dict(os.environ, PYTHONPATH=str(ROOT / "ref")), timeout=120)
            lines = dict(line.split(" ", 1) for line in result.stdout.decode("ascii").splitlines() if " " in line)
            path, line, column = lines["diagnostic.position"].rsplit(":", 2)
            return lines["diagnostic.code"], path, int(line), int(column)

        for name, rels, entry in (("both", ("lib/dep.ci", "main.ci"), "run"), ("dependency", ("lib/dep.ci",), "f")):
            with self.subTest(build=name):
                out = self.out / ("discovery-" + name)
                result = subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(project), "--out", str(out),
                                         *rels], cwd=self.out, env=self.env, capture_output=True, check=False,
                                        timeout=120)
                self.assertEqual(result.returncode, 2, result.stderr)
                records = [json.loads(line) for line in result.stderr.splitlines()]
                got = [(r["code"], r["file"], r["line"], r["column"]) for r in records if "code" in r][:1]
                self.assertEqual(got, [reference(rels[-1], entry)], result.stderr)
                self.assertFalse(out.exists() and any(out.iterdir()), "a failed build committed an output set")

    def test_compiler_import_keeps_previous_output_set(self):
        # Slice 2 decision patch D-13 on B1 with imports between the modules (task 2.13 part
        # (iii), CINTC-16): three modules in a row, lib/b.ci large enough that its scratch
        # tables overwrite every row lib/a.ci used, and m.ci reading lib/a.ci's declarations
        # after both; then a diagnostic in m.ci (C3005 at a.missing) stops the build before
        # lowering, and MANIFEST.ref and the committed set stay byte for byte.
        root = self.out / "d13-imports"
        shutil.rmtree(root, ignore_errors=True)
        (root / "lib").mkdir(parents=True)
        (root / "lib" / "a.ci").write_bytes(b"export const I64 K = 5;\n\nexport I64 inc(I64 x) {\n"
                                            b"    return x + K;\n}\n")
        (root / "lib" / "b.ci").write_bytes(b"".join(
            b"export I64 f%d(I64 x) {\n    I64 y = x + %d;\n    return y * 2;\n}\n\n" % (k, k) for k in range(200)))
        (root / "m.ci").write_bytes(b"import lib.a;\nimport lib.b;\n\nexport I64 run() {\n"
                                    b"    return a.inc(b.f7(1)) + a.K;\n}\n")
        out = root / "out"

        def emit():
            return subprocess.run([str(self.exe), "--json", "emit-c", "--root", str(root), "--out", str(out),
                                   "lib/a.ci", "lib/b.ci", "m.ci"], cwd=root, capture_output=True, timeout=120)

        def committed():
            ref = (out / "MANIFEST.ref").read_bytes()
            stage = root / ref.decode("ascii").split(" ")[0]
            files = {"MANIFEST.ref": ref, "MANIFEST": (stage / "MANIFEST").read_bytes()}
            for line in files["MANIFEST"].decode("ascii").split("\n")[1:]:
                if line:
                    rel = line.split(" ", 2)[2]
                    files[rel] = (stage / rel).read_bytes()
            return files

        first = emit()
        self.assertEqual(first.returncode, 0, first.stderr)
        before = committed()
        importer = [data for rel, data in before.items() if rel.startswith("m") and rel.endswith(".c")]
        self.assertEqual(len(importer), 1, sorted(before))
        self.assertIn(b"ci_8_lib_x2Fa_3_inc(", importer[0])
        self.assertIn(b"ci_8_lib_x2Fb_2_f7(", importer[0])
        (root / "m.ci").write_bytes(b"import lib.a;\nimport lib.b;\n\nexport I64 run() {\n"
                                    b"    return a.missing(1);\n}\n")
        second = emit()
        self.assertEqual(second.returncode, 2, second.stderr)
        records = [json.loads(line) for line in second.stderr.splitlines() if line.startswith(b"{")]
        self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in records if "code" in r][:1],
                         [("C3005", "m.ci", 5, 14)], second.stderr)
        self.assertEqual(committed(), before)

    def test_compiler_runtime_revision_present(self):

        receipt = self.out / "revision-overflow.json"
        result = self.invoke(["--json", "--receipt", receipt, "examples/hello_overflow.ci"])
        fault = self.one_json(result, "CINT-FAULT-1", 1)
        self.assertIsNotNone(fault["revision"], "CONF-01: cintc fault.revision self is absent")
        self.assertRegex(fault["revision"], r"^[0-9a-f]{64}$")
        # CONF-01 `fault.revision self`: the SIR-17 revision of the program under test,
        # assembled here from its SIR text, not read from the compiler.
        self.assertEqual(fault["revision"], sir17_revision("hello_overflow.ci", self.generated_sir(receipt)))

    def test_compiler_revision_ignores_blank_lines(self):
        source = self.out / "revision-blank"
        source.mkdir(exist_ok=True)
        text = (ROOT / "examples/hello_overflow.ci").read_bytes()
        revisions = []
        for name, data in (("a", text), ("b", b"\n\n" + text.replace(b"\n", b"\n\n", 1))):
            (source / name).mkdir(exist_ok=True)
            (source / name / "hello_overflow.ci").write_bytes(data)
            result = self.invoke(["--json", "--root", source / name, "hello_overflow.ci"])
            revisions.append(self.one_json(result, "CINT-FAULT-1", 1)["revision"])
        # SIR-17: positions are not in the revision identity.
        self.assertEqual(revisions[0], revisions[1])

    def test_fuel_consumed_matches_reference(self):
        for relative, status in (("examples/hello.ci", 0), ("examples/hello_overflow.ci", 1)):
            with self.subTest(case=relative):
                receipt = self.out / ("fuel-%s.json" % pathlib.Path(relative).stem)
                result = self.invoke(["--json", "--receipt", receipt, relative])
                self.assertEqual(result.returncode, status, result.stderr)
                record = json.loads(receipt.read_bytes())
                self.assertEqual(record["outcome"]["fuel_consumed"], reference_fuel(ROOT, relative))

    def test_program_without_fuel_record(self):
        result = self.fake("no-fuel")
        self.tool_error(result, 7)

    def fake(self, mode):
        tc = self.clone_toolchain(self.helper, "fake.toolchain")
        env = dict(self.env, CINT_TEST_MODE=mode)
        # The fake compiler's output depends on CINT_TEST_MODE, which no run key sees (OQ-313).
        return self.invoke(["--json", "--rebuild", "examples/hello.ci"], tc=tc, env=env,
                           input_bytes=b"the program must not read this\n")

    def test_host_rejection_captures_both_channels(self):
        result = self.fake("reject")
        self.assertEqual(result.stdout, b"")
        error = self.tool_error(result, 7)
        self.assertEqual(error["tool_exit_status"], 19)
        log = pathlib.Path(error["log_path"]).read_bytes()
        self.assertIn(b"compiler stdout marker", log)
        self.assertIn(b"compiler stderr marker", log)
        self.assertNotIn(b"compiler stdout marker", result.stderr)

    def test_host_warning_is_internal_error(self):
        result = self.fake("warn")
        self.assertEqual(result.stdout, b"")
        error = self.tool_error(result, 7)
        self.assertEqual(error["tool_exit_status"], 0)

    def test_host_command_line_and_linker_warnings_are_internal_errors(self):
        for mode in ("warn-cmdline", "warn-link"):
            with self.subTest(mode=mode):
                result = self.fake(mode)
                self.assertEqual(result.stdout, b"")
                error = self.tool_error(result, 7)
                self.assertEqual(error["tool_exit_status"], 0)

    def test_compiler_option_variables_are_removed(self):
        tc = self.clone_toolchain(self.helper, "fake.toolchain")
        env = dict(self.env, CINT_TEST_MODE="env-clean", CL="/w", _CL_="/O2", LINK="/badlinkopt",
                   _LINK_="/badlinkopt", CCC_OVERRIDE_OPTIONS="x-Werror")
        result = self.invoke(["--json", "examples/hello.ci"], tc=tc, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"stdin:null\n")
        self.assertEqual(result.stderr, b"")

    def test_json_before_subcommand(self):
        hello = ["run", "--cache", str(self.out / "cache"), str(ROOT / "examples/hello.ci")]
        for arguments in (["--json"], ["--json", *hello]):
            with self.subTest(arguments=arguments[:2]):
                result = subprocess.run([str(self.exe), *arguments], cwd=ROOT, env=self.env,
                                        capture_output=True, check=False, timeout=120)
                if len(arguments) == 1:
                    self.assertIn("no subcommand", self.tool_error(result, 4)["message"])
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
                    self.assertEqual(result.stderr, b"")

    def test_program_stdin_is_null_compiler_output_captured(self):
        # A run with a receipt, or with a --grant line that names no console.input, gives the program
        # the null device; a run with neither may take console.input from the program's manifest, so
        # its stdin is cint's own (OQ-314, RT-OQ-80).
        tc = self.clone_toolchain(self.helper, "fake.toolchain")
        env = dict(self.env, CINT_TEST_MODE="stdin")
        for extra, want in (((), b"stdin:inherited\n"), (("--receipt", self.out / "stdin-null.json"), b"stdin:null\n")):
            with self.subTest(extra=extra):
                result = self.invoke(["--json", "--rebuild", *extra, "examples/hello.ci"], tc=tc, env=env,
                                     input_bytes=b"the program must not read this\n")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, want)
                self.assertEqual(result.stderr, b"")

    def test_program_unrecognized_status(self):
        result = self.fake("bad-status")
        self.assertEqual(result.stdout, b"partial")
        error = self.tool_error(result, 7)
        self.assertEqual(error["tool_exit_status"], 23)

    def test_program_fault_without_record(self):
        result = self.fake("fault-empty")
        self.assertEqual(result.stdout, b"partial")
        self.tool_error(result, 7)

    def test_program_fault_malformed_record(self):
        result = self.fake_record(b"bad-record")
        self.assertEqual(result.stdout, b"")
        self.tool_error(result, 7)

    def test_program_stderr_is_internal_error(self):
        result = self.fake("stderr")
        self.assertEqual(result.stdout, b"")
        error = self.tool_error(result, 7)
        self.assertIn(b"program diagnostic", pathlib.Path(error["log_path"]).read_bytes())

    def test_source_name_warning_is_not_a_warning(self):
        source = self.out / "warning.ci"
        source.write_bytes((ROOT / "examples/hello.ci").read_bytes())
        result = self.invoke(["--json", source])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, (ROOT / "examples/hello.stdout").read_bytes())
        self.assertEqual(result.stderr, b"")

    def test_concurrent_hello_cache_isolation(self):
        receipts = [self.out / ("concurrent-%d.json" % i) for i in range(2)]
        commands = [[str(self.exe), "run", "--json", "--receipt", str(receipt),
                     "--cache", str(self.out / "concurrent cache"),
                     str(ROOT / "examples/hello.ci")] for receipt in receipts]
        processes = [subprocess.Popen(command, cwd=ROOT, env=self.env,
                                      stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE) for command in commands]
        records = []
        for index, (process, receipt) in enumerate(zip(processes, receipts)):
            stdout, stderr = process.communicate(timeout=120)
            (self.out / ("concurrent-%d.stdout" % index)).write_bytes(stdout)
            (self.out / ("concurrent-%d.stderr" % index)).write_bytes(stderr)
            self.assertEqual(process.returncode, 0, stderr)
            self.assertEqual(stdout, (ROOT / "examples/hello.stdout").read_bytes())
            self.assertEqual(stderr, b"")
            records.append(self.check_receipt(receipt, stdout, 0, ROOT / "examples/hello.ci", "hello.ci"))
        self.assertNotEqual(records[0]["observations"]["cache"], records[1]["observations"]["cache"])
        self.assertEqual(records[0]["identity"], records[1]["identity"])
        self.assertEqual(records[0]["outcome"], records[1]["outcome"])

    ARGDEMO_PROJECT = {"main.ci": b'''import fs;
requires fs.read("/arg1");
requires fs.write("/arg1");

export fs.FsError!void main(Grants g, in U8[_] args) {
    in U8[_] p = args[0..len(args) - 1];
    U8[64] buf;
    I64 n = try fs.read(g, p, 0, buf);
    "read {n} bytes\\n";
    try fs.put(g, p, b"new text\\n");
    return;
}
'''}

    def test_grants_from_arguments(self):
        """OQ-314 A (SPEC-07 SEC-CAP-6a): with no --grant, a `requires` on /arg1 is backed by the
        directory of program argument 1, which the program reads as /arg1/<name>; one --grant turns
        that off; a built executable takes the same arguments after `--`."""
        root = self.project("arg-grants", self.ARGDEMO_PROJECT)
        data = self.out / "arg-grants-data"
        data.mkdir(exist_ok=True)
        note = data / "note.txt"
        note.write_bytes(b"hello\n")
        result = self.invoke([root / "main.ci", "--", note])
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"read 6 bytes\n", b""))
        self.assertEqual(note.read_bytes(), b"new text\n")
        # A last part that is not a logical segment is no grant, and the program gets the path as given.
        odd = data / "a b.txt"
        odd.write_bytes(b"x")
        result = self.invoke(["--json", root / "main.ci", "--", odd])
        self.one_json(result, "CINT-ERROR-1", 6)
        self.assertEqual(odd.read_bytes(), b"x")
        # One --grant line is the whole grant: the argument stays as given and /arg1 is not backed.
        note.write_bytes(b"hello\n")
        result = self.invoke(["--json", "--grant", "fs.read:/arg1=%s" % data, root / "main.ci", "--", note])
        self.one_json(result, "CINT-ERROR-1", 6)
        self.assertEqual(note.read_bytes(), b"hello\n")
        out = self.out / "arg-grants-out"
        built = self.command("build", ["--out", out, root / "main.ci"])
        self.assertEqual(built.returncode, 0, built.stderr)
        program = out / ("main.exe" if CONFIG.leg == "msvc" else "main")
        ran = subprocess.run([str(program), "--", str(note)], capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, b"read 6 bytes\n", b""))
        self.assertEqual(note.read_bytes(), b"new text\n")

    APP_ECHO = {"echo.ci": b'export void main(in U8[_] args) {\n    for i in 0..len(args) {\n        "{args[i]} ";\n    }\n'
                           b'    "\\n";\n}\n'}

    def test_build_app(self):
        """OQ-318 A (SPEC-06 3.1): with `build --app` every word after the executable's name is a
        program argument, as after `--`, so `main FILE` takes FILE and the manifest's grant on /arg1
        follows it; options of the executable's own are arguments too; --lib refuses --app."""
        root = self.project("build-app", self.ARGDEMO_PROJECT)
        data = self.out / "build-app-data"
        data.mkdir(exist_ok=True)
        note = data / "note.txt"
        note.write_bytes(b"hello\n")
        out = self.out / "build-app-out"
        built = self.command("build", ["--app", "--out", out, root / "main.ci"])
        self.assertEqual(built.returncode, 0, built.stderr)
        program = out / ("main.exe" if CONFIG.leg == "msvc" else "main")
        ran = subprocess.run([str(program), str(note)], capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, b"read 6 bytes\n", b""))
        self.assertEqual(note.read_bytes(), b"new text\n")
        echo = self.project("build-app-echo", self.APP_ECHO)
        for extra in ([], ["--frame-arena", "3000000"]):
            with self.subTest(extra=extra):
                out = self.out / ("build-app-echo-out%d" % len(extra))
                built = self.command("build", ["--app", *extra, "--out", out, echo / "echo.ci"])
                self.assertEqual(built.returncode, 0, built.stderr)
                words = ["--grant", "fs.read:/x", "--frame-arena", "5", "--arg", "--", "-", "a b", ""]
                ran = subprocess.run([str(out / ("echo.exe" if CONFIG.leg == "msvc" else "echo")), *words],
                                     capture_output=True, check=False, timeout=60)
                joined = b"".join(w.encode() + b"\0" for w in words)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr),
                                 (0, b"".join(b"%d " % c for c in joined) + b"\n", b""))
        self.tool_error(self.command("build", ["--json", "--app", "--lib", root / "main.ci"]), 4)

    KERNEL_THREADS = {
                     "threads.ci": (
                        b'kernel step[h, w](in I64[h, w] a, inout I64[h, w] b, out I64[h, w] c) over [y: h, x: w] {\n'
                        b'    I64 s = a[y, x];\n'
                        b'    for j in 0..(a[y, x] % 9) {\n'
                        b'        s = (s * 31 + j) % 1000003;\n'
                        b'    }\n'
                        b'    b[y, x] = b[y, x] + s;\n'
                        b'    c[y, x] = s - y + x;\n'
                        b'}\n'
                        b'\n'
                        b'void main() {\n'
                        b'    I64[64, 96] a;\n'
                        b'    I64[64, 96] b;\n'
                        b'    I64[64, 96] c;\n'
                        b'    for y in 0..64 {\n'
                        b'        for x in 0..96 {\n'
                        b'            a[y, x] = (y * 131 + x * 71) % 997;\n'
                        b'            b[y, x] = y - x;\n'
                        b'        }\n'
                        b'    }\n'
                        b'    step(a, b, c);\n'
                        b'    step(c, b, a);\n'
                        b'    I64 t = 0;\n'
                        b'    for y in 0..64 {\n'
                        b'        for x in 0..96 {\n'
                        b'            t = (t * 33 + a[y, x] + 7 * b[y, x]) % 1000000007;\n'
                        b'        }\n'
                        b'    }\n'
                        b'    "{t}\\n";\n'
                        b'}\n'),
                     "fault.ci": (
                        b'kernel bump[n](in I64[n] a, out I64[n] b) over [i: n] {\n'
                        b'    I64 s = 0;\n'
                        b'    for j in 0..(a[i] % 5) {\n'
                        b'        s += 1;\n'
                        b'    }\n'
                        b'    b[i] = 9223372036854775000 + a[i] * s;\n'
                        b'}\n'
                        b'\n'
                        b'void main() {\n'
                        b'    I64[6000] a;\n'
                        b'    for i in 0..6000 {\n'
                        b'        a[i] = i % 97;\n'
                        b'    }\n'
                        b'    a[4100] = 999;\n'
                        b'    a[5900] = 999;\n'
                        b'    I64[6000] b;\n'
                        b'    "start\\n";\n'
                        b'    bump(a, b);\n'
                        b'    "{b[0]}\\n";\n'
                        b'}\n'),
    }

    def test_kernel_threads(self):
        """OQ-504 A (docs/design/notes/2026-12-11-kernel-threads.md; rt/cint_par.h): a dispatch
        of 6,144 and one of 6,000 work-items give the outcome of cint_ref at 1, 2, 3, 4 and 16
        threads: the same stdout, the same fuel and the same fault record, the first faulting item
        (4100 of 4100 and 5900) in a chunk above several clean ones. CINT_THREADS outside 1 to 64
        is a usage error."""
        root = self.project("kernel-threads", self.KERNEL_THREADS)
        out = self.out / "kernel-threads-c"
        emitted = subprocess.run([str(self.exe), "emit-c", "--root", str(root), "--out", str(out), "threads.ci"],
                                 cwd=self.out, env=self.env, capture_output=True, check=False, timeout=120)
        self.assertEqual(emitted.returncode, 0, emitted.stderr)
        c_text = b"".join(f.read_bytes() for f in self.out.glob("kernel-threads-c*/threads.c"))
        self.assertIn(b"cint_rt_par_items(ctx, ks, ", c_text)
        expected = {}
        for name in ("threads.ci", "fault.ci"):
            ref = subprocess.run([sys.executable, "-m", "cint_ref", "run", "--format", "4", "--path", name,
                                  str(root / name)], cwd=ROOT / "ref", env=dict(os.environ, PYTHONPATH=str(ROOT / "ref")),
                                 capture_output=True, check=False, timeout=120)
            lines = dict(line.split(" ", 1) for line in ref.stdout.decode().splitlines() if " " in line)
            expected[name] = lines
        self.assertEqual(expected["fault.ci"]["fault.address"], "0 4100 9")
        for threads in ("1", "2", "3", "4", "16"):
            env = dict(self.env, CINT_THREADS=threads)
            for name in ("threads.ci", "fault.ci"):
                with self.subTest(threads=threads, program=name):
                    receipt = self.out / ("kernel-threads-%s-%s.json" % (threads, name))
                    result = self.invoke(["--json", "--receipt", receipt, "--root", root, name], env=env)
                    want = expected[name]
                    self.assertEqual(result.returncode, 0 if want["outcome"] == "value" else 1, result.stderr)
                    self.assertEqual((len(result.stdout), sha(result.stdout)),
                                     (int(want["stdout-bytes"]), want["stdout-sha256"]))
                    outcome = json.loads(receipt.read_bytes())["outcome"]
                    self.assertEqual(outcome["fuel_consumed"], want["fuel-consumed"])
                    if want["outcome"] != "value":
                        fault = outcome["fault"]
                        self.assertEqual((fault["code"], fault["operation"], fault["address"]["work_item"],
                                          fault["address"]["step"], [o["v"] for o in fault["operands"]]),
                                         (want["fault.code"], want["fault.operation"], "4100", "9",
                                          ["9223372036854775000", "3996"]))
        built = self.command("build", ["--out", self.out / "kernel-threads-build", root / "threads.ci"])
        self.assertEqual(built.returncode, 0, built.stderr)
        program = self.out / "kernel-threads-build" / ("threads.exe" if CONFIG.leg == "msvc" else "threads")
        for bad in ("0", "65", "four", ""):
            with self.subTest(threads=bad):
                ran = subprocess.run([str(program)], env=dict(self.env, CINT_THREADS=bad), capture_output=True,
                                     check=False, timeout=60)
                # stderr stays in text mode on Windows (rt/cint_program.c sets binary for width runs only).
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr.replace(b"\r\n", b"\n")),
                                 (4, b"", b"usage: CINT_THREADS is a thread count from 1 to 64\n"))

    def test_run_cache(self):
        """OQ-313 (SPEC-06 4.2): a second run of unchanged modules runs the kept executable and
        compiles nothing; a changed module, --rebuild, a corrupted entry and --receipt compile."""
        cache = self.out / "run cache"
        source = self.out / "run-cache-src"
        source.mkdir(exist_ok=True)
        (source / "main.ci").write_bytes(b'export void main() {\n    "one\\n";\n}\n')

        def run(*extra):
            before = set(cache.glob("*/run-*/out")) if cache.exists() else set()
            result = self.invoke([*extra, source / "main.ci"], cache=cache)
            self.assertEqual(result.returncode, 0, result.stderr)
            return result.stdout, len(set(cache.glob("*/run-*/out")) - before)

        self.assertEqual(run(), (b"one\n", 1))
        entries = list(cache.glob("exe/*/program" + (".exe" if CONFIG.leg == "msvc" else "")))
        self.assertEqual(len(entries), 1)
        record = entries[0].parent / "program.sha256"
        self.assertEqual(record.read_text(), sha(entries[0].read_bytes()))
        self.assertEqual(run(), (b"one\n", 0))
        self.assertEqual(run("--rebuild"), (b"one\n", 1))
        self.assertEqual(run("--receipt", self.out / "run-cache.json"), (b"one\n", 1))
        record.write_text("0" * 64)
        self.assertEqual(run(), (b"one\n", 1))
        self.assertEqual(record.read_text(), sha(entries[0].read_bytes()))
        (source / "main.ci").write_bytes(b'export void main() {\n    "two\\n";\n}\n')
        self.assertEqual(run(), (b"two\n", 1))
        self.assertEqual(run(), (b"two\n", 0))
        self.assertEqual(len(list(cache.glob("exe/*/program" + (".exe" if CONFIG.leg == "msvc" else "")))), 2)

    def test_version(self):
        """Issue #503: `cint --version` names the tool, the compiler it holds and the runtime contract,
        and needs no toolchain file."""
        identity = sha(pathlib.Path(self.values["compiler_sources"]).read_bytes())
        result = subprocess.run([str(self.exe), "--version"], cwd=self.out, env=self.env,
                                capture_output=True, check=False, timeout=60)
        self.assertEqual((result.returncode, result.stderr), (0, b""))
        lines = result.stdout.decode("utf-8").splitlines()
        self.assertRegex(lines[0], r"^cint \d+\.\d+\.\d+$")
        self.assertEqual(lines[1:], ["compiler source identity " + identity, "runtime contract cint-rt-3"])
        result = subprocess.run([str(self.exe), "--json", "--version"], cwd=self.out, env=self.env,
                                capture_output=True, check=False, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        record = json.loads(result.stdout)
        self.assertEqual(result.stdout, canonical(record) + b"\n")
        self.assertEqual((record["name"], record["compiler_source_identity"], record["runtime_contract"],
                          record["version"]), ("cint", identity, "cint-rt-3", lines[0][5:]))

    def test_default_cache(self):
        """Issue #503 (SPEC-06 4.2): without --cache, run, build and test use CINT_CACHE, else the
        platform cache directory, and write nothing under the toolchain's cache; with neither
        and no home directory, a command exits 5 and names --cache."""
        source = self.out / "default-cache-src"
        source.mkdir(exist_ok=True)
        (source / "main.ci").write_bytes(b'export void main() {\n    "dc\\n";\n}\n')
        toolchain_cache = pathlib.Path(self.values["cache"])
        before = set(toolchain_cache.rglob("*")) if toolchain_cache.exists() else set()
        home = self.out / "default-cache-home"
        plain = {k: v for k, v in self.env.items() if k not in ("CINT_CACHE", "XDG_CACHE_HOME", "HOME", "LOCALAPPDATA")}
        platform = (dict(plain, LOCALAPPDATA=str(home)), home / "cint") if os.name == "nt" else \
                   (dict(plain, HOME=str(home)), home / ".cache" / "cint")
        cases = [(dict(plain, CINT_CACHE=str(self.out / "default-cache-env")), self.out / "default-cache-env"), platform]
        if os.name != "nt":
            cases.append((dict(plain, HOME=str(home), XDG_CACHE_HOME=str(self.out / "default-cache-xdg")),
                          self.out / "default-cache-xdg" / "cint"))
        for env, where in cases:
            for sub in (["run"], ["build", "--out", str(self.out / "default-cache-build")], ["test"]):
                with self.subTest(sub=sub[0], where=str(where)):
                    result = subprocess.run([str(self.exe), *sub, str(source / "main.ci")], cwd=self.out, env=env,
                                            capture_output=True, check=False, timeout=120)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertTrue(list(where.glob("*/run-*")), where)
        self.assertEqual(set(toolchain_cache.rglob("*")) if toolchain_cache.exists() else set(), before)
        if os.name != "nt":
            result = subprocess.run([str(self.exe), "--json", "run", str(source / "main.ci")], cwd=self.out, env=plain,
                                    capture_output=True, check=False, timeout=120)
            self.assertIn("--cache", self.tool_error(result, 5)["message"])

    def fault_record(self, operands=(), exact=None, path=b"hello.ci", kernel=None, version=2,
                     operation=b"add.checked.i64"):
        text = lambda value: struct.pack("<I", len(value)) + value
        position = text(path) + struct.pack("<II", 1, 1)
        address = b"\x00" if kernel is None else b"\x01" + text(kernel) + struct.pack("<qBB", 0, 0, 0)
        return (text(b"cint-core-1/fault/v%d" % version) + struct.pack("<H", 1) + text(operation) +
                struct.pack("<I", len(operands)) + b"".join(operands) +
                (b"\x00" if exact is None else b"\x01" + exact) +
                b"\x00" + position + b"\x00\x00" + address + struct.pack("<I", 0))

    def fake_record(self, data, *, json_mode=True, mode="fault-file", extra=()):
        path = self.out / "injected-fault.bin"
        path.write_bytes(data)
        env = dict(self.env, CINT_TEST_MODE=mode, CINT_TEST_FAULT_FILE=str(path))
        return self.invoke((["--json"] if json_mode else []) + list(extra) + ["examples/hello.ci"],
                           tc=self.clone_toolchain(self.helper, "fake.toolchain"), env=env)

    def error_record(self, set_name=b"hello.LedgerError", value=b"overdrawn", code=0x22, tag=1,
                     domain=b"cint-core-1/error-result/v1"):
        # rt/cint_rt.h 6d (rt/OPEN.md RT-OQ-33): domain, set and value names, tag type code, tag.
        text = lambda value: struct.pack("<I", len(value)) + value
        return text(domain) + text(set_name) + text(value) + struct.pack("<IQ", code, tag)

    def test_program_error_result(self):
        # Status 6 (SPEC-06 3.4a, BX12-12, BX12-22): one stderr line, or one CINT-ERROR-1 object.
        result = self.fake_record(self.error_record(), json_mode=False, mode="error-file")
        self.assertEqual((result.returncode, result.stdout), (6, b""), result.stderr)
        self.assertEqual(result.stderr, b"error: hello.LedgerError.overdrawn (tag 1)\n")
        result = self.fake_record(self.error_record(b"ArithError", b"overflow", 0x24, (1 << 64) - 1),
                                  json_mode=False, mode="error-file")
        self.assertEqual(result.stderr, b"error: ArithError.overflow (tag 18446744073709551615)\n")
        receipt_path = self.out / "error-receipt.json"
        result = self.fake_record(self.error_record(b"ingest.IoOrParse", b"ParseError.full", 0x23, 5),
                                  mode="error-file", extra=["--receipt", receipt_path])
        line = self.one_json(result, "CINT-ERROR-1", 6)
        self.assertEqual(result.stderr, canonical(line) + b"\n")
        self.assertEqual(line, {"schema": "CINT-ERROR-1", "set": "ingest.IoOrParse",
                                "tag": {"t": "U32", "v": "5"}, "value": "ParseError.full"})
        outcome = self.receipt_of(receipt_path, "run")["outcome"]
        self.assertEqual((outcome["exit_status"], outcome["kind"], outcome["fault"], outcome["fuel_consumed"]),
                         (6, "error", None, "0"))
        self.assertEqual(outcome["error"], line)

    def test_program_error_malformed_record(self):
        good = self.error_record
        for name, data in (("domain", good(domain=b"cint-core-1/error-result/v2")), ("trailing", good() + b"\x00"),
                           ("short", good()[:-1]), ("tag zero", good(tag=0)), ("tag above U8", good(code=0x21, tag=256)),
                           ("signed type", good(code=0x12)), ("empty set", good(set_name=b"")),
                           ("space", good(set_name=b"hello.Ledger Error")), ("two dots", good(value=b"A.B.c")),
                           ("digit first", good(value=b"1st")), ("trailing dot", good(set_name=b"hello.")),
                           ("quote", good(value=b'a"b'))):
            with self.subTest(case=name):
                result = self.fake_record(data, mode="error-file")
                self.assertEqual(result.stdout, b"")
                self.tool_error(result, 7)

    def test_human_fault_canonical_fields(self):
        text = lambda value: struct.pack("<I", len(value)) + value
        position = lambda path, line, column: text(path) + struct.pack("<II", line, column)
        left = b"\x14" + struct.pack("<q", (1 << 63) - 1)
        right = b"\x14" + struct.pack("<q", 1)
        exact = b"\x0f" + struct.pack("<I", 9) + (1 << 63).to_bytes(9, "little", signed=True)
        record = (text(b"cint-core-1/fault/v2") + struct.pack("<H", 1) + text(b"add.checked.i64") +
                  struct.pack("<I", 2) + left + right + b"\x01" + exact + b"\x01" + left +
                  position(b"other.ci", 4, 7) + b"\x01" + b"\x11" * 32 +
                  b"\x01" + b"\x22" * 32 + b"\x01" + text(b"kernel") +
                  struct.pack("<qBBqq", 7, 1, 1, 3, 5) + struct.pack("<I", 1) +
                  position(b"outer.ci", 2, 9))
        result = self.fake_record(record, json_mode=False)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b"")
        lines = result.stderr.decode("utf-8").splitlines()
        self.assertTrue(lines[0].startswith("fault[E_OVERFLOW]:"), result.stderr)
        for line in ("  --> other.ci:4:7", "   = operation: add.checked.i64",
                     "   = operand-count: 2", "   = operand: I64 9223372036854775807",
                     "   = operand: I64 1", "   = exact:   9223372036854775808",
                     "   = limit:   I64 9223372036854775807", "   = revision: " + "11" * 32,
                     "   = source-map: " + "22" * 32,
                     "   = address: kernel, dispatch 7, phase 1, work-item 3, step 5",
                     "   = stack-depth: 1", "   = called from: outer.ci:2:9",
                     "   = state: the program stopped; stdout holds what it wrote before the fault"):
            self.assertIn(line, lines)
        self.assertNotIn(b" |", result.stderr)
        self.assertNotIn(b"receipt:", result.stderr)

    def unit_invoke(self, arguments):
        type(self).serial += 1
        name = "%03d-%s-unit" % (self.serial, self._testMethodName)
        result = subprocess.run([str(self.unit), *map(str, arguments)], cwd=self.out,
                                env=self.env, stdin=subprocess.DEVNULL,
                                capture_output=True, check=False, timeout=60)
        (self.out / (name + ".stdout")).write_bytes(result.stdout)
        (self.out / (name + ".stderr")).write_bytes(result.stderr)
        return result

    def test_runtime_fault_decoder_rejects_invalid_values(self):
        bad_values = [b"\x01\x02", b"\x0f" + struct.pack("<I", 1) + b"\x00",
                      b"\x0f" + struct.pack("<I", 2) + b"\x01\x00",
                      b"\x0f" + struct.pack("<I", 2) + b"\xff\xff",
                      b"\x0f" + struct.pack("<I", 258) + b"\x00" * 257 + b"\x01"]
        for value in bad_values:
            with self.subTest(value=value[:8].hex()):
                self.tool_error(self.fake_record(self.fault_record([value])), 7)

    def test_runtime_fault_decoder_zero_and_bound(self):
        zero = b"\x0f" + struct.pack("<I", 0)
        fault = self.one_json(self.fake_record(self.fault_record(exact=zero)), "CINT-FAULT-1", 1)
        self.assertEqual(fault["exact"], {"t": "Z", "v": "0"})
        number = b"\x00" * 256 + b"\x01"
        maximum = b"\x0f" + struct.pack("<I", 257) + number
        fault = self.one_json(self.fake_record(self.fault_record(exact=maximum)), "CINT-FAULT-1", 1)
        self.assertEqual(fault["exact"], {"t": "Z", "v": str(1 << 2048)})

    def test_runtime_fault_decoder_ternary_values(self):
        # T1 (tag 0x41, an I8 carrier), T2 (tag 0x45, an I8 carrier) and T27 (tag 0x42, an I64
        # carrier) in a fault record (SPEC-05 TR-T27-6, TR-T2-6): values within -1..1, -4..4 and
        # -M..M read back with their type; any other carrier is a malformed record.
        m = 3812798742493
        t27 = lambda v: b"\x42" + struct.pack("<q", v)
        t1 = lambda v: b"\x41" + struct.pack("<b", v)
        t2 = lambda v: b"\x45" + struct.pack("<b", v)
        record = self.fault_record([t27(m), t27(1), t1(-1), t2(-4), t2(4)], operation=b"add.checked.t27")
        fault = self.one_json(self.fake_record(record), "CINT-FAULT-1", 1)
        self.assertEqual(fault["operands"], [{"t": "T27", "v": str(m)}, {"t": "T27", "v": "1"},
                                             {"t": "T1", "v": "-1"}, {"t": "T2", "v": "-4"},
                                             {"t": "T2", "v": "4"}])
        for value in (t27(m + 1), t27(-m - 1), t1(2), t1(-2), t2(5), t2(-5), b"\x42" + b"\x00" * 7,
                      b"\x45"):
            with self.subTest(value=value.hex()):
                self.tool_error(self.fake_record(self.fault_record([value])), 7)

    def test_runtime_fault_decoder_rejects_trailing_bytes(self):
        self.tool_error(self.fake_record(self.fault_record() + b"x"), 7)

    def test_runtime_fault_decoder_exact_requires_z(self):
        self.tool_error(self.fake_record(self.fault_record(exact=b"\x14" + struct.pack("<q", 1))), 7)

    def test_runtime_fault_decoder_utf8_fields(self):
        for data in (self.fault_record(path=b"\xff.ci"), self.fault_record(kernel=b"\xff")):
            with self.subTest(record=data.hex()):
                self.tool_error(self.fake_record(data), 7)

    def test_runtime_fault_decoder_version_3(self):
        # A run-time record of dot.checked.i1024.<R> is of version 3 and holds a Z of up to 264
        # bytes; every other record is of version 2, and no compile-time record is of version 3
        # (SPEC-01 IM-148, IM-149; BX15-07 C).
        path = self.out / "v3-record.bin"
        dot = b"dot.checked.i1024.i1024"
        count = b"\x14" + struct.pack("<q", 1 << 62)
        z = lambda n: b"\x0f" + struct.pack("<I", n) + b"\x00" * (n - 1) + b"\x10"
        path.write_bytes(self.fault_record([count], exact=z(264), version=3, operation=dot))
        result = self.unit_invoke(["--decode", path, "0"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["exact"], {"t": "Z", "v": str(1 << 2108)})
        for name, data, trailing in (
                ("265 bytes", self.fault_record([count], exact=z(265), version=3, operation=dot), "0"),
                ("other operation", self.fault_record(exact=z(257), version=3), "0"),
                ("dot in version 2", self.fault_record([count], exact=z(257), operation=dot), "0"),
                ("compile-time", self.fault_record([count], exact=z(264), version=3, operation=dot) +
                 b"\x00" * 32, "1")):
            with self.subTest(case=name):
                path.write_bytes(data)
                self.assertEqual(self.unit_invoke(["--decode", path, trailing]).returncode, 7)

    def test_compile_fault_decoder_large_z_bounds(self):
        path = self.out / "compile-record.bin"
        operand = b"\x0f" + struct.pack("<I", 513) + b"\xff" * 512 + b"\x00"
        exact = b"\x0f" + struct.pack("<I", 528) + b"\x00" * 527 + b"\x01"
        path.write_bytes(self.fault_record([operand], exact=exact) + b"\x00" * 32)
        result = self.unit_invoke(["--decode", path, "1"])
        self.assertEqual(result.returncode, 0, result.stderr)
        record = json.loads(result.stdout)
        self.assertEqual(record["operands"], [{"t": "Z", "v": str((1 << 4096) - 1)}])
        self.assertEqual(record["exact"], {"t": "Z", "v": str(1 << 4216)})
        self.assertEqual(self.unit_invoke(["--decode", path, "0"]).returncode, 7)
        bad_operand = b"\x0f" + struct.pack("<I", 514) + b"\x00" * 513 + b"\x01"
        bad_exact = b"\x0f" + struct.pack("<I", 529) + b"\x00" * 528 + b"\x01"
        for data in (self.fault_record([bad_operand]), self.fault_record(exact=bad_exact)):
            path.write_bytes(data)
            self.assertEqual(self.unit_invoke(["--decode", path, "1"]).returncode, 7)

    def test_internal_compiler_fault_retains_record_and_identities(self):
        destination = self.out / "internal compiler fault"
        result = self.unit_invoke(["--internal", destination])
        self.assertEqual(result.stdout, b"")
        error = self.tool_error(result, 7)
        log = pathlib.Path(error["log_path"])
        raw = log.read_bytes()
        retained = json.loads(raw)
        self.assertEqual(raw, canonical(retained) + b"\n")
        self.assertEqual(retained["schema"], "CINT-COMPILER-FAULT-1")
        self.assertEqual(retained["compiler_source_identity"],
                         sha(pathlib.Path(self.values["compiler_sources"]).read_bytes()))
        self.assertEqual(retained["inputs"], {"unit_input.ci": "a" * 64})
        binary = destination / "compiler-fault.bin"
        self.assertEqual(bytes.fromhex(retained["fault_record_hex"]), binary.read_bytes())
        decoded = self.unit_invoke(["--decode", binary, "0"])
        self.assertEqual(decoded.returncode, 0, decoded.stderr)
        self.assertEqual(json.loads(decoded.stdout), retained["fault"])
        fault = retained["fault"]
        self.assertEqual((fault["code"], fault["operation"], fault["file"], fault["line"], fault["column"]),
                         ("E_OVERFLOW", "add.checked.i64", "unit_compiler.ci", 3, 13))
        self.assertEqual(fault["operands"], [{"t": "I64", "v": "9223372036854775807"},
                                            {"t": "I64", "v": "1"}])
        self.assertEqual(fault["exact"], {"t": "Z", "v": "9223372036854775808"})

    def test_broken_stdout_is_environment_error(self):
        read_fd, write_fd = os.pipe()
        os.close(read_fd)
        try:
            process = subprocess.Popen([str(self.exe), "run", "--json", "--cache",
                                        str(self.out / "cache"), str(ROOT / "examples/hello.ci")],
                                       cwd=ROOT, env=self.env, stdin=subprocess.DEVNULL,
                                       stdout=write_fd, stderr=subprocess.PIPE)
        finally:
            os.close(write_fd)
        _, stderr = process.communicate(timeout=120)
        result = subprocess.CompletedProcess(process.args, process.returncode, b"", stderr)
        self.tool_error(result, 5)

    # Task 2.15: `cint build` and `cint test` (SPEC-06 3.3, 3.5; SPEC-09 RCPT-07).
    def command(self, subcommand, args, cwd=ROOT, tc=None, env=None):
        type(self).serial += 1
        name = "%03d-%s" % (self.serial, self._testMethodName)
        command = [str(self.exe), subcommand, "--cache", str(self.out / "cache"),
                   *(["--toolchain", str(tc)] if tc is not None else []), *map(str, args)]
        result = subprocess.run(command, cwd=cwd, env=env or self.env, stdin=subprocess.DEVNULL,
                                capture_output=True, check=False, timeout=300)
        (self.out / (name + ".stdout")).write_bytes(result.stdout)
        (self.out / (name + ".stderr")).write_bytes(result.stderr)
        return result

    def project(self, name, files):
        root = self.out / name
        shutil.rmtree(root, ignore_errors=True)
        for relative, text in files.items():
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_bytes(text)
        return root

    def receipt_of(self, path, kind):
        raw = path.read_bytes()
        receipt = json.loads(raw)
        self.assertEqual(raw, canonical(receipt) + b"\n")
        self.assertEqual(receipt["identity"]["schema"], "cint-receipt-1/" + kind)
        self.assertEqual(receipt["identity"]["kind"], kind)
        self.assertEqual(receipt["observations"]["receipt_identity_sha256"],
                         sha(canonical({"identity": receipt["identity"], "outcome": receipt["outcome"]})))
        return receipt

    def test_test_names_unresolved_extern(self):
        # Issue #501: a module with an extern that no host function serves; the refusal names it.
        root = self.project("unresolved-extern", {
            "ext.ci": b'extern observe U8 f(U8 x);\n\ntest "t" {\n    assert(1 == 1);\n}\n'})
        result = self.command("test", ["--root", root, "ext.ci"])
        self.assertEqual(result.returncode, 4, result.stderr)
        self.assertIn(b"the extern `f` has no host function", result.stderr)

    def test_test_three_tests_fixture(self):
        # Plan task 2.15 acceptance, and each test against `cint_ref run --test` (SPEC-06 1.4 fuel).
        fixture = ROOT / "cli/tests/fixtures/three_tests.ci"
        result = self.command("test", [fixture])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b"")
        lines = result.stdout.decode("ascii").splitlines()
        self.assertEqual(lines[-1], "3 of 3 tests passed")
        self.assertEqual(lines[:-1], ['test three_tests.ci:8 "adds small numbers" ... ok',
                                      'test three_tests.ci:12 "checked add overflows" ... ok',
                                      'test three_tests.ci:17 "adds a negative number" ... ok'])
        result = self.command("test", ["--json", fixture])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b"")
        records = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([r["schema"] for r in records], ["CINT-TEST-1"] * 3)
        for record in records:
            ref = subprocess.run([sys.executable, "-m", "cint_ref", "run", "--test", record["name"], "--fuel",
                                  "1000000000", "--path", "three_tests.ci", str(fixture)], cwd=ROOT / "ref",
                                 env=dict(os.environ, PYTHONPATH=str(ROOT / "ref")), capture_output=True,
                                 check=False, timeout=120)
            fields = dict(v.split(" ", 1) for v in ref.stdout.decode("ascii").splitlines() if " " in v)
            self.assertEqual(fields["fuel-consumed"], record["fuel_consumed"])
            self.assertEqual(fields["outcome"], "value" if record["fault"] is None else "fault")
            if record["fault"] is not None:
                self.assertEqual(fields["fault.code"], record["fault"]["code"])
                self.assertEqual(fields["fault.position"], "%s:%d:%d" % (
                    record["fault"]["file"], record["fault"]["line"], record["fault"]["column"]))

    def test_test_failures_exit_3(self):
        # SPEC-04 LS-235, LS-236, LS-240: each verdict as cint_ref's test_verdict gives it.
        root = self.project("test-failures", {"cases.ci": (
            b'I64 twice(I64 x) {\n    return x * 2;\n}\n\n'
            b'test "assert \\u{e9}\\x41" {\n    assert(twice(2) == 5);\n}\n\n'
            b'test "wrong code" expect_fault E_DIV_ZERO {\n    I64 r = twice(9223372036854775807);\n}\n\n'
            b'test "wrong line" expect_fault E_OVERFLOW at 99 {\n    I64 r = twice(9223372036854775807);\n}\n\n'
            b'test "completes" expect_fault E_OVERFLOW {\n    I64 r = twice(1);\n}\n\n'
            b'test "right line" expect_fault E_OVERFLOW at 2 {\n    I64 r = twice(9223372036854775807);\n}\n')})
        result = self.command("test", [root / "cases.ci"])
        self.assertEqual(result.returncode, 3, result.stderr)
        out = result.stdout.decode("ascii")
        self.assertEqual(out.splitlines()[-1], "1 of 5 tests passed")
        self.assertEqual([line.rsplit(" ", 1)[1] for line in out.splitlines() if line.startswith("test ")],
                         ["FAILED", "FAILED", "FAILED", "FAILED", "ok"])
        self.assertIn("  expected fault E_OVERFLOW; the test completed\n", out)
        self.assertIn("  expected fault E_OVERFLOW at line 99\n", out)
        self.assertIn(b"fault[E_ASSERT]", result.stderr)
        receipt_path = self.out / "test-failures.json"
        result = self.command("test", ["--json", "--receipt", receipt_path, root / "cases.ci"])
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertEqual(result.stderr, b"")
        records = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([(r["name"], r["passed"], r["expect_fault"], r["expect_line"]) for r in records],
                         [("assert \u00e9A", False, None, None), ("wrong code", False, "E_DIV_ZERO", None),
                          ("wrong line", False, "E_OVERFLOW", 99), ("completes", False, "E_OVERFLOW", None),
                          ("right line", True, "E_OVERFLOW", 2)])
        receipt = self.receipt_of(receipt_path, "test")
        self.assertEqual(receipt["identity"]["method"]["fuel_budget"], "1000000000")
        self.assertEqual(receipt["outcome"]["exit_status"], 3)
        self.assertEqual(receipt["outcome"]["kind"], "fail")
        self.assertEqual(receipt["outcome"]["tests"], [{k: v for k, v in r.items() if k != "schema"} for r in records])

    def test_test_error_leaves_test(self):
        # SPEC-04 LS-315, SPEC-06 3.5 (BX12-13): a test that ends with status 6 fails, and its report
        # names the error as `cint run` does; the fake host exits 6 with the injected error record.
        path = self.out / "injected-error.bin"
        path.write_bytes(self.error_record(b"three_tests.ParseError", b"bad_digit", 0x21, 2))
        tc = self.clone_toolchain(self.helper, "fake.toolchain")
        env = dict(self.env, CINT_TEST_MODE="error-file", CINT_TEST_FAULT_FILE=str(path))
        fixture = ROOT / "cli/tests/fixtures/three_tests.ci"
        result = self.command("test", [fixture], tc=tc, env=env)
        self.assertEqual(result.returncode, 3, result.stderr)
        lines = result.stdout.decode("ascii").splitlines()
        self.assertEqual(lines[-1], "0 of 3 tests passed")
        self.assertEqual([line.rsplit(" ", 1)[1] for line in lines if line.startswith("test ")], ["FAILED"] * 3)
        self.assertIn("  expected fault E_OVERFLOW at line 5; an error left the test", lines)
        self.assertEqual(result.stderr, b"error: three_tests.ParseError.bad_digit (tag 2)\n" * 3)
        receipt_path = self.out / "test-error.json"
        result = self.command("test", ["--json", "--receipt", receipt_path, fixture], tc=tc, env=env)
        self.assertEqual((result.returncode, result.stderr), (3, b""))
        records = [json.loads(line) for line in result.stdout.splitlines()]
        error = {"schema": "CINT-ERROR-1", "set": "three_tests.ParseError", "tag": {"t": "U8", "v": "2"},
                 "value": "bad_digit"}
        self.assertEqual([(r["passed"], r["fault"], r["error"]) for r in records], [(False, None, error)] * 3)
        receipt = self.receipt_of(receipt_path, "test")
        self.assertEqual(receipt["outcome"]["tests"], [{k: v for k, v in r.items() if k != "schema"} for r in records])

    def test_test_project_path_byte_order(self):
        # SPEC-04 LS-234: modules in path byte order, tests in source order; DIR/src is the root.
        root = self.project("test-order", {
            "src/main.ci": b'import lib.z;\nimport Alpha;\n\nvoid main() {\n    I64 v = z.f() + Alpha.g();\n'
                           b'    "{v}\\n";\n}\n\ntest "main" {\n    assert(z.f() == 1);\n}\n',
            "src/lib/z.ci": b'export I64 f() {\n    return 1;\n}\n\ntest "z one" {\n    assert(f() == 1);\n}\n\n'
                            b'test "z two" {\n    assert(f() + f() == 2);\n}\n',
            "src/Alpha.ci": b'export I64 g() {\n    return 2;\n}\n\ntest "alpha" {\n    assert(g() == 2);\n}\n'})
        receipt_path = self.out / "test-order.json"
        result = self.command("test", ["--receipt", receipt_path], cwd=root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual([line.split(" ")[1] for line in result.stdout.decode("ascii").splitlines()[:-1]],
                         ["Alpha.ci:5", "lib/z.ci:5", "lib/z.ci:9", "main.ci:9"])
        self.assertEqual(result.stdout.decode("ascii").splitlines()[-1], "4 of 4 tests passed")
        identity = self.receipt_of(receipt_path, "test")["identity"]
        self.assertEqual(identity["lookups"], {"Alpha.ci": True, "lib/z.ci": True})
        self.assertEqual(sorted(identity["source"]["files"]), ["Alpha.ci", "lib/z.ci", "main.ci"])
        self.assertEqual(identity["source"]["files"]["lib/z.ci"], sha((root / "src/lib/z.ci").read_bytes()))
        result = self.command("run", [root / "src/main.ci"])
        self.assertEqual((result.returncode, result.stdout), (0, b"3\n"), result.stderr)
        result = self.command("test", [self.project("no-tests", {"main.ci": b"void main() {\n}\n"})])
        self.assertEqual((result.returncode, result.stdout), (0, b"0 of 0 tests passed\n"), result.stderr)

    def test_build_project_and_lookups(self):
        # SPEC-06 3.3 and SPEC-09 RCPT-07: every lookup is recorded, an absent one as false.
        root = self.project("build-project", {
            "main.ci": b'import util.math;\n\nvoid main() {\n    I64 v = math.twice(21);\n    "{v}\\n";\n}\n',
            "util/math.ci": b'export I64 twice(I64 x) {\n    return x * 2;\n}\n'})
        receipt_path = self.out / "build-project.json"
        result = self.command("build", ["--receipt", receipt_path, root])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b"")
        program = root / "build" / ("main.exe" if CONFIG.leg == "msvc" else "main")
        self.assertIn(("built: " + str(program)).encode("utf-8"), result.stderr)
        ran = subprocess.run([str(program)], capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout), (0, b"42\n"))
        receipt = self.receipt_of(receipt_path, "build")
        self.assertIsNone(receipt["identity"]["method"])
        self.assertEqual(receipt["identity"]["lookups"], {"util/math.ci": True})
        self.assertEqual(receipt["observations"]["executables"]["program"], sha(program.read_bytes()))
        self.assertEqual((receipt["outcome"]["kind"], receipt["outcome"]["exit_status"]), ("built", 0))
        (root / "util/math.ci").write_bytes(b'import util.gone;\n\nexport I64 twice(I64 x) {\n    return x * 2;\n}\n')
        result = self.command("build", ["--json", "--receipt", receipt_path, "--out", self.out / "build-out", root])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual([(r["code"], r["file"], r["line"]) for r in map(json.loads, result.stderr.splitlines())],
                         [("C3009", "util/math.ci", 1)])
        receipt = self.receipt_of(receipt_path, "build")
        self.assertEqual(receipt["identity"]["lookups"], {"util/gone.ci": False, "util/math.ci": True})
        self.assertFalse((self.out / "build-out").exists())

    def test_build_stdlib_lookups(self):
        # SPEC-09 RCPT-07 and SPEC-07 SEC-CAP-13 (ruling OQ-303; rt/OPEN.md RT-OQ-71): an import of
        # one segment absent under the source root is read from the standard library root, `lib`
        # beside cint (tools/cint_bootstrap.py copies the repository's lib/ there) or --stdlib DIR,
        # and the receipt records both probes, the second under `stdlib:<path>`.
        root = self.project("stdlib-default", {"main.ci": b'import fs;\n\nvoid main() {\n    "ok\\n";\n}\n'})
        receipt_path = self.out / "stdlib.json"
        result = self.command("build", ["--receipt", receipt_path, root])
        self.assertEqual(result.returncode, 0, result.stderr)
        receipt = self.receipt_of(receipt_path, "build")
        self.assertEqual(receipt["identity"]["lookups"], {"fs.ci": False, "stdlib:fs.ci": True})
        self.assertEqual(receipt["identity"]["source"]["files"]["stdlib:fs.ci"], sha((ROOT / "lib/fs.ci").read_bytes()))
        self.assertEqual(receipt["identity"]["source"]["files"]["stdlib:fs.ci"],
                         sha((self.exe.parent / "lib/fs.ci").read_bytes()))
        stdlib = self.project("stdlib-root", {"util.ci": b"export I64 twice(I64 x) {\n    return x * 2;\n}\n",
                                              "a/util.ci": b"export I64 twice(I64 x) {\n    return x * 4;\n}\n"})
        root = self.project("stdlib-flag", {
            "main.ci": b'import util;\nimport zz;\n\nvoid main() {\n    I64 v = util.twice(21);\n    "{v}\\n";\n}\n'})
        result = self.command("build", ["--json", "--stdlib", stdlib, "--receipt", receipt_path, root])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual([(r["code"], r["file"], r["line"]) for r in map(json.loads, result.stderr.splitlines())],
                         [("C3009", "main.ci", 2)])
        receipt = self.receipt_of(receipt_path, "build")
        self.assertEqual(receipt["identity"]["lookups"],
                         {"stdlib:util.ci": True, "stdlib:zz.ci": False, "util.ci": False, "zz.ci": False})
        (root / "main.ci").write_bytes(b'import util;\n\nvoid main() {\n    I64 v = util.twice(21);\n    "{v}\\n";\n}\n')
        result = self.command("run", ["--stdlib", stdlib, root / "main.ci"])
        self.assertEqual((result.returncode, result.stdout), (0, b"42\n"), result.stderr)
        # A project module of the name shadows the standard library's; a multi-segment import never probes it.
        (root / "util.ci").write_bytes(b"export I64 twice(I64 x) {\n    return x * 3;\n}\n")
        (root / "main.ci").write_bytes(b'import util;\nimport a.util;\n\nvoid main() {\n    I64 v = util.twice(21);\n    "{v}\\n";\n}\n')
        result = self.command("build", ["--json", "--stdlib", stdlib, "--receipt", receipt_path, root])
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual([(r["code"], r["line"]) for r in map(json.loads, result.stderr.splitlines())], [("C3009", 2)])
        self.assertEqual(self.receipt_of(receipt_path, "build")["identity"]["lookups"], {"a/util.ci": False, "util.ci": True})
        (root / "main.ci").write_bytes(b'import util;\n\nvoid main() {\n    I64 v = util.twice(21);\n    "{v}\\n";\n}\n')
        result = self.command("run", ["--stdlib", stdlib, root / "main.ci"])
        self.assertEqual((result.returncode, result.stdout), (0, b"63\n"), result.stderr)
        result = self.command("build", ["--stdlib", self.out / "no-such-dir", root])
        self.assertEqual(result.returncode, 5, result.stderr)
        self.assertIn(b"cannot open the standard library root", result.stderr)

    def test_wl_service_build_and_unavailable(self):
        # OQ-516 B (SPEC-03 H-7, H-8a; SPEC-07 SEC-OS-10; SPEC-09 EMIT-31): `wl/1` resolves from
        # stdlib:wl.ci, records `-lwayland-client` in observations.cc.flags on Linux only when
        # imported, returns `denied` without its grant, and `unavailable` without WAYLAND_DISPLAY.
        root = self.project("wl-service", {
            "main.ci": b'import wl;\nrequires wl.surface;\nrequires wl.input;\n\n'
                       b'void main(Grants g) {\n'
                       b'    wl.open(g, 0) catch (e) {\n'
                       b'        if (e == wl.WlError.denied) { "denied\\n"; }\n'
                       b'        else if (e == wl.WlError.unavailable) { "unavailable\\n"; }\n'
                       b'        else { "other\\n"; }\n'
                       b'        return;\n'
                       b'    };\n'
                       b'    "opened\\n";\n'
                       b'}\n'})
        env = dict(self.env)
        env.pop("WAYLAND_DISPLAY", None)
        has_wl_dev = True
        if sys.platform.startswith("linux"):
            probe = subprocess.run(
                [self.values["cc"], "-x", "c", "-", "-lwayland-client", "-o", str(self.out / "wl-dev-probe")],
                input=b"#include <wayland-client.h>\nint main(void){return 0;}\n",
                capture_output=True,
            )
            has_wl_dev = probe.returncode == 0
        if sys.platform.startswith("linux") and not has_wl_dev:
            for sub in ("build", "run"):
                res = self.command(sub, [root / "main.ci"], cwd=root, env=env)
                self.assertEqual(res.returncode, 5, res.stderr)
                self.assertIn(b"libwayland-dev", res.stderr)
            return
        receipt_path = self.out / "wl-build.json"
        result = self.command("build", ["--receipt", receipt_path, root / "main.ci"], cwd=root, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        receipt = self.receipt_of(receipt_path, "build")
        self.assertEqual(receipt["identity"]["lookups"], {"stdlib:wl.ci": True, "wl.ci": False})
        if sys.platform.startswith("linux"):
            self.assertIn("-lwayland-client", receipt["observations"]["cc"]["flags"])
            # Simulate a Linux runtime object compiled without <wayland-client.h>:
            # both `cint build` and `cint run` must fail naming libwayland-dev.
            no_wl_o = self.out / "cint_rt_no_wl.o"
            subprocess.run(
                [self.values["cc"], *(v for k, v in self.rows if k == "flag"), "-DCINT_WL_NO_HEADER",
                 f"-I{ROOT / 'rt'}", "-c", str(ROOT / "rt/cint_rt.c"), "-o", str(no_wl_o)],
                check=True,
            )
            tc_src = (self.exe.parent / "cint.toolchain").read_text(encoding="utf-8")
            no_wl_tc = self.out / "no-wl.toolchain"
            no_wl_tc.write_text(
                "\n".join(
                    f"runtime_object {no_wl_o}" if ln.startswith("runtime_object ") else ln
                    for ln in tc_src.splitlines()
                ) + "\n",
                encoding="utf-8",
            )
            for sub in ("build", "run"):
                res = self.command(sub, [root / "main.ci"], cwd=root, tc=no_wl_tc, env=env)
                self.assertEqual(res.returncode, 5, res.stderr)
                self.assertIn(b"libwayland-dev", res.stderr)
                self.assertIn(b"<wayland-client.h>", res.stderr)
        else:
            self.assertNotIn("-lwayland-client", receipt["observations"]["cc"]["flags"])
        result = self.command("run", [root / "main.ci"], cwd=root, env=env)
        self.assertEqual((result.returncode, result.stdout), (0, b"unavailable\n"), result.stderr)
        result = self.command("run", ["--grant", "wl.input", root / "main.ci"], cwd=root, env=env)
        self.assertEqual((result.returncode, result.stdout), (0, b"denied\n"), result.stderr)

    def test_wl_live_compositor_and_pointer_bridges(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("Wayland server test runs on Linux only")
        comp_exe = self.out / "wl_test_compositor"
        cc_res = subprocess.run([self.values["cc"], "-std=c17", "-O2",
                                 str(ROOT / "rt/tests/wl_test_compositor.c"),
                                 "-lwayland-server", "-o", str(comp_exe)], capture_output=True)
        if cc_res.returncode != 0:
            self.skipTest("libwayland-server unavailable: " + cc_res.stderr.decode("utf-8", "replace"))
        import socket, threading
        xdg = pathlib.Path(tempfile.mkdtemp(prefix="cint-wl-", dir="/tmp"))
        os.chmod(xdg, 0o700)
        (xdg / "hypr/test-sig").mkdir(parents=True)
        try:
            root = self.project("wl-live", {
                "grad.ci": rb"""import wl;
requires wl.surface;
wl.WlError!void main(Grants g) {
    I64[16] ev;
    U32[48 * 64] px;
    try wl.open(g, 0);
    I64 w = 0; I64 h = 0; I64 frames = 0;
    while (true) {
        I64 n = try wl.wait(g, 2000, ev);
        for i in 0..n {
            I64 kind = ev[i * 4];
            if (kind == 1) {
                w = ev[i * 4 + 1]; h = ev[i * 4 + 2];
                for y in 0..h { for x in 0..w {
                    U32 r = ((x * 255) / (w - 1)) as U32;
                    U32 b = ((y * 255) / (h - 1)) as U32;
                    px[y * w + x] = 0xFF000000 | (r << 16) | b;
                } }
                try wl.present(g, px, w, 0, 0, w, h);
                frames = 1;
            } else if (kind == 2) {
                if (frames == 1) {
                    for y in 4..12 { for x in 8..20 { px[y * w + x] = 0xFF00FF00; } }
                    try wl.present(g, px, w, 8, 4, 20, 12);
                    frames = 2;
                } else if (frames == 2) {
                    for y in 16..24 { for x in 24..32 { px[y * w + x] = 0xFFFFAA00; } }
                    try wl.present(g, px, w, 24, 16, 32, 24);
                    frames = 3;
                }
            } else if (kind == 6) {
                "closed frames={frames} size={w}x{h}\n";
                return;
            }
        }
    }
}
""",
                "inp.ci": rb"""import wl;
requires wl.surface;
requires wl.input;
void probe(Grants g) {
    I64[3] at;
    wl.pointer(g, at) catch (e) {
        if (e == wl.WlError.denied) { "ptr=denied\n"; return; }
        "ptr=unavailable\n"; return;
    };
    "ptr={at[0]},{at[1]},{at[2]}\n";
}
wl.WlError!void main(Grants g) {
    I64[32] ev;
    U32[48 * 64] px;
    try wl.open(g, 0);
    while (true) {
        I64 n = try wl.wait(g, 2000, ev);
        for i in 0..n {
            I64 k = ev[i * 4];
            "ev={k}:{ev[i * 4 + 1]},{ev[i * 4 + 2]},{ev[i * 4 + 3]}\n";
            if (k == 6) { return; }
        }
        probe(g);
        probe(g);
        try wl.present(g, px, 64, 0, 0, 64, 48);
    }
}
"""})
            base_env = {k: v for k, v in self.env.items() if k not in ("NIRI_SOCKET", "HYPRLAND_INSTANCE_SIGNATURE")}
            base_env["XDG_RUNTIME_DIR"] = str(xdg)

            def run_case(ci_name, sock, frames, mode, run_args=(), env_extra=None):
                comp = subprocess.Popen([str(comp_exe), sock, "64", "48", str(frames), mode],
                                        env=base_env, stdout=subprocess.PIPE, text=True)
                self.assertEqual(comp.stdout.readline().strip(), "READY")
                env = dict(base_env, WAYLAND_DISPLAY=sock, **(env_extra or {}))
                res = self.command("run", [*run_args, root / ci_name], cwd=root, env=env)
                if res.returncode != 0:
                    comp.kill()
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(comp.wait(timeout=5), 0)
                return res.stdout.decode("utf-8")

            self.assertEqual(run_case("grad.ci", "wl-g", 3, "gradient"), "closed frames=3 size=64x48\n")
            out_a = run_case("inp.ci", "wl-a", 1, "input")
            for want in ("ev=1:64,48,1", "ev=3:8576,11328,0", "ev=4:272,1,0", "ev=5:1,0,0", "ev=5:0,0,0", "ptr=8576,11328,0"):
                self.assertIn(want, out_a)
            out_b = run_case("inp.ci", "wl-b", 1, "input", run_args=("--grant", "wl.surface"))
            self.assertNotIn("ev=3:", out_b)
            self.assertIn("ptr=denied", out_b)

            niri_path = str(xdg / "niri.sock")
            nsrv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            nsrv.bind(niri_path); nsrv.listen(2)
            def niri_fn():
                conn, _ = nsrv.accept()
                with conn:
                    for reply in (b'{"Ok":{"CursorPosition":{"output":"eDP-1","x":5.0,"y":5.0}}}\n',
                                  b'{"Ok":{"CursorPosition":{"output":"DP-2","x":12.5,"y":37.25}}}\n'):
                        if not conn.recv(64): break
                        conn.sendall(reply)
                nsrv.close()
            nt = threading.Thread(target=niri_fn, daemon=True); nt.start()
            out_c = run_case("inp.ci", "wl-c", 1, "input", env_extra={"NIRI_SOCKET": niri_path})
            nt.join(timeout=2)
            self.assertIn("ptr=0,0,2\nptr=3200,9536,1", out_c)

            hypr_path = str(xdg / "hypr/test-sig/.socket.sock")
            hsrv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            hsrv.bind(hypr_path); hsrv.listen(6)
            def hypr_fn():
                cidx = 0
                cpos = (b'{"x":500.0,"y":-100.0}', b'{"x":1100.5,"y":-99.75}')
                for _ in range(3):
                    conn, _ = hsrv.accept()
                    with conn:
                        cmd = conn.recv(64)
                        if cmd == b"j/monitors":
                            conn.sendall(b'[{"id":0,"name":"DP-2","x":1080,"y":-120,"activeWorkspace":{"id":1,"name":"1"}}]')
                        elif cmd == b"j/cursorpos":
                            conn.sendall(cpos[min(cidx, 1)])
                            cidx += 1
                hsrv.close()
            ht = threading.Thread(target=hypr_fn, daemon=True); ht.start()
            out_d = run_case("inp.ci", "wl-d", 1, "input", env_extra={"HYPRLAND_INSTANCE_SIGNATURE": "test-sig"})
            ht.join(timeout=2)
            self.assertIn("ptr=0,0,2\nptr=5248,5184,1", out_d)
            # WL-4: record grad.ci live against wl_test_compositor, then replay without a display
            # or libwayland-client and verify every wl/1.present request is 101 bytes (32-byte SHA-256).
            bres = subprocess.run([str(self.exe), "build", "--cache", str(root / "rec-cache"), "--out",
                                   str(root / "grad-bin"), str(root / "grad.ci")], cwd=root, env=base_env, capture_output=True)
            self.assertEqual(bres.returncode, 0, bres.stderr)
            stage0 = next((root / "rec-cache").glob("*/run-0/out.stage-0"))
            cint_wl_c = next((root / "rec-cache").glob("*/run-0/bin/cint-wl.c"))
            prog_no_main = root / "prog_no_main.c"
            prog_no_main.write_text(
                (stage0 / "cint-program.c").read_text(encoding="utf-8").replace("int main(", "int cint_gen_main(", 1),
                encoding="utf-8",
            )
            drv_c = root / "rec_drv.c"
            drv_c.write_text(
                '#include "cint_rt.h"\n#include "cint_state.h"\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
                'extern const cint_program cg_program;\nextern const cint_observer cint_observer_desc;\n'
                'extern const cint_host_desc cint_imports_desc;\n'
                'extern cint_status cg_4_grad_run(cint_ctx *ctx, int64_t fuel);\n'
                'static const cint_state_table empty_st = {0u, 0u, NULL, NULL};\n'
                'static cint_status fw(void *u, const uint8_t *p, size_t n) {'
                ' return n == 0u || fwrite(p, 1u, n, (FILE *)u) == n ? CINT_OK : CINT_RESOURCE; }\n'
                'static cint_ctx *mk(int grant) {\n'
                ' cint_ctx_config c; cint_ctx *x = NULL; memset(&c, 0, sizeof c); c.size = (uint32_t)sizeof c;\n'
                ' c.program = &cg_program; c.imports = &cint_imports_desc; c.output = fw; c.output_user = stdout;\n'
                ' if (grant) { c.grants = (const uint8_t *)"wl.surface"; c.grants_length = 10u; }\n'
                ' if (cint_ctx_create(&c, &x) != CINT_OK || cint_ctx_bind_state(x, &empty_st) != CINT_OK) return NULL;\n'
                ' return x;\n}\n'
                'int main(int argc, char **argv) {\n'
                ' if (argc != 3) return 2;\n'
                ' if (strcmp(argv[1], "record") == 0) {\n'
                '  FILE *f = fopen(argv[2], "wb"); cint_sink s = {fw, f}; cint_recorder *r = NULL; cint_ctx *x = mk(1);\n'
                '  if (!f || !x || cint_rec_begin(x, &cint_observer_desc, NULL, 0u, CINT_RECORD_FULL, &s, &r) != CINT_OK) return 3;\n'
                '  cint_status st = cint_rec_main(r, cg_4_grad_run, CINT_FUEL_UNBOUNDED), en = cint_rec_end(r);\n'
                '  fclose(f); cint_ctx_destroy(x); return (st == CINT_OK && en == CINT_OK) ? 0 : 4;\n'
                ' }\n'
                ' FILE *f = fopen(argv[2], "rb"); if (!f) return 3; fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);\n'
                ' uint8_t *buf = (uint8_t *)malloc((size_t)sz); if (!buf || fread(buf, 1u, (size_t)sz, f) != (size_t)sz) return 3;\n'
                ' fclose(f); cint_recording_info info; cint_recording_event ev; int pres = 0;\n'
                ' if (cint_recording_decode(buf, (size_t)sz, &info) != CINT_OK) return 5;\n'
                ' memset(&ev, 0, sizeof ev);\n'
                ' while (cint_recording_next(&info, &ev) == CINT_OK) {\n'
                '  if (ev.kind == CINT_EVENT_EFFECT && ev.name.len == 12u && memcmp(ev.name.bytes, "wl/1.present", 12u) == 0) {\n'
                '   if (ev.data_len != 101u) return 6;\n'
                '   pres++;\n'
                '  }\n'
                ' }\n'
                ' if (pres != 3 || cint_recording_decode(buf, (size_t)sz, &info) != CINT_OK) return 7;\n'
                ' cint_ctx *x = mk(0); cint_replay_config rc; cint_replay_report rp;\n'
                ' memset(&rc, 0, sizeof rc); rc.size = (uint32_t)sizeof rc; rc.entries = &cint_observer_desc;\n'
                ' rc.main_fn = cg_4_grad_run; rc.echo = 1u;\n'
                ' int ok = x && cint_replay(x, &info, &rc, &rp) == CINT_OK && rp.status == CINT_OK;\n'
                ' cint_ctx_destroy(x); free(buf); return ok ? 0 : 8;\n'
                '}\n',
                encoding="utf-8",
            )
            rt_srcs = [str(ROOT / "rt" / n) for n in ("cint_rt.c", "cint_state.c", "cint_rec.c")]
            gen_srcs = [str(stage0 / "wl.c"), str(stage0 / "grad.c"), str(prog_no_main), str(drv_c)]
            rec_exe = root / "wl_rec_exe"
            rep_exe = root / "wl_rep_exe"
            subprocess.run([self.values["cc"], "-std=c17", "-O2", f"-I{ROOT / 'rt'}", *rt_srcs, *gen_srcs,
                            str(cint_wl_c), "-lwayland-client", "-lpthread", "-o", str(rec_exe)], check=True)
            subprocess.run([self.values["cc"], "-std=c17", "-O2", f"-I{ROOT / 'rt'}", *rt_srcs, *gen_srcs,
                            "-lpthread", "-o", str(rep_exe)], check=True)
            rec_file = root / "grad.cirec"
            comp = subprocess.Popen([str(comp_exe), "wl-rec", "64", "48", "3", "gradient"],
                                    env=base_env, stdout=subprocess.PIPE, text=True)
            self.assertEqual(comp.stdout.readline().strip(), "READY")
            r_rec = subprocess.run([str(rec_exe), "record", str(rec_file)],
                                   env=dict(base_env, WAYLAND_DISPLAY="wl-rec"), capture_output=True, text=True)
            self.assertEqual(comp.wait(timeout=5), 0)
            self.assertEqual(r_rec.returncode, 0, r_rec.stderr)
            self.assertEqual(r_rec.stdout, "closed frames=3 size=64x48\n")
            headless_env = {k: v for k, v in base_env.items() if k != "WAYLAND_DISPLAY"}
            r_rep = subprocess.run([str(rep_exe), "replay", str(rec_file)],
                                   env=headless_env, capture_output=True, text=True)
            self.assertEqual(r_rep.returncode, 0, r_rep.stderr)
            self.assertEqual(r_rep.stdout, "closed frames=3 size=64x48\n")
            # Distributions without the application tree still run the direct service probes.
            with_apps = (ROOT / "apps").is_dir()
            if with_apps:
                wb_out = root / "wb-app"
                wb_build = subprocess.run(
                    [str(self.exe), "build", "--cache", str(root / "wb-cache"), "--frame-arena", "12000000",
                     "--root", str(ROOT / "apps/wakeboard"), "--out", str(wb_out), "main.ci"],
                    cwd=ROOT, env=base_env, capture_output=True,
                )
                self.assertEqual(wb_build.returncode, 0, wb_build.stderr)
                comp = subprocess.Popen([str(comp_exe), "wl-wb", "320", "180", "4", "frames"],
                                        env=base_env, stdout=subprocess.PIPE, text=True)
                self.assertEqual(comp.stdout.readline().strip(), "READY")
                wb_run = subprocess.run([str(wb_out / "main"), "--", "--demo"],
                                        env=dict(base_env, WAYLAND_DISPLAY="wl-wb"),
                                        capture_output=True, text=True, timeout=15)
                wb_frames = [ln.strip() for ln in comp.stdout.read().splitlines() if ln.startswith("FRAME ")]
                self.assertEqual(comp.wait(timeout=5), 0)
                self.assertEqual(wb_run.returncode, 0, wb_run.stderr)
                self.assertEqual(len(wb_frames), 4)
                self.assertGreaterEqual(len({ln.split()[2] for ln in wb_frames}), 3, wb_frames)
            # Fresh buffer zeroes outside the presented rectangle (never reads unrecorded pixels).
            (root / "partial.ci").write_bytes(
                b'import wl;\nrequires wl.surface;\nwl.WlError!void main(Grants g) {\n'
                b' I64[16] ev; U32[48 * 64] px;\n'
                b' for i in 0..(48 * 64) { px[i] = 0xFFDEADBE; }\n'
                b' for y in 4..12 { for x in 8..20 { px[y * 64 + x] = 0xFF112233; } }\n'
                b' try wl.open(g, 0);\n'
                b' while (true) {\n'
                b'  I64 n = try wl.wait(g, 2000, ev);\n'
                b'  for i in 0..n {\n'
                b'   if (ev[i * 4] == 1) { try wl.present(g, px, 64, 8, 4, 20, 12); }\n'
                b'   else if (ev[i * 4] == 6) { return; }\n'
                b'  }\n'
                b' }\n}\n'
            )
            comp = subprocess.Popen([str(comp_exe), "wl-p1", "64", "48", "1", "frames"],
                                    env=base_env, stdout=subprocess.PIPE, text=True)
            self.assertEqual(comp.stdout.readline().strip(), "READY")
            p1_res = self.command("run", [root / "partial.ci"], cwd=root, env=dict(base_env, WAYLAND_DISPLAY="wl-p1"))
            p1_lines = [ln.strip() for ln in comp.stdout.read().splitlines() if ln.startswith("FRAME ")]
            self.assertEqual(comp.wait(timeout=5), 0)
            self.assertEqual(p1_res.returncode, 0, p1_res.stderr)
            want_buf = bytearray(64 * 48 * 4)
            for y in range(4, 12):
                for x in range(8, 20):
                    off = (y * 64 + x) * 4
                    want_buf[off:off + 4] = (0xFF112233).to_bytes(4, "little")
            fnv = 14695981039346656037
            for b_val in want_buf:
                fnv = ((fnv ^ b_val) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
            self.assertEqual(p1_lines, [f"FRAME 1 {fnv:016x}"])

            if with_apps:
                # Oversized output (10240 > MAX_AXIS = 8192) keeps row_w == 10240, caps drawn area, never faults.
                comp = subprocess.Popen([str(comp_exe), "wl-wide", "10240", "144", "2", "frames"],
                                        env=base_env, stdout=subprocess.PIPE, text=True)
                self.assertEqual(comp.stdout.readline().strip(), "READY")
                wb_wide = subprocess.run([str(wb_out / "main"), "--", "--demo"],
                                         env=dict(base_env, WAYLAND_DISPLAY="wl-wide"),
                                         capture_output=True, text=True, timeout=15)
                wide_frames = [ln.strip() for ln in comp.stdout.read().splitlines() if ln.startswith("FRAME ")]
                self.assertEqual(comp.wait(timeout=5), 0)
                self.assertEqual(wb_wide.returncode, 0, wb_wide.stderr)
                self.assertEqual(len(wide_frames), 2)
            # V3 surface at scale 2 rounds damage endpoints outward:
            # buffer x=[1,3), y=[1,5) -> surface x=0, y=0, w=ceil(3/2)-floor(1/2)=2, h=ceil(5/2)-floor(1/2)=3.
            (root / "v3dmg.ci").write_bytes(
                b'import wl;\nrequires wl.surface;\nwl.WlError!void main(Grants g) {\n'
                b' I64[16] ev; U32[48 * 64] px;\n'
                b' try wl.open(g, 0);\n'
                b' while (true) {\n'
                b'  I64 n = try wl.wait(g, 2000, ev);\n'
                b'  for i in 0..n {\n'
                b'   if (ev[i * 4] == 1) { try wl.present(g, px, 64, 1, 1, 3, 5); }\n'
                b'   else if (ev[i * 4] == 6) { return; }\n'
                b'  }\n'
                b' }\n}\n'
            )
            comp = subprocess.Popen([str(comp_exe), "wl-v3s2", "32", "24", "1", "v3scale2"],
                                    env=base_env, stdout=subprocess.PIPE, text=True)
            self.assertEqual(comp.stdout.readline().strip(), "READY")
            v3_res = self.command("run", [root / "v3dmg.ci"], cwd=root, env=dict(base_env, WAYLAND_DISPLAY="wl-v3s2"))
            v3_dmg = [ln.strip() for ln in comp.stdout.read().splitlines() if ln.startswith("DAMAGE ")]
            self.assertEqual(comp.wait(timeout=5), 0)
            self.assertEqual(v3_res.returncode, 0, v3_res.stderr)
            self.assertEqual(v3_dmg, ["DAMAGE 0 0 2 3"])

            # A configure dispatched after `wait` returned (here: left queued
            # behind a one-row event buffer) makes the old-size `present` return `busy`, not a
            # boundary fault; the next `wait` delivers the configure and the new size presents.
            (root / "resize.ci").write_bytes(
                b'import wl;\nrequires wl.surface;\nwl.WlError!void main(Grants g) {\n'
                b' I64[4] ev; U32[48 * 64] px;\n'
                b' I64 cw = 0; I64 ch = 0; I64 dones = 0;\n'
                b' try wl.open(g, 0);\n'
                b' while (true) {\n'
                b'  I64 n = try wl.wait(g, 2000, ev);\n'
                b'  if (n == 1 && ev[0] == 1) { cw = ev[1]; ch = ev[2]; try wl.present(g, px, cw, 0, 0, cw, ch); }\n'
                b'  else if (n == 1 && ev[0] == 2) {\n'
                b'   dones += 1;\n'
                b'   if (dones == 1) {\n'
                b'    wl.present(g, px, cw, 0, 0, cw, ch) catch (e) {\n'
                b'     if (e != wl.WlError.busy) { return e; }\n'
                b'     "BUSY {cw}\\n";\n'
                b'    };\n'
                b'   }\n'
                b'  }\n'
                b'  else if (n == 1 && ev[0] == 6) { return; }\n'
                b' }\n}\n'
            )
            comp = subprocess.Popen([str(comp_exe), "wl-rsz", "64", "48", "2", "resize"],
                                    env=base_env, stdout=subprocess.PIPE, text=True)
            self.assertEqual(comp.stdout.readline().strip(), "READY")
            rsz_res = self.command("run", [root / "resize.ci"], cwd=root, env=dict(base_env, WAYLAND_DISPLAY="wl-rsz"))
            rsz_frames = [ln.strip() for ln in comp.stdout.read().splitlines() if ln.startswith("FRAME ")]
            self.assertEqual(comp.wait(timeout=5), 0)
            self.assertEqual(rsz_res.returncode, 0, rsz_res.stderr)
            self.assertIn(b"BUSY 64", rsz_res.stdout)
            self.assertEqual(len(rsz_frames), 2, rsz_frames)

            if with_apps:
                # Wakeboard starts with niri cursor on another output (eDP-1) across
                # all 8 quiet frames, stays on the 50 ms bridge timer (ST_BRIDGED == 1 via at[2] == 2), and
                # wakes when the cursor enters DP-2.
                niri_wake_path = str(xdg / "niri-wake.sock")
                nwsrv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                nwsrv.bind(niri_wake_path); nwsrv.listen(2)
                def niri_wake_fn():
                    conn, _ = nwsrv.accept()
                    replies = (
                        [b'{"Ok":{"CursorPosition":{"output":"eDP-1","x":10.0,"y":10.0}}}\n'] * 10
                        + [
                            b'{"Ok":{"CursorPosition":{"output":"DP-2","x":60.0,"y":120.0}}}\n',
                            b'{"Ok":{"CursorPosition":{"output":"DP-2","x":120.0,"y":90.0}}}\n',
                            b'{"Ok":{"CursorPosition":{"output":"DP-2","x":180.0,"y":60.0}}}\n',
                            b'{"Ok":{"CursorPosition":{"output":"DP-2","x":220.0,"y":40.0}}}\n',
                        ]
                    )
                    idx = 0
                    with conn:
                        while True:
                            if not conn.recv(64):
                                break
                            conn.sendall(replies[min(idx, len(replies) - 1)])
                            idx += 1
                    nwsrv.close()
                nwt = threading.Thread(target=niri_wake_fn, daemon=True); nwt.start()
                comp = subprocess.Popen([str(comp_exe), "wl-wake", "320", "180", "11", "frames"],
                                        env=base_env, stdout=subprocess.PIPE, text=True)
                self.assertEqual(comp.stdout.readline().strip(), "READY")
                wb_wake = subprocess.run([str(wb_out / "main")],
                                         env=dict(base_env, WAYLAND_DISPLAY="wl-wake", NIRI_SOCKET=niri_wake_path),
                                         capture_output=True, text=True, timeout=15)
                wake_frames = [ln.strip() for ln in comp.stdout.read().splitlines() if ln.startswith("FRAME ")]
                self.assertEqual(comp.wait(timeout=5), 0)
                nwt.join(timeout=2)
                self.assertEqual(wb_wake.returncode, 0, wb_wake.stderr)
                self.assertEqual(len(wake_frames), 11)
                self.assertGreater(len({ln.split()[2] for ln in wake_frames[8:]}), 1, wake_frames)
        finally:
            shutil.rmtree(xdg, ignore_errors=True)

    def test_build_library(self):
        # `cint build --lib` (SPEC-06 3.1; box 10 default BX10-07): one shared library per program,
        # exporting the cx wrappers, the cm descriptors, the library descriptor (SPEC-03 A-19),
        # the observer symbols, and the runtime's host functions (CINT_RT_API in rt/cint_rt.h and
        # rt/cint_rt_host.h, which it includes; RT-OQ-47), and nothing else (SPEC-09 EMIT-31).
        sys.path.insert(0, str(ROOT / "tools"))
        import cint_check as cc
        root = self.project("build-lib", {
            "shapes.ci": b'import util.math;\n\nexport I64 twice(I64 x) {\n    return math.twice(x);\n}\n\n'
                         b'export I64 first(in I64[_] a) {\n    return a[0];\n}\n',
            "util/math.ci": b'export I64 twice(I64 x) {\n    return x * 2;\n}\n',
            "main.ci": b'void main() {\n}\n',
            "grid.ci": b'export I64 corner[h, w](in I64[h, w] g) {\n    return g[0, 0];\n}\n\n'
                       b'export kernel scale[n](in I64[n] x, out I64[n] y) over [i: n] {\n    y[i] = x[i] * 2;\n}\n'})
        result = self.command("build", ["--lib", "--out", self.out / "build-lib-out", "shapes.ci"], cwd=root)
        self.assertEqual(result.returncode, 0, result.stderr)
        library = self.out / "build-lib-out" / {"msvc": "shapes.dll"}.get(
            CONFIG.leg, "libshapes" + (".dylib" if sys.platform == "darwin" else ".so"))
        self.assertIn(("built: " + str(library)).encode("utf-8"), result.stderr)
        header = "".join((ROOT / "rt" / name).read_text(encoding="utf-8") for name in ("cint_rt.h", "cint_rt_host.h"))
        host = set(re.findall(r"^CINT_RT_API [^(]*?\b(cint_\w+)\(", header, re.M))
        self.assertIn("cint_fault_get", host)
        tool = cc.Toolchain(CONFIG.leg, "0", "portable", False)
        exports = tool.exports(library)
        self.assertEqual(exports - host, {"cx_6_shapes_5_twice", "cx_6_shapes_5_first", "cm_6_shapes",
                                          "cm_12_util_x2Fmath", "cint_library_desc", "cint_program_abi",
                                          "cint_observer_desc", "cint_imports_desc"})
        self.assertEqual(host - exports, set())
        # A second build of the same source runs in another run directory and gives the same bytes:
        # no build path, link time or random UUID enters the library.
        result = self.command("build", ["--lib", "--out", self.out / "build-lib-again", "shapes.ci"], cwd=root)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.out / "build-lib-again" / library.name).read_bytes(), library.read_bytes())
        self.tool_error(self.command("build", ["--json", "--lib", "main.ci"], cwd=root), 4)
        # A view of rank 2 and an exported kernel have wrappers since box 10 unit 3 (compiler/OPEN.md
        # CINTC-OQ-58 item 8; rt/OPEN.md RT-OQ-38, RT-OQ-40).
        result = self.command("build", ["--lib", "--out", self.out / "build-lib-grid", "grid.ci"], cwd=root)
        self.assertEqual(result.returncode, 0, result.stderr)
        library = self.out / "build-lib-grid" / {"msvc": "grid.dll"}.get(
            CONFIG.leg, "libgrid" + (".dylib" if sys.platform == "darwin" else ".so"))
        self.assertEqual(tool.exports(library) - host, {"cx_4_grid_6_corner", "cx_4_grid_5_scale", "cm_4_grid",
                                                        "cint_library_desc", "cint_program_abi",
                                                        "cint_observer_desc", "cint_imports_desc"})
        self.tool_error(self.command("run", ["--json", "--lib", root / "shapes.ci"]), 4)

    def test_build_library_header(self):
        # `cint build --lib` writes <name>.h beside the library (rt/OPEN.md RT-OQ-65): a declaration
        # of each symbol the library exports besides the runtime's, with the export it names, under
        # extern "C". A C and a C++ host compile it with this leg's flags; on Linux both run, and
        # cint_site_resolve, a host function since then, turns the fault's sites into positions.
        sys.path.insert(0, str(ROOT / "tools"))
        import cint_check as cc
        root = self.project("build-lib-header", {
            "shapes.ci": b'import util.math;\n\nexport I64 twice(I64 x) {\n    return math.twice(x);\n}\n',
            "util/math.ci": b'export I64 twice(I64 x) {\n    return x * 2;\n}\n'})
        out = self.out / "build-lib-header-out"
        result = self.command("build", ["--lib", "--out", out, "shapes.ci"], cwd=root)
        self.assertEqual(result.returncode, 0, result.stderr)
        msvc = CONFIG.leg == "msvc"
        library = out / ("shapes.dll" if msvc else "libshapes" + (".dylib" if sys.platform == "darwin" else ".so"))
        header = (out / "shapes.h").read_text(encoding="utf-8")
        declared = re.findall(r"^(?:extern )?CINT_LIB_IMPORT .*?(\w+)(?:\(.*\))?;$", header, re.M)
        self.assertIn('#ifdef __cplusplus\nextern "C" {\n#endif\n', header)
        self.assertIn("/* shapes.twice */\nCINT_LIB_IMPORT cint_status cx_6_shapes_5_twice(cint_ctx *ctx, "
                      "int64_t fuel, int64_t p_x, int64_t *result);\n", header)
        self.assertIn("/* util.math */\nextern CINT_LIB_IMPORT const cint_module_info cm_12_util_x2Fmath;\n", header)
        rt = "".join((ROOT / "rt" / name).read_text(encoding="utf-8") for name in ("cint_rt.h", "cint_rt_host.h"))
        host = set(re.findall(r"^CINT_RT_API [^(]*?\b(cint_\w+)\(", rt, re.M))
        self.assertIn("cint_site_resolve", host)
        tool = cc.Toolchain(CONFIG.leg, "0", "portable", False)
        self.assertEqual(sorted(declared), sorted(tool.exports(library) - host))
        flags = [value for key, value in self.rows if key == "flag"]
        cxx = [f for f in flags if not f.startswith(("/std:", "-std="))] + (
            ["/TP", "/std:c++17"] if msvc else ["-x", "c++", "-std=c++17"])
        include = [("/I" if msvc else "-I") + str(p) for p in (self.values["include"], out)]
        expect = (b"twice 21: 0 42\ntwice max: 1\ncode 1\nat: util/math.ci:2:14 mul.checked.i64\n"
                  b"call: shapes.ci:4:17 call.enter\nno site: 0 0\n")
        for lang, options in (("c", flags), ("cxx", cxx)):
            with self.subTest(lang=lang):
                obj = self.out / ("lib_host_%s%s" % (lang, ".obj" if msvc else ".o"))
                command = [self.values["cc"], *options, *include, "/c" if msvc else "-c",
                           str(ROOT / "cli/tests/fixtures/lib_host.c"), *(["/Fo" + str(obj)] if msvc else ["-o", str(obj)])]
                build = subprocess.run(command, cwd=self.out, env=self.env, capture_output=True, check=False, timeout=60)
                self.assertEqual(build.returncode, 0, (build.stdout + build.stderr).decode("utf-8", "replace"))
                if not sys.platform.startswith("linux"):
                    continue
                exe = self.out / ("lib_host_" + lang)
                command = [self.values["cc"], *flags, str(obj), "-L" + str(out), "-lshapes", "-Wl,-rpath," + str(out),
                           "-o", str(exe)]
                build = subprocess.run(command, cwd=self.out, env=self.env, capture_output=True, check=False, timeout=60)
                self.assertEqual(build.returncode, 0, (build.stdout + build.stderr).decode("utf-8", "replace"))
                ran = subprocess.run([str(exe)], cwd=self.out, env=self.env, capture_output=True, check=False, timeout=60)
                self.assertEqual((ran.returncode, ran.stdout), (0, expect), ran.stderr)

    def test_build_lib_externs(self):
        # I/O services lane U2 (SPEC-03 A-10, A-15; rt/OPEN.md RT-OQ-70; compiler/OPEN.md CINTC-OQ-66):
        # a program with externs builds as a library whose header declares the import descriptor
        # cint_imports_desc; a host (cli/tests/fixtures/extern_host.c) fills its host table from
        # the descriptor's rows, enters the exports, and sees the host's refusal and a result
        # outside the declared type as faults, a table that lacks a function or declares another
        # class refused at context creation, and an unresolved call faulted when it passes no
        # descriptor. On Linux the host runs; elsewhere it compiles.
        root = self.project("build-lib-externs", {
            "externs.ci": (ROOT / "compiler/tests/golden/externs.ci").read_bytes()})
        out = self.out / "build-lib-externs-out"
        result = self.command("build", ["--lib", "--out", out, "externs.ci"], cwd=root)
        self.assertEqual(result.returncode, 0, result.stderr)
        msvc = CONFIG.leg == "msvc"
        header = (out / "externs.h").read_text(encoding="utf-8")
        self.assertIn("extern CINT_LIB_IMPORT const cint_host_desc cint_imports_desc;\n", header)
        self.assertIn("CINT_LIB_IMPORT cint_status cx_7_externs_5_flush(cint_ctx *ctx, int64_t fuel);\n", header)
        flags = [value for key, value in self.rows if key == "flag"]
        include = [("/I" if msvc else "-I") + str(p) for p in (self.values["include"], out)]
        obj = self.out / ("extern_host" + (".obj" if msvc else ".o"))
        command = [self.values["cc"], *flags, *include, "/c" if msvc else "-c",
                   str(ROOT / "cli/tests/fixtures/extern_host.c"), *(["/Fo" + str(obj)] if msvc else ["-o", str(obj)])]
        build = subprocess.run(command, cwd=self.out, env=self.env, capture_output=True, check=False, timeout=60)
        self.assertEqual(build.returncode, 0, (build.stdout + build.stderr).decode("utf-8", "replace"))
        if not sys.platform.startswith("linux"):
            return
        exe = self.out / "extern_host"
        command = [self.values["cc"], *flags, str(obj), "-L" + str(out), "-lexterns", "-Wl,-rpath," + str(out),
                   "-o", str(exe)]
        build = subprocess.run(command, cwd=self.out, env=self.env, capture_output=True, check=False, timeout=60)
        self.assertEqual(build.returncode, 0, (build.stdout + build.stderr).decode("utf-8", "replace"))
        ran = subprocess.run([str(exe)], cwd=self.out, env=self.env, capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout), (0, EXTERN_HOST_STDOUT), ran.stderr)

    def test_imported_module_variables(self):
        # G-C2 review COR-2 and COR-6: `alias.x` reads and writes an exported module-level
        # variable in its module's state (`cint_ref`: 18 4, fuel 3); C5012 (LS-122) where this
        # module decides it, C9102 where it rests on what an imported function writes.
        root = self.project("imported-vars", {
            "lib/state.ci": b'export I64 counter = 3;\nI64 hidden = 0;\n\nexport void add(I64 v) {\n'
                            b'    counter += v;\n    hidden += 1;\n}\n',
            "main.ci": b'import lib.state;\n\nI64 mine = 4;\n\nvoid put(I64 v) {\n    state.counter = v;\n}\n\n'
                       b'void main() {\n    state.counter += 2;\n    state.add(mine);\n    put(state.counter * 2);\n'
                       b'    "{state.counter} {mine}\\n";\n}\n',
            "direct.ci": b'import lib.state;\n\nvoid put(I64 v) {\n    state.counter = v + 1;\n}\n\n'
                         b'void main() {\n    put(state.counter);\n}\n',
            "imported.ci": b'import lib.state;\n\nvoid main() {\n    state.add(state.counter);\n}\n'})
        result = self.command("run", [root / "main.ci"])
        self.assertEqual((result.returncode, result.stdout), (0, b"18 4\n"), result.stderr)
        for name, want in (("direct.ci", ("C5012", "direct.ci", 8, 9)),
                           ("imported.ci", ("C9102", "imported.ci", 4, 15))):
            with self.subTest(name=name):
                result = self.command("run", ["--json", root / name])
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual([(r["code"], r["file"], r["line"], r["column"])
                                  for r in map(json.loads, result.stderr.splitlines())], [want])

    def test_cross_module_calls(self):
        # Bugfix pass B1 (#505, #506; compiler/OPEN.md CINTC-OQ-79): a call of an imported function
        # whose result is an error union of its module's set, with `catch` and `try`, and a `Grants`
        # handle passed to a function of another module that calls a service with it. The forms
        # left out are C9102 with a message that names the limit (SPEC-04 C9102).
        root = self.project("cross-module", {
            "lib/a.ci": b'export error E { bad }\n\nexport E!I64 f(I64 n) {\n    if (n < 0) {\n'
                        b'        return E.bad;\n    }\n    return n;\n}\n\nexport I64 g(E e) {\n    return 1;\n}\n',
            "lib/e.ci": b'import console;\n\nexport I64 take(Grants g, I64 x) {\n    return x + 1;\n}\n\n'
                        b'export I64 say(Grants g, in U8[] bytes) {\n    console.write(g, bytes) catch (e) {\n'
                        b'        return -1;\n    };\n    return 0;\n}\n',
            "main.ci": b'import lib.a;\n\na.E!I64 twice(I64 n) {\n    I64 v = try a.f(n);\n    return v * 2;\n}\n\n'
                       b'void main() {\n    I64 x = a.f(3) catch -1;\n    I64 y = a.f(-3) catch -1;\n'
                       b'    I64 z = twice(4) catch -1;\n    "{x} {y} {z}\\n";\n}\n',
            "grants.ci": b'import lib.e;\n\nvoid main(Grants g) {\n    I64 r = e.say(g, "hi\\n");\n'
                         b'    "{e.take(g, 1)} {r}\\n";\n}\n',
            "set_param.ci": b'import lib.a;\n\nvoid main() {\n    I64 x = a.g(a.E.bad);\n    "{x}\\n";\n}\n',
            "two_sets.ci": b'import lib.a;\n\nerror L { mine }\n\nL!I64 h() {\n    return try a.f(3);\n}\n\n'
                           b'void main() {\n    I64 x = h() catch -1;\n    "{x}\\n";\n}\n'})
        for name, want in (("main.ci", b"3 -1 8\n"), ("grants.ci", b"hi\n2 0\n")):
            with self.subTest(name=name):
                result = self.command("run", [root / name])
                self.assertEqual((result.returncode, result.stdout), (0, want), result.stderr)
        for name, want, limit in (("set_param.ci", ("C9102", "set_param.ci", 4, 15), "from another module"),
                                  ("two_sets.ci", ("C9102", "two_sets.ci", 6, 12), "error sets of two modules")):
            with self.subTest(name=name):
                result = self.command("run", ["--json", root / name])
                self.assertEqual(result.returncode, 2, result.stderr)
                rows = list(map(json.loads, result.stderr.splitlines()))
                self.assertEqual([(r["code"], r["file"], r["line"], r["column"]) for r in rows], [want])
                self.assertIn(limit, rows[0]["message"])

    def test_build_and_test_usage(self):
        # A module without main or script statements has tests but no program.
        for subcommand, args in (("build", ["--root", ROOT, "examples"]), ("test", ["a.ci", "b.ci"]),
                                 ("test", ["--out", "x", "a.ci"]), ("build", [ROOT / "cli/tests/fixtures/three_tests.ci"]),
                                 ("run", [ROOT / "cli/tests/fixtures/three_tests.ci"])):
            with self.subTest(subcommand=subcommand, args=args):
                self.tool_error(self.command(subcommand, ["--json", *args]), 4)

    ARENA_PROJECT = {"big.ci": b'void main() {\n    U8[3000000] a;\n    a[2999999] = 7;\n    "{a[2999999]}\\n";\n}\n'}

    def test_frame_arena_and_receipt_method(self):
        # Ruling OQ-308 A (rt/OPEN.md RT-OQ-78): `run --frame-arena N` sets the frame-arena capacity
        # to N elements, and the run receipt's method records it in bytes, with the grants' capability
        # texts and whether the program reads this stdin (SPEC-06 3.4a, 12.2).
        root = self.project("frame-arena", self.ARENA_PROJECT)
        fault = self.one_json(self.invoke(["--json", root / "big.ci"]), "CINT-FAULT-1", 1)
        self.assertEqual((fault["code"], fault["operation"]), ("E_BOUNDS", "arena.alloc"))
        self.assertEqual(fault["operands"][-1], {"t": "I64", "v": "2097152"})
        fault = self.one_json(self.invoke(["--json", "--frame-arena", "2999999", root / "big.ci"]), "CINT-FAULT-1", 1)
        self.assertEqual((fault["code"], fault["operands"][-1]), ("E_BOUNDS", {"t": "I64", "v": "2999999"}))
        receipt_path = self.out / "frame-arena.json"
        data = self.out / "frame-arena-data"
        data.mkdir(exist_ok=True)
        result = self.invoke(["--receipt", receipt_path, "--frame-arena", "3000000", "--grant", "fs.read:/d=%s" % data,
                              "--grant", "console.input", "--grant", "console.input", root / "big.ci"],
                             input_bytes=b"")
        self.assertEqual((result.returncode, result.stdout), (0, b"7\n"), result.stderr)
        method = self.receipt_of(receipt_path, "run")["identity"]["method"]
        self.assertEqual(method, {"depth_limit": 256, "frame_arena_bytes": 24000000, "fuel_budget": "none",
                                  "fuel_model": "fuel-v1", "grants": ["console.input", "fs.read:/d"],
                                  "stdin": "inherited"})
        # The host directory as the receipt's JSON spells it, each `\` of a Windows path doubled.
        self.assertNotIn(json.dumps(str(data), ensure_ascii=False)[1:-1],
                         receipt_path.read_text(encoding="utf-8").split('"observations"')[0])
        for args in (["--frame-arena", "0"], ["--frame-arena", "x"], ["--frame-arena", "012"],
                     ["--frame-arena", "1125899906842624"], ["--frame-arena", "5", "--frame-arena", "6"],
                     ["--frame-arena"]):
            with self.subTest(args=args):
                self.tool_error(self.invoke(["--json", *args, root / "big.ci"]), 4)
        self.tool_error(self.command("test", ["--json", "--frame-arena", "5", root / "big.ci"]), 4)
        self.tool_error(self.command("build", ["--json", "--lib", "--frame-arena", "5", root / "big.ci"]), 4)

    def test_build_frame_arena(self):
        # `build --frame-arena N`: the executable runs with N elements, a later --frame-arena on its
        # own command line replaces it (SPEC-03 5.3), and the build receipt's method records it.
        root = self.project("build-frame-arena", self.ARENA_PROJECT)
        out = self.out / "build-frame-arena-out"
        receipt_path = self.out / "build-frame-arena.json"
        result = self.command("build", ["--receipt", receipt_path, "--frame-arena", "3000000", "--out", out,
                                        root / "big.ci"])
        self.assertEqual(result.returncode, 0, result.stderr)
        program = out / ("big.exe" if CONFIG.leg == "msvc" else "big")
        ran = subprocess.run([str(program)], capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, b"7\n", b""))
        ran = subprocess.run([str(program), "--frame-arena", "2999999"], capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout), (1, b""))
        self.assertIn(b"arena.alloc", ran.stderr)
        self.assertEqual(self.receipt_of(receipt_path, "build")["identity"]["method"], {"frame_arena_bytes": 24000000})
        plain = self.out / "build-frame-arena-plain"
        self.assertEqual(self.command("build", ["--out", plain, root / "big.ci"]).returncode, 0)
        ran = subprocess.run([str(plain / program.name)], capture_output=True, check=False, timeout=60)
        self.assertEqual(ran.returncode, 1)
        ran = subprocess.run([str(plain / program.name), "--frame-arena", "3000000"], capture_output=True, check=False,
                             timeout=60)
        self.assertEqual((ran.returncode, ran.stdout), (0, b"7\n"))

    WIDTH_PROJECT = {
        "main.ci": b'import util.wmath;\n\nvoid main() {\n    I1024 a = 1000000007 as I1024;\n'
                   b'    I1024 b = wmath.sq(a);\n    I1024 c = wmath.sq(b);\n    if (c < a) {\n'
                   b'        I1024 d = c - a;\n        "{d}\\n";\n    }\n    I128 n = (c / a) as I128;\n'
                   b'    "{n}\\n";\n    U128 u = n as U128;\n    U256 m = (u as U256) << 130;\n}\n',
        "util/wmath.ci": b'export I1024 sq(I1024 x) {\n    return x * x;\n}\n'}

    def width_lines(self):
        # The signed width of a value, sign bit included, is its bit length plus 1 when it is not
        # negative; an unsigned site counts the bit length alone (rt/OPEN.md RT-OQ-64).
        a = 1000000007
        sw = lambda v: v.bit_length() + 1
        return [b"CINT-WIDTH-1",
                b"site util/wmath.ci:2:14 mul.checked.i1024 hits 2 bits %d of 1024 fits I128" % sw(a ** 4),
                b"unreached main.ci:8:21 sub.checked.i1024",
                b"site main.ci:11:17 div.checked.i1024 hits 1 bits %d of 1024 fits I128" % sw(a ** 4),
                b"site main.ci:11:22 as.checked.i1024.i128 hits 1 bits %d of 1024 fits I128" % sw(a ** 3),
                b"site main.ci:13:16 as.checked.i128.u128 hits 1 bits %d of 128 fits I128" % sw(a ** 3),
                b"site main.ci:14:17 as.checked.u128.u256 hits 1 bits %d of 128 fits U128" % (a ** 3).bit_length(),
                b"site main.ci:14:26 shl.checked.u256 hits 1 bits %d of 256 fits U256" % (a ** 3 << 130).bit_length(),
                b"end"]

    def test_width_report_run(self):
        # Games G3 (rt/OPEN.md RT-OQ-64): `run --width-report PATH` writes the largest width each
        # wide site reached, every site the hooks see that was not reached, and changes nothing else.
        root = self.project("width-run", self.WIDTH_PROJECT)
        plain = self.invoke([root / "main.ci"])
        report = self.out / "width-run.txt"
        result = self.invoke(["--width-report", report, root / "main.ci"])
        self.assertEqual((result.returncode, result.stderr), (0, b""))
        self.assertEqual(result.stdout, plain.stdout)
        self.assertEqual(result.stdout, b"%d\n" % 1000000007 ** 3)
        self.assertEqual(report.read_bytes().split(b"\n"), self.width_lines() + [b""])
        # A fault past a site's reach still faults, and the report is written first.
        root = self.project("width-fault", {"main.ci": b'void main() {\n    I128 a = 1 as I128;\n    a = a << 100;\n'
                                                       b'    I128 b = a * a;\n    "{b}\\n";\n}\n'})
        report = self.out / "width-fault.txt"
        fault = self.one_json(self.invoke(["--json", "--width-report", report, root / "main.ci"]), "CINT-FAULT-1", 1)
        self.assertEqual((fault["code"], fault["operation"]), ("E_OVERFLOW", "mul.checked.i128"))
        self.assertEqual(report.read_bytes().split(b"\n"), [
            b"CINT-WIDTH-1", b"site main.ci:3:11 shl.checked.i128 hits 1 bits 102 of 128 fits I128",
            b"site main.ci:4:16 mul.checked.i128 hits 1 bits 102 of 128 fits I128", b"end", b""])

    def test_width_report_build(self):
        # `build --width-report`: the program writes its report to stderr when it ends.
        root = self.project("width-build", self.WIDTH_PROJECT)
        result = self.command("build", ["--width-report", "--out", self.out / "width-build-out", root / "main.ci"])
        self.assertEqual(result.returncode, 0, result.stderr)
        program = self.out / "width-build-out" / ("main.exe" if CONFIG.leg == "msvc" else "main")
        ran = subprocess.run([str(program)], capture_output=True, check=False, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout), (0, b"%d\n" % 1000000007 ** 3))
        self.assertEqual(ran.stderr.split(b"\n"), self.width_lines() + [b""])
        for subcommand, args in (("run", ["--width-report"]), ("run", ["--width-report", "w.txt", "--receipt", "r.json"]),
                                 ("build", ["--width-report", "--lib"]), ("build", ["--width-report", "--width-report"]),
                                 ("test", ["--width-report"]), ("emit-c", ["--width-report", "--root", root, "--out", "x"])):
            with self.subTest(subcommand=subcommand, args=args):
                self.tool_error(self.command(subcommand, ["--json", *args, root / "main.ci"]), 4)

    # `cint <name>` (SPEC-06 3.1, BX13-15): cint-<name> from cint's directory, here a copy of cint
    # beside a stand-in tool, on cint's own stdin, stdout and stderr, with the tool's exit status.
    def handoff(self, args, input_bytes=b""):
        here = self.out / "handoff"
        suffix = ".exe" if CONFIG.leg == "msvc" else ""
        if not here.is_dir():
            here.mkdir()
            shutil.copy2(self.exe, here / self.exe.name)
            tool = here / ("cint-handoff-tool" + suffix)
            flags = [value for key, value in self.rows if key == "flag"]
            command = [self.values["cc"], *flags, str(ROOT / "cli/tests/fixtures/handoff_tool.c")]
            command += ["/Fe" + str(tool), "/Fo" + str(here / "handoff_tool.obj")] if CONFIG.leg == "msvc" else ["-o", str(tool)]
            build = subprocess.run(command, cwd=here, env=self.env, capture_output=True, check=False, timeout=60)
            self.assertEqual(build.returncode, 0, (build.stdout + build.stderr).decode("utf-8", "replace"))
            shutil.copy2(tool, here / ("cint-run" + suffix))
        type(self).serial += 1
        name = "%03d-%s" % (self.serial, self._testMethodName)
        result = subprocess.run([str(here / self.exe.name), *args], cwd=here, env=self.env, input=input_bytes,
                                capture_output=True, check=False, timeout=60)
        (self.out / (name + ".stdout")).write_bytes(result.stdout)
        (self.out / (name + ".stderr")).write_bytes(result.stderr)
        return result

    def test_handoff_arguments_channels_and_status(self):
        args = ["a", "b c", 'd "e"', "", "f\\", "g h\\", "exit=3"]
        result = self.handoff(["handoff-tool", *args], b"line one\nline two\n")
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertEqual(result.stdout, "".join("arg %s\n" % a for a in args).encode() + b"line one\nline two\n")
        self.assertEqual(result.stderr, b"handoff tool stderr\n")
        # A --json before the name goes to the tool as well, and its status passes through unmapped.
        result = self.handoff(["--json", "handoff-tool", "exit=42"])
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (42, b"arg --json\narg exit=42\n", b"handoff tool stderr\n"))

    @unittest.skipIf(os.name == "nt", "a POSIX signal")
    def test_handoff_signal_passes_through(self):
        # cint is replaced by the tool, so the tool's own end reaches the caller.
        result = self.handoff(["handoff-tool", "signal"])
        self.assertEqual(result.returncode, -signal.SIGTERM, result.stderr)

    def test_handoff_unknown_and_builtin_names(self):
        for args, said in ((["--json", "no-such-tool"], "no cint-no-such-tool beside cint"),
                           (["--json", "../cint-handoff-tool"], "NAME runs cint-NAME"),
                           (["--json", "Handoff-tool"], "NAME runs cint-NAME"),
                           (["--json", "--bogus"], "NAME runs cint-NAME"),
                           (["--json", "run"], "no FILE.ci given")):   # cint-run is there; run stays cint's own
            with self.subTest(args=args):
                result = self.handoff(args)
                self.assertEqual(result.stdout, b"")
                self.assertIn(said, self.tool_error(result, 4)["message"])
        result = self.handoff(["no-such-tool"])
        self.assertEqual(result.returncode, 4)
        self.assertTrue(result.stderr.startswith(b"usage: cint "), result.stderr)


class ParityTests(RunTests):
    @classmethod
    def setUpClass(cls):
        cls.exe = CONFIG.exe.resolve()
        cls.out = CONFIG.run_out
        cls.rows = toolchain(cls.exe.with_name("cint.toolchain"))
        cls.values = dict(cls.rows)
        cls.env = os.environ.copy()
        for key, value in cls.rows:
            if key == "env":
                name, text = value.split("=", 1)
                cls.env[name] = text
        cls.serial = 0
        archive = pathlib.Path(cls.values["compiler_sources"])
        source_identity = parity.verify_source_archive(archive)
        bootstrap = archive.with_name("bootstrap.json")
        boot_record = json.loads(bootstrap.read_bytes())
        if boot_record["identity"]["compiler_source_identity"] != source_identity:
            raise ValueError("bootstrap receipt compiler identity differs")
        if boot_record["observations"]["cint_sha256"] != sha(cls.exe.read_bytes()):
            raise ValueError("bootstrap receipt executable identity differs")
        cls.parity_report = {"schema": "cint-scoped-parity-1", "leg": CONFIG.leg,
                             "compiler_source_identity": source_identity,
                             "exe_sha256": sha(cls.exe.read_bytes()),
                             "bootstrap_receipt": str(bootstrap),
                             "bootstrap_receipt_sha256": sha(bootstrap.read_bytes()),
                             "inventory": parity.inventory(), "observations": []}
        cls.write_parity_report()
        if cls.values["executable_sha256"] != cls.parity_report["exe_sha256"]:
            raise ValueError("bootstrap executable differs from toolchain identity")

    @classmethod
    def write_parity_report(cls):
        (cls.out / "parity.json").write_bytes(canonical(cls.parity_report) + b"\n")

    def reference_run(self, source, relative, entry, directory, name, frozen=None):
        output = directory / (name + ".program.stdout")
        command = [sys.executable, "-m", "cint_ref", "run", str(source),
                   "--path", relative, "--entry", entry, "--stdout", str(output)]
        if frozen is not None:
            command += ["--case", frozen["case"]]
            if frozen.get("clause"):
                command += ["--clause", frozen["clause"]]
            if frozen.get("format"):
                command += ["--format", frozen["format"]]
        result = subprocess.run(command, cwd=ROOT / "ref",
                                env=dict(self.env, PYTHONPATH=str(ROOT / "ref")),
                                stdin=subprocess.DEVNULL, capture_output=True,
                                check=False, timeout=120)
        (directory / (name + ".stdout")).write_bytes(result.stdout)
        (directory / (name + ".stderr")).write_bytes(result.stderr)
        details = {"command": command, "process_exit_status": result.returncode,
                   "stdout_sha256": sha(result.stdout), "stderr_sha256": sha(result.stderr)}
        (directory / (name + ".json")).write_bytes(canonical(details) + b"\n")
        program_stdout = output.read_bytes() if output.is_file() else b""
        observed = parity.reference_observation(result, program_stdout)
        return dict(observed, process=details), program_stdout

    def parity_case(self, group, row):
        case, entry = row["case"], row["entry"]
        relative = case + ".ci"
        directory = self.out / "parity" / (case.replace("/", "-") + "-" + entry)
        directory.mkdir(parents=True)
        observed = {"group": group, "case": case, "entry": entry,
                    "source_sha256": row["source_sha256"],
                    "expectation_sha256": row["expectation_sha256"], "pass": False,
                    "evidence": str(directory)}
        try:
            original, original_stdout = self.reference_run(
                pathlib.Path(row["source"]), relative, entry, directory,
                "original-reference", row["expected"])
            observed["original_export"] = original
            self.assertEqual(original["fields"], row["expected"])
            data = pathlib.Path(row["source"]).read_bytes()
            self.assertEqual(sha(data), row["source_sha256"])
            staged_root = directory / "source"
            staged = staged_root / relative
            staged.parent.mkdir(parents=True)
            compile_error = row["expected"]["outcome"] == "compile-error"
            if compile_error:
                staged.write_bytes(data)
                reference, stdout = original, original_stdout
                observed["unmodified_reference"] = reference
            else:
                label = "cint-parity:" + case + ":" + entry + ":"
                wrapper = ('\nvoid main() {\n    I64 parity_result = ' + entry +
                           '();\n    "' + label + '{parity_result}\\n";\n}\n').encode("ascii")
                staged.write_bytes(data + wrapper)
                self.assertEqual(staged.read_bytes()[:len(data)], data)
                reference, stdout = self.reference_run(
                    staged, relative, "main", directory, "wrapped-reference")
                observed["wrapped_reference"] = reference
                self.assertEqual(reference["outcome"], "value")
                self.assertEqual(row["expected"]["return"].split(" ", 1)[0], "I64")
                self.assertEqual(stdout, original_stdout + (
                    label + row["expected"]["return"].split(" ", 1)[1] + "\n").encode("ascii"))
            observed["staged_source_sha256"] = sha(staged.read_bytes())
            observed["staged_source"] = str(staged)
            receipt_path = directory / "cli-receipt.json"
            result = self.invoke(["--json", "--root", staged_root,
                                  "--receipt", receipt_path, relative])
            invocation = self.out / ("%03d-%s.json" % (self.serial, self._testMethodName))
            for channel in ("stdout", "stderr"):
                (directory / ("cli." + channel)).write_bytes(getattr(result, channel))
            observed["cli"] = {"exit_status": result.returncode,
                               "stdout_bytes": len(result.stdout), "stdout_sha256": sha(result.stdout),
                               "stderr_sha256": sha(result.stderr), "receipt": str(receipt_path),
                               "invocation": str(invocation)}
            if receipt_path.is_file():
                receipt = json.loads(receipt_path.read_bytes())
                observed["cli"]["receipt_identity_sha256"] = receipt["observations"]["receipt_identity_sha256"]
                observed["cli"]["fuel_consumed"] = receipt["outcome"]["fuel_consumed"]
                observed["cli"]["generated_modules"] = parity.generated_modules(receipt)
            self.assertEqual(result.returncode, reference["exit_status"], result.stderr)
            self.assertEqual(result.stdout, stdout)
            fuel = reference["fields"].get("fuel-consumed")
            receipt = self.check_receipt(receipt_path, result.stdout, result.returncode,
                                         staged, relative, fuel=fuel)
            if compile_error:
                diagnostic = self.one_json(result, "CINT-DIAG-1", 2)
                observed["cli"]["diagnostic"] = diagnostic
                self.assertEqual(diagnostic["code"], reference["fields"]["diagnostic.code"])
                path, line, column = reference["fields"]["diagnostic.position"].rsplit(":", 2)
                self.assertEqual((diagnostic["file"], diagnostic["line"], diagnostic["column"]),
                                 (path, int(line), int(column)))
                self.assertIsNone(receipt["identity"]["generated"])
            else:
                self.assertEqual(result.stderr, b"")
                modules = observed["cli"]["generated_modules"]
                c_files = [item for name, item in modules.items() if name.endswith(".c")]
                sir_files = [name for name in modules if name.endswith(".sites")]
                self.assertEqual(len(c_files), 1, modules)
                self.assertEqual(len(sir_files), 1, modules)
                if case in parity.BRACE_CASES:
                    self.assertLessEqual(c_files[0]["brace_depth"], 2)
            observed["pass"] = True
        except Exception as error:
            observed["failure"] = str(error)
            raise
        finally:
            self.parity_report["observations"].append(observed)
            self.write_parity_report()


def parity_suite(names=None):
    tests = []
    for group, cases in (("boot", parity.BOOT), ("boundary", parity.BOUNDARIES)):
        for case in cases:
            for row in parity.frozen_cases(case):
                name = "test_parity_" + case.replace("/", "_") + "_" + row["entry"]
                def test(self, group=group, row=row):
                    self.parity_case(group, row)
                setattr(ParityTests, name, test)
                if names is None or name in names:
                    tests.append(name)
    if names is not None and set(names) - set(tests):
        raise ValueError("unknown parity case: %s" % sorted(set(names) - set(tests)))
    return tests, unittest.TestSuite(ParityTests(name) for name in tests)


class EvidenceResult(unittest.TextTestResult):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.successes = []

    def addSuccess(self, test):
        super().addSuccess(test)
        self.successes.append(str(test))


def main():
    global CONFIG
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--leg", required=True, choices=("msvc", "gcc", "clang"))
    parser.add_argument("--exe", type=pathlib.Path)
    base = pathlib.Path(os.environ.get("CINT_BUILD") or os.path.join(tempfile.gettempdir(), "cint-build"))
    parser.add_argument("--out", type=pathlib.Path, default=base / "cli")
    parser.add_argument("--case", action="append", help="run one named test method")
    parser.add_argument("--suite", choices=("all", "cli", "compiler", "parity"), default="all",
                        help="all includes inherited compiler contract checks")
    CONFIG = parser.parse_args()
    if CONFIG.exe is None:
        CONFIG.exe = base / "boot" / CONFIG.leg / ("cint.exe" if CONFIG.leg == "msvc" else "cint")
    if not CONFIG.exe.is_file():
        parser.error("bootstrap executable does not exist: %s" % CONFIG.exe)
    tag = "cases" if CONFIG.case else CONFIG.suite
    leg_out = CONFIG.out.resolve() / CONFIG.leg
    leg_out.mkdir(parents=True, exist_ok=True)
    CONFIG.run_out = pathlib.Path(tempfile.mkdtemp(prefix=tag + "-", dir=leg_out))
    exe_before = sha(CONFIG.exe.read_bytes())
    loader = unittest.TestLoader()
    if CONFIG.suite == "parity":
        names, suite = parity_suite(CONFIG.case)
    else:
        names = CONFIG.case or loader.getTestCaseNames(RunTests)
        if CONFIG.suite != "all":
            names = [name for name in names if name.startswith("test_compiler_") ==
                     (CONFIG.suite == "compiler")]
        suite = unittest.TestSuite(RunTests(name) for name in names)
    result = unittest.TextTestRunner(verbosity=2, resultclass=EvidenceResult).run(suite)
    exe_after = sha(CONFIG.exe.read_bytes())
    report = {"leg": CONFIG.leg, "suite": CONFIG.suite, "exe": str(CONFIG.exe.resolve()),
              "exe_sha256_before": exe_before, "exe_sha256_after": exe_after,
              "exe_unchanged": exe_before == exe_after, "cases": names,
              "evidence": str(CONFIG.run_out), "tests": result.testsRun,
              "successes": result.successes,
              "failures": [{"test": str(test), "traceback": trace,
                            "boundary": "compiler" if test._testMethodName.startswith("test_compiler_") else "cli"}
                           for test, trace in result.failures + result.errors],
              "skipped": [{"test": str(test), "reason": reason} for test, reason in result.skipped],
              "pass": result.wasSuccessful() and exe_before == exe_after}
    if exe_before != exe_after:
        report["failures"].append({"test": "executable changed during suite", "boundary": "environment",
                                  "traceback": "the executable hashes before and after differ"})
    raw = canonical(report) + b"\n"
    (CONFIG.run_out / "test-summary.json").write_bytes(raw)
    (leg_out / ("test-summary-%s.json" % tag)).write_bytes(raw)
    failed_methods = {str(getattr(test, "test_case", test))
                      for test, _ in result.failures + result.errors}
    print("cli: %d passed, %d failed, %d skipped" %
          (len(result.successes), len(failed_methods) + int(exe_before != exe_after), len(result.skipped)))
    print("evidence: %s" % CONFIG.run_out)
    if CONFIG.suite == "parity" and hasattr(ParityTests, "parity_report"):
        observations = ParityTests.parity_report["observations"]
        print("parity: boot %d/3, boundary %d/18, waiting 2, seed-only excluded 16" % (
            sum(row["pass"] for row in observations if row["group"] == "boot"),
            sum(row["pass"] for row in observations if row["group"] == "boundary")))
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
