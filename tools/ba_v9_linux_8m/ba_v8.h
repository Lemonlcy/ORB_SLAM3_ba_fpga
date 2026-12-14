/* SPDX-License-Identifier: GPL-2.0 */
/* Shared V9 Linux UAPI.  The hardware ABI remains 0x00080001. */
#ifndef BA_V8_H
#define BA_V8_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
typedef uint32_t __u32;
typedef uint64_t __u64;
#endif

#define BA_V8_UAPI_VERSION              2U
#define BA_V8_HW_ID                     0x38414244U
#define BA_V8_HW_ABI                    0x00080001U
#define BA_V8_HW_GENERATION             8U
#define BA_V8_HW_MAX_M                  64U
#define BA_V8_HW_MAX_N                  4096U
#define BA_V8_HW_MAX_E                  32768U
#define BA_V8_MIN_PAYLOAD_BYTES         256U
#define BA_V9_LAYOUT_TARGET_MAX_M       64U
#define BA_V9_LAYOUT_CAPACITY_MAX_M     64U
#define BA_V8_PROTOCOL_VERSION          0x00080000U
#define BA_V8_DESCRIPTOR_MAGIC          0x38414244U
#define BA_V8_COMPLETION_MAGIC          0x38414243U

#define BA_V9_ARENA_MIB                 8U
#define BA_V8_ARENA_BYTES               (BA_V9_ARENA_MIB * 1024U * 1024U)
#define BA_V8_RING_DEPTH                2U
#define BA_V8_RING_STRIDE               256U
#define BA_V8_CMD_RING_OFFSET           0x00000000U
#define BA_V8_CPL_RING_OFFSET           0x00008000U
#define BA_V8_RING_REGION_BYTES         0x00010000U

#define BA_V8_SLOT0_INPUT_OFFSET        0x00010000U
#define BA_V8_SLOT0_WORKSPACE_OFFSET    0x00350000U
#define BA_V8_SLOT0_SCRATCH_OFFSET      0x003A0000U
#define BA_V8_SLOT0_OUTPUT_OFFSET       0x003E0000U
#define BA_V8_SLOT1_INPUT_OFFSET        0x003F0000U
#define BA_V8_SLOT1_WORKSPACE_OFFSET    0x00730000U
#define BA_V8_SLOT1_SCRATCH_OFFSET      0x00780000U
#define BA_V8_SLOT1_OUTPUT_OFFSET       0x007C0000U

#define BA_V9_SLOT_INPUT_CAPACITY       0x00340000U
#define BA_V9_SLOT_WORKSPACE_CAPACITY   0x00050000U
#define BA_V9_SLOT_SCRATCH_CAPACITY     0x00040000U
#define BA_V9_SLOT_OUTPUT_CAPACITY      0x00010000U

/* Compatibility names used by the first V9 software drop. */
#define BA_V8_INPUT_BYTES               BA_V9_SLOT_INPUT_CAPACITY
#define BA_V8_OUTPUT_BYTES              BA_V9_SLOT_OUTPUT_CAPACITY
#define BA_V8_WORKSPACE_BYTES           BA_V9_SLOT_WORKSPACE_CAPACITY
#define BA_V8_SCRATCH_BYTES             BA_V9_SLOT_SCRATCH_CAPACITY

#define BA_V8_MMAP_SLOT0_INPUT_PGOFF    1U
#define BA_V8_MMAP_SLOT1_INPUT_PGOFF    2U

#define BA_V8_FEATURE_MAPPED_INPUT      (1U << 0)
#define BA_V8_FEATURE_TWO_OUTSTANDING   (1U << 1)
#define BA_V8_FEATURE_SOFT_RESET        (1U << 2)
#define BA_V8_FEATURE_PERF8             (1U << 3)
#define BA_V8_SUBMIT_F_MAPPED_INPUT     (1U << 0)

#define BA_V8_TERM_SUCCESS              0U
#define BA_V8_TERM_FAILED               1U
#define BA_V8_TERM_CANCELLED            2U
#define BA_V8_TERM_RESET_REQUIRED       3U

#define BA_V8_ERR_OK                    0U
#define BA_V8_ERR_BAD_DESC              2U
#define BA_V8_ERR_BAD_RANGE             4U
#define BA_V8_ERR_BAD_FORMAT            6U
#define BA_V8_ERR_AXI_READ              10U
#define BA_V8_ERR_AXI_WRITE             11U
#define BA_V8_ERR_AXI_PROTOCOL          12U
#define BA_V8_ERR_PE_NUMERIC            13U
#define BA_V8_ERR_JOB_CANCELLED          15U

enum ba_v8_perf_index {
	BA_V8_PERF_FRONTEND = 0,
	BA_V8_PERF_POSE,
	BA_V8_PERF_BACK,
	BA_V8_PERF_BACKEND,
	BA_V8_PERF_LOAD,
	BA_V8_PERF_CHOLESKY,
	BA_V8_PERF_TRIANGULAR,
	BA_V8_PERF_XP,
	BA_V8_PERF_COUNT
};

