#include "../../Thirdparty/g2o/g2o/core/ba_v2/core.h"
#include "../../Thirdparty/g2o/g2o/core/ba_v2/linux_transport.h"
#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif
using namespace g2o::ba_v2;
static void need(bool b, const char *s) {
  if (!b)
    throw std::runtime_error(s);
}
static unsigned parseUnsigned(const char *text, unsigned low, unsigned high) {
  char *end = 0;
  errno = 0;
  unsigned long value = std::strtoul(text, &end, 10);
  need(text && *text && *text != '-' && !errno && end && !*end && value >= low && value <= high,
       "invalid unsigned argument");
  return unsigned(value);
}
static void writeHex(const std::string &path, const std::vector<uint32_t> &w) {
  std::ofstream f(path.c_str());
  need(bool(f), "output file");
  for (auto x : w)
    f << std::hex << std::setfill('0') << std::setw(8) << x << '\n';
  need(bool(f), "output write");
}
class Model : public Transport {
  const Packed &p;
  std::vector<double> reference;
  uint32_t memory[1024] = {0};
  uint32_t flags = 0, phase = 0, job = 0, nextTag = 100, seq = 0, offset = 0, lastCount = 0,
           responseSeq = 0, pass = 0;
  size_t loaded = 0;
  bool armed = true;
  void event() {
    if (flags && armed) {
      ++events;
      armed = false;
    }
  }
  void publish() {
    if (offset < reference.size()) {
      uint32_t n = std::min<size_t>(240, reference.size() - offset);
      uint32_t *h = memory + 768;
      std::fill(h, h + 16, 0);
      h[0] = 0x324f4142;
      h[1] = 0x00020001;
      h[2] = job;
      h[3] = ++seq;
      h[4] = offset;
      h[5] = n;
      h[7] = (offset + n == reference.size());
      h[8] = reference.size();
      h[9] = p.m;
      h[10] = p.n;
      for (unsigned i = 0; i < n; ++i) {
        float x = float(reference[offset + i]);
        uint32_t w;
        std::memcpy(&w, &x, 4);
        memory[784 + i] = w;
        h[6] += w;
      }
      if (fault == "sum")
        h[6]++;
      if (fault == "job")
        h[2]++;
      if (fault == "offset")
        h[4]++;
      if (fault == "last")
        h[7] ^= 1;
      if (fault == "count")
        h[5]--;
      if (fault == "nan") {
        memory[784] = 0x7fc00000;
        h[6] = 0;
        for (unsigned i = 0; i < n; ++i)
          h[6] += memory[784 + i];
      }
      if (fault == "sequence" && offset)
        h[3]--;
      lastCount = n;
      flags |= 8;
    } else {
      flags &= ~8U;
      flags |= 16;
      flags &= ~1U;
    }
    event();
  }

public:
  std::string fault;
  unsigned recovered = 0, events = 0;
  Model(const Packed &packed, const std::vector<double> &x) : p(packed), reference(x) {}
  uint32_t reg(uint32_t b) {
    if (b == 4)
      return flags | (flags & (4 | 8 | 16) ? 128 : 0);
    if (b == 8)
      return 0x3241424d;
    if (b == 12)
      return 0x00020001;
    if (b == 0x58)
      return (736U << 16) | 240;
    if (b == 0x5c)
      return 1;
    if (b == 0x2c)
      return phase;
    if (b == 0x10 || b == 0x44)
      return fault == "terminal_job" && b == 0x44 ? job + 1 : job;
    if (b == 0x14)
      return responseSeq;
    if (b == 0x18)
      return fault == "response" ? 1 : 0;
    if (b == 0x48)
      return fault == "terminal" ? 10 : 0;
    if (b == 0x20 || b == 0x28)
      return reference.size();
    if (b == 0x24)
      return offset;
    if (b == 0x50)
      return p.n;
    if (b == 0x54)
      return p.e;
    if (b >= 0x30 && b <= 0x3c)
      return memory[768 + 3 + (b - 0x30) / 4];
    return 0;
  }
  void readWords(uint32_t b, uint32_t *w, uint32_t n) {
    need(b >= 0xc00 && b / 4 + n <= 1024 && (flags & 8), "model read bounds");
    std::copy(memory + b / 4, memory + b / 4 + n, w);
  }
  void writeWords(uint32_t b, const uint32_t *w, uint32_t n) {
    need(!(flags & (2 | 4 | 16)) && b / 4 + n <= 768, "model write bounds");
    std::copy(w, w + n, memory + b / 4);
  }
  uint32_t allocateTag() {
    return ++nextTag;
  }
  void command(uint32_t c) {
    if (c == 8) {
      need(flags & 4, "model missing response");
      flags &= ~4U;
      return;
    }
    if (c == 16) {
      need((flags & 16) && !(flags & 8) && offset == reference.size(),
           "model early terminal clear");
      flags = 0;
      phase = 0;
      return;
    }
    need(c == 1, "model command");
    need(memory[0] == 0x3241424c && memory[1] == 0x20000, "model descriptor");
    for (unsigned i = 11; i < 32; ++i)
      need(memory[i] == 0, "model reserved");
    uint32_t op = memory[2], n = memory[5], sum = 0;
    need(n <= 736, "model chunk bound");
    for (unsigned i = 0; i < n; ++i)
      sum += memory[32 + i];
    need(sum == memory[6], "model input checksum");
    if (op == 1 || op == 3) {
      need(n == 0 && memory[4] == 0, "model BEGIN");
      if (op == 1) {
        job = memory[3];
        offset = 0;
        flags = 1;
        phase = 1;
        pass = 1;
      } else {
        need(phase == 8, "model replay phase");
        pass = 2;
      }
      need(memory[7] == p.m && memory[8] == p.n && memory[9] == p.e && memory[10] == p.u,
           "model dimensions");
      loaded = 0;
    } else {
      need(op == (pass == 1 ? 2U : 4U) && memory[3] == job, "model DATA");
      need(loaded + n <= p.words.size(), "model stream bound");
      need(std::equal(memory + 32, memory + 32 + n, p.words.begin() + loaded),
           "model record mismatch");
      loaded += n;
    }
    responseSeq = memory[4];
    if (fault == "timeout") {
      flags |= 2;
      return;
    }
    flags |= 4;
    event();
    if (loaded == p.words.size()) {
      if (pass == 1 && p.n)
        phase = 8;
      else {
        phase = 0;
        publish();
      }
    }
  }
  void ack(uint32_t sequence) {
    need((flags & 8) && sequence == memory[771], "model ACK");
    offset += lastCount;
    flags &= ~8U;
    publish();
  }
  void waitEvent(unsigned ms) {
    event();
    if (fault == "timeout") {
#ifdef _WIN32
      Sleep(ms);
#else
      std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
    }
  }
  void rearmIfQuiet() {
    if (!(flags & (4 | 8 | 16)))
      armed = true;
  }
  bool recover() noexcept {
    ++recovered;
    flags = 0;
    phase = 0;
    armed = true;
    return true;
  }
};
static void protocolTests(const System &s, const std::vector<double> &cpu) {
  Packed p = pack(s);
  for (uint32_t chunk : {13U, 127U, 736U}) {
    Model t(p, cpu);
    Options o;
    o.chunkWords = chunk;
    o.timeoutMs = 10000;
    auto a = execute(t, p, o);
    auto b = execute(t, p, o);
    need(a.x.size() == cpu.size() && b.x.size() == cpu.size() && t.events > 0,
         "model complete/consecutive/IRQ");
    std::cout << "MODEL_PASS chunk=" << chunk << " blocks=" << a.stats.blocks << " consecutive=2\n";
  }
  for (const std::string fault : {"sum", "job", "offset", "last", "count", "nan", "sequence",
                                  "response", "terminal", "terminal_job", "timeout", "cancel"}) {
    if (fault == "sequence" && cpu.size() <= 240)
      continue;
    Model t(p, cpu);
    t.fault = fault;
    Options o;
    o.timeoutMs = fault == "timeout" ? 5 : 10000;
    if (fault == "cancel")
      o.cancelAfterSubmits = 2;
    bool rejected = false;
    try {
      execute(t, p, o);
    } catch (const std::exception &) {
      rejected = true;
    }
    need(rejected && t.recovered == 1, "model bad candidate not discarded/recovered");
    t.fault = "";
    o.timeoutMs = 10000;
    o.cancelAfterSubmits = 0;
    need(execute(t, p, o).x.size() == cpu.size(), "model post-error recovery");
    std::cout << "MODEL_REJECT_AND_RECOVER " << fault << '\n';
  }
}
#ifndef BA_V2_MODEL_ONLY
int main(int argc, char **argv) {
  try {
    need(argc >= 3, "usage: fixture pack INPUT OUTPUT | test INPUT SOLUTION | device INPUT "
                    "SOLUTION DEV OUTPUT metrics|LIMIT [repeat] [chunk] [cancel_after_submits]");
    std::string mode = argv[1];
    System s = loadCapture(argv[2]);
    Packed p = pack(s);
    if (mode == "pack") {
      need(argc == 4, "pack arguments");
      writeHex(argv[3], p.words);
      std::cout << "{\"scale\":" << p.scale << ",\"words\":" << p.words.size() << ",\"M\":" << p.m
                << ",\"N\":" << p.n << ",\"E\":" << p.e << "}\n";
      return 0;
    }
    need(argc >= 4, "solution required");
    auto cpu = loadSolution(argv[3], captureSequence(argv[2]), 6 * s.m + 3 * s.n);
    if (mode == "test") {
      protocolTests(s, cpu);
      std::cout << std::setprecision(17) << "CPU_REFERENCE_RESIDUAL " << residual(s, cpu) << '\n';
      return 0;
    }
    need(mode == "device" && argc >= 7 && argc <= 10, "device arguments");
    std::string limitArg = argv[6];
    bool metrics = limitArg == "metrics";
    size_t parsed = 0;
    double limit = metrics ? 0 : std::stod(limitArg, &parsed);
    need(metrics || parsed == limitArg.size(), "invalid explicit threshold text");
    need(metrics || (std::isfinite(limit) && limit > 0), "explicit residual threshold required");
    unsigned repeat = argc > 7 ? parseUnsigned(argv[7], 1, 1000) : 1;
    need(repeat > 0 && repeat <= 1000, "repeat limit");
    Options o;
    if (argc > 8)
      o.chunkWords = parseUnsigned(argv[8], 1, 736);
    if (argc > 9)
      o.cancelAfterSubmits = parseUnsigned(argv[9], 0, 100000000);
    const char *timeout = std::getenv("BA_V2_FIXTURE_TIMEOUT_MS");
    if (timeout && *timeout)
      o.timeoutMs = parseUnsigned(timeout, 1, 600000);
    auto device = openLinuxDevice(argv[4]);
    for (unsigned i = 0; i < repeat; ++i) {
      const auto start = std::chrono::steady_clock::now();
      auto r = execute(*device, p, o);
      double transportMs = std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - start).count();
      double norm = residual(s, r.x), difference = 0;
      std::vector<uint32_t> words;
      for (size_t k = 0; k < r.x.size(); ++k) {
        difference = std::max(difference, std::fabs(r.x[k] - cpu[k]));
        float f = float(r.x[k]);
        uint32_t w;
        std::memcpy(&w, &f, 4);
        words.push_back(w);
      }
      std::string out = argv[5];
      if (repeat > 1)
        out += "." + std::to_string(i);
      writeHex(out, words);
      std::cout << std::setprecision(17) << "LINUX_FIXTURE job=" << r.job << " count=" << r.x.size()
                << " blocks=" << r.stats.blocks << " scale=" << p.scale << " residual=" << norm
                << " irq_events_read=" << r.stats.events << " transfer_and_pl_ms=" << transportMs
                << " max_abs_vs_cpu=" << difference
                << " acceptance="
                << (metrics         ? "METRICS_ONLY_THRESHOLD_NOT_SET"
                    : norm <= limit ? "EXPLICIT_LIMIT_MET"
                                    : "EXPLICIT_LIMIT_FAILED")
                << '\n';
      need(metrics || norm <= limit, "numeric threshold failed");
    }
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FIXTURE_FAIL " << e.what() << '\n';
    return 1;
  }
}
#endif
