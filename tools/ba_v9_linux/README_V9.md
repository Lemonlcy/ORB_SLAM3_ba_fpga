# BA V9 Linux 软件目录

此目录是从已板测的 v8 Linux 驱动基线派生出的独立 V9 适配，旧
`tools/ba_v2_linux` 未修改。

## 内容

- `ba_v8.c`：匹配 `xlnx,ba-v8-board-system-1.0` 的 V9 platform driver，模块名仍为 `ba_v8`。
- `ba_v8.h`：驱动与用户态共享 UAPI、4 MiB 双槽布局、容量公式、错误码与周期字段。
- `ba_v8_test.c`：单槽 mmap 输入、软复位、完成信封与数值检查。
- `ba_v9_dual_test.c`：两个独立 fd/输入槽并发提交，验证 2-out。
- `ba_v9_contract_test.c`：无需硬件的布局、结构体和容量公式自检。
- `ba_v9_review_test.c`：无需硬件的满槽文件、E/U/最短输入和槽回收回归。
- `ba_v9_fixture_io.h`：两个 fixture 工具共用的、允许恰好满槽的二进制加载器。
- `build_vm.sh`：在 VM 本地新目录中完成主机自检、AArch64 用户态与模块构建。
- `run_board_gates.sh`：分离 smoke/full；full 强制 V9 manifest、IRQ 增量、复位恢复、
  独立 A/B 双在途、大窗口 TSV 和 RTL 负测证据。
- `runtime_manifest.example`：V9 bit/XSA、启动来源、内核和 DTB 身份模板。

## VM 构建

```bash
cd /mnt/hgfs/ORB_SLAM3_detailed_comments
bash tools/ba_v9_linux/build_vm.sh
```

脚本不在 hgfs 源码目录生成目标文件。成功仅表示离线编译通过；加载前仍须比较目标板
`uname -r` 与 `modinfo ba_v8.ko` 的 vermagic，并核对实际 PL 的 ID/ABI/generation。

## 关键安全边界

- `arena_mib` 固定为 4；不是任意可扩展参数。
- 用户态只可 mmap 当前 fd 获得的 1.5 MiB input 槽，CMD/CPL/output/workspace/scratch 不暴露。
- 输入槽是 cacheable streaming-DMA 内存；提交和完成时由驱动对实际范围执行 DMA ownership sync。
- mmap 建立前驱动先把输入槽交给 CPU；用户写完后提交仅执行 CPU→device 交接，禁止再做
  写后失效。任务在途时用户不得改写映射；正常完成或成功复位后才重新获得 CPU 所有权。
- `0x054` 的复位键仅由驱动内部写入，ioctl/sysfs 不接受用户提供的 magic。
- `PE_NUMERIC(13)` 是干净的单作业失败；不得据此把设备标记为 fatal。
- completion 必须消费并推进 `CPL_CONS` 后才能释放硬件 Bank 租约。
- unbind 先离线并冻结新操作，再同步 IRQ、停止 DMA 和等待 fd/VMA 退出；若软复位无法证明
  DMA 已停止，则故意保留 4 MiB Arena 到重启，绝不 unmap/free 后让旧 DMA 覆写新内存。
- 关闭超时后的槽只有在 fd、VMA、active 和未结作业全部清零时才释放；迟到 completion 和
  成功复位都会调用同一回收判定。

## 容量合同

- RTL/协议架构上限：`M<=64, N<=4096`。
- 当前 4 MiB 双槽布局的验证目标：`M<=32, N<=4096`。
- 当前 128 KiB workspace 的公式容量上限：`M<=42`。

冻结公式得到：

- `M=32`：76,800 B，可容纳；
- `M=42`：131,040 B，可容纳，仅余 32 B；
- `M=43`：137,256 B，已超过 128 KiB；
- `M=64`：301,056 B。

驱动和用户态 fixture 均按
`ba_v9_workspace_bytes(M) <= BA_V9_SLOT_WORKSPACE_CAPACITY` 动态判断。
`M>=43` 在 descriptor 发布前返回/预检为 `EINVAL`，不截断、不写入相邻 scratch。RTL 仍保留
M64 能力；以后若冻结新的 8 MiB Arena 布局，只需更新集中定义的 Arena/slot 常量和
布局表，再开放 M43..64。

输入描述符还会在软件侧提前执行与 RTL 一致的结构检查：payload 为 4 字节倍数且
`256..1.5 MiB`，`E<=min(32768,M*N)`，`U<=M*(M+1)/2`。恰好 1.5 MiB 的 fixture 合法，
只有检测到第 1.5 MiB 之后仍存在额外字节才判定超长。

## 板测门禁

默认 `V9_GATE_MODE=smoke` 只运行身份、单例和队列排空检查，成功标记是
`V9_BOARD_SMOKE_PASS`，不能当成全量验收。`V9_GATE_MODE=full` 还要求设置：

- `V9_RUNTIME_MANIFEST`、`V9_EXPECTED_BIT_SHA256`；
- `V9_DUAL_PAYLOAD_B`、`V9_DUAL_GOLD_B`（必须是与 A 可区分的有效输入/黄金输出）；
- `V9_LARGE_CASES_TSV`；
- `V9_RTL_NEGATIVE_EVIDENCE`，文件中必须包含独立 RTL 负测的
  `V9_RTL_NEGATIVE_PASS` 标记。

full 模式会分别验证用户态预检、真实 ioctl 拒绝和独立 RTL 负测证据，并要求 IRQ 总计数
严格增加、mmap/copy 两条输入路径输出一致、显式 reset/recovery 通过、所有大窗口案例完整比较
且最终 CMD/CPL 队列排空。
唯一全量成功标记是 `V9_BOARD_FULL_GATES_PASS`。

## 尚未执行

- 尚未在本次目标板核对运行内核 vermagic。
- 尚未加载模块、绑定 DT、执行 IRQ/软复位/2-out/PE_NUMERIC 或真实 fixture 板测。
- 尚未把该 UAPI 接入 ORB/g2o 正式后端。
