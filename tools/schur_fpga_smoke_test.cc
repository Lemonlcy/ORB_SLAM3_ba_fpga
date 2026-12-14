/**
 * Schur PL smoke test — block_design_v2.md §12 golden vectors.
 * Build: cmake .. -DORB_SLAM3_SCHUR_FPGA=ON && make schur_fpga_smoke_test
 * Run:   sudo ./tools/schur_fpga_smoke_test
 */

#include "SchurFpgaConfig.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

void WriteZone(volatile uint32_t* bram, int zone, const float* b18, const float* d9,
               const float* bt18) {
  const uint32_t base = static_cast<uint32_t>(zone) * SCHUR_ZONE_WORDS;
  uint32_t idx = base + SCHUR_ZONE_B_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_B_WORDS; ++i, ++idx) {
    bram[idx] = SchurFloatBits(b18[i]);
  }
  idx = base + SCHUR_ZONE_D_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_D_WORDS; ++i, ++idx) {
    bram[idx] = SchurFloatBits(d9[i]);
  }
  idx = base + SCHUR_ZONE_BT_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_BT_WORDS; ++i, ++idx) {
    bram[idx] = SchurFloatBits(bt18[i]);
  }
}

void ReadBdbt(volatile uint32_t* bram, int zone, float* bdbt36) {
  const uint32_t base = static_cast<uint32_t>(zone) * SCHUR_ZONE_WORDS;
  uint32_t idx = base + SCHUR_ZONE_BDBT_OFF;
  for (uint32_t i = 0; i < SCHUR_ZONE_BDBT_WORDS; ++i, ++idx) {
    bdbt36[i] = SchurBitsFloat(bram[idx]);
  }
}

uint32_t ReadStatus(volatile uint32_t* ctrl) {
  const volatile uint32_t* reg =
      reinterpret_cast<const volatile uint32_t*>(reinterpret_cast<const volatile uint8_t*>(ctrl) +
                                                 SCHUR_REG_STATUS);
  return *reg;
}

void WriteCtrl(volatile uint32_t* ctrl, uint32_t value) {
  volatile uint32_t* reg =
      reinterpret_cast<volatile uint32_t*>(reinterpret_cast<volatile uint8_t*>(ctrl) +
                                           SCHUR_REG_CTRL);
  *reg = value;
}

bool WaitWriteEnd(volatile uint32_t* ctrl, int* outZone) {
  const uint32_t maxIters = SCHUR_POLL_TIMEOUT_US / 100;
  for (uint32_t n = 0; n < maxIters; ++n) {
    const uint32_t status = ReadStatus(ctrl);
    if (status & SCHUR_STATUS_WRITE_END) {
      if (outZone) {
        *outZone = static_cast<int>((status >> SCHUR_STATUS_ACTIVE_ZONE_SHIFT) &
                                    SCHUR_STATUS_ACTIVE_ZONE_MASK);
      }
      return true;
    }
    usleep(100);
  }
  return false;
}

bool RunSingleBlock(volatile uint32_t* bram, volatile uint32_t* ctrl, const float* b18,
                    const float* d9, const float* bt18, float* bdbt36, int zoneWrite) {
  WriteZone(bram, zoneWrite, b18, d9, bt18);
  WriteCtrl(ctrl, SCHUR_CTRL_ZONE_READY | SCHUR_CTRL_START);

  int activeZone = 0;
  if (!WaitWriteEnd(ctrl, &activeZone)) {
    fprintf(stderr, "FAIL: write_end timeout (STATUS=0x%x)\n", ReadStatus(ctrl));
    return false;
  }

  ReadBdbt(bram, activeZone, bdbt36);
  WriteCtrl(ctrl, SCHUR_CTRL_INTR_CLR);
  return true;
}

bool CompareBdbt(const float* got, double tol, int* worstIdx, double* worstErr) {
  bool ok = true;
  *worstIdx = -1;
  *worstErr = 0.0;
  for (int i = 0; i < 36; ++i) {
    const double err =
        std::fabs(static_cast<double>(got[i]) - static_cast<double>(kSchurExpectedBdbtInt[i]));
    if (err > *worstErr) {
      *worstErr = err;
      *worstIdx = i;
    }
    if (err > tol) {
      ok = false;
      fprintf(stderr, "  [%2d] got=%.4f expected=%d err=%.4g\n", i, got[i],
              kSchurExpectedBdbtInt[i], err);
    }
  }
  return ok;
}

void PrintMatrix6x6(const char* name, const float* m) {
  printf("%s (row-major 6x6):\n", name);
  for (int r = 0; r < 6; ++r) {
    printf("  ");
    for (int c = 0; c < 6; ++c) {
      printf("%10.1f ", m[r * 6 + c]);
    }
    printf("\n");
  }
}

}  // namespace

int main() {
  printf("Schur FPGA smoke test (block_design_v2.md §12)\n");
  printf("  BRAM 0x%08X  CTRL 0x%08X\n", SCHUR_BRAM_BASE, SCHUR_CTRL_BASE);

  const int memFd = open("/dev/mem", O_RDWR | O_SYNC);
  if (memFd < 0) {
    perror("open /dev/mem (run as root?)");
    return EXIT_FAILURE;
  }

  void* bramMap = mmap(0, SCHUR_BRAM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, memFd,
                       static_cast<off_t>(SCHUR_BRAM_BASE));
  if (bramMap == MAP_FAILED) {
    perror("mmap BRAM");
    close(memFd);
    return EXIT_FAILURE;
  }

  void* ctrlMap = mmap(0, SCHUR_CTRL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, memFd,
                       static_cast<off_t>(SCHUR_CTRL_BASE));
  if (ctrlMap == MAP_FAILED) {
    perror("mmap CTRL");
    munmap(bramMap, SCHUR_BRAM_SIZE);
    close(memFd);
    return EXIT_FAILURE;
  }

  volatile uint32_t* bram = reinterpret_cast<volatile uint32_t*>(bramMap);
  volatile uint32_t* ctrl = reinterpret_cast<volatile uint32_t*>(ctrlMap);

  float b18[18], d9[9], bt18[18], bdbt36[36];
  SchurFillGoldenInputs(b18, d9, bt18);

  printf("\n[1/1] Single block @ Zone A ...\n");
  if (!RunSingleBlock(bram, ctrl, b18, d9, bt18, bdbt36, 0)) {
    munmap(const_cast<void*>(static_cast<const volatile void*>(ctrl)), SCHUR_CTRL_SIZE);
    munmap(bramMap, SCHUR_BRAM_SIZE);
    close(memFd);
    return EXIT_FAILURE;
  }

  PrintMatrix6x6("BDBT", bdbt36);

  int worstIdx = -1;
  double worstErr = 0.0;
  const bool ok = CompareBdbt(bdbt36, static_cast<double>(SCHUR_COMPARE_TOL), &worstIdx,
                              &worstErr);

  munmap(const_cast<void*>(static_cast<const volatile void*>(ctrl)), SCHUR_CTRL_SIZE);
  munmap(bramMap, SCHUR_BRAM_SIZE);
  close(memFd);

  if (ok) {
    printf("\nPASS: all 36 elements within tol=%d (max err=%.4g at index %d)\n",
           SCHUR_COMPARE_TOL, worstErr, worstIdx);
    return EXIT_SUCCESS;
  }

  printf("\nFAIL: max err=%.4g at index %d (row=%d col=%d)\n", worstErr, worstIdx, worstIdx / 6,
         worstIdx % 6);
  return EXIT_FAILURE;
}
