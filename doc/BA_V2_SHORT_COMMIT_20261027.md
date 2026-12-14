# AXU15EG Linux v2 BA / ORB 实测记录 — 2026-10-27

## 本轮结论

**短序列功能链路已接通：真实单目 ORB Local BA 实际采用了 59 次 FPGA 增量，3 次残差超限后走原 CPU 求解，进程正常退出。** 该实验不等于正式数值验收，也未证明整段程序加速。

| 同一构建、同一 60 帧 RGB 输入 | 进程 / 工作流退出 | FPGA 行为 | 整段耗时 |
|---|---|---|---|
| CPU（运行模式 off） | 0 / 0 | BA IRQ 计数完全不变 | 590 s |
| shadow | 0 / 0 | 55 次完整 FPGA 解与 55 次 CPU 比较，保留 CPU | 581 s |
| commit，用户选定 `η <= 1e-8` | 0 / 0 | 59 次提交，3 次数值门限拒收后 CPU 回退 | 591 s |

`η = ||Hx-b||∞ / (||H||∞ ||x||∞ + ||b||∞)`，用未改写的 FP64 damped 原方程计算。提交的最大 `η=5.751847424115719e-9`。shadow 最大 `η=5.578526016579675e-8`，其中 1 个候选超过本次实验门限；shadow 不提交增量。

CPU Schur 记录为 81 条，commit 模式 CPU Schur 记录为 22 条，另外 59 次通过 FPGA 返回。该证据说明接入点确实绕过了对应 CPU Schur 求解路径。单次异步 SLAM 运行的关键帧和 BA 窗口会变化，以上耗时不能作为正式性能验收或稳定加速比。

三个运行均为 `rgbd_dataset_freiburg1_xyz` 的前 60 帧 RGB 单目、原始分辨率、TUM1 配置、1000 特征，headless。ELF、库、配置和输入索引的 SHA-256 一致。CPU 频率样本 524999 kHz，保持原 userspace 配置；Optimizer.cc 使用低内存 `-O1 -fno-inline`，不是经过优化的生产 CPU 基线。未减特征、截断矩阵或丢弃边。

## Linux 驱动及实际板测

运行内核 `5.4.0-xilinx-v2020.1`，AArch64，SD ext4 根文件系统。实际 DT 是分开的控制器 `0x80010000/0x10000` 和 BRAM `0x80000000/0x1000`。

驱动使用平台资源、`devm_ioremap_resource()`、内核 clock API 和 `platform_get_irq()`；没有用户态 `/dev/mem` 映射。通过明确的 `mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000` 指定已调查的未绑定 BRAM 节点，检查兼容字符串和精确资源范围。Linux 分配 virq **54**，`/proc/interrupts` 显示 GIC hwirq 121 / Level；没有将裸机 121 硬编码为 Linux IRQ。已平衡两路时钟引用，并串行化 ISR mask / 前台 rearm。

实际执行且有日志的检查：

- ID `0x3241424d`、ABI `0x00020001`、736/240-word 容量、BRAM latency 1。
- BRAM scratch 写入、读回、恢复；第二客户端 EBUSY；越界/未对齐 ioctl 拒收。
- 保留字错误 response 0x80，四轮 level IRQ / ACK / rearm，空闲计数稳定。
- 16 个真实捕获 trial 各回放两次，共 **32 个 Linux FPGA 任务**。全部输出逐字与第二次回放及旧裸机记录相同；不是用裸机结果替代 Linux 测试。该 16 trial 来自两次 BA 调用，不是 16 条独立轨迹。
- 127 / 13-word 分块、连续任务；显式取消后候选未生成，后续正常任务成功。
- 1 ms deadline 超时后候选未生成，后续正常任务成功。
- 持有设备的进程在 active job 中被 SIGKILL；内核记录 `initial_status=00000001 recovered=1`，后续正常任务成功。
- 校验和正确但类型非法的 typed record 被拒收（response 5、terminal `0x0003000a`），无输出；恢复后的正常回放成功。
- 真实 ORB off / shadow / commit 运行及 commit 后空闲检查。结束后 STATUS=0、kernel phase=0，提交实验后 IRQ 109504、计时实验后 IRQ 119134，分别在两秒内保持不变；细分回放后最终 IRQ 122302 也在两秒内保持不变，ORB 进程已退出。

Linux 16 组回放原方程残差范围 `4.257227054604901e-10..4.272012124336758e-9`，与 CPU 最大绝对差 `1.9939209803032654e-5`，最大相对无穷范数增量差约 `6.707e-4`。这些是度量，不是正式通过阈值。

