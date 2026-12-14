# BA v2 Linux / ORB backend — implementation and validation record

2026-10-26。硬件基线ABI=0x00020001，保持当前v2 bit/XSA不变。本文是本次软件接入说明，不能替代已有板测报告。

## 当前状态：必须区分

- 已保存原仓库HEAD、git status、完整既有tracked diff及目标文件快照，位于E:/Xilinx_workspace/ba_step_vitis/reports/linux_orb_v2_20261026_001/。未reset/checkout/clean/stash，未删除数据/旧build。
- 已读LINUX_ORB_V2_HW_HANDOFF_001.md、mailbox/record-loader/capture合约和实际Python转换器/裸机固件。
- COM11被动读取2秒无输出，零字节发送；尚未获得板上Linux shell/SSH、运行内核/config/DT或IRQ证据。用户说明将在Ubuntu VM编译、后续SD启动；这不是目标Linux调查结果。
- 已实现默认关闭的g2o后端、独立打包/原方程残差、可注入transport的mailbox状态机、Linux字符设备client、fixture工具及platform driver源码草案。
- 主机16条已板测捕获：C++ records和scale与原Python转换产物逐字一致；协议模型检查分块/连续/坏包/超时/取消恢复。最大容量和degree64/零度点/非对称上三角块转置/no-points有合成测试。
- 使用Vitis2020.1随附GCC9.2 AArch64 Linux交叉工具链，编译了实际Linux用户态fixture；对g2o BlockSolver_6_3钩子做了AArch64语法实例化检查。不是完整ORB构建，也未在目标板运行。
- 内核driver尚未用实际内核头文件构建/加载；DT未修改。Linux fixture、真实IRQ/取消、真实ORB对比均未执行。旧ORB退出139问题仍未定位，不宣称ORB基线完整通过。
- 本次没有任何bitstream/XSA/Vivado/PetaLinux镜像/SD写入操作。

## 1. 分层与g2o语义

源码：Thirdparty/g2o/g2o/core/ba_v2/。

- core.h/.cpp：保存完整FP64稀疏U/C/B/bp/bl；校验容量/索引/有限值；按prepare_ba_v2_capture.py计算scale=16-floor(log2(max_abs))，max包含lambda；FE_TONEAREST转换FP32，拒绝溢出、零下溢和次正规值。U上三角块转置映射为规范下三角并按三角编号排序；缺失块不新增记录，不丢零块或边。统一缩放H和b，所以输出x不需乘回scale。
- execute()：两遍BEGIN/DATA，输入736word上限；所有ACK/replay/terminal等待都处理240word输出。检查job、seq、header、sum、count、last、保留字、produced/drained/expected和replayed N/E。候选只存临时vector。取消/错误/超时后走transport恢复，失败将device隔离。
- linux_transport：通过专用ioctl/read/poll访问，不使用/dev/mem或用户态volatile mmap。驱动负责readl/writel和内存顺序。
- backend：同进程atomic独占+驱动跨进程独占。只在完整成功、全有限和明确残差门限通过后返回commit候选。否则原CPU分支使用未经改变的H/b。
- block_solver.hpp：仅Traits::PoseDim=6、LandmarkDim=3且纯视觉Local BA的LM scope命中；位置在本trial setLambda之后、CPU Schur改写之前。上层lambda重试、[xp,xl]顺序、gain/accept/reject保持原实现。失败不把残缺_x当成功。
- context：仅在编译启用v2且运行模式非off时，允许独立于capture目录建立已有Local BA作用域。Global BA、初始化、Tracking和惯性模式仍排除。
- 如同时设置ORB_BA_FPGA_CAPTURE_DIR，强制走shadow并保留CPU结果，避免把PL输出冒充CPU黄金文件。

## 2. 开关与数值门限

编译开关：ORB_SLAM3_BA_V2_FPGA，默认OFF；与旧ORB_SLAM3_SCHUR_FPGA及CPU-reference专用构建互斥。新增ORB_SLAM3_ISOLATED_OUTPUTS使新build输出不覆盖源目录旧.so/示例。

运行环境变量：

