#!/usr/bin/env python3
"""Unit tests for Wave 46A Static Transient Physical Memory-Aliasing Pool
(port/linux/vulkan/pt/pt_transient_pool.{h,c}).

Compiles port/linux/vulkan/pt/pt_transient_pool.c standalone in pure-C11
planner-only mode with AddressSanitizer + UndefinedBehaviorSanitizer
(-fsanitize=address,undefined -Wall -Wextra -Werror) and verifies:
  1. Empty, single, zero-size, invalid-interval, NULL, and overflow edge cases
  2. Non-overlapping lifetime intervals alias to the exact same physical bytes
  3. Overlapping intervals (including touching endpoints) have zero byte overlap
  4. Nested/overlapping conflicting byte ranges (A=[0,0], B=[2,2], C=[0,2])
  5. Strict alignment (0/1, 4 KB, 64 KB, 128 KB, 256 KB, 2 MB, non-power-of-2)
  6. Exact Halo PT 1080p (and 4K) 11-image transient phase layout proving
     >= 40 MB saved at 1080p (>= 160 MB at 4K) with zero overlap invariants
  7. Randomized stress fuzzing (including count > 64 heap path) & determinism
  8. Strict C89 (-std=gnu89) header compatibility for gnu89 consumers

Runnable both with pytest (`python3 -m pytest -q tools/test_pt_transient_pool.py`)
and standalone (`python3 tools/test_pt_transient_pool.py`).
"""

from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PT_DIR = ROOT / "port/linux/vulkan/pt"
POOL_C = PT_DIR / "pt_transient_pool.c"

