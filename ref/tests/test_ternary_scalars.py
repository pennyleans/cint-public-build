import os, sys; sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))  # put ref/ on the path
"""Tests for the ternary scalars of unit TS module TS-2 (SPEC-05I.6 sections 3 and 4,
TR-T27-6, TR-IMPL-1 items 1 to 4; rulings OQ-471 to OQ-475; ref/OPEN.md REF-OQ-51):
`T1` and `T27` as values, balanced-residue wrapping and saturation, the digit operations
`trit`, `shl3`, `rescale3` and `rescale3_rem`, `sign`, the misuse codes, the readings
`cint_ref` refuses, `.expect` format 7 (SPEC-09I.60 CONF-11 rule 16) and tags 41 and 42
(fixture SER-03)."""
import unittest

from cint_ref import arith, expect, faults
from cint_ref.exec import run_program
from cint_ref.types import INT_TYPES, Value, is_ternary, trit_capacity

M = (3 ** 27 - 1) // 2          # SPEC-05 3.2: R(27)
P = 3 ** 27


def run(src, entry="run"):
    return run_program(src.encode("utf-8"), "t.ci", entry, None)


def body(ret, *lines):
    return "export %s run() {\n%s}\n" % (ret, "".join("    %s\n" % s for s in lines))


def diag(src):
    o = run(src)
    assert o.kind == "compile-error", (o.kind, o.value, o.message)
    return o.diagnostic.code


class Types(unittest.TestCase):
    def test_ranges_and_carriers(self):
        t1, t27 = INT_TYPES["T1"], INT_TYPES["T27"]
        self.assertEqual((t1.min, t1.max, t1.width), (-1, 1, 8))
        self.assertEqual((t27.min, t27.max, t27.width), (-M, M, 64))
        self.assertTrue(is_ternary("T27") and is_ternary("T1") and not is_ternary("I64"))

    def test_wrap_is_balanced_residue(self):
        t27 = INT_TYPES["T27"]
        for v in (M + 1, -M - 1, 2 * M + 5, -3 * P + 7, 0):
            with self.subTest(v=v):
                r = t27.wrap(v)
                self.assertTrue(-M <= r <= M)
                self.assertEqual((v - r) % P, 0)
        self.assertEqual([INT_TYPES["T1"].wrap(v) for v in (-2, 2, 3, 4)], [1, -1, 0, 1])

    def test_trit_capacity_of_section_2(self):
        want = {"T1": 1, "T27": 27, "I8": 6, "U8": 6, "I16": 11, "U16": 11, "I32": 21, "U32": 21,
                "I64": 41, "U64": 42, "I128": 81, "U128": 82, "I256": 162, "U256": 163,
                "I512": 324, "U512": 324, "I1024": 647}
        self.assertEqual({n: trit_capacity(n) for n in want}, want)


class Operations(unittest.TestCase):
    def test_checked_wrap_sat(self):
        self.assertEqual(arith.op("add", "wrap", "T27", M, 1), Value("T27", -M))
        self.assertEqual(arith.op("add", "sat", "T27", M, 1), Value("T27", M))
        self.assertEqual(arith.op("mul", "wrap", "T1", -1, -1), Value("T1", 1))
        f = arith.op("add", "checked", "T27", M, M)
        self.assertEqual((f.code, f.operation, f.exact, f.limit), ("E_OVERFLOW", "add.checked.t27", 2 * M, Value("T27", M)))
        f = arith.op("sub", "checked", "T27", -M, 1)
        self.assertEqual(f.limit, Value("T27", -M))      # TR-T27-6: the bound on the side of the exact value

    def test_division_floors(self):
        self.assertEqual(arith.op("div", "checked", "T27", -7, 2), Value("T27", -4))
        self.assertEqual(arith.op("rem", "checked", "T27", -7, 2), Value("T27", 1))
        self.assertEqual(arith.op("div", "checked", "T1", 1, -1), Value("T1", -1))
        self.assertEqual(arith.op("div", "checked", "T1", 1, 0).code, "E_DIV_ZERO")

    def test_digit_operations(self):
        self.assertEqual([arith.balanced_trit(5, i) for i in range(3)], [-1, -1, 1])     # 5 = 9 - 3 - 1
        self.assertEqual(arith.op("rescale3", "checked", "T27", 13, 1), Value("T27", 4))
        self.assertEqual(arith.op("rescale3", "checked", "T27", -13, 1), Value("T27", -4))
        self.assertEqual(arith.op("rescale3_rem", "checked", "T27", 14, 1), Value("T27", -1))
        self.assertEqual(arith.op("shl3", "checked", "I8", 5, 3).code, "E_OVERFLOW")
        self.assertEqual(arith.op("trit", "checked", "T27", M, 26), Value("T1", 1))
        self.assertEqual(arith.op("rescale3", "checked", "T27", M, 27), Value("T27", 0))

    def test_digit_position_faults_e_shift(self):
        for name, k, top in (("trit", 27, 26), ("shl3", 28, 27), ("rescale3", -1, 27), ("rescale3_rem", 28, 27)):
            with self.subTest(op=name, k=k):
                f = arith.op(name, "checked", "T27", 1, k)
                self.assertEqual((f.code, f.operation), ("E_SHIFT", name + ".checked.t27"))
                self.assertEqual((f.operands, f.limit), ((Value("T27", 1), Value("I64", k)), Value("I64", top)))
        self.assertEqual(arith.op("shl3", "checked", "U64", 1, 43).limit, Value("I64", 42))

    def test_sign_is_t1(self):
        self.assertEqual(arith.op("sign", "checked", "I64", -9), Value("T1", -1))
        self.assertEqual(arith.op("sign", "checked", "T27", M), Value("T1", 1))


