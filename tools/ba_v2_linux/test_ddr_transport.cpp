// Host ioctl model: user transport checks only, NOT kernel or PL validation.
#include <sys/ioctl.h>
#include <poll.h>
#include <unistd.h>
#include <cstdarg>
#include <cerrno>
#include <cstring>
#include <iostream>
static int modelIoctl(int,unsigned long,...);
static int modelPoll(pollfd*,nfds_t,int){return 0;}
#define ioctl modelIoctl
#define poll modelPoll
#include "../../Thirdparty/g2o/g2o/core/ba_v2/ddr_transport.h"
#undef ioctl
#undef poll
using namespace g2o::ba_v2;
static ba_ddr_start active={};
static int fault=0,steps=0,cancelled=0,mappedStart=0;
static int modelIoctl(int,unsigned long op,...){
  va_list v;va_start(v,op);void* ptr=nullptr;if(op!=BA_DDR_CANCEL)ptr=va_arg(v,void*);va_end(v);
  if(op==BA_DDR_INFO){auto&a=*static_cast<ba_ddr_info*>(ptr);a={1,0x36414244,0x10000,15,4<<20,16<<20,40,7};return 0;}
  if(op==BA_DDR_START||op==BA_DDR_MAP_START){auto&a=*static_cast<ba_ddr_start*>(ptr);mappedStart=op==BA_DDR_MAP_START;a.job=19;a.generation=25;active=a;steps=0;cancelled=0;return 0;}
  if(op==BA_DDR_CANCEL){cancelled=1;return 0;}
  if(op==BA_DDR_FINISH){
    if(!steps++){errno=EAGAIN;return -1;}
    auto&a=*static_cast<ba_ddr_finish*>(ptr);a.words=6*active.m+3*active.n;a.status=cancelled?0x5a:(fault==1?0x56:0);a.checksum=0;
    auto* w=reinterpret_cast<uint32_t*>(uintptr_t(a.output));
    for(unsigned i=0;i<a.words;++i){w[i]=fault==3?0x7fc00000:0x3f800000;a.checksum+=w[i];}
    if(fault==2)++a.checksum;if(fault==4)++a.generation;return 0;
  }errno=ENOTTY;return -1;
}
int main(){try{
  Packed p={};p.m=2;p.n=0;p.words={0x11223344,0x55667788};Options o;o.timeoutMs=100;
  for(int i=0;i<2;++i){auto r=executeDdrFd(77,p,o);if(active.route!=1||active.slot!=unsigned(i)||r.x.size()!=12)throw std::runtime_error("route/slot/result");}
  p.m=3;auto r=executeDdrFd(77,p,o);if(active.route!=2||r.x.size()!=18)throw std::runtime_error("general route");
  uint32_t mapped[2]={};
  r=executeDdrFd(77,p,o,2,0,nullptr,0,mapped);
  if(!mappedStart||active.input||mapped[0]!=p.words[0]||mapped[1]!=p.words[1])throw std::runtime_error("mapped input start");
  PackedInfo view;view.m=p.m;view.n=p.n;view.e=p.e;view.u=p.u;view.scale=p.scale;view.wordCount=2;
  mappedStart=0;
  r=executeDdrView(77,view,mapped,2,o,2,0,nullptr,1,mapped);
  if(!mappedStart||active.input||active.slot!=1||mapped[0]!=p.words[0])throw std::runtime_error("direct mapped input start");
  int rejected=0;for(fault=1;fault<=4;++fault){try{executeDdrFd(77,p,o);}catch(const std::exception&){++rejected;}}
  fault=0;o.cancelAfterSubmits=1;try{executeDdrFd(77,p,o);}catch(const std::exception&){++rejected;}
  if(rejected!=5||!cancelled)throw std::runtime_error("fault checks");
  std::cout<<"HOST_DDR_TRANSPORT_MODEL_PASS route_slots_status_checksum_finite_identity_cancel; NO_KERNEL_OR_PL_TEST\n";return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
