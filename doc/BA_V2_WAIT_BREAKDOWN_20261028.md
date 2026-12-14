# Linux BA v2 等待时间细分实测（2026-10-28）

结论：本次固定输入回放中，“进入驱动 IRQ handler 到用户态 poll 返回”的合计只占 poll 等待时间约 **1.90%**。主要时间发生在 IRQ handler 开始之前或 poll 超时区间。不能把此前合并的 wait_ms 全部归因于 Linux 唤醒慢，也不能据此把其余时间全部称为纯 PL 运算。

## 实测条件与修改范围

- AXU15EG，运行内核 `5.4.0-xilinx-v2020.1`，ABI `0x00020001`；复用已验证的 fast_payload + combined submit。
- 原内核 `CONFIG_FTRACE`、`CONFIG_KPROBES`、`CONFIG_SCHEDSTATS` 均未启用；没有可用的 sched tracepoint 注册符号。因此本轮没有纯 scheduler run-queue 延迟。
- 新增可选、只读 `BA_V2_IRQ_SAMPLE` ioctl，返回 IRQ sequence、handler 入口及 wake_up 调用包围时间、采样时刻和状态/phase。驱动 `measure_irq` 参数默认关闭；开启时才采集时间戳。硬件地址、IRQ 获取及原协议处理不变。
- `wait_profile.c` 是用于**单线程 profile_transport fixture 工具**的诊断 LD_PRELOAD 库，记录原 poll 的参数、结果、CLOCK_MONOTONIC 和 CLOCK_THREAD_CPUTIME_ID，不更改 poll 的超时或返回值。不要把该诊断库直接用于多线程 ORB 性能测试。
- 未改 Vivado、XSA、bitstream、设备树、内核镜像、启动卡启动文件或 CPU 频率/亲和性。
- 实验结束后已恢复此前通过测试的原优化模块，`measure_irq` 不在当前模块中；没有遗留测试进程或 profiling preload。

## 96 个任务的对照回放

16 条固定真实 ORB 输入，依次执行 control / irq_only / profile / profile / irq_only / control，每种模式累计 32 个任务。control 为诊断模块但关闭时间戳，irq_only 仅开启 IRQ 时间戳，profile 额外开启 poll 观测。

全部 96 个输出与原 Linux 黄金输出逐字一致。IRQ ACK/rearm、独占、边界拒收、组合提交及格式错误恢复检查通过，空闲两秒无 IRQ 计数增长。

| 模式（32 个任务） | 传输及 PL 执行 | 相对 control 的测量扰动 |
|---|---:|---:|
| control | 6681.275 ms | — |
| 仅 IRQ 时间戳 | 6684.691 ms | +0.051% |
| IRQ + poll 详细测量 | 6735.167 ms | +0.807% |

因此下述结果是带约 0.8% 传输阶段扰动的诊断数据，不是替代此前无诊断工具的性能基线。

## poll 等待的互斥时间划分

32 个 profile 任务共采集 **9341 次 poll**，无样本丢弃、无 poll 错误，poll 本体墙钟时间合计 **5809.483 ms**。

| 互斥区间 | 时间 | 占全部 poll 时间 |
|---|---:|---:|
| poll 超时返回的完整区间（3006 次） | 3218.349 ms | 55.398% |
| 成功匹配新 IRQ 的 poll：进入 poll 至 IRQ handler 入口 | 2479.769 ms | 42.685% |
| 同一组 poll：IRQ handler 入口至 poll 返回 | 110.637 ms | 1.904% |
| 已有事件等其他立即就绪区间（76 次） | 0.728 ms | 0.013% |
| 合计 | 5809.483 ms | 100% |

6335 次就绪返回中，6259 次满足“前后 snapshot 恰好增加一个 IRQ，且 IRQ handler 入口位于 poll 调用区间内”，可做同事件匹配；未匹配的 76 次单列，未强行归类。

注意：超时返回并不等于 PL 整个区间都在运算，也不等于区间内全部是软件浪费。设备可能在两次检查之间已进展，或等待的阶段根本没有对应 IRQ。当前观测没有 PL assertion 时间戳，不能准确计算这部分可避免等待。

## IRQ 与唤醒延迟分布

