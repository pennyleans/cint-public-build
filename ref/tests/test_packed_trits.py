"""Private packed rows, view checks and exact tdot (SPEC-05 sections 5 and 7)."""
import itertools
import pathlib
import sys
import unittest
from array import array

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from cint_ref.check import check_module
from cint_ref.exec import ArrayVal, Machine, run_program
from cint_ref.faults import FaultSignal
from cint_ref.parser import parse_module
from cint_ref.types import Value
from cint_ref.views import PackedTrits


def evaluate(body, functions="", fuel=None):
    src = functions + "\nexport I32 run() {\n" + body + "\n}\n"
    return run_program(src.encode(), "packed.ci", "run", fuel)


class Storage(unittest.TestCase):
    def test_each_valid_group_and_overwrite(self):
        for g in (4, 5):
            row = PackedTrits("PT%d" % g, g + 1)
            self.assertEqual(row.data, bytes(2))
            row[g] = 1
            for digits in itertools.product((-1, 0, 1), repeat=g):
                for i, d in enumerate(digits):
                    row[i] = d
                want = (sum((d % 4) * 4 ** i for i, d in enumerate(digits)) if g == 4 else
                        sum(d * 3 ** i for i, d in enumerate(digits)) % 256)
                self.assertEqual(row.data, bytes((want, 1)))
                self.assertEqual(tuple(row[i] for i in range(g)), digits)

    def test_all_byte_values_are_total(self):
        for g in (4, 5):
            row = PackedTrits("PT%d" % g, g)
            for raw in range(256):
                row.data[0] = raw
                for i in range(g):
                    self.assertIn(row[i], (-1, 0, 1))
                    if (g == 4 and (raw >> (2 * i)) & 3 == 2) or (g == 5 and 121 < raw < 135):
                        self.assertEqual(row[i], 0)


