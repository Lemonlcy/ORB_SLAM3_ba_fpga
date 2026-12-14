#include "../Thirdparty/g2o/g2o/core/ba_capture_context.h"
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

namespace capture = g2o::ba_fpga_capture;
static void checkUnrelated(const void* graph) {
  assert(!capture::eligible(graph));
  capture::LmTrialScope lm(graph, 0, 0, 1);
  assert(!capture::eligible(graph));
}
#ifdef _WIN32
static DWORD WINAPI unrelatedThread(LPVOID graph) { checkUnrelated(graph); return 0; }
#endif
static void setCapture(bool enabled) {
#ifdef _WIN32
  _putenv(enabled ? "ORB_BA_FPGA_CAPTURE_DIR=test_only" : "ORB_BA_FPGA_CAPTURE_DIR=");
#else
  if (enabled) setenv("ORB_BA_FPGA_CAPTURE_DIR", "test_only", 1);
  else unsetenv("ORB_BA_FPGA_CAPTURE_DIR");
#endif
}
int main() {
  int graph, other;
  setCapture(false);
  {
    capture::StereoCallerScope stereo(true);
    capture::LocalBaScope ba(7, 1.25);
    capture::LmTrialScope lm(&graph, 2, 3, 0.125);
    assert(!capture::eligible(&graph));
  }
  setCapture(true);
  // A generic LM/6x3 call is never sufficient (Global BA/initialization).
  { capture::LmTrialScope lm(&graph, 0, 0, 1); assert(!capture::eligible(&graph)); }
  // A disabled/unsupported caller cannot activate Local BA capture.
  {
    capture::StereoCallerScope notStereo(false);
    capture::LocalBaScope ba(7, 1.25);
    capture::LmTrialScope lm(&graph, 0, 0, 1);
    assert(!capture::eligible(&graph));
  }
  uint64_t firstBa;
  {
    capture::StereoCallerScope stereo(true);
    assert(!capture::eligible(&graph));
    capture::LocalBaScope ba(42, 12.5);
    firstBa = capture::context().baCall;
    assert(!capture::eligible(&graph)); // No LM trial, e.g. a direct GN solve.
    {
      capture::LmTrialScope lm(&graph, 4, 2, 0.25);
      assert(capture::eligible(&graph) && !capture::eligible(&other));
      assert(capture::context().keyframe == 42 && capture::context().iteration == 4);
      assert(capture::context().trial == 2 && capture::context().lambda == 0.25);
#ifdef _WIN32
      HANDLE unrelated = CreateThread(0, 0, unrelatedThread, &graph, 0, 0);
      assert(unrelated);
      WaitForSingleObject(unrelated, INFINITE);
      CloseHandle(unrelated);
#else
      std::thread unrelated([&] { checkUnrelated(&graph); });
      unrelated.join();
#endif
      try {
        capture::StereoCallerScope blocked(false);
        assert(!capture::eligible(&graph));
        throw 1;
      } catch (int) {}
      assert(capture::eligible(&graph)); // Nested exception restored TLS.
    }
    assert(!capture::eligible(&graph));
    { capture::LmTrialScope retry(&graph, 4, 3, 0.5);
      assert(capture::eligible(&graph) && capture::context().trial == 3); }
  }
  assert(!capture::eligible(&graph));
  {
    capture::StereoCallerScope stereo(true);
    capture::LocalBaScope next(43, 13);
    assert(capture::context().baCall != firstBa);
  }
  const uint64_t sequence = capture::nextCaptureSequence();
  assert(capture::nextCaptureSequence() == sequence + 1);
  {
    capture::VisualCallerScope rgbd(capture::Rgbd);
    capture::LocalBaScope ba(100, 25);
    capture::LmTrialScope lm(&graph, 1, 0, 0.5);
    assert(capture::eligible(&graph) && capture::context().sensor == capture::Rgbd);
    std::cout << "PASS: pure-visual RGB-D Local BA provenance\n";
  }
  assert(!capture::eligible(&graph) && capture::context().sensor == capture::Unsupported);
  {
    capture::VisualCallerScope mono(capture::Monocular);
    capture::LocalBaScope ba(101, 26);
    capture::LmTrialScope lm(&graph, 1, 1, 0.75);
    assert(capture::eligible(&graph) && capture::context().sensor == capture::Monocular);
    std::cout << "PASS: pure-visual monocular Local BA provenance\n";
  }
  assert(!capture::eligible(&graph));
  setCapture(false);
  std::cout << "PASS: disabled/unsupported-sensor/generic LM/TLS/nested unwind/retry provenance\n";
}
