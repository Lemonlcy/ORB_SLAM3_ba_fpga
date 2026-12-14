#include "../../Thirdparty/g2o/g2o/core/ba_v2/core.h"
#include <limits>
#include <stdexcept>
#include <iostream>
int main() {
  using namespace g2o::ba_v2;
  System s; s.m=1; s.n=0; s.e=0; s.lambda=0; s.bp.assign(6,0);
  UBlock u; u.row=0; u.col=0;
  for (unsigned i=0;i<36;++i) u.a[i]=(i%7==0)?4:0;
  s.u.push_back(u);
  std::vector<double> x(6,0);
  if (residual(s,x)!=0) throw std::runtime_error("exact zero solution");
  x[0]=1;
  if (residual(s,x)!=1) throw std::runtime_error("nonzero homogeneous error hidden");
  s.bp[0]=4;
  if (residual(s,x)!=0) throw std::runtime_error("nonzero exact solution changed");
  x[0]=std::numeric_limits<double>::quiet_NaN();
  bool rejected=false;try { residual(s,x); } catch (const std::exception&) { rejected=true; }
  if (!rejected) throw std::runtime_error("nonfinite candidate accepted");
  std::cout << "RESIDUAL_ZERO_NONZERO_FINITE_GATES_PASS\n";
}
