#include "core.h"
#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <set>
#if defined(__FAST_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)
#error BA_v2_requires_IEEE_floating_point_without_fast_math
#endif
namespace g2o {
namespace ba_v2 {
using PackClock = std::chrono::steady_clock;
static void require(bool ok, const char *reason) {
  if (!ok)
    throw std::runtime_error(reason);
}
float wordFloat(uint32_t value) {
  float x;
  static_assert(sizeof(x) == 4, "FP32 required");
  std::memcpy(&x, &value, 4);
  return x;
}
static uint32_t floatWordScaled(double value, int shift, double factor) {
  require(std::isfinite(value), "nonfinite FP64");
  // Multiplication by an exactly represented power of two has the same IEEE
  // value as ldexp for normal results, but lets pack() compute the factor once
  // per task instead of making one libm call per scalar.  Retain ldexp for an
  // extreme shift whose standalone factor cannot be represented.
  const double scaled = std::isfinite(factor) && factor != 0 ? value * factor : std::ldexp(value, shift);
  require(std::isfinite(scaled) && (value == 0 || scaled != 0), "FP64 scaling overflow/underflow");
  require(std::fabs(scaled) <= std::numeric_limits<float>::max(), "FP32 overflow");
  volatile float rounded = static_cast<float>(scaled);
  float f = rounded;
  uint32_t w;
  std::memcpy(&w, &f, 4);
  require((w & 0x7f800000U) != 0x7f800000U, "FP32 nonfinite");
  require(!((w & 0x7f800000U) == 0 && (w & 0x7fffffffU) != 0), "FP32 subnormal");
  require(value == 0 || (w & 0x7fffffffU) != 0, "FP32 zero underflow");
  return w;
}
static uint32_t floatWordPrepared(double value, int shift, double factor) {
  // packInto's checked first pass already proved input finiteness. A finite,
  // nonzero power-of-two factor and the selected maximum make overflow
  // impossible; retain the exact output bit gates for zero/subnormal/nonfinite.
  if (!std::isfinite(factor) || factor == 0)
    return floatWordScaled(value, shift, factor);
  volatile float rounded = static_cast<float>(value * factor);
  float f = rounded;
  uint32_t w;
  std::memcpy(&w, &f, 4);
  require((w & 0x7f800000U) != 0x7f800000U, "FP32 nonfinite");
  require(!((w & 0x7f800000U) == 0 && (w & 0x7fffffffU) != 0), "FP32 subnormal");
  require(value == 0 || (w & 0x7fffffffU) != 0, "FP32 zero underflow");
  return w;
}
uint32_t floatWord(double value, int shift) {
  return floatWordScaled(value, shift, std::ldexp(1.0, shift));
}
static void validate(const System &s) {
  require(s.m >= 1 && s.m <= 64 && s.n <= 4096 && s.e <= 32768 && s.e <= s.m * s.n,
          "unsupported capacity");
  require(s.bp.size() == 6 * s.m && s.points.size() == s.n && s.u.size() <= s.m * (s.m + 1) / 2,
          "invalid system dimensions");
  require(std::isfinite(s.lambda), "nonfinite lambda");
  // The v2 capacity is fixed at 64 poses.  A flat table avoids allocating one
  // red/black-tree node for every U block on every LM trial.
  std::array<unsigned char, 64 * 64> seen = {};
  std::vector<bool> diagonal(s.m, false);
  uint32_t e = 0;
  for (const auto &u : s.u) {
    require(u.row <= u.col && u.col < s.m, "U must be upper block triangular");
    const uint32_t key = u.row * 64 + u.col;
    require(!seen[key], "duplicate U");
    seen[key] = 1;
    if (u.row == u.col)
      diagonal[u.row] = true;
  }
  for (bool present : diagonal)
    require(present, "missing U diagonal");
  for (const auto &point : s.points) {
    int previous = -1;
    require(point.edges.size() <= s.m, "invalid degree");
    for (const auto &b : point.edges) {
      require(b.pose<s.m &&int(b.pose)> previous, "invalid/unsorted neighbor");
      previous = int(b.pose);
      ++e;
    }
  }
  require(e == s.e, "edge count mismatch");
}
PackedInfo packInto(const System &s, uint32_t *destination, size_t capacityWords,
                    PackBreakdown *breakdown) {
  const auto begin = PackClock::now();
  validate(s);
  double maximum = std::fabs(s.lambda);
  const auto visit = [&maximum](double x) {
    require(std::isfinite(x), "nonfinite FP64");
    maximum = std::max(maximum, std::fabs(x));
  };
  if (s.checkedMaximumValid) {
    require(std::isfinite(s.checkedMaximum) && s.checkedMaximum >= maximum,
            "invalid checked maximum");
    maximum=s.checkedMaximum;
  } else {
    for (double x : s.bp) visit(x);
    for (const auto &u : s.u) for (double x : u.a) visit(x);
    for (const auto &p : s.points) {
      for (double x : p.c) visit(x);
      for (double x : p.bl) visit(x);
      for (const auto &b : p.edges) for (double x : b.b) visit(x);
    }
  }
  require(maximum > 0, "all-zero system");
  PackedInfo out;
  out.m = s.m; out.n = s.n; out.e = s.e; out.u = uint32_t(s.u.size());
  out.scale = 16 - int(std::floor(std::log2(maximum)));
  out.wordCount = 40 * size_t(out.u) + 9 * size_t(s.m) +
      16 * size_t(s.n) + 19 * size_t(s.e) + 2;
  require(destination && out.wordCount <= capacityWords, "typed-record output capacity");
  const auto scaled = PackClock::now();
  const double scaleFactor = std::ldexp(1.0, out.scale);
  struct Rounding {
    int old;
    Rounding() : old(std::fegetround()) {
      require(old != -1 && std::fesetround(FE_TONEAREST) == 0, "cannot set FP rounding");
    }
    ~Rounding() {
      std::fesetround(old);
    }
  } rounding;
  // Hardware consumes lower-triangular row-major U records, whereas g2o
  // exposes upper-triangular column-major blocks.  Index pointers instead of
  // copying, transposing and sorting every 36-double block.  Conversion below
  // still emits the exact original typed-record order and FP32 words.
  std::vector<const UBlock *> lower(size_t(s.m) * (s.m + 1) / 2, nullptr);
  for (const auto &u : s.u) {
    const uint32_t row = u.col;
    const uint32_t col = u.row;
    lower[row * (row + 1) / 2 + col] = &u;
  }
  size_t at = 0;
  auto put = [&](uint32_t value) { destination[at++] = value; };
  for (const UBlock *source : lower) {
    if (!source)
      continue;
    const UBlock &u = *source;
    put(1); put(38); put(u.col); put(u.row);
    if (u.row == u.col) {
      for (double x : u.a)
        put(floatWordPrepared(x, out.scale, scaleFactor));
    } else {
      for (int c = 0; c < 6; ++c)
        for (int r = 0; r < 6; ++r)
          put(floatWordPrepared(u.a[c + 6 * r], out.scale, scaleFactor));
    }
  }
  for (uint32_t pose = 0; pose < s.m; ++pose) {
    put(2); put(7); put(pose);
    for (unsigned r = 0; r < 6; ++r)
      put(floatWordPrepared(s.bp[6 * pose + r], out.scale, scaleFactor));
  }
  for (uint32_t i = 0; i < s.n; ++i) {
    const auto &p = s.points[i];
    put(3); put(uint32_t(14 + 19 * p.edges.size())); put(i); put(uint32_t(p.edges.size()));
    for (double x : p.c)
      put(floatWordPrepared(x, out.scale, scaleFactor));
    for (double x : p.bl)
      put(floatWordPrepared(x, out.scale, scaleFactor));
    for (const auto &b : p.edges) {
      put(b.pose);
      for (double x : b.b)
        put(floatWordPrepared(x, out.scale, scaleFactor));
    }
  }
  put(4); put(0);
  require(at == out.wordCount, "typed-record output length");
  const auto emitted = PackClock::now();
  if (breakdown) {
    breakdown->validateScaleNs = std::chrono::duration_cast<std::chrono::nanoseconds>(scaled - begin).count();
    breakdown->emitNs = std::chrono::duration_cast<std::chrono::nanoseconds>(emitted - scaled).count();
  }
  return out;
}
void pack(const System &s, Packed &out, PackBreakdown *breakdown) {
  // Compute the exact protocol length from bounded dimensions, resize once,
  // then use the same checked emitter as direct mmap packing.
  const size_t capacity = 40 * s.u.size() + 9 * size_t(s.m) +
      16 * size_t(s.n) + 19 * size_t(s.e) + 2;
  out.words.resize(capacity);
  const PackedInfo info = packInto(s, out.words.data(), out.words.size(), breakdown);
  out.m=info.m; out.n=info.n; out.e=info.e; out.u=info.u; out.scale=info.scale;
  out.words.resize(info.wordCount);
}
void pack(const System &s, Packed &out) {
  pack(s, out, nullptr);
}
Packed pack(const System &s) {
  Packed out;
  pack(s, out);
  return out;
}
double residual(const System &s, const std::vector<double> &x) {
  validate(s);
  require(x.size() == 6 * s.m + 3 * s.n, "solution count mismatch");
  for (double v : x)
    require(std::isfinite(v), "nonfinite candidate");
  std::vector<double> r(x.size(), 0), rows(x.size(), 0), b = s.bp;
  for (const auto &p : s.points)
    b.insert(b.end(), p.bl.begin(), p.bl.end());
  for (size_t i = 0; i < r.size(); ++i)
    r[i] = -b[i];
  for (const auto &u : s.u)
    for (unsigned a = 0; a < 6; ++a)
      for (unsigned c = 0; c < 6; ++c) {
        double v = u.a[a + 6 * c];
        r[6 * u.row + a] += v * x[6 * u.col + c];
        rows[6 * u.row + a] += std::fabs(v);
        if (u.row != u.col) {
          r[6 * u.col + c] += v * x[6 * u.row + a];
          rows[6 * u.col + c] += std::fabs(v);
        }
      }
  for (unsigned i = 0; i < s.n; ++i) {
    const auto &p = s.points[i];
    unsigned base = 6 * s.m + 3 * i;
    for (unsigned a = 0; a < 3; ++a)
      for (unsigned c = 0; c < 3; ++c) {
        double v = p.c[a + 3 * c];
        r[base + a] += v * x[base + c];
        rows[base + a] += std::fabs(v);
      }
    for (const auto &edge : p.edges)
      for (unsigned a = 0; a < 6; ++a)
        for (unsigned c = 0; c < 3; ++c) {
          double v = edge.b[a + 6 * c];
          r[6 * edge.pose + a] += v * x[base + c];
          r[base + c] += v * x[6 * edge.pose + a];
          rows[6 * edge.pose + a] += std::fabs(v);
          rows[base + c] += std::fabs(v);
        }
  }
  double an = 0, xn = 0, bn = 0, rn = 0;
  for (size_t i = 0; i < x.size(); ++i) {
    require(std::isfinite(r[i]) && std::isfinite(rows[i]), "residual overflow");
    an = std::max(an, rows[i]);
    xn = std::max(xn, std::fabs(x[i]));
    bn = std::max(bn, std::fabs(b[i]));
    rn = std::max(rn, std::fabs(r[i]));
  }
  // The exact homogeneous zero solution has zero backward error, although
  // ||A||*||x|| + ||b|| is zero. All candidate/row finiteness checks ran above.
  if (xn == 0 && bn == 0 && rn == 0)
    return 0;
  double scale = std::max(an, std::max(bn, rn));
  if (scale == 0)
    return 0;
  double denom = (an / scale) * xn + bn / scale;
  require(std::isfinite(denom) && denom > 0, "invalid residual denominator");
  double answer = (rn / scale) / denom;
  require(std::isfinite(answer), "nonfinite residual");
  return answer;
}
// No unchecked host-endian reads: the FP64 fixture format is always little endian.
class Reader {
  std::vector<unsigned char> bytes;
  size_t at = 0;

public:
  explicit Reader(const std::string &path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    require(bool(f), "cannot open fixture");
    f.seekg(0, std::ios::end);
    auto n = f.tellg();
    require(n >= 4 && n <= 64 * 1024 * 1024, "fixture size outside limit");
    f.seekg(0);
    bytes.resize(size_t(n));
    f.read(reinterpret_cast<char *>(bytes.data()), n);
    require(bool(f), "fixture read failure");
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < bytes.size() - 4; ++i) {
      crc ^= bytes[i];
      for (int bit = 0; bit < 8; ++bit)
        crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
    }
    size_t tail = bytes.size() - 4;
    uint32_t want = 0;
    for (int i = 0; i < 4; ++i)
      want |= uint32_t(bytes[tail + i]) << (8 * i);
    require((crc ^ 0xffffffffU) == want, "fixture CRC mismatch");
    bytes.resize(tail);
  }
  uint64_t integer(unsigned n) {
    require(at + n <= bytes.size(), "truncated fixture");
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i)
      v |= uint64_t(bytes[at++]) << (8 * i);
    return v;
  }
  uint32_t u32() {
    return uint32_t(integer(4));
  }
  uint64_t u64() {
    return integer(8);
  }
  double f64() {
    uint64_t w = u64();
    double x;
    std::memcpy(&x, &w, 8);
    require(std::isfinite(x), "fixture nonfinite");
    return x;
  }
  void header(bool input) {
    const char *magic = input ? "BAFP64I" : "BAFP64O";
    for (int i = 0; i < 8; ++i)
      require(integer(1) == uint8_t(magic[i]), "fixture magic mismatch");
    require(u32() == 1 && u32() == 0x01020304, "fixture version mismatch");
  }
  void end() {
    require(at == bytes.size(), "trailing fixture bytes");
  }
};
uint64_t captureSequence(const std::string &path) {
  Reader r(path);
  r.header(true);
  return r.u64();
}
System loadCapture(const std::string &path) {
  Reader r(path);
  r.header(true);
  r.u64();
  System s;
  s.m = r.u32();
  s.n = r.u32();
  s.e = r.u32();
  uint32_t u = r.u32();
  require(s.m >= 1 && s.m <= 64 && s.n <= 4096 && s.e <= 32768 && u <= 2080,
          "fixture exceeds v2 capacity");
  s.lambda = r.f64();
  uint32_t pd = r.u32(), ld = r.u32();
  require(pd == 6 * s.m && ld == 3 * s.n, "fixture scalar dimensions");
  std::set<uint32_t> pids, lids;
  for (unsigned i = 0; i < s.m; ++i)
    require(pids.insert(r.u32()).second, "duplicate pose ID");
  for (unsigned i = 0; i < s.n; ++i)
    require(lids.insert(r.u32()).second, "duplicate point ID");
  for (unsigned i = 0; i < pd; ++i)
    s.bp.push_back(r.f64());
  for (unsigned i = 0; i < u; ++i) {
    UBlock b;
    b.row = r.u32();
    b.col = r.u32();
    for (double &v : b.a)
      v = r.f64();
    s.u.push_back(b);
  }
  for (unsigned i = 0; i < s.n; ++i) {
    Point p;
    uint32_t degree = r.u32();
    require(degree <= s.m, "fixture degree");
    for (double &v : p.c)
      v = r.f64();
    for (double &v : p.bl)
      v = r.f64();
    for (unsigned k = 0; k < degree; ++k) {
      Edge e;
      e.pose = r.u32();
      for (double &v : e.b)
        v = r.f64();
      p.edges.push_back(e);
    }
    s.points.push_back(p);
  }
  r.end();
  validate(s);
  return s;
}
std::vector<double> loadSolution(const std::string &path, uint64_t sequence, uint32_t count) {
  Reader r(path);
  r.header(false);
  require(r.u64() == sequence, "solution sequence mismatch");
  require(r.u32() == 1 && r.u32() == count, "CPU reference failed or wrong length");
  std::vector<double> x(count);
  for (double &v : x)
    v = r.f64();
  r.end();
  return x;
}
Result execute(Transport &t, const Packed &p, const Options &o) {
  require(p.m >= 1 && p.m <= 64 && p.n <= 4096 && o.chunkWords >= 1 && o.chunkWords <= 736 &&
              o.timeoutMs > 0,
          "invalid execute configuration");
  require(!p.words.empty() && p.words.size() <= 771906, "invalid record length");
  Result out;
  const uint32_t total = 6 * p.m + 3 * p.n;
  out.x.reserve(total);
  bool touched = false, terminal = false;
  uint32_t lastBlock = 0;
  bool haveBlock = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(o.timeoutMs);
  auto check = [&]() {
    require(std::chrono::steady_clock::now() < deadline, "mailbox timeout");
    require(!o.cancelled || !o.cancelled(), "mailbox cancelled");
    require(!o.cancelAfterSubmits || out.stats.submits < o.cancelAfterSubmits, "test cancellation");
  };
  auto service = [&]() {
    check();
    uint32_t status = t.reg(4);
    while (status & 8) {
      uint32_t h[16];
      t.readWords(0xc00, h, 16);
      require(h[0] == 0x324f4142 && h[1] == 0x00020001 && h[2] == out.job, "output identity");
      require(h[3] != 0 && (!haveBlock || (lastBlock != 0xffffffffU && h[3] == lastBlock + 1)),
              "output sequence");
      require(h[4] == out.x.size() &&
                  h[5] == std::min<uint32_t>(240, total - uint32_t(out.x.size())) && h[5] != 0,
              "output offset/count");
      require(h[8] == total && h[9] == p.m && h[10] == p.n, "output dimensions");
      for (int i = 11; i < 16; ++i)
        require(h[i] == 0, "output reserved word");
      require(h[7] == uint32_t(h[4] + h[5] == total), "output last flag");
      for (unsigned i = 0; i < 4; ++i)
        require(t.reg(0x30 + 4 * i) == h[3 + i], "output register/header mismatch");
      std::vector<uint32_t> data(h[5]);
      t.readWords(0xc40, data.data(), h[5]);
      uint32_t sum = 0;
      for (uint32_t w : data) {
        sum += w;
        float x = wordFloat(w);
        require(std::isfinite(x), "nonfinite PL output");
        out.x.push_back(double(x));
      }
      require(sum == h[6], "output checksum");
      t.ack(h[3]);
      lastBlock = h[3];
      haveBlock = true;
      ++out.stats.blocks;
      check();
      status = t.reg(4);
    }
    if (status & 16) {
      require(t.reg(0x44) == out.job, "terminal job mismatch");
      out.stats.terminal = t.reg(0x48);
      require(out.stats.terminal == 0 && !(status & 32), "PL terminal error");
      terminal = true;
    }
    t.rearmIfQuiet();
    return status;
  };
  auto pause = [&]() {
    check();
    t.waitEvent(1);
  };
  try {
    require(t.reg(8) == 0x3241424d && t.reg(12) == 0x00020001, "hardware ID/ABI mismatch");
    require(t.reg(0x58) == ((736U << 16) | 240U) && t.reg(0x5c) == 1, "hardware limits mismatch");
    require((t.reg(4) & 0xff) == 0 && !(t.reg(0x2c) & 16), "device not quiescent");
    out.job = t.allocateTag();
    require(out.job != 0, "invalid allocated tag");
    auto chunk = [&](uint32_t op, size_t offset, uint32_t count, uint32_t seq) {
      check();
      uint32_t status = service();
      require(!(status & (2 | 4 | 16 | 64)), "submit state invalid");
      uint32_t h[32] = {0};
      h[0] = 0x3241424c;
      h[1] = 0x00020000;
      h[2] = op;
      h[3] = out.job;
      h[4] = seq;
      h[5] = count;
      if (op == 1 || op == 3) {
        h[7] = p.m;
        h[8] = p.n;
        h[9] = p.e;
        h[10] = p.u;
      }
      for (unsigned i = 0; i < count; ++i)
        h[6] += p.words[offset + i];
      touched = true;
      if (!t.submitChunk(h, count ? p.words.data() + offset : 0, count)) {
        if (count)
          t.writeWords(0x80, p.words.data() + offset, count);
        t.writeWords(0, h, 32);
        t.command(1);
      }
      ++out.stats.submits;
      for (;;) {
        status = service();
        if (status & 4) {
          require(t.reg(0x10) == out.job && t.reg(0x14) == seq && t.reg(0x18) == 0,
                  "input response job/seq/code");
          t.command(8);
          t.rearmIfQuiet();
          break;
        }
        require(!terminal, "terminal before input ACK");
        pause();
      }
    };
    auto pass = [&](uint32_t begin, uint32_t data) {
      chunk(begin, 0, 0, 0);
      uint32_t seq = 1;
      for (size_t at = 0; at < p.words.size();) {
        require(seq != 0xffffffffU, "input sequence exhausted");
        uint32_t n = std::min<size_t>(o.chunkWords, p.words.size() - at);
        chunk(data, at, n, seq++);
        at += n;
      }
    };
    pass(1, 2);
    if (p.n) {
      while ((t.reg(0x2c) & 15) != 8) {
        require(!terminal, "terminal before replay");
        service();
        pause();
      }
      pass(3, 4);
    }
    while (!terminal || out.x.size() != total) {
      service();
      if (!terminal || out.x.size() != total)
        pause();
    }
    uint32_t status = service();
    require(!(status & (1 | 2 | 4 | 8 | 32 | 64)), "invalid completion status");
    require(t.reg(0x20) == total && t.reg(0x24) == total && t.reg(0x28) == total,
            "produced/drained/expected mismatch");
    require(t.reg(0x50) == p.n && t.reg(0x54) == p.e, "replayed count mismatch");
    require(out.stats.blocks == (total + 239) / 240, "output block count mismatch");
    t.command(16);
    require((t.reg(4) & 255) == 0, "IRQ or terminal not cleared");
    t.rearmIfQuiet();
    out.stats.events = t.eventCount();
    return out;
  } catch (const std::exception &e) {
    if (touched && !t.recover())
      throw std::runtime_error(std::string(e.what()) + "; recovery failed: device offline");
    throw;
  } catch (...) {
    if (touched)
      t.recover();
    throw;
  }
}
} // namespace ba_v2
} // namespace g2o
