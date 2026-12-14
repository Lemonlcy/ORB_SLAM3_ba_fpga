#ifndef BA_V2_IOCTL_H
#define BA_V2_IOCTL_H
#include <linux/ioctl.h>
#include <linux/types.h>
#define BA_V2_UAPI_VERSION 1U
struct ba_v2_reg {
  __u32 offset, value;
};
struct ba_v2_words {
  __u32 offset, count;
  __u32 data[736];
};
struct ba_v2_scratch {
  __u32 original, pattern, observed, restored;
};
struct ba_v2_submit_chunk {
  __u32 header[32];
  __u32 payload[736];
};
// Optional diagnostic snapshot. CLOCK_MONOTONIC nanoseconds; no PL timestamp.
struct ba_v2_irq_sample {
  __u64 sequence, irq_entry_ns, wake_begin_ns, wake_end_ns, sampled_ns;
  __u32 status, phase;
};
#define BA_V2_FEATURE_SUBMIT_CHUNK 1U
#define BA_V2_FEATURE_FAST_PAYLOAD 2U
#define BA_V2_FEATURE_IRQ_SAMPLE 4U
#define BA_V2_READ_REG _IOWR('B', 0x20, struct ba_v2_reg)
#define BA_V2_READ_WORDS _IOWR('B', 0x21, struct ba_v2_words)
#define BA_V2_WRITE_WORDS _IOW('B', 0x22, struct ba_v2_words)
#define BA_V2_COMMAND _IOW('B', 0x23, __u32)
#define BA_V2_OUTPUT_ACK _IOW('B', 0x24, __u32)
#define BA_V2_REARM _IO('B', 0x25)
#define BA_V2_RECOVER _IO('B', 0x26)
#define BA_V2_ALLOC_TAG _IOR('B', 0x27, __u32)
#define BA_V2_QUERY_API _IOR('B', 0x28, __u32)
#define BA_V2_SCRATCH_TEST _IOR('B', 0x29, struct ba_v2_scratch)
#define BA_V2_QUERY_FEATURES _IOR('B', 0x2a, __u32)
#define BA_V2_SUBMIT_CHUNK _IOW('B', 0x2b, struct ba_v2_submit_chunk)
#define BA_V2_IRQ_SAMPLE _IOR('B', 0x2c, struct ba_v2_irq_sample)
#endif
