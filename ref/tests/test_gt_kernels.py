"""GT-1: sequential kernel outcomes and fault order for SPEC-02 and SPEC-05."""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from cint_ref.arith import threefry4x64_20
from cint_ref.check import check_module
from cint_ref.exec import ArrayVal, Machine, run_program
from cint_ref.faults import FaultSignal
from cint_ref.parser import parse_module
from cint_ref.types import Value
from cint_ref.views import PackedTrits


def evaluate(src, fuel=None):
    return run_program(src.encode(), "gt.ci", "run", fuel)


class Counter(unittest.TestCase):
    def test_threefry_known_answers(self):
        # Random123 1.14.0, tests/kat_vectors, threefry4x64 20 (N-4).
        ones = (1 << 64) - 1
        vectors = [
            ((0,) * 4, (0,) * 4,
             (0x09218EBDE6C85537, 0x55941F5266D86105, 0x4BD25E16282434DC, 0xEE29EC846BD2E40B)),
            ((ones,) * 4, (ones,) * 4,
             (0x29C24097942BBA1B, 0x0371BBFB0F6F4E11, 0x3C231FFA33F83A1C, 0xCD29113FDE32D168)),
            ((0x243F6A8885A308D3, 0x13198A2E03707344, 0xA4093822299F31D0, 0x082EFA98EC4E6C89),
             (0x452821E638D01377, 0xBE5466CF34E90C6C, 0xBE5466CF34E90C6C, 0xC0AC29B7C97C50DD),
             (0xA7E8FDE591651BD9, 0xBAAFD0C30138319B, 0x84A5C1A729E685B9, 0x901D406CCEBC1BA4)),
        ]
        for counter, key, want in vectors:
            self.assertEqual(threefry4x64_20(key, counter), want)

    def test_host_and_kernel_counter_mapping(self):
        src = """kernel rnd[n](in U64 key, out U64[n] y) over [i:n] {
            y[i] = rand_u64(key, 2, i as U64);
        }
        export U64 run() {
            U64[4] y;
            rnd(1, y);
            if (y[3] != rand_u64(1, 2, 3)) { return 0; }
            return y[3];
        }"""
        r = evaluate(src, 5)
        want = threefry4x64_20((1, 0, 0, 0), (2, 3, 0, 0))[0]
        self.assertEqual((r.value, r.fuel), (Value("U64", want), 5), r)

    def test_counter_argument_and_step_order(self):
        src = """kernel rnd[n](in U64[n] x, out U64[n] y) over [i:n] {
            y[i] = rand_u64(0, 0, 0) + 18446744073709551615;
        }
        export U64 run(){ U64[1] x; U64[1] y; rnd(x,y); return y[0]; }"""
        f = evaluate(src).record
        self.assertEqual((f.operation, f.address.step, f.operands[0].value),
                         ("add.checked.u64", 2, 0x09218EBDE6C85537))
        f = evaluate(src.replace("0, 0, 0", "x[i], x[2], x[3]")).record
        self.assertEqual((f.operation, f.address.step, f.operands[0].value), ("index.checked.u64", 2, 2))