|变量|行为|
|---|---|
|ORB_BA_V2_MODE|off（默认）、shadow、commit|
|ORB_BA_V2_DEVICE|默认/dev/ba_v2|
|ORB_BA_V2_MAX_RESIDUAL|必须为正有限值；commit无该值直接CPU回退，连设备都不打开|
|ORB_BA_V2_TIMEOUT_MS|默认240000，允许1..600000；不是旧v1的1ms watchdog|

shadow运行硬件但始终使用CPU解，记录FPGA残差及同trial CPU增量最大绝对差。mode=off不调用设备。容量/转换/设备/协议/超时/取消/精度错误都会回原CPU。采集器仍默认关闭。

残差定义与既有validator一致：||H*x-b||inf / (||H||inf*||x||inf+||b||inf)，使用未缩放FP64原系统。全部输出先验证完整/finite，再计算此量。非有限/零分母不作为通过。

正式数值标准仍未定义。已有16条板测残差最大约4.27e-9；1e-8只能作为开发试验候选，需shadow样本、CPU增量差、LM代价与轨迹进一步确认。没有默认写入这个值。测试程序中的1e-4、1e-30只用于模拟门控的通过/拒绝分支，不是部署门限；模型输出不是PL数值验收。

## 3. 先只读调查目标Linux

在AXU15EG已经启动的Linux shell执行，而不是Ubuntu编译VM：

    sh survey_target.sh > ba_v2_linux_survey.log 2>&1

脚本位于tools/ba_v2_linux/，只读uname/os-release/model、interrupts、iomem、UIO sysfs/config、平台资源、DT和dmesg；不加载模块、不devmem、不改设备树/时钟/镜像。若dtc不可用，保留相关DT原始属性字节。

需要补充PetaLinux工程路径/版本、当前system.dtb及DTS来源、启动PL来源/bitstream hash、匹配的SDK/sysroot和内核build目录。Linux IRQ必须由当前DT及platform_get_irq解析；BSP的121不写入DTS。

## 4. driver/DT选择（草案，尚未部署）

优先专用platform driver：tools/ba_v2_linux/driver/ba_v2_platform.c。其API基于Linux4.9常见接口编写；该版本只是源码API参考，不是目标内核判定。真实kernel版本未知，因此需适配并编译后才能加载。

DT必须提供下列事实，当前不生成带猜测IRQ的可部署overlay：

- compatible="ba,mailbox-v2"；reg-names="control","mailbox"。
- 控制资源start=0x80010000、至少0x60字节（硬件窗口64KiB）；mailbox start=0x80000000、size恰好0x1000。
- address/size cells沿实际parent编码；保留/检查已有节点，不能与旧UIO或其他driver重复绑定同资源。
- interrupt-parent、interrupts由实际DT/XSA导出核对；IRQ必须LEVEL_HIGH，驱动从platform_get_irq获得。没有硬编码121。
- 一个真实可管理的clock，clock-names="s_axi_aclk"。驱动prepare_enable/disable_unprepare，不直接写PS时钟寄存器、不改频率。先核对复位释放/时钟实际来源和当前PL加载；probe读ID/ABI之前必须具备这些条件。

驱动通过misc字符设备/dev/ba_v2独占open，ioctl访问严格受限窗口/命令，read/poll返回IRQ事件增量。ISR只屏蔽IRQ并唤醒客户端；前台先drain输出并清response/terminal，STATUS.irq低后才rearm。提交不允许输入busy/rsp/terminal/cancelling状态；OUTPUT_ACK必须匹配seq。进程退出执行有界取消/排空/清理或quarantine；移除时online置false且open状态有引用保护。没有DMA或普通可缓存BRAM映射。

仅有源码，不提供自动install/insmod/DT写入动作。先取得实际内核，再用匹配SDK和KDIR显式构建：

    make -C tools/ba_v2_linux/driver KDIR=/实际目标内核build目录

32位compat结构没有指针字段；目标首轮使用AArch64用户态。设备权限需限制到受控使用者。旧/dev/mem工具或baremetal客户端不得并发使用。

## 5. Linux fixture：第一阶段实测入口

先source匹配PetaLinux的SDK环境，再构建（VM本机g++只能生成x86程序，不能直接放SD到A53运行）：

    bash tools/ba_v2_linux/build_fixture.sh

