"""The `.expect` program-case format (SPEC-09 9.2 CONF-01, CONF-11).

Canonical text: ASCII, LF line ends including after the last line, one
`<key> <value>` field per line, keys in a fixed order. Format 1 is the T1
layout. Format 2 (decision 23, slice 2 patch D-10) has the third line
`format 2`, writes `fault.source-map self` and one `fault.stack` line per
stack position in every fault record, and ends a run with one `state.global`
line per scalar module-level variable (CONF-11 rules 5 and 10). Format 3
(decision 2026-10-05, BX12-21) is format 2 with the outcome `error` of an entry
that returns an error, with its `error.set`, `error.value` and `error.tag` lines
after `fuel-consumed` (rule 12). Format 4 (decision 2026-10-05, box 09 ruling
R9) adds the kernel form of a fault record: `fault.descriptor`, `fault.phase`
and `fault.kernel` lines and the kernel address (rule 13). Format 5 (decision
2026-10-09, box 15 ruling BX15-03) adds the value types `U128` to `U512` and
the fixed-point form `Q16.16 raw 98304` (rule 14); `cint_ref` writes the
unsigned wide types, and its reader takes both. Format 7 (unit TS, SPEC-05
TR-T27-6; SPEC-09I.60, ref/OPEN.md REF-OQ-51) is format 5
with the ternary value types `T1` and `T27` (rule 16); format 6 and rule 15 are
the float lane's (cint/float-lane, SPEC-10 FL-43). A file without the `format`
line is format 1 and is compared in format 1.
"""
from __future__ import annotations

import hashlib
import re
from dataclasses import dataclass, field

# Keys in canonical order. A key marked repeatable may occur several times in a row.
KEY_ORDER = [
    "case", "clause", "format", "source", "outcome", "stdout-bytes", "stdout-sha256", "return",
    "fuel-consumed", "error.set", "error.value", "error.tag",
    "fault.code", "fault.operation", "fault.operand", "fault.descriptor", "fault.exact", "fault.limit",
    "fault.position", "fault.revision", "fault.source-map", "fault.phase", "fault.kernel", "fault.address",
    "fault.stack-depth", "fault.stack",
    "diagnostic.code", "diagnostic.position", "diagnostic.fault.code", "diagnostic.fault.operation",
    "diagnostic.fault.operand", "diagnostic.fault.exact", "diagnostic.fault.limit",
    "refused.reason", "state.global",
]
REPEATABLE = {"fault.operand", "fault.descriptor", "diagnostic.fault.operand", "fault.stack", "state.global"}
FORMAT2_KEYS = ("format", "fault.source-map", "fault.stack", "state.global")
FORMAT3_KEYS = ("error.set", "error.value", "error.tag")
FORMAT4_KEYS = ("fault.descriptor", "fault.phase", "fault.kernel")
FORMATS = (1, 2, 3, 4, 5, 7)
LATER = ("2", "3", "4", "5", "7")
PHASES = ("entry", "work-item", "epilogue")
_RANK = {k: i for i, k in enumerate(KEY_ORDER)}
OUTCOMES = ("value", "fault", "error", "compile-error", "refused")
SOURCES = ("anchor", "reference", "compile-error")


@dataclass
class Expect:
    lines: list = field(default_factory=list)      # [(key, value)]

    def get(self, key, default=None):
        for k, v in self.lines:
            if k == key:
                return v
        return default

    def getall(self, key):
        return [v for k, v in self.lines if k == key]

    @property
    def format(self) -> int:
        """2 to 5 or 7 for a file with the line `format 2` to `format 7`, else 1 (SPEC-09 CONF-11)."""
        f = self.get("format")
        return int(f) if f in LATER else 1


def parse(text: str) -> Expect:
    if not text.endswith("\n"):
        raise ValueError("an .expect file ends with LF")
    if "\r" in text:
        raise ValueError("an .expect file uses LF line ends only")
    if not text.isascii():
        raise ValueError("an .expect file is ASCII")
    e = Expect()
    last = -1
    for n, line in enumerate(text[:-1].split("\n"), start=1):
        key, sep, value = line.partition(" ")
        if not sep or not value or value != value.strip():
            raise ValueError("line %d: expected `<key> <value>`" % n)
        if key not in _RANK:
            raise ValueError("line %d: unknown key %r" % (n, key))
        rank = _RANK[key]
        if rank < last or (rank == last and key not in REPEATABLE):
            raise ValueError("line %d: key %r is out of order or repeated" % (n, key))
        last = rank
        e.lines.append((key, value))
    if e.get("case") is None or e.get("outcome") is None:
        raise ValueError("an .expect file has `case` and `outcome` lines")
    if e.get("outcome") not in OUTCOMES:
        raise ValueError("unknown outcome %r" % e.get("outcome"))
    _check_format(e)
    return e


