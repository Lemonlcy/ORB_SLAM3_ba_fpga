#ifndef G2O_BA_V9_UAPI_H
#define G2O_BA_V9_UAPI_H

#include <cstdint>
#ifdef __linux__
#include <sys/ioctl.h>
#endif

namespace g2o {
namespace ba_v9 {

typedef uint32_t u32;
typedef uint64_t u64;

static const u32 UAPI_VERSION            = 2U;
static const u32 HW_ID                   = 0x38414244U; /* "DBA8" */
static const u32 HW_ABI                  = 0x00080001U;
static const u32 HW_GENERATION           = 8U;
static const u32 HW_MAX_M                = 64U;
static const u32 HW_MAX_N                = 4096U;
static const u32 HW_MAX_E                = 32768U;
static const u32 MIN_PAYLOAD_BYTES       = 256U;
static const u32 LAYOUT_TARGET_MAX_M     = 32U;
static const u32 LAYOUT_CAPACITY_MAX_M   = 42U;
static const u32 PROTOCOL_VERSION        = 0x00080000U;
static const u32 PAYLOAD_MAGIC           = 0x38414250U; /* "PBA8" */
static const u32 PAYLOAD_HEADER_BYTES    = 256U;
static const u32 PAYLOAD_FORMAT_NATIVE   = 3U;
static const u32 DESCRIPTOR_MAGIC        = 0x38414244U;
static const u32 COMPLETION_MAGIC        = 0x38414243U;

static const u32 ARENA_MIB               = 4U;
static const u32 ARENA_BYTES             = ARENA_MIB * 1024U * 1024U;
static const u32 SLOT_INPUT_CAPACITY     = 0x00180000U; /* 1.5 MiB */
static const u32 SLOT_OUTPUT_CAPACITY    = 0x00010000U; /* 64 KiB */
static const u32 SLOT_WORKSPACE_CAPACITY = 0x00020000U; /* 128 KiB */
static const u32 SLOT_SCRATCH_CAPACITY   = 0x00040000U; /* 256 KiB */

static const u32 FEATURE_MAPPED_INPUT    = (1U << 0);
static const u32 FEATURE_TWO_OUTSTANDING = (1U << 1);
static const u32 FEATURE_SOFT_RESET      = (1U << 2);
static const u32 FEATURE_PERF8           = (1U << 3);
static const u32 SUBMIT_F_MAPPED_INPUT   = (1U << 0);

static const u32 TERM_SUCCESS            = 0U;
static const u32 TERM_FAILED             = 1U;
static const u32 TERM_CANCELLED          = 2U;
static const u32 TERM_RESET_REQUIRED     = 3U;

static const u32 ERR_OK                  = 0U;
static const u32 ERR_BAD_DESC            = 2U;
static const u32 ERR_BAD_RANGE           = 4U;
static const u32 ERR_BAD_FORMAT          = 6U;
static const u32 ERR_AXI_READ            = 10U;
static const u32 ERR_AXI_WRITE           = 11U;
static const u32 ERR_AXI_PROTOCOL        = 12U;
static const u32 ERR_PE_NUMERIC          = 13U;
static const u32 ERR_JOB_CANCELLED       = 15U;

enum PerfIndex {
  PERF_FRONTEND = 0,
  PERF_POSE,
  PERF_BACK,
  PERF_BACKEND,
  PERF_LOAD,
  PERF_CHOLESKY,
  PERF_TRIANGULAR,
  PERF_XP,
  PERF_COUNT
};

struct Descriptor {
  u32 word[64];
};

struct Completion {
  u32 word[64];
};

static_assert(sizeof(Descriptor) == 256, "V9 descriptor must be 256 bytes");
static_assert(sizeof(Completion) == 256, "V9 completion must be 256 bytes");

/* Authoritative dynamic capacity formulas matching ba_v9_capacity_planner.sv and ba_v8.h */
inline u64 workspaceBytes(u32 m) {
  const u64 mm = m;
  return (18ULL * mm * (mm + 1ULL) + 6ULL * mm) * 4ULL;
}

inline u64 outputBytes(u32 m, u32 n) {
  return (6ULL * m + 3ULL * n) * 4ULL;
}

inline u64 outputDmaBytes(u32 m, u32 n) {
  return (outputBytes(m, n) + 15ULL) & ~15ULL;
}

inline u64 scratchBytes(u32 n) {
  return n ? 48ULL * static_cast<u64>(n) : 64ULL;
}

inline bool requestShapeValid(u32 m, u32 n, u32 e, u32 u, u32 payloadBytes,
                              u32 inputCapacity = SLOT_INPUT_CAPACITY) {
  const u64 maxEdges = static_cast<u64>(m) * static_cast<u64>(n);
  const u64 cameraPairs = (static_cast<u64>(m) * (static_cast<u64>(m) + 1ULL)) >> 1;
  return m >= 1U && m <= HW_MAX_M && n <= HW_MAX_N &&
         e <= HW_MAX_E && static_cast<u64>(e) <= maxEdges &&
         (n != 0U || e == 0U) &&
         static_cast<u64>(u) <= cameraPairs &&
         payloadBytes >= MIN_PAYLOAD_BYTES &&
         payloadBytes <= inputCapacity &&
         (payloadBytes & 3U) == 0U;
}

inline bool slotCapacityFits(u32 m, u32 n,
                             u32 outputCapacity = SLOT_OUTPUT_CAPACITY,
                             u32 workspaceCapacity = SLOT_WORKSPACE_CAPACITY,
                             u32 scratchCapacity = SLOT_SCRATCH_CAPACITY) {
  return m >= 1U && m <= HW_MAX_M && n <= HW_MAX_N &&
         outputDmaBytes(m, n) <= static_cast<u64>(outputCapacity) &&
         workspaceBytes(m) <= static_cast<u64>(workspaceCapacity) &&
         scratchBytes(n) <= static_cast<u64>(scratchCapacity);
}

/* Exact binary ABI matching tools/ba_v9_linux/ba_v8.h */
struct IocInfo {
  u32 uapi_version;
  u32 features;
  u32 id, abi, generation, caps;
  u32 state, last_error;
  u32 cmd_prod, cmd_cons, cpl_prod, cpl_cons;
  u32 first_fatal, live_fatal;
  u32 live_epoch;
  u32 irq;
  u64 arena_dma;
  u32 arena_size;
  u32 max_inflight;
  u32 site_id;
  u32 input_mmap_pgoff;
  u32 input_capacity;
  u32 output_capacity;
  u32 workspace_capacity;
  u32 scratch_capacity;
};

struct IocSubmit {
  u32 M, N, E, U;
  u32 payload_bytes;
  u32 output_capacity;
  u32 scratch_bytes;
  u32 timeout_ms;
  u64 payload_user;
  u64 output_user;
  u32 job_tag;
  u32 workspace_bytes;
  u32 flags;
  u32 reserved0;
  u32 cpl_magic;
  u32 cpl_status;
  u32 cpl_error;
  u32 cpl_stage;
  u32 cpl_output_bytes;
  u32 cpl_path;
  u32 clock_config_id;
  u32 perf_overflow;
  u64 perf_cycles[PERF_COUNT];
};

#ifdef __linux__
#define BA_V9_IOC_MAGIC      'B'
#define BA_V9_IOC_INFO       _IOR(BA_V9_IOC_MAGIC, 1, ::g2o::ba_v9::IocInfo)
#define BA_V9_IOC_SUBMIT     _IOWR(BA_V9_IOC_MAGIC, 2, ::g2o::ba_v9::IocSubmit)
#define BA_V9_IOC_SOFT_RESET _IO(BA_V9_IOC_MAGIC, 3)
#endif

} // namespace ba_v9
} // namespace g2o

#endif
