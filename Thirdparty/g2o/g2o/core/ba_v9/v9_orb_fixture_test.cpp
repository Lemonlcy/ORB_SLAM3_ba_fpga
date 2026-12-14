#include "v9_native_packer.h"
#include "v9_transport.h"
#include "../ba_v2/core.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

uint64_t readDriverIrqCount() {
  std::ifstream f("/proc/interrupts");
  std::string line;
  while (std::getline(f, line)) {
    if (line.find("ba_v8") != std::string::npos) {
      std::istringstream iss(line);
      std::string tok;
      iss >> tok; /* irq number with colon */
      uint64_t sum = 0;
      while (iss >> tok) {
        char *end = nullptr;
        unsigned long long v = std::strtoull(tok.c_str(), &end, 10);
        if (end && *end == '\0') {
          sum += static_cast<uint64_t>(v);
        } else {
          break;
        }
      }
      return sum;
    }
  }
  return 0;
}

g2o::ba_v9::System convertSystem(const g2o::ba_v2::System &src) {
  g2o::ba_v9::System dst;
  dst.m = src.m;
  dst.n = src.n;
  dst.e = src.e;
  dst.lambda = src.lambda;
  dst.bp = src.bp;
  dst.u.reserve(src.u.size());
  for (const auto &ub : src.u) {
    g2o::ba_v9::UBlock b;
    b.row = ub.row;
    b.col = ub.col;
    b.a = ub.a;
    dst.u.push_back(b);
  }
  dst.points.resize(src.points.size());
  for (size_t i = 0; i < src.points.size(); ++i) {
    dst.points[i].c = src.points[i].c;
    dst.points[i].bl = src.points[i].bl;
    dst.points[i].edges.reserve(src.points[i].edges.size());
    for (const auto &e : src.points[i].edges) {
      g2o::ba_v9::Edge ne;
      ne.pose = e.pose;
      ne.b = e.b;
      dst.points[i].edges.push_back(ne);
    }
  }
  return dst;
}