class PackedExpressions(unittest.TestCase):
    def test_dynamic_rows_keep_neighbors_and_ignore_tail(self):
        for g in (4, 5):
            f = f"""I32 product(in PT{g}[_] w, in I8[_] x) {{
                return tdot(I32, w, x);
            }}
            void set(inout PT{g}[_] w) {{
                w[0] = -1;
                w[2] = 1;
            }}"""
            body = f"""PT{g}[10] w;
                I8[6] x;
                x[1] = 127;
                x[5] = -128;
                I64 start = {g};
                w[start + 3] = -1;
                set(w[start..start + 3]);
                if (w[start + 3] != -1) {{ return -1; }}
                return product(w[start..start + 3], x[5.. by -2]);"""
            result = evaluate(body, f, fuel=3)
            self.assertEqual((result.value, result.fuel), (Value("I32", 255), 3), result)

    def test_named_local_packed_views_are_refused(self):
        for g, mode in itertools.product((4, 5), ("in", "inout")):
            with self.subTest(group=g, mode=mode):
                r = evaluate(f"PT{g}[10] a; {mode} PT{g}[_] b = a[0..2]; return b[0] as I32;")
                self.assertEqual(r.kind, "refused", r)

    def test_slice_index_in_trit_slots(self):
        for g in (4, 5):
            body = f"PT{g}[10] a; I64 p = {g}; a[p + 1] = -1;"
            r = evaluate(body + "return a[p..p + 2][1] as I32;")
            self.assertEqual(r.value, Value("I32", -1), r)
            r = evaluate(body + "return a[p..p + 2][2] as I32;")
            self.assertEqual(r.kind, "fault", r)
            self.assertEqual((r.record.code, r.record.operation), ("E_BOUNDS", f"index.checked.pt{g}"))
            self.assertEqual((r.record.operands, r.record.limit), ((Value("I64", 2),), Value("I64", 2)))

    def test_dynamic_alias_uses_trit_intervals_before_call(self):
        for g in (4, 5):
            f = f"void put(in PT{g}[_] x, inout PT{g}[_] y) {{ y[0] = x[0]; }}"
            body = f"PT{g}[10] a; I64 p = {g}; a[0] = -1;"
            r = evaluate(body + "put(a[0..p], a[p..10]); return a[p] as I32;", f)
            self.assertEqual((r.value, r.fuel), (Value("I32", -1), 2), r)
            r = evaluate(body + "put(a[0..p + 1], a[p..10]); return 0;", f)
            self.assertEqual(r.kind, "fault", r)
            self.assertEqual((r.record.code, r.record.operation), ("E_ALIAS", "bind.alias"))
            self.assertEqual(r.record.operands, (Value("I64", 1), Value("I64", 0)))
            self.assertEqual((r.record.exact, r.record.limit, r.fuel), (None, None, 1))

    def test_tdot_empty_and_unmetered(self):
        for g, n in itertools.product((4, 5), (0, 1, 65)):
            r = evaluate(f"PT{g}[{n}] w; I8[{n}] x; return tdot(I32, w, x);", fuel=1)
            self.assertEqual((r.value, r.fuel), (Value("I32", 0), 1), r)

    def test_shape_mismatch(self):
        for g in (4, 5):
            r = evaluate(f"PT{g}[4] w; I8[5] x; return tdot(I32, w, x);")
            self.assertEqual(r.diagnostic.code, "C2012")
            f = f"I32 product(in PT{g}[_] w, in I8[_] x) {{ return tdot(I32, w, x); }}"
            r = evaluate(f"PT{g}[4] w; I8[5] x; return product(w, x);", f, fuel=2)
            self.assertEqual(r.kind, "fault", r)
            fault = r.record
            self.assertEqual((fault.code, fault.operation), ("E_SHAPE", f"tdot.checked.pt{g}.i8"))
            self.assertEqual(fault.operands, (Value("I64", 0), Value("I64", 5)))
            self.assertEqual((fault.exact, fault.limit, r.fuel), (None, Value("I64", 4), 2))

    def test_alignment_and_bounds_in_trit_slots(self):
        for g in (4, 5):
            r = evaluate(f"PT{g}[7] w; I64 p = 1; return len(w[p..4]) as I32;")
            self.assertEqual((r.record.code, r.record.operation), ("E_UNSUPPORTED", f"slice.checked.pt{g}"))
            self.assertEqual(r.record.operands, (Value("I64", 1), Value("I64", 1)))
            r = evaluate(f"PT{g}[7] w; I64 p = 7; return len(w[p..9]) as I32;")
            self.assertEqual((r.record.code, r.record.limit), ("E_BOUNDS", Value("I64", 7)))
            r = evaluate(f"PT{g}[7] w; I64 p = 7; return w[p] as I32;")
            self.assertEqual((r.record.code, r.record.operation), ("E_BOUNDS", f"index.checked.pt{g}"))

    def test_banks_of_rank_three(self):
        # SPEC-05 TR-GT2-8: each row of a bank starts on a byte boundary; a bad index faults.
        for g in (4, 5):
            r = evaluate(f"PT{g}[2, 3, 7] w; w[1, 2, 6] = -1; w[0, 0, 0] = 1; "
                         f"return (w[1, 2, 6] as I32) * 10 + (w[1, 2, 5] as I32) + (w[0, 0, 0] as I32);")
            self.assertEqual(r.value, Value("I32", -9), r)
            r = evaluate(f"PT{g}[2, 3, 7] w; I64 e = 2; return w[e, 0, 0] as I32;")
            self.assertEqual((r.record.code, r.record.operation), ("E_BOUNDS", f"index.checked.pt{g}"))
            self.assertEqual(r.record.operands, (Value("I64", 0), Value("I64", 2)))

    def test_unsupported_forms_are_refused(self):
        for body in ("PT4[2, 2, 2, 2] w; return 0;", "PT4[4] w; return len(w[1..]) as I32;",
                     "PT5[5] w; return len(w[.. by 2]) as I32;", "PT4[4] w; fill(w, 1); return 0;",
                     "PT4[4] w; I16[4] x; return tdot(I32, w, x);",
                     "PT4[4] w; I8[4] x; return tdot(I16, w, x) as I32;"):
            with self.subTest(body=body):
                self.assertEqual(evaluate(body).kind, "refused")

    def test_first_overflow_and_recovery_after_an_out_of_range_prefix(self):
        # Supply storage directly to a private function so the default frame
        # capacity does not hide the first possible overflow (TDOT-08).
        src = "I32 product(in PT4[_] w, in I8[_] x) { return tdot(I32, w, x); }"
        f = check_module(parse_module(src, "packed.ci")).functions["product"]
        n = 1 << 24
        row = PackedTrits("PT4", n + 1)
        row.data[:n // 4] = b"\xff" * (n // 4)
        row[n] = 1
        w = ArrayVal.owned("PT4", (n + 1,), row)
        x = ArrayVal.owned("I8", (n + 1,), array("b", [-128]) * (n + 1))
        with self.assertRaises(FaultSignal) as fault:
            Machine(1).call(f, [v.derive(0, (n,), (1,)) for v in (w, x)], f.name_pos)
        record = fault.exception.record
        self.assertEqual((record.code, record.operation), ("E_OVERFLOW", "tdot.checked.pt4.i8"))
        self.assertEqual(record.operands, (Value("I64", n),))
        self.assertEqual((record.exact, record.limit), (1 << 31, Value("I32", (1 << 31) - 1)))
        self.assertEqual(Machine(1).call(f, [w, x], f.name_pos), (1 << 31) - 128)


if __name__ == "__main__":
    unittest.main()
