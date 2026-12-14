#include "v9_native_packer.h"
#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

#if defined(__FAST_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)
#error BA_v9_requires_IEEE_floating_point_without_fast_math
#endif

namespace g2o {
namespace ba_v9 {

namespace {

using Clock = std::chrono::steady_clock;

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

inline uint32_t floatWordScaled(double value, int shift, double factor) {
  require(std::isfinite(value), "nonfinite FP64");
  const double scaled = (std::isfinite(factor) && factor != 0.0)
                            ? (value * factor)
                            : std::ldexp(value, shift);
  require(std::isfinite(scaled) && (value == 0.0 || scaled != 0.0),
          "FP64 scaling overflow/underflow");
  require(std::fabs(scaled) <= static_cast<double>(std::numeric_limits<float>::max()),
          "FP32 overflow");
  volatile float rounded = static_cast<float>(scaled);
  float f = rounded;
  uint32_t w = 0;
  std::memcpy(&w, &f, 4);
  require((w & 0x7f800000U) != 0x7f800000U, "FP32 nonfinite");
  require(!((w & 0x7f800000U) == 0U && (w & 0x7fffffffU) != 0U), "FP32 subnormal");
  require(value == 0.0 || (w & 0x7fffffffU) != 0U, "FP32 zero underflow");
  return w;
}

inline uint32_t floatWordPrepared(double value, int shift, double factor) {
  if (!std::isfinite(factor) || factor == 0.0) {
    return floatWordScaled(value, shift, factor);
  }
  volatile float rounded = static_cast<float>(value * factor);
  float f = rounded;
  uint32_t w = 0;
  std::memcpy(&w, &f, 4);
  require((w & 0x7f800000U) != 0x7f800000U, "FP32 nonfinite");
  require(!((w & 0x7f800000U) == 0U && (w & 0x7fffffffU) != 0U), "FP32 subnormal");
  require(value == 0.0 || (w & 0x7fffffffU) != 0U, "FP32 zero underflow");
  return w;
}

void validateStructure(const System &s,
                       uint32_t slotOutputCapacity,
                       uint32_t slotWorkspaceCapacity,
                       uint32_t slotScratchCapacity) {
  require(s.m >= 1U && s.m <= HW_MAX_M, "capacity: M out of hardware bounds");
  require(s.n <= HW_MAX_N, "capacity: N out of hardware bounds");
  const uint64_t maxEdges = static_cast<uint64_t>(s.m) * static_cast<uint64_t>(s.n);
  const uint64_t maxU = (static_cast<uint64_t>(s.m) * (static_cast<uint64_t>(s.m) + 1ULL)) >> 1;
  require(s.e <= HW_MAX_E && static_cast<uint64_t>(s.e) <= maxEdges,
          "capacity: E out of bounds");
  require(s.n != 0U || s.e == 0U, "invalid: N==0 with E!=0");
  require(s.bp.size() == 6U * s.m && s.points.size() == s.n &&
              static_cast<uint64_t>(s.u.size()) <= maxU,
          "invalid system dimensions");
  require(std::isfinite(s.lambda), "nonfinite lambda");

  /* Dynamic slot capacity checks BEFORE publishing any descriptor. */
  const uint64_t reqWorkspace = workspaceBytes(s.m);
  if (reqWorkspace > static_cast<uint64_t>(slotWorkspaceCapacity)) {
    throw std::runtime_error(
        "capacity: workspace_bytes(" + std::to_string(s.m) + ")=" +
        std::to_string(reqWorkspace) + " exceeds slot_workspace_capacity=" +
        std::to_string(slotWorkspaceCapacity));
  }
  const uint64_t reqOutputDma = outputDmaBytes(s.m, s.n);
  if (reqOutputDma > static_cast<uint64_t>(slotOutputCapacity)) {
    throw std::runtime_error(
        "capacity: output_dma_bytes=" + std::to_string(reqOutputDma) +
        " exceeds slot_output_capacity=" + std::to_string(slotOutputCapacity));
  }
  const uint64_t reqScratch = scratchBytes(s.n);
  if (reqScratch > static_cast<uint64_t>(slotScratchCapacity)) {
    throw std::runtime_error(
        "capacity: scratch_bytes=" + std::to_string(reqScratch) +
        " exceeds slot_scratch_capacity=" + std::to_string(slotScratchCapacity));
  }

  std::array<unsigned char, HW_MAX_M * HW_MAX_M> seen = {};
  std::vector<unsigned char> diagonal(s.m, 0);
  for (const auto &u : s.u) {
    require(u.row <= u.col && u.col < s.m, "U must be upper block triangular");
    const uint32_t key = u.row * HW_MAX_M + u.col;
    require(!seen[key], "duplicate U block");
    seen[key] = 1;
    if (u.row == u.col) {
      diagonal[u.row] = 1;
    }
  }
  for (unsigned char present : diagonal) {
    require(present != 0, "missing U diagonal block");
  }

  uint32_t edgeCount = 0;
  for (const auto &point : s.points) {
    int previous = -1;
    require(point.edges.size() <= s.m, "point degree exceeds M");
    for (const auto &edge : point.edges) {
      require(edge.pose < s.m && static_cast<int>(edge.pose) > previous,
              "invalid or unsorted point neighbor");
      previous = static_cast<int>(edge.pose);
      ++edgeCount;
    }
  }
  require(edgeCount == s.e, "edge count mismatch");
}

} // namespace

float wordToFloat(uint32_t value) {
  float x = 0.0f;
  static_assert(sizeof(x) == 4, "FP32 required");
  std::memcpy(&x, &value, 4);
  return x;
}

NativePackInfo packNativeInto(const System &s, uint8_t *dst, size_t capacityBytes,
                              uint32_t slotOutputCapacity,
                              uint32_t slotWorkspaceCapacity,
                              uint32_t slotScratchCapacity,
                              NativePackBreakdown *breakdown) {
  const auto begin = Clock::now();
  validateStructure(s, slotOutputCapacity, slotWorkspaceCapacity, slotScratchCapacity);

  double maximum = std::fabs(s.lambda);
  const auto visit = [&maximum](double x) {
    require(std::isfinite(x), "nonfinite FP64");
    maximum = std::max(maximum, std::fabs(x));
  };
  if (s.checkedMaximumValid) {
    require(std::isfinite(s.checkedMaximum) && s.checkedMaximum >= maximum,
            "invalid checked maximum");
    maximum = s.checkedMaximum;
  } else {
    for (double x : s.bp) visit(x);
    for (const auto &u : s.u) {
      for (double x : u.a) visit(x);
    }
    for (const auto &p : s.points) {
      for (double x : p.c) visit(x);
      for (double x : p.bl) visit(x);
      for (const auto &edge : p.edges) {
        for (double x : edge.b) visit(x);
      }
    }
  }
  require(maximum > 0.0, "all-zero system");

  /* Compute exact 64B-aligned section offsets and 16B-aligned point extents. */
  const uint64_t uCount = static_cast<uint64_t>(s.u.size());
  const uint64_t uOffset = PAYLOAD_HEADER_BYTES; /* 256 */
  const uint64_t uBytes = uCount * 160ULL;
  const uint64_t bpOffset = alignUp(uOffset + uBytes, 64ULL);
  const uint64_t bpBytes = static_cast<uint64_t>(s.m) * 24ULL;
  const uint64_t dirOffset = alignUp(bpOffset + bpBytes, 64ULL);
  const uint64_t dirBytes = static_cast<uint64_t>(s.n) * 32ULL;
  const uint64_t ptOffset = alignUp(dirOffset + dirBytes, 64ULL);

  uint64_t ptBytes = 0;
  for (uint32_t pid = 0; pid < s.n; ++pid) {
    const uint32_t deg = static_cast<uint32_t>(s.points[pid].edges.size());
    const uint32_t validBytes = 48U + 76U * deg;
    const uint32_t extentBytes = (validBytes + 15U) & ~15U;
    ptBytes += static_cast<uint64_t>(extentBytes);
  }
  const uint64_t totalPayloadBytes = alignUp(ptOffset + ptBytes, 64ULL);

  require(dst != nullptr, "null destination buffer");
  require(totalPayloadBytes >= MIN_PAYLOAD_BYTES &&
              totalPayloadBytes <= static_cast<uint64_t>(capacityBytes) &&
              (totalPayloadBytes & 3ULL) == 0ULL,
          "capacity: native payload exceeds slot input capacity");
  require(requestShapeValid(s.m, s.n, s.e, static_cast<uint32_t>(uCount),
                            static_cast<uint32_t>(totalPayloadBytes),
                            static_cast<uint32_t>(capacityBytes)),
          "native request shape rejected");

  const int32_t scale = 16 - static_cast<int32_t>(std::floor(std::log2(maximum)));
  const double scaleFactor = std::ldexp(1.0, scale);
  const auto scaled = Clock::now();

  struct RoundingGuard {
    int old;
    RoundingGuard() : old(std::fegetround()) {
      require(old != -1 && std::fesetround(FE_TONEAREST) == 0,
              "cannot set FE_TONEAREST");
    }
    ~RoundingGuard() { std::fesetround(old); }
  } rounding;

  /* 1. Write 256-byte Native Header (zeroing all reserved bytes). */
  std::memset(dst, 0, PAYLOAD_HEADER_BYTES);
  writeU32(dst, 0, PAYLOAD_MAGIC);
  writeU32(dst, 4, PROTOCOL_VERSION);
  writeU32(dst, 8, PAYLOAD_HEADER_BYTES);
  writeU32(dst, 12, PAYLOAD_FORMAT_NATIVE);
  writeU32(dst, 16, s.m);
  writeU32(dst, 20, s.n);
  writeU32(dst, 24, s.e);
  writeU32(dst, 28, static_cast<uint32_t>(uCount));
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
  std::memcpy(&lambdaBits, &s.lambda, sizeof(lambdaBits));
  writeU64(dst, 112, lambdaBits);

  /* 2. Write sorted lower-triangular 160B U records (column-major 6x6). */
  std::vector<const UBlock *> lower(static_cast<size_t>(s.m) * (s.m + 1U) / 2U, nullptr);
  for (const auto &u : s.u) {
    const uint32_t row = u.col;
    const uint32_t col = u.row;
    lower[static_cast<size_t>(row) * (row + 1U) / 2U + col] = &u;
  }
  uint32_t uWritten = 0;
  size_t uPos = static_cast<size_t>(uOffset);
  for (const UBlock *src : lower) {
    if (!src) {
      continue;
    }
    const UBlock &u = *src;
    uint32_t *rec = reinterpret_cast<uint32_t *>(dst + uPos);
    rec[0] = u.col; /* lower-triangular row */
    rec[1] = u.row; /* lower-triangular col */
    if (u.row == u.col) {
      for (size_t k = 0; k < 36; ++k) {
        rec[2 + k] = floatWordPrepared(u.a[k], scale, scaleFactor);
      }
    } else {
      size_t idx = 2;
      for (int c = 0; c < 6; ++c) {
        for (int r = 0; r < 6; ++r) {
          /* Transpose upper block (u.row, u.col) into lower block (u.col, u.row). */
          rec[idx++] = floatWordPrepared(u.a[c + 6 * r], scale, scaleFactor);
        }
      }
    }
    rec[38] = 0U;
    rec[39] = 0U;
    uPos += 160U;
    ++uWritten;
  }
  require(uWritten == uCount, "U record write count mismatch");
  if (bpOffset > uOffset + uBytes) {
    std::memset(dst + uOffset + uBytes, 0, static_cast<size_t>(bpOffset - (uOffset + uBytes)));
  }

  /* 3. Write bp section (6 * M FP32 words). */
  uint32_t *bpOut = reinterpret_cast<uint32_t *>(dst + bpOffset);
  for (size_t i = 0; i < 6U * s.m; ++i) {
    bpOut[i] = floatWordPrepared(s.bp[i], scale, scaleFactor);
  }
  if (dirOffset > bpOffset + bpBytes) {
    std::memset(dst + bpOffset + bpBytes, 0,
                static_cast<size_t>(dirOffset - (bpOffset + bpBytes)));
  }

  /* 4 & 5. Write Directory (32B/point) and Point Data extents (16B aligned). */
  uint64_t relOffset = 0;
  for (uint32_t pid = 0; pid < s.n; ++pid) {
    const Point &p = s.points[pid];
    const uint32_t deg = static_cast<uint32_t>(p.edges.size());
    const uint32_t validBytes = 48U + 76U * deg;
    const uint32_t extentBytes = (validBytes + 15U) & ~15U;

    const size_t dirEntryOff = static_cast<size_t>(dirOffset) + static_cast<size_t>(pid) * 32U;
    writeU32(dst, dirEntryOff + 0, pid);
    writeU32(dst, dirEntryOff + 4, deg);
    writeU64(dst, dirEntryOff + 8, relOffset);
    writeU32(dst, dirEntryOff + 16, validBytes);
    writeU32(dst, dirEntryOff + 20, extentBytes);
    writeU64(dst, dirEntryOff + 24, 0ULL);

    uint8_t *ptDst = dst + static_cast<size_t>(ptOffset + relOffset);
    uint32_t *w = reinterpret_cast<uint32_t *>(ptDst);
    size_t idx = 0;
    for (size_t k = 0; k < 9; ++k) {
      w[idx++] = floatWordPrepared(p.c[k], scale, scaleFactor);
    }
    for (size_t k = 0; k < 3; ++k) {
      w[idx++] = floatWordPrepared(p.bl[k], scale, scaleFactor);
    }
    for (const auto &edge : p.edges) {
      w[idx++] = edge.pose;
      for (size_t k = 0; k < 18; ++k) {
        w[idx++] = floatWordPrepared(edge.b[k], scale, scaleFactor);
      }
    }
    require(idx * 4U == validBytes, "point valid_bytes mismatch");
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

  const auto emitted = Clock::now();
  if (breakdown) {
    breakdown->validateScaleNs =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(scaled - begin).count());
    breakdown->emitNs =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(emitted - scaled).count());
  }

