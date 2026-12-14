#ifndef SCHUR_HW_PROTOCOL_H
#define SCHUR_HW_PROTOCOL_H

#include <stdint.h>
#include <string.h>

// AXI4-Lite register byte offsets (top_wrapper, block_design_v2.md §7)
#define SCHUR_REG_CTRL 0x00u
#define SCHUR_REG_STATUS 0x04u

#define SCHUR_CTRL_START 0x1u
#define SCHUR_CTRL_INTR_CLR 0x2u
#define SCHUR_CTRL_ZONE_READY 0x4u

#define SCHUR_STATUS_BUSY 0x1u
#define SCHUR_STATUS_WRITE_END 0x2u
#define SCHUR_STATUS_ACTIVE_ZONE_SHIFT 2u
#define SCHUR_STATUS_ACTIVE_ZONE_MASK 0x3u

// shared_bram Zone layout (32-bit word offsets within each Zone)
#define SCHUR_ZONE_WORDS 0x100u
#define SCHUR_ZONE_B_OFF 0u
#define SCHUR_ZONE_B_WORDS 18u
#define SCHUR_ZONE_D_OFF 18u
#define SCHUR_ZONE_D_WORDS 9u
#define SCHUR_ZONE_BT_OFF 27u
#define SCHUR_ZONE_BT_WORDS 18u
#define SCHUR_ZONE_BDBT_OFF 63u
#define SCHUR_ZONE_BDBT_WORDS 36u

// block_design_v2.md §12 golden BDBT (row-major 6x6)
static const int kSchurExpectedBdbtInt[36] = {
    14760,  15192,  15624,  16056,  16488,  16920,  35982,  37035,  38088,  39141,  40194,
    41247,  57204,  58878,  60552,  62226,  63900,  65574,  78426,  80721,  83016,  85311,
    87606,  89901,  99648,  102564, 105480, 108396, 111312, 114228, 120870, 124407, 127944,
    131481, 135018, 138555};

#define SCHUR_COMPARE_TOL 1

static inline int SchurFloatToRoundedInt(float v) {
  return (v >= 0.f) ? (int)(v + 0.5f) : (int)(v - 0.5f);
}

static inline uint32_t SchurFloatBits(float v) {
  uint32_t bits = 0;
  memcpy(&bits, &v, sizeof(bits));
  return bits;
}

static inline float SchurBitsFloat(uint32_t bits) {
  float v = 0.f;
  memcpy(&v, &bits, sizeof(bits));
  return v;
}

static inline void SchurFillGoldenInputs(float* b18, float* d9, float* bt18) {
  for (int i = 0; i < 18; ++i) {
    b18[i] = (float)(i + 1);
  }
  for (int i = 0; i < 9; ++i) {
    d9[i] = (float)(19 + i);
  }
  for (int i = 0; i < 18; ++i) {
    bt18[i] = (float)(28 + i);
  }
}

#endif
