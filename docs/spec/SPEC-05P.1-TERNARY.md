# SPEC-05P.1: Ternary scalars

SPEC-05P.1, edition 1 of the cint ternary specification, cint v0.3.0, 2026-12-10.

<a id="foreword"></a>

## Foreword

This document specifies the balanced ternary scalar types `T1` and `T27` of the cint language, their literals and formatting, the digit operations `trit`, `shl3`, `rescale3` and `rescale3_rem`, and how ternary values cross the host boundary and appear in fault records. cint 0.3.0 implements this edition on the executors named in clause 11.

**This edition is experimental.** cint 0.3.0 is a pre-release, and a later 0.3 release may change any rule of this document. Packed trit arrays, the ternary dot product and ternary kernels are not part of this edition.

Each rule ends with one or more clause identifiers in brackets, such as [TR-T27-2]. An identifier names one rule across editions: a rule keeps its identifier when its text moves, and an identifier is never reused. Section numbers belong to this edition. Annex A lists every clause identifier and where it is.

This is the first public edition of SPEC-05. Its identifiers are those of the cint internal specification of the same number, so a diagnostic or a test that cites `SPEC-05 TR-DIG-4` finds the rule here.

<a id="introduction"></a>

## Introduction

Balanced ternary writes an integer in base 3 with the digits -1, 0 and +1, so a sign needs no digit of its own and rounding to the nearest multiple of a power of 3 is the deletion of low digits. cint gives it two scalar types, a single trit `T1` and a 27-trit word `T27`, defined entirely by the integers they hold. A `T27` addition, a `rescale3` or a fault on either has one result whatever the radix of the machine that runs it.

The program below prints the largest `T27` value, its balanced ternary form, and what the three arithmetic families do one step past it:

```cint t27_ops.ci
T27 m = 3812798742493;
T27 w = m +% 1;
T27 s = m +| 1;
T1 a = 1 +% 1;
T1 b = 5 as| T1;
U8 c = (-1 as T1) as% U8;
"{w} {s} {a} {b} {c}\n";
```

```text
-3812798742493 3812798742493 -1 1 255
```

The checked form `m + 1` faults `E_OVERFLOW` (6.2, example 5).

<a id="scope"></a>

## 1 Scope

This document specifies:

- the principle that every ternary value is an integer of a declared range (4);
- the types `T1` and `T27`: their values, operators, conversions and storage (5, 6);
- balanced ternary literals and the `t` format (7);
- the digit operations `trit`, `shl3`, `rescale3` and `rescale3_rem` on `T27` and on every integer type (8);
- how a ternary value enters from the host program, a checkpoint or a buffer registration, and how it is serialized (9);
- the fuel of ternary operations (10);
- what cint 0.3.0 implements of this document, and what it refuses (11);
- the conformance cases that test it (12).

It does not specify packed trit arrays (`PT5`, `PT4`), the three-valued connectives on `T1`, the ternary dot product `tdot`, ternary kernels, or ternary hardware. This edition reserves none of their names; `tdot` is reserved by SPEC-04P.6 7.1, which gives it no meaning.

<a id="normative-references"></a>

## 2 Normative references

- SPEC-01P.4, *Canonical encodings and identity*, edition 4. Used for the operator families, conversions, fault records, fuel and serialization of integer values (4 to 10).
- SPEC-03P.3, *The host interface: C and Python*, edition 3. Used for host entry arguments, borrows, buffer registrations and refusals (9).
- SPEC-04P.6, *The cint language*, edition 6. Used for literals, typing by context, the `t` format, diagnostics and refusals (5 to 8, 11).
- SPEC-09P.8, *Toolchain and conformance*, edition 8. Used for the conformance suite and its expectation files (12).

<a id="terms"></a>

## 3 Terms, definitions and notation

<a id="term-trit"></a>**3.1 trit**: a balanced ternary digit, one of -1, 0 and +1, written `N`, `0` and `P` in a literal.

<a id="term-balanced-representation"></a>**3.2 balanced representation**: for an integer `x`, the sequence of trits `t_0, t_1, ...` with `x = sum(t_i * 3^i)`; trit 0 is the least significant (8.1).

<a id="term-trit-capacity"></a>**3.3 trit capacity**: for a type, the smallest `n` such that every value of the type has a balanced representation of `n` trits; written `K` (4, table 1).

<a id="term-carrier"></a>**3.4 carrier**: the stored form of a ternary value: one byte for `T1`, eight bytes for `T27` (5.5, 6.4).

