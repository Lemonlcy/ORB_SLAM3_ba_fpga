// Capture provenance shared by libORB_SLAM3 and libg2o (C++11).
#ifndef G2O_BA_CAPTURE_CONTEXT_H
#define G2O_BA_CAPTURE_CONTEXT_H

#include <cstdint>

namespace g2o { namespace ba_fpga_capture {

enum VisualSensor { Unsupported = 0, Stereo = 1, Rgbd = 2, Monocular = 3 };
inline const char* sensorName(VisualSensor sensor) {
  return sensor == Monocular ? "monocular" : sensor == Rgbd ? "rgbd" : "stereo";
}
inline const char* scopeName(VisualSensor sensor) {
  return sensor == Monocular ? "monocular_local_ba" :
         sensor == Rgbd ? "rgbd_local_ba" : "stereo_local_ba";
}

struct Context {
  bool visualCaller, localBa, lmTrial;
  VisualSensor sensor;
  uint64_t baCall, keyframe, linearizationId;
  double timestamp, lambda;
  int iteration, trial;
  const void* optimizer;
  Context() : visualCaller(false), localBa(false), lmTrial(false), sensor(Unsupported), baCall(0),
      keyframe(0), linearizationId(0), timestamp(0), lambda(0), iteration(-1), trial(-1), optimizer(0) {}
};

// Out-of-line storage: both shared libraries must use the same TLS instance.
Context& context();
bool requested();
uint64_t nextCaptureSequence();
uint64_t nextLinearizationSequence();

class ScopedContext {
 public:
  ~ScopedContext();
 protected:
  ScopedContext();
  Context previous_;
 private:
  ScopedContext(const ScopedContext&);
  ScopedContext& operator=(const ScopedContext&);
};

class VisualCallerScope : public ScopedContext {
 public:
  explicit VisualCallerScope(VisualSensor sensor);
};
class StereoCallerScope : public VisualCallerScope {
 public:
  explicit StereoCallerScope(bool pureStereo)
      : VisualCallerScope(pureStereo ? Stereo : Unsupported) {}
};
class LocalBaScope : public ScopedContext {
 public:
  LocalBaScope(uint64_t keyframe, double timestamp);
};
class LmTrialScope : public ScopedContext {
 public:
  LmTrialScope(const void* optimizer, int iteration, int trial, double lambda,
               uint64_t linearizationId = 0);
};

inline bool eligible(const void* optimizer) {
  const Context& c = context();
  return c.visualCaller && c.localBa && c.lmTrial && c.optimizer == optimizer;
}

} }
#endif
