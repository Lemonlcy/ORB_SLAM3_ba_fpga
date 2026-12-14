#ifndef G2O_BA_V9_BACKEND_H
#define G2O_BA_V9_BACKEND_H

#include "../ba_capture_context.h"
#include "../optimizable_graph.h"
#include "../sparse_block_matrix.h"
#include "v9_native_packer.h"
#include <Eigen/Core>
#include <functional>
#include <string>
#include <vector>

namespace g2o {
namespace ba_v9 {

typedef Eigen::Matrix<double, 6, 6> PoseMatrix6;
typedef Eigen::Matrix<double, 3, 3> LandmarkMatrix3;
typedef Eigen::Matrix<double, 6, 3> CrossMatrix63;

struct Attempt {
  bool commit = false;
  bool shadow = false;
  bool allowCpuFallback = false;
  std::vector<double> x;
  double normalizedResidual = 0.0;
  int32_t scale = 0;
  uint32_t job = 0;
  std::string reason;
};

/* True when ORB_BA_V9_MODE is explicitly set to a non-"off" mode ("v9" or "shadow"). */
bool requested() noexcept;

/* True when ORB_BA_V9_MODE is "v9" and ORB_BA_V9_ON_ERROR is NOT "cpu_fallback". */
bool disallowCpuFallback() noexcept;

/* Out-of-line fused -O3 adapter + zero-copy direct Native256B packer + V9 submit
 * for pure-visual BlockSolver_6_3 Local BA. Keeps all hot loops out of Optimizer.cc
 * (which may be compiled at -O1 -fno-inline under ORB_SLAM3_LOW_MEMORY_BUILD).
 */
Attempt tryBackend63(const SparseBlockMatrix<PoseMatrix6> &u,
                     const SparseBlockMatrix<LandmarkMatrix3> &c,
                     const SparseBlockMatrix<CrossMatrix63> &b,
                     const double *rhs,
                     const std::vector<OptimizableGraph::Vertex *> &mapping,
                     int poses, int points, const void *optimizer,
                     const std::function<bool()> &cancelled);

/* Direct overload for BlockSolver_6_3 -> calls -O3 out-of-line tryBackend63. */
inline Attempt tryBackend(const SparseBlockMatrix<PoseMatrix6> &u,
                          const SparseBlockMatrix<LandmarkMatrix3> &c,
                          const SparseBlockMatrix<CrossMatrix63> &b,
                          const double *rhs,
                          const std::vector<OptimizableGraph::Vertex *> &mapping,
                          int poses, int points, const void *optimizer,
                          const std::function<bool()> &cancelled) {
  return tryBackend63(u, c, b, rhs, mapping, poses, points, optimizer, cancelled);
}

/* Fallback template for non-6x3 BlockSolver instantiations (never eligible for V9). */
template <class Pose, class Landmark, class Cross, class Mapping>
inline Attempt tryBackend(const SparseBlockMatrix<Pose> &,
                          const SparseBlockMatrix<Landmark> &,
                          const SparseBlockMatrix<Cross> &,
                          const double *, const Mapping &,
                          int, int, const void *,
                          const std::function<bool()> &) {
  return Attempt();
}

void compareShadow(const Attempt &attempt, const double *cpu, int count, bool solved) noexcept;

} // namespace ba_v9
} // namespace g2o

#endif
