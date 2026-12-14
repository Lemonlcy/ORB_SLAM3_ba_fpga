// g2o - General Graph Optimization
// Copyright (C) 2011 R. Kuemmerle, G. Grisetti, W. Burgard
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
// * Redistributions of source code must retain the above copyright notice,
//   this list of conditions and the following disclaimer.
// * Redistributions in binary form must reproduce the above copyright
//   notice, this list of conditions and the following disclaimer in the
//   documentation and/or other materials provided with the distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS
// IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
// TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
// PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
// TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
// PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
// LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
// NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
// SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "sparse_optimizer.h"
#include <Eigen/LU>
#include "ba_fpga_capture.h"
#ifdef G2O_BA_V2_FPGA
#include "ba_v2/backend.h"
#endif
#ifdef G2O_BA_V9_FPGA
#include "ba_v9/v9_backend.h"
#endif
#include <cerrno>
#include <fstream>
#include <iomanip>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <ctime>

#include "../stuff/timeutil.h"
#include "../stuff/macros.h"
#include "../stuff/misc.h"

#ifdef G2O_USE_SCHUR_FPGA
#include "schur_fpga_hook.h"
#endif

namespace g2o {

using namespace std;
using namespace Eigen;

namespace {

struct SchurIORecord {
  size_t callId;
  std::string timestamp;
  size_t mPoses;
  size_t nLandmarks;
  size_t lMeasurements;
  double mu;
  size_t fProxyBytes;
  size_t eProxyBytes;
  size_t bBytes;
  size_t dtdProxyBytes;
  size_t inputBytes;
  size_t ascBytes;
  size_t bscBytes;
  size_t outputBytes;
  double schurBuildMs;
};

inline bool EnsureSchurDir(const std::string& path) {
  if (mkdir(path.c_str(), 0755) == 0) {
    return true;
  }
  return errno == EEXIST;
}

inline std::string NowLocalTimeString() {
  const std::time_t now = std::time(NULL);
  std::tm localTm;
  localtime_r(&now, &localTm);
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &localTm);
  return std::string(buffer);
}

inline double& SchurLatestLambda() {
  static double lambda = 0.0;
  return lambda;
}

inline void WriteSchurFormatFile() {
  std::ofstream ofs("Data/Schur/README_format.txt", std::ios::out | std::ios::trunc);
  if (!ofs.is_open()) {
    return;
  }

  ofs << "舒尔补输入输出统计格式说明\n";
  ofs << "========================\n";
  ofs << "文件1: schur_io_records.txt（制表符分隔）\n";
  ofs << "字段说明：\n";
  ofs << "1) call_id            : 舒尔补统计序号\n";
  ofs << "2) timestamp          : 本地时间\n";
  ofs << "3) m_poses            : m，相机块数量（由 for i=1..m 的阻尼块定义）\n";
  ofs << "4) n_landmarks        : n，空间点块数量\n";
  ofs << "5) l_measurements     : l，测量边数量\n";
  ofs << "6) mu                 : 当前阻尼参数\n";
  ofs << "7) F_proxy_bytes      : 相机相关输入代理字节（由 Hpp 非零元估计）\n";
  ofs << "8) E_proxy_bytes      : 点相关输入代理字节（由 Hpl 非零元估计）\n";
  ofs << "9) b_bytes            : 重投影误差右端项向量字节数\n";
  ofs << "10) DTD_proxy_bytes   : 方向约束代理字节（由 Hll 非零元估计）\n";
  ofs << "11) input_bytes       : 输入总字节数\n";
  ofs << "12) Asc_bytes         : 输出系数矩阵 Asc 字节数（Hschur 非零元估计）\n";
  ofs << "13) bsc_bytes         : 输出右端项 bsc 字节数\n";
  ofs << "14) output_bytes      : 输出总字节数\n";
  ofs << "15) schur_build_ms    : 构造 Asc/bsc 的时间（毫秒）\n\n";

  ofs << "说明：\n";
  ofs << "- m,n 采用块数量定义：m=_numPoses，n=_numLandmarks。\n";
  ofs << "- F、E、DTD 在 g2o 中未以显式大矩阵直接存储，使用 Hessian 相关稀疏块的非零元字节作为代理统计。\n";
  ofs << "- output 只统计舒尔补阶段直接产物 Asc 与 bsc，不包含后续回代得到的完整解向量。\n\n";

  ofs << "文件2: schur_io_summary.txt\n";
  ofs << "- 汇总 input/output 总量与平均值。\n";
}

inline void AppendSchurRecord(const SchurIORecord& rec) {
  static std::mutex sMutex;
  static size_t sTotalCalls = 0;
  static size_t sTotalInputBytes = 0;
  static size_t sTotalOutputBytes = 0;
  static double sTotalBuildMs = 0.0;

  std::lock_guard<std::mutex> lock(sMutex);
  if (!EnsureSchurDir("Data") || !EnsureSchurDir("Data/Schur")) {
    return;
  }

  WriteSchurFormatFile();

  ++sTotalCalls;
  sTotalInputBytes += rec.inputBytes;
  sTotalOutputBytes += rec.outputBytes;
  sTotalBuildMs += rec.schurBuildMs;

  const std::string recordPath = "Data/Schur/schur_io_records.txt";
  bool needHeader = false;
  {
    std::ifstream ifs(recordPath.c_str());
    needHeader = !ifs.good();
  }

  std::ofstream ofs(recordPath.c_str(), std::ios::out | std::ios::app);
  if (ofs.is_open()) {
    if (needHeader) {
      ofs << "call_id\ttimestamp\tm_poses\tn_landmarks\tl_measurements\tmu\tF_proxy_bytes\tE_proxy_bytes\tb_bytes\tDTD_proxy_bytes\tinput_bytes\tAsc_bytes\tbsc_bytes\toutput_bytes\tschur_build_ms\n";
    }
    ofs << rec.callId << '\t'
        << rec.timestamp << '\t'
        << rec.mPoses << '\t'
        << rec.nLandmarks << '\t'
        << rec.lMeasurements << '\t'
        << rec.mu << '\t'
        << rec.fProxyBytes << '\t'
        << rec.eProxyBytes << '\t'
        << rec.bBytes << '\t'
        << rec.dtdProxyBytes << '\t'
        << rec.inputBytes << '\t'
        << rec.ascBytes << '\t'
        << rec.bscBytes << '\t'
        << rec.outputBytes << '\t'
        << rec.schurBuildMs << '\n';
  }

  const size_t totalBytes = sTotalInputBytes + sTotalOutputBytes;
  std::ofstream summary("Data/Schur/schur_io_summary.txt", std::ios::out | std::ios::trunc);
  if (summary.is_open()) {
    summary << "schur_calls=" << sTotalCalls << '\n';
    summary << "total_input_bytes=" << sTotalInputBytes << '\n';
    summary << "total_output_bytes=" << sTotalOutputBytes << '\n';
    summary << "total_bytes=" << totalBytes << '\n';
    summary << "avg_input_bytes_per_call=" << (sTotalCalls ? static_cast<double>(sTotalInputBytes) / static_cast<double>(sTotalCalls) : 0.0) << '\n';
    summary << "avg_output_bytes_per_call=" << (sTotalCalls ? static_cast<double>(sTotalOutputBytes) / static_cast<double>(sTotalCalls) : 0.0) << '\n';
    summary << "avg_total_bytes_per_call=" << (sTotalCalls ? static_cast<double>(totalBytes) / static_cast<double>(sTotalCalls) : 0.0) << '\n';
    summary << "avg_schur_build_ms_per_call=" << (sTotalCalls ? sTotalBuildMs / static_cast<double>(sTotalCalls) : 0.0) << '\n';
  }
}

}  // namespace