| 测量区间 | 中位数 | P95 | P99 | 最大值 |
|---|---:|---:|---:|---:|
| IRQ handler 入口 → poll 返回（6259 次匹配） | 16.78 us | 19.12 us | 21.77 us | 2213.75 us |
| IRQ handler 入口 → wake_up 包围区间结束（6335 个观察样本） | 3.03 us | 5.56 us | 5.89 us | 8.35 us |

第二行累计 21.928 ms，是第一行相关路径中的子区间，**不能重复相加**。wake_up 包围区间本身累计 16.301 ms，包含边界锁及计时开销，也不应称为纯调度时间。

第一行同时包含 handler、唤醒、调度、系统调用返回等。它不包含 PL 发出 IRQ 至 CPU 进入 handler 的投递延迟。当前无法将“唤醒后的排队”和“syscall 返回”精确分开。

## CPU 与超时粒度

- poll 区间线程 CPU 计时合计约 **199.626 ms（3.44%）**，墙钟减去该估计约 **96.56%**，包含阻塞与可运行排队。不是纯 scheduler 排队占比。
- 当前内核未启用 `CONFIG_IRQ_TIME_ACCOUNTING`，线程 CPU 时钟还有内核记账误差；时钟前后包围开销使 97 个非常短的 poll 样本 CPU 计时略大于墙钟，分析保留了这个事实，没有把这类样本静默当成精确调度数据。
- 设置 1 ms 超时的 poll，超时返回中位数 **1070.005 us**，P99 **1075.46 us**。超过 1 ms 的部分包含 timer slack、系统调用/调度等，不能全部叫作调度延迟。
- 额外 snapshot 及观测开销约 84.714 ms，发生在 poll 本体计时之外。原 MeteredTransport 的 wait_ms 还包含这些开销及事件 read 等，profile 模式累计为 5954.445 ms，因此与本表的 5809.483 ms 不是同一计时边界。

按**进入 poll 前**读取的 phase 分类：phase0/LOAD 占 poll 时间 88.09%，phase8/REPLAY 占 11.32%，phase2/C_RUN 占 0.59%。这是入口状态分组，状态可在等待中改变，不能当成 PL 各阶段的真实执行周期占比。phase 命名根据仓库 `ba_v2_kernel.sv` 解读；本轮仅确认运行 ABI，未重新提取已加载 bitstream 的内部实现。

## 下一步的依据

本轮证据支持先调查 phase0 下每个输入 chunk 的消费、处理和 response 返回，而非先提升线程优先级或假定 Linux 唤醒占据大部分等待。若只消除本轮已测得的 post-IRQ 返回区间，也仅涉及约 1.9% 的 poll 等待时间；这不是整个程序的加速预测。

要获得纯 PL 运算、IRQ assertion→handler，以及纯 scheduler 排队三者的准确占比，分别需要硬件计数/时间戳及可用的 scheduler trace。当前不允许改 bitstream/启动镜像，本轮保留这些未完成项，没有宣称已经测得。

## 文件与复现

- Windows 报告及原始证据：`E:/Xilinx_workspace/ba_step_vitis/reports/linux_wait_breakdown_20261028_001`。
- VM 成功构建：`/home/zjf/ba_v2_cross_runs/20261028_wait_profile_1sQco1`，SDK GCC 9.2，模块 vermagic 与运行内核一致；原 PetaLinux config、DTS、DTB 和内核身份文件哈希未变。
- SD 测量工作区：`/ba_workspace/ba_cpu_stage_20261027_001/wait_profile_DKlgaE`。
- 构建脚本：`tools/ba_v2_linux/build_wait_profile.sh`；板测脚本：`tools/ba_v2_linux/board/test_wait_profile.sh`。
- 原始逐次 CSV、hex、输出日志在 `board_evidence.tar.gz`；可重算结果在 `analysis.json`、`analyze.py`。

构建过程首次因 VM 旧 git 不支持 `--porcelain=v1` 失败，已改为兼容参数。下一次构建成功，但 VM 全仓 binary diff 产生了较大审计文件；最终脚本改为 VM 目标文件 diff，并在全新目录再次成功构建。Windows 的完整用户 diff 与目标文件原始快照均已保存。未执行 reset、checkout、clean 或 stash。
