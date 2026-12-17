"""GT-5 launch receipts must cover active arithmetic, fault paths and work assignment."""
import runpy
import unittest
from pathlib import Path

CHECK = runpy.run_path(str(Path(__file__).resolve().parents[1] / "compiler/tests/ptx_suite.py"))["check_projections"]


def example(order="permuted"):
    programs = {}
    gpu = {"programs": programs, "block": 256, "order": order}

    def add(case, m, n, k, group, bits=32, fuel=False):
        entry = "cint_mma_tile"
        axes = [m, n]
        if fuel:
            entry = "cint_k_dense"
            axes = [m * n]
        elif k in (64, 256) and m == 128 and order == "ascending":
            entry = {1: "cint_mma_fast_i8", 4: "cint_mma_fast_pt4", 5: "cint_mma_fast_pt5",
                     10: "cint_mma_fast_pt5x2"}[group]
        schedule = {"extents": axes, "order": order}
        if order == "permuted":
            schedule["rotate"] = [v // 2 for v in axes]
        sites = [{"lowering": "dp4a" if fuel else "mma", "group": group, "result_bits": bits}]
        programs.setdefault("gpu_ternary/" + case, {"launches": []})["launches"].append(
            dict(entry=entry, rows=m, cols=n, inner=k, items=m*n, schedule=schedule,
                 dot_sites=sites, reason="fuel" if fuel else "projection"))

    for group in (1, 4, 5):
        for bits in (32, 64):
            add("gt_mma", 17, 11, 37, group, bits)
        add("projections", 3, 11, 37, group, 64 if group == 5 else 32)
    add("gt_mma", 17, 11, 0, 1)
    for group in (1, 4):
        add("gt_mma", 128, 128, 64, group)
    for bits in (32, 64):
        add("gt2_mma", 17, 11, 37, 10, bits)
    for group in (5, 10):
        add("gt2_mma", 128, 128, 256, group)
    add("gt_mma_limits", 1, 9, 131072, 1)
    add("gt_mma_limits", 1, 1, 131073, 1)
    add("gt_mma_limits", 1, 1, 131073, 1, 64)
    add("gt_mma_fuel", 17, 11, 65, 1, fuel=True)
    return gpu


class ProjectionEvidence(unittest.TestCase):
    def test_missing_execution(self):
        for case in ("gt_mma", "gt2_mma", "gt_mma_limits", "gt_mma_fuel", "projections"):
            with self.subTest(case=case):
                gpu = example()
                CHECK(gpu, 80, False)
                gpu["programs"]["gpu_ternary/" + case]["launches"].pop(0)
                with self.assertRaises(ValueError):
                    CHECK(gpu, 80, False)

    def test_bypassed_fast_path(self):
        gpu = example("ascending")
        CHECK(gpu, 80, False)
        gpu["programs"]["gpu_ternary/gt_mma"]["launches"][-1]["entry"] = "cint_mma_tile"
        with self.assertRaises(ValueError):
            CHECK(gpu, 80, False)
        gpu = example("ascending")
        gpu["programs"]["gpu_ternary/gt2_mma"]["launches"][-1]["entry"] = "cint_mma_tile"
        with self.assertRaises(ValueError):
            CHECK(gpu, 80, False)

    def test_flat_rotation_on_two_axes(self):
        gpu = example()
        row = gpu["programs"]["gpu_ternary/gt_mma"]["launches"][0]
        row["schedule"].update(extents=[187], rotate=[93])
        with self.assertRaises(ValueError):
            CHECK(gpu, 80, False)
