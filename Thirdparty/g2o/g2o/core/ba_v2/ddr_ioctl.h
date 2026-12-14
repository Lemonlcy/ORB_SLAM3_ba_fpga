#ifndef BA_DDR_IOCTL_H
#define BA_DDR_IOCTL_H
#include <linux/ioctl.h>
#include <linux/types.h>
/* Separate additive UAPI. Legacy BA_V2_UAPI_VERSION remains 1. No raw DMA addresses. */
#define BA_DDR_UAPI_VERSION 1U
struct ba_ddr_info {
  __u32 api, id, version, capability;
  __u32 small_bytes, general_bytes, dma_bits, candidate;
};
struct ba_ddr_start {
  __aligned_u64 input;
  __u32 input_bytes, m, n, e, u, route, slot, flags, timeout_ms;
  __u32 job, generation, reserved;
};
struct ba_ddr_finish {
  __aligned_u64 output;
  __u32 output_bytes, job, generation, route, slot;
  __u32 status, location, words, checksum, reserved;
  /* total, frontend, Rbytes, Wbytes, ARstall, Rwait, Wstall, Bwait,
     replay, parser-starved, phase8. Overlap: never sum as wall time. */
  __aligned_u64 counters[11];
  __aligned_u64 input_copy_ns, doorbell_ns, irq_entry_ns, irq_end_ns, finish_ns;
};
#define BA_DDR_INFO _IOR('B', 0x40, struct ba_ddr_info)
#define BA_DDR_START _IOWR('B', 0x41, struct ba_ddr_start)
#define BA_DDR_FINISH _IOWR('B', 0x42, struct ba_ddr_finish)
#define BA_DDR_PREPARE _IOWR('B', 0x44, struct ba_ddr_start)
#define BA_DDR_CANCEL _IO('B', 0x43)
#define BA_DDR_MAP_START _IOWR('B', 0x45, struct ba_ddr_start)
#define BA_DDR_QUERY_SW_FEATURES _IOR('B', 0x46, __u32)
#define BA_DDR_SW_MAPPED_INPUT 1U
/* mmap offset is token * system page size; only the input window is exposed. */
#define BA_DDR_MMAP_SMALL0_PGOFF 1U
#define BA_DDR_MMAP_SMALL1_PGOFF 2U
#define BA_DDR_MMAP_GENERAL0_PGOFF 3U
#define BA_DDR_MMAP_GENERAL1_PGOFF 4U
#endif
