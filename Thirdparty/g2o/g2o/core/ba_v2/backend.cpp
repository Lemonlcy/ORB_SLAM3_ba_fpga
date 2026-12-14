#include "ddr_transport.h"
#include "backend.h"
#include "linux_transport.h"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
namespace g2o {
namespace ba_v2 {
namespace {
using Timer = std::chrono::steady_clock;
struct CpuTiming {
  uint32_t job = 0;
  bool active = false;
  Timer::time_point start;
};
static thread_local CpuTiming cpuTiming;
struct IncrementalPackCache {
  bool valid = false;
  uint64_t linearization = 0;
  const void *optimizer = nullptr;
  uint32_t m = 0, n = 0, e = 0, u = 0;
  double invariantMaximum = 0;
  Packed packed;
  std::vector<size_t> uSource;
  std::vector<size_t> uWord;
  std::vector<size_t> cWord;
};
static thread_local IncrementalPackCache packCache;

static void buildIncrementalLayout(const System &s, const ba_fpga_capture::Context &context,
                                   PackBreakdown *breakdown) {
  IncrementalPackCache &c = packCache;
  c.valid = false;
  pack(s, c.packed, breakdown);
  c.linearization = context.linearizationId;
  c.optimizer = context.optimizer;
  c.m = s.m; c.n = s.n; c.e = s.e; c.u = uint32_t(s.u.size());
  c.invariantMaximum = 0;
  c.uSource.assign(s.m, std::numeric_limits<size_t>::max());
  c.uWord.assign(6 * s.m, std::numeric_limits<size_t>::max());
  c.cWord.assign(3 * s.n, std::numeric_limits<size_t>::max());
  const auto visit = [&c](double x) {
    if (!std::isfinite(x)) throw std::runtime_error("nonfinite incremental invariant");
    c.invariantMaximum = std::max(c.invariantMaximum, std::fabs(x));
  };
  for (double x : s.bp) visit(x);
  for (size_t j = 0; j < s.u.size(); ++j) {
    const UBlock &u = s.u[j];
    if (u.row == u.col) c.uSource[u.row] = j;
    for (unsigned k = 0; k < 36; ++k)
      if (u.row != u.col || k % 7) visit(u.a[k]);
  }
  for (const Point &p : s.points) {
    for (unsigned k = 0; k < 9; ++k) if (k % 4) visit(p.c[k]);
    for (double x : p.bl) visit(x);
    for (const Edge &edge : p.edges) for (double x : edge.b) visit(x);
  }
  size_t at = 0;
  while (at + 2 <= c.packed.words.size()) {
    const uint32_t type = c.packed.words[at], length = c.packed.words[at + 1];
    if (at + 2 + length > c.packed.words.size()) throw std::runtime_error("incremental TLV layout");
    if (type == 1) {
      if (length != 38) throw std::runtime_error("incremental U layout");
      const uint32_t row = c.packed.words[at + 2], col = c.packed.words[at + 3];
      if (row == col) {
        if (row >= s.m) throw std::runtime_error("incremental U index");
        for (unsigned k = 0; k < 6; ++k) c.uWord[6 * row + k] = at + 4 + 7 * k;
      }
    } else if (type == 3) {
      if (length < 14) throw std::runtime_error("incremental point layout");
      const uint32_t point = c.packed.words[at + 2];
      if (point >= s.n) throw std::runtime_error("incremental point index");
      for (unsigned k = 0; k < 3; ++k) c.cWord[3 * point + k] = at + 4 + 4 * k;
    } else if (type == 4) {
      if (length || at + 2 != c.packed.words.size()) throw std::runtime_error("incremental end layout");
    }
    at += 2 + length;
  }
  if (at != c.packed.words.size() ||
      std::find(c.uSource.begin(), c.uSource.end(), std::numeric_limits<size_t>::max()) != c.uSource.end() ||
      std::find(c.uWord.begin(), c.uWord.end(), std::numeric_limits<size_t>::max()) != c.uWord.end() ||
      std::find(c.cWord.begin(), c.cWord.end(), std::numeric_limits<size_t>::max()) != c.cWord.end())
    throw std::runtime_error("incomplete incremental layout");
  c.valid = true;
}

static bool packForTrial(const System &s, const ba_fpga_capture::Context &context,
                         PackBreakdown *breakdown) {
  IncrementalPackCache &c = packCache;
  const auto begin = Timer::now();
  const bool same = c.valid && context.linearizationId && context.trial > 0 &&
      c.linearization == context.linearizationId && c.optimizer == context.optimizer &&
      c.m == s.m && c.n == s.n && c.e == s.e && c.u == s.u.size();
  if (!same) {
    buildIncrementalLayout(s, context, breakdown);
    return false;
  }
  double maximum = std::max(c.invariantMaximum, std::fabs(s.lambda));
  for (uint32_t pose = 0; pose < s.m; ++pose) {
    const UBlock &u = s.u[c.uSource[pose]];
    if (u.row != pose || u.col != pose) throw std::runtime_error("incremental U topology changed");
    for (unsigned k = 0; k < 6; ++k) {
      const double x = u.a[7 * k];
      if (!std::isfinite(x)) throw std::runtime_error("nonfinite incremental U");
      maximum = std::max(maximum, std::fabs(x));
    }
  }
  for (uint32_t point = 0; point < s.n; ++point)
    for (unsigned k = 0; k < 3; ++k) {
      const double x = s.points[point].c[4 * k];
      if (!std::isfinite(x)) throw std::runtime_error("nonfinite incremental C");
      maximum = std::max(maximum, std::fabs(x));
    }
  if (!(maximum > 0)) throw std::runtime_error("all-zero incremental system");
  const int scale = 16 - int(std::floor(std::log2(maximum)));
  if (scale != c.packed.scale) {
    buildIncrementalLayout(s, context, breakdown);
    return false;
  }
  const auto scanned = Timer::now();
  for (uint32_t pose = 0; pose < s.m; ++pose) {
    const UBlock &u = s.u[c.uSource[pose]];
    for (unsigned k = 0; k < 6; ++k)
      c.packed.words[c.uWord[6 * pose + k]] = floatWord(u.a[7 * k], scale);
  }
  for (uint32_t point = 0; point < s.n; ++point)
    for (unsigned k = 0; k < 3; ++k)
      c.packed.words[c.cWord[3 * point + k]] = floatWord(s.points[point].c[4 * k], scale);
  if (breakdown) {
    breakdown->validateScaleNs = std::chrono::duration_cast<std::chrono::nanoseconds>(scanned - begin).count();
    breakdown->emitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Timer::now() - scanned).count();
  }
  return true;
}
static double milliseconds(Timer::time_point a, Timer::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}
class MeteredTransport : public Transport {
  struct Counter { double ms = 0; uint64_t calls = 0; } counters[10];
  struct Sample {
    Counter &counter;
    Timer::time_point start;
    explicit Sample(Counter &c) : counter(c), start(Timer::now()) {}
    ~Sample() { counter.ms += milliseconds(start, Timer::now()); ++counter.calls; }
  };
  Transport &inner;
public:
  explicit MeteredTransport(Transport &t) : inner(t) {}
  uint32_t reg(uint32_t byte) { Sample s(counters[0]); return inner.reg(byte); }
  void readWords(uint32_t byte, uint32_t *data, uint32_t count) {
    Sample s(counters[1]); inner.readWords(byte, data, count);
  }
  void writeWords(uint32_t byte, const uint32_t *data, uint32_t count) {
    Sample s(counters[2]); inner.writeWords(byte, data, count);
  }
  void command(uint32_t value) { Sample s(counters[3]); inner.command(value); }
  void ack(uint32_t sequence) { Sample s(counters[4]); inner.ack(sequence); }
  void waitEvent(unsigned ms) { Sample s(counters[5]); inner.waitEvent(ms); }
  void rearmIfQuiet() { Sample s(counters[6]); inner.rearmIfQuiet(); }
  uint32_t allocateTag() { Sample s(counters[7]); return inner.allocateTag(); }
  bool recover() noexcept { Sample s(counters[8]); return inner.recover(); }
  uint32_t eventCount() const { return inner.eventCount(); }
  bool submitChunk(const uint32_t *header, const uint32_t *payload, uint32_t count) {
    Sample s(counters[9]); return inner.submitChunk(header, payload, count);
  }
  void print(uint32_t job) const {
    static const char *names[] = {"reg", "read", "write", "command", "ack", "wait", "rearm", "alloc", "recover", "submit"};
    std::cerr << "[ba-v2] IO_TIMING job=" << job;
    for (unsigned i = 0; i < 10; ++i)
      std::cerr << ' ' << names[i] << "_ms=" << counters[i].ms
                << ' ' << names[i] << "_calls=" << counters[i].calls;
    std::cerr << '\n';
  }
};
}
bool requested() noexcept {
  const char *mode = std::getenv("ORB_BA_V2_MODE");
  return mode && *mode && std::strcmp(mode, "off") != 0;
}
bool fpgaOnly() noexcept {
  const char *mode = std::getenv("ORB_BA_V2_MODE");
  return mode && std::strcmp(mode, "fpga_only") == 0;
}
static std::atomic_flag deviceBusy = ATOMIC_FLAG_INIT;
struct Exclusive {
  bool owns;
  Exclusive() : owns(!deviceBusy.test_and_set(std::memory_order_acquire)) {}
  ~Exclusive() {
    if (owns)
      deviceBusy.clear(std::memory_order_release);
  }
};
Attempt runBackend(const System &s, const std::function<bool()> &cancelled,
                   bool requireCpuReference, double adapterMs) {
  Attempt result;
  cpuTiming.active = false;
  try {
    const char *timingEnv = std::getenv("ORB_BA_V2_TIMING");
    const bool timing = timingEnv && std::strcmp(timingEnv, "1") == 0;
    const char *ioEnv = std::getenv("ORB_BA_V2_IO_TIMING");
    const bool ioTiming = timing && ioEnv && std::strcmp(ioEnv, "1") == 0;
    const auto start = timing ? Timer::now() : Timer::time_point();
    const char *env = std::getenv("ORB_BA_V2_MODE");
    std::string mode = env ? env : "off";
    if (mode == "off" || mode.empty())
      return result;
    const bool only = mode == "fpga_only";
    if (mode != "shadow" && mode != "commit" && !only)
      throw std::runtime_error("invalid ORB_BA_V2_MODE");
    if (only && requireCpuReference)
      throw std::runtime_error("CPU reference capture conflicts with fpga_only");
    double limit = 0;
    const char *limitEnv = std::getenv("ORB_BA_V2_MAX_RESIDUAL");
    if (!only && limitEnv && *limitEnv) {
      char *end = 0;
      errno = 0;
      limit = std::strtod(limitEnv, &end);
      if (errno || !end || *end || !std::isfinite(limit) || limit <= 0)
        throw std::runtime_error("invalid explicit residual threshold");
    }
    if (mode == "commit" && !requireCpuReference && limit == 0)
      throw std::runtime_error("precision threshold not configured: CPU retained");
    Options options;
    options.cancelled = cancelled;
    const char *timeout = std::getenv("ORB_BA_V2_TIMEOUT_MS");
    if (timeout && *timeout) {
      char *end = 0;
      errno = 0;
      unsigned long value = std::strtoul(timeout, &end, 10);
      if (errno || !end || *end || value < 1 || value > 600000)
        throw std::runtime_error("invalid timeout");
      options.timeoutMs = unsigned(value);
    }
    if (cancelled && cancelled())
      throw std::runtime_error("optimizer stop requested");
    const char *path = std::getenv("ORB_BA_V2_DEVICE");
    const std::string devicePath = path && *path ? path : "/dev/ba_v2";
    const char *transport = std::getenv("ORB_BA_V2_TRANSPORT");
    const bool ddr = transport && std::strcmp(transport, "ddr") == 0;
    if (transport && *transport && !ddr && std::strcmp(transport, "legacy"))
      throw std::runtime_error("invalid ORB_BA_V2_TRANSPORT");
    const char *directEnv = std::getenv("ORB_BA_V2_DIRECT_PACK");
    if (directEnv && *directEnv && std::strcmp(directEnv, "0") && std::strcmp(directEnv, "1"))
      throw std::runtime_error("invalid ORB_BA_V2_DIRECT_PACK");
    // The optimizer calls this repeatedly for LM trials.  A new explicit
    // linearization rebuilds every record; later trials may patch only the U/C
    // damping diagonal when scale and topology identity remain unchanged.
    const ba_fpga_capture::Context &captureContext = ba_fpga_capture::context();
    const bool directPack = directEnv && !std::strcmp(directEnv, "1") && ddr &&
                            captureContext.trial == 0;
    if (directEnv && !std::strcmp(directEnv, "1") && !ddr)
      throw std::runtime_error("direct pack requires DDR transport");
    PackBreakdown packBreakdown;
    bool incrementalPack = false;
    bool mappedDirect = false;
    PackedInfo directInfo;
    const Packed *packedObject = nullptr;
    Timer::time_point packed;
    Timer::time_point opened;
    Exclusive lock;
    if (!lock.owns)
      throw std::runtime_error("device busy in this process");
    Result hw;
    if (directPack) {
      // Do not populate the vector cache on the common first trial. If this
      // linearization later retries, trial 1 safely rebuilds the canonical
      // vector and subsequent retries may use the existing diagonal patch.
      packCache.valid = false;
      auto writer = [&](uint32_t *words, size_t capacityWords) {
        PackedInfo info=packInto(s,words,capacityWords,&packBreakdown);
        packed=timing ? Timer::now() : Timer::time_point();
        opened=packed;
        return info;
      };
      hw=executeLinuxDdrPacked(devicePath,s.m,options,writer,&directInfo,&mappedDirect);
    } else {
      incrementalPack = packForTrial(s, captureContext, &packBreakdown);
      packedObject = &packCache.packed;
      packed = timing ? Timer::now() : Timer::time_point();
      std::unique_ptr<Transport> device;
      if (!ddr) device = openLinuxDevice(devicePath.c_str());
      opened = timing ? Timer::now() : Timer::time_point();
      if (ddr) hw = executeLinuxDdr(devicePath, *packedObject, options);
      else {
      MeteredTransport metered(*device);
      hw = execute(ioTiming ? static_cast<Transport &>(metered) : *device, *packedObject, options);
      if (ioTiming) metered.print(hw.job);
      }
    }
    const auto executed = timing ? Timer::now() : Timer::time_point();
    if (!only)
      result.normalizedResidual = residual(s, hw.x);
    const auto validated = timing ? Timer::now() : Timer::time_point();
    result.scale = directPack ? directInfo.scale : packedObject->scale;
    result.job = hw.job;
    if (cancelled && cancelled())
      throw std::runtime_error("stop requested before candidate commit");
    result.shadow = !only && (mode == "shadow" || requireCpuReference);
    if (!only && !result.shadow && result.normalizedResidual > limit)
      throw std::runtime_error("candidate residual exceeds configured threshold");
    result.x.swap(hw.x);
    result.commit = !result.shadow;
    if (timing) {
      std::cerr << std::setprecision(17) << "[ba-v2] "
              << (only ? "FPGA_ONLY_COMMIT" : (result.commit ? "COMMIT" : "SHADOW_CPU_RETAINED")) << " job=" << result.job
              << " M=" << s.m << " N=" << s.n << " E=" << s.e << " U=" << s.u.size()
              << " lambda=" << s.lambda << " scale=" << result.scale
              << " blocks=" << hw.stats.blocks;
      if (only) std::cerr << " residual=NOT_EVALUATED";
      else std::cerr << " residual=" << result.normalizedResidual;
      const char *packMode = directPack ? (mappedDirect ? "direct_mmap_full" : "direct_buffer_full") :
          (incrementalPack ? "lambda_patch" : "full");
      std::cerr << " configured_limit=" << limit << " threshold_status="
              << (only ? "USER_FPGA_ONLY_NO_GATE" : (limit ? "EXPLICIT_USER_CONFIG" : "METRICS_ONLY_THRESHOLD_NOT_SET"))
              << " capture_forces_cpu=" << requireCpuReference
                << " pack_mode=" << packMode << " mapped_direct=" << mappedDirect << '\n';
    }
    if (timing) {
      std::cerr << "[ba-v2] BACKEND_TIMING job=" << result.job
                << " prepare_pack_ms=" << milliseconds(start, packed)
                << " open_ms=" << milliseconds(packed, opened)
                << " transfer_and_pl_ms=" << milliseconds(opened, executed)
                << " validate_ms=" << milliseconds(executed, validated)
                << " run_ms_excludes_adapter=" << milliseconds(start, validated)
                << " adapter_ms=" << adapterMs
                << " scale_validate_ms=" << (packBreakdown.validateScaleNs / 1000000.0)
                << " emit_ms=" << (packBreakdown.emitNs / 1000000.0)
                << " backend_including_adapter_ms=" << (adapterMs + milliseconds(start, validated)) << '\n';

      if (result.shadow) {
        cpuTiming.job = result.job;
        cpuTiming.start = Timer::now();
        cpuTiming.active = true;
      }
    }
  } catch (const std::exception &e) {
    result = Attempt();
    result.reason = e.what();
    std::cerr << (fpgaOnly() ? "[ba-v2] FPGA_ONLY_ERROR: " : "[ba-v2] CPU fallback: ") << result.reason << '\n';
  } catch (...) {
    result = Attempt();
    result.reason = "backend exception";
    std::cerr << (fpgaOnly() ? "[ba-v2] FPGA_ONLY_ERROR: unknown exception\n" : "[ba-v2] CPU fallback: unknown exception\n");
  }
  return result;
}
void compareShadow(const Attempt &a, const double *cpu, int count, bool solved) noexcept {
  if (!a.shadow)
    return;
  try {
    const auto end = cpuTiming.active ? Timer::now() : Timer::time_point();
    if (!solved || !cpu || count != int(a.x.size())) {
      cpuTiming.active = false;
      std::cerr << "[ba-v2] SHADOW CPU solve failed/count mismatch\n";
      return;
    }
    double error = 0;
    for (int i = 0; i < count; ++i) {
      if (!std::isfinite(cpu[i]))
        throw std::runtime_error("nonfinite CPU reference");
      error = std::max(error, std::fabs(cpu[i] - a.x[i]));
    }
    std::cerr << std::setprecision(17) << "[ba-v2] SHADOW comparison job=" << a.job
              << " max_abs_vs_cpu=" << error << " CPU result preserved\n";
    if (cpuTiming.active && cpuTiming.job == a.job) {
      std::cerr << "[ba-v2] CPU_SOLVE_TIMING job=" << a.job
                << " cpu_solve_ms=" << milliseconds(cpuTiming.start, end)
                << " includes_backend_return_cleanup=1\n";
    }
    cpuTiming.active = false;
  } catch (...) {
    cpuTiming.active = false;
    std::cerr << "[ba-v2] SHADOW comparison invalid\n";
  }
}
} // namespace ba_v2
} // namespace g2o
