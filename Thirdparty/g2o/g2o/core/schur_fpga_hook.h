#ifndef G2O_SCHUR_FPGA_HOOK_H
#define G2O_SCHUR_FPGA_HOOK_H

#ifdef G2O_USE_SCHUR_FPGA

namespace g2o {
namespace schur_fpga {

// Hi1i2: 6x6 column-major (36 doubles)
// Bi, Bj: 6x3 column-major (18 doubles each)
// Dinv: 3x3 column-major (9 doubles)
// Computes product = Bi * Dinv * Bj^T in PL (FP32) and does Hi1i2 -= product
void multiplySubtract6x6(double* Hi1i2,
                         const double* Bi,
                         const double* Dinv,
                         const double* Bj);

}  // namespace schur_fpga
}  // namespace g2o

#endif

#endif
