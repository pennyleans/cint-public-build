"""The ternary scalars T1, T2 and T27 and the digit operations of rt/cint_ternary.h against cint_ref
(unit TS module TS-3, T2 from unit GT2 sub-unit GT2-1a; SPEC-05I.11 sections 3, 3.2a, 4 and 9.4,
TR-T27-6, TR-T2-6).

rt/tests/test_ternary.c reads cases written here, one per line: `<id> <kind> <tag> <aux> <arg>...
= <result>`. For the arithmetic kinds (add, sub, mul, div, rem, neg and the _wrap and _sat forms)
the tag is T1's, T27's or T2's (65, 66, 69) and aux is 0; for `as`, `as_wrap` and `as_sat` the tag is the
target's and aux the source's; for `trit`, `shl3`, `rescale3`, `rescale3_rem` and `sign` the tag is
the operand's, and the second argument is the position, of any integer type. Each argument is
`<tag>:<hex>`, the little-endian bytes of its value (one for T1 and T2, eight for T27). The result,
computed by cint_ref (ref/cint_ref/arith.py), is `V <tag> <hex>` for a value or `F <hex>`, the
canonical bytes of the run-time fault record (SPEC-01 IM-149) at `ternary.ci` line 1, column 1,
with an empty stack. The driver also checks that a checked helper that faults leaves its result
unwritten.

The values are the bounds of each type (zero, one, minus one, MIN, MAX, M, M + 1, 2^21 and 2^42
around the T27 multiplication's split), powers of three and their neighbors, the fixtures of SPEC-05
12.2 (RS-09, RS-21 to RS-24 among them), then seeded random values; positions are 0, 1, K - 1, K,
K + 1, 40, 41, 42 and -1, of the types I64, I32, U8 and I128.

The driver, with rt/cint_rt.c, rt/cint_state.c and rt/cint_rec.c, is built for each leg of this host
(gcc, and clang when installed, on Linux; apple-clang on macOS; msvc on Windows) at -O0 and -O2
in both helper modes, with the flags of tools/cint_check.py and, under `workflow.py check
--sanitize`, its sanitizers on gcc and clang. Build outputs go under <build>/rt-ternary.
"""
import os
import pathlib
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "ref"))
import cint_check as cc  # noqa: E402
from cint_ref import arith  # noqa: E402
from cint_ref.faults import Fault, FaultRecord, Position, encode_fault_record  # noqa: E402
from cint_ref.types import Value, int_type, trit_capacity  # noqa: E402

TERNARY = (("T1", 0x41), ("T2", 0x45), ("T27", 0x42))
NARROW = (("I8", 0x11), ("I16", 0x12), ("I32", 0x13), ("I64", 0x14),
          ("U8", 0x21), ("U16", 0x22), ("U32", 0x23), ("U64", 0x24))
WIDE = (("I128", 0x15), ("I256", 0x16), ("I512", 0x17), ("I1024", 0x18),
        ("U128", 0x25), ("U256", 0x26), ("U512", 0x27))
TAG = dict(TERNARY + NARROW + WIDE)
POSITION = Position("ternary.ci", 1, 1)
M = (3 ** 27 - 1) // 2


def nbytes(name: str) -> int:
    return 1 if name in ("T1", "T2") else 8 if name == "T27" else int_type(name).width // 8


def arg(name: str, v: int) -> str:
    n = nbytes(name)
    return "%d:%s" % (TAG[name], (v & ((1 << (8 * n)) - 1)).to_bytes(n, "little").hex())


def outcome(result) -> str:
    if isinstance(result, Fault):
        return "F " + encode_fault_record(FaultRecord.from_fault(result, POSITION), "run-time").hex()
    return "V " + arg(result.type, result.value).replace(":", " ")