template <typename Traits>
BlockSolver<Traits>::BlockSolver(LinearSolverType* linearSolver) :
  BlockSolverBase(),
  _linearSolver(linearSolver)
{
  // workspace
  _Hpp=0;
  _Hll=0;
  _Hpl=0;
  _HplCCS = 0;
  _HschurTransposedCCS = 0;
  _Hschur=0;
  _DInvSchur=0;
  _coefficients=0;
  _bschur = 0;
  _xSize=0;
  _numPoses=0;
  _numLandmarks=0;
  _sizePoses=0;
  _sizeLandmarks=0;
  _doSchur=true;
}

template <typename Traits>
void BlockSolver<Traits>::resize(int* blockPoseIndices, int numPoseBlocks, 
              int* blockLandmarkIndices, int numLandmarkBlocks,
              int s)
{
  deallocate();

  resizeVector(s);

  if (_doSchur) {
    // the following two are only used in schur
    assert(_sizePoses > 0 && "allocating with wrong size");
    _coefficients = new double [s];
    _bschur = new double[_sizePoses];
  }

  _Hpp=new PoseHessianType(blockPoseIndices, blockPoseIndices, numPoseBlocks, numPoseBlocks);
  if (_doSchur) {
    _Hschur=new PoseHessianType(blockPoseIndices, blockPoseIndices, numPoseBlocks, numPoseBlocks);
    _Hll=new LandmarkHessianType(blockLandmarkIndices, blockLandmarkIndices, numLandmarkBlocks, numLandmarkBlocks);
    _DInvSchur = new SparseBlockMatrixDiagonal<LandmarkMatrixType>(_Hll->colBlockIndices());
    _Hpl=new PoseLandmarkHessianType(blockPoseIndices, blockLandmarkIndices, numPoseBlocks, numLandmarkBlocks);
    _HplCCS = new SparseBlockMatrixCCS<PoseLandmarkMatrixType>(_Hpl->rowBlockIndices(), _Hpl->colBlockIndices());
    _HschurTransposedCCS = new SparseBlockMatrixCCS<PoseMatrixType>(_Hschur->colBlockIndices(), _Hschur->rowBlockIndices());
#ifdef G2O_OPENMP
    _coefficientsMutex.resize(numPoseBlocks);
#endif
  }
}

