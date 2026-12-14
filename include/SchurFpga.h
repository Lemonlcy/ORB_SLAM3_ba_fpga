#ifndef SCHUR_FPGA_H
#define SCHUR_FPGA_H

#include <Eigen/Core>

namespace ORB_SLAM3 {

class SchurFpga {
 public:
  static SchurFpga& Instance();

  bool IsReady() const { return ready_; }

  void MultiplySubtract(Eigen::Matrix<double, 6, 6, Eigen::ColMajor>* Hi1i2,
                        const Eigen::Matrix<double, 6, 3, Eigen::ColMajor>& Bi,
                        const Eigen::Matrix<double, 3, 3, Eigen::ColMajor>& Dinv,
                        const Eigen::Matrix<double, 6, 3, Eigen::ColMajor>& Bj);

 private:
  SchurFpga();
  ~SchurFpga();
  SchurFpga(const SchurFpga&);
  SchurFpga& operator=(const SchurFpga&);

  bool Init();
  void Shutdown();

  void WriteZoneInputs(int zone,
                       const float* b18,
                       const float* d9,
                       const float* bt18);
  void ReadZoneBdbt(int zone, float* bdbt36);
  uint32_t ReadStatus() const;
  void WriteCtrl(uint32_t value);
  bool WaitWriteEnd(int* outZone);
  bool RunSingleBlock(const float* b18, const float* d9, const float* bt18, float* bdbt36);

  int memFd_;
  volatile uint32_t* bram_;
  volatile uint32_t* ctrl_;
  bool ready_;
};

}  // namespace ORB_SLAM3

#endif