def _check_format(e: Expect):
    """CONF-11: `format 2` to `format 5` is the third line; a format 1 file has no line of a
    later format, a file below format 3 no `error` outcome (rule 12), a file below format 4
    no format 4 line, and a file below format 5 no value of a `U128` to `U512` or fixed-point
    type (rule 14); a fault record of format 2 or later has
    `fault.source-map` and `fault.stack-depth` stack lines (rule 5); in format 4 a kernel
    fault has its phase, kernel and address, with a work-item and step exactly in phase
    `work-item`, and any other fault has none of these (rule 13). An `error` outcome has
    the three `error.*` lines and no `return` line, and no other outcome has them."""
    keys = [k for k, _ in e.lines]
    if e.get("outcome") == "error":
        if [k for k in keys if k in FORMAT3_KEYS] != list(FORMAT3_KEYS) or "return" in keys:
            raise ValueError("an error outcome has `error.set`, `error.value` and `error.tag` lines and no `return` "
                             "line (CONF-11 rule 12)")
    elif any(k in FORMAT3_KEYS for k in keys):
        raise ValueError("error lines outside an error outcome")
    if "format" not in keys:
        late = [k for k in keys if k in FORMAT2_KEYS or k in FORMAT4_KEYS]
        if late:
            raise ValueError("a format 1 file has no %s line" % late[0])
        late = _format5_line(e.lines)
        if late:
            raise ValueError("`%s %s`: a value of this type is written in format 5 or later (CONF-11 rule 14)" % late)
        late = _format7_line(e.lines)
        if late:
            raise ValueError("`%s %s`: a T1, T2 or T27 value is written in format 7 (CONF-11 rule 16)" % late)
        if e.get("outcome") == "error":
            raise ValueError("an error outcome appears only in a file of format 3 or later (CONF-11 rule 12)")
        return
    if keys.index("format") != 2 or e.get("format") not in LATER:
        raise ValueError("the third line of a later-format file is `format 2` to `format 5` or `format 7`")
    if e.format < 3 and e.get("outcome") == "error":
        raise ValueError("an error outcome appears only in a file of format 3 or later (CONF-11 rule 12)")
    if e.format < 4 and any(k in FORMAT4_KEYS for k in keys):
        raise ValueError("a format %d file has no %s line" % (e.format, next(k for k in keys if k in FORMAT4_KEYS)))
    if e.format < 5:
        late = _format5_line(e.lines)
        if late:
            raise ValueError("`%s %s`: a value of this type is written in format 5 or later (CONF-11 rule 14)" % late)
    if e.format < 7:
        late = _format7_line(e.lines)
        if late:
            raise ValueError("`%s %s`: a T1, T2 or T27 value is written in format 7 (CONF-11 rule 16)" % late)
    if e.get("outcome") == "fault":
        depth = e.get("fault.stack-depth")
        if e.get("fault.source-map") != "self" or depth is None or not depth.isdigit() \
                or int(depth) != len(e.getall("fault.stack")):
            raise ValueError("a format 2 fault record has `fault.source-map self` and one `fault.stack` "
                             "line per stack position (CONF-11 rule 5)")
        phase, address = e.get("fault.phase"), e.get("fault.address", "").split(" ")
        if phase is None:
            if e.get("fault.kernel") is not None or e.getall("fault.descriptor"):
                raise ValueError("kernel fault lines without `fault.phase` (CONF-11 rule 13)")
        elif phase not in PHASES or e.get("fault.kernel") is None or len(address) != 3 or \
                (address[1:] == ["none", "none"]) != (phase != "work-item"):
            raise ValueError("a kernel fault has its phase, kernel and address, with a work-item and step in "
                             "phase work-item only (CONF-11 rule 13)")
    elif any(k.startswith("fault.") for k in keys):
        raise ValueError("fault lines outside a fault outcome")
    if e.getall("state.global") and e.get("outcome") not in ("value", "fault", "error"):
        raise ValueError("state.global lines follow a run outcome only")


def render(e: Expect) -> str:
    return "".join("%s %s\n" % (k, v) for k, v in e.lines)


