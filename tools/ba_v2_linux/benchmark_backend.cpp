// Offline same-equation A53 g2o vs FPGA benchmark. Not a live SLAM dual solve.
#include <g2o/core/block_solver.h>
#include <g2o/core/ba_v2/backend.h>
#include <g2o/solvers/linear_solver_eigen.h>
#include <g2o/types/types_six_dof_expmap.h>
#include <memory>
#include <cmath>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <cstdlib>
using namespace g2o;
using namespace g2o::ba_v2;
struct Replay : BlockSolver_6_3 {
  SparseOptimizer dummy;
  double lambda;
  std::vector<std::unique_ptr<OptimizableGraph::Vertex> > owned;
  std::vector<OptimizableGraph::Vertex*> mapping;
  Replay(const System& s):BlockSolver_6_3(new LinearSolverEigen<PoseMatrixType>()),lambda(s.lambda) {
    for(unsigned i=0;i<s.m;++i){auto v=new VertexSE3Expmap;v->setColInHessian(6*i);v->setMarginalized(false);owned.emplace_back(v);mapping.push_back(v);}
    for(unsigned i=0;i<s.n;++i){auto v=new VertexSBAPointXYZ;v->setColInHessian(3*i);v->setMarginalized(true);owned.emplace_back(v);mapping.push_back(v);}
    _optimizer=&dummy;_numPoses=s.m;_numLandmarks=s.n;_sizePoses=6*s.m;_sizeLandmarks=3*s.n;
    std::vector<int> pi(s.m),li(s.n);for(unsigned i=0;i<s.m;++i)pi[i]=6*(i+1);for(unsigned i=0;i<s.n;++i)li[i]=3*(i+1);
    resize(pi.data(),s.m,li.data(),s.n,_sizePoses+_sizeLandmarks);
    for(const auto& u:s.u){*_Hpp->block(u.row,u.col,true)=Eigen::Map<const PoseMatrixType>(u.a.data());_Hschur->block(u.row,u.col,true)->setZero();}
    std::copy(s.bp.begin(),s.bp.end(),_b);
    for(unsigned i=0;i<s.n;++i){const auto&p=s.points[i];*_Hll->block(i,i,true)=Eigen::Map<const LandmarkMatrixType>(p.c.data());std::copy(p.bl.begin(),p.bl.end(),_b+_sizePoses+3*i);
      for(const auto&e:p.edges)*_Hpl->block(e.pose,i,true)=Eigen::Map<const PoseLandmarkMatrixType>(e.b.data());
      for(const auto&a:p.edges)for(const auto&b:p.edges)if(a.pose<=b.pose)_Hschur->block(a.pose,b.pose,true)->setZero();
    }
    _DInvSchur->diagonal().resize(s.n);_Hpl->fillSparseBlockMatrixCCS(*_HplCCS);_Hschur->fillSparseBlockMatrixCCSTransposed(*_HschurTransposedCCS);_linearSolver->init();
  }
  Attempt fpga(int trial=0,uint64_t linearization=0){
    ba_fpga_capture::VisualCallerScope visual(ba_fpga_capture::Monocular);
    ba_fpga_capture::LocalBaScope local(0,0);
    ba_fpga_capture::LmTrialScope trialScope(&dummy,0,trial,lambda,linearization);
    auto f=tryBackend(*_Hpp,*_Hll,*_Hpl,_b,mapping,_numPoses,_numLandmarks,&dummy,[](){return false;});
    if(f.commit && f.x.size()==size_t(vectorSize()))std::copy(f.x.begin(),f.x.end(),_x);
    return f;
  }
  System snapshot() const {
    System s;s.m=_numPoses;s.n=_numLandmarks;s.lambda=lambda;s.bp.assign(_b,_b+_sizePoses);
    for(int col=0;col<_numPoses;++col)for(const auto&v:_Hpp->blockCols()[col]){UBlock u;u.row=v.first;u.col=col;std::copy(v.second->data(),v.second->data()+36,u.a.begin());s.u.push_back(u);}
    for(int i=0;i<_numLandmarks;++i){Point p;auto c=_Hll->block(i,i);std::copy(c->data(),c->data()+9,p.c.begin());std::copy(_b+_sizePoses+3*i,_b+_sizePoses+3*i+3,p.bl.begin());for(const auto&v:_Hpl->blockCols()[i]){Edge e;e.pose=v.first;std::copy(v.second->data(),v.second->data()+18,e.b.begin());p.edges.push_back(e);++s.e;}s.points.push_back(p);}return s;
  }
};
using Clock=std::chrono::steady_clock;
double ms(Clock::time_point a,Clock::time_point b){return std::chrono::duration<double,std::milli>(b-a).count();}
int main(int argc,char**argv){try{
  if(argc!=5)throw std::runtime_error("benchmark INPUT SOLUTION REPEATS CSV");
  unsetenv("ORB_BA_FPGA_CAPTURE_DIR");unsetenv("ORB_BA_V2_MAX_RESIDUAL");setenv("ORB_BA_V2_TIMING","1",1);setenv("ORB_BA_V2_IO_TIMING","0",1);setenv("ORB_BA_V2_COMBINED_SUBMIT","0",1);
  auto s=loadCapture(argv[1]);auto gold=loadSolution(argv[2],captureSequence(argv[1]),6*s.m+3*s.n);Replay cpu(s);
  if(pack(cpu.snapshot()).words!=pack(s).words)throw std::runtime_error("g2o matrix reconstruction changed typed records");
  int repeat=std::stoi(argv[3]);if(repeat<1||repeat>20)throw std::runtime_error("repeat limit");
  const bool incremental=std::getenv("ORB_BA_V2_BENCH_INCREMENTAL")&&std::string(std::getenv("ORB_BA_V2_BENCH_INCREMENTAL"))=="1";
  const bool direct=std::getenv("ORB_BA_V2_BENCH_DIRECT")&&std::string(std::getenv("ORB_BA_V2_BENCH_DIRECT"))=="1";
  std::ofstream out(argv[4]);if(!out)throw std::runtime_error("CSV open");out<<"repeat,cpu_solve_ms,fpga_total_ms,cpu_residual,cpu_max_abs_reference,fpga_max_abs_reference\n"<<std::setprecision(17);
  for(int i=-1;i<repeat;++i){
    double ct=0,ft=0;std::vector<double> cx;Attempt f;
    auto runCpu=[&](){setenv("ORB_BA_V2_MODE","off",1);auto t=Clock::now();if(!cpu.solve())throw std::runtime_error("CPU solve failed");ct=ms(t,Clock::now());cx.assign(cpu.x(),cpu.x()+cpu.vectorSize());};
    auto runFpga=[&](){setenv("ORB_BA_V2_MODE","fpga_only",1);auto t=Clock::now();f=cpu.fpga(direct?0:i+1,incremental?0x70000001ULL:0);auto end=Clock::now();ft=ms(t,end);if(!f.commit||f.x.size()!=gold.size())throw std::runtime_error("FPGA solve failed: "+f.reason);};
    if(i%2==0){runFpga();runCpu();}else{runCpu();runFpga();}
    double cr=residual(s,cx),ca=0,fa=0;for(size_t k=0;k<gold.size();++k){if(!std::isfinite(cx[k])||!std::isfinite(f.x[k])||!std::isfinite(gold[k]))throw std::runtime_error("nonfinite output");ca=std::max(ca,std::abs(cx[k]-gold[k]));fa=std::max(fa,std::abs(f.x[k]-gold[k]));}
    if(!std::isfinite(cr)||cr>1e-10)throw std::runtime_error("CPU replay equation validation failed");
    if(i>=0)out<<i<<','<<ct<<','<<ft<<','<<cr<<','<<ca<<','<<fa<<'\n';
  }
  std::cout<<"SAME_EQUATION_BACKEND_BENCHMARK_COMPLETE\n";return 0;
}catch(const std::exception&e){std::cerr<<"BENCHMARK_FAIL "<<e.what()<<'\n';return 1;}}