  NativePackInfo info;
  info.m = s.m;
  info.n = s.n;
  info.e = s.e;
  info.u = static_cast<uint32_t>(uCount);
  info.scale = scale;
  info.payloadBytes = static_cast<uint32_t>(totalPayloadBytes);
  return info;
}

double computeResidual(const System &s, const std::vector<double> &x) {
  require(x.size() == 6U * s.m + 3U * s.n, "solution count mismatch");
  for (double v : x) {
    require(std::isfinite(v), "nonfinite candidate");
  }
  std::vector<double> r(x.size(), 0.0), rows(x.size(), 0.0), b = s.bp;
  b.reserve(x.size());
  for (const auto &p : s.points) {
    b.insert(b.end(), p.bl.begin(), p.bl.end());
  }
  for (size_t i = 0; i < r.size(); ++i) {
    r[i] = -b[i];
  }
  for (const auto &u : s.u) {
    for (unsigned a = 0; a < 6; ++a) {
      for (unsigned c = 0; c < 6; ++c) {
        const double v = u.a[a + 6 * c];
        r[6 * u.row + a] += v * x[6 * u.col + c];
        rows[6 * u.row + a] += std::fabs(v);
        if (u.row != u.col) {
          r[6 * u.col + c] += v * x[6 * u.row + a];
          rows[6 * u.col + c] += std::fabs(v);
        }
      }
    }
  }
  for (unsigned i = 0; i < s.n; ++i) {
    const auto &p = s.points[i];
    const unsigned base = 6 * s.m + 3 * i;
    for (unsigned a = 0; a < 3; ++a) {
      for (unsigned c = 0; c < 3; ++c) {
        const double v = p.c[a + 3 * c];
        r[base + a] += v * x[base + c];
        rows[base + a] += std::fabs(v);
      }
    }
    for (const auto &edge : p.edges) {
      for (unsigned a = 0; a < 6; ++a) {
        for (unsigned c = 0; c < 3; ++c) {
          const double v = edge.b[a + 6 * c];
          r[6 * edge.pose + a] += v * x[base + c];
          r[base + c] += v * x[6 * edge.pose + a];
          rows[6 * edge.pose + a] += std::fabs(v);
          rows[base + c] += std::fabs(v);
        }
      }
    }
  }
  double an = 0.0, xn = 0.0, bn = 0.0, rn = 0.0;
  for (size_t i = 0; i < x.size(); ++i) {
    require(std::isfinite(r[i]) && std::isfinite(rows[i]), "residual overflow");
    an = std::max(an, rows[i]);
    xn = std::max(xn, std::fabs(x[i]));
    bn = std::max(bn, std::fabs(b[i]));
    rn = std::max(rn, std::fabs(r[i]));
  }
  const double denom = an * xn + bn;
  require(std::isfinite(denom) && denom > 0.0, "degenerate residual denominator");
  return rn / denom;
}

} // namespace ba_v9
} // namespace g2o