脚本支持SDK的CXX/CPPFLAGS/CXXFLAGS/LDFLAGS；SDK路径和参数不应含空格。交叉构建产物需检查ELF架构及动态链接依赖与板上sysroot一致。本次reports里的GCC9.2构建产物仅证明能交叉编译，没有确认可部署到当前Linux。

fixture命令：

    ba_v2_fixture pack INPUT.input.baf64 records.hex
    ba_v2_fixture test INPUT.input.baf64 CPU.solution.baf64
    ba_v2_fixture device INPUT.input.baf64 CPU.solution.baf64 /dev/ba_v2 output.hex metrics 2 736

pack/test是主机离线检查（test使用明确标注的协议模型，不访问硬件）。device才访问实际Linux驱动，metrics只统计，不宣称数值达标。最后两个参数2/736表示同FD连续两次任务和chunk字数；可另跑127/13以覆盖跨边界。输出hex为实际收集的FP32位模式。

取消检查（真实M2/N877数据，第一段DATA后中止）：

    ba_v2_fixture device INPUT.input.baf64 CPU.solution.baf64 /dev/ba_v2 unused.hex metrics 1 736 2

预期显式非零退出、reason=test cancellation；这本身还不等于恢复通过。随后再跑正常fixture并确认成功、driver未quarantine。还需验证关闭进程中途退出、多个client独占、响应和终态IRQ撤销、/proc/interrupts增量及无风暴。不要把主机Model测试当作上述Linux实测。

已有真实板测fixture来源为E:/Xilinx_workspace/ba_step_ip_dev/reports/vitis_real_orb_f1xyz_220557_v2/；原始捕获位于D:/Git/ORB_SLAM3_detailed_comments/Data/BA_capture_20261026_220557_zE8Wjk/records/。当前16条硬件回放证据仍引用原交接，Linux必须重新回放。

## 6. 最后才做ORB真实对比

Linux fixture/IRQ/取消验证后，再在独立目录编译：

    bash tools/ba_v2_linux/build_orb_backend.sh

其默认-j1/低内存，不覆盖CPU-reference build；编译时v2 ON但运行仍OFF。需使用匹配AArch64依赖/SDK；仅在Ubuntu16原生编译得到的x86版本可做CPU离线测试，无法访问板上PL。

在具有正确运行依赖/显示条件的目标Linux，按同数据/参数顺序跑off再shadow：

    bash tools/ba_v2_linux/run_orb_v2.sh off SETTINGS SEQUENCE
    bash tools/ba_v2_linux/run_orb_v2.sh shadow SETTINGS SEQUENCE

run脚本创建独立Data/BA_v2_*目录，记录binary hash、动态库、退出状态及fallback日志。禁止把“设备不存在因而CPU回退”当成硬件执行通过。

正式精度门限确定并通过shadow/轨迹比较后，操作者才显式设置ORB_BA_V2_MAX_RESIDUAL并选择commit。不能把1e-8候选或当前16条度量直接标为正式验收完成。原有退出139需保留诊断，不通过_exit或吞掉SIGSEGV掩盖。

## 7. 本次证据

E:/Xilinx_workspace/ba_step_vitis/reports/linux_orb_v2_20261026_001/：

- PLAN.md、status_before.txt、existing_user_changes.patch、before/：修改前状态/计划。
- host_fixture_results.json、check_fixtures.log、protocol_model_*.log：16条逐字对照/模型。
- synthetic_results.json：最大容量、degree64/零度点、offdiag/no_points、下溢拒收。
- test_backend_run.log：默认OFF/缺门限/严格拒绝/shadow/显式测试门限/互斥/取消/坏结果撤销。
- fixture_aarch64_compile.log、g2o_aarch64_syntax.log：交叉编译/模板实例化；driver未编译。
- 最终manifest/diff与验证汇总在同目录生成。

已执行的是主机测试和交叉编译。未执行任何目标Linux内核/DT调查命令、driver加载、Linux fixture或ORB板测。

## 8. API参考

- Linux4.9 IRQ API（源码参考，非目标版本推断）：https://github.com/torvalds/linux/blob/v4.9/include/linux/interrupt.h
- 所有数值/传输布局以实际交接、RTL和prepare_ba_v2_capture.py为准；旧内部record-loader文档中“尚未mailbox”是历史边界，不覆盖ABI0x00020001。
