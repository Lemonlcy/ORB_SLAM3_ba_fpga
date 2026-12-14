# BA v2 Linux transport 优化记录（2026-10-27）

本轮修改 Linux 驱动及 g2o transport，保留 CPU 默认路径、纯视觉 Local BA 范围、LM damping/trial/accept-reject 语义及所有数值检查。未修改 Vivado、XSA、bitstream、启动镜像或设备树。

完整构建、执行命令、增量 diff、原始日志和分析结果位于 Windows：

`E:/Xilinx_workspace/ba_step_vitis/reports/linux_transport_opt_20261027_001`

独立 VM 构建目录：

`/home/zjf/ba_v2_cross_runs/20261027_transport_opt_JGbe6s`

已部署的独立 SD 运行目录：

`/ba_workspace/ba_cpu_stage_20261027_001/transport_opt_UCraEz`

## 修改及开关

1. 驱动 `fast_payload=1`：输入 payload 使用 32 位 `writel_relaxed` 连续写入，块边界执行屏障、同 BRAM 资源读回；descriptor、命令和 ACK 保持有序访问。一次最多 736 word，写入至读回期间禁止抢占，IRQ 保持启用。映射仍为设备内存，未使用普通 `memcpy`、64 位访问或可缓存映射。
2. 用户态 `ORB_BA_V2_COMBINED_SUBMIT=1`：通过新增 feature query 协商，将 payload、32-word header 和 SUBMIT 合并为一次 ioctl。驱动在独占锁内先检查格式、边界和可提交状态，再写入硬件。旧 ioctl 编码保持兼容。旧驱动 feature query 返回 ENOTTY 时，提交前选择原路径；提交中途出错则恢复并回 CPU，不重试部分提交。

两个开关默认均关闭，可分别撤销。`ORB_BA_V2_MODE` 默认仍为 `off`。本轮实验显式使用 `commit`、归一化残差 `<=1e-8`，不构成正式数值验收。

残差仍按原始 FP64 的 LM 阻尼后方程计算：

`||Ax-b||inf / (||A||inf * ||x||inf + ||b||inf)`。

输出须通过完整性、tag/块序号、checksum、有限值和残差校验，才可提交 `[xp,xl]`；传输、容量、取消、超时或数值失败均丢弃候选并走 CPU。

## 固定输入板上结果

Linux 为 `5.4.0-xilinx-v2020.1`，ABI `0x00020001`。BRAM 与控制器是独立设备树资源，由驱动分别映射。IRQ 通过 `platform_get_irq()` 获取，未硬编码裸机 ID。CPU 频率采样 `524999 kHz`，本轮未修改频率、调度优先级或 CPU 亲和性。

使用 16 条已保存的真实 ORB 输入，按 base / combined / fast / both / both / fast / combined / base 顺序回放，每种模式 32 个任务，共 128 个任务。所有输出与原 Linux 回放结果逐字一致，job tag 无重复。

| 模式 | 32 个任务传输与 PL 执行合计 | 相对 base 缩短 |
|---|---:|---:|
| base | 8605.17 ms | — |
| 仅合并 ioctl | 8549.30 ms | 0.65% |
| 仅快速 payload | 6734.96 ms | 21.73% |
| 两项同时启用 | 6673.85 ms | 22.44% |

仅快速 payload 的 `writeWords` 调用合计由 `2256.57 ms` 降至 `385.39 ms`，缩短约 82.9%。合并 ioctl 的 `submit_ms` 包含 payload、header 和命令，不能当作纯 BRAM 写入时间。所有组使用相同的可选逐调用计时；合并路径的计时包装次数更少，微小收益需谨慎解释。

等待时间合计约 `5904.27 -> 5895.12 ms`，基本不变。等待计时同时包含 PL 执行、进展事件、IRQ 和 Linux 调度，不能直接解释为硬件计算周期，也不能认定全是 IRQ 唤醒开销。本轮没有更改原 1 ms 有界 poll 策略；poll 会被 IRQ 提前唤醒。replay-ready 阶段没有独立 IRQ，不能改为无期限阻塞。

## 已执行验证及证据

- SDK GCC 9.2 AArch64 交叉构建 `libg2o`、fixture/profile 工具和内核模块通过；模块 vermagic 匹配运行内核。复用之前已通过的 `mono_tum`、ORB 和 DBoW2 动态库，新增 transport 的全部实现一起重建。`System` / `Attempt` 布局不变，原 ORB ELF 中不存在 `ba_v2::Transport` 符号。本轮未重新宣称完整 ORB 从零构建。
- native host gate / 协议模型测试通过，覆盖默认关闭、缺失/非法门限、严格门限拒收、CPU 保留、取消、独占和输入未改写。模型测试与板测分开记录。
- 板上 128 个固定任务，另加 chunk=127/13 各连续两次、736-word 常规提交，输出逐字一致。
- 新驱动在 fast=0/1 下 scratch 恢复、独占、边界拒收、level IRQ ACK/rearm、组合提交格式拒收/无 credit 拒收及 PL 错误恢复通过。
- 强制 1 ms deadline、主动取消、活跃传输中 SIGKILL，均未留下候选输出；随后任务输出正确，内核日志记录 owner close cleanup recovered=1。
- 空闲 2 秒 IRQ 计数保持不变。
- 新用户态在旧驱动上请求 combined 时，协商退回原路径，输出逐字一致。

