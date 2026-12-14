/* SPDX-License-Identifier: GPL-2.0 */
/* Host/target-independent checks for the frozen V9 arena contract. */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#include "ba_v8.h"

struct span { uint32_t begin, bytes; };

static int overlap(struct span a, struct span b)
{
	return a.begin < b.begin + b.bytes && b.begin < a.begin + a.bytes;
}

int main(void)
{
	struct span s[] = {
		{ BA_V8_CMD_RING_OFFSET, 0x8000 },
		{ BA_V8_CPL_RING_OFFSET, 0x8000 },
		{ BA_V8_SLOT0_INPUT_OFFSET, BA_V8_INPUT_BYTES },
		{ BA_V8_SLOT0_OUTPUT_OFFSET, BA_V8_OUTPUT_BYTES },
		{ BA_V8_SLOT0_WORKSPACE_OFFSET, BA_V8_WORKSPACE_BYTES },
		{ BA_V8_SLOT0_SCRATCH_OFFSET, BA_V8_SCRATCH_BYTES },
		{ BA_V8_SLOT1_INPUT_OFFSET, BA_V8_INPUT_BYTES },
		{ BA_V8_SLOT1_OUTPUT_OFFSET, BA_V8_OUTPUT_BYTES },
		{ BA_V8_SLOT1_WORKSPACE_OFFSET, BA_V8_WORKSPACE_BYTES },
		{ BA_V8_SLOT1_SCRATCH_OFFSET, BA_V8_SCRATCH_BYTES },
	};
	unsigned i, j;
	uint64_t ws32 = ba_v9_workspace_bytes(32);
	uint64_t ws42 = ba_v9_workspace_bytes(42);
	uint64_t ws43 = ba_v9_workspace_bytes(43);
	uint64_t ws64 = ba_v9_workspace_bytes(64);

	if (sizeof(struct ba_v8_descriptor) != 256 ||
	    sizeof(struct ba_v8_completion) != 256 ||
	    sizeof(struct ba_v8_info) != 104 ||
	    sizeof(struct ba_v8_submit) != 160)
		return 1;
	for (i = 0; i < sizeof(s) / sizeof(s[0]); ++i) {
		if ((uint64_t)s[i].begin + s[i].bytes > BA_V8_ARENA_BYTES)
			return 2;
		for (j = i + 1; j < sizeof(s) / sizeof(s[0]); ++j)
			if (overlap(s[i], s[j]))
				return 3;
	}
	if (BA_V8_HW_MAX_M != 64 || BA_V8_HW_MAX_N != 4096 ||
	    BA_V9_LAYOUT_TARGET_MAX_M != 64 ||
	    BA_V9_LAYOUT_CAPACITY_MAX_M != 64 ||
	    ws32 > BA_V9_SLOT_WORKSPACE_CAPACITY ||
	    ws42 > BA_V9_SLOT_WORKSPACE_CAPACITY ||
	    ws43 > BA_V9_SLOT_WORKSPACE_CAPACITY ||
	    ws64 > BA_V9_SLOT_WORKSPACE_CAPACITY ||
	    !ba_v9_default_capacity_fits(32, BA_V8_HW_MAX_N) ||
	    !ba_v9_default_capacity_fits(43, BA_V8_HW_MAX_N) ||
	    !ba_v9_default_capacity_fits(64, BA_V8_HW_MAX_N) ||
	    ba_v9_default_capacity_fits(65, BA_V8_HW_MAX_N) ||
	    ba_v9_output_dma_bytes(64, 4096) > BA_V8_OUTPUT_BYTES ||
	    ba_v9_scratch_bytes(4096) > BA_V8_SCRATCH_BYTES)
		return 4;
	printf("V9_CONTRACT_PASS arena=0x%x info=%zu submit=%zu hw_M=%u target_M=%u capacity_M=%u ws32=%" PRIu64
	       " ws42=%" PRIu64 " ws43=%" PRIu64 " ws64=%" PRIu64 "\n",
	       BA_V8_ARENA_BYTES, sizeof(struct ba_v8_info),
	       sizeof(struct ba_v8_submit), BA_V8_HW_MAX_M,
	       BA_V9_LAYOUT_TARGET_MAX_M, BA_V9_LAYOUT_CAPACITY_MAX_M,
	       ws32, ws42, ws43, ws64);
	return 0;
}