template <typename Traits>
void BlockSolver<Traits>::deallocate()
{
  if (_Hpp){
    delete _Hpp;
    _Hpp=0;
  }
  if (_Hll){
    delete _Hll;
    _Hll=0;
  }
  if (_Hpl){
    delete _Hpl;
    _Hpl = 0;
  }
  if (_Hschur){
    delete _Hschur;
    _Hschur=0;
  }
  if (_DInvSchur){
    delete _DInvSchur;
    _DInvSchur=0;
  }
  if (_coefficients) {
    delete[] _coefficients;
    _coefficients = 0;
  }
  if (_bschur) {
    delete[] _bschur;
    _bschur = 0;
  }
  if (_HplCCS) {
    delete _HplCCS;
    _HplCCS = 0;
  }
  if (_HschurTransposedCCS) {
    delete _HschurTransposedCCS;
    _HschurTransposedCCS = 0;
  }
}

template <typename Traits>
BlockSolver<Traits>::~BlockSolver()
{
  delete _linearSolver;
  deallocate();
}

template <typename Traits>
bool BlockSolver<Traits>::buildStructure(bool zeroBlocks)
{
  assert(_optimizer);

  size_t sparseDim = 0;
  _numPoses=0;
  _numLandmarks=0;
  _sizePoses=0;
  _sizeLandmarks=0;
  int* blockPoseIndices = new int[_optimizer->indexMapping().size()];
  int* blockLandmarkIndices = new int[_optimizer->indexMapping().size()];

  for (size_t i = 0; i < _optimizer->indexMapping().size(); ++i) {
    OptimizableGraph::Vertex* v = _optimizer->indexMapping()[i];
    int dim = v->dimension();
    if (! v->marginalized()){
      v->setColInHessian(_sizePoses);
      _sizePoses+=dim;
      blockPoseIndices[_numPoses]=_sizePoses;
      ++_numPoses;
    } else {
      v->setColInHessian(_sizeLandmarks);
      _sizeLandmarks+=dim;
      blockLandmarkIndices[_numLandmarks]=_sizeLandmarks;
      ++_numLandmarks;
    }
    sparseDim += dim;
  }
  resize(blockPoseIndices, _numPoses, blockLandmarkIndices, _numLandmarks, sparseDim);
  delete[] blockLandmarkIndices;
  delete[] blockPoseIndices;

  // allocate the diagonal on Hpp and Hll
  int poseIdx = 0;
  int landmarkIdx = 0;
  for (size_t i = 0; i < _optimizer->indexMapping().size(); ++i) {
    OptimizableGraph::Vertex* v = _optimizer->indexMapping()[i];
    if (! v->marginalized()){
      //assert(poseIdx == v->hessianIndex());
      PoseMatrixType* m = _Hpp->block(poseIdx, poseIdx, true);
      if (zeroBlocks)
        m->setZero();
      v->mapHessianMemory(m->data());
      ++poseIdx;
    } else {
      LandmarkMatrixType* m = _Hll->block(landmarkIdx, landmarkIdx, true);
      if (zeroBlocks)
        m->setZero();
      v->mapHessianMemory(m->data());
      ++landmarkIdx;
    }
  }
  assert(poseIdx == _numPoses && landmarkIdx == _numLandmarks);

  // temporary structures for building the pattern of the Schur complement
  SparseBlockMatrixHashMap<PoseMatrixType>* schurMatrixLookup = 0;
  if (_doSchur) {
    schurMatrixLookup = new SparseBlockMatrixHashMap<PoseMatrixType>(_Hschur->rowBlockIndices(), _Hschur->colBlockIndices());
    schurMatrixLookup->blockCols().resize(_Hschur->blockCols().size());
  }

  // here we assume that the landmark indices start after the pose ones
  // create the structure in Hpp, Hll and in Hpl
  for (SparseOptimizer::EdgeContainer::const_iterator it=_optimizer->activeEdges().begin(); it!=_optimizer->activeEdges().end(); ++it){
    OptimizableGraph::Edge* e = *it;

    for (size_t viIdx = 0; viIdx < e->vertices().size(); ++viIdx) {
      OptimizableGraph::Vertex* v1 = (OptimizableGraph::Vertex*) e->vertex(viIdx);
      int ind1 = v1->hessianIndex();
      if (ind1 == -1)
        continue;
      int indexV1Bak = ind1;
      for (size_t vjIdx = viIdx + 1; vjIdx < e->vertices().size(); ++vjIdx) {
        OptimizableGraph::Vertex* v2 = (OptimizableGraph::Vertex*) e->vertex(vjIdx);
        int ind2 = v2->hessianIndex();
        if (ind2 == -1)
          continue;
        ind1 = indexV1Bak;
        bool transposedBlock = ind1 > ind2;
        if (transposedBlock){ // make sure, we allocate the upper triangle block
          swap(ind1, ind2);
        }
        if (! v1->marginalized() && !v2->marginalized()){
          PoseMatrixType* m = _Hpp->block(ind1, ind2, true);
          if (zeroBlocks)
            m->setZero();
          e->mapHessianMemory(m->data(), viIdx, vjIdx, transposedBlock);
          if (_Hschur) {// assume this is only needed in case we solve with the schur complement
            schurMatrixLookup->addBlock(ind1, ind2);
          }
        } else if (v1->marginalized() && v2->marginalized()){
          // RAINER hmm.... should we ever reach this here????
          LandmarkMatrixType* m = _Hll->block(ind1-_numPoses, ind2-_numPoses, true);
          if (zeroBlocks)
            m->setZero();
          e->mapHessianMemory(m->data(), viIdx, vjIdx, false);
        } else { 
          if (v1->marginalized()){ 
            PoseLandmarkMatrixType* m = _Hpl->block(v2->hessianIndex(),v1->hessianIndex()-_numPoses, true);
            if (zeroBlocks)
              m->setZero();
            e->mapHessianMemory(m->data(), viIdx, vjIdx, true); // transpose the block before writing to it
          } else {
            PoseLandmarkMatrixType* m = _Hpl->block(v1->hessianIndex(),v2->hessianIndex()-_numPoses, true);
            if (zeroBlocks)
              m->setZero();
            e->mapHessianMemory(m->data(), viIdx, vjIdx, false); // directly the block
          }
        }
      }
    }
  }

  if (! _doSchur)
    return true;

  _DInvSchur->diagonal().resize(landmarkIdx);
  _Hpl->fillSparseBlockMatrixCCS(*_HplCCS);

  for (size_t i = 0; i < _optimizer->indexMapping().size(); ++i) {
    OptimizableGraph::Vertex* v = _optimizer->indexMapping()[i];
    if (v->marginalized()){
      const HyperGraph::EdgeSet& vedges=v->edges();
      for (HyperGraph::EdgeSet::const_iterator it1=vedges.begin(); it1!=vedges.end(); ++it1){
        for (size_t i=0; i<(*it1)->vertices().size(); ++i)
        {
          OptimizableGraph::Vertex* v1= (OptimizableGraph::Vertex*) (*it1)->vertex(i);
          if (v1->hessianIndex()==-1 || v1==v)
            continue;
          for  (HyperGraph::EdgeSet::const_iterator it2=vedges.begin(); it2!=vedges.end(); ++it2){
            for (size_t j=0; j<(*it2)->vertices().size(); ++j)
            {
              OptimizableGraph::Vertex* v2= (OptimizableGraph::Vertex*) (*it2)->vertex(j);
              if (v2->hessianIndex()==-1 || v2==v)
                continue;
              int i1=v1->hessianIndex();
              int i2=v2->hessianIndex();
              if (i1<=i2) {
                schurMatrixLookup->addBlock(i1, i2);
              }
            }
          }
        }
      }
    }
  }

  _Hschur->takePatternFromHash(*schurMatrixLookup);
  delete schurMatrixLookup;
  _Hschur->fillSparseBlockMatrixCCSTransposed(*_HschurTransposedCCS);

  return true;
}

