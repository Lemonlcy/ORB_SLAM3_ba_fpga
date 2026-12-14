// Linux-only diagnostics. Negative modes deliberately send rejected input.
#include "../../Thirdparty/g2o/g2o/core/ba_v2/ioctl.h"
#include <cerrno>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <poll.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

static void need(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}
static void call(int fd, unsigned long op, void *arg = 0) {
  if (ioctl(fd, op, arg) < 0)
    throw std::runtime_error(std::string("ioctl: ") + std::strerror(errno));
}
static unsigned reg(int fd, unsigned offset) {
  ba_v2_reg r = {offset, 0};
  call(fd, BA_V2_READ_REG, &r);
  return r.value;
}
static void command(int fd, unsigned value) { call(fd, BA_V2_COMMAND, &value); }
static void awaitStatus(int fd, unsigned mask) {
  auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!(reg(fd, 4) & mask)) {
    need(std::chrono::steady_clock::now() < end, "negative-test status timeout");
    pollfd event = {fd, POLLIN, 0};
    int rc = poll(&event, 1, 1);
    need(rc >= 0 && !(event.revents & (POLLERR | POLLHUP | POLLNVAL)), "negative-test poll error");
    if (event.revents & POLLIN) {
      unsigned delta;
      need(read(fd, &delta, 4) == 4, "negative-test event read");
    }
  }
}
int main(int argc, char **argv) {
  int fd = -1;
  try {
    need(argc == 3, "usage: driver_check probe|features|scratch|exclusive|bounds|irq|format_error|combined /dev/ba_v2");
    std::string mode = argv[1];
    fd = open(argv[2], O_RDWR | O_CLOEXEC | O_NONBLOCK);
    need(fd >= 0, (std::string("open: ") + std::strerror(errno)).c_str());
    unsigned api = 0;
    call(fd, BA_V2_QUERY_API, &api);
    need(api == BA_V2_UAPI_VERSION, "UAPI version mismatch");
    need(reg(fd, 8) == 0x3241424d && reg(fd, 12) == 0x00020001, "ID/ABI mismatch");
    need(reg(fd, 0x58) == ((736U << 16) | 240U) && reg(fd, 0x5c) == 1, "mailbox capacity/latency");
    if (mode == "probe") {
      for (unsigned off = 4; off <= 0x5c; off += 4) {
        if (off == 0x40) continue;
        std::cout << "REG 0x" << std::hex << off << "=0x" << reg(fd, off) << std::dec << '\n';
      }
      std::cout << "LINUX_ID_ABI_CAPACITY_PASS\n";
    } else if (mode == "features") {
      unsigned features = 0;
      call(fd, BA_V2_QUERY_FEATURES, &features);
      std::cout << "LINUX_FEATURES value=" << features
                << " combined=" << bool(features & BA_V2_FEATURE_SUBMIT_CHUNK)
                << " fast_payload=" << bool(features & BA_V2_FEATURE_FAST_PAYLOAD) << '\n';
    } else if (mode == "scratch") {
      ba_v2_scratch s = {};
      call(fd, BA_V2_SCRATCH_TEST, &s);
      need(s.observed == s.pattern && s.restored == s.original, "BRAM write/read/restore");
      std::cout << "LINUX_BRAM_RESTORE_PASS original=0x" << std::hex << s.original
                << " pattern=0x" << s.pattern << " observed=0x" << s.observed
                << " restored=0x" << s.restored << std::dec << '\n';
    } else if (mode == "exclusive") {
      errno = 0;
      int second = open(argv[2], O_RDWR | O_CLOEXEC | O_NONBLOCK);
      int error = errno;
      if (second >= 0) close(second);
      need(second < 0 && error == EBUSY, "second client was not rejected EBUSY");
      std::cout << "LINUX_SINGLE_CLIENT_PASS\n";
    } else if (mode == "bounds") {
      ba_v2_reg badreg = {5, 0};
      need(ioctl(fd, BA_V2_READ_REG, &badreg) < 0 && errno == EINVAL, "unaligned register accepted");
      ba_v2_words badwords = {};
      badwords.count = 737;
      need(ioctl(fd, BA_V2_WRITE_WORDS, &badwords) < 0 && errno == EINVAL, "oversized write accepted");
      badwords.count = 1; badwords.offset = 0xbfc;
      need(ioctl(fd, BA_V2_READ_WORDS, &badwords) < 0 && errno == EINVAL, "input read window accepted");
      unsigned badcmd = 3;
      need(ioctl(fd, BA_V2_COMMAND, &badcmd) < 0 && errno == EINVAL, "unknown command accepted");
      need(reg(fd, 4) == 0, "bad ioctl changed hardware status");
      std::cout << "LINUX_IOCTL_REJECTION_PASS\n";
    } else if (mode == "format_error" || mode == "combined") {
      const bool combined = mode == "combined";
      if (combined) {
        unsigned features = 0;
        call(fd, BA_V2_QUERY_FEATURES, &features);
        need(features & BA_V2_FEATURE_SUBMIT_CHUNK, "missing combined feature");
        ba_v2_submit_chunk bad = {};
        bad.header[0] = 0x3241424c; bad.header[1] = 0x20000;
        bad.header[2] = 1; bad.header[3] = 1; bad.header[5] = 737;
        need(ioctl(fd, BA_V2_SUBMIT_CHUNK, &bad) < 0 && errno == EINVAL,
             "combined oversized count accepted");
        bad.header[5] = 0; bad.header[11] = 1;
        need(ioctl(fd, BA_V2_SUBMIT_CHUNK, &bad) < 0 && errno == EINVAL,
             "combined reserved word accepted");
        bad.header[11] = 0; bad.header[5] = 1;
        need(ioctl(fd, BA_V2_SUBMIT_CHUNK, &bad) < 0 && errno == EINVAL,
             "combined BEGIN payload accepted");
        need(reg(fd, 4) == 0, "combined rejection changed state");
      }
      unsigned job = 0;
      call(fd, BA_V2_ALLOC_TAG, &job);
      ba_v2_words h = {};
      h.count = 32;
      h.data[0] = 0x3241424c; h.data[1] = 0x00020000;
      h.data[2] = 1; h.data[3] = job; h.data[7] = 1; h.data[10] = 1;
      if (combined) {
        ba_v2_submit_chunk chunk = {};
        std::copy(h.data, h.data + 32, chunk.header);
        call(fd, BA_V2_SUBMIT_CHUNK, &chunk);
      } else {
        call(fd, BA_V2_WRITE_WORDS, &h);
        command(fd, 1);
      }
      awaitStatus(fd, 4);
      need(reg(fd, 0x10) == job && reg(fd, 0x14) == 0 && reg(fd, 0x18) == 0,
           "negative-test BEGIN response");
      if (combined) {
        ba_v2_submit_chunk pending = {};
        pending.header[0] = 0x3241424c; pending.header[1] = 0x20000;
        pending.header[2] = 2; pending.header[3] = job; pending.header[4] = 1;
        pending.header[5] = 2; pending.header[6] = pending.payload[0] = 99;
        need(ioctl(fd, BA_V2_SUBMIT_CHUNK, &pending) < 0 && errno == EBUSY,
             "combined overwrote pending response");
        need(reg(fd, 0x10) == job && reg(fd, 0x14) == 0 && reg(fd, 0x18) == 0,
             "combined pending rejection changed response");
      }
      command(fd, 8);
      call(fd, BA_V2_REARM);
      ba_v2_words payload = {};
      payload.offset = 0x80; payload.count = 2;
      payload.data[0] = 99; // Invalid typed-record type, with a valid transport checksum.
      if (!combined)
        call(fd, BA_V2_WRITE_WORDS, &payload);
      h = ba_v2_words(); h.count = 32;
      h.data[0] = 0x3241424c; h.data[1] = 0x00020000;
      h.data[2] = 2; h.data[3] = job; h.data[4] = 1;
      h.data[5] = 2; h.data[6] = 99;
      if (combined) {
        ba_v2_submit_chunk chunk = {};
        std::copy(h.data, h.data + 32, chunk.header);
        std::copy(payload.data, payload.data + 2, chunk.payload);
        call(fd, BA_V2_SUBMIT_CHUNK, &chunk);
      } else {
        call(fd, BA_V2_WRITE_WORDS, &h);
        command(fd, 1);
      }
      awaitStatus(fd, 4);
      unsigned response = reg(fd, 0x18);
      need(reg(fd, 0x10) == job && reg(fd, 0x14) == 1 && response == 5,
           "invalid record was not rejected with format code 5");
      command(fd, 8);
      call(fd, BA_V2_REARM);
      awaitStatus(fd, 16);
      unsigned terminal = reg(fd, 0x48);
      need(reg(fd, 0x44) == job && terminal != 0 && !(reg(fd, 4) & 8) && reg(fd, 0x20) == 0,
           "format failure produced a candidate or lost terminal");
      call(fd, BA_V2_RECOVER);
      need(reg(fd, 4) == 0, "format failure recovery not quiet");
      std::cout << "LINUX_RECORD_FORMAT_ERROR_RECOVERY_PASS job=" << job
                << " response=" << response << " terminal=" << terminal
                << " combined=" << combined << '\n';
    } else if (mode == "irq") {
      unsigned total = 0;
      for (unsigned i = 0; i < 4; ++i) {
        unsigned job = 0;
        call(fd, BA_V2_ALLOC_TAG, &job);
        ba_v2_words w = {};
        w.count = 32;
        w.data[0] = 0x3241424c; w.data[1] = 0x00020000;
        w.data[2] = 1; w.data[3] = job;
        w.data[7] = 1; w.data[10] = 1;
        w.data[11] = 1; // intentionally invalid reserved word: bridge response0x80
        call(fd, BA_V2_WRITE_WORDS, &w);
        command(fd, 1);
        pollfd event = {fd, POLLIN, 0};
        need(poll(&event, 1, 2000) == 1 && (event.revents & POLLIN), "IRQ poll timed out/error");
        unsigned delta = 0;
        need(read(fd, &delta, 4) == 4 && delta > 0, "IRQ event read");
        total += delta;
        unsigned status = reg(fd, 4);
        need((status & (4 | 128)) == (4 | 128) && !(status & (1 | 2 | 8 | 16)), "unexpected rejection status");
        need(reg(fd, 0x10) == job && reg(fd, 0x14) == 0 && reg(fd, 0x18) == 0x80, "response identity/code");
        command(fd, 8);
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (reg(fd, 4) & 128) {
          need(std::chrono::steady_clock::now() < end, "level IRQ did not clear");
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        call(fd, BA_V2_REARM);
        need(reg(fd, 4) == 0, "not quiet after ACK/rearm");
        std::cout << "LINUX_IRQ_CYCLE_PASS cycle=" << i << " job=" << job << " events=" << delta << '\n';
      }
      std::cout << "LINUX_LEVEL_IRQ_ACK_REARM_PASS events=" << total << '\n';
    } else {
      throw std::runtime_error("unknown mode");
    }
    close(fd);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "DRIVER_CHECK_FAIL " << e.what() << '\n';
    if (fd >= 0) { ioctl(fd, BA_V2_RECOVER, 0); close(fd); }
    return 1;
  }
}