<a id="symbols"></a>

### 3.5 Symbols

| Symbol | Meaning |
| --- | --- |
| `R(n)` | `(3^n - 1) / 2`, the largest magnitude that `n` trits can represent |
| `M` | `R(27)` = 3,812,798,742,493, the largest `T27` value |
| `t_i` | trit `i` of a value |
| `balres_N(z)` | for odd `N`, the unique integer `r` with `r` congruent to `z` modulo `N` and `-(N-1)/2 <= r <= (N-1)/2` |
| `K` | the trit capacity of a type |

<a id="principle"></a>

## 4 Principle

1. <a id="TR-PRIN-1"></a>The value of every ternary expression is a mathematical integer, and its type declares the set of integers it may hold. An operation is defined by a function on integers, followed where stated by a range check, a wrap or a saturation against that set [TR-PRIN-1].
2. <a id="TR-PRIN-2"></a>No result, fault or rounding depends on the radix of the machine that runs the program. A binary implementation and a balanced ternary implementation of the same program give the same values, the same faults with the same operands, and the same serialized bytes [TR-PRIN-2].
3. <a id="TR-PRIN-3"></a>A carrier is specified separately from the value it holds, and each carrier is a one-to-one map between the values of its type and its valid byte strings, so equal valid carriers hold equal values [TR-PRIN-3].
4. <a id="TR-PRIN-4"></a>A ternary type never converts implicitly to or from another numeric type. An operator with a `T27` operand and an `I64` operand is diagnosed C2001. A literal takes its type from its context, as every integer literal does (SPEC-04P.6 6.5) [TR-PRIN-4].

**Table 1: value sets and trit capacities**

| Type | Values | `K` |
| --- | --- | --- |
| `T1` | -1, 0, +1 | 1 |
| `T27` | -M to M | 27 |
| `I8`, `U8` | as SPEC-01P.4 | 6 |
| `I16`, `U16` | as SPEC-01P.4 | 11 |
| `I32`, `U32` | as SPEC-01P.4 | 21 |
| `I64` | as SPEC-01P.4 | 41 |
| `U64` | as SPEC-01P.4 | 42 |
| `I128` | as SPEC-01P.4 | 81 |
| `I256` | as SPEC-01P.4 | 162 |
| `I512` | as SPEC-01P.4 | 324 |
| `I1024` | as SPEC-01P.4 | 647 |
| `U128`, `U256`, `U512` | as SPEC-01P.4 | 82, 163, 324 |

**Notes**

5. The capacities follow from `R(5)` = 121, `R(6)` = 364, `R(10)` = 29,524, `R(11)` = 88,573, `R(20)` = 1,743,392,200, `R(21)` = 5,230,176,601, `R(40)` = 6,078,832,729,528,464,400, `R(41)` = 18,236,498,188,585,393,201 and `R(42)` = 54,709,494,565,756,179,604. `K` bounds the position operands of the digit operations (8).

<a id="T1"></a>

## 5 `T1`

<a id="T1-values"></a>

### 5.1 Values

1. <a id="TR-T1-1"></a>`T1` holds -1, 0 or +1 [TR-T1-1].

<a id="T1-operators"></a>

### 5.2 Operators

**Constraints**

1. The shift operators and the bitwise operators are not defined on `T1`; an operand of type `T1` to one of them is diagnosed C2103 [TR-T1-2].

**Semantics**

2. <a id="TR-T1-2"></a>Arithmetic on `T1` follows the operator families of the integer machine against the range -1 to 1 [TR-T1-2]:

| Expression | Result |
| --- | --- |
| `a * b`, `-a` | Always in range. Never faults. |
| `a + b`, `a - b` | Checked: `1 + 1` faults `E_OVERFLOW`. |
| `a +% b`, `a -% b`, `a *% b` | `balres_3` of the exact result: `1 +% 1 == -1`. |
| `a +\| b`, `a -\| b`, `a *\| b` | The exact result clamped to -1 to 1: `1 +\| 1 == 1`. |
| `a / b`, `a % b` | Floor division and floor remainder (SPEC-01P.4), then range checked; a zero divisor faults `E_DIV_ZERO`. |
| `==`, `!=`, `<`, `<=`, `>`, `>=` | Integer comparison. |

3. <a id="TR-T1-4"></a>`sign(x)`, for `x` of any integer type or of `T27`, returns `T1`: -1, 0 or +1 [TR-T1-4].

<a id="T1-conversions"></a>