HARNESS_C = r"""
#include "pt_transient_pool.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t align_up_u64(uint64_t v, uint64_t a)
{
	return (v + a - 1u) & ~(a - 1u);
}

static void test_empty_single_degenerate(void)
{
	struct pt_alias_plan plan;
	uint64_t off[4];
	struct pt_alias_req r;

	/* Empty */
	memset(&plan, 0xA5, sizeof(plan));
	assert(pt_alias_plan_compute(NULL, 0u, NULL, &plan) == 1);
	assert(plan.count == 0u && plan.total_unaliased_bytes == 0u &&
		plan.total_aliased_bytes == 0u && plan.saved_bytes == 0u);
	assert(pt_alias_plan_verify(NULL, 0u, NULL, &plan) == 1);

	/* NULL pointers with nonzero count rejected */
	assert(pt_alias_plan_compute(NULL, 1u, off, &plan) == 0);
	memset(&r, 0, sizeof(r));
	r.id = 0u;
	r.size = 4096u;
	r.alignment = 4096u;
	r.first_phase = 0u;
	r.last_phase = 0u;
	assert(pt_alias_plan_compute(&r, 1u, NULL, &plan) == 0);

	/* Invalid interval first_phase > last_phase rejected */
	r.first_phase = 3u;
	r.last_phase = 2u;
	assert(pt_alias_plan_compute(&r, 1u, off, &plan) == 0);

	/* Single image */
	r.first_phase = 1u;
	r.last_phase = 2u;
	r.size = 1048576u;
	r.alignment = 65536u;
	assert(pt_alias_plan_compute(&r, 1u, off, &plan) == 1);
	assert(off[0] == 0u);
	assert(plan.total_unaliased_bytes == 1048576u);
	assert(plan.total_aliased_bytes == 1048576u);
	assert(plan.saved_bytes == 0u);
	assert(pt_alias_plan_verify(&r, 1u, off, &plan) == 1);

	/* Zero-size requests + alignment == 0 */
	{
		struct pt_alias_req z[3] = {
			{ 0u, 0u, 0u, 0u, 4u },
			{ 1u, 65536u, 0u, 1u, 1u },
			{ 2u, 0u, 65536u, 1u, 3u },
		};
		assert(pt_alias_plan_compute(z, 3u, off, &plan) == 1);
		assert(off[0] == 0u && off[1] == 0u && off[2] == 0u);
		assert(plan.total_unaliased_bytes == 65536u);
		assert(plan.total_aliased_bytes == 65536u);
		assert(plan.saved_bytes == 0u);
		assert(pt_alias_plan_verify(z, 3u, off, &plan) == 1);
	}

	/* uint64 sum overflow rejected cleanly */
	{
		struct pt_alias_req ov[2] = {
			{ 0u, UINT64_MAX - 1024u, 4096u, 0u, 0u },
			{ 1u, 4096u, 4096u, 1u, 1u },
		};
		assert(pt_alias_plan_compute(ov, 2u, off, &plan) == 0);
	}
}

static void test_non_overlapping_aliasing(void)
{
	struct pt_alias_req reqs[5] = {
		{ 0u, 16u << 20, 65536u, 0u, 0u },
		{ 1u, 12u << 20, 65536u, 1u, 1u },
		{ 2u, 16u << 20, 65536u, 2u, 2u },
		{ 3u,  8u << 20, 65536u, 3u, 3u },
		{ 4u,  4u << 20, 65536u, 4u, 4u },
	};
	uint64_t off[5];
	struct pt_alias_plan plan;

	assert(pt_alias_plan_compute(reqs, 5u, off, &plan) == 1);
	assert(pt_alias_plan_verify(reqs, 5u, off, &plan) == 1);
	for (uint32_t i = 0u; i < 5u; ++i)
		assert(off[i] == 0u);
	assert(plan.total_unaliased_bytes == (56ull << 20));
	assert(plan.total_aliased_bytes == (16ull << 20));
	assert(plan.saved_bytes == (40ull << 20));
}

static void test_overlapping_separation(void)
{
	/* Touching endpoints [0,1] and [1,2] MUST NOT alias! */
	struct pt_alias_req reqs[3] = {
		{ 0u, 8u << 20, 65536u, 0u, 1u },
		{ 1u, 8u << 20, 65536u, 1u, 2u },
		{ 2u, 8u << 20, 65536u, 2u, 3u },
	};
	uint64_t off[3];
	struct pt_alias_plan plan;

	assert(pt_alias_plan_compute(reqs, 3u, off, &plan) == 1);
	assert(pt_alias_plan_verify(reqs, 3u, off, &plan) == 1);
	/* [0,1] and [2,3] are disjoint -> they share offset 0; [1,2] conflicts with both -> 8 MB. */
	assert(plan.total_unaliased_bytes == (24ull << 20));
	assert(plan.total_aliased_bytes == (16ull << 20));
	assert(plan.saved_bytes == (8ull << 20));
	assert(off[1] != off[0] && off[1] != off[2]);

	/* Verify checker catches any injected overlap */
	{
		uint64_t bad[3] = { 0u, 0u, 0u };
		assert(pt_alias_plan_verify(reqs, 3u, bad, NULL) == 0);
	}
	/* Verify checker catches misalignment */
	{
		uint64_t bad_align[3] = { 0u, (8ull << 20) + 128u, 0u };
		assert(pt_alias_plan_verify(reqs, 3u, bad_align, NULL) == 0);
	}
}

static void test_nested_conflicting_ranges(void)
{
	/* Place A [0,0] at 0..8MB, B [2,2] at 0..4MB + D [2,2] at 4MB..12MB;
	   C [0,2] conflicts with A, B, and D simultaneously (nested/overlapping byte ranges). */
	struct pt_alias_req reqs[4] = {
		{ 0u, 8u << 20, 65536u, 0u, 0u },
		{ 1u, 4u << 20, 65536u, 2u, 2u },
		{ 2u, 8u << 20, 65536u, 2u, 2u },
		{ 3u, 6u << 20, 65536u, 0u, 2u },
	};
	uint64_t off[4];
	struct pt_alias_plan plan;

	assert(pt_alias_plan_compute(reqs, 4u, off, &plan) == 1);
	assert(pt_alias_plan_verify(reqs, 4u, off, &plan) == 1);
	/* Peak live is phase 2 (B + D + C = 18 MB). */
	assert(plan.total_aliased_bytes == (18ull << 20));
}

static void test_strict_alignment(void)
{
	struct pt_alias_req reqs[6] = {
		{ 0u, 1000u,          1u,       0u, 0u },
		{ 1u, 3000u,       4096u,       0u, 0u },
		{ 2u, 70000u,     65536u,       0u, 0u },
		{ 3u, 130000u,   131072u,       0u, 0u },
		{ 4u, 260000u,   262144u,       0u, 0u },
		{ 5u, 5000u,        768u,       0u, 0u }, /* non-power-of-two alignment */
	};
	uint64_t off[6];
	struct pt_alias_plan plan;

	assert(pt_alias_plan_compute(reqs, 6u, off, &plan) == 1);
	assert(pt_alias_plan_verify(reqs, 6u, off, &plan) == 1);
	for (uint32_t i = 0u; i < 6u; ++i)
		assert((off[i] % reqs[i].alignment) == 0u);
}

static void test_halo_pt_1080p_and_4k_layout(void)
{
	const uint64_t gpu_align = 65536u; /* 64 KiB typical AMD/NVIDIA optimal image alignment */
	const uint64_t mb = 1024ull * 1024ull;

	/* 1080p (1920x1080 = 2,073,600 px; half-res 960x540 = 518,400 px)
	   All 11 PT transient images with race-free production lifetimes:
	     - di_res_temp:      RG32UI (8 B/px, full)  [PT_PHASE_DI_REUSE .. PT_PHASE_DI_SHADE_TO_RESOLVE]
	     - wf_prim_rad:      RG32UI (8 B/px, full)  [PT_PHASE_DI_SHADE_TO_RESOLVE .. PT_PHASE_BOUNCE_TO_TEMPORAL]
	     - wf_half_mat:      RG32UI (8 B/px, half)  [PT_PHASE_DI_SHADE_TO_RESOLVE .. PT_PHASE_BOUNCE_TO_TEMPORAL]
	     - wf_indirect_half: RG32UI (8 B/px, half)  [PT_PHASE_BOUNCE_TO_TEMPORAL .. PT_PHASE_BOUNCE_TO_TEMPORAL]
	     - atrous_diff[0/1]: R11G11B10F (4 B/px)    [PT_PHASE_DENOISE_ATROUS .. PT_PHASE_DENOISE_ATROUS]
	     - atrous_spec[0/1]: R11G11B10F (4 B/px)    [PT_PHASE_DENOISE_ATROUS .. PT_PHASE_DENOISE_ATROUS]
	     - atrous_var[0]:    RG8 (2 B/px, full)     [PT_PHASE_BOUNCE_TO_TEMPORAL .. PT_PHASE_DENOISE_ATROUS]
	     - atrous_var[1]:    RG8 (2 B/px, full)     [PT_PHASE_DENOISE_ATROUS .. PT_PHASE_DENOISE_ATROUS]
	     - rr_pre_transp:    RGBA8 (4 B/px, full)   [PT_PHASE_POST_RESOLVE_RR .. PT_PHASE_POST_RESOLVE_RR] */
	{
		const uint64_t full_px = 1920ull * 1080ull;
		const uint64_t half_px = 960ull * 540ull;
		struct pt_alias_req reqs[11] = {
			{ PT_TRANSIENT_DI_RES_TEMP,      align_up_u64(full_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_DI_REUSE, PT_PHASE_DI_SHADE_TO_RESOLVE },
			{ PT_TRANSIENT_WF_PRIM_RAD,      align_up_u64(full_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_DI_SHADE_TO_RESOLVE, PT_PHASE_BOUNCE_TO_TEMPORAL },
			{ PT_TRANSIENT_WF_HALF_MAT,      align_up_u64(half_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_DI_SHADE_TO_RESOLVE, PT_PHASE_BOUNCE_TO_TEMPORAL },
			{ PT_TRANSIENT_WF_INDIRECT_HALF, align_up_u64(half_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_BOUNCE_TO_TEMPORAL },
			{ PT_TRANSIENT_ATROUS_DIFF_0,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_DIFF_1,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_SPEC_0,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_SPEC_1,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_VAR_0,     align_up_u64(full_px * 2u, gpu_align), gpu_align,
			  PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_VAR_1,     align_up_u64(full_px * 2u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_RR_PRE_TRANSP,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_POST_RESOLVE_RR, PT_PHASE_POST_RESOLVE_RR },
		};
		uint64_t off[11];
		struct pt_alias_plan plan;

		assert(pt_alias_plan_compute(reqs, 11u, off, &plan) == 1);
		assert(pt_alias_plan_verify(reqs, 11u, off, &plan) == 1);
		printf("1080p 11-image production schedule: %.2f MiB aliased (was %.2f MiB, saved %.2f MiB)\n",
			(double)plan.total_aliased_bytes / (double)mb,
			(double)plan.total_unaliased_bytes / (double)mb,
			(double)plan.saved_bytes / (double)mb);
		/* Must save >= 40 MiB at 1080p! */
		assert(plan.saved_bytes >= 40ull * mb);
	}

	/* Canonical strict single-phase 1080p layout too */
	{
		const uint64_t full_px = 1920ull * 1080ull;
		const uint64_t half_px = 960ull * 540ull;
		struct pt_alias_req reqs[11] = {
			{ PT_TRANSIENT_DI_RES_TEMP,      align_up_u64(full_px * 8u, gpu_align), gpu_align, 0u, 0u },
			{ PT_TRANSIENT_WF_PRIM_RAD,      align_up_u64(full_px * 8u, gpu_align), gpu_align, 1u, 1u },
			{ PT_TRANSIENT_WF_HALF_MAT,      align_up_u64(half_px * 8u, gpu_align), gpu_align, 1u, 1u },
			{ PT_TRANSIENT_WF_INDIRECT_HALF, align_up_u64(half_px * 8u, gpu_align), gpu_align, 2u, 2u },
			{ PT_TRANSIENT_ATROUS_DIFF_0,    align_up_u64(full_px * 4u, gpu_align), gpu_align, 3u, 3u },
			{ PT_TRANSIENT_ATROUS_DIFF_1,    align_up_u64(full_px * 4u, gpu_align), gpu_align, 3u, 3u },
			{ PT_TRANSIENT_ATROUS_SPEC_0,    align_up_u64(full_px * 4u, gpu_align), gpu_align, 3u, 3u },
			{ PT_TRANSIENT_ATROUS_SPEC_1,    align_up_u64(full_px * 4u, gpu_align), gpu_align, 3u, 3u },
			{ PT_TRANSIENT_ATROUS_VAR_0,     align_up_u64(full_px * 2u, gpu_align), gpu_align, 3u, 3u },
			{ PT_TRANSIENT_ATROUS_VAR_1,     align_up_u64(full_px * 2u, gpu_align), gpu_align, 3u, 3u },
			{ PT_TRANSIENT_RR_PRE_TRANSP,    align_up_u64(full_px * 4u, gpu_align), gpu_align, 4u, 4u },
		};
		uint64_t off[11];
		struct pt_alias_plan plan;

		assert(pt_alias_plan_compute(reqs, 11u, off, &plan) == 1);
		assert(pt_alias_plan_verify(reqs, 11u, off, &plan) == 1);
		assert(plan.saved_bytes >= 40ull * mb);
	}

	/* 4K (3840x2160) layout must save >= 160 MiB */
	{
		const uint64_t full_px = 3840ull * 2160ull;
		const uint64_t half_px = 1920ull * 1080ull;
		struct pt_alias_req reqs[11] = {
			{ PT_TRANSIENT_DI_RES_TEMP,      align_up_u64(full_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_DI_REUSE, PT_PHASE_DI_SHADE_TO_RESOLVE },
			{ PT_TRANSIENT_WF_PRIM_RAD,      align_up_u64(full_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_DI_SHADE_TO_RESOLVE, PT_PHASE_BOUNCE_TO_TEMPORAL },
			{ PT_TRANSIENT_WF_HALF_MAT,      align_up_u64(half_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_DI_SHADE_TO_RESOLVE, PT_PHASE_BOUNCE_TO_TEMPORAL },
			{ PT_TRANSIENT_WF_INDIRECT_HALF, align_up_u64(half_px * 8u, gpu_align), gpu_align,
			  PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_BOUNCE_TO_TEMPORAL },
			{ PT_TRANSIENT_ATROUS_DIFF_0,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_DIFF_1,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_SPEC_0,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_SPEC_1,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_VAR_0,     align_up_u64(full_px * 2u, gpu_align), gpu_align,
			  PT_PHASE_BOUNCE_TO_TEMPORAL, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_ATROUS_VAR_1,     align_up_u64(full_px * 2u, gpu_align), gpu_align,
			  PT_PHASE_DENOISE_ATROUS, PT_PHASE_DENOISE_ATROUS },
			{ PT_TRANSIENT_RR_PRE_TRANSP,    align_up_u64(full_px * 4u, gpu_align), gpu_align,
			  PT_PHASE_POST_RESOLVE_RR, PT_PHASE_POST_RESOLVE_RR },
		};
		uint64_t off[11];
		struct pt_alias_plan plan;

		assert(pt_alias_plan_compute(reqs, 11u, off, &plan) == 1);
		assert(pt_alias_plan_verify(reqs, 11u, off, &plan) == 1);
		printf("4K 11-image production schedule:    %.2f MiB aliased (was %.2f MiB, saved %.2f MiB)\n",
			(double)plan.total_aliased_bytes / (double)mb,
			(double)plan.total_unaliased_bytes / (double)mb,
			(double)plan.saved_bytes / (double)mb);
		assert(plan.saved_bytes >= 160ull * mb);
	}
}

static uint64_t xorshift64(uint64_t *state)
{
	uint64_t x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}

static void test_determinism_and_stress_fuzz(void)
{
	static const uint64_t aligns[6] = { 1u, 4096u, 65536u, 131072u, 262144u, 768u };
	uint64_t rng = 0x9E3779B97F4A7C15ull;

	for (int trial = 0; trial < 200; ++trial)
	{
		/* Include trials > 64 to exercise the dynamic heap allocation path under ASan. */
		uint32_t n = (trial < 180) ? (uint32_t)(1u + (xorshift64(&rng) % 24u))
			: (uint32_t)(65u + (xorshift64(&rng) % 40u));
		struct pt_alias_req *reqs = (struct pt_alias_req *)calloc(n, sizeof(*reqs));
		uint64_t *off1 = (uint64_t *)calloc(n, sizeof(*off1));
		uint64_t *off2 = (uint64_t *)calloc(n, sizeof(*off2));
		struct pt_alias_plan p1, p2;

		assert(reqs && off1 && off2);
		for (uint32_t i = 0u; i < n; ++i)
		{
			uint32_t a = (uint32_t)(xorshift64(&rng) % 8u);
			uint32_t b = (uint32_t)(xorshift64(&rng) % 8u);
			reqs[i].id = i;
			reqs[i].size = (xorshift64(&rng) % 16u == 0u) ? 0u : ((1u + (xorshift64(&rng) % 64u)) * 4096u);
			reqs[i].alignment = aligns[xorshift64(&rng) % 6u];
			reqs[i].first_phase = a < b ? a : b;
			reqs[i].last_phase = a < b ? b : a;
		}
		assert(pt_alias_plan_compute(reqs, n, off1, &p1) == 1);
		assert(pt_alias_plan_verify(reqs, n, off1, &p1) == 1);
		/* Exact determinism */
		assert(pt_alias_plan_compute(reqs, n, off2, &p2) == 1);
		assert(memcmp(off1, off2, n * sizeof(*off1)) == 0);
		assert(memcmp(&p1, &p2, sizeof(p1)) == 0);
		free(reqs);
		free(off1);
		free(off2);
	}
}

int main(void)
{
	test_empty_single_degenerate();
	test_non_overlapping_aliasing();
	test_overlapping_separation();
	test_nested_conflicting_ranges();
	test_strict_alignment();
	test_halo_pt_1080p_and_4k_layout();
	test_determinism_and_stress_fuzz();
	printf("pt_transient_pool planner tests: ALL PASSED\n");
	return 0;
}
"""