bool testCapacityBoundary() {
  using namespace g2o::ba_v9;
  if (workspaceBytes(42U) != 131040ULL || workspaceBytes(42U) > SLOT_WORKSPACE_CAPACITY) {
    std::cerr << "FAIL: M=42 workspace formula mismatch\n";
    return false;
  }
  if (workspaceBytes(43U) != 137256ULL || workspaceBytes(43U) <= SLOT_WORKSPACE_CAPACITY) {
    std::cerr << "FAIL: M=43 workspace formula mismatch\n";
    return false;
  }
  /* Construct minimal M=43 system and verify packNativeInto rejects it BEFORE submit. */
  System s;
  s.m = 43U;
  s.n = 0U;
  s.e = 0U;
  s.lambda = 1.0;
  s.bp.assign(6U * s.m, 1.0);
  for (uint32_t i = 0; i < s.m; ++i) {
    UBlock ub;
    ub.row = i;
    ub.col = i;
    ub.a.fill(0.0);
    for (int d = 0; d < 6; ++d) {
      ub.a[d * 7] = 10.0;
    }
    s.u.push_back(ub);
  }
  std::vector<uint8_t> buf(SLOT_INPUT_CAPACITY, 0);
  bool rejected = false;
  try {
    packNativeInto(s, buf.data(), buf.size());
  } catch (const std::exception &e) {
    rejected = true;
    std::cout << "M43_PREFLIGHT_REJECT_PASS reason=\"" << e.what() << "\"\n";
  }
  if (!rejected) {
    std::cerr << "FAIL: M=43 was NOT rejected by packNativeInto\n";
    return false;
  }
  return true;
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "Usage:\n"
              << "  " << argv[0] << " --check-capacity\n"
              << "  " << argv[0] << " <input.baf64> [solution.baf64] [device=/dev/ba_v8_0]\n";
    return 2;
  }
  if (std::strcmp(argv[1], "--check-capacity") == 0) {
    return testCapacityBoundary() ? 0 : 1;
  }

  const std::string inputPath = argv[1];
  const std::string solPath = (argc >= 3 && argv[2][0] != '\0') ? argv[2] : "";
  const std::string devPath = (argc >= 4 && argv[3][0] != '\0') ? argv[3] : "/dev/ba_v8_0";

  try {
    if (!testCapacityBoundary()) {
      return 1;
    }

    const uint64_t seq = g2o::ba_v2::captureSequence(inputPath);
    const g2o::ba_v2::System v2Sys = g2o::ba_v2::loadCapture(inputPath);
    const g2o::ba_v9::System sys = convertSystem(v2Sys);
    std::vector<double> refSol;
    if (!solPath.empty()) {
      refSol = g2o::ba_v2::loadSolution(solPath, seq, 6U * sys.m + 3U * sys.n);
    }

    g2o::ba_v9::V9Session session(devPath);
    g2o::ba_v9::IocInfo beforeInfo = {}, afterInfo = {};
    if (!session.queryInfo(beforeInfo)) {
      throw std::runtime_error("queryInfo before failed");
    }
    const uint64_t irqBefore = readDriverIrqCount();

    g2o::ba_v9::V9SubmitOptions opts;
    opts.timeoutMs = 30000U;
    const g2o::ba_v9::V9SubmitResult res = session.execute(sys, opts);

    if (!session.queryInfo(afterInfo)) {
      throw std::runtime_error("queryInfo after failed");
    }
    const uint64_t irqAfter = readDriverIrqCount();

    const double resid = g2o::ba_v9::computeResidual(sys, res.x);
    double maxAbs = 0.0, maxRel = 0.0;
    if (!refSol.empty()) {
      for (size_t i = 0; i < refSol.size(); ++i) {
        const double absd = std::fabs(res.x[i] - refSol[i]);
        const double rel = absd / std::max(std::fabs(refSol[i]), 1e-12);
        if (absd > maxAbs) maxAbs = absd;
        if (rel > maxRel) maxRel = rel;
      }
    }

    const uint32_t cmdDelta = afterInfo.cmd_prod - beforeInfo.cmd_prod;
    const uint32_t cplDelta = afterInfo.cpl_prod - beforeInfo.cpl_prod;
    const uint64_t irqDelta = irqAfter - irqBefore;
    const bool drained = (afterInfo.cmd_prod == afterInfo.cmd_cons) &&
                         (afterInfo.cpl_prod == afterInfo.cpl_cons);
    const bool fatalZero = (afterInfo.first_fatal == 0U && afterInfo.live_fatal == 0U);

    std::cout << std::fixed << std::setprecision(3)
              << "fixture=" << inputPath
              << " M=" << sys.m << " N=" << sys.n << " E=" << sys.e << " U=" << sys.u.size()
              << " payload_bytes=" << res.packInfo.payloadBytes
              << " scale=" << res.packInfo.scale
              << " pack_ms=" << res.packMs
              << " ioctl_ms=" << res.ioctlMs
              << " pl_frontend_us=" << (res.perfCycles[g2o::ba_v9::PERF_FRONTEND] / 100.0)
              << " pl_pose_us=" << (res.perfCycles[g2o::ba_v9::PERF_POSE] / 100.0)
              << " pl_back_us=" << (res.perfCycles[g2o::ba_v9::PERF_BACK] / 100.0)
              << " pl_backend_us=" << (res.perfCycles[g2o::ba_v9::PERF_BACKEND] / 100.0)
              << " cmd_delta=" << cmdDelta
              << " cpl_delta=" << cplDelta
              << " irq_delta=" << irqDelta
              << " drained=" << (drained ? 1 : 0)
              << " fatal=" << afterInfo.first_fatal << "/" << afterInfo.live_fatal
              << std::scientific << std::setprecision(6)
              << " residual=" << resid;
    if (!refSol.empty()) {
      std::cout << " max_abs_vs_fp64=" << maxAbs << " max_rel_vs_fp64=" << maxRel;
    }
    std::cout << '\n';

    if (cmdDelta != 1U || cplDelta != 1U || irqDelta < 1U || !drained || !fatalZero) {
      std::cerr << "V9_ORB_FIXTURE_FAIL: queue/irq/fatal invariant violated\n";
      return 1;
    }
    std::cout << "V9_ORB_FIXTURE_PASS\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "V9_ORB_FIXTURE_FAIL: " << e.what() << '\n';
    return 1;
  }
}