### 5.3 Conversions

1. <a id="TR-T1-5"></a>Conversions to and from `T1` [TR-T1-5]:

| Conversion | Result |
| --- | --- |
| `t as I8`, to any signed integer type or `T27` | The same value. Never faults. |
| `t as U8`, to any unsigned integer type | `E_NARROW` if `t == -1`. |
| `x as T1`, from any integer type or `T27` | `E_NARROW` unless `x` is -1, 0 or 1. |
| `x as% T1` | `balres_3(x)`: `2 as% T1 == -1`, `-2 as% T1 == 1`, `3 as% T1 == 0`. |
| `x as\| T1` | `x` clamped to -1 to 1. Never faults: `5 as\| T1 == 1`. |
| `x as? T1` | An `ArithError!T1` that holds `.narrow` where `x as T1` faults. |
| `t as% U8`, to any binary integer type | The wrap of SPEC-01P.4 into the target: `(-1 as T1) as% U8 == 255`. |

<a id="T1-storage"></a>

### 5.4 Storage

1. <a id="TR-T1-6"></a>The carrier of a `T1` scalar, and of each element of a `T1[n]` array, is one byte holding the value as an `I8` in two's complement: `0xFF` for -1, `0x00` for 0 and `0x01` for +1. The other 253 byte values are invalid carriers. A carrier that enters from outside the program is checked as 9 states [TR-T1-6].

<a id="T27"></a>

## 6 `T27`

<a id="T27-values"></a>

### 6.1 Values

1. <a id="TR-T27-1"></a>`T27` holds the integers from -M to M, which are exactly the integers with a balanced representation of 27 trits. The range is symmetric, so `-x` never faults [TR-T27-1].

<a id="T27-operators"></a>

### 6.2 Operators

**Constraints**

1. The shift operators and the bitwise operators are not defined on `T27`; an operand of type `T27` to one of them is diagnosed C2103. `shl3` and `rescale3` (8) take their place [TR-T27-2].

**Semantics**

2. <a id="TR-T27-2"></a>Arithmetic on `T27` [TR-T27-2]:

| Family | Rule |
| --- | --- |
| Checked `+`, `-`, `*` | The exact result; `E_OVERFLOW` if it is outside -M to M. The bound is M, not the range of the eight-byte carrier: `M + 1` faults although it fits `I64`. |
| Wrapping `+%`, `-%`, `*%` | `balres_(3^27)` of the exact result: `M +% 1 == -M`. This is a 27-trit balanced adder that discards the carry out of trit 26, not a reduction modulo `2^64`. |
| Saturating `+\|`, `-\|`, `*\|` | The exact result clamped to -M to M: `M +\| 1 == M`. |
| `/`, `%` | Floor division and floor remainder (SPEC-01P.4). No quotient or remainder is out of range; a zero divisor faults `E_DIV_ZERO`. |
| Comparisons | Integer comparison. |

**Faults**

3. <a id="TR-T27-6"></a>The operation identifier of a ternary operation names the type `t1` or `t27` where an integer operation names `i64`: `add.checked.t27`, `mul.checked.t27`, `div.checked.t1`, `as.checked.i64.t27`, `as.checked.t27.i32`. In the fault record, each operand carries its own type, written `T27 3812798742493` or `T1 -1`. The `limit` of an `E_OVERFLOW` or `E_NARROW` record whose target type is ternary is the bound of that type on the side of the exact result, typed by that type: `T27 3812798742493`, `T27 -3812798742493`, `T1 1` or `T1 -1`. Unary `-` on `T1` and `T27`, `*` on `T1`, `as I64` from `T27` and `as I8` from `T1` never fault [TR-T27-6].

**Examples**

4. This example shows the three families at both ends of the range, and floor division:

```cint t27_families.ci
T27 m = 3812798742493;
T27 one = 1;
T27 low = -m;
T27 seven = -7;
"{m +% one} {m +| one} {low -% one} {low -| one}\n";
"{seven / 2} {seven % 2}\n";
```

```text
-3812798742493 3812798742493 3812798742493 -3812798742493
-4 1
```

5. This example faults: `m + one` is 3812798742494, outside the range of `T27`.

```cint t27_overflow.ci
T27 m = 3812798742493;
T27 one = 1;
T27 x = m + one;
"{x}\n";
```

The fault record holds the operation `add.checked.t27`, the operands `T27 3812798742493` and `T27 1`, the exact result 3812798742494 and the limit `T27 3812798742493`.

