// Optional, lossless capture of one damped pure-visual 6x3 Schur solve.
// Enabled only when ORB_BA_FPGA_CAPTURE_DIR points at an existing directory.
#ifndef G2O_BA_FPGA_CAPTURE_H
#define G2O_BA_FPGA_CAPTURE_H

#include <atomic>
#include <cmath>
#include <exception>
#include <iomanip>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <sys/stat.h>
#include <ctime>
#include <unistd.h>
#include <vector>

#include "optimizable_graph.h"
#include "sparse_block_matrix.h"
#include "ba_capture_context.h"

namespace g2o {
namespace ba_fpga_capture {

struct Ticket {
  bool enabled;
  bool valid;
  uint64_t sequence;
  std::string stem;
  Context provenance;
  Ticket() : enabled(false), valid(false), sequence(0) {}
};

class CrcWriter {
 public:
  explicit CrcWriter(const std::string& path)
      : stream_(path.c_str(), std::ios::binary | std::ios::trunc), crc_(0xFFFFFFFFu), path_(path), complete_(false) {}
  ~CrcWriter() {
    if (!complete_) { stream_.close(); std::remove(path_.c_str()); }
  }
  bool good() const { return stream_.is_open() && stream_.good(); }
  bool raw(const void* data, size_t size) {
    if (!good()) return false;
    const unsigned char* p = static_cast<const unsigned char*>(data);
    stream_.write(reinterpret_cast<const char*>(p), static_cast<std::streamsize>(size));
    if (!stream_.good()) return false;
    for (size_t i = 0; i < size; ++i) {
      crc_ ^= p[i];
      for (int bit = 0; bit < 8; ++bit)
        crc_ = (crc_ >> 1) ^ (0xEDB88320u & (0u - (crc_ & 1u)));
    }
    return true;
  }
  bool u32(uint32_t value) {
    unsigned char b[4];
    for (int i = 0; i < 4; ++i) b[i] = static_cast<unsigned char>(value >> (8 * i));
    return raw(b, sizeof(b));
  }
  bool u64(uint64_t value) {
    unsigned char b[8];
    for (int i = 0; i < 8; ++i) b[i] = static_cast<unsigned char>(value >> (8 * i));
    return raw(b, sizeof(b));
  }
  bool f64(double value) {
    uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value), "capture requires IEEE-754 binary64 storage");
    std::memcpy(&bits, &value, sizeof(bits));
    return u64(bits);
  }
  bool finish() {
    if (!good()) return false;
    const uint32_t value = crc_ ^ 0xFFFFFFFFu;
    unsigned char b[4];
    for (int i = 0; i < 4; ++i) b[i] = static_cast<unsigned char>(value >> (8 * i));
    stream_.write(reinterpret_cast<const char*>(b), sizeof(b));
    stream_.close();
    complete_ = !stream_.fail();
    return complete_;
  }
 private:
  std::ofstream stream_;
  uint32_t crc_;
  std::string path_;
  bool complete_;
};

