# Packed trit rows

`rows.ci` compares PT4 and PT5 to unpacked arithmetic after writes.
`tails.ci` checks lengths 0 through 63 with nonzero data just past the
slice. Both shape cases pass mismatched dynamic views to `tdot`.
The arena cases check a single PT4 request and two successive PT5 requests.
Each exceeds the default frame by one trit. We freeze the six entries with the independent Python evaluator.
T1 places them outside the seed subset. T2 compares the C backend, T3
also exercises the CUDA host path, and T4 adds the SIR interpreter.

Private rank-one locals start at zero. Use `in` or `inout` for views.
Indices address trits and yield T1. A unit-stride slice starts on a byte
boundary (four or five trits). Its last byte can include other live trits.
`tdot(I32, w, x)` checks the packed and I8 lengths before reading values.
It accumulates exactly and narrows once. A cancellation can therefore
succeed even after a partial sum exceeds the I32 range.

From the repository root with a bootstrapped compiler, run

```sh
python3 conformance/tools/gen_expect.py --check conformance/ternary/packed/*.ci
python3 conformance/tools/packed_trits.py /path/to/cint
cc -O2 -std=c17 -pthread -Irt rt/cint_rt.c conformance/ternary/packed/bytes.c -o /tmp/packed-bytes
/tmp/packed-bytes
```

The CLI probe adds a temporary main and checks rejection paths. The C test
also feeds all 256 byte values directly to storage, including PT4 code
`0b10` (zero), checks exact-size buffers and verifies cancellation and
overflow records. For a standalone example, run
`cint run examples/packed_edges.ci`.
