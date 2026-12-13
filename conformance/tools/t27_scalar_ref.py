"""The independent reference of the ternary scalar cases (unit TS, card TS-1; SPEC-05 12.1).

The 28 `conformance/ternary/scalar_*.ci` cases reproduce the scalar, literal,
formatting and digit-operation fixtures of SPEC-05 12.2 and the C-codes of
misuse. For each case this script states its expected outcome from the integer
definitions of SPEC-05 with Python integers: it executes no CINT code and shares
no code with the cases or with `cint_ref`. It builds on the definitions of
`t27_ref.py` (balanced trits, `rescale3`, the `0t` literal and its printed form),
which are restated from SPEC-05 there, and adds:

- the ranges of section 2 for every I-type and U-type the cases name, `T1` and
  `T27`, and the trit capacity `K` as the least n with R(n) at least the largest
  magnitude;
- the operator families of TR-T1-2 and TR-T27-2: checked (a fault outside the
  range), wrapping (`balres` modulo 3 or 3^27, X-1) and saturating (a clamp),
  floor `/` and `%`; the conversions of TR-T1-5 and TR-T27-3, `wrap` and `sat`
  of SPEC-01 IM-50 for a binary target; `sign` (TR-T1-4);
- the fault records of TR-T27-6 and TR-DIG-0a: operation `<op>.checked.<types>`,
  operands with their own types, the exact value, and the bound on the side of
  the exact value typed by the result type; an `E_SHIFT` limit is the upper end
  of the position range, as for a binary shift (SPEC-01 4.6);
- the output layout of each value case, restated from its source.

A value case regenerates its exact output bytes and its return value; a fault
case its code, operation, operands, exact value and limit; a compile-error case
its code (the position is a SPEC-04 matter and is not restated). `scalar_storage`
also states its two `state.global` lines and `scalar_fuel` its fuel count.

Usage (from the repository root):
    python conformance/tools/t27_scalar_ref.py [--check] [case ...]

Without `--check` it prints one line per case. With `--check` it reads the
frozen `conformance/ternary/<name>.expect` and exits 1 on any difference; a case
that `conformance/held.txt` holds has no file yet and is reported as held. It
never writes a file. Python standard library only; integers only.

Author's note: SPEC-05 12.1 asks that the independent reference be written by an
author other than the cases' author. This first version was written by the
author of the cases; a review by a second author is still to come.
"""

import argparse
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
ROOT = os.path.dirname(os.path.dirname(HERE))
TERNARY = os.path.join(ROOT, "conformance", "ternary")
HELD = os.path.join(ROOT, "conformance", "held.txt")

import t27_ref as d  # noqa: E402  (definitions restated from SPEC-05)

R, M, P27, balres, trits, fmt_t, parse_t = d.R, d.M, d.P27, d.balres, d.trits, d.fmt_t, d.parse_t


# ---------------------------------------------------------------------------
# Types (SPEC-01 2.1, SPEC-05 section 2)

def _range(name):
    if name == "T1":
        return (-1, 1)
    if name == "T27":
        return (-M, M)
    w = int(name[1:])
    if name[0] == "I":
        return (-(1 << (w - 1)), (1 << (w - 1)) - 1)
    return (0, (1 << w) - 1)


def capacity(name):
    lo, hi = _range(name)
    n = 0
    while R(n) < max(-lo, hi):
        n += 1
    return n


def contains(name, v):
    lo, hi = _range(name)
    return lo <= v <= hi


def wrap(name, v):
    """X-1 for a ternary type (balres modulo 3^n), SPEC-01 IM-50 for a binary one."""
    if name == "T1":
        return balres(v, 3)
    if name == "T27":
        return balres(v, P27)
    lo, hi = _range(name)
    return (v - lo) % (hi - lo + 1) + lo


def sat(name, v):
    lo, hi = _range(name)
    return max(lo, min(hi, v))


def sign(v):
    return (v > 0) - (v < 0)


class Fault(Exception):
    def __init__(self, code, operation, operands, exact, limit):
        super().__init__(code)
        self.record = {"code": code, "operation": operation, "operands": operands,
                       "exact": exact, "limit": limit}


def tv(name, v):
    return "%s %d" % (name, v)


def checked(op, name, v, operands, code="E_OVERFLOW", target=None):
    """A checked result in `target` (default `name`); a fault record on the side of v."""
    t = target or name
    if contains(t, v):
        return v
    lo, hi = _range(t)
    raise Fault(code, op, operands, str(v), tv(t, hi if v > hi else lo))