固定输入证据见 `board_transport_tests.tar.gz`、`ab_validation.json`；构建证据见 `vm_build_evidence.tar.gz`，精确冻结源码见 `frozen_build_source.tar.gz`。`incremental.patch` 是相对于本次开始前目标文件快照的差异，不是相对于仓库 HEAD 的所有用户修改。

## 手动重测

仅在板上没有 ORB/fixture 占用设备时运行以下板测脚本。脚本会检查独占及空闲状态、切换本轮暂存模块并生成新日志；原启动镜像不变。固定输入脚本会执行故障注入，真实 ORB 脚本每轮可能运行约 10 分钟。

```bash
W=/ba_workspace/ba_cpu_stage_20261027_001
D="$W/transport_opt_UCraEz"
# 此目录已包含完成的日志。重测时应新建 transport_opt_* 目录，
# 从归档中的 opt_payload.tar.gz 解包运行文件并复制两个测试脚本，
# 再将新目录传给脚本；不要复制已有 ab_* / orb_* 结果目录。
```

脚本源码位于 `tools/ba_v2_linux/board/test_transport_opt.sh` 和 `test_orb_transport_opt.sh`。正常使用时需先确认驱动加载参数 `fast_payload=1`，再为单次进程显式设置 `ORB_BA_V2_COMBINED_SUBMIT=1`；仅设置用户态变量不会打开内核快速写入。

关闭优化时，在设备空闲后重新加载 `fast_payload=0` 的模块，并对程序设置 `ORB_BA_V2_COMBINED_SUBMIT=0` 或不设置该变量。关闭 FPGA 求解使用 `ORB_BA_V2_MODE=off`。旧运行目录、旧模块和旧日志全部保留。

## 60 帧真实 ORB 对照结果（10 月 28 日凌晨完成）

两轮使用相同 ELF、动态库、TUM1 设置、输入索引和 CPU 频率；仅切换驱动 fast 参数和用户态 combined 开关。两轮进程、tee、workflow 退出状态均为 0，各生成 9 个关键帧。轨迹行数、时间戳严格递增、所有值有限和单位四元数检查通过；两轮轨迹不同，未作等精度或轨迹验收声明。

| 项目 | base | fast + combined |
|---|---:|---:|
| 总耗时 | 580 s | 577 s |
| 平均 tracking | 6.94253 s | 6.92060 s |
| FPGA 提交次数 | 58 | 60 |
| 残差超限后回 CPU | 4 | 3 |
| 提交结果最大归一化残差 | 5.74630e-9 | 9.73973e-9 |
| 整个进程的 CPU Schur 调用 | 23 | 22 |

优化轮实测总耗时减少 0.52%，平均 tracking 减少 0.32%。这是单次顺序对照，且异步 LocalMapping 导致 BA 数量、规模、lambda 和轨迹不同，不能据此宣称建立了稳定的 ORB 整体加速，也不能把 22.44% 的固定输入传输收益当作帧率收益。

已接受提交的 backend 时间合计 `68.218 -> 60.589 s`，其中传输与 PL 时间 `62.610 -> 54.757 s`；这两组并非相同方程集合，且计时不含 adapter 提取/清理及被拒候选，所以这些合计只用于诊断。原始运行目录分别为 `logs/orb_v2_commit_RUyczj` 和 `logs/orb_v2_commit_Ksjyi7`。

最终设备空闲、IRQ 两秒计数稳定，所有暂存二进制和驱动 SHA256 校验通过。当前内存中加载本轮 `fast_payload=1` 模块；未修改开机自动加载配置，两个开关的源码默认值仍关闭。没有遗留 ORB 进程。

证据见 `board_orb_tests.tar.gz`、`orb_validation.json`、`final_probe.txt`。SD 完整归档通过以下指针定位：

```bash
cat /ba_workspace/ba_cpu_stage_20261027_001/logs/latest_transport_opt_validation_path.txt
```

下一步应区分等待中的 PL 运算和 Linux 唤醒成本，再决定是否做有界短轮询/IRQ 混合等待。当前数据不能证明等待主要由 Linux 唤醒造成。本轮未改该策略。正式数值验收、全数据集性能和统计重复对照仍未完成。