## 软件改动与保护

开始前保存了 ORB git status、已有目标 diff 和目标文件副本；PetaLinux 项目不是 git 仓库，已保存配置、DT、内核身份快照。驱动在当前配置内核对象树的独立副本中编译。原内核 `.config`、`Module.symvers`、`utsrelease.h` 哈希复核未变。

本轮复用已有 v2 backend，完成 split-DT 驱动适配、安全 IRQ mask/rearm、BRAM restore 诊断、Linux 测试工具、隔离交叉构建与运行脚本，并增加默认关闭的计时日志。保留纯视觉 Local BA、LM damping 后 / CPU Schur 前接入；原 LM trial、accept/reject 和 CPU 回退路径保留。VIO、Tracking pose-only、Global BA、初始化不接入 FPGA。默认运行模式仍是 CPU；commit 要显式选择门限。

没有 reset / checkout / clean / stash，没有更换 Vivado/XSA/bitstream、DT、启动镜像、系统库或 CPU governor。最初的大包交互 here-document 串口传输未取得验证标志，已中止；未安装该包。改为定长 raw 传输后包和文件哈希通过，随后通过 SSH 传输。失败串口记录也保留在本目录。

## SSH 与 SD 工作区

电脑 PS 网口直连：Windows 保留 `110.65.45.15/24`，板卡临时添加 `110.65.45.16/24`，无新增默认网关；实际链路 1 Gbps，密码登录成功并核对 UART 公钥。

```powershell
ssh -o HostKeyAlgorithms=+ssh-rsa root@110.65.45.16
```

板卡 IP 重启后需重新设置，未写网络配置。COM11 已释放。工作区根目录：`/ba_workspace/ba_cpu_stage_20261027_001`。

- 功能运行包：`orb_v2_runtime_LQZzZ5/`。
- CPU / shadow / commit 完整日志：`logs/orb_v2_off_S4t38g/`、`logs/orb_v2_shadow_uFZTGm/`、`logs/orb_v2_commit_yBZPqa/`。
- 驱动回放日志：`linux_fpga_cQKOHP/`、`linux_diag_v2_iywBuv/`、`linux_support_f7nUoU/`。
- 本次提交脚本：`commit_support_Kp6Gzb/run_v2_smoke.sh`。
- 完整编译源码快照、未剥离 ELF、构建日志：`orb_v2_repro_sKUtun/`，逐文件哈希已通过。
- 计时诊断变体：`orb_v2_timing_THtw9V/`，独立运行，具体结果见 [计时报告](BA_V2_TIMING_20261027.md)：20 帧、30 组配对，工作流 exit 0。
- 传输细分诊断：`orb_v2_io_N3lxLr/`，16 组硬件回放 exit 0、输出逐字一致；该工具不执行现场 CPU 求解。
- 本目录报告、代码 diff、当前改动源码和验证原始数据也归档至 SD；`logs/latest_linux_fpga_validation_path.txt` 指向归档目录。

重新做本次实验：

```sh
W=/ba_workspace/ba_cpu_stage_20261027_001
R=$(cat "$W/logs/latest_orb_v2_runtime_path.txt")
S=$(cat "$W/logs/latest_commit_support_path.txt")
ORB_BA_V2_MAX_RESIDUAL=1e-8 bash "$S/run_v2_smoke.sh" "$R" commit 60
```

## 可复核证据与未完成项

本目录保存 `incremental_changes.patch`、`source_changes.json`、`orb_v2_cross_console.log`、两轮 module build 日志、UART 原始日志、SSH 执行命令及退出记录、`linux_fixture_validation.json`、`orb_shadow_validation.json`、`orb_commit_validation.json`、完整 `.tar.gz` 输出和轨迹。诊断命令用 `ps -C` 查不到已退出进程时会返回 1；实际验收以每次运行的 ORB / tee / workflow 三个退出码及内容核对为准。

轨迹均有限、时间单调、四元数范数接近 1。另做了稀疏关键帧与 GT 最近时间关联及逐运行 Sim(3) 拟合，仅供观察：CPU / shadow / commit RMSE 约 5.00 / 5.56 / 6.47 mm。仅 8–9 个关键帧，短路径接近共线，拟合和抽样存在局限，不是全轨迹或数值验收。

仍未完成：全 798 帧重复回归、Linux 最大容量合成回放、正式精度/轨迹标准、生产优化 CPU 基线及重复性能测量。当前短序列结果明确显示功能已通，但整段提速尚未达成；不能宣布 Linux 全面验收、数值验收或生产性能通过。