def _ascii(text: str) -> str:
    return " ".join(text.encode("ascii", "backslashreplace").decode("ascii").split())


def _pairs(lines):
    out = []
    for line in lines:
        k, _, v = line.partition(" ")
        out.append((k, v))
    return out


# CONF-11 rule 14: the types of format 5, where a typed value or a descriptor's element type is written.
_FORMAT5_TYPE = re.compile(r"(?:^|\s)(?:U(?:128|256|512)|Q[0-9]+\.[0-9]+)\s")


def _format5_line(lines):
    """The first (key, value) that holds a type of format 5, or None."""
    for k, v in lines:
        if (k in ("return", "state.global", "error.tag") or k.startswith(("fault.", "diagnostic.fault."))) \
                and _FORMAT5_TYPE.search(v):
            return (k, v)
    return None


# CONF-11 rule 16 (unit TS): the ternary value types of format 7.
_FORMAT7_TYPE = re.compile(r"(?:^|\s)T(?:1|2|27)\s")


def _format7_line(lines):
    """The first (key, value) that holds a T1, T2 or T27 value, or None."""
    for k, v in lines:
        if (k in ("return", "state.global") or k.startswith(("fault.", "diagnostic.fault."))) \
                and _FORMAT7_TYPE.search(v):
            return (k, v)
    return None


def from_outcome(o, case: str, clause: str | None = None, source: str | None = None,
                 fmt: int = 1) -> Expect:
    """The `.expect` text of an `exec.Outcome` in format `fmt` (SPEC-09 CONF-11). An `error`
    outcome has no text below format 3 (rule 12)."""
    if fmt not in FORMATS:
        raise ValueError("cint_ref writes .expect formats 1 to 5 and 7, not %r" % (fmt,))
    if o.kind == "error" and fmt < 3:
        raise ValueError("an error outcome is written in format 3 or later (SPEC-09 CONF-11 rule 12), not %d" % fmt)
    e = Expect()
    e.lines.append(("case", case))
    if clause:
        e.lines.append(("clause", clause))
    if fmt >= 2:
        e.lines.append(("format", str(fmt)))
    if source is None:
        source = "compile-error" if o.kind == "compile-error" else "reference"
    e.lines.append(("source", source))
    e.lines.append(("outcome", o.kind))
    if o.kind in ("value", "fault", "error"):
        e.lines.append(("stdout-bytes", str(len(o.stdout))))
        if o.stdout:
            e.lines.append(("stdout-sha256", hashlib.sha256(o.stdout).hexdigest()))
        if o.kind == "value" and o.value is not None:
            e.lines.append(("return", o.value.render()))
        e.lines.append(("fuel-consumed", str(o.fuel)))
        if o.kind == "error":
            e.lines += list(zip(FORMAT3_KEYS, o.error))
        if o.kind == "fault":
            e.lines += _pairs(o.record.to_expect_lines(fmt))
        if fmt >= 2:
            e.lines += [("state.global", "%s %s %s" % (m, n, v.render())) for m, n, v in o.state]
    elif o.kind == "compile-error":
        e.lines += _pairs(o.diagnostic.to_expect_lines())
    else:
        e.lines.append(("refused.reason", _ascii(o.message) or "unspecified"))
    late = _format5_line(e.lines) if fmt < 5 else None
    if late:
        # CONF-11 rule 14 (BX15-03): formats 1 to 4 have int-type U8 to U64 only, and no fixed point.
        raise ValueError("`%s %s`: U128 to U512 and fixed-point values are written in .expect format 5 (SPEC-09 "
                         "CONF-11 rule 14), not %d" % (late + (fmt,)))
    late = _format7_line(e.lines) if fmt < 7 else None
    if late:
        # CONF-11 rule 16 (units TS and GT2): T1, T2 and T27 values are written in format 7.
        raise ValueError("`%s %s`: T1, T2 and T27 values are written in .expect format 7 (SPEC-09 CONF-11 rule 16), "
                         "not %d" % (late + (fmt,)))
    return e


def first_difference(expected: Expect, actual: Expect):
    """None when equal, else (line number, expected line or None, actual line or None)."""
    a = ["%s %s" % kv for kv in expected.lines]
    b = ["%s %s" % kv for kv in actual.lines]
    for i in range(max(len(a), len(b))):
        x = a[i] if i < len(a) else None
        y = b[i] if i < len(b) else None
        if x != y:
            return (i + 1, x, y)
    return None