class Programs(unittest.TestCase):
    def test_values_and_digit_format(self):
        o = run(body("T27", "T27 a = -5;", "\"{a} {a:t} {a +% 1}\\n\";", "return a * 2;"))
        self.assertEqual((o.kind, o.value, o.stdout), ("value", Value("T27", -10), b"-5 0tNPP -4\n"))

    def test_fault_record_types_its_limit(self):
        o = run("T27 f(T27 a) {\n    return a + a;\n}\n" + body("I64", "T27 c = f(%d);" % M, "return 0;"))
        r = o.record
        self.assertEqual((r.code, r.operation), ("E_OVERFLOW", "add.checked.t27"))
        self.assertEqual([v.render() for v in r.operands], ["T27 %d" % M] * 2)
        self.assertEqual((r.exact, r.limit.render()), (2 * M, "T27 %d" % M))

    def test_narrowing_into_t1(self):
        o = run("T1 f(I64 a) {\n    return a as T1;\n}\n" + body("I64", "T1 c = f(2);", "return 0;"))
        self.assertEqual((o.record.code, o.record.operation, o.record.limit), ("E_NARROW", "as.checked.i64.t1", Value("T1", 1)))

    def test_misuse_codes(self):
        self.assertEqual(diag(body("I64", "T27 a = 1;", "T27 b = a << 1;", "return 0;")), "C2103")
        self.assertEqual(diag(body("I64", "T1 a = 1;", "T1 b = a & a;", "return 0;")), "C2103")
        self.assertEqual(diag(body("I64", "T1 a = -1;", "T1 b = sign(a);", "return 0;")), "C2103")
        self.assertEqual(diag(body("I64", "T27 a = 1;", "I64 b = 2;", "T27 c = a + b;", "return 0;")), "C2001")
        self.assertEqual(diag(body("I64", "U64 a = 5;", "U64 b = rescale3_rem(a, 1);", "return 0;")), "C2103")

    def test_readings_cint_ref_refuses(self):
        # REF-OQ-51: SPEC-05 gives these no meaning on T1 or T27; cint_ref implements nothing.
        for src in (body("I64", "T27 a = T27.max;", "return 0;"),
                    body("I64", "T27 a = -1;", "T27 b = abs(a);", "return 0;"),
                    body("I64", "T27 a = -5;", "\"{a:x}\\n\";", "return 0;"),
                    # the array built-ins and reductions, a ternary result type included
                    body("T27", "T27[2] a = [1, 2];", "return sum(a);"),
                    body("T27", "T27[2] a = [1, 2];", "return dot(T27, a, a);"),
                    body("T27", "I64[2] a = [1, 2];", "return sum(T27, a);"),
                    body("T27", "T27[2] a = [1, 2];", "return max(a);"),
                    body("Bool", "T27[2] a = [1, 2];", "return equal(a, a);")):
            with self.subTest(src=src):
                o = run(src)
                self.assertEqual(o.kind, "refused")

    def test_kernels_refuse_ternary(self):
        # TS-Q4 A (OQ-474): no kernel takes T1 or T27 until box 20; cintc gives C9102.
        tail = body("I64", "return 0;")
        for k in ("kernel k[n](in T27[n] a, out T27[n] b) over [i: n] {\n    b[i] = a[i];\n}\n",
                  "kernel k[n](in I64[n] a, out I64[n] b) over [i: n] {\n    b[i] = (a[i] as T1) as I64;\n}\n"):
            with self.subTest(k=k):
                self.assertEqual(run(k + tail).kind, "refused")


class Format7(unittest.TestCase):
    def test_ternary_values_need_format_7(self):
        o = run(body("T27", "T27 a = 8;", "return a;"))
        with self.assertRaises(ValueError):
            expect.from_outcome(o, "t", fmt=5)
        text = expect.render(expect.from_outcome(o, "t", "x", fmt=7))
        self.assertIn("return T27 8\n", text)
        self.assertEqual(expect.render(expect.parse(text)), text)
        with self.assertRaises(ValueError):
            expect.parse(text.replace("format 7\n", "format 5\n"))


class Tags(unittest.TestCase):
    def test_ser_03(self):
        self.assertEqual(faults.encode_value(Value("T1", -1)), bytes.fromhex("41ff"))
        self.assertEqual(faults.encode_value(Value("T27", 8)), bytes.fromhex("420800000000000000"))

    def test_carriers_outside_the_range_are_refused(self):
        for v in (Value("T1", 2), Value("T27", M + 1), Value("T27", -M - 1)):
            with self.subTest(v=v), self.assertRaises(ValueError):
                faults.encode_value(v)

    def test_record_round_trip(self):
        r = run("T27 f(T27 a) {\n    return a - 1;\n}\n" + body("I64", "T27 c = f(%d);" % -M, "return 0;")).record
        back = faults.decode_fault_record(faults.encode_fault_record(r, faults.RUN_TIME), faults.RUN_TIME)[1]
        self.assertEqual((back.operands, back.limit), (r.operands, Value("T27", -M)))
        data = faults.encode_fault_record(r, faults.RUN_TIME)
        bad = data.replace(faults.encode_value(Value("T27", -M)), b"\x42" + (-M - 1 & (1 << 64) - 1).to_bytes(8, "little"), 1)
        with self.assertRaises(ValueError):
            faults.decode_fault_record(bad, faults.RUN_TIME)


if __name__ == "__main__":
    unittest.main()
