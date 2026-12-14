#include "ba_capture_context.h"
#include <atomic>
#include <cstdlib>
#include <cstring>

namespace g2o { namespace ba_fpga_capture {
Context& context() { static thread_local Context value; return value; }
bool requested() {
  const char* dir = std::getenv("ORB_BA_FPGA_CAPTURE_DIR");
  return dir && *dir;
}
static bool instrumentationRequested() {
  if (requested()) return true;
#ifdef G2O_BA_V9_FPGA
  {
    const char* v9Mode = std::getenv("ORB_BA_V9_MODE");
    if (v9Mode && *v9Mode && std::strcmp(v9Mode, "off") != 0) return true;
  }
#endif
#ifdef G2O_BA_V2_FPGA
  const char* mode = std::getenv("ORB_BA_V2_MODE");
  return mode && *mode && std::strcmp(mode, "off") != 0;
#else
  return false;
#endif
}
uint64_t nextCaptureSequence() {
  static std::atomic<uint64_t> sequence(0);
  return sequence.fetch_add(1, std::memory_order_relaxed);
}
uint64_t nextLinearizationSequence() {
  static std::atomic<uint64_t> sequence(1);
  return sequence.fetch_add(1, std::memory_order_relaxed);
}
ScopedContext::ScopedContext() : previous_(context()) {}
ScopedContext::~ScopedContext() { context() = previous_; }
VisualCallerScope::VisualCallerScope(VisualSensor sensor) {
  context() = Context();
  context().visualCaller = (sensor == Stereo || sensor == Rgbd || sensor == Monocular) && instrumentationRequested();
  context().sensor = context().visualCaller ? sensor : Unsupported;
}
LocalBaScope::LocalBaScope(uint64_t keyframe, double timestamp) {
  const bool allow = context().visualCaller && instrumentationRequested();
  const VisualSensor sensor = context().sensor;
  context() = Context();
  if (allow) {
    static std::atomic<uint64_t> calls(0);
    context().visualCaller = context().localBa = true;
    context().sensor = sensor;
    context().baCall = calls.fetch_add(1, std::memory_order_relaxed);
    context().keyframe = keyframe;
    context().timestamp = timestamp;
  }
}
LmTrialScope::LmTrialScope(const void* optimizer, int iteration, int trial, double lambda,
                           uint64_t linearizationId) {
  context().lmTrial = context().localBa && context().visualCaller;
  context().optimizer = optimizer;
  context().iteration = iteration;
  context().trial = trial;
  context().lambda = lambda;
  context().linearizationId = linearizationId;
}
} }