template <typename Traits>
bool BlockSolver<Traits>::updateStructure(const std::vector<HyperGraph::Vertex*>& vset, const HyperGraph::EdgeSet& edges)
{
  for (std::vector<HyperGraph::Vertex*>::const_iterator vit = vset.begin(); vit != vset.end(); ++vit) {
    OptimizableGraph::Vertex* v = static_cast<OptimizableGraph::Vertex*>(*vit);
    int dim = v->dimension();
    if (! v->marginalized()){
      v->setColInHessian(_sizePoses);
      _sizePoses+=dim;
      _Hpp->rowBlockIndices().push_back(_sizePoses);
      _Hpp->colBlockIndices().push_back(_sizePoses);
      _Hpp->blockCols().push_back(typename SparseBlockMatrix<PoseMatrixType>::IntBlockMap());
      ++_numPoses;
      int ind = v->hessianIndex();
      PoseMatrixType* m = _Hpp->block(ind, ind, true);
      v->mapHessianMemory(m->data());
    } else {
      std::cerr << "updateStructure(): Schur not supported" << std::endl;
      abort();
    }
  }
  resizeVector(_sizePoses + _sizeLandmarks);

  for (HyperGraph::EdgeSet::const_iterator it = edges.begin(); it != edges.end(); ++it) {
    OptimizableGraph::Edge* e = static_cast<OptimizableGraph::Edge*>(*it);

    for (size_t viIdx = 0; viIdx < e->vertices().size(); ++viIdx) {
      OptimizableGraph::Vertex* v1 = (OptimizableGraph::Vertex*) e->vertex(viIdx);
      int ind1 = v1->hessianIndex();
      int indexV1Bak = ind1;
      if (ind1 == -1)
        continue;
      for (size_t vjIdx = viIdx + 1; vjIdx < e->vertices().size(); ++vjIdx) {
        OptimizableGraph::Vertex* v2 = (OptimizableGraph::Vertex*) e->vertex(vjIdx);
        int ind2 = v2->hessianIndex();
        if (ind2 == -1)
          continue;
        ind1 = indexV1Bak;
        bool transposedBlock = ind1 > ind2;
        if (transposedBlock) // make sure, we allocate the upper triangular block
          swap(ind1, ind2);

        if (! v1->marginalized() && !v2->marginalized()) {
          PoseMatrixType* m = _Hpp->block(ind1, ind2, true);
          e->mapHessianMemory(m->data(), viIdx, vjIdx, transposedBlock);
        } else { 
          std::cerr << __PRETTY_FUNCTION__ << ": not supported" << std::endl;
        }
      }
    }

  }

  return true;
}