class Rows(unittest.TestCase):
    def test_checked_ternary_product(self):
        for t, hi in (("T1", 1), ("T27", (3 ** 27 - 1) // 2)):
            op = "+" if t == "T1" else "*"
            src = f"""kernel k[n](in {t}[n] x, out {t}[n] y) over [i:n] {{ y[i] = x[i] {op} x[i]; }}
            export {t} run() {{ {t}[2] a; {t}[2] b; a[1] = {hi}; k(a,b); return b[1]; }}"""
            f = evaluate(src).record
            self.assertEqual((f.code, f.limit, f.exact), ("E_OVERFLOW", Value(t, hi), 2 if hi == 1 else hi ** 2))
            self.assertEqual((f.address.work_item, f.address.step), (1, 3))

    def test_packed_projection_and_narrow_writes(self):
        for g in (4, 5):
            src = f"""kernel pack[m,k](in T1[m,k] a, out PT{g}[m,k] b) over [i:m,j:k] {{
                b[i,j] = a[i,j];
            }}
            kernel project[m,n,k](in PT{g}[m,k] w, in I8[n,k] x, out I64[m,n] y) over [i:m,j:n] {{
                y[i,j] = tdot(I64, w[i,..], x[j,.. by -1]);
            }}
            export I64 run() {{
                T1[2,7] a; PT{g}[2,7] b; I8[2,6] x; I64[2,2] y;
                a[0,0] = 1; a[1,5] = -1; a[1,6] = 1;
                pack(a,b);
                x[0,0] = -128; x[1,5] = 127;
                project(b[.. by -1,0..6], x, y);
                return y[0,0] * 1000 + y[1,1] + (b[1,6] as I64);
            }}"""
            r = evaluate(src, 19)
            self.assertEqual((r.value, r.fuel), (Value("I64", 128128), 19), r)

    def test_packed_padding_preserved(self):
        for g in (4, 5):
            src = f"""kernel pack[m,k](out PT{g}[m,k] dst) over [i:m,j:k] {{ dst[i,j] = 1; }}
            void set(inout PT{g}[2,7] w) {{ pack(w[..,0..6]); }}"""
            func = check_module(parse_module(src, "gt.ci")).functions["set"]
            buf = PackedTrits(f"PT{g}", 4 * g)
            buf[6] = buf[2 * g + 6] = -1
            dst = ArrayVal.owned(f"PT{g}", (2, 7), buf)
            Machine().call(func, [dst], func.name_pos)
            self.assertEqual(dst.values(), ([1] * 6 + [-1]) * 2)
            self.assertEqual([buf[2 * g - 1], buf[4 * g - 1]], [0, 0])

    def test_slice_then_shape_then_charge(self):
        src = """kernel proj[m,n,k,h](in I8[m,k] a, in I8[n,h] b, out I64[m,n] y) over [i:m,j:n] {
            y[i,j] = dot(I64, a[i,..], b[j,..]);
        }
        export I64 run() { I8[1,65] a; I8[1,65] b; I64[1,1] y; proj(a,b,y); return y[0,0]; }"""
        for a, b, code, step in (("i", 65, "E_FUEL", 3), ("i", 64, "E_SHAPE", 3), ("m", 64, "E_BOUNDS", 1)):
            r = evaluate(src.replace("a[i,..]", f"a[{a},..]").replace("65] b", f"{b}] b"), 3)
            self.assertEqual((r.record.code, r.record.address.step, r.fuel), (code, step, 2))
        r = evaluate(src, 4)
        self.assertEqual((r.value, r.fuel), (Value("I64", 0), 4), r)

    def test_packed_window_checks(self):
        src = """kernel k[m,n](in PT4[m,n] x, in I8[n] v, in I64 p, out I32[m] y) over [i:m] {
            y[i] = tdot(I32, x[i,p..], v[p..]);
        }
        export I32 run() { PT4[2,7] x; I8[7] v; I32[2] y; k(x,v,2,y); return y[0]; }"""
        f = evaluate(src).record
        self.assertEqual((f.operation, f.code, f.address.step), ("slice.checked.pt4", "E_UNSUPPORTED", 1))
        self.assertEqual(f.operands, (Value("I64", 2), Value("I64", 1)))
        d = evaluate(src.replace("x[i,p..]", "x[i,2..]")).diagnostic
        self.assertEqual((d.code, d.position.column), ("C9102", src.splitlines()[1].index("[i,p") + 1))
        r = evaluate(src.replace("x[i,p..], v[p..]", "x[i], v"))
        self.assertEqual(r.value, Value("I32", 0), r)

    def test_dot_checks_only_the_final_exact_sum(self):
        src = """kernel project[n](in I8[n] a, in I8[n] b, out I32[1] y) over [i:1] {
            y[i] = dot(I32, a[..], b[..]);
        }
        I32 run(in I8[_] x, in I8[_] v) {
            I32[1] y;
            project(x,v,y);
            return y[0];
        }"""
        func = check_module(parse_module(src, "gt.ci")).functions["run"]
        n = 1 << 17
        a = ArrayVal.owned("I8", (n + 1,), [-128] * (n + 1))
        b = ArrayVal.owned("I8", (n + 1,), [-128] * n + [1])
        with self.assertRaises(FaultSignal) as fault:
            Machine().call(func, [v.derive(0, (n,), (1,)) for v in (a, b)], func.name_pos)
        f = fault.exception.record
        self.assertEqual((f.operation, f.exact, f.address.step), ("dot.checked.i8.i32", 1 << 31, 3))
        self.assertEqual(Machine().call(func, [a, b], func.name_pos), (1 << 31) - 128)

    def test_completed_dot_is_one_step(self):
        for t, name in (("PT4", "tdot"), ("I8", "dot")):
            src = f"""kernel k[n](in {t}[n] x, in I8[n] v, out I32[n] y) over [i:n] {{
                y[i] = {name}(I32, x[..], v[..]) + 2147483647;
            }}
            export I32 run() {{ {t}[1] x; I8[1] v; I32[1] y; x[0] = 1; v[0] = 1; k(x,v,y); return y[0]; }}"""
            f = evaluate(src).record
            self.assertEqual((f.operation, f.address.step), ("add.checked.i32", 4))


class IndexedSum(unittest.TestCase):
    def test_empty_bins_and_out_of_range_prefix(self):
        src = """kernel hist[n,m](in I8[n] x, out I8[m] y) over [i:n] {
            if (i != 3) { reduce y[0] = sum(x[i]); }
        }
        export I8 run() {
            I8[4] x = [127,1,-1,9]; I8[3] y = [7,8,9];
            hist(x,y[.. by -1]); return y[2] - y[0] - y[1];
        }"""
        self.assertEqual(evaluate(src).value, Value("I8", 127))
        self.assertEqual(evaluate(src.replace("hist(x,", "hist(x[0..0],")).value, Value("I8", 0))

    def test_place_before_value_and_body_before_epilogue(self):
        src = """kernel hist[n,m](in I8[n] x, out I8[m] y) over [i:n] {
            reduce y[i / 2] = sum(x[i]);
        }
        export I8 run() { I8[3] x = [127,1,1]; I8[1] y; hist(x,y); return 0; }"""
        f = evaluate(src).record
        self.assertEqual((f.operation, f.address.work_item, f.address.step), ("index.checked.i8", 2, 1))
        r = evaluate(src.replace("I8[1] y", "I8[0] y").replace("sum(x[i])", "sum(x[n])"))
        f = r.record
        self.assertEqual((f.limit, f.address.work_item, f.address.step), (Value("I64", 0), 0, 1))
        self.assertEqual(f.position.column, src.splitlines()[1].index("[") + 1)

    def test_epilogue_order_and_atomic_publication(self):
        src = """kernel hist[n,m](in I8[n] x, out I8[m] bins, out I8 total, out I8[n] y) over [i:n] {
            reduce total = sum(100);
            y[i] = x[i];
            reduce bins[i % 2] = sum(x[i]);
        }
        void project(in I8[4] x, inout I8[2] b, inout I8[4] y) {
            I8 t = 0;
            hist(x,b[.. by -1],t,y);
        }"""
        for scalar_first in (False, True):
            body = src
            if scalar_first:
                body = body.replace("out I8[m] bins, out I8 total", "out I8 total, out I8[m] bins")
                body = body.replace("b[.. by -1],t", "t,b[.. by -1]")
            func = check_module(parse_module(body, "gt.ci")).functions["project"]
            x = ArrayVal.owned("I8", (4,), [127, -128, 1, -1])
            b = ArrayVal.owned("I8", (2,), [6, 7])
            y = ArrayVal.owned("I8", (4,), [9] * 4)
            with self.assertRaises(FaultSignal) as fault:
                Machine().call(func, [x, b, y], func.name_pos)
            f = fault.exception.record
            self.assertEqual((f.address.phase, f.address.work_item, f.address.step), (2, None, None))
            self.assertEqual((f.operation, f.exact, f.limit), ("sum.checked.i8.i8", 400 if scalar_first else 128,
                                                            Value("I8", 127)))
            self.assertEqual(f.operands, (Value("I64", 4 if scalar_first else 2),))
            self.assertEqual((b.values(), y.values()), ([6, 7], [9] * 4))

    def test_invalid_forms(self):
        for stmt, code in (("reduce y[0] = min(x[i]);", "C9102"),
                           ("reduce y[0] = sum(x[i]); reduce y[1] = sum(x[i]);", "C9102"),
                           ("reduce y[0] = sum(y[i]);", "C9102"),
                           ("for j in 0..n { reduce y[i] = sum(x[j]); }", "C9102"),
                           ("reduce y[x[i]] = sum(x[i]);", "C2001"),
                           ("y[i] = 1; reduce y[0] = sum(x[i]);", "C9102"),
                           ("y[i] = rand_u64(1,2) as I8;", "C2022"),
                           ("y[i] = rand_u64(1,i,2) as I8;", "C2001")):
            src = f"""kernel h[n](in I8[n] x, out I8[n] y) over [i:n] {{ {stmt} }}
            export I8 run() {{ return 0; }}"""
            self.assertEqual(evaluate(src).diagnostic.code, code)


if __name__ == "__main__":
    unittest.main()