inline bool ensureDirectory(const std::string& path) {
  if (path.empty()) return false;
  if (::mkdir(path.c_str(), 0755) == 0) return true;
  struct stat info;
  return errno == EEXIST && ::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

inline bool writeMagic(CrcWriter& w, const char (&magic)[9]) {
  return w.raw(magic, 8);
}

template <class PoseMatrix, class PointMatrix, class CrossMatrix>
Ticket writeInputImpl(const SparseBlockMatrix<PoseMatrix>& U,
                  const SparseBlockMatrix<PointMatrix>& C,
                  const SparseBlockMatrix<CrossMatrix>& B,
                  const double* rhs,
                  const std::vector<OptimizableGraph::Vertex*>& mapping,
                  int poseBlocks, int pointBlocks, double lambda, const void* optimizer) {
  Ticket ticket;
  const char* env = std::getenv("ORB_BA_FPGA_CAPTURE_DIR");
  if (!env || !*env || !eligible(optimizer)) return ticket;
#ifdef G2O_USE_SCHUR_FPGA
  static const bool warned = []() -> bool {
    std::cerr << "[ba-fpga-capture] disabled: rebuild with ORB_SLAM3_SCHUR_FPGA=OFF for a CPU reference\n";
    return true;
  }();
  (void)warned;
  return ticket;
#endif
  ticket.enabled = true;
  ticket.provenance = context();
  ticket.sequence = nextCaptureSequence();
  static const uint64_t maxCaptures = []() -> uint64_t {
    const char* limit = std::getenv("ORB_BA_FPGA_CAPTURE_MAX");
    if (!limit || !*limit) return 8;
    char* end = 0;
    errno = 0;
    const unsigned long long parsed = std::strtoull(limit, &end, 10);
    if (*limit < '0' || *limit > '9' || errno == ERANGE || !end || *end != '\0') {
      std::cerr << "[ba-fpga-capture] invalid MAX; using default 8\n";
      return 8;
    }
    return static_cast<uint64_t>(parsed);
  }();
  if (maxCaptures != 0 && ticket.sequence >= maxCaptures) {
    ticket.enabled = false;
    return ticket;
  }
  ticket.stem = std::string(env);
  if (ticket.stem[ticket.stem.size() - 1] != '/') ticket.stem += '/';
  if (!ensureDirectory(std::string(env))) {
    std::cerr << "[ba-fpga-capture] cannot create/access directory: " << env << '\n';
    return ticket;
  }
  char suffix[64];
  static const uint64_t runId = static_cast<uint64_t>(std::time(0)) * 1000000ull + static_cast<uint64_t>(::getpid());
  std::snprintf(suffix, sizeof(suffix), "run_%llu_trial_%08llu",
                static_cast<unsigned long long>(runId), static_cast<unsigned long long>(ticket.sequence));
  ticket.stem += suffix;
  ticket.valid = false;

  if (!rhs || poseBlocks < 1 || pointBlocks < 0 || U.blockCols().size() != static_cast<size_t>(poseBlocks) ||
      C.blockCols().size() != static_cast<size_t>(pointBlocks) || B.blockCols().size() != static_cast<size_t>(pointBlocks)) {
    std::cerr << "[ba-fpga-capture] unsupported block counts; skipping capture\n";
    return ticket;
  }

  std::vector<int32_t> poseIds(static_cast<size_t>(poseBlocks), -1);
  std::vector<int32_t> pointIds(static_cast<size_t>(pointBlocks), -1);
  for (size_t i = 0; i < mapping.size(); ++i) {
    OptimizableGraph::Vertex* v = mapping[i];
    if (!v) {
      std::cerr << "[ba-fpga-capture] null vertex mapping; skipping\n";
      return ticket;
    }
    const int dim = v->dimension();
    const int col = v->colInHessian();
    if (!v->marginalized()) {
      if (dim != 6 || col < 0 || col % 6 || col / 6 >= poseBlocks) {
        std::cerr << "[ba-fpga-capture] non-6D pose variable; skipping capture\n";
        return ticket;
      }
      if (poseIds[static_cast<size_t>(col / 6)] != -1) {
        std::cerr << "[ba-fpga-capture] duplicate pose mapping; skipping\n";
        return ticket;
      }
      poseIds[static_cast<size_t>(col / 6)] = static_cast<int32_t>(v->id());
    } else {
      if (dim != 3 || col < 0 || col % 3 || col / 3 >= pointBlocks) {
        std::cerr << "[ba-fpga-capture] non-3D marginalized variable; skipping capture\n";
        return ticket;
      }
      if (pointIds[static_cast<size_t>(col / 3)] != -1) {
        std::cerr << "[ba-fpga-capture] duplicate point mapping; skipping\n";
        return ticket;
      }
      pointIds[static_cast<size_t>(col / 3)] = static_cast<int32_t>(v->id());
    }
  }
  for (size_t i = 0; i < poseIds.size(); ++i) if (poseIds[i] < 0) {
    std::cerr << "[ba-fpga-capture] incomplete/negative pose ID mapping; skipping\n";
    return ticket;
  }
  for (size_t i = 0; i < pointIds.size(); ++i) if (pointIds[i] < 0) {
    std::cerr << "[ba-fpga-capture] incomplete/negative point ID mapping; skipping\n";
    return ticket;
  }

  uint64_t E = 0;
  for (size_t p = 0; p < B.blockCols().size(); ++p) E += B.blockCols()[p].size();
  if (E > 0xFFFFFFFFu || U.nonZeroBlocks() > 0xFFFFFFFFu) return ticket;
  const std::string path = ticket.stem + ".input.baf64";
  const std::string tempPath = path + ".tmp";
  CrcWriter w(tempPath);
  bool ok = w.good();
  ok = ok && writeMagic(w, "BAFP64I\0");
  ok = ok && w.u32(1) && w.u32(0x01020304u) && w.u64(ticket.sequence);
  ok = ok && w.u32(static_cast<uint32_t>(poseBlocks)) && w.u32(static_cast<uint32_t>(pointBlocks));
  ok = ok && w.u32(static_cast<uint32_t>(E)) && w.u32(static_cast<uint32_t>(U.nonZeroBlocks()));
  ok = ok && w.f64(lambda) && w.u32(static_cast<uint32_t>(poseBlocks * 6)) && w.u32(static_cast<uint32_t>(pointBlocks * 3));
  for (size_t i = 0; ok && i < poseIds.size(); ++i) ok = w.u32(static_cast<uint32_t>(poseIds[i]));
  for (size_t i = 0; ok && i < pointIds.size(); ++i) ok = w.u32(static_cast<uint32_t>(pointIds[i]));
  for (int i = 0; ok && i < poseBlocks * 6; ++i) ok = w.f64(rhs[i]);

  // U is stored in g2o's upper block triangle. Values are serialized column-major.
  for (size_t col = 0; ok && col < U.blockCols().size(); ++col) {
    const typename SparseBlockMatrix<PoseMatrix>::IntBlockMap& blocks = U.blockCols()[col];
    for (typename SparseBlockMatrix<PoseMatrix>::IntBlockMap::const_iterator it = blocks.begin(); ok && it != blocks.end(); ++it) {
      const int row = it->first;
      const PoseMatrix* block = it->second;
      if (!block || row < 0 || row > static_cast<int>(col) || block->rows() != 6 || block->cols() != 6) return ticket;
      ok = w.u32(static_cast<uint32_t>(row)) && w.u32(static_cast<uint32_t>(col));
      for (int c = 0; ok && c < 6; ++c) for (int r = 0; ok && r < 6; ++r) ok = w.f64((*block)(r, c));
    }
  }

  for (int point = 0; ok && point < pointBlocks; ++point) {
    const typename SparseBlockMatrix<PointMatrix>::IntBlockMap& cBlocks = C.blockCols()[static_cast<size_t>(point)];
    if (cBlocks.size() != 1 || cBlocks.begin()->first != point || !cBlocks.begin()->second ||
        cBlocks.begin()->second->rows() != 3 || cBlocks.begin()->second->cols() != 3) return ticket;
    const PointMatrix* cBlock = cBlocks.begin()->second;
    ok = w.u32(static_cast<uint32_t>(B.blockCols()[static_cast<size_t>(point)].size()));
    for (int c = 0; ok && c < 3; ++c) for (int r = 0; ok && r < 3; ++r) ok = w.f64((*cBlock)(r, c));
    const int rhsBase = poseBlocks * 6 + point * 3;
    for (int r = 0; ok && r < 3; ++r) ok = w.f64(rhs[rhsBase + r]);
    const typename SparseBlockMatrix<CrossMatrix>::IntBlockMap& bBlocks = B.blockCols()[static_cast<size_t>(point)];
    for (typename SparseBlockMatrix<CrossMatrix>::IntBlockMap::const_iterator it = bBlocks.begin(); ok && it != bBlocks.end(); ++it) {
      const int pose = it->first;
      const CrossMatrix* bBlock = it->second;
      if (!bBlock || pose < 0 || pose >= poseBlocks || bBlock->rows() != 6 || bBlock->cols() != 3) return ticket;
      ok = w.u32(static_cast<uint32_t>(pose));
      for (int c = 0; ok && c < 3; ++c) for (int r = 0; ok && r < 6; ++r) ok = w.f64((*bBlock)(r, c));
    }
  }
  if (!ok || !w.finish() || std::rename(tempPath.c_str(), path.c_str()) != 0) {
    std::cerr << "[ba-fpga-capture] failed writing " << path << '\n';
    std::remove(tempPath.c_str());
    return ticket;
  }
  ticket.valid = true;
  // Extra provenance is a sidecar; .baf64 v1 bytes stay unchanged.
  std::ofstream meta((ticket.stem + ".meta.json").c_str());
  meta << std::setprecision(17)
       << "{\"schema\":\"orb_visual_local_ba_capture_v1\",\"scope\":\""
       << "pure_visual_" << scopeName(ticket.provenance.sensor)
       << "\",\"sensor\":\"" << sensorName(ticket.provenance.sensor) << "\","
       << "\"sequence\":" << ticket.sequence << ",\"ba_call\":" << ticket.provenance.baCall
       << ",\"keyframe_id\":" << ticket.provenance.keyframe
       << ",\"keyframe_timestamp\":" << ticket.provenance.timestamp
       << ",\"iteration\":" << ticket.provenance.iteration << ",\"trial\":" << ticket.provenance.trial
       << ",\"lambda\":" << lambda << ",\"M\":" << poseBlocks << ",\"N\":" << pointBlocks
       << ",\"E\":" << E << ",\"over_capacity\":"
       << ((poseBlocks > 64 || pointBlocks > 4096 || E > 32768) ? "true" : "false") << "}\n";
  meta.close();
  if (meta.fail()) std::cerr << "[ba-fpga-capture] failed writing provenance " << ticket.stem << '\n';
  std::cerr << "[ba-fpga-capture] input scope="
            << scopeName(ticket.provenance.sensor)
            << " seq=" << ticket.sequence
            << " ba=" << ticket.provenance.baCall << " kf=" << ticket.provenance.keyframe
            << " iteration=" << ticket.provenance.iteration << " trial=" << ticket.provenance.trial
            << " M=" << poseBlocks << " N=" << pointBlocks << " E=" << E << '\n';
  return ticket;
}

template <class PoseMatrix, class PointMatrix, class CrossMatrix>
Ticket writeInput(const SparseBlockMatrix<PoseMatrix>& U,
                  const SparseBlockMatrix<PointMatrix>& C,
                  const SparseBlockMatrix<CrossMatrix>& B, const double* rhs,
                  const std::vector<OptimizableGraph::Vertex*>& mapping,
                  int poseBlocks, int pointBlocks, double lambda, const void* optimizer) {
  try {
    return writeInputImpl(U, C, B, rhs, mapping, poseBlocks, pointBlocks, lambda, optimizer);
  } catch (const std::exception& e) {
    std::cerr << "[ba-fpga-capture] input exception (CPU solve continues): " << e.what() << '\n';
  } catch (...) {
    std::cerr << "[ba-fpga-capture] input exception (CPU solve continues)\n";
  }
  return Ticket();
}

inline bool writeSolutionImpl(const Ticket& ticket, bool solved, const double* x, int count) {
  if (!ticket.enabled || !ticket.valid) return true;
  if (solved) {
    if (!x || count <= 0) solved = false;
    for (int i = 0; solved && i < count; ++i) if (!std::isfinite(x[i])) solved = false;
    if (!solved) std::cerr << "[ba-fpga-capture] invalid/nonfinite CPU solution; recording status=0\n";
  }
  const std::string path = ticket.stem + ".solution.baf64";
  const std::string tempPath = path + ".tmp";
  CrcWriter w(tempPath);
  bool ok = w.good() && writeMagic(w, "BAFP64O\0");
  ok = ok && w.u32(1) && w.u32(0x01020304u) && w.u64(ticket.sequence);
  ok = ok && w.u32(solved ? 1u : 0u) && w.u32(solved ? static_cast<uint32_t>(count) : 0u);
  for (int i = 0; solved && ok && i < count; ++i) ok = w.f64(x[i]);
  if (!ok || !w.finish() || std::rename(tempPath.c_str(), path.c_str()) != 0) {
    std::cerr << "[ba-fpga-capture] failed writing " << path << '\n';
    std::remove(tempPath.c_str());
    return false;
  }
  std::cerr << "[ba-fpga-capture] solution seq=" << ticket.sequence << " cpu_ok=" << solved
            << " count=" << (solved ? count : 0) << '\n';
  return true;
}

inline bool writeSolution(const Ticket& ticket, bool solved, const double* x, int count) {
  try { return writeSolutionImpl(ticket, solved, x, count); }
  catch (const std::exception& e) {
    std::cerr << "[ba-fpga-capture] solution exception (CPU result unchanged): " << e.what() << '\n';
  } catch (...) {
    std::cerr << "[ba-fpga-capture] solution exception (CPU result unchanged)\n";
  }
  return false;
}

} // namespace ba_fpga_capture
} // namespace g2o

#endif