def digit(op, name, x, k):
    """TR-DIG-2 to TR-DIG-6 with the records of TR-DIG-0a."""
    top = capacity(name) - (1 if op == "trit" else 0)
    operation = "%s.checked.%s" % (op, name.lower())
    operands = [tv(name, x), tv("I64", k)]
    if not 0 <= k <= top:
        raise Fault("E_SHIFT", operation, operands, "none", tv("I64", top))
    if op == "trit":
        return trits(x, capacity(name))[k]
    if op == "shl3":
        return checked(operation, name, x * 3 ** k, operands)
    q = d.rescale3(x, k)
    if op == "rescale3":
        return q
    return x - q * 3 ** k


# ---------------------------------------------------------------------------
# Value cases: the output text and the return value, restated from each source

class Out:
    def __init__(self):
        self.parts = []

    def __call__(self, text):
        self.parts.append(text)

    def data(self):
        return "".join(self.parts).encode("ascii")


def floor_div(a, b):
    return a // b


def floor_rem(a, b):
    return a - b * (a // b)


def scalar_t1_values():
    o = Out()
    ops = {"+%": lambda a, b: wrap("T1", a + b), "+|": lambda a, b: sat("T1", a + b),
           "-%": lambda a, b: wrap("T1", a - b), "-|": lambda a, b: sat("T1", a - b),
           "*": lambda a, b: a * b, "*%": lambda a, b: wrap("T1", a * b), "*|": lambda a, b: sat("T1", a * b),
           "/": floor_div, "%": floor_rem}
    for label, f in ops.items():
        o(label)
        for a in (-1, 0, 1):
            for b in (-1, 0, 1):
                if label not in ("/", "%") or b != 0:
                    o(" %d" % f(a, b))
        o("\n")
    o("neg" + "".join(" %d" % -a for a in (-1, 0, 1)))
    o("\n<" + "".join(" %d" % (a < b) for a in (-1, 0, 1) for b in (-1, 0, 1)))
    o("\n==" + "".join(" %d" % (a == b) for a in (-1, 0, 1) for b in (-1, 0, 1)))
    o("\nsign" + "".join(" %d" % sign(v) for v in (-5, 0, 7, -8, 0, 8, 0, 200)))
    o("\nas" + "".join(" %d" % v for v in (-1, 0, 1, 0, 1)))
    o("\nas%" + "".join(" %d" % wrap("T1", v) for v in (2, -2, 3, 4, -9223372036854775807)))
    o("\nas|" + "".join(" %d" % sat("T1", v) for v in (5, -5, 0)))
    # `1 as? T1` holds 1; `2 as? T1` holds .narrow, caught as -1; (-1) as% U8 and as| U8.
    o("\nas? as%%U8 as|U8 %d %d %d %d\n" % (1, -1, wrap("U8", -1), sat("U8", -1)))
    return o.data(), "I64 0", []


def scalar_t27_values():
    o = Out()
    o("TR27-01 %d\n" % (M + 0))
    o("TR27-04 %d %d\n" % (-(-M), -M))
    o("TR27-05 %d %d\n" % (wrap("T27", M + 1), wrap("T27", -M - 1)))
    o("TR27-06 %d %d\n" % (sat("T27", M + 1), sat("T27", -M - 1)))
    big = 2000000000000
    o("*%% *| %d %d %d\n" % (wrap("T27", big * 3), sat("T27", big * 3), wrap("T27", M * M)))
    o("/ %")
    for a, b in ((7, 2), (-7, 2), (8, -3), (-8, -3)):
        o(" %d %d" % (floor_div(a, b), floor_rem(a, b)))
    o("\nTR27-09 %d %d %d\n" % (wrap("T27", 3812798742494), wrap("T27", d.I64_MAX), wrap("T27", d.I64_MIN)))
    o("as| %d %d\n" % (sat("T27", d.I64_MAX), sat("T27", d.I64_MIN)))
    o("U64 %d %d\n" % (wrap("T27", d.U64_MAX), sat("T27", d.U64_MAX)))
    o("as %d %d %d %d %d\n" % (M, wrap("I32", M), sat("I32", M), sat("I32", -M), -2147483648))
    o("as? %d %d\n" % (12345, -1))         # 12345 fits; M + 1 is .narrow, caught as -1
    o("cmp %s %s\n" % ("true" if -M < M else "false", "true"))
    return o.data(), "I64 0", []


def scalar_literals():
    o = Out()
    o("LIT %d %d %d\n" % (parse_t("0tP0N"), parse_t("0t" + "P" * 27), parse_t("0tNPP")))
    o("TR-LIT-1 %d %d %d %d %d %d\n" % (parse_t("0tN"), parse_t("0tPNN"), parse_t("0tPPPPP"),
                                         parse_t("0t" + "N" * 27), parse_t("0t000P0N"), parse_t("0t0")))
    o("expr %d %d\n" % (parse_t("0tP0N") + parse_t("0tPNN") * parse_t("0tN"), parse_t("0tP0N") - 1))
    o("wide %d %d\n" % (parse_t("0t" + "P" * 41), parse_t("0t" + "P" * 40)))
    return o.data(), "I64 0", []


def _pad(text, align, width, fill=" "):
    gap = max(0, width - len(text))
    if align == ">":
        return fill * gap + text
    if align == "<":
        return text + fill * gap
    return fill * (gap // 2) + text + fill * (gap - gap // 2)


def scalar_format():
    o = Out()
    o("FMT-01 %s %s %s\n" % (fmt_t(8), fmt_t(0), fmt_t(-5)))
    o("T27 %d %s %s %s\n" % (M, fmt_t(M), fmt_t(-M), fmt_t(8)))
    o("T1 %d %s %s %s\n" % (-1, fmt_t(-1), fmt_t(0), fmt_t(1)))
    o("binary %s %s %s\n" % (fmt_t(-128), fmt_t(d.U64_MAX), fmt_t(-(1 << 127))))
    o("pad [%s] [%s] [%s] [%s]\n" % (_pad(fmt_t(8), ">", 8), _pad(fmt_t(8), "<", 8), _pad(fmt_t(8), "^", 9, "_"),
                                     _pad("-1", ">", 4)))
    o("sign [+8] [%d] [%s]\n" % (-M, "8".rjust(8, "0")))
    return o.data(), "I64 0", []


def scalar_digits():
    o = Out()
    rs = lambda name, x, k: digit("rescale3", name, x, k)
    for label, name, x, k in (("RS-01", "I64", 5, 1), ("RS-02", "I64", -5, 1), ("RS-03", "I64", 14, 2),
                              ("RS-04", "I64", -14, 2), ("RS-05", "T27", M, 26), ("RS-06", "T27", M, 27),
                              ("RS-08", "I64", d.I64_MAX, 40), ("RS-09", "I64", d.I64_MIN, 40),
                              ("RS-10", "I64", d.I64_MIN, 41), ("RS-12", "U64", d.U64_MAX, 41),
                              ("RS-13", "I8", 122, 5)):
        o("%s %d\n" % (label, rs(name, x, k)))
    o("RS-14 %d\n" % digit("rescale3_rem", "I64", d.I64_MAX, 40))
    o("RS-16 %d\n" % digit("shl3", "T27", 1, 26))
    o("RS-18 %s\n" % " ".join("%d" % digit("trit", "T27", 8, i) for i in range(3)))
    o("RS-20 %d\n" % digit("trit", "I64", d.I64_MAX, 40))
    for label, x in (("RS-21", 2 ** 63), ("RS-22", d.U64_MAX), ("RS-23", R(40)), ("RS-24", R(40) + 1)):
        o("%s %d\n" % (label, rs("U64", x, 40)))
    o("RS-25 %d\n" % rs("I128", 1, 81))
    # RS-26: `shl3(1, 26)` with 1 typed T27; `trit(8, 2)` and `rescale3(100, 2) + 1` with I64 literals.
    o("RS-26 %d %d %d\n" % (digit("shl3", "T27", 1, 26), digit("trit", "I64", 8, 2), rs("I64", 100, 2) + 1))
    back = digit("shl3", "T27", rs("T27", M, 13), 13) + digit("rescale3_rem", "T27", M, 13)
    o("TR-DIG %d %d %d %d\n" % (digit("shl3", "T27", 0, 27), digit("rescale3_rem", "T27", M, 26), back,
                                rs("T27", -M, 27)))
    lo, hi = _range("I1024")
    h = floor_div(lo, 2)
    s = digit("shl3", "I1024", rs("I1024", h, 600), 600) + digit("rescale3_rem", "I1024", h, 600)
    o("I1024 %d %d %d %s\n" % (rs("I1024", lo, 646), rs("I1024", lo, 647), digit("trit", "I1024", lo, 646),
                               "true" if s == h else "false"))
    y = _range("U512")[1]
    o("U512 %d %d\n" % (rs("U512", y, 323), digit("trit", "U512", y, 323)))
    return o.data(), "I64 0", []


def scalar_storage():
    o = Out()
    v = -1000000007
    o("struct %d %d\n" % (v, sign(v)))
    total = sum((1, -2, 3, -4, -6))
    o("module %d %d\n" % (total, sign(total)))
    w = parse_t("0t" + "PN0" * 9)
    ts = trits(w, 27)
    back = sum(t * 3 ** i for i, t in enumerate(ts))
    o("array %d %d %d %d %d %d\n" % (ts[0], ts[1], ts[2], ts[26], w, back))
    name = {-1: 100, 0: 200, 1: 300}
    o("switch %d\n" % (name[ts[0]] + name[ts[1]] + name[ts[26]]))
    # halve(-9) is floor(-9 / 2); halve(M + 1) fails with .narrow and is caught as 7.
    o("union %d %d\n" % (floor_div(-9, 2), 7))
    state = ["ternary.scalar_storage total T27 %d" % total, "ternary.scalar_storage last T1 %d" % sign(total)]
    return o.data(), "I64 0", state


def scalar_fuel():
    a, t = 8, 1
    b = a + a - a * t
    c = sat("T27", wrap("T27", wrap("T27", b + a) - wrap("T27", b * a)) + sat("T27", b + a)
                   - sat("T27", b * a))
    dd = floor_div(c, 3) + floor_rem(c, 3) + (-c)
    s = sign(dd) * t
    u = sat("T1", wrap("T1", wrap("T1", s + t) - wrap("T1", s * t)) + sat("T1", s - t))
    e = digit("rescale3", "T27", digit("shl3", "T27", a, 2), 2) + digit("rescale3_rem", "T27", b, 1) \
        + digit("trit", "T27", c, 3)
    return b"", "T27 %d" % e, [], 1


VALUE = {"scalar_t1_values": scalar_t1_values, "scalar_t27_values": scalar_t27_values,
         "scalar_literals": scalar_literals, "scalar_format": scalar_format, "scalar_digits": scalar_digits,
         "scalar_storage": scalar_storage, "scalar_fuel": scalar_fuel}


# ---------------------------------------------------------------------------
# Fault cases: the operation each case performs on its run-time operands

def _fault(thunk):
    try:
        thunk()
    except Fault as f:
        return f.record
    raise AssertionError("no fault")


def _op(op, name, a, b):
    exact = {"add": a + b, "sub": a - b, "mul": a * b}[op]
    return checked("%s.checked.%s" % (op, name.lower()), name, exact, [tv(name, a), tv(name, b)])


def _as(src, dst, v):
    return checked("as.checked.%s.%s" % (src.lower(), dst.lower()), dst, v, [tv(src, v)], "E_NARROW")


def _div(name, a, b):
    if b == 0:
        raise Fault("E_DIV_ZERO", "div.checked.%s" % name.lower(), [tv(name, a), tv(name, b)], "none", "none")
    return floor_div(a, b)


FAULT = {
    "scalar_t1_01": lambda: _op("add", "T1", 1, 1),
    "scalar_t1_04": lambda: _as("I8", "T1", 2),
    "scalar_t1_narrow_u8": lambda: _as("T1", "U8", -1),
    "scalar_t1_div_zero": lambda: _div("T1", 1, 0),
    "scalar_tr27_02": lambda: _op("add", "T27", M, 1),
    "scalar_tr27_03": lambda: _op("sub", "T27", -M, 1),
    "scalar_tr27_07": lambda: _op("mul", "T27", 1270932914165, 3),
    "scalar_tr27_08": lambda: _as("I64", "T27", 3812798742494),
    "scalar_tr27_narrow_i32": lambda: _as("T27", "I32", M),
    "scalar_rs_07": lambda: digit("rescale3", "T27", M, 28),
    "scalar_rs_11": lambda: digit("rescale3", "I64", 7, -1),
    "scalar_rs_17": lambda: digit("shl3", "T27", 2541865828329, 1),
    "scalar_rs_19": lambda: digit("trit", "T27", M, 27),
    "scalar_rs_25": lambda: digit("rescale3", "I128", 1, 82),
}
# The output before the fault, where a case prints one.
FAULT_STDOUT = {"scalar_rs_25": "RS-25 %d\n" % d.rescale3(1, 81)}

# Compile-error cases: the code SPEC-04 gives each misuse.
COMPILE = {
    "scalar_tr27_11": "C2103",       # `<<` on T27 (TR-T27-2, X-10)
    "scalar_t1_bitwise": "C2103",    # `&` on T1 (TR-T1-2, X-10)
    "scalar_rem_unsigned": "C2103",  # rescale3_rem on a U-type (TR-DIG-5, X-10)
    "scalar_lit_03": "C2003",        # 0tPPPPPP = 364 outside I8 (TR-LIT-1, SPEC-01 IM-23)
    "scalar_fmt_01_alt": "C1037",    # `#` with `t` (TR-FMT-2)
    "scalar_mixed": "C2001",         # T27 + I64 (TR-PRIN-4)
    "scalar_digit_rule4": "C2001",   # shl3(1, 2) is I64 beside T27 (TR-DIG-0)
}

CASES = tuple(sorted(list(VALUE) + list(FAULT) + list(COMPILE)))


def expected(name):
    """The expected `.expect` fields of a case, as (key, value) pairs in CONF-11 order."""
    if name in VALUE:
        r = VALUE[name]()
        data, ret, state = r[0], r[1], r[2]
        out = [("outcome", "value"), ("stdout-bytes", "%d" % len(data))]
        if data:
            out.append(("stdout-sha256", hashlib.sha256(data).hexdigest()))
        out.append(("return", ret))
        if len(r) > 3:
            out.append(("fuel-consumed", "%d" % r[3]))
        out += [("state.global", s) for s in state]
        return out
    if name in FAULT:
        rec = _fault(FAULT[name])
        data = FAULT_STDOUT.get(name, "").encode("ascii")
        out = [("outcome", "fault"), ("stdout-bytes", "%d" % len(data))]
        if data:
            out.append(("stdout-sha256", hashlib.sha256(data).hexdigest()))
        out += [("fault.code", rec["code"]), ("fault.operation", rec["operation"])]
        out += [("fault.operand", x) for x in rec["operands"]]
        out += [("fault.exact", rec["exact"]), ("fault.limit", rec["limit"])]
        return out
    return [("outcome", "compile-error"), ("diagnostic.code", COMPILE[name])]


def held_cases():
    out = set()
    with open(HELD, "r", encoding="utf-8") as fh:
        for line in fh:
            if line.strip() and not line.startswith("#"):
                out.add(line.split()[0])
    return out


def frozen(name):
    path = os.path.join(TERNARY, name + ".expect")
    if not os.path.isfile(path):
        return None
    with open(path, "rb") as fh:
        return [tuple(line.partition(" ")[::2]) for line in fh.read().decode("ascii").split("\n") if line]


def compare(name):
    """None when the case is held; else the list of differences from its frozen file."""
    lines = frozen(name)
    if lines is None:
        return None if "ternary/" + name in held_cases() else ["no frozen file and not held"]
    diffs = []
    for key, value in expected(name):
        got = [v for k, v in lines if k == key]
        if key in ("fault.operand", "state.global"):
            want = [v for k, v in expected(name) if k == key]
            if got != want:
                diffs.append("%s: frozen %s, reference %s" % (key, got, want))
            continue
        if got != [value]:
            diffs.append("%s: frozen %s, reference %s" % (key, got[0] if got else "(absent)", value))
    return sorted(set(diffs))


def case_name(arg):
    name = arg[len("ternary/"):] if arg.startswith("ternary/") else arg
    if name not in CASES:
        raise argparse.ArgumentTypeError("unknown case %s" % arg)
    return name


def main(argv=None):
    ap = argparse.ArgumentParser(description="Independent reference of the ternary scalar cases (unit TS).")
    ap.add_argument("--check", action="store_true", help="compare with the frozen .expect files")
    ap.add_argument("cases", nargs="*", type=case_name, metavar="case")
    ns = ap.parse_args(argv)
    names = ns.cases or list(CASES)
    differ = held = 0
    for name in names:
        if not ns.check:
            print("ternary/%s %s" % (name, " ".join("%s=%s" % kv for kv in expected(name))))
            continue
        diffs = compare(name)
        if diffs is None:
            held += 1
            print("ternary/%s held" % name)
        elif diffs:
            differ += 1
            for x in diffs:
                print("ternary/%s differs: %s" % (name, x))
        else:
            print("ternary/%s agrees" % name)
    if ns.check:
        print("t27_scalar_ref: %d cases, %d held, %d differ" % (len(names), held, differ))
    return 1 if differ else 0


if __name__ == "__main__":
    sys.exit(main())
