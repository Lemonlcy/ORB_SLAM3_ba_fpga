// Explicit board-only lifecycle tests. This program never claims host model results.
#include "../../Thirdparty/g2o/g2o/core/ba_v2/ddr_transport.h"
#include <fstream>
using namespace g2o::ba_v2;
static void need(bool ok,const char*why){if(!ok)throw std::runtime_error(why);}
static std::vector<uint32_t> hex(const std::string&p){std::ifstream f(p);need(bool(f),"fixture open");std::vector<uint32_t>w;uint32_t x;while(f>>std::hex>>x)w.push_back(x);need(f.eof(),"hex parse");return w;}
int main(int argc,char**argv){try{
  need(argc==3,"ba_ddr_lifecycle DEVICE FIXTURE_DIR (nontrivial runtime for timeout)");
  int fd=open(argv[1],O_RDWR|O_CLOEXEC|O_NONBLOCK);need(fd>=0,"device open");
  struct Closer{int f;~Closer(){close(f);}} closer{fd};
  int second=open(argv[1],O_RDWR|O_CLOEXEC|O_NONBLOCK);need(second<0&&errno==EBUSY,"exclusive second open must reject");
  auto c=hex(std::string(argv[2])+"/config.hex"),input=hex(std::string(argv[2])+"/records.hex"),gold=hex(std::string(argv[2])+"/baremetal.hex");need(c.size()==6,"config");
  auto prep=[&](unsigned slot,unsigned timeout){ba_ddr_start a={};a.input=reinterpret_cast<uintptr_t>(input.data());a.input_bytes=input.size()*4;a.m=c[0];a.n=c[1];a.e=c[2];a.u=c[3];a.route=a.m==2?1:2;a.slot=slot;a.timeout_ms=timeout;need(ioctl(fd,BA_DDR_PREPARE,&a)==0,"PREPARE");return a;};
  auto start=[&](ba_ddr_start a){a.input=0;need(ioctl(fd,BA_DDR_START,&a)==0,"prepared START");return a;};
  auto finish=[&](const ba_ddr_start&a,bool expectError,bool stale){
    std::vector<uint32_t> out(gold.size());ba_ddr_finish f={};f.output=reinterpret_cast<uintptr_t>(out.data());f.output_bytes=out.size()*4;f.job=a.job;f.generation=a.generation;f.route=a.route;f.slot=a.slot;
    if(stale){++f.generation;need(ioctl(fd,BA_DDR_FINISH,&f)<0&&errno==ESTALE,"stale finish must be rejected");--f.generation;}
    auto end=std::chrono::steady_clock::now()+std::chrono::seconds(20);
    for(;;){if(ioctl(fd,BA_DDR_FINISH,&f)==0)break;need(errno==EAGAIN,"FINISH unexpected errno");need(std::chrono::steady_clock::now()<end,"terminal deadline; close will drain");pollfd p={fd,POLLIN,0};poll(&p,1,5);if(p.revents&POLLIN){uint32_t n;read(fd,&n,4);}}
    if(expectError)need(f.status!=0,"expected hardware error");else{need(f.status==0,"unexpected terminal error");need(out==gold,"gold mismatch");}
    std::cout<<"LIFECYCLE_RESULT job="<<a.job<<" gen="<<a.generation<<" slot="<<a.slot<<" status="<<f.status<<" location="<<f.location<<" exact="<<!expectError<<'\n';
  };
  auto a=prep(0,10000);start(a);
  // Slot0 immutable while running; only the other slot may be filled.
  ba_ddr_start overwrite=a;overwrite.input=reinterpret_cast<uintptr_t>(input.data());need(ioctl(fd,BA_DDR_PREPARE,&overwrite)<0&&errno==EBUSY,"active-slot overwrite must reject");
  auto b=prep(1,10000);finish(a,false,true);start(b);finish(b,false,true);
  for(unsigned i=0;i<6;++i){auto x=prep(i%2,10000);start(x);finish(x,false,false);}
  a=prep(0,10000);start(a);need(ioctl(fd,BA_DDR_CANCEL)==0,"immediate cancel (use sufficiently long fixture)");finish(a,true,false);
  a=prep(1,10000);start(a);finish(a,false,false);
  a=prep(0,1);start(a);finish(a,true,false);
  a=prep(1,10000);start(a);finish(a,false,false);
  auto saved=input[0];input[0]=0xffffffff;a=prep(0,10000);start(a);finish(a,true,false);input[0]=saved;
  a=prep(1,10000);start(a);finish(a,false,false);
  std::cout<<"LINUX_DDR_LIFECYCLE_PASS slots_stale_cancel_timeout_format_recovery\n";return 0;
}catch(const std::exception&e){std::cerr<<"LINUX_DDR_LIFECYCLE_FAIL "<<e.what()<<'\n';return 1;}}
