#ifndef G2O_BA_V9_TRANSPORT_H
#define G2O_BA_V9_TRANSPORT_H

#include "ba_v9_uapi.h"
#include "v9_native_packer.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace g2o {
namespace ba_v9 {

struct V9SubmitOptions {
  uint32_t timeoutMs = 30000U;
  std::function<bool()> cancelled;
};

struct V9SubmitResult {
  uint32_t jobTag = 0;
  NativePackInfo packInfo;
  NativePackBreakdown packBreakdown;
  double packMs = 0.0;
  double ioctlMs = 0.0;
  uint32_t cplStatus = 0;
  uint32_t cplError = 0;
  uint32_t cplStage = 0;
  uint32_t perfOverflow = 0;
  uint64_t perfCycles[PERF_COUNT] = {};
  std::vector<double> x;
};

class V9Session {
 public:
  explicit V9Session(const std::string &devicePath);
  ~V9Session();

  V9Session(const V9Session &) = delete;
  V9Session &operator=(const V9Session &) = delete;

  const std::string &devicePath() const { return devicePath_; }
  const IocInfo &initialInfo() const { return info_; }

  bool queryInfo(IocInfo &out) const noexcept;

  /* Direct zero-copy execution: writer packs the complete Native256B payload
   * directly into the mmap'd input slot using the live driver-reported IocInfo
   * capacities (works for both 4 MiB and 8 MiB dual-slot layouts).
   */
  typedef std::function<NativePackInfo(uint8_t *dst, const IocInfo &info,
                                       NativePackBreakdown *breakdown)> DirectWriter;
  V9SubmitResult executeDirect(const DirectWriter &writer, const V9SubmitOptions &options);

  V9SubmitResult execute(const System &s, const V9SubmitOptions &options);

 private:
  void cleanup() noexcept;

  std::string devicePath_;
  int fd_ = -1;
  void *mappedInput_ = nullptr;
  size_t mappedBytes_ = 0;
  IocInfo info_ = {};
  uint32_t nextTag_ = 1U;
  std::vector<uint32_t> outputWords_;
};

} // namespace ba_v9
} // namespace g2o

#endif