template <typename Traits>
bool BlockSolver<Traits>::solve(){
  //cerr << __PRETTY_FUNCTION__ << endl;
  struct SolveThroughputReporter {
    size_t* calls;
    size_t* inputBytes;
    size_t* outputBytes;
    ~SolveThroughputReporter() {
      if (!calls || *calls == 0) {
        return;
      }
      const double mib = 1024.0 * 1024.0;
      std::cerr << "[g2o] BlockSolver::solve summary\n"
                << "      calls: " << *calls << '\n'
                << "      input:  " << *inputBytes << " bytes ("
                << (*inputBytes / mib) << " MiB)\n"
                << "      output: " << *outputBytes << " bytes ("
                << (*outputBytes / mib) << " MiB)\n"
                << "      total:  " << (*inputBytes + *outputBytes) << " bytes ("
                << ((*inputBytes + *outputBytes) / mib) << " MiB)\n"
                << "      avg per call: in="
                << (static_cast<double>(*inputBytes) / static_cast<double>(*calls))
                << " bytes, out="
                << (static_cast<double>(*outputBytes) / static_cast<double>(*calls))
                << " bytes\n";
    }
  };
  static size_t totalSolveCalls = 0;
  static size_t totalInputBytes = 0;
  static size_t totalOutputBytes = 0;
  static size_t totalSchurCalls = 0;
  static SolveThroughputReporter throughputReporter = {&totalSolveCalls, &totalInputBytes, &totalOutputBytes};
  (void)throughputReporter;

  size_t solveInputBytes = 0;
  size_t solveOutputBytes = 0;
  if (! _doSchur){
    solveInputBytes = _Hpp->nonZeros() * sizeof(double)
                    + static_cast<size_t>(_xSize) * sizeof(double)
                    + static_cast<size_t>(_xSize) * sizeof(double);
    solveOutputBytes = static_cast<size_t>(_xSize) * sizeof(double);
    double t=get_monotonic_time();
    bool ok = _linearSolver->solve(*_Hpp, _x, _b);
    G2OBatchStatistics* globalStats = G2OBatchStatistics::globalStats();
    if (globalStats) {
      globalStats->timeLinearSolver = get_monotonic_time() - t;
      globalStats->hessianDimension = globalStats->hessianPoseDimension = _Hpp->cols();
    }
    ++totalSolveCalls;
    totalInputBytes += solveInputBytes;
    totalOutputBytes += solveOutputBytes;
    return ok;
  }

  // Optional lossless capture of the damped pure-visual system. Disabled unless
  // ORB_BA_FPGA_CAPTURE_DIR is set; this does not alter any solver data.
  const ba_fpga_capture::Ticket baFpgaCapture = ba_fpga_capture::writeInput(
      *_Hpp, *_Hll, *_Hpl, _b, _optimizer->indexMapping(), _numPoses,
      _numLandmarks, ba_fpga_capture::context().lambda, _optimizer);

  // schur thing

  solveInputBytes = _Hpp->nonZeros() * sizeof(double)
                  + _Hll->nonZeros() * sizeof(double)
                  + _Hpl->nonZeros() * sizeof(double)
                  + static_cast<size_t>(_xSize) * sizeof(double)
                  + static_cast<size_t>(_xSize) * sizeof(double);
  solveOutputBytes = static_cast<size_t>(_xSize) * sizeof(double);

#ifdef G2O_BA_V9_FPGA
  ba_v9::Attempt baV9Attempt;
  const bool baV9Active = ba_v9::requested();
  if (baV9Active && Traits::PoseDim == 6 && Traits::LandmarkDim == 3 &&
      ba_fpga_capture::eligible(_optimizer)) {
    baV9Attempt = ba_v9::tryBackend(*_Hpp, *_Hll, *_Hpl, _b,
        _optimizer->indexMapping(), _numPoses, _numLandmarks, _optimizer,
        [this]() { return _optimizer->terminate(); });
    if (baV9Attempt.commit && baV9Attempt.x.size() == static_cast<size_t>(_xSize)) {
      std::copy(baV9Attempt.x.begin(), baV9Attempt.x.end(), _x);
      ++totalSolveCalls;
      totalInputBytes += solveInputBytes;
      totalOutputBytes += solveOutputBytes;
      return true;
    }
    if (ba_v9::disallowCpuFallback()) {
      // Never enter CPU Schur silently in V9 mode. Identity increment + return false
      // lets g2o Levenberg reject this trial and increase lambda normally.
      std::fill(_x, _x + _xSize, 0.0);
      std::cerr << "[ba-v9] V9_SOLVE_FAILED_NO_FALLBACK: " << baV9Attempt.reason << '\n';
      return false;
    }
  }
#endif

#ifdef G2O_BA_V2_FPGA
  ba_v2::Attempt baV2Attempt;
  if (
#ifdef G2O_BA_V9_FPGA
      !baV9Active &&
#endif
      Traits::PoseDim == 6 && Traits::LandmarkDim == 3 &&
      ba_fpga_capture::eligible(_optimizer)) {
    baV2Attempt = ba_v2::tryBackend(*_Hpp, *_Hll, *_Hpl, _b,
        _optimizer->indexMapping(), _numPoses, _numLandmarks, _optimizer,
        [this]() { return _optimizer->terminate(); });
    if (baV2Attempt.commit && baV2Attempt.x.size() == static_cast<size_t>(_xSize)) {
      // Only a complete, validated candidate reaches _x. Original H/b are intact
      // on every fallback; the enclosing LM trial still performs accept/reject.
      std::copy(baV2Attempt.x.begin(), baV2Attempt.x.end(), _x);
      ++totalSolveCalls;
      totalInputBytes += solveInputBytes;
      totalOutputBytes += solveOutputBytes;
      return true;
    }
    if (ba_v2::fpgaOnly()) {
      // LM updates x even when solve returns false. Use an identity increment
      // before its normal reject/pop path; never enter CPU Schur in this mode.
      std::fill(_x, _x + _xSize, 0.0);
      std::cerr << "[ba-v2] FPGA_ONLY_SOLVE_FAILED: " << baV2Attempt.reason << '\n';
      return false;
    }
  }
#endif

  // backup the coefficient matrix
  double t=get_monotonic_time();

  // _Hschur = _Hpp, but keeping the pattern of _Hschur
  _Hschur->clear();
  _Hpp->add(_Hschur);

  //_DInvSchur->clear();
  memset (_coefficients, 0, _sizePoses*sizeof(double));
#if defined(G2O_OPENMP) && !defined(G2O_USE_SCHUR_FPGA)
# pragma omp parallel for default (shared) schedule(dynamic, 10)
#endif
  for (int landmarkIndex = 0; landmarkIndex < static_cast<int>(_Hll->blockCols().size()); ++landmarkIndex) {
    const typename SparseBlockMatrix<LandmarkMatrixType>::IntBlockMap& marginalizeColumn = _Hll->blockCols()[landmarkIndex];
    assert(marginalizeColumn.size() == 1 && "more than one block in _Hll column");

    // calculate inverse block for the landmark
    const LandmarkMatrixType * D = marginalizeColumn.begin()->second;
    assert (D && D->rows()==D->cols() && "Error in landmark matrix");
    LandmarkMatrixType& Dinv = _DInvSchur->diagonal()[landmarkIndex];
    Dinv = D->inverse();

    LandmarkVectorType  db(D->rows());
    for (int j=0; j<D->rows(); ++j) {
      db[j]=_b[_Hll->rowBaseOfBlock(landmarkIndex) + _sizePoses + j];
    }
    db=Dinv*db;

    assert((size_t)landmarkIndex < _HplCCS->blockCols().size() && "Index out of bounds");
    const typename SparseBlockMatrixCCS<PoseLandmarkMatrixType>::SparseColumn& landmarkColumn = _HplCCS->blockCols()[landmarkIndex];

    for (typename SparseBlockMatrixCCS<PoseLandmarkMatrixType>::SparseColumn::const_iterator it_outer = landmarkColumn.begin();
        it_outer != landmarkColumn.end(); ++it_outer) {
      int i1 = it_outer->row;

      const PoseLandmarkMatrixType* Bi = it_outer->block;
      assert(Bi);

#ifndef G2O_USE_SCHUR_FPGA
      PoseLandmarkMatrixType BDinv = (*Bi)*(Dinv);
#endif
      assert(_HplCCS->rowBaseOfBlock(i1) < _sizePoses && "Index out of bounds");
      typename PoseVectorType::MapType Bb(&_coefficients[_HplCCS->rowBaseOfBlock(i1)], Bi->rows());
#    ifdef G2O_OPENMP
      ScopedOpenMPMutex mutexLock(&_coefficientsMutex[i1]);
#    endif
      Bb.noalias() += (*Bi)*db;

      assert(i1 >= 0 && i1 < static_cast<int>(_HschurTransposedCCS->blockCols().size()) && "Index out of bounds");
      typename SparseBlockMatrixCCS<PoseMatrixType>::SparseColumn::iterator targetColumnIt = _HschurTransposedCCS->blockCols()[i1].begin();

      typename SparseBlockMatrixCCS<PoseLandmarkMatrixType>::RowBlock aux(i1, 0);
      typename SparseBlockMatrixCCS<PoseLandmarkMatrixType>::SparseColumn::const_iterator it_inner = lower_bound(landmarkColumn.begin(), landmarkColumn.end(), aux);
      for (; it_inner != landmarkColumn.end(); ++it_inner) {
        int i2 = it_inner->row;
        const PoseLandmarkMatrixType* Bj = it_inner->block;
        assert(Bj); 
        while (targetColumnIt->row < i2 /*&& targetColumnIt != _HschurTransposedCCS->blockCols()[i1].end()*/)
          ++targetColumnIt;
        assert(targetColumnIt != _HschurTransposedCCS->blockCols()[i1].end() && targetColumnIt->row == i2 && "invalid iterator, something wrong with the matrix structure");
        PoseMatrixType* Hi1i2 = targetColumnIt->block;//_Hschur->block(i1,i2);
        assert(Hi1i2);
#ifdef G2O_USE_SCHUR_FPGA
        schur_fpga::multiplySubtract6x6(
            Hi1i2->data(), Bi->data(), Dinv.data(), Bj->data());
#else
        (*Hi1i2).noalias() -= BDinv*Bj->transpose();
#endif
      }
    }
  }
  //cerr << "Solve [marginalize] = " <<  get_monotonic_time()-t << endl;

  // _bschur = _b for calling solver, and not touching _b
  memcpy(_bschur, _b, _sizePoses * sizeof(double));
  for (int i=0; i<_sizePoses; ++i){
    _bschur[i]-=_coefficients[i];
  }

  const double schurBuildMs = (get_monotonic_time() - t) * 1000.0;
  const size_t fProxyBytes = _Hpp->nonZeros() * sizeof(double);
  const size_t eProxyBytes = _Hpl->nonZeros() * sizeof(double);
  const size_t bBytes = static_cast<size_t>(_xSize) * sizeof(double);
  const size_t dtdProxyBytes = _Hll->nonZeros() * sizeof(double);
  const size_t schurInputBytes = fProxyBytes + eProxyBytes + bBytes + dtdProxyBytes;
  const size_t ascBytes = _Hschur->nonZeros() * sizeof(double);
  const size_t bscBytes = static_cast<size_t>(_sizePoses) * sizeof(double);
  const size_t schurOutputBytes = ascBytes + bscBytes;

  SchurIORecord schurRec;
  schurRec.callId = ++totalSchurCalls;
  schurRec.timestamp = NowLocalTimeString();
  schurRec.mPoses = static_cast<size_t>(_numPoses);
  schurRec.nLandmarks = static_cast<size_t>(_numLandmarks);
  schurRec.lMeasurements = _optimizer ? _optimizer->activeEdges().size() : 0;
  schurRec.mu = SchurLatestLambda();
  schurRec.fProxyBytes = fProxyBytes;
  schurRec.eProxyBytes = eProxyBytes;
  schurRec.bBytes = bBytes;
  schurRec.dtdProxyBytes = dtdProxyBytes;
  schurRec.inputBytes = schurInputBytes;
  schurRec.ascBytes = ascBytes;
  schurRec.bscBytes = bscBytes;
  schurRec.outputBytes = schurOutputBytes;
  schurRec.schurBuildMs = schurBuildMs;
  AppendSchurRecord(schurRec);

  G2OBatchStatistics* globalStats = G2OBatchStatistics::globalStats();
  if (globalStats){
    globalStats->timeSchurComplement = get_monotonic_time() - t;
  }

  t=get_monotonic_time();
  bool solvedPoses = _linearSolver->solve(*_Hschur, _x, _bschur);
  if (globalStats) {
    globalStats->timeLinearSolver = get_monotonic_time() - t;
    globalStats->hessianPoseDimension = _Hpp->cols();
    globalStats->hessianLandmarkDimension = _Hll->cols();
    globalStats->hessianDimension = globalStats->hessianPoseDimension + globalStats->hessianLandmarkDimension;
  }
  //cerr << "Solve [decompose and solve] = " <<  get_monotonic_time()-t << endl;

  if (! solvedPoses) {
#ifdef G2O_BA_V9_FPGA
    ba_v9::compareShadow(baV9Attempt, _x, _xSize, false);
#endif
#ifdef G2O_BA_V2_FPGA
    ba_v2::compareShadow(baV2Attempt, _x, _xSize, false);
#endif
    ba_fpga_capture::writeSolution(baFpgaCapture, false, _x, _xSize);
    return false;
  }

  // _x contains the solution for the poses, now applying it to the landmarks to get the new part of the
  // solution;
  double* xp = _x;
  double* cp = _coefficients;

  double* xl=_x+_sizePoses;
  double* cl=_coefficients + _sizePoses;
  double* bl=_b+_sizePoses;

  // cp = -xp
  for (int i=0; i<_sizePoses; ++i)
    cp[i]=-xp[i];

  // cl = bl
  memcpy(cl,bl,_sizeLandmarks*sizeof(double));

  // cl = bl - Bt * xp
  //Bt->multiply(cl, cp);
  _HplCCS->rightMultiply(cl, cp);

  // xl = Dinv * cl
  memset(xl,0, _sizeLandmarks*sizeof(double));
  _DInvSchur->multiply(xl,cl);
  //_DInvSchur->rightMultiply(xl,cl);
  //cerr << "Solve [landmark delta] = " <<  get_monotonic_time()-t << endl;

  ba_fpga_capture::writeSolution(baFpgaCapture, true, _x, _xSize);
#ifdef G2O_BA_V9_FPGA
  ba_v9::compareShadow(baV9Attempt, _x, _xSize, true);
#endif
#ifdef G2O_BA_V2_FPGA
  ba_v2::compareShadow(baV2Attempt, _x, _xSize, true);
#endif

  ++totalSolveCalls;
  totalInputBytes += solveInputBytes;
  totalOutputBytes += solveOutputBytes;

  return true;
}


