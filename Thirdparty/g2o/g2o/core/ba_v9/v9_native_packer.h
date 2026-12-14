#ifndef G2O_BA_V9_NATIVE_PACKER_H
#define G2O_BA_V9_NATIVE_PACKER_H

#include "ba_v9_uapi.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace g2o {
namespace ba_v9 {

struct UBlock {
  uint32_t row = 0;
  uint32_t col = 0;
  std::array<double, 36> a;
};

struct Edge {
  uint32_t pose = 0;
  std::array<double, 18> b;
};

struct Point {
  std::array<double, 9> c;
  std::array<double, 3> bl;
  std::vector<Edge> edges;
};

struct System {
  uint32_t m = 0;
  uint32_t n = 0;
  uint32_t e = 0;
  double lambda = 0.0;
  double checkedMaximum = 0.0;
  bool checkedMaximumValid = false;
  std::vector<UBlock> u;
  std::vector<double> bp;
  std::vector<Point> points;
};

struct NativePackInfo {
  uint32_t m = 0;
  uint32_t n = 0;
  uint32_t e = 0;
  uint32_t u = 0;
  int32_t scale = 0;
  uint32_t payloadBytes = 0;
};

struct NativePackBreakdown {
  uint64_t validateScaleNs = 0;
  uint64_t emitNs = 0;
};

float wordToFloat(uint32_t value);

/* Validates dimensions, finiteness, and dynamic slot capacities, then writes
 * the complete V9 Native256B binary payload directly into dst (which may be
 * the driver's mmap'd input slot). Throws std::runtime_error on any violation.
 */
NativePackInfo packNativeInto(const System &s, uint8_t *dst, size_t capacityBytes,
                              uint32_t slotOutputCapacity = SLOT_OUTPUT_CAPACITY,
                              uint32_t slotWorkspaceCapacity = SLOT_WORKSPACE_CAPACITY,
                              uint32_t slotScratchCapacity = SLOT_SCRATCH_CAPACITY,
                              NativePackBreakdown *breakdown = nullptr);

/* Exact FP64 normalized residual ||H*x - b||_inf / (||H||_inf*||x||_inf + ||b||_inf). */
double computeResidual(const System &s, const std::vector<double> &x);

} // namespace ba_v9
} // namespace g2o

#endif
