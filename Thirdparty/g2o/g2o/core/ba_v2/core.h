#ifndef G2O_BA_V2_CORE_H
#define G2O_BA_V2_CORE_H
#include <array>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>
namespace g2o {
namespace ba_v2 {
struct UBlock {
  uint32_t row, col;
  std::array<double, 36> a;
};
struct Edge {
  uint32_t pose;
  std::array<double, 18> b;
};
struct Point {
  std::array<double, 9> c;
  std::array<double, 3> bl;
  std::vector<Edge> edges;
};
struct System {
  uint32_t m = 0, n = 0, e = 0;
  double lambda = 0;
  // Set only by the checked sparse-matrix adapter. Fixture/test producers
  // leave this false so packInto performs its own complete numerical scan.
  double checkedMaximum = 0;
  bool checkedMaximumValid = false;
  std::vector<UBlock> u;
  std::vector<double> bp;
  std::vector<Point> points;
};
struct Packed {
  uint32_t m, n, e, u;
  int scale;
  std::vector<uint32_t> words;
};
struct PackedInfo {
  uint32_t m = 0, n = 0, e = 0, u = 0;
  int scale = 0;
  size_t wordCount = 0;
};
struct PackBreakdown {
  uint64_t validateScaleNs = 0;
  uint64_t emitNs = 0;
};
Packed pack(const System &s);
// Reuses output storage while rebuilding and validating every record/value.
// Intended for repeated LM trials on one thread; no topology or value cache.
void pack(const System &s, Packed &out);
void pack(const System &s, Packed &out, PackBreakdown *breakdown);
// Writes the complete typed-record stream directly to caller-owned storage.
// The function validates capacity before writing and returns the exact word
// count and metadata; no partial stream is accepted by the transport.
PackedInfo packInto(const System &s, uint32_t *words, size_t capacityWords,
                    PackBreakdown *breakdown = nullptr);
double residual(const System &s, const std::vector<double> &x);
System loadCapture(const std::string &path);
std::vector<double> loadSolution(const std::string &path, uint64_t sequence, uint32_t count);
uint64_t captureSequence(const std::string &path);
uint32_t floatWord(double value, int shift);
float wordFloat(uint32_t value);
struct Stats {
  uint32_t submits = 0, blocks = 0, events = 0;
  uint32_t terminal = 0;
};
class Transport {
public:
  virtual ~Transport() {}
  virtual uint32_t reg(uint32_t byte) = 0;
  virtual void readWords(uint32_t byte, uint32_t *data, uint32_t count) = 0;
  virtual void writeWords(uint32_t byte, const uint32_t *data, uint32_t count) = 0;
  virtual void command(uint32_t oneHot) = 0;
  virtual void ack(uint32_t sequence) = 0;
  virtual uint32_t allocateTag() = 0;
  virtual void waitEvent(unsigned milliseconds) = 0;
  virtual void rearmIfQuiet() = 0;
  virtual uint32_t eventCount() const {
    return 0;
  }
  virtual bool recover() noexcept = 0;
  // Optional all-in-one transport operation. False means no side effects;
  // execute then uses the original write payload/header/command sequence.
  virtual bool submitChunk(const uint32_t *, const uint32_t *, uint32_t) {
    return false;
  }
};
struct Options {
  unsigned timeoutMs = 240000;
  uint32_t chunkWords = 736;
  uint32_t cancelAfterSubmits = 0;
  std::function<bool()> cancelled;
};
struct Result {
  std::vector<double> x;
  Stats stats;
  uint32_t job = 0;
};
// Throws on any failure. No partially assembled vector is returned.
Result execute(Transport &t, const Packed &p, const Options &options);
} // namespace ba_v2
} // namespace g2o
#endif