template <typename Traits>
bool BlockSolver<Traits>::computeMarginals(SparseBlockMatrix<MatrixXd>& spinv, const std::vector<std::pair<int, int> >& blockIndices)
{
  double t = get_monotonic_time();
  bool ok = _linearSolver->solvePattern(spinv, blockIndices, *_Hpp);
  G2OBatchStatistics* globalStats = G2OBatchStatistics::globalStats();
  if (globalStats) {
    globalStats->timeMarginals = get_monotonic_time() - t;
  }
  return ok;
}

template <typename Traits>
bool BlockSolver<Traits>::buildSystem()
{
  // clear b vector
# ifdef G2O_OPENMP
# pragma omp parallel for default (shared) if (_optimizer->indexMapping().size() > 1000)
# endif
  for (int i = 0; i < static_cast<int>(_optimizer->indexMapping().size()); ++i) {
    OptimizableGraph::Vertex* v=_optimizer->indexMapping()[i];
    assert(v);
    v->clearQuadraticForm();
  }
  _Hpp->clear();
  if (_doSchur) {
    _Hll->clear();
    _Hpl->clear();
  }

  // resetting the terms for the pairwise constraints
  // built up the current system by storing the Hessian blocks in the edges and vertices
# ifndef G2O_OPENMP
  // no threading, we do not need to copy the workspace
  JacobianWorkspace& jacobianWorkspace = _optimizer->jacobianWorkspace();
# else
  // if running with threads need to produce copies of the workspace for each thread
  JacobianWorkspace jacobianWorkspace = _optimizer->jacobianWorkspace();
# pragma omp parallel for default (shared) firstprivate(jacobianWorkspace) if (_optimizer->activeEdges().size() > 100)
# endif
  for (int k = 0; k < static_cast<int>(_optimizer->activeEdges().size()); ++k) {
    OptimizableGraph::Edge* e = _optimizer->activeEdges()[k];
    e->linearizeOplus(jacobianWorkspace); // jacobian of the nodes' oplus (manifold)
    e->constructQuadraticForm();
#  ifndef NDEBUG
    for (size_t i = 0; i < e->vertices().size(); ++i) {
      const OptimizableGraph::Vertex* v = static_cast<const OptimizableGraph::Vertex*>(e->vertex(i));
      if (! v->fixed()) {
        bool hasANan = arrayHasNaN(jacobianWorkspace.workspaceForVertex(i), e->dimension() * v->dimension());
        if (hasANan) {
          cerr << "buildSystem(): NaN within Jacobian for edge " << e << " for vertex " << i << endl;
          break;
        }
      }
    }
#  endif
  }

  // flush the current system in a sparse block matrix
# ifdef G2O_OPENMP
# pragma omp parallel for default (shared) if (_optimizer->indexMapping().size() > 1000)
# endif
  for (int i = 0; i < static_cast<int>(_optimizer->indexMapping().size()); ++i) {
    OptimizableGraph::Vertex* v=_optimizer->indexMapping()[i];
    int iBase = v->colInHessian();
    if (v->marginalized())
      iBase+=_sizePoses;
    v->copyB(_b+iBase);
  }

  return 0;
}