def values(rng: random.Random, name: str, count: int) -> list:
    t = int_type(name)
    vals = {0, 1, -1, 2, -2, 3, -3, t.max, t.min, t.max - 1, t.min + 1, M, -M, M + 1, -M - 1, M - 1,
            1 << 21, (1 << 21) - 1, -(1 << 21), 1 << 42, -(1 << 42), (1 << 42) - 1, 1 << 63, (1 << 63) - 1,
            -(1 << 63), (1 << 64) - 1, (3 ** 40 - 1) // 2, (3 ** 40 + 1) // 2, (3 ** 41 - 1) // 2}
    for k in (1, 5, 13, 26, 27, 40, 41, 81, 161, 323, 646):
        vals.update({3 ** k, 3 ** k - 1, 3 ** k + 1, -(3 ** k), (3 ** k - 1) // 2, (3 ** k + 1) // 2})
    out = sorted(v for v in vals if t.contains(v))
    for _ in range(count):
        bits = rng.randint(1, t.width if name != "T27" else 43)
        v = rng.getrandbits(bits) * (rng.choice((1, -1)) if t.signed else 1)
        out.append(v if t.contains(v) else t.sat(v))
    return out


def counts(k_cap: int) -> list:
    """(count type, position) pairs: in range, at the bounds, past them, and negative."""
    out = [("I64", k) for k in (0, 1, k_cap // 2, k_cap - 1, k_cap, k_cap + 1, 40, 41, 42, -1)]
    out += [("I32", k_cap), ("U8", min(k_cap, 255)), ("U8", 255), ("I128", k_cap - 1), ("I128", 1 << 64),
            ("I128", -1)]
    return list(dict.fromkeys((t, k) for t, k in out if int_type(t).contains(k)))


def generate(seed: int = 27):
    rng = random.Random(seed)
    out = []

    def add(kind, tag, aux, args, result):
        out.append("%d %s %d %d %s = %s" % (len(out), kind, tag, aux, " ".join(args), outcome(result)))

    for t, tag in TERNARY:
        vals = values(rng, t, 40)
        prs = [(x, y) for x in vals[:40] for y in vals[:40]] + \
              [(rng.choice(vals), rng.choice(vals)) for _ in range(600)]
        for x, y in dict.fromkeys(prs):
            a = [arg(t, x), arg(t, y)]
            for op in ("add", "sub", "mul"):
                add(op, tag, 0, a, arith.op(op, "checked", t, x, y))
                add(op + "_wrap", tag, 0, a, arith.op(op, "wrap", t, x, y))
                add(op + "_sat", tag, 0, a, arith.op(op, "sat", t, x, y))
            add("div", tag, 0, a, arith.op("div", "checked", t, x, y))
            add("rem", tag, 0, a, arith.op("rem", "checked", t, x, y))
        for x in vals:
            add("neg", tag, 0, [arg(t, x)], arith.op("neg", "checked", t, x))
            add("neg_wrap", tag, 0, [arg(t, x)], arith.op("sub", "wrap", t, 0, x))

    forms = (("as", "checked"), ("as_wrap", "wrap"), ("as_sat", "sat"))
    for s, stag in TERNARY + NARROW + WIDE:
        for x in values(rng, s, 30 if s in dict(NARROW) else 12):
            for d, dtag in TERNARY:
                if d == s:
                    continue
                for kind, form in forms:
                    add(kind, dtag, stag, [arg(s, x)], arith.op("as", form, s, Value(s, x), target=d))
    for s, stag in TERNARY:
        for x in values(rng, s, 30):
            for d, dtag in NARROW + WIDE:
                for kind, form in forms:
                    add(kind, dtag, stag, [arg(s, x)], arith.op("as", form, s, Value(s, x), target=d))

    for t, tag in NARROW + (("T2", 0x45), ("T27", 0x42)) + WIDE:
        k_cap = trit_capacity(t)
        vals = values(rng, t, 10)
        cs = counts(k_cap)
        for x in vals:
            add("sign", tag, 0, [arg(t, x)], arith.op("sign", "checked", t, Value(t, x)))
            for ct, k in cs + [("I64", rng.randint(0, k_cap)) for _ in range(4)]:
                a = [arg(t, x), arg(ct, k)]
                for op in ("trit", "shl3", "rescale3") + (("rescale3_rem",) if int_type(t).signed else ()):
                    add(op, tag, 0, a, arith.op(op, "checked", t, Value(t, x), Value(ct, k)))
    # SPEC-05 12.2: RS-09 and RS-21 to RS-24, rescale3 at k = 40.
    for t, x in (("I64", -(1 << 63)), ("U64", 1 << 63), ("U64", (1 << 64) - 1), ("U64", (3 ** 40 - 1) // 2),
                 ("U64", (3 ** 40 + 1) // 2)):
        add("rescale3", TAG[t], 0, [arg(t, x), arg("I64", 40)], arith.op("rescale3", "checked", t, Value(t, x),
                                                                       Value("I64", 40)))
    return out


def legs():
    if os.name == "nt":
        return ["msvc"]
    if sys.platform == "darwin":
        return ["apple-clang"]
    return [leg for leg in ("gcc", "clang") if shutil.which(leg)]


class Ternary(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lines = generate()

    def test_cases_reach_every_kind(self):
        kinds = {line.split(" ", 2)[1] for line in self.lines}
        self.assertEqual(len(kinds), 21)
        self.assertEqual({line.split(" = ", 1)[1][0] for line in self.lines}, {"V", "F"})
        fixtures = [line for line in self.lines if line.split(" ", 2)[1] == "rescale3"][-5:]
        self.assertEqual([line.rsplit(" ", 1)[1] for line in fixtures],
                         ["ffffffffffffffff", "0100000000000000", "0200000000000000", "0000000000000000",
                          "0100000000000000"])

    def test_every_build_agrees(self):
        found = legs()
        if not found:
            self.skipTest("no gcc or clang on this host")
        root = cc.build_root() / "rt-ternary"
        root.mkdir(parents=True, exist_ok=True)
        sanitize = os.environ.get("INTOS_SANITIZE") == "1"
        with tempfile.TemporaryDirectory(prefix="ternary-", dir=root) as tmp:
            work = pathlib.Path(tmp)
            cases = work / "cases.txt"
            cases.write_bytes("".join(line + "\n" for line in self.lines).encode("ascii"))
            for leg in found:
                for opt in ("0", "2"):
                    for helpers in ("portable", "builtin"):
                        name = "%s-O%s-%s" % (leg, opt, helpers)
                        with self.subTest(build=name):
                            out = work / name
                            out.mkdir()
                            tc = cc.Toolchain(leg, opt, helpers, sanitize and leg in ("gcc", "clang"))
                            objs = tc.compile([ROOT / "rt" / f for f in ("cint_rt.c", "cint_state.c", "cint_rec.c",
                                                                          "tests/test_ternary.c")], out, name)
                            exe = tc.link_exe(objs, out / "test_ternary", name)
                            run = subprocess.run([str(exe), str(cases)], capture_output=True, timeout=600)
                            self.assertEqual(run.returncode, 0, run.stderr[-3000:])
                            self.assertEqual(run.stderr, b"")
                            self.assertIn(b"helper mode: " + helpers.encode("ascii"), run.stdout)
                            self.assertIn(b"ternary cases: %d, passed %d, failed 0" % (len(self.lines), len(self.lines)),
                                          run.stdout)


if __name__ == "__main__":
    unittest.main()