<a id="T27-conversions"></a>

### 6.3 Conversions

1. <a id="TR-T27-3"></a>Conversions to and from `T27` [TR-T27-3]:

| Conversion | Result |
| --- | --- |
| `x as I64` | The same value. Never faults. |
| `x as I32`, `x as I16`, `x as I8`, `x as` any unsigned type | Checked: `E_NARROW` if the value is out of the target's range. |
| `y as T27`, from any integer type | `E_NARROW` if the magnitude of `y` exceeds M. |
| `y as% T27` | `balres_(3^27)(y)`: `3812798742494 as% T27 == -3812798742493`. |
| `y as\| T27` | `y` clamped to -M to M. Never faults: `I64.max as\| T27 == M`. |
| `y as? T27` | An `ArithError!T27` that holds `.narrow` where `y as T27` faults. |
| `x as% I32`, to any binary integer type | The wrap of SPEC-01P.4 into the target. |
| `x as\| I32`, to any binary integer type | The saturation of SPEC-01P.4 into the target. |

<a id="T27-storage"></a>

### 6.4 Storage

1. <a id="TR-T27-4"></a>The carrier of a `T27` scalar, and of each element of a `T27[n]` array, is an `I64`: eight bytes, two's complement, little-endian. A carrier outside -M to M is invalid. No operation of a program produces one, since every operation that gives a `T27` checks, wraps or saturates its result. A carrier that enters from outside the program is checked as 9 states [TR-T27-4].

<a id="literals-and-formatting"></a>

## 7 Literals and formatting

**Constraints**

1. <a id="TR-LIT-1"></a>A balanced ternary literal (SPEC-04P.6 6.4.5) takes its type from its context like any integer literal, and its value shall fit that type: `0tPPPPPP`, which is 364, as an `I8` is diagnosed E_NARROW at translation. In `T1` and `T27` context it gives a value of that type [TR-LIT-1].
2. `#` with the format `t` is diagnosed C1037, because the prefix is always printed [TR-FMT-2].

**Semantics**

3. <a id="TR-FMT-1"></a>In a string statement, `{x}` prints a `T1` or `T27` value in decimal, as for any integer [TR-FMT-1].
4. <a id="TR-FMT-2"></a>`{x:t}` prints the shortest balanced ternary literal of the value: `0t`, then the digits `N`, `0` and `P`, most significant first, with no leading `0` digit; zero prints as `0t0`. The output is a valid literal of the same value (SPEC-04P.6 LS-205) [TR-FMT-2].

**Examples**

5. This example shows literals in `T27` and `T1` context and the `t` format:

```cint t27_format.ci
T27 a = 0tP0N;
T1 b = 0tN;
T27 z = 0;
"{a} {a:t} {b:t} {z:t}\n";
```

```text
8 0tP0N 0tN 0t0
```

<a id="digit-operations"></a>

## 8 Digit operations

`trit`, `shl3`, `rescale3` and `rescale3_rem` take an operand `x` of type `T27` or of any integer type, wide types included, and a position `i` or `k`. They read, scale or round `x` by trits, as `>>` and `<<` do by bits.

<a id="digit-definitions"></a>

### 8.1 Definitions

1. <a id="TR-DIG-1"></a>For an integer `x` and `n >= 1` with the magnitude of `x` at most `R(n)`, exactly one sequence `t_0` to `t_(n-1)` of trits gives `x = sum(t_i * 3^i)`. This is the balanced representation of `x`; extending `n` adds only zero trits [TR-DIG-1].

<a id="digit-constraints"></a>

### 8.2 Constraints and typing

1. <a id="TR-DIG-0"></a>A literal in the `x` position takes the type the context expects of the result, where the context supplies one (the declared type of the variable it initializes, the type of the parameter, or the return type); otherwise it takes `I64`. The position is typed `I64`, as a shift count is. So `T27 e = shl3(1, 26);` types `1` as `T27`, while `trit(8, 0)` types `8` as `I64`, because the result type `T1` is not the type of `x` [TR-DIG-0].
2. `rescale3_rem` on an unsigned type is diagnosed C2103, because its result may be negative [TR-DIG-5].

<a id="digit-semantics"></a>

### 8.3 Semantics