C89_HEADER_CHECK_C = r"""
#include "pt_transient_pool.h"

int check_c89_header(void)
{
	struct pt_alias_req req;
	struct pt_alias_plan plan;

	req.id = PT_TRANSIENT_ATROUS_DIFF_0;
	req.size = 4096u;
	req.alignment = 4096u;
	req.first_phase = PT_PHASE_DENOISE_ATROUS;
	req.last_phase = PT_PHASE_DENOISE_ATROUS;
	plan.count = 0u;
	return (int)(req.id + plan.count);
}
"""


def _compiler() -> str:
    cc = shutil.which("clang") or shutil.which("gcc")
    assert cc is not None, "clang or gcc is required to run pt_transient_pool tests"
    return cc


def test_pt_transient_pool_planner_asan_ubsan() -> None:
    cc = _compiler()
    with tempfile.TemporaryDirectory(prefix="pt_transient_pool_test_") as tmp:
        tmp_path = Path(tmp)
        harness = tmp_path / "harness.c"
        exe = tmp_path / "test_pt_transient_pool"
        harness.write_text(HARNESS_C, encoding="utf-8")

        cmd = [
            cc,
            "-std=gnu11",
            "-O2",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-DPT_TRANSIENT_POOL_PLANNER_ONLY",
            f"-I{PT_DIR}",
            str(POOL_C),
            str(harness),
            "-o",
            str(exe),
        ]
        compile_res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        assert compile_res.returncode == 0, (
            f"Compile failed:\nSTDOUT:\n{compile_res.stdout}\nSTDERR:\n{compile_res.stderr}"
        )

        run_res = subprocess.run([str(exe)], capture_output=True, text=True, check=False)
        assert run_res.returncode == 0, (
            f"ASan/UBSan test failed (rc={run_res.returncode}):\n"
            f"STDOUT:\n{run_res.stdout}\nSTDERR:\n{run_res.stderr}"
        )
        assert "ALL PASSED" in run_res.stdout


def test_pt_transient_pool_header_strict_c89() -> None:
    cc = _compiler()
    with tempfile.TemporaryDirectory(prefix="pt_transient_pool_c89_") as tmp:
        tmp_path = Path(tmp)
        src = tmp_path / "c89_check.c"
        obj = tmp_path / "c89_check.o"
        src.write_text(C89_HEADER_CHECK_C, encoding="utf-8")

        cmd = [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{PT_DIR}",
            "-c",
            str(src),
            "-o",
            str(obj),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True, check=False)
        assert res.returncode == 0, (
            f"C89 header check failed:\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )


if __name__ == "__main__":
    test_pt_transient_pool_planner_asan_ubsan()
    test_pt_transient_pool_header_strict_c89()
    print("tools/test_pt_transient_pool.py: OK")
