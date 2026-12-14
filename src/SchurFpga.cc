#include "SchurFpga.h"

#include "SchurFpgaConfig.h"
#include "Thirdparty/g2o/g2o/core/schur_fpga_hook.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

namespace ORB_SLAM3 {

namespace {

inline uint32_t FloatBits(float v) {
  uint32_t bits = 0;
  memcpy(&bits, &v, sizeof(bits));
  return bits;
}

inline float BitsFloat(uint32_t bits) {
  float v = 0.f;
  memcpy(&v, &bits, sizeof(bits));
  return v;
}

void Matrix6x3ToFloatRowMajor(const Eigen::Matrix<double, 6, 3, Eigen::ColMajor>& m,
                              float* out18) {
  for (int r = 0; r < 6; ++r) {
    for (int c = 0; c < 3; ++c) {
      out18[r * 3 + c] = static_cast<float>(m(r, c));
    }
  }
}

void Matrix3x3ToFloatRowMajor(const Eigen::Matrix<double, 3, 3, Eigen::ColMajor>& m,
                              float* out9) {
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      out9[r * 3 + c] = static_cast<float>(m(r, c));
    }
  }
}

void Matrix6x3TransposeToFloatRowMajor(const Eigen::Matrix<double, 6, 3, Eigen::ColMajor>& m,
                                     float* out18) {
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 6; ++c) {
      out18[r * 6 + c] = static_cast<float>(m(c, r));
    }
  }
}

}  // namespace

SchurFpga& SchurFpga::Instance() {
  static SchurFpga instance;
  return instance;
}

SchurFpga::SchurFpga()
    : memFd_(-1), bram_(0), ctrl_(0), ready_(false) {
  ready_ = Init();
}

SchurFpga::~SchurFpga() { Shutdown(); }

bool SchurFpga::Init() {
  memFd_ = open("/dev/mem", O_RDWR | O_SYNC);
  if (memFd_ < 0) {
    perror("[SchurFpga] open /dev/mem");
    return false;
  }

  void* bramMap = mmap(0, SCHUR_BRAM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, memFd_,
                       static_cast<off_t>(SCHUR_BRAM_BASE));
  if (bramMap == MAP_FAILED) {
    perror("[SchurFpga] mmap BRAM");
    close(memFd_);
    memFd_ = -1;
    return false;
  }

  void* ctrlMap = mmap(0, SCHUR_CTRL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, memFd_,
                       static_cast<off_t>(SCHUR_CTRL_BASE));
  if (ctrlMap == MAP_FAILED) {
    perror("[SchurFpga] mmap CTRL");
    munmap(const_cast<void*>(static_cast<const volatile void*>(bramMap)), SCHUR_BRAM_SIZE);
    close(memFd_);
    memFd_ = -1;
    return false;
  }

  bram_ = reinterpret_cast<volatile uint32_t*>(bramMap);
  ctrl_ = reinterpret_cast<volatile uint32_t*>(ctrlMap);
  return true;
}

void SchurFpga::Shutdown() {
  if (bram_) {
    munmap(const_cast<void*>(static_cast<const volatile void*>(bram_)), SCHUR_BRAM_SIZE);
    bram_ = 0;
  }
  if (ctrl_) {
    munmap(const_cast<void*>(static_cast<const volatile void*>(ctrl_)), SCHUR_CTRL_SIZE);
    ctrl_ = 0;
  }
  if (memFd_ >= 0) {
    close(memFd_);
    memFd_ = -1;
  }
  ready_ = false;
}

uint32_t SchurFpga::ReadStatus() const {
  const volatile uint8_t* base = reinterpret_cast<const volatile uint8_t*>(ctrl_);
  const volatile uint32_t* status =
      reinterpret_cast<const volatile uint32_t*>(base + SCHUR_REG_STATUS);
  return *status;
}

void SchurFpga::WriteCtrl(uint32_t value) {
  volatile uint8_t* base = reinterpret_cast<volatile uint8_t*>(ctrl_);
  volatile uint32_t* reg = reinterpret_cast<volatile uint32_t*>(base + SCHUR_REG_CTRL);
  *reg = value;
}

