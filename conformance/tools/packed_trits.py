"""Run SPEC-05 private packed-array cases with a bootstrapped C17 compiler.

The rows and tails cases compare both packed dots with unpacked arithmetic.
The shape cases pass mismatched rows through two dynamic parameters.
The CLI probes check refusal and fault paths without changing frozen records.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[2]
PROBES = (
    ("C2012", "PT4[5] w; I8[4] x; I32 y = tdot(I32, w, x);"),
    ("C9102", "PT5[8] w; I8[4] x; I32 y = tdot(I32, w[4..8], x);"),
    ("C9102", "PT4[4] w; I8[4] x; I8 y = tdot(I8, w, x);"),
    ("C9102", "PT4[4] w; I16[4] x; I32 y = tdot(I32, w, x);"),
    ("C9102", "PT5[4] w; PT5[4] b; copy(w, b);"),
    ("C9102", "PT4[4] w; fill(w, 1);"),
    ("C9102", "PT4[4] w; PT4[4] b; w = b;"),
    ("C9102", "PT5[2, 4] w;"),
    ("E_BOUNDS", "PT5[7] w; w[7] = 1;"),
    ("E_BOUNDS", "PT4[3] w; T1 value = w[-1];"),
    ("E_UNSUPPORTED", "PT4[5] w; I8[4] x; I64 p = 1; I32 y = tdot(I32, w[p..5], x);"),
    ("E_SHAPE", "PT5[5] w; I8[4] x; I64 p = 0; I32 y = tdot(I32, w[p..5], x);"),
)


def run(exe, source, *, expected=None, code=None):
    result = subprocess.run([exe, "run", source.name], cwd=source.parent, capture_output=True,
                            text=True, encoding="utf-8", timeout=60)
    if code is None:
        if result.returncode == 0 and result.stdout == expected:
            return
    elif result.returncode != 0 and f"[{code}]" in result.stderr:
        return
    raise SystemExit(f"{source.name} expected {code or expected!r}, got {result}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cint", type=Path)
    exe = parser.parse_args().cint.resolve(strict=True)
    cases = ROOT / "conformance/ternary/packed"
    # The harness loads an exported entry. Only the CLI needs a main.
    with tempfile.TemporaryDirectory() as tmp:
        for name in ("rows.ci", "tails.ci", "shape4.ci", "shape5.ci"):
            path = Path(tmp) / name
            path.write_bytes((cases / name).read_bytes() + b"\nvoid main() { run(); }\n")
            if name.startswith("shape"):
                run(exe, path, code="E_SHAPE")
            else:
                run(exe, path, expected="0\n")
    example = ROOT / "examples/packed_edges.ci"
    run(exe, example, expected=example.with_suffix(".stdout").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "probe.ci"
        for code, body in PROBES:
            source.write_bytes(("void main() { " + body + " }\n").encode("utf-8"))
            run(exe, source, code=code)
    print(f"PASS packed trits, three value cases and {len(PROBES) + 2} refusal or fault cases")


if __name__ == "__main__":
    main()
