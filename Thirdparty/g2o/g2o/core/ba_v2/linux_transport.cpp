#include "linux_transport.h"
#include <algorithm>
#ifdef __linux__
#include "ioctl.h"
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
namespace g2o {
namespace ba_v2 {
class LinuxTransport : public Transport {
  int fd_ = -1;
  uint32_t events_ = 0;
  bool offline_ = false;
  bool combined_ = false;
  void call(unsigned long op, void *arg = 0) {
    if (offline_)
      throw std::runtime_error("ba_v2 device quarantined offline");
    if (::ioctl(fd_, op, arg) < 0)
      throw std::runtime_error(std::string("ba_v2 ioctl: ") + std::strerror(errno));
  }

public:
  explicit LinuxTransport(const std::string &path) {
    fd_ = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd_ < 0)
      throw std::runtime_error(std::string("ba_v2 open: ") + std::strerror(errno));
    try {
      uint32_t api = 0;
      call(BA_V2_QUERY_API, &api);
      if (api != BA_V2_UAPI_VERSION)
        throw std::runtime_error("driver UAPI mismatch");
      const char *setting = std::getenv("ORB_BA_V2_COMBINED_SUBMIT");
      if (setting && *setting && std::strcmp(setting, "0") && std::strcmp(setting, "1"))
        throw std::runtime_error("invalid ORB_BA_V2_COMBINED_SUBMIT");
      uint32_t features = 0;
      if (setting && std::strcmp(setting, "1") == 0) {
        if (::ioctl(fd_, BA_V2_QUERY_FEATURES, &features) < 0) {
          if (errno != ENOTTY)
            throw std::runtime_error(std::string("ba_v2 feature query: ") + std::strerror(errno));
          features = 0; // Older driver: retain the original submission path.
        }
        combined_ = (features & BA_V2_FEATURE_SUBMIT_CHUNK) != 0;
      }
      const char *timing = std::getenv("ORB_BA_V2_IO_TIMING");
      if (timing && std::strcmp(timing, "1") == 0)
        std::cerr << "[ba-v2] TRANSPORT combined=" << combined_
                  << " requested=" << (setting ? setting : "0")
                  << " queried_features=" << features << '\n';
    } catch (...) {
      ::close(fd_);
      fd_ = -1;
      throw;
    }
  }
  ~LinuxTransport() {
    if (fd_ >= 0)
      ::close(fd_);
  } // Driver release cancels/quarantines abandoned jobs.
  uint32_t reg(uint32_t byte) {
    ba_v2_reg r = {byte, 0};
    call(BA_V2_READ_REG, &r);
    return r.value;
  }
  void readWords(uint32_t offset, uint32_t *data, uint32_t count) {
    if (count > 256)
      throw std::runtime_error("output read bound");
    ba_v2_words w = {};
    w.offset = offset;
    w.count = count;
    call(BA_V2_READ_WORDS, &w);
    std::copy(w.data, w.data + count, data);
  }
  void writeWords(uint32_t offset, const uint32_t *data, uint32_t count) {
    if (count > 736)
      throw std::runtime_error("input write bound");
    ba_v2_words w = {};
    w.offset = offset;
    w.count = count;
    std::copy(data, data + count, w.data);
    call(BA_V2_WRITE_WORDS, &w);
  }
  void command(uint32_t value) {
    call(BA_V2_COMMAND, &value);
  }
  bool submitChunk(const uint32_t *header, const uint32_t *payload, uint32_t count) {
    if (!combined_)
      return false;
    if (!header || count > 736 || header[5] != count || (count && !payload))
      throw std::runtime_error("combined input bounds");
    ba_v2_submit_chunk chunk = {};
    std::copy(header, header + 32, chunk.header);
    if (count)
      std::copy(payload, payload + count, chunk.payload);
    call(BA_V2_SUBMIT_CHUNK, &chunk);
    return true;
  }
  void ack(uint32_t seq) {
    call(BA_V2_OUTPUT_ACK, &seq);
  }
  uint32_t allocateTag() {
    uint32_t tag = 0;
    call(BA_V2_ALLOC_TAG, &tag);
    return tag;
  }
  void waitEvent(unsigned ms) {
    pollfd p = {fd_, POLLIN, 0};
    int rc = ::poll(&p, 1, int(ms));
    if (rc < 0)
      throw std::runtime_error(errno == EINTR ? "wait interrupted" : "poll failed");
    if (rc > 0) {
      if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
        throw std::runtime_error("device offline");
      if (p.revents & POLLIN) {
        uint32_t event;
        ssize_t n = ::read(fd_, &event, 4);
        if (n == 4)
          events_ += event;
        else if (!(n < 0 && errno == EAGAIN))
          throw std::runtime_error("IRQ event read failed");
      }
    }
  }
  uint32_t eventCount() const {
    return events_;
  }
  void rearmIfQuiet() {
    call(BA_V2_REARM);
  }
  bool recover() noexcept {
    bool ok = ::ioctl(fd_, BA_V2_RECOVER, 0) == 0;
    if (!ok)
      offline_ = true;
    return ok;
  }
};
std::unique_ptr<Transport> openLinuxDevice(const std::string &path) {
  return std::unique_ptr<Transport>(new LinuxTransport(path));
}
} // namespace ba_v2
} // namespace g2o
#else
namespace g2o {
namespace ba_v2 {
std::unique_ptr<Transport> openLinuxDevice(const std::string &) {
  throw std::runtime_error("Linux driver transport unavailable on this host");
}
} // namespace ba_v2
} // namespace g2o
#endif
