// Recorded-fixture transport profile only; it does not time a live CPU solve.
#include "../../Thirdparty/g2o/g2o/core/ba_v2/backend.h"
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
int main(int argc, char **argv) {
  try {
    if (argc != 3) throw std::runtime_error("profile_transport INPUT.baf64 OUT.hex");
    auto system = g2o::ba_v2::loadCapture(argv[1]);
    auto attempt = g2o::ba_v2::runBackend(system, {}, false);
    if (!attempt.shadow || attempt.commit || attempt.x.size() != 6*system.m + 3*system.n)
      throw std::runtime_error("recorded replay did not return complete shadow result");
    std::ofstream out(argv[2]);
    if (!out) throw std::runtime_error("profile output open");
    for (double value : attempt.x) {
      float f = float(value); uint32_t word; std::memcpy(&word, &f, 4);
      out << std::hex << std::setfill('0') << std::setw(8) << word << '\n';
    }
    if (!out) throw std::runtime_error("profile output write");
    std::cout << "RECORDED_FPGA_TRANSPORT_PROFILE_ONLY; no live CPU solve measured\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "PROFILE_FAIL " << e.what() << '\n'; return 1;
  }
}