struct ba_v8_descriptor {
	__u32 word[64];
};

struct ba_v8_completion {
	__u32 word[64];
};

typedef char ba_v8_descriptor_must_be_256[
	(sizeof(struct ba_v8_descriptor) == 256) ? 1 : -1];
typedef char ba_v8_completion_must_be_256[
	(sizeof(struct ba_v8_completion) == 256) ? 1 : -1];

static inline __u64 ba_v9_workspace_bytes(__u32 m)
{
	__u64 mm = m;
	return (18ULL * mm * (mm + 1ULL) + 6ULL * mm) * 4ULL;
}

static inline __u64 ba_v9_output_bytes(__u32 m, __u32 n)
{
	return (6ULL * m + 3ULL * n) * 4ULL;
}

static inline __u64 ba_v9_output_dma_bytes(__u32 m, __u32 n)
{
	return (ba_v9_output_bytes(m, n) + 15ULL) & ~15ULL;
}

static inline __u64 ba_v9_scratch_bytes(__u32 n)
{
	return n ? 48ULL * n : 64ULL;
}

static inline int ba_v9_default_capacity_fits(__u32 m, __u32 n)
{
	return m >= 1U && m <= BA_V8_HW_MAX_M && n <= BA_V8_HW_MAX_N &&
	       ba_v9_output_dma_bytes(m, n) <= BA_V9_SLOT_OUTPUT_CAPACITY &&
	       ba_v9_workspace_bytes(m) <= BA_V9_SLOT_WORKSPACE_CAPACITY &&
	       ba_v9_scratch_bytes(n) <= BA_V9_SLOT_SCRATCH_CAPACITY;
}

static inline int ba_v9_request_shape_valid(__u32 m, __u32 n, __u32 e,
					    __u32 u, __u32 payload_bytes)
{
	__u64 max_edges = (__u64)m * n;
	__u64 camera_pairs = ((__u64)m * (m + 1ULL)) >> 1;

	return m >= 1U && m <= BA_V8_HW_MAX_M && n <= BA_V8_HW_MAX_N &&
	       e <= BA_V8_HW_MAX_E && (__u64)e <= max_edges &&
	       (__u64)u <= camera_pairs &&
	       payload_bytes >= BA_V8_MIN_PAYLOAD_BYTES &&
	       payload_bytes <= BA_V9_SLOT_INPUT_CAPACITY &&
	       !(payload_bytes & 3U);
}

static inline int ba_v9_site_reclaimable(__u32 fd_open, __u32 map_count,
					 __u32 active, __u32 job_free)
{
	return !fd_open && !map_count && !active && job_free;
}

struct ba_v8_info {
	__u32 uapi_version;
	__u32 features;
	__u32 id, abi, generation, caps;
	__u32 state, last_error;
	__u32 cmd_prod, cmd_cons, cpl_prod, cpl_cons;
	__u32 first_fatal, live_fatal;
	__u32 live_epoch;
	__u32 irq;
	__u64 arena_dma;
	__u32 arena_size;
	__u32 max_inflight;
	__u32 site_id;
	__u32 input_mmap_pgoff;
	__u32 input_capacity;
	__u32 output_capacity;
	__u32 workspace_capacity;
	__u32 scratch_capacity;
};

struct ba_v8_submit {
	__u32 M, N, E, U;
	__u32 payload_bytes;
	__u32 output_capacity;   /* 0 = ba_v9_output_dma_bytes(M,N) */
	__u32 scratch_bytes;     /* 0 = ba_v9_scratch_bytes(N) */
	__u32 timeout_ms;        /* 0 = driver default */
	__u64 payload_user;      /* ignored with BA_V8_SUBMIT_F_MAPPED_INPUT */
	__u64 output_user;       /* user buffer for valid output bytes */
	__u32 job_tag;           /* 0 = driver chooses */
	__u32 workspace_bytes;   /* 0 = ba_v9_workspace_bytes(M) */
	__u32 flags;
	__u32 reserved0;
	/* Completion envelope returned by the driver. */
	__u32 cpl_magic;
	__u32 cpl_status;
	__u32 cpl_error;
	__u32 cpl_stage;
	__u32 cpl_output_bytes;
	__u32 cpl_path;
	__u32 clock_config_id;
	__u32 perf_overflow;
	__u64 perf_cycles[BA_V8_PERF_COUNT];
};

#define BA_V8_IOC_MAGIC 'B'
#define BA_V8_IOC_INFO          _IOR(BA_V8_IOC_MAGIC, 1, struct ba_v8_info)
#define BA_V8_IOC_SUBMIT        _IOWR(BA_V8_IOC_MAGIC, 2, struct ba_v8_submit)
/* No user value is accepted: the driver writes the hard-coded reset key. */
#define BA_V8_IOC_SOFT_RESET    _IO(BA_V8_IOC_MAGIC, 3)

#endif
