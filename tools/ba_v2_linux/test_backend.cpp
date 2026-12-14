#define BA_V2_MODEL_ONLY
#include "../../Thirdparty/g2o/g2o/core/ba_v2/backend.h"
#include "fixture.cpp"
static System source;
static Packed packed;
static std::vector<double> cpuReference;
static unsigned opens = 0;
static bool nested = false;
static std::string injectedFault;
namespace g2o {
namespace ba_v2 {
std::unique_ptr<Transport> openLinuxDevice(const std::string &) {
  ++opens;
  if (nested) {
    nested = false;
    Attempt result = runBackend(source, std::function<bool()>(), false);
    need(!result.commit && result.reason.find("busy") != std::string::npos,
         "same-process exclusivity");
  }
  auto model = new Model(packed, cpuReference);
  model->fault = injectedFault;
  return std::unique_ptr<Transport>(model);
}
} // namespace ba_v2
} // namespace g2o
static void env(const char *key, const char *value) {
#ifdef _WIN32
  std::string setting = std::string(key) + "=" + (value ? value : "");
  _putenv(setting.c_str());
#else
  if (value)
    setenv(key, value, 1);
  else
    unsetenv(key);
#endif
}
int main(int argc, char **argv) {
  try {
    need(argc == 3, "test_backend INPUT SOLUTION");
    source = loadCapture(argv[1]);
    packed = pack(source);
    std::vector<uint32_t> directWords(packed.words.size());
    PackBreakdown directBreakdown;
    PackedInfo directInfo=packInto(source,directWords.data(),directWords.size(),&directBreakdown);
    need(directInfo.wordCount==packed.words.size() && directInfo.scale==packed.scale &&
         directWords==packed.words && directBreakdown.validateScaleNs && directBreakdown.emitNs,
         "direct pack differs from canonical pack");
    bool capacityRejected=false;
    try {packInto(source,directWords.data(),directWords.size()-1,nullptr);}
    catch(const std::exception&) {capacityRejected=true;}
    need(capacityRejected,"direct pack capacity accepted truncation");
    System checkedSource=source;
    double checkedMaximum=std::fabs(checkedSource.lambda);
    const auto observe=[&](double x){need(std::isfinite(x),"fixture finite");checkedMaximum=std::max(checkedMaximum,std::fabs(x));};
    for(double x:checkedSource.bp)observe(x);
    for(const auto& u:checkedSource.u)for(double x:u.a)observe(x);
    for(const auto& p:checkedSource.points){for(double x:p.c)observe(x);for(double x:p.bl)observe(x);for(const auto&e:p.edges)for(double x:e.b)observe(x);}
    checkedSource.checkedMaximum=checkedMaximum;checkedSource.checkedMaximumValid=true;
    std::vector<uint32_t> checkedWords(packed.words.size());
    packInto(checkedSource,checkedWords.data(),checkedWords.size(),nullptr);
    need(checkedWords==packed.words,"checked maximum changed direct words");
    std::cout << "HOST_DIRECT_PACK_WORD_EXACT_AND_CAPACITY_PASS\n";
    cpuReference = loadSolution(argv[2], captureSequence(argv[1]), 6 * source.m + 3 * source.n);
    env("ORB_BA_V2_MODE", 0);
    env("ORB_BA_V2_MAX_RESIDUAL", 0);
    env("ORB_BA_V2_DIRECT_PACK", 0);
    need(!requested(), "default OFF");
    need(!runBackend(source, {}, false).commit && opens == 0, "off touched device");
    env("ORB_BA_V2_MODE", "commit");
    auto missing = runBackend(source, {}, false);
    need(!missing.commit && missing.x.empty() && opens == 0 &&
             missing.reason.find("threshold") != std::string::npos,
         "unset threshold admitted candidate");
    env("ORB_BA_V2_MAX_RESIDUAL", "-1");
    need(!runBackend(source, {}, false).commit && opens == 0, "invalid threshold");
    env("ORB_BA_V2_MAX_RESIDUAL", "1e-30");
    auto rejected = runBackend(source, {}, false);
    need(!rejected.commit && rejected.x.empty(), "strict gate did not discard");
    env("ORB_BA_V2_MAX_RESIDUAL", "1e-4");
    nested = true;
    auto success = runBackend(source, {}, false);
    need(success.commit && !success.shadow && success.x.size() == cpuReference.size(),
         "test-only threshold commit");
    env("ORB_BA_V2_MODE", "shadow");
    env("ORB_BA_V2_MAX_RESIDUAL", 0);
    auto shadow = runBackend(source, {}, false);
    need(!shadow.commit && shadow.shadow, "shadow committed");
    env("ORB_BA_V2_MODE", "commit");
    auto capture = runBackend(source, {}, true);
    need(!capture.commit && capture.shadow, "CPU capture mislabeled PL as CPU");
    env("ORB_BA_V2_MODE", "shadow");
    unsigned before = opens;
    auto cancelled = runBackend(source, []() { return true; }, false);
    need(!cancelled.commit && cancelled.x.empty() && opens == before,
         "stop requested still submitted");
    injectedFault = "sum";
    auto bad = runBackend(source, {}, false);
    need(!bad.commit && bad.x.empty(), "bad PL result escaped");
    injectedFault = "";
    env("ORB_BA_V2_MODE", "fpga_only");
    env("ORB_BA_V2_MAX_RESIDUAL", "invalid-and-ignored");
    need(fpgaOnly(), "fpga_only not recognized");
    auto only = runBackend(source, {}, false);
    need(only.commit && !only.shadow && only.x.size() == cpuReference.size(), "fpga_only requires gate/reference");
    // A frozen linearization may retry with a different LM lambda.  Verify the
    // diagonal-only patch is word-identical to a fresh full pack, then force a
    // scale change and verify the full-pack fallback remains exact.
    System incremental = source;
    g2o::ba_fpga_capture::Context savedContext = g2o::ba_fpga_capture::context();
    g2o::ba_fpga_capture::context().optimizer = &incremental;
    g2o::ba_fpga_capture::context().linearizationId = 0x1234;
    g2o::ba_fpga_capture::context().trial = 0;
    packed = pack(incremental);
    need(runBackend(incremental, {}, false).commit, "incremental baseline full pack");
    const double oldLambda = incremental.lambda;
    incremental.lambda = oldLambda * 2;
    const double delta = incremental.lambda - oldLambda;
    for (auto &u : incremental.u) if (u.row == u.col)
      for (unsigned k = 0; k < 6; ++k) u.a[7*k] += delta;
    for (auto &point : incremental.points)
      for (unsigned k = 0; k < 3; ++k) point.c[4*k] += delta;
    g2o::ba_fpga_capture::context().trial = 1;
    packed = pack(incremental);
    need(runBackend(incremental, {}, false).commit, "lambda patch differs from full pack");
    const double previousLambda = incremental.lambda;
    incremental.lambda = std::ldexp(previousLambda, 20);
    const double largeDelta = incremental.lambda - previousLambda;
    for (auto &u : incremental.u) if (u.row == u.col)
      for (unsigned k = 0; k < 6; ++k) u.a[7*k] += largeDelta;
    for (auto &point : incremental.points)
      for (unsigned k = 0; k < 3; ++k) point.c[4*k] += largeDelta;
    g2o::ba_fpga_capture::context().trial = 2;
    packed = pack(incremental);
    need(runBackend(incremental, {}, false).commit, "scale-change full-pack fallback differs");
    g2o::ba_fpga_capture::context() = savedContext;
    packed = pack(source);
    std::cout << "HOST_INCREMENTAL_LAMBDA_PACK_EXACT_PASS\n";
    injectedFault = "nan";
    auto invalidOnly = runBackend(source, {}, false);
    need(!invalidOnly.commit && invalidOnly.x.empty(), "fpga_only admitted nonfinite output");
    injectedFault = "sum";
    need(!runBackend(source, {}, false).commit, "fpga_only admitted corrupt transport");
    injectedFault = "";
    need(!runBackend(source, [](){return true;}, false).commit, "fpga_only ignored cancellation");
    need(!runBackend(source, {}, true).commit, "fpga_only allowed CPU capture");
    auto over = source;
    over.m = 65;
    need(!runBackend(over, {}, false).commit, "fpga_only admitted over-capacity system");
    std::cout << "HOST_FPGA_ONLY_NO_GATE_FINITE_PROTOCOL_CANCEL_GATES_PASS\n";
    need(pack(source).words == packed.words, "FP64 system mutated");
    std::cout << "HOST_ONLY_BACKEND_GATE_PASS default_off missing_invalid_threshold "
                 "strict_rejection explicit_test_commit shadow capture_forces_cpu cancellation "
                 "error_discard exclusivity input_unchanged\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
