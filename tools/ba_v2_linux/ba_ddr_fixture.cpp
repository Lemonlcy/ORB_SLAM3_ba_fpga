#include "../../Thirdparty/g2o/g2o/core/ba_v2/ddr_transport.h"
#include <fstream>
#include <iomanip>
#include <sstream>
#include <signal.h>
using namespace g2o::ba_v2;
static volatile sig_atomic_t stopped=0;
static void stop(int){stopped=1;}
static std::vector<uint32_t> hex(const std::string& name){
  std::ifstream f(name); if(!f)throw std::runtime_error("open "+name);
  std::vector<uint32_t> v;uint32_t w;while(f>>std::hex>>w)v.push_back(w);
  if(!f.eof())throw std::runtime_error("bad hex "+name);
  return v;
}
int main(int argc,char**argv){try{
  static_assert(sizeof(ba_ddr_start)==56,"stable AArch64/compat start layout");
  static_assert(sizeof(ba_ddr_finish)==176,"stable finish layout");
  if(argc<2)throw std::runtime_error("info DEVICE | replay DEVICE FIXTURE_DIR ROUTE FLAGS REPEAT OUTPUT_PREFIX | capture DEVICE INPUT_BAF64 SOLUTION_BAF64 GOLD_HEX ROUTE FLAGS REPEAT OUTPUT_PREFIX");
  std::string mode=argv[1];
  if(mode=="validate" && argc==3){auto cfg=hex(std::string(argv[2])+"/config.hex"),w=hex(std::string(argv[2])+"/records.hex"),gold=hex(std::string(argv[2])+"/baremetal.hex");
    if(cfg.size()!=6||cfg[4]!=w.size()||gold.size()!=6*cfg[0]+3*cfg[1])throw std::runtime_error("fixture sizes");
    uint32_t sum=0;for(auto x:w)sum+=x;if(sum!=cfg[5])throw std::runtime_error("fixture checksum");
    if(w.size()!=40*cfg[3]+9*cfg[0]+16*cfg[1]+19*cfg[2]+2)throw std::runtime_error("TLV length");
    std::ifstream capture(std::string(argv[2])+"/input.baf64",std::ios::binary);
    if(capture){auto packed=pack(loadCapture(std::string(argv[2])+"/input.baf64"));if(packed.words!=w||packed.m!=cfg[0]||packed.n!=cfg[1]||packed.e!=cfg[2]||packed.u!=cfg[3])throw std::runtime_error("FP64 to TLV differs from frozen fixture");}
    std::cout<<"OFFLINE_FIXTURE_LAYOUT_OK M="<<cfg[0]<<" N="<<cfg[1]<<" E="<<cfg[2]<<" words="<<w.size()<<"\n";return 0;}
  if(argc<3)throw std::runtime_error("missing device");
  int fd=open(argv[2],O_RDWR|O_CLOEXEC|O_NONBLOCK);if(fd<0)throw std::runtime_error(std::strerror(errno));
  struct Close{int fd;~Close(){close(fd);}} closer{fd};
  if(mode=="info"&&argc==3){ba_ddr_info i={};if(ioctl(fd,BA_DDR_INFO,&i))throw std::runtime_error(std::strerror(errno));std::cout<<"DDR_INFO api="<<i.api<<" candidate="<<i.candidate<<" id="<<std::hex<<i.id<<" version="<<i.version<<" caps="<<i.capability<<std::dec<<" dma_bits="<<i.dma_bits<<" small="<<i.small_bytes<<" general="<<i.general_bytes<<"\n";return 0;}
  Packed p={};System system;std::vector<double> cpu;std::vector<uint32_t> gold;unsigned route,flags,repeats;std::string prefix;
  if(mode=="replay"&&argc==8){auto cfg=hex(std::string(argv[3])+"/config.hex");if(cfg.size()!=6)throw std::runtime_error("config size");
    p.m=cfg[0];p.n=cfg[1];p.e=cfg[2];p.u=cfg[3];p.words=hex(std::string(argv[3])+"/records.hex");gold=hex(std::string(argv[3])+"/baremetal.hex");
    uint32_t sum=0;for(auto w:p.words)sum+=w;if(cfg[4]!=p.words.size()||sum!=cfg[5])throw std::runtime_error("fixture checksum");
    route=std::stoul(argv[4]);flags=std::stoul(argv[5]);repeats=std::stoul(argv[6]);prefix=argv[7];
  }else if(mode=="capture"&&argc==10){system=loadCapture(argv[3]);p=pack(system);cpu=loadSolution(argv[4],captureSequence(argv[3]),6*p.m+3*p.n);gold=hex(argv[5]);route=std::stoul(argv[6]);flags=std::stoul(argv[7]);repeats=std::stoul(argv[8]);prefix=argv[9];
  }else throw std::runtime_error("invalid fixture arguments");
  if(repeats<1||repeats>100||gold.size()!=6*p.m+3*p.n)throw std::runtime_error("repeat/gold bounds");
  signal(SIGINT,stop);signal(SIGTERM,stop);
  std::ofstream csv(prefix+".csv");if(!csv)throw std::runtime_error("CSV open");
  csv<<"repeat,job,generation,route,slot,wall_ms,input_copy_ms,doorbell_irq_ms,irq_handler_ms,finish_after_irq_ms,total_cycles,frontend_cycles,Rbytes,Wbytes,ARstall,Rwait,Wstall,Bwait,replay_cycles,parser_starved,phase8_cycles,residual,max_cpu_abs\n"<<std::setprecision(17);
  for(unsigned j=0;j<repeats;++j){Options options;options.timeoutMs=240000;options.cancelled=[](){return bool(stopped);};ba_ddr_finish m={};
    auto begin=std::chrono::steady_clock::now();auto result=executeDdrFd(fd,p,options,route,flags,&m);
    double wall=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    std::ofstream out(prefix+"_"+std::to_string(j)+".hex");if(!out)throw std::runtime_error("hex open");unsigned errors=0;
    for(size_t k=0;k<gold.size();++k){uint32_t w=floatWord(result.x[k],0);out<<std::hex<<std::setw(8)<<std::setfill('0')<<w<<'\n';errors+=w!=gold[k];}
    if(!out)throw std::runtime_error("hex write");
    if(errors)throw std::runtime_error("word differences="+std::to_string(errors));
    double res=cpu.empty()?0:residual(system,result.x),delta=0;for(size_t k=0;k<cpu.size();++k)delta=std::max(delta,std::abs(cpu[k]-result.x[k]));
    bool irq=m.irq_entry_ns>=m.doorbell_ns && m.irq_end_ns>=m.irq_entry_ns;
    csv<<j<<','<<m.job<<','<<m.generation<<','<<m.route<<','<<m.slot<<','<<wall<<','<<m.input_copy_ns/1e6<<',';
    if(irq)csv<<(m.irq_entry_ns-m.doorbell_ns)/1e6<<','<<(m.irq_end_ns-m.irq_entry_ns)/1e6<<','<<(m.finish_ns-m.irq_end_ns)/1e6;else csv<<"NA,NA,NA";
    for(auto c:m.counters) { csv<<','<<c; }
    csv<<',';if(!cpu.empty())csv<<res;else csv<<"NA";csv<<',';if(!cpu.empty())csv<<delta;else csv<<"NA";csv<<'\n';csv.flush();
    std::cout<<"DDR_WORD_COMPARE_PASS job="<<m.job<<" generation="<<m.generation<<" route="<<m.route<<" slot="<<m.slot<<" words="<<gold.size()<<" wall_ms="<<wall<<" diagnostic_only=1\n";
  }return 0;
}catch(const std::exception&e){std::cerr<<"DDR_FIXTURE_FAIL "<<e.what()<<'\n';return 1;}}