void SchurFpga::WriteZoneInputs(int zone, const float* b18, const float* d9, const float* bt18) {
  const uint32_t zoneBase = static_cast<uint32_t>(zone) * SCHUR_ZONE_WORDS;
  uint32_t idx = zoneBase + SCHUR_ZONE_B_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_B_WORDS; ++i, ++idx) {
    bram_[idx] = FloatBits(b18[i]);
  }
  idx = zoneBase + SCHUR_ZONE_D_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_D_WORDS; ++i, ++idx) {
    bram_[idx] = FloatBits(d9[i]);
  }
  idx = zoneBase + SCHUR_ZONE_BT_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_BT_WORDS; ++i, ++idx) {
    bram_[idx] = FloatBits(bt18[i]);
  }
}

void SchurFpga::ReadZoneBdbt(int zone, float* bdbt36) {
  const uint32_t zoneBase = static_cast<uint32_t>(zone) * SCHUR_ZONE_WORDS;
  uint32_t idx = zoneBase + SCHUR_ZONE_BDBT_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_BDBT_WORDS; ++i, ++idx) {
    bdbt36[i] = BitsFloat(bram_[idx]);
  }
}

bool SchurFpga::WaitWriteEnd(int* outZone) {
  const uint32_t maxIters = SCHUR_POLL_TIMEOUT_US / 100;
  for (uint32_t i = 0; i < maxIters; ++i) {
    const uint32_t status = ReadStatus();
    if (status & SCHUR_STATUS_WRITE_END) {
      if (outZone) {
        *outZone = static_cast<int>((status >> SCHUR_STATUS_ACTIVE_ZONE_SHIFT) &
                                    SCHUR_STATUS_ACTIVE_ZONE_MASK);
      }
      return true;
    }
    usleep(100);
  }
  fprintf(stderr, "[SchurFpga] WaitWriteEnd timeout\n");
  return false;
}

bool SchurFpga::RunSingleBlock(const float* b18, const float* d9, const float* bt18,
                               float* bdbt36) {
  if (!ready_) {
    return false;
  }

  WriteZoneInputs(0, b18, d9, bt18);

  WriteCtrl(SCHUR_CTRL_ZONE_READY | SCHUR_CTRL_START);

  int zone = 0;
  if (!WaitWriteEnd(&zone)) {
    return false;
  }

  ReadZoneBdbt(zone, bdbt36);

  WriteCtrl(SCHUR_CTRL_INTR_CLR);
  return true;
}

void SchurFpga::MultiplySubtract(Eigen::Matrix<double, 6, 6, Eigen::ColMajor>* Hi1i2,
                                 const Eigen::Matrix<double, 6, 3, Eigen::ColMajor>& Bi,
                                 const Eigen::Matrix<double, 3, 3, Eigen::ColMajor>& Dinv,
                                 const Eigen::Matrix<double, 6, 3, Eigen::ColMajor>& Bj) {
  if (!Hi1i2 || !ready_) {
    Eigen::Matrix<double, 6, 3, Eigen::ColMajor> bd = Bi * Dinv;
    (*Hi1i2).noalias() -= bd * Bj.transpose();
    return;
  }

  float b18[18];
  float d9[9];
  float bt18[18];
  float bdbt36[36];

  Matrix6x3ToFloatRowMajor(Bi, b18);
  Matrix3x3ToFloatRowMajor(Dinv, d9);
  Matrix6x3TransposeToFloatRowMajor(Bj, bt18);

  if (!RunSingleBlock(b18, d9, bt18, bdbt36)) {
    Eigen::Matrix<double, 6, 3, Eigen::ColMajor> bd = Bi * Dinv;
    (*Hi1i2).noalias() -= bd * Bj.transpose();
    return;
  }

  for (int r = 0; r < 6; ++r) {
    for (int c = 0; c < 6; ++c) {
      (*Hi1i2)(r, c) -= static_cast<double>(bdbt36[r * 6 + c]);
    }
  }
}

}  // namespace ORB_SLAM3

#ifdef G2O_USE_SCHUR_FPGA

namespace g2o {
namespace schur_fpga {

void multiplySubtract6x6(double* Hi1i2, const double* Bi, const double* Dinv, const double* Bj) {
  Eigen::Map<Eigen::Matrix<double, 6, 6, Eigen::ColMajor> > H(Hi1i2);
  Eigen::Map<const Eigen::Matrix<double, 6, 3, Eigen::ColMajor> > B(Bi);
  Eigen::Map<const Eigen::Matrix<double, 3, 3, Eigen::ColMajor> > D(Dinv);
  Eigen::Map<const Eigen::Matrix<double, 6, 3, Eigen::ColMajor> > BjMat(Bj);
  ORB_SLAM3::SchurFpga::Instance().MultiplySubtract(&H, B, D, BjMat);
}

}  // namespace schur_fpga
}  // namespace g2o

#endif
