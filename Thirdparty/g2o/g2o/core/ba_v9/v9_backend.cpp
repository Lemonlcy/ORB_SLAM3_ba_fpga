#include "v9_backend.h"
#include "v9_transport.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>

#if defined(__FAST_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)
#error BA_v9_requires_IEEE_floating_point_without_fast_math
#endif

namespace g2o {
namespace ba_v9 {

namespace {

using Timer = std::chrono::steady_clock;

inline double msSince(Timer::time_point a, Timer::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

inline void require(bool ok, const char *reason) {
  if (!ok) {
    throw std::runtime_error(reason);
  }
}

inline uint64_t alignUp(uint64_t value, uint64_t align) {
  return (value + align - 1ULL) & ~(align - 1ULL);
}

inline void writeU32(uint8_t *base, size_t offset, uint32_t value) {
  std::memcpy(base + offset, &value, sizeof(value));
}

inline void writeU64(uint8_t *base, size_t offset, uint64_t value) {
  std::memcpy(base + offset, &value, sizeof(value));
}

inline uint32_t floatWordFast(double value, int shift, double factor) {
  double scaled;
  if (std::isfinite(factor) && factor != 0.0) {
    scaled = value * factor;
  } else {
    scaled = std::ldexp(value, shift);
    require(std::isfinite(scaled) && (value == 0.0 || scaled != 0.0),
            "FP64 scaling overflow/underflow");
    require(std::fabs(scaled) <= static_cast<double>(std::numeric_limits<float>::max()),
            "FP32 overflow");
  }
  const float f = static_cast<float>(scaled);
  uint32_t w = 0;
  std::memcpy(&w, &f, 4);
  if ((w & 0x7f800000U) == 0x7f800000U) {
    throw std::runtime_error("FP32 nonfinite");
  }
  if ((w & 0x7f800000U) == 0U && (w & 0x7fffffffU) != 0U) {
    throw std::runtime_error("FP32 subnormal");
  }
  if (value != 0.0 && (w & 0x7fffffffU) == 0U) {
    throw std::runtime_error("FP32 zero underflow");
  }
  return w;
}

struct SummaryStats {
  std::mutex mu;
  bool active = false;
  std::string mode;
  std::string device;
  uint64_t submits = 0;
  uint64_t commits = 0;
  uint64_t shadows = 0;
  uint64_t peNumericErrors = 0;
  uint64_t otherErrors = 0;
  uint64_t explicitCpuFallbacks = 0;
  double totalScanMs = 0.0;
  double totalEmitMs = 0.0;
  double totalPackMs = 0.0;
  double totalIoctlMs = 0.0;
  double totalRunMs = 0.0;
  uint64_t totalPlCycles[PERF_COUNT] = {};
  uint32_t lastCmdProd = 0, lastCmdCons = 0;
  uint32_t lastCplProd = 0, lastCplCons = 0;
  uint32_t lastIrq = 0;
  uint32_t lastFirstFatal = 0, lastLiveFatal = 0;
  uint32_t arenaBytes = 0, inCap = 0, wsCap = 0;
  bool haveInfo = false;

  ~SummaryStats() {
    if (!active) {
      return;
    }
    const double cycToMs = 1.0 / 100000.0; /* 100 MHz -> 100,000 cycles/ms */
    std::cerr << std::fixed << std::setprecision(3)
              << "[ba-v9] SUMMARY mode=" << mode
              << " device=" << device
              << " fused_o3=1"
              << " submits=" << submits
              << " commits=" << commits
              << " shadow=" << shadows
              << " pe_numeric_errors=" << peNumericErrors
              << " other_errors=" << otherErrors
              << " explicit_cpu_fallbacks=" << explicitCpuFallbacks
              << " total_scan_ms=" << totalScanMs
              << " total_emit_ms=" << totalEmitMs
              << " total_pack_ms=" << totalPackMs
              << " total_ioctl_ms=" << totalIoctlMs
              << " total_run_ms=" << totalRunMs
              << " pl_frontend_ms=" << (totalPlCycles[PERF_FRONTEND] * cycToMs)
              << " pl_pose_ms=" << (totalPlCycles[PERF_POSE] * cycToMs)
              << " pl_back_ms=" << (totalPlCycles[PERF_BACK] * cycToMs)
              << " pl_backend_ms=" << (totalPlCycles[PERF_BACKEND] * cycToMs)
              << " pl_cholesky_ms=" << (totalPlCycles[PERF_CHOLESKY] * cycToMs)
              << " pl_triangular_ms=" << (totalPlCycles[PERF_TRIANGULAR] * cycToMs);
    if (haveInfo) {
      std::cerr << " arena_bytes=" << arenaBytes
                << " in_cap=" << inCap
                << " ws_cap=" << wsCap
                << " last_cmd=" << lastCmdProd << "/" << lastCmdCons
                << " last_cpl=" << lastCplProd << "/" << lastCplCons
                << " last_irq=" << lastIrq
                << " last_fatal=" << lastFirstFatal << "/" << lastLiveFatal;
    }
    std::cerr << '\n';
  }
};

SummaryStats &summary() {
  static SummaryStats stats;
  return stats;
}

std::unique_ptr<V9Session> &threadSession() {
  static thread_local std::unique_ptr<V9Session> session;
  return session;
}

static std::atomic_flag v9Busy = ATOMIC_FLAG_INIT;

struct ExclusiveGuard {
  bool owns = false;
  ExclusiveGuard() : owns(!v9Busy.test_and_set(std::memory_order_acquire)) {}
  ~ExclusiveGuard() {
    if (owns) {
      v9Busy.clear(std::memory_order_release);
    }
  }
};

struct CpuShadowTimer {
  uint32_t job = 0;
  bool active = false;
  Timer::time_point start;
};

static thread_local CpuShadowTimer shadowTimer;

/* Fused -O3 validator + max-abs scanner + direct zero-copy Native256B emitter
 * reading directly from g2o SparseBlockMatrix Eigen blocks into mmap'd slot.
 * Zero intermediate System/Point/Edge copies; dynamically enforces live IocInfo
 * capacities (supports both 4 MiB and 8 MiB dual-slot layouts).
 */
NativePackInfo packG2oDirectInto(const SparseBlockMatrix<PoseMatrix6> &u,
                                 const SparseBlockMatrix<LandmarkMatrix3> &c,
                                 const SparseBlockMatrix<CrossMatrix63> &b,
                                 const double *rhs,
                                 const std::vector<OptimizableGraph::Vertex *> &mapping,
                                 int poses, int points, double lambda,
                                 uint8_t *dst, const IocInfo &info,
                                 NativePackBreakdown *breakdown) {
  const auto tBegin = Timer::now();

  require(poses >= 1 && static_cast<uint32_t>(poses) <= HW_MAX_M,
          "capacity: M out of V9 hardware bounds");
  require(points >= 0 && static_cast<uint32_t>(points) <= HW_MAX_N,
          "capacity: N out of V9 hardware bounds");

  const uint32_t M = static_cast<uint32_t>(poses);
  const uint32_t N = static_cast<uint32_t>(points);

  /* Dynamic slot capacity checks against live driver-reported IocInfo. */
  const uint64_t reqWs = workspaceBytes(M);
  if (reqWs > static_cast<uint64_t>(info.workspace_capacity)) {
    throw std::runtime_error(
        "V9_CAPACITY_REJECT: M=" + std::to_string(M) +
        " workspace_bytes=" + std::to_string(reqWs) +
        " exceeds slot_workspace_capacity=" + std::to_string(info.workspace_capacity));
  }
  const uint64_t reqOutDma = outputDmaBytes(M, N);
  if (reqOutDma > static_cast<uint64_t>(info.output_capacity)) {
    throw std::runtime_error(
        "V9_CAPACITY_REJECT: output_dma_bytes=" + std::to_string(reqOutDma) +
        " exceeds slot_output_capacity=" + std::to_string(info.output_capacity));
  }
  const uint64_t reqScratch = scratchBytes(N);
  if (reqScratch > static_cast<uint64_t>(info.scratch_capacity)) {
    throw std::runtime_error(
        "V9_CAPACITY_REJECT: scratch_bytes=" + std::to_string(reqScratch) +
        " exceeds slot_scratch_capacity=" + std::to_string(info.scratch_capacity));
  }

  require(u.blockCols().size() == static_cast<size_t>(M) &&
              c.blockCols().size() == static_cast<size_t>(N) &&
              b.blockCols().size() == static_cast<size_t>(N) && rhs != nullptr,
          "invalid sparse dimensions");
  require(std::isfinite(lambda), "nonfinite lambda");

  /* Validate vertex index mapping (reusing thread-local flags, zero alloc). */
  static thread_local std::vector<unsigned char> poseMap, pointMap;
  poseMap.assign(M, 0);
  pointMap.assign(N, 0);
  for (size_t i = 0; i < mapping.size(); ++i) {
    const OptimizableGraph::Vertex *v = mapping[i];
    require(v != nullptr, "null vertex");
    const int dim = v->dimension();
    const int col = v->colInHessian();
    if (v->marginalized()) {
      if (dim != 3 || col < 0 || (col % 3) != 0 || col / 3 >= points || pointMap[col / 3]) {
        throw std::runtime_error("landmark mapping");
      }
      pointMap[col / 3] = 1;
    } else {
      if (dim != 6 || col < 0 || (col % 6) != 0 || col / 6 >= poses || poseMap[col / 6]) {
        throw std::runtime_error("pose mapping");
      }
      poseMap[col / 6] = 1;
    }
  }
  for (uint32_t i = 0; i < M; ++i) {
    if (!poseMap[i]) throw std::runtime_error("incomplete pose mapping");
  }
  for (uint32_t i = 0; i < N; ++i) {
    if (!pointMap[i]) throw std::runtime_error("incomplete landmark mapping");
  }

  double maximum = std::fabs(lambda);
  const auto scanRange = [&maximum](const double *ptr, size_t count) {
    for (size_t k = 0; k < count; ++k) {
      const double v = ptr[k];
      if (!std::isfinite(v)) {
        throw std::runtime_error("nonfinite sparse system");
      }
      const double av = std::fabs(v);
      if (av > maximum) {
        maximum = av;
      }
    }
  };

  /* Scan bp + bl in one contiguous pass over rhs[0 .. 6*M + 3*N - 1]. */
  scanRange(rhs, 6U * M + 3U * N);

  /* Scan U blocks and build lower-triangular pointer table (no matrix copies). */
  const size_t triCount = static_cast<size_t>(M) * (static_cast<size_t>(M) + 1U) / 2U;
  static thread_local std::vector<const PoseMatrix6 *> lowerPtrs;
  lowerPtrs.assign(triCount, nullptr);
  uint32_t uCount = 0;
  for (uint32_t col = 0; col < M; ++col) {
    bool hasDiag = false;
    for (const auto &entry : u.blockCols()[col]) {
      const int r = entry.first;
      const PoseMatrix6 *mat = entry.second;
      if (!mat || r < 0 || static_cast<uint32_t>(r) > col) {
        throw std::runtime_error("U block dimensions");
      }
      const uint32_t row = static_cast<uint32_t>(r);
      /* Upper (row, col) maps to lower (col, row). */
      const size_t lidx = static_cast<size_t>(col) * (static_cast<size_t>(col) + 1U) / 2U + row;
      if (lowerPtrs[lidx] != nullptr) {
        throw std::runtime_error("duplicate U block");
      }
      lowerPtrs[lidx] = mat;
      if (row == col) {
        hasDiag = true;
      }
      scanRange(mat->data(), 36U);
      ++uCount;
    }
    if (!hasDiag) {
      throw std::runtime_error("missing U diagonal block");
    }
  }

  /* Scan C and B blocks directly, counting edges and point data extents. */
  uint32_t E = 0;
  uint64_t ptBytes = 0;
  for (uint32_t pid = 0; pid < N; ++pid) {
    const auto &diag = c.blockCols()[pid];
    if (diag.size() != 1U || diag.begin()->first != static_cast<int>(pid) || !diag.begin()->second) {
      throw std::runtime_error("C is not 3x3 block diagonal");
    }
    scanRange(diag.begin()->second->data(), 9U);

    const auto &bCol = b.blockCols()[pid];
    const uint32_t deg = static_cast<uint32_t>(bCol.size());
    if (deg > M) {
      throw std::runtime_error("point degree exceeds M");
    }
    int prevPose = -1;
    for (const auto &entry : bCol) {
      const int pose = entry.first;
      const CrossMatrix63 *mat = entry.second;
      if (!mat || pose < 0 || static_cast<uint32_t>(pose) >= M || pose <= prevPose) {
        throw std::runtime_error("invalid or unsorted B neighbor");
      }
      prevPose = pose;
      scanRange(mat->data(), 18U);
    }
    E += deg;
    if (E > HW_MAX_E) {
      throw std::runtime_error("capacity: E exceeds HW_MAX_E");
    }
    const uint32_t validBytes = 48U + 76U * deg;
    const uint32_t extentBytes = (validBytes + 15U) & ~15U;
    ptBytes += static_cast<uint64_t>(extentBytes);
  }
  require(maximum > 0.0, "all-zero system");

  /* Compute exact 64B-aligned Native256B layout and check live input capacity. */
  const uint64_t uOffset = PAYLOAD_HEADER_BYTES;
  const uint64_t uBytes = static_cast<uint64_t>(uCount) * 160ULL;
  const uint64_t bpOffset = alignUp(uOffset + uBytes, 64ULL);
  const uint64_t bpBytes = static_cast<uint64_t>(M) * 24ULL;
  const uint64_t dirOffset = alignUp(bpOffset + bpBytes, 64ULL);
  const uint64_t dirBytes = static_cast<uint64_t>(N) * 32ULL;
  const uint64_t ptOffset = alignUp(dirOffset + dirBytes, 64ULL);
  const uint64_t totalPayloadBytes = alignUp(ptOffset + ptBytes, 64ULL);

  require(dst != nullptr, "null destination buffer");
  if (totalPayloadBytes > static_cast<uint64_t>(info.input_capacity) ||
      !requestShapeValid(M, N, E, uCount, static_cast<uint32_t>(totalPayloadBytes),
                         info.input_capacity)) {
    throw std::runtime_error(
        "V9_CAPACITY_REJECT: payload_bytes=" + std::to_string(totalPayloadBytes) +
        " exceeds slot_input_capacity=" + std::to_string(info.input_capacity));
  }

  const int32_t scale = 16 - static_cast<int32_t>(std::floor(std::log2(maximum)));
  const double scaleFactor = std::ldexp(1.0, scale);
  const auto tScaled = Timer::now();

  struct RoundingGuard {
    int old;
    RoundingGuard() : old(std::fegetround()) {
      require(old != -1 && std::fesetround(FE_TONEAREST) == 0, "cannot set FE_TONEAREST");
    }
    ~RoundingGuard() { std::fesetround(old); }
  } rounding;

  /* 1. Write 256-byte Native Header directly to mmap'd slot. */
  std::memset(dst, 0, PAYLOAD_HEADER_BYTES);
  writeU32(dst, 0, PAYLOAD_MAGIC);
  writeU32(dst, 4, PROTOCOL_VERSION);
  writeU32(dst, 8, PAYLOAD_HEADER_BYTES);
  writeU32(dst, 12, PAYLOAD_FORMAT_NATIVE);
  writeU32(dst, 16, M);
  writeU32(dst, 20, N);
  writeU32(dst, 24, E);
  writeU32(dst, 28, uCount);
  writeU64(dst, 32, totalPayloadBytes);
  writeU64(dst, 40, uOffset);
  writeU64(dst, 48, uBytes);
  writeU64(dst, 56, bpOffset);
  writeU64(dst, 64, bpBytes);
  writeU64(dst, 72, dirOffset);
  writeU64(dst, 80, dirBytes);
  writeU64(dst, 88, ptOffset);
  writeU64(dst, 96, ptBytes);
  writeU32(dst, 104, static_cast<uint32_t>(scale));
  writeU32(dst, 108, 0U);
  uint64_t lambdaBits = 0;
  std::memcpy(&lambdaBits, &lambda, sizeof(lambdaBits));
  writeU64(dst, 112, lambdaBits);

  /* 2. Write sorted lower-triangular 160B U records directly from Eigen data. */
  size_t uPos = static_cast<size_t>(uOffset);
  uint32_t uWritten = 0;
  for (uint32_t lrow = 0; lrow < M; ++lrow) {
    const size_t rowBase = static_cast<size_t>(lrow) * (static_cast<size_t>(lrow) + 1U) / 2U;
    for (uint32_t lcol = 0; lcol <= lrow; ++lcol) {
      const PoseMatrix6 *mat = lowerPtrs[rowBase + lcol];
      if (!mat) {
        continue;
      }
      uint32_t *rec = reinterpret_cast<uint32_t *>(dst + uPos);
      rec[0] = lrow;
      rec[1] = lcol;
      const double *d = mat->data();
      if (lrow == lcol) {
        for (size_t k = 0; k < 36U; ++k) {
          rec[2 + k] = floatWordFast(d[k], scale, scaleFactor);
        }
      } else {
        size_t idx = 2;
        for (int cc = 0; cc < 6; ++cc) {
          for (int rr = 0; rr < 6; ++rr) {
            rec[idx++] = floatWordFast(d[cc + 6 * rr], scale, scaleFactor);
          }
        }
      }
      rec[38] = 0U;
      rec[39] = 0U;
      uPos += 160U;
      ++uWritten;
    }
  }
  require(uWritten == uCount, "U record write count mismatch");
  if (bpOffset > uOffset + uBytes) {
    std::memset(dst + uOffset + uBytes, 0, static_cast<size_t>(bpOffset - (uOffset + uBytes)));
  }

  /* 3. Write bp section directly from rhs[0..6*M-1]. */
  uint32_t *bpOut = reinterpret_cast<uint32_t *>(dst + bpOffset);
  for (size_t i = 0; i < 6U * M; ++i) {
    bpOut[i] = floatWordFast(rhs[i], scale, scaleFactor);
  }
  if (dirOffset > bpOffset + bpBytes) {
    std::memset(dst + bpOffset + bpBytes, 0,
                static_cast<size_t>(dirOffset - (bpOffset + bpBytes)));
  }

  /* 4 & 5. Write Directory + Point Data extents directly from Eigen blocks. */
  uint64_t relOffset = 0;
  for (uint32_t pid = 0; pid < N; ++pid) {
    const auto &bCol = b.blockCols()[pid];
    const uint32_t deg = static_cast<uint32_t>(bCol.size());
    const uint32_t validBytes = 48U + 76U * deg;
    const uint32_t extentBytes = (validBytes + 15U) & ~15U;

    const size_t dirEntryOff = static_cast<size_t>(dirOffset) + static_cast<size_t>(pid) * 32U;
    writeU32(dst, dirEntryOff + 0, pid);
    writeU32(dst, dirEntryOff + 4, deg);
    writeU64(dst, dirEntryOff + 8, relOffset);
    writeU32(dst, dirEntryOff + 16, validBytes);
    writeU32(dst, dirEntryOff + 20, extentBytes);
    writeU64(dst, dirEntryOff + 24, 0ULL);

    uint32_t *w = reinterpret_cast<uint32_t *>(dst + static_cast<size_t>(ptOffset + relOffset));
    size_t idx = 0;
    const double *cData = c.blockCols()[pid].begin()->second->data();
    for (size_t k = 0; k < 9U; ++k) {
      w[idx++] = floatWordFast(cData[k], scale, scaleFactor);
    }
    const double *blData = rhs + 6U * M + 3U * pid;
    w[idx++] = floatWordFast(blData[0], scale, scaleFactor);
    w[idx++] = floatWordFast(blData[1], scale, scaleFactor);
    w[idx++] = floatWordFast(blData[2], scale, scaleFactor);

    for (const auto &entry : bCol) {
      w[idx++] = static_cast<uint32_t>(entry.first);
      const double *bData = entry.second->data();
      for (size_t k = 0; k < 18U; ++k) {
        w[idx++] = floatWordFast(bData[k], scale, scaleFactor);
      }
    }
    const uint32_t extentWords = extentBytes / 4U;
    while (idx < extentWords) {
      w[idx++] = 0U;
    }
    relOffset += static_cast<uint64_t>(extentBytes);
  }
  require(relOffset == ptBytes, "point data length mismatch");
  if (ptOffset > dirOffset + dirBytes) {
    std::memset(dst + dirOffset + dirBytes, 0,
                static_cast<size_t>(ptOffset - (dirOffset + dirBytes)));
  }
  if (totalPayloadBytes > ptOffset + ptBytes) {
    std::memset(dst + ptOffset + ptBytes, 0,
                static_cast<size_t>(totalPayloadBytes - (ptOffset + ptBytes)));
  }

  const auto tEmitted = Timer::now();
  if (breakdown) {
    breakdown->validateScaleNs =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(tScaled - tBegin).count());
    breakdown->emitNs =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(tEmitted - tScaled).count());
  }

