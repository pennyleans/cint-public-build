"""Numeric types of the integer machine (SPEC-01 section 2) and typed values.

Every value is a Python int together with the name of its type. Ranges come
from SPEC-01 2.1 (`MIN(T)`, `MAX(T)`); `wrap` and `sat` are the functions of
SPEC-01 1.2. No floating point is used anywhere in this package.
"""
from __future__ import annotations

import re
from dataclasses import dataclass


@dataclass(frozen=True)
class IntType:
    name: str
    signed: bool
    width: int

    @property
    def min(self) -> int:
        return -(1 << (self.width - 1)) if self.signed else 0

    @property
    def max(self) -> int:
        return (1 << (self.width - 1)) - 1 if self.signed else (1 << self.width) - 1

    @property
    def ident(self) -> str:
        """The lowercase spelling used in operation identifiers (SPEC-01 9.8)."""
        return self.name.lower()

    def contains(self, v: int) -> bool:
        """`in(T, v)` of SPEC-01 1.2."""
        return self.min <= v <= self.max

    def wrap(self, v: int) -> int:
        """`wrap(T, v)`: the unique r in range with r = v (mod 2^w)."""
        r = v & ((1 << self.width) - 1)
        if self.signed and r > self.max:
            r -= 1 << self.width
        return r

    def sat(self, v: int) -> int:
        """`sat(T, v)`: clamp to [MIN(T), MAX(T)]."""
        return self.min if v < self.min else self.max if v > self.max else v

    def bits(self, v: int) -> int:
        """The two's complement storage bits of `v` as an unsigned value."""
        return v & ((1 << self.width) - 1)


@dataclass(frozen=True)
class TernaryType:
    """`T1`, `T27` or `T2` (SPEC-05 3.1, 3.2, 3.2a): the integers [-R(n), R(n)] of `n` balanced trits.

    Its interface is IntType's: `min`, `max`, `contains`, `wrap` and `sat` act on values,
    so the operator families and conversions of SPEC-01 section 4 apply unchanged with
    `wrap` read as `balres` modulo 3^n (SPEC-05 X-1, TR-T1-2, TR-T27-2). `width` is the
    carrier's (TR-T1-6: one byte; TR-T27-4: an I64); no operation reads the bits of a
    ternary value, so shifts, bitwise operators and `!bits` are refused before they reach it."""
    name: str
    trits: int
    width: int

    signed = True
    ternary = True

    @property
    def max(self) -> int:
        return (3 ** self.trits - 1) // 2

    @property
    def min(self) -> int:
        return -self.max

    @property
    def ident(self) -> str:
        return self.name.lower()

    def contains(self, v: int) -> bool:
        return -self.max <= v <= self.max

    def wrap(self, v: int) -> int:
        """`balres_(3^n)(v)`: the unique r in range with r = v (mod 3^n) (SPEC-05 1.2, X-1)."""
        m = 3 ** self.trits
        return (v + self.max) % m - self.max

    def sat(self, v: int) -> int:
        return self.min if v < self.min else self.max if v > self.max else v

    def bits(self, v: int) -> int:
        """The carrier's two's complement bits (TR-T1-6, TR-T27-4)."""
        return v & ((1 << self.width) - 1)


_ALL = [IntType("I%d" % w, True, w) for w in (8, 16, 32, 64, 128, 256, 512, 1024)]
_ALL += [IntType("U%d" % w, False, w) for w in (8, 16, 32, 64)]
# SPEC-01 IM-6 (decision 2026-10-09, BX15-02): U128 to U512; U1024 stays Proposed.
_ALL += [IntType("U%d" % w, False, w) for w in (128, 256, 512)]
# SPEC-05 3.1 and 3.2 (unit TS, rulings OQ-471 to OQ-475): the ternary scalars.
_ALL += [TernaryType("T1", 1, 8), TernaryType("T27", 27, 64)]
# SPEC-05 3.2a (unit GT2): the 2-trit scalar of the DF_GT2_XS weights, an I8 carrier.
_ALL += [TernaryType("T2", 2, 8)]
INT_TYPES = {t.name: t for t in _ALL}
TERNARY_NAMES = ("T1", "T27", "T2")

# Types of the scalar surface that conformance programs use (I8..I64, U8..U64).
SCALAR_INT_NAMES = ("I8", "I16", "I32", "I64", "U8", "U16", "U32", "U64")
WIDE_INT_NAMES = ("I128", "I256", "I512", "I1024")
UNSIGNED_WIDE_INT_NAMES = ("U128", "U256", "U512")

BOOL = "Bool"
Z = "Z"   # mathematical integer; appears only as a fault-record value


def int_type(name: str) -> IntType:
    try:
        return INT_TYPES[name]
    except KeyError:
        raise ValueError("not a binary integer type: %r" % (name,)) from None


def is_int_type(name) -> bool:
    return isinstance(name, str) and name in INT_TYPES


def is_ternary(name) -> bool:
    """`T1`, `T27` or `T2` (SPEC-05 section 3)."""
    return isinstance(name, str) and name in TERNARY_NAMES


def trit_capacity(name: str) -> int:
    """SPEC-05 section 2: `K`, the least n with R(n) at least the type's largest magnitude."""
    t = int_type(name)
    if getattr(t, "ternary", False):
        return t.trits
    big = max(-t.min, t.max)
    n, r = 0, 0
    while r < big:
        n, r = n + 1, 3 * r + 1
    return n


def type_from_ident(ident: str) -> str:
    """Map an operation-identifier type component (`i64`) back to its name (`I64`)."""
    if ident == "bool":
        return BOOL
    name = ident.upper()
    if name in INT_TYPES:
        return name
    raise ValueError("unknown or unsupported type component: %r" % (ident,))


def unsigned_of(t) -> IntType:
    """The unsigned type of the same width (SPEC-01 4.3, `uabs`)."""
    return int_type("U%d" % t.width)


@dataclass(frozen=True)
class Value:
    """A typed value: `type` is a type name (`"I64"`, `"Bool"`), `value` an int or bool."""
    type: str
    value: object

    def render(self) -> str:
        """`<Type> <decimal>`, the typed-value form of `.expect` files (SPEC-09 CONF-01); a
        fixed-point value is `Q16.16 raw 98304`, its storage integer (CONF-11 rule 14, BX15-03)."""
        if self.type == BOOL:
            return "Bool " + ("true" if self.value else "false")
        if _Q_NAME.match(self.type):
            return "%s raw %d" % (self.type, self.value)
        return "%s %d" % (self.type, self.value)


_Q_NAME = re.compile(r"Q[1-9][0-9]*\.(?:0|[1-9][0-9]*)\Z")