1. <a id="TR-DIG-2"></a>`trit(x, i)` returns the `T1` trit `i` of the balanced representation of `x`. The position shall satisfy `0 <= i < K`; otherwise the operation faults `E_SHIFT` with the operand `i` and the limit `K - 1`. `trit(8, 0) == -1`, `trit(8, 1) == 0`, `trit(8, 2) == 1` [TR-DIG-2].
2. <a id="TR-DIG-3"></a>`shl3(x, k)` returns `x * 3^k` in the type of `x`, checked: `E_OVERFLOW` if the result is out of range. The position shall satisfy `0 <= k <= K`; otherwise `E_SHIFT`. `shl3(1 as T27, 27)` faults `E_OVERFLOW`, and `shl3(0 as T27, 27)` is 0 [TR-DIG-3].
3. <a id="TR-DIG-4"></a>`rescale3(x, k)` returns, in the type of `x`, the unique integer `q` such that `x - q * 3^k` lies in `-R(k)` to `R(k)`. The position shall satisfy `0 <= k <= K`; otherwise `E_SHIFT`. It deletes the `k` least significant trits of the balanced representation of `x`, which rounds `x / 3^k` to the nearest integer. Since `3^k` is odd, `x / 3^k` is never halfway between two integers, and no tie rule is needed [TR-DIG-4].
4. <a id="TR-DIG-5"></a>`rescale3_rem(x, k)` returns the deleted part, `x - rescale3(x, k) * 3^k`, whose magnitude is at most `R(k)`, in the type of `x`. It is defined for the signed integer types and `T27` [TR-DIG-5].
5. <a id="TR-DIG-6"></a>The position ranges above are the `E_SHIFT` conditions of these operations. The binary width of the type plays no part in them [TR-DIG-6].

**Faults**

6. <a id="TR-DIG-0a"></a>The operation identifiers are `trit.checked.<type>`, `shl3.checked.<type>`, `rescale3.checked.<type>` and `rescale3_rem.checked.<type>`, such as `rescale3.checked.i64` [TR-DIG-0a].

**Notes**

7. `rescale3` never overflows: its result is never larger in magnitude than `x`. `rescale3_rem` never overflows on a signed type or on `T27`.
8. `rescale3(x, K)` is 0 for every `x` of a type with capacity `K`.
9. `rescale3(-x, k) == -rescale3(x, k)` whenever `-x` is in the type.
10. Rescaling composes without double rounding: `rescale3(rescale3(x, a), b) == rescale3(x, a + b)` whenever both sides are defined. Rounding division by powers of two does not: with ties to even, 5 / 2 rounds to 2 and 2 / 4 to 0, while 5 / 8 rounds to 1.
11. `rescale3` is not floor division and not truncating division:

| `x` | `k` | Trits of `x` | `rescale3(x, k)` | `rescale3_rem(x, k)` | `div_trunc(x, 3^k)` | `x / 3^k` (floor) |
| --- | --- | --- | --- | --- | --- | --- |
| 5 | 1 | `PNN` | 2 | -1 | 1 | 1 |
| -5 | 1 | `NPP` | -2 | 1 | -1 | -2 |
| 4 | 1 | `PP` | 1 | 1 | 1 | 1 |
| -4 | 1 | `NN` | -1 | -1 | -1 | -2 |
| 13 | 2 | `PPP` | 1 | 4 | 1 | 1 |
| 14 | 2 | `PNNN` | 2 | -4 | 1 | 1 |
| -14 | 2 | `NPPP` | -2 | 4 | -1 | -2 |
| 8 | 0 | `P0N` | 8 | 0 | 8 | 8 |
| M (`T27`) | 26 | 27 `P` | 1 | 1,270,932,914,164 | 1 | 1 |
| M (`T27`) | 27 | 27 `P` | 0 | M | 0 | 0 |
| `I64.max` | 40 | 41 trits | 1 | -2,934,293,422,202,152,994 | 0 | 0 |
| `I64.min` | 40 | 41 trits | -1 | 2,934,293,422,202,152,993 | 0 | -1 |
| 127 (`I8`) | 5 | `PNNN0P` | 1 | -116 | 0 | 0 |
| 122 (`I8`) | 5 | `PNNNNN` | 1 | -121 | 0 | 0 |

**Examples**

12. This example shows the digit operations on `I64` and `T27`:

```cint t27_digits.ci
I64 a = rescale3(5, 1);
I64 b = rescale3(-5, 1);
I64 c = 5 / 3;
T27 m = 3812798742493;
T27 d = rescale3(m, 27);
T27 e = shl3(1, 26);
T1 h = trit(m, 26);
I64 r = rescale3_rem(14, 2);
"{a} {b} {c} {d} {e} {h} {r}\n";
```