  NativePackInfo packInfo;
  packInfo.m = M;
  packInfo.n = N;
  packInfo.e = E;
  packInfo.u = uCount;
  packInfo.scale = scale;
  packInfo.payloadBytes = static_cast<uint32_t>(totalPayloadBytes);
  return packInfo;
}

} // namespace

bool requested() noexcept {
  const char *mode = std::getenv("ORB_BA_V9_MODE");
  return mode && *mode && std::strcmp(mode, "off") != 0;
}

bool disallowCpuFallback() noexcept {
  const char *mode = std::getenv("ORB_BA_V9_MODE");
  if (!mode || std::strcmp(mode, "v9") != 0) {
    return false;
  }
  const char *policy = std::getenv("ORB_BA_V9_ON_ERROR");
  if (policy && std::strcmp(policy, "cpu_fallback") == 0) {
    return false;
  }
  return true;
}

Attempt tryBackend63(const SparseBlockMatrix<PoseMatrix6> &u,
                     const SparseBlockMatrix<LandmarkMatrix3> &c,
                     const SparseBlockMatrix<CrossMatrix63> &b,
                     const double *rhs,
                     const std::vector<OptimizableGraph::Vertex *> &mapping,
                     int poses, int points, const void *optimizer,
                     const std::function<bool()> &cancelled) {
  Attempt result;
  shadowTimer.active = false;
  if (!requested() || !ba_fpga_capture::eligible(optimizer)) {
    return result;
  }

  const char *modeEnv = std::getenv("ORB_BA_V9_MODE");
  const std::string mode = (modeEnv && *modeEnv) ? modeEnv : "off";
  if (mode == "off") {
    return result;
  }

  const bool noFallback = disallowCpuFallback();
  result.allowCpuFallback = !noFallback;

  const char *devEnv = std::getenv("ORB_BA_V9_DEVICE");
  const std::string devicePath = (devEnv && *devEnv) ? devEnv : "/dev/ba_v8_0";

  const char *timingEnv = std::getenv("ORB_BA_V9_TIMING");
  const bool timingLog = timingEnv && std::strcmp(timingEnv, "1") == 0;

  try {
    const auto tStart = Timer::now();

    const char *v2Mode = std::getenv("ORB_BA_V2_MODE");
    if (v2Mode && *v2Mode && std::strcmp(v2Mode, "off") != 0) {
      throw std::runtime_error("ORB_BA_V9_MODE conflicts with non-off ORB_BA_V2_MODE");
    }
    if (mode != "v9" && mode != "shadow") {
      throw std::runtime_error("invalid ORB_BA_V9_MODE: " + mode);
    }
    const char *policyEnv = std::getenv("ORB_BA_V9_ON_ERROR");
    if (policyEnv && *policyEnv &&
        std::strcmp(policyEnv, "fail") != 0 &&
        std::strcmp(policyEnv, "cpu_fallback") != 0) {
      throw std::runtime_error(std::string("invalid ORB_BA_V9_ON_ERROR: ") + policyEnv);
    }

    V9SubmitOptions opts;
    opts.cancelled = cancelled;
    const char *timeoutEnv = std::getenv("ORB_BA_V9_TIMEOUT_MS");
    if (timeoutEnv && *timeoutEnv) {
      char *end = nullptr;
      errno = 0;
      const unsigned long val = std::strtoul(timeoutEnv, &end, 10);
      if (errno || !end || *end || val < 1UL || val > 600000UL) {
        throw std::runtime_error("invalid ORB_BA_V9_TIMEOUT_MS");
      }
      opts.timeoutMs = static_cast<uint32_t>(val);
    }

    ExclusiveGuard lock;
    if (!lock.owns) {
      throw std::runtime_error("V9 device busy in this process");
    }

    std::unique_ptr<V9Session> &session = threadSession();
    if (!session || session->devicePath() != devicePath) {
      session.reset(new V9Session(devicePath));
    }

    const double lambda = ba_fpga_capture::context().lambda;
    V9SubmitResult hw;
    try {
      hw = session->executeDirect(
          [&](uint8_t *dst, const IocInfo &info, NativePackBreakdown *breakdown) {
            return packG2oDirectInto(u, c, b, rhs, mapping, poses, points, lambda,
                                     dst, info, breakdown);
          },
          opts);
    } catch (const std::exception &ex) {
      const std::string msg = ex.what();
      /* Keep healthy session open on clean preflight/capacity/PE_NUMERIC rejections. */
      if (msg.find("PE_NUMERIC") == std::string::npos &&
          msg.find("V9_CAPACITY_REJECT") == std::string::npos) {
        session.reset();
      }
      throw;
    }

    if (cancelled && cancelled()) {
      throw std::runtime_error("stop requested before V9 candidate commit");
    }

    const bool isShadow = (mode == "shadow");
    result.scale = hw.packInfo.scale;
    result.job = hw.jobTag;
    result.shadow = isShadow;
    result.commit = !isShadow;
    result.x.swap(hw.x);

    const double runMs = msSince(tStart, Timer::now());
    const double scanMs = hw.packBreakdown.validateScaleNs / 1000000.0;
    const double emitMs = hw.packBreakdown.emitNs / 1000000.0;

    IocInfo infoSnap;
    const bool gotInfo = session->queryInfo(infoSnap);

    uint64_t submitIdx = 0;
    {
      std::lock_guard<std::mutex> lk(summary().mu);
      summary().active = true;
      summary().mode = mode;
      summary().device = devicePath;
      ++summary().submits;
      submitIdx = summary().submits;
      if (result.commit) {
        ++summary().commits;
      } else if (result.shadow) {
        ++summary().shadows;
      }
      summary().totalScanMs += scanMs;
      summary().totalEmitMs += emitMs;
      summary().totalPackMs += hw.packMs;
      summary().totalIoctlMs += hw.ioctlMs;
      summary().totalRunMs += runMs;
      for (unsigned i = 0; i < PERF_COUNT; ++i) {
        summary().totalPlCycles[i] += hw.perfCycles[i];
      }
      if (gotInfo) {
        summary().haveInfo = true;
        summary().arenaBytes = infoSnap.arena_size;
        summary().inCap = infoSnap.input_capacity;
        summary().wsCap = infoSnap.workspace_capacity;
        summary().lastCmdProd = infoSnap.cmd_prod;
        summary().lastCmdCons = infoSnap.cmd_cons;
        summary().lastCplProd = infoSnap.cpl_prod;
        summary().lastCplCons = infoSnap.cpl_cons;
        summary().lastIrq = infoSnap.irq;
        summary().lastFirstFatal = infoSnap.first_fatal;
        summary().lastLiveFatal = infoSnap.live_fatal;
      }
    }

    if (timingLog || submitIdx == 1ULL) {
      std::cerr << std::fixed << std::setprecision(3)
                << "[ba-v9] " << (result.commit ? "V9_SUBMIT_COMMIT" : "V9_SUBMIT_SHADOW")
                << " seq=" << submitIdx
                << " job=" << result.job
                << " M=" << hw.packInfo.m << " N=" << hw.packInfo.n
                << " E=" << hw.packInfo.e << " U=" << hw.packInfo.u
                << " payload_bytes=" << hw.packInfo.payloadBytes
                << " scale=" << result.scale
                << " scan_ms=" << scanMs
                << " emit_ms=" << emitMs
                << " pack_ms=" << hw.packMs
                << " ioctl_ms=" << hw.ioctlMs
                << " total_ms=" << runMs
                << " pl_frontend_us=" << (hw.perfCycles[PERF_FRONTEND] / 100.0)
                << " pl_pose_us=" << (hw.perfCycles[PERF_POSE] / 100.0)
                << " pl_back_us=" << (hw.perfCycles[PERF_BACK] / 100.0)
                << " pl_backend_us=" << (hw.perfCycles[PERF_BACKEND] / 100.0)
                << '\n';
    }

    if (result.shadow) {
      shadowTimer.job = result.job;
      shadowTimer.start = Timer::now();
      shadowTimer.active = true;
    }
  } catch (const std::exception &e) {
    result = Attempt();
    result.allowCpuFallback = !noFallback;
    result.reason = e.what();
    const bool isPeNumeric = (result.reason.find("PE_NUMERIC") != std::string::npos);
    {
      std::lock_guard<std::mutex> lk(summary().mu);
      summary().active = true;
      summary().mode = mode;
      summary().device = devicePath;
      if (isPeNumeric) {
        ++summary().peNumericErrors;
      } else {
        ++summary().otherErrors;
      }
      if (!noFallback) {
        ++summary().explicitCpuFallbacks;
      }
    }
    std::cerr << (noFallback ? "[ba-v9] V9_ERROR_NO_FALLBACK: "
                             : "[ba-v9] V9_EXPLICIT_CPU_FALLBACK: ")
              << result.reason << '\n';
  } catch (...) {
    result = Attempt();
    result.allowCpuFallback = !noFallback;
    result.reason = "unknown V9 backend exception";
    {
      std::lock_guard<std::mutex> lk(summary().mu);
      summary().active = true;
      summary().mode = mode;
      summary().device = devicePath;
      ++summary().otherErrors;
      if (!noFallback) {
        ++summary().explicitCpuFallbacks;
      }
    }
    std::cerr << (noFallback ? "[ba-v9] V9_ERROR_NO_FALLBACK: unknown exception\n"
                             : "[ba-v9] V9_EXPLICIT_CPU_FALLBACK: unknown exception\n");
  }
  return result;
}

void compareShadow(const Attempt &a, const double *cpu, int count, bool solved) noexcept {
  if (!a.shadow) {
    return;
  }
  try {
    const auto end = shadowTimer.active ? Timer::now() : Timer::time_point();
    if (!solved || !cpu || count != static_cast<int>(a.x.size())) {
      shadowTimer.active = false;
      std::cerr << "[ba-v9] V9_SHADOW_COMPARE job=" << a.job << " cpu_solved=0\n";
      return;
    }
    double maxAbs = 0.0;
    for (int i = 0; i < count; ++i) {
      if (!std::isfinite(cpu[i])) {
        throw std::runtime_error("nonfinite CPU reference");
      }
      maxAbs = std::max(maxAbs, std::fabs(cpu[i] - a.x[i]));
    }
    std::cerr << std::scientific << std::setprecision(6)
              << "[ba-v9] V9_SHADOW_COMPARE job=" << a.job
              << " max_abs_vs_cpu=" << maxAbs
              << " cpu_solve_ms=" << std::fixed << std::setprecision(3)
              << (shadowTimer.active && shadowTimer.job == a.job ? msSince(shadowTimer.start, end) : 0.0)
              << '\n';
    shadowTimer.active = false;
  } catch (...) {
    shadowTimer.active = false;
    std::cerr << "[ba-v9] V9_SHADOW_COMPARE invalid\n";
  }
}

} // namespace ba_v9
} // namespace g2o
