#ifndef G2O_BA_V2_BACKEND_H
#define G2O_BA_V2_BACKEND_H
#include "../ba_capture_context.h"
#include "../sparse_block_matrix.h"
#include "core.h"
#include <algorithm>
#include <chrono>
#include <iostream>
namespace g2o {
namespace ba_v2 {
struct Attempt {
  bool commit = false, shadow = false;
  std::vector<double> x;
  double normalizedResidual = 0;
  int scale = 0;
  uint32_t job = 0;
  std::string reason;
};
bool requested() noexcept;
bool fpgaOnly() noexcept;
Attempt runBackend(const System &system, const std::function<bool()> &cancelled,
                   bool requireCpuReference, double adapterMs = 0);
void compareShadow(const Attempt &attempt, const double *cpu, int count, bool solved) noexcept;
template <class Pose, class Landmark, class Cross, class Mapping>
Attempt tryBackend(const SparseBlockMatrix<Pose> &u, const SparseBlockMatrix<Landmark> &c,
                   const SparseBlockMatrix<Cross> &b, const double *rhs, const Mapping &mapping,
                   int poses, int points, const void *optimizer,
                   const std::function<bool()> &cancelled) {
  Attempt failed;
  if (!requested() || !ba_fpga_capture::eligible(optimizer))
    return failed;
  try {
    const auto adapterStart = std::chrono::steady_clock::now();
    if (poses < 1 || poses > 64 || points < 0 || points > 4096)
      throw std::runtime_error("capacity: M/N");
    if (u.blockCols().size() != size_t(poses) || c.blockCols().size() != size_t(points) ||
        b.blockCols().size() != size_t(points) || !rhs)
      throw std::runtime_error("invalid sparse dimensions");
    static thread_local std::vector<unsigned char> poseMap, pointMap;
    poseMap.assign(poses, 0);
    pointMap.assign(points, 0);
    for (auto v : mapping) {
      if (!v)
        throw std::runtime_error("null vertex");
      int dim = v->dimension(), col = v->colInHessian();
      if (v->marginalized()) {
        if (dim != 3 || col < 0 || col % 3 || col / 3 >= points || pointMap[col / 3])
          throw std::runtime_error("landmark mapping");
        pointMap[col / 3] = true;
      } else {
        if (dim != 6 || col < 0 || col % 6 || col / 6 >= poses || poseMap[col / 6])
          throw std::runtime_error("pose mapping");
        poseMap[col / 6] = true;
      }
    }
    if (std::find(poseMap.begin(), poseMap.end(), false) != poseMap.end() ||
        std::find(pointMap.begin(), pointMap.end(), false) != pointMap.end())
      throw std::runtime_error("incomplete mapping");
    // One optimizer thread owns this call synchronously.  Reuse container
    // capacity across LM trials but overwrite all dimensions, values and edge
    // lists, so a changed Local BA topology is handled normally.
    static thread_local System s;
    s.m = poses;
    s.n = points;
    s.e = 0;
    s.lambda = ba_fpga_capture::context().lambda;
    s.checkedMaximum = std::fabs(s.lambda);
    s.checkedMaximumValid = false;
    const auto checked = [](double value) {
      if (!std::isfinite(value)) throw std::runtime_error("nonfinite sparse system");
      s.checkedMaximum=std::max(s.checkedMaximum,std::fabs(value));
      return value;
    };
    s.bp.resize(6 * poses);
    for (int i=0;i<6*poses;++i) s.bp[i]=checked(rhs[i]);
    size_t uBlocks = 0;
    for (int col = 0; col < poses; ++col)
      uBlocks += u.blockCols()[col].size();
    s.u.clear();
    s.u.reserve(uBlocks);
    s.points.resize(points);
    for (int col = 0; col < poses; ++col)
      for (const auto &entry : u.blockCols()[col]) {
        const auto *mat = entry.second;
        if (!mat || mat->rows() != 6 || mat->cols() != 6 || entry.first < 0 || entry.first > col)
          throw std::runtime_error("U block dimensions");
        UBlock block;
        block.row = entry.first;
        block.col = col;
        for (int j = 0; j < 6; ++j)
          for (int i = 0; i < 6; ++i)
            block.a[i + 6 * j] = checked((*mat)(i, j));
        s.u.push_back(block);
      }
    for (int point = 0; point < points; ++point) {
      const auto &diag = c.blockCols()[point];
      if (diag.size() != 1 || diag.begin()->first != point || !diag.begin()->second ||
          diag.begin()->second->rows() != 3 || diag.begin()->second->cols() != 3)
        throw std::runtime_error("C is not 3x3 block diagonal");
      Point &p = s.points[point];
      p.edges.clear();
      p.edges.reserve(b.blockCols()[point].size());
      for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
          p.c[i + 3 * j] = checked((*diag.begin()->second)(i, j));
      for (int i = 0; i < 3; ++i)
        p.bl[i] = checked(rhs[6 * poses + 3 * point + i]);
      for (const auto &entry : b.blockCols()[point]) {
        const auto *mat = entry.second;
        if (!mat || mat->rows() != 6 || mat->cols() != 3 || entry.first < 0 || entry.first >= poses)
          throw std::runtime_error("B dimensions");
        Edge edge;
        edge.pose = entry.first;
        for (int j = 0; j < 3; ++j)
          for (int i = 0; i < 6; ++i)
            edge.b[i + 6 * j] = checked((*mat)(i, j));
        p.edges.push_back(edge);
        if (++s.e > 32768)
          throw std::runtime_error("capacity: E");
      }
    }
    s.checkedMaximumValid = true;
    const double adapterMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - adapterStart).count();
    return runBackend(s, cancelled, ba_fpga_capture::requested(), adapterMs);
  } catch (const std::exception &e) {
    failed.reason = e.what();
    std::cerr << (fpgaOnly() ? "[ba-v2] FPGA_ONLY_ERROR: " : "[ba-v2] CPU fallback: ") << failed.reason << '\n';
  } catch (...) {
    failed.reason = "adapter exception";
    std::cerr << (fpgaOnly() ? "[ba-v2] FPGA_ONLY_ERROR: adapter exception\n" : "[ba-v2] CPU fallback: adapter exception\n");
  }
  return failed;
}
} // namespace ba_v2
} // namespace g2o
#endif
