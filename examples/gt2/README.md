# GT2 seam: integer group sums for Datum-GT

`seam.ci` holds the four kernels that Datum-GT's backends call for its ternary weight formats (Datum-GT spec R1, 10.1 rule 1). Each returns exact `I32` group sums. Datum applies the binary32 fold of its LAW L-4 and L-5 to them: `acc = fma((float)y[g], d_w * d_x, acc)`. No float enters the cint side.

For one group of 32 weights `w` (trits, or `3 * hi + lo`), its scale `ls` and 32 activations `x` (Datum's `df_act32` values):

```text
y = ls * sum(w[q] * x[q]),  q = 0 .. 31
```

`|y| <= 128 * 32 * 128 = 524,288` for one plane and `2,097,152` for two, with `ls` and `x` anywhere in `I8`. No sum can overflow `I32`, and the kernels check every step anyway.

## Entries

`kb = K / 256` is the number of super-blocks in a row of `K` weights. Group `s` of block `b` covers weights `256 * b + 32 * s` to `256 * b + 32 * s + 31`.

| Entry | Arguments | Result |
| --- | --- | --- |
| `gt1_xs_groups` | `in PT5[nb, 256] w`, `in I8[m, kb, 8] ls`, `in I8[t, kb, 256] x` | `out I32[t, m, kb, 8] y`: token `i`, row `r`, block `b`, group `s` |
| `gt2_xs_groups` | `in PT5[nb, 256] lo`, `in PT5[nb, 256] hi`, `in I8[m, kb, 8] ls`, `in I8[t, kb, 256] x` | as above, weight `3 * hi + lo` |
| `moe_gt1_groups` | `in PT5[nb, 256] w`, `in I8[e, m, kb, 8] ls`, `in I32[t, n] ids`, `in I8[t, kb, 256] x` | `out I32[t, n, m, g] y`, `g = 8 * kb`: token `i`, slot `h`, row `r` of expert `ids[i, h]`, group `j` |
| `moe_gt2_groups` | `in PT5[nb, 256] lo`, `in PT5[nb, 256] hi`, `in I8[e, m, kb, 8] ls`, `in I32[t, n] ids`, `in I8[t, kb, 256] x` | as above, weight `3 * hi + lo` |

Block `b` of row `r` is `w[r * kb + b, ..]`, and of row `r` of expert `ex` it is `w[(ex * m + r) * kb + b, ..]`. That is the order of the GGUF expert banks (`ffn_{gate,up,down}_exps`: `K` fastest, then `M`, then `E`). `w` holds at least that many blocks; fewer fault `E_BOUNDS`. Shapes that disagree in `t`, `m`, `kb` or `e` are C2012 when static and `E_SHAPE` at entry when not. An expert id outside `[0, e)` faults `E_BOUNDS` at the read of its scales, in the least work-item that holds it (SPEC-02 F-3).

## Byte layouts and registration

A raw block cannot be passed as packed rows: its `d` and `ls` bytes need not be `PT5` bytes, and every byte of a registered row is validated (SPEC-05 TR-VAL-2). Datum splits its blocks at load into contiguous planes, once:

| Datum block | `d` | `ls` | `w` or `lo` | `hi` |
| --- | --- | --- | --- | --- |
| `df_block_gt1_xs` (64 B) | bytes 0 to 1 | bytes 4 to 11 | bytes 12 to 63 | none |
| `df_block_gt2_xs` (116 B) | bytes 0 to 1 | bytes 4 to 11 | bytes 12 to 63 | bytes 64 to 115 |

Block `j` of the file becomes row `j` of each plane: `ls` is `I8[nb, 8]`, read as `I8[m, kb, 8]` (or `I8[e, m, kb, 8]` for a bank), and `w`, `lo` and `hi` are `PT5[nb, 256]`, 52 bytes per row. `d` stays on the Datum side, which folds it with the `I32` results. The padding trits of each row's last byte are zero by Datum's L-8, which is also TR-PT5-3 for a row of 256 trits.

A C host registers each plane with `cint_buffer_register` (`rt/cint_rt_host.h`, `rt/cint_packed.c`):

```c
cint_buffer_desc d = {0};
d.size = sizeof d;
d.type.code = CINT_TAG_PT5;      /* rt/cint_ternary.h */
d.type.trits = 256;              /* the row length k */
d.mem.kind = CINT_MEM_HOST;
d.mem.u.host.ptr = lo;           /* nb rows of 52 bytes */
d.extent = nb * 260;             /* slots: 52 bytes of 5 trits per row */
```

The registration reads every byte and refuses an invalid one with `CINT_REFUSAL_NARROW`. A view of it has the same type, rank 2, extents `{nb, 256}` and strides `{260, 1}` in slots (SPEC-05 TR-PK-5, TR-VIEW-1), and each entry that binds it reads the plane again (TR-VAL-3), so a host may replace weights between entries but never mid-entry. `x` is the dense `I8[t, K]` activation rows; `y` is dense, so `I32[t, m, kb, 8]` is `I32[t, m, K / 32]`. `compiler/tests/gt2_seam_host.c` does all of this for both block formats and both MoE entries and holds each result to a loop over the raw blocks.

## Status

- Each group sum is the built-in `gtdot32(w, x, j)` (SPEC-05 TR-GT2-2, GT2-3): the unscaled `I32` sum of group `j` of a row, read from any trit slot, so a group may start inside a byte. The kernels multiply it by the group's scale. Each MoE entry is one kernel on CUDA and Metal (GT2-4). Names, shapes and results stay as above.
- `cint test examples/gt2/seam.ci` runs ten tests on `cpu-c17` and `cint_ref`: closed forms at the limits, a group that crosses mid-byte trit edges, `gt1` against a plain loop over the trits, `gt2 = 3 * hi + lo` against two `gt1` calls, the MoE gather against the dense entry, and `E_BOUNDS` for ids `-1` and `e`.
- The four kernels are `export`: each has a `cx_4_seam_...` wrapper and a reflection row whose type signature carries the `PT5` element tag `43` (SPEC-03 A-20, edition 24). Packed rows are host-registered as above (SPEC-05 5.7, TR-HOST-1, revision 14; `rt/OPEN.md` RT-OQ-93); the element codes and the row length in `cint_type` follow a recommendation that is not yet ruled. The Python bridge reports these exports as not callable until its `borrow(elem="PT5", trits=k)` exists.

## Spectral filter (`spectral.ci`, GT2-5)

`spectral.ci` filters frames of 64 channels in the Walsh domain with the exact transforms of SPEC-05 9.5c: `fwht64` into the spectrum, zero every coefficient whose row of `H_64` changes sign `keep` times or more, then `fwht64_scale(y, spec, 6)` back, which divides by 64 and rounds once. With `keep = 16` a ramp becomes the mean of each run of 4 channels and a ripple of period 2 on a square wave is removed exactly. `cint test examples/gt2/spectral.ci` runs six tests, among them the identity at `keep = 64` and Parseval's sum (the spectrum's energy is 64 times the signal's, exactly); `cint_ref` gives the same outcomes.
