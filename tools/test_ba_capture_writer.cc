// Synthetic serializer checks only; these files are NOT real ORB samples.
#ifdef _WIN32
#include <sys/stat.h>
#include <direct.h>
static int capture_test_mkdir(const char* path, unsigned) { return _mkdir(path); }
#define mkdir capture_test_mkdir
#endif
#include "../Thirdparty/g2o/g2o/core/ba_fpga_capture.h"
#include <cassert>
#include <limits>

int main(int argc, char** argv) {
  assert(argc == 2);
  const std::string dir(argv[1]);
  assert(g2o::ba_fpga_capture::ensureDirectory(dir));
  double x[9] = {1, -2, 3, 0, 0.5, -0.25, 7, 8, 9};
  g2o::ba_fpga_capture::Ticket ticket;
  ticket.enabled = ticket.valid = true;
  ticket.sequence = 42;
  ticket.stem = dir + "/synthetic_ok";
  assert(g2o::ba_fpga_capture::writeSolution(ticket, true, x, 9));
  ticket.stem = dir + "/synthetic_failed";
  assert(g2o::ba_fpga_capture::writeSolution(ticket, false, 0, 9));
  ticket.stem = dir + "/synthetic_nonfinite";
  x[3] = std::numeric_limits<double>::quiet_NaN();
  assert(g2o::ba_fpga_capture::writeSolution(ticket, true, x, 9));
  ticket.stem = dir + "/missing_subdirectory/must_fail";
  assert(!g2o::ba_fpga_capture::writeSolution(ticket, false, 0, 0));
  assert(!g2o::ba_fpga_capture::ensureDirectory(dir + "/synthetic_ok.solution.baf64"));
  std::cout << "PASS: v1 solution writer success/failure/nonfinite/IO diagnostics\n";
}
