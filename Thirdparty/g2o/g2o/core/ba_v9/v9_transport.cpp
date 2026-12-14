#include "v9_transport.h"
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace g2o {
namespace ba_v9 {

namespace {

using Clock = std::chrono::steady_clock;

inline double elapsedMs(Clock::time_point a, Clock::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

const char *errorName(uint32_t err) {
  switch (err) {
    case ERR_OK: return "OK";
    case ERR_BAD_DESC: return "BAD_DESC";
    case ERR_BAD_RANGE: return "BAD_RANGE";
    case ERR_BAD_FORMAT: return "BAD_FORMAT";
    case ERR_AXI_READ: return "AXI_READ";
    case ERR_AXI_WRITE: return "AXI_WRITE";
    case ERR_AXI_PROTOCOL: return "AXI_PROTOCOL";
    case ERR_PE_NUMERIC: return "PE_NUMERIC";
    case ERR_JOB_CANCELLED: return "JOB_CANCELLED";
    default: return "UNKNOWN";
  }
}

} // namespace

#ifdef __linux__

V9Session::V9Session(const std::string &devicePath) : devicePath_(devicePath) {
  if (devicePath_.empty()) {
    throw std::runtime_error("V9 device path is empty");
  }
  if (devicePath_.find("ba_v2") != std::string::npos) {
    throw std::runtime_error("V9 backend refuses legacy ba_v2 device path: " + devicePath_);
  }

  fd_ = ::open(devicePath_.c_str(), O_RDWR | O_CLOEXEC);
  if (fd_ < 0) {
    throw std::runtime_error("V9 open " + devicePath_ + " failed: " + std::strerror(errno));
  }

  try {
    std::memset(&info_, 0, sizeof(info_));
    if (::ioctl(fd_, BA_V9_IOC_INFO, &info_) != 0) {
      throw std::runtime_error(std::string("V9 BA_V8_IOC_INFO failed: ") + std::strerror(errno));
    }
    /* Accept any valid V9 arena >= 4 MiB (e.g. 4 MiB or 8 MiB dual-slot layouts)
     * and dynamically enforce the live slot capacities reported by the driver.
     */
    if (info_.uapi_version != UAPI_VERSION ||
        info_.id != HW_ID ||
        info_.abi != HW_ABI ||
        info_.generation != HW_GENERATION ||
        info_.arena_size < ARENA_BYTES ||
        !(info_.features & FEATURE_MAPPED_INPUT)) {
      throw std::runtime_error(
          "V9 device identity mismatch: uapi=" + std::to_string(info_.uapi_version) +
          " id=" + std::to_string(info_.id) +
          " abi=" + std::to_string(info_.abi) +
          " gen=" + std::to_string(info_.generation) +
          " arena=" + std::to_string(info_.arena_size));
    }
    if (info_.first_fatal != 0U || info_.live_fatal != 0U || info_.state != 3U) {
      throw std::runtime_error(
          "V9 device not ready: state=" + std::to_string(info_.state) +
          " first_fatal=" + std::to_string(info_.first_fatal) +
          " live_fatal=" + std::to_string(info_.live_fatal));
    }
    if (info_.input_capacity < MIN_PAYLOAD_BYTES ||
        info_.output_capacity == 0U ||
        info_.workspace_capacity == 0U ||
        info_.scratch_capacity == 0U) {
      throw std::runtime_error("V9 invalid slot capacities reported by driver");
    }

    const long pageSize = ::sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) {
      throw std::runtime_error("V9 failed to query system page size");
    }
    mappedBytes_ = static_cast<size_t>(info_.input_capacity);
    void *ptr = ::mmap(nullptr, mappedBytes_, PROT_READ | PROT_WRITE, MAP_SHARED,
                       fd_, static_cast<off_t>(info_.input_mmap_pgoff) * static_cast<off_t>(pageSize));
    if (ptr == MAP_FAILED) {
      throw std::runtime_error(std::string("V9 input mmap failed: ") + std::strerror(errno));
    }
    mappedInput_ = ptr;
    outputWords_.resize(info_.output_capacity / 4U, 0U);
  } catch (...) {
    cleanup();
    throw;
  }
}

V9Session::~V9Session() {
  cleanup();
}

void V9Session::cleanup() noexcept {
  if (mappedInput_ != nullptr) {
    ::munmap(mappedInput_, mappedBytes_);
    mappedInput_ = nullptr;
    mappedBytes_ = 0;
  }
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

bool V9Session::queryInfo(IocInfo &out) const noexcept {
  if (fd_ < 0) {
    return false;
  }
  std::memset(&out, 0, sizeof(out));
  return ::ioctl(fd_, BA_V9_IOC_INFO, &out) == 0;
}

V9SubmitResult V9Session::executeDirect(const DirectWriter &writer, const V9SubmitOptions &options) {
  if (fd_ < 0 || mappedInput_ == nullptr) {
    throw std::runtime_error("V9 session is not open");
  }
  if (!writer) {
    throw std::runtime_error("V9 direct writer is null");
  }
  if (options.cancelled && options.cancelled()) {
    throw std::runtime_error("optimizer stop requested before V9 pack");
  }

  const auto tPackStart = Clock::now();
  V9SubmitResult res;
  res.packInfo = writer(static_cast<uint8_t *>(mappedInput_), info_, &res.packBreakdown);
  const auto tPackEnd = Clock::now();
  res.packMs = elapsedMs(tPackStart, tPackEnd);

  if (options.cancelled && options.cancelled()) {
    throw std::runtime_error("optimizer stop requested before V9 submit");
  }

  /* Defense-in-depth dynamic capacity verification against live driver info. */
  const uint64_t expectedOutBytes = outputBytes(res.packInfo.m, res.packInfo.n);
  const uint64_t expectedOutDmaBytes = outputDmaBytes(res.packInfo.m, res.packInfo.n);
  const uint64_t expectedWsBytes = workspaceBytes(res.packInfo.m);
  const uint64_t expectedScratchBytes = scratchBytes(res.packInfo.n);

  if (!requestShapeValid(res.packInfo.m, res.packInfo.n, res.packInfo.e, res.packInfo.u,
                         res.packInfo.payloadBytes, info_.input_capacity)) {
    throw std::runtime_error("V9 direct payload failed requestShapeValid");
  }
  if (!slotCapacityFits(res.packInfo.m, res.packInfo.n,
                        info_.output_capacity, info_.workspace_capacity, info_.scratch_capacity)) {
    throw std::runtime_error(
        "V9_CAPACITY_REJECT: M=" + std::to_string(res.packInfo.m) +
        " N=" + std::to_string(res.packInfo.n) +
        " ws=" + std::to_string(expectedWsBytes) + "/" + std::to_string(info_.workspace_capacity));
  }

  const size_t expectedOutWords = static_cast<size_t>(expectedOutBytes / 4ULL);
  if (expectedOutWords > outputWords_.size()) {
    throw std::runtime_error("V9 output buffer smaller than expected output");
  }

  IocSubmit job;
  std::memset(&job, 0, sizeof(job));
  job.M = res.packInfo.m;
  job.N = res.packInfo.n;
  job.E = res.packInfo.e;
  job.U = res.packInfo.u;
  job.payload_bytes = res.packInfo.payloadBytes;
  job.output_capacity = static_cast<uint32_t>(expectedOutDmaBytes);
  job.workspace_bytes = static_cast<uint32_t>(expectedWsBytes);
  job.scratch_bytes = static_cast<uint32_t>(expectedScratchBytes);
  job.timeout_ms = options.timeoutMs ? options.timeoutMs : 30000U;
  job.payload_user = 0ULL;
  job.output_user = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(outputWords_.data()));
  job.job_tag = nextTag_++;
  if (nextTag_ == 0U) {
    nextTag_ = 1U;
  }
  job.flags = SUBMIT_F_MAPPED_INPUT;
  job.reserved0 = 0U;

  const auto tIoctlStart = Clock::now();
  if (::ioctl(fd_, BA_V9_IOC_SUBMIT, &job) != 0) {
    const int err = errno;
    throw std::runtime_error(std::string("V9 BA_V8_IOC_SUBMIT ioctl failed: ") + std::strerror(err));
  }
  const auto tIoctlEnd = Clock::now();
  res.ioctlMs = elapsedMs(tIoctlStart, tIoctlEnd);
  res.jobTag = job.job_tag;
  res.cplStatus = job.cpl_status;
  res.cplError = job.cpl_error;
  res.cplStage = job.cpl_stage;
  res.perfOverflow = job.perf_overflow;
  for (unsigned i = 0; i < PERF_COUNT; ++i) {
    res.perfCycles[i] = job.perf_cycles[i];
  }

  if (job.cpl_magic != COMPLETION_MAGIC) {
    throw std::runtime_error("V9 completion magic mismatch: " + std::to_string(job.cpl_magic));
  }
  if (job.cpl_status != TERM_SUCCESS || job.cpl_error != ERR_OK) {
    throw std::runtime_error(
        "V9 completion error status=" + std::to_string(job.cpl_status) +
        " error=" + std::to_string(job.cpl_error) + "(" + errorName(job.cpl_error) + ")" +
        " stage=" + std::to_string(job.cpl_stage));
  }
  if (job.cpl_output_bytes != expectedOutBytes) {
    throw std::runtime_error(
        "V9 completion output_bytes mismatch: got=" + std::to_string(job.cpl_output_bytes) +
        " expected=" + std::to_string(expectedOutBytes));
  }

  res.x.resize(expectedOutWords);
  for (size_t i = 0; i < expectedOutWords; ++i) {
    const float v = wordToFloat(outputWords_[i]);
    if (!std::isfinite(v)) {
      throw std::runtime_error("V9 nonfinite output word at index " + std::to_string(i));
    }
    res.x[i] = static_cast<double>(v);
  }

  if (options.cancelled && options.cancelled()) {
    throw std::runtime_error("optimizer stop requested before V9 candidate return");
  }
  return res;
}

V9SubmitResult V9Session::execute(const System &s, const V9SubmitOptions &options) {
  return executeDirect(
      [&s](uint8_t *dst, const IocInfo &info, NativePackBreakdown *breakdown) {
        return packNativeInto(s, dst, info.input_capacity,
                              info.output_capacity, info.workspace_capacity,
                              info.scratch_capacity, breakdown);
      },
      options);
}

#else

V9Session::V9Session(const std::string &devicePath) : devicePath_(devicePath) {
  throw std::runtime_error("V9 Linux transport unavailable on this host");
}
V9Session::~V9Session() {}
void V9Session::cleanup() noexcept {}
bool V9Session::queryInfo(IocInfo &) const noexcept { return false; }
V9SubmitResult V9Session::executeDirect(const DirectWriter &, const V9SubmitOptions &) {
  throw std::runtime_error("V9 Linux transport unavailable on this host");
}
V9SubmitResult V9Session::execute(const System &, const V9SubmitOptions &) {
  throw std::runtime_error("V9 Linux transport unavailable on this host");
}

#endif

} // namespace ba_v9
} // namespace g2o