```text
2 -2 1 0 2541865828329 1 -4
```

<a id="host-boundary"></a>

## 9 Host boundary and serialization

1. <a id="TR-VAL-1"></a>A `T1` or `T27` value that a program produces is valid by construction. Validation applies only where a carrier enters from outside the program: a host entry argument, a host borrow or buffer registration, and a checkpoint restore [TR-VAL-1].
2. <a id="TR-VAL-2"></a>An invalid carrier on entry is refused, not faulted [TR-VAL-2]:

| Entry | Outcome on an invalid carrier | Effect on the context |
| --- | --- | --- |
| Host entry argument, borrow or buffer registration (SPEC-03P.3) | Refused with code `E_NARROW`: `CINT_REFUSED` in C, `BorrowRefused` in Python; the operation is `decode.checked.t1` or `decode.checked.t27` | None: no fuel, no dispatch number, no fault record |
| Checkpoint restore | The restore is refused with code `E_NARROW` | The context keeps its prior state |

3. A `T1` value serializes with tag `41` and the one byte of 5.4; a `T27` value with tag `42` and the eight bytes of 6.4 (SPEC-01P.4, the scalar tags) [TR-T27-6].

<a id="fuel"></a>

## 10 Fuel

1. <a id="TR-FUEL-1"></a>The `T1` and `T27` operators, `sign` and the digit operations are evaluations of expressions, not calls, and charge no fuel under `fuel-v1` (SPEC-01P.4). The loops and calls around them are charged as SPEC-01P.4 states [TR-FUEL-1].

<a id="implementation"></a>

## 11 What cint 0.3.0 implements

1. <a id="TR-IMPL-1"></a>cint 0.3.0 implements this document on the executors `cpu-c17` and `cpu-sir-interp`, and its reference implements all of it [TR-IMPL-1]:

- `T1` and `T27` wherever an integer scalar may appear: local variables, parameters, results, error-union payloads, struct fields, and the elements of arrays `T1[n]` and `T27[n]` and of views of them, with the carriers of 5.4 and 6.4;
- the operators, conversions, `sign`, literals and formats of 5 to 7;
- the digit operations of 8 on `T27` and on every integer type, wide types included;
- the host boundary and serialization of 9.

2. cint 0.3.0 refuses with C9102 (SPEC-04P.6 4, paragraph 4): a use of `T1` or `T27` in a kernel, or in a program built for `cpu-qbe` or `gpu-cuda`. A refusal names the form it refuses.

<a id="conformance"></a>

## 12 Conformance

1. The cases of this document are in `conformance/ternary/`, each a program and its frozen expectation file. They use expectation format 7 (SPEC-09P.8), which writes a ternary value as its type and its decimal value, as in `T27 3812798742493`.
2. `conformance/required/t27-scalar.txt` lists the 28 cases that every release leg shall pass, on the self-hosted compiler and on the seed, which refuses them as outside its subset.
3. The case names cite the fixtures they reproduce: `T1-01` to `T1-06` for `T1`, `TR27-01` to `TR27-11` for `T27`, `LIT-01` to `LIT-04` and `FMT-01` for literals and formats, `RS-01` to `RS-26` for the digit operations, `SER-03` for serialization and `FUEL-01` for fuel.

<a id="annex-a"></a>

## Annex A (informative) Clause index

| Identifier | Clause |
| --- | --- |
| TR-PRIN-1 to TR-PRIN-4 | 4 |
| TR-T1-1 | 5.1 |
| TR-T1-2, TR-T1-4 | 5.2 |
| TR-T1-5 | 5.3 |
| TR-T1-6 | 5.4 |
| TR-T27-1 | 6.1 |
| TR-T27-2, TR-T27-6 | 6.2 |
| TR-T27-3 | 6.3 |
| TR-T27-4 | 6.4 |
| TR-LIT-1, TR-FMT-1, TR-FMT-2 | 7 |
| TR-DIG-1 | 8.1 |
| TR-DIG-0 | 8.2 |
| TR-DIG-2 to TR-DIG-6, TR-DIG-0a | 8.3 |
| TR-VAL-1, TR-VAL-2 | 9 |
| TR-FUEL-1 | 10 |
| TR-IMPL-1 | 11 |

The identifiers TR-T1-3, TR-T27-5, TR-LIT-2, TR-PRIN-5 and those of packed arrays, conversions between arrays, the dot product and inference kernels are not in this edition.