template <typename Traits>
bool BlockSolver<Traits>::setLambda(double lambda, bool backup)
{
  SchurLatestLambda() = lambda;
  if (backup) {
    _diagonalBackupPose.resize(_numPoses);
    _diagonalBackupLandmark.resize(_numLandmarks);
  }
# ifdef G2O_OPENMP
# pragma omp parallel for default (shared) if (_numPoses > 100)
# endif
  for (int i = 0; i < _numPoses; ++i) {
    PoseMatrixType *b=_Hpp->block(i,i);
    if (backup)
      _diagonalBackupPose[i] = b->diagonal();
    b->diagonal().array() += lambda;
  }
# ifdef G2O_OPENMP
# pragma omp parallel for default (shared) if (_numLandmarks > 100)
# endif
  for (int i = 0; i < _numLandmarks; ++i) {
    LandmarkMatrixType *b=_Hll->block(i,i);
    if (backup)
      _diagonalBackupLandmark[i] = b->diagonal();
    b->diagonal().array() += lambda;
  }
  return true;
}

template <typename Traits>
void BlockSolver<Traits>::restoreDiagonal()
{
  assert((int) _diagonalBackupPose.size() == _numPoses && "Mismatch in dimensions");
  assert((int) _diagonalBackupLandmark.size() == _numLandmarks && "Mismatch in dimensions");
  for (int i = 0; i < _numPoses; ++i) {
    PoseMatrixType *b=_Hpp->block(i,i);
    b->diagonal() = _diagonalBackupPose[i];
  }
  for (int i = 0; i < _numLandmarks; ++i) {
    LandmarkMatrixType *b=_Hll->block(i,i);
    b->diagonal() = _diagonalBackupLandmark[i];
  }
}

template <typename Traits>
bool BlockSolver<Traits>::init(SparseOptimizer* optimizer, bool online)
{
  _optimizer = optimizer;
  if (! online) {
    if (_Hpp)
      _Hpp->clear();
    if (_Hpl)
      _Hpl->clear();
    if (_Hll)
      _Hll->clear();
  }
  _linearSolver->init();
  return true;
}

template <typename Traits>
void BlockSolver<Traits>::setWriteDebug(bool writeDebug)
{
  _linearSolver->setWriteDebug(writeDebug);
}

template <typename Traits>
bool BlockSolver<Traits>::saveHessian(const std::string& fileName) const
{
  return _Hpp->writeOctave(fileName.c_str(), true);
}

} // end namespace
