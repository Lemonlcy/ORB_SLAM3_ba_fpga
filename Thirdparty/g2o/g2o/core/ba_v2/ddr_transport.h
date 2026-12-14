#ifndef BA_DDR_TRANSPORT_H
#define BA_DDR_TRANSPORT_H
#include "core.h"
#include "ddr_ioctl.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <unistd.h>
namespace g2o { namespace ba_v2 {
inline Result executeDdrView(int fd, const PackedInfo& p, const uint32_t* inputWords,
                           size_t inputWordCount, const Options& options,
                           uint32_t route = 0, uint32_t flags = 0,
                           ba_ddr_finish* metrics = nullptr, int selectedSlot = -1,
                           void* mappedInput = nullptr) {
  using Clock = std::chrono::steady_clock;
  ba_ddr_info info = {};
  if (ioctl(fd, BA_DDR_INFO, &info) || info.api != BA_DDR_UAPI_VERSION ||
      info.id != 0x36414244 || info.version != 0x10000 || info.capability != 15 ||
      (info.candidate != 6 && info.candidate != 7) || info.dma_bits != 40)
    throw std::runtime_error("DDR capability/driver mismatch");
  static unsigned next[2] = {0,0}; // Existing backend process-exclusive guard serializes calls.
  const unsigned chosen = route ? route : (p.m == 2 ? 1 : 2);
  if (chosen < 1 || chosen > 2 || flags > 1 || !options.timeoutMs ||
      options.timeoutMs > 600000 || !inputWords || !inputWordCount ||
      inputWordCount > (4U << 20) / 4)
    throw std::runtime_error("DDR request bounds");
  if (options.cancelled && options.cancelled()) throw std::runtime_error("optimizer stop requested");
  ba_ddr_start start = {};
  start.input = mappedInput ? 0 : reinterpret_cast<uintptr_t>(inputWords);
  start.input_bytes = inputWordCount * 4;
  start.m=p.m; start.n=p.n; start.e=p.e; start.u=p.u;
  start.route=chosen; start.slot=selectedSlot < 0 ? next[chosen-1]++ % 2 : selectedSlot;
  start.flags=flags; start.timeout_ms=options.timeoutMs;
  if (mappedInput && mappedInput != inputWords) std::memcpy(mappedInput, inputWords, start.input_bytes);
  if (ioctl(fd, mappedInput ? BA_DDR_MAP_START : BA_DDR_START, &start))
    throw std::runtime_error(std::string("DDR start: ") + std::strerror(errno));
  std::vector<uint32_t> words(6*p.m+3*p.n);
  ba_ddr_finish done = {};
  done.output=reinterpret_cast<uintptr_t>(words.data()); done.output_bytes=words.size()*4;
  done.job=start.job; done.generation=start.generation; done.route=start.route; done.slot=start.slot;
  auto deadline=Clock::now()+std::chrono::milliseconds(options.timeoutMs);
  bool cancelled=false;
  try {
    for (;;) {
      if (ioctl(fd, BA_DDR_FINISH, &done)==0) break;
      if (errno!=EAGAIN) throw std::runtime_error(std::string("DDR finish: ")+std::strerror(errno));
      bool stop=(options.cancelled && options.cancelled()) || options.cancelAfterSubmits || Clock::now()>=deadline;
      if (stop && !cancelled) {
        if (ioctl(fd, BA_DDR_CANCEL) && errno!=EINVAL)
          throw std::runtime_error("DDR cancel ioctl failed");
        cancelled=true; deadline=Clock::now()+std::chrono::seconds(2);
      } else if (cancelled && Clock::now()>=deadline)
        throw std::runtime_error("DDR drain deadline; driver retains/quarantines DMA");
      pollfd event={fd,POLLIN,0};
      int rc=poll(&event,1,2); // Bounded callback latency; terminal IRQ wakes promptly.
      if (rc<0 && errno!=EINTR) throw std::runtime_error("DDR poll failed");
      if (event.revents & (POLLERR|POLLHUP|POLLNVAL)) throw std::runtime_error("DDR device offline");
      if (event.revents & POLLIN) {uint32_t count; if (read(fd,&count,4)<0 && errno!=EAGAIN && errno!=EINTR) throw std::runtime_error("DDR event read failed");}
    }
  } catch (...) {
    ioctl(fd,BA_DDR_CANCEL); // Close/release is the final bounded drain fence; never force reset.
    throw;
  }
  if (metrics) *metrics=done;
  if (done.job!=start.job || done.generation!=start.generation || done.route!=start.route || done.slot!=start.slot)
    throw std::runtime_error("DDR terminal identity mismatch");
  if (cancelled || done.status || done.words!=words.size())
    throw std::runtime_error("DDR terminal error status="+std::to_string(done.status)+" location="+std::to_string(done.location));
  Result result;result.job=start.job;result.stats.submits=1;result.stats.blocks=1;
  uint32_t sum=0;
  for (auto w:words) {float v=wordFloat(w);if (!std::isfinite(v)) throw std::runtime_error("DDR nonfinite output");sum+=w;result.x.push_back(v);}
  if (sum!=done.checksum) throw std::runtime_error("DDR output checksum mismatch");
  if (options.cancelled && options.cancelled()) throw std::runtime_error("stop requested before DDR candidate return");
  return result;
}
inline Result executeDdrFd(int fd, const Packed& p, const Options& options,
                           uint32_t route = 0, uint32_t flags = 0,
                           ba_ddr_finish* metrics = nullptr, int selectedSlot = -1,
                           void* mappedInput = nullptr) {
  PackedInfo view;
  view.m=p.m; view.n=p.n; view.e=p.e; view.u=p.u; view.scale=p.scale;
  view.wordCount=p.words.size();
  return executeDdrView(fd,view,p.words.data(),p.words.size(),options,route,flags,
                        metrics,selectedSlot,mappedInput);
}
class LinuxDdrSession {
  int fd_ = -1;
  std::string path_;
  uint32_t features_ = 0;
  void* mapped_[2][2] = {{MAP_FAILED, MAP_FAILED}, {MAP_FAILED, MAP_FAILED}};
  unsigned next_[2] = {0, 0};
  void cleanup() noexcept {
    for (unsigned route=0;route<2;++route) for (unsigned slot=0;slot<2;++slot)
      if(mapped_[route][slot]!=MAP_FAILED) {munmap(mapped_[route][slot],route ? 4U<<20 : 1U<<20);mapped_[route][slot]=MAP_FAILED;}
    if(fd_>=0) {close(fd_);fd_=-1;}
  }
public:
  explicit LinuxDdrSession(const std::string& path) : path_(path) {
    fd_=open(path.c_str(),O_RDWR|O_CLOEXEC|O_NONBLOCK);
    if(fd_<0) throw std::runtime_error(std::string("DDR open: ")+std::strerror(errno));
    if (ioctl(fd_, BA_DDR_QUERY_SW_FEATURES, &features_)) {
      if (errno != ENOTTY) {int e=errno;close(fd_);fd_=-1;throw std::runtime_error(std::string("DDR feature query: ")+std::strerror(e));}
      features_ = 0;
    }
    if (features_ & BA_DDR_SW_MAPPED_INPUT) {
      for (unsigned route=0;route<2;++route) for (unsigned slot=0;slot<2;++slot) {
        const size_t bytes=route ? 4U<<20 : 1U<<20;
        const unsigned token=route ? BA_DDR_MMAP_GENERAL0_PGOFF+slot : BA_DDR_MMAP_SMALL0_PGOFF+slot;
        mapped_[route][slot]=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd_,off_t(token)*getpagesize());
        if(mapped_[route][slot]==MAP_FAILED) {int e=errno;cleanup();throw std::runtime_error(std::string("DDR input mmap: ")+std::strerror(e));}
      }
    }
  }
  ~LinuxDdrSession() {cleanup();}
  const std::string& path() const {return path_;}
  Result execute(const Packed& p,const Options& options) {
    const unsigned route=p.m==2 ? 1 : 2;
    const unsigned slot=next_[route-1]++%2;
    void* mapped=(features_&BA_DDR_SW_MAPPED_INPUT) ? mapped_[route-1][slot] : nullptr;
    return executeDdrFd(fd_,p,options,route,0,nullptr,slot,mapped);
  }
  template <class Writer>
  Result executePacked(uint32_t m, const Options& options, Writer& writer,
                       PackedInfo* packedInfo, bool* mappedDirect) {
    const unsigned route=m==2 ? 1 : 2;
    const unsigned slot=next_[route-1]++%2;
    const size_t capacityBytes=route==1 ? 1U<<20 : 4U<<20;
    void* mapped=(features_&BA_DDR_SW_MAPPED_INPUT) ? mapped_[route-1][slot] : nullptr;
    std::vector<uint32_t> fallback;
    uint32_t* output=nullptr;
    if(mapped) output=static_cast<uint32_t*>(mapped);
    else {fallback.resize(capacityBytes/4);output=fallback.data();}
    PackedInfo info=writer(output,capacityBytes/4);
    if(info.m!=m || !info.wordCount || info.wordCount>capacityBytes/4)
      throw std::runtime_error("DDR direct pack metadata");
    if(packedInfo) *packedInfo=info;
    if(mappedDirect) *mappedDirect=mapped!=nullptr;
    return executeDdrView(fd_,info,output,info.wordCount,options,route,0,nullptr,slot,mapped);
  }
};
inline std::unique_ptr<LinuxDdrSession>& linuxDdrSession() {
  static thread_local std::unique_ptr<LinuxDdrSession> session;
  return session;
}
inline Result executeLinuxDdr(const std::string& path,const Packed& p,const Options& options) {
  std::unique_ptr<LinuxDdrSession>& session=linuxDdrSession();
  if(!session || session->path()!=path) session.reset(new LinuxDdrSession(path));
  try {return session->execute(p,options);}
  catch (...) {session.reset();throw;}
}
template <class Writer>
inline Result executeLinuxDdrPacked(const std::string& path,uint32_t m,const Options& options,
                                    Writer writer,PackedInfo* packedInfo,bool* mappedDirect) {
  std::unique_ptr<LinuxDdrSession>& session=linuxDdrSession();
  if(!session || session->path()!=path) session.reset(new LinuxDdrSession(path));
  try {return session->executePacked(m,options,writer,packedInfo,mappedDirect);}
  catch (...) {session.reset();throw;}
}
} }
#else
namespace g2o { namespace ba_v2 {
inline Result executeLinuxDdr(const std::string&,const Packed&,const Options&) {throw std::runtime_error("Linux DDR unavailable");}
template <class Writer>
inline Result executeLinuxDdrPacked(const std::string&,uint32_t,const Options&,Writer,
                                    PackedInfo*,bool*) {throw std::runtime_error("Linux DDR unavailable");}
} }
#endif
#endif
