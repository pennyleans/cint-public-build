"""Tests for t27_scalar_ref.py, the independent reference of the ternary scalar cases (unit TS, card TS-1).

Every expected value below is copied from the SPEC-05 text: the fixtures of 12.2, the tables of
TR-T1-2, TR-T1-5, TR-T27-2 and TR-T27-3, the examples of TR-LIT-1 and TR-FMT-2, the capacities of
section 2 and the records of TR-T27-6. The last class checks every case against its frozen
`.expect` file, or that `conformance/held.txt` holds it, and the `.expect` grammar of format 7.

Run from the repository root:
    python -m unittest discover -s conformance/tools -p "test_*.py" -v
"""

import glob
import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
ROOT = os.path.dirname(os.path.dirname(HERE))

import t27_scalar_ref as s  # noqa: E402

M = 3812798742493


def field(name, key):
    return [v for k, v in s.expected(name) if k == key]


class Definitions(unittest.TestCase):
    def test_capacities(self):
        # SPEC-05 section 2.
        for name, k in (("T1", 1), ("T27", 27), ("I8", 6), ("U8", 6), ("I16", 11), ("U16", 11), ("I32", 21),
                        ("U32", 21), ("I64", 41), ("U64", 42), ("I128", 81), ("I256", 162), ("I512", 324),
                        ("I1024", 647), ("U128", 82), ("U256", 163), ("U512", 324)):
            self.assertEqual(s.capacity(name), k, name)

    def test_t1_tables(self):
        # TR-T1-2 and TR-T1-5, and fixtures T1-02, T1-03 and T1-05.
        self.assertEqual(s.wrap("T1", 1 + 1), -1)
        self.assertEqual(s.sat("T1", -1 + -1), -1)
        self.assertEqual(s.sat("T1", 1 + 1), 1)
        self.assertEqual([s.wrap("T1", v) for v in (2, -2, 3)], [-1, 1, 0])
        self.assertEqual(s.sat("T1", 5), 1)
        self.assertEqual(s.wrap("U8", -1), 255)

    def test_t27_tables(self):
        # TR-T27-2 and TR-T27-3, and fixtures TR27-05, TR27-06 and TR27-09.
        self.assertEqual(s.wrap("T27", M + 1), -M)
        self.assertEqual(s.sat("T27", M + 1), M)
        self.assertEqual(s.wrap("T27", 3812798742494), -3812798742493)
        self.assertEqual(s.sat("T27", 2 ** 63 - 1), M)

    def test_digit_fixtures(self):
        # SPEC-05 12.2 RS rows.
        rs = lambda t, x, k: s.digit("rescale3", t, x, k)
        self.assertEqual([rs("I64", 5, 1), rs("I64", -5, 1), rs("I64", 14, 2), rs("I64", -14, 2)], [2, -2, 2, -2])
        self.assertEqual([rs("T27", M, 26), rs("T27", M, 27)], [1, 0])
        self.assertEqual([rs("I64", 2 ** 63 - 1, 40), rs("I64", -2 ** 63, 40), rs("I64", -2 ** 63, 41)], [1, -1, 0])
        self.assertEqual(rs("U64", 2 ** 64 - 1, 41), 1)
        self.assertEqual(rs("I8", 122, 5), 1)
        self.assertEqual(s.digit("rescale3_rem", "I64", 2 ** 63 - 1, 40), -2934293422202152994)
        self.assertEqual(s.digit("shl3", "T27", 1, 26), 2541865828329)
        self.assertEqual([s.digit("trit", "T27", 8, i) for i in range(3)], [-1, 0, 1])
        self.assertEqual(s.digit("trit", "I64", 2 ** 63 - 1, 40), 1)
        self.assertEqual([rs("U64", x, 40) for x in (2 ** 63, 2 ** 64 - 1, 6078832729528464400,
                                                       6078832729528464401)], [1, 2, 0, 1])
        self.assertEqual(rs("I128", 1, 81), 0)

    def test_literals_and_format(self):
        # TR-LIT-1 and TR-FMT-2, fixtures LIT-01, LIT-02, LIT-04 and FMT-01.
        self.assertEqual(s.parse_t("0tP0N"), 8)
        self.assertEqual(s.parse_t("0t" + "P" * 27), M)
        self.assertEqual(s.parse_t("0tNPP"), -5)
        self.assertEqual(s.parse_t("0tPPPPPP"), 364)
        self.assertEqual([s.fmt_t(8), s.fmt_t(0), s.fmt_t(-5)], ["0tP0N", "0t0", "0tNPP"])


class Records(unittest.TestCase):
    """TR-T27-6 and TR-DIG-0a: the fault records of the fault cases."""

    def test_tr27_02(self):
        self.assertEqual(field("scalar_tr27_02", "fault.operation"), ["add.checked.t27"])
        self.assertEqual(field("scalar_tr27_02", "fault.operand"), ["T27 3812798742493", "T27 1"])
        self.assertEqual(field("scalar_tr27_02", "fault.limit"), ["T27 3812798742493"])

    def test_tr27_07_exact(self):
        self.assertEqual(field("scalar_tr27_07", "fault.exact"), ["3812798742495"])

    def test_narrow_records(self):
        self.assertEqual(field("scalar_tr27_08", "fault.operation"), ["as.checked.i64.t27"])
        self.assertEqual(field("scalar_tr27_narrow_i32", "fault.operation"), ["as.checked.t27.i32"])
        self.assertEqual(field("scalar_t1_04", "fault.limit"), ["T1 1"])

    def test_shift_records(self):
        self.assertEqual(field("scalar_rs_07", "fault.code"), ["E_SHIFT"])
        self.assertEqual(field("scalar_rs_07", "fault.limit"), ["I64 27"])
        self.assertEqual(field("scalar_rs_19", "fault.limit"), ["I64 26"])
        self.assertEqual(field("scalar_rs_11", "fault.operand"), ["I64 7", "I64 -1"])
        self.assertEqual(field("scalar_rs_17", "fault.code"), ["E_OVERFLOW"])

    def test_every_case_has_one_expectation(self):
        names = sorted(os.path.basename(p)[:-3] for p in glob.glob(os.path.join(ROOT, "conformance", "ternary",
                                                                                "scalar_*.ci")))
        self.assertEqual(names, list(s.CASES))
        self.assertEqual(len(names), 28)


class Frozen(unittest.TestCase):
    def test_check(self):
        """Every case agrees with its frozen file or is held."""
        self.assertEqual(s.main(["--check"]), 0)

    def test_format_7_grammar(self):
        """CONF-11 rule 16: a T27 value appears only in a format 7 file."""
        tool = os.path.join(HERE, "check_expect_abnf.py")
        base = ("case x/y\nclause c\n%ssource reference\noutcome value\nstdout-bytes 0\nreturn T27 8\n"
                "fuel-consumed 1\n")
        with self.subTest("format 7"):
            self.assertEqual(self._abnf(tool, base % "format 7\n"), 0)
        with self.subTest("format 5"):
            self.assertEqual(self._abnf(tool, base % "format 5\n"), 1)

    def _abnf(self, tool, text):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "x.expect")
            with open(path, "w", newline="\n") as fh:
                fh.write(text)
            return subprocess.run([sys.executable, tool, path], cwd=ROOT, capture_output=True).returncode


if __name__ == "__main__":
    unittest.main()
