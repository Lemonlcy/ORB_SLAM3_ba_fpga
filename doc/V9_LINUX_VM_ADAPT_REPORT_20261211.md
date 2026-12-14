# BA V9 Linux VM 软件适配与交叉编译报告（2026-12-11）

## 结论

已在 Ubuntu VM `192.168.139.132` 中完成独立的 V9 Linux 驱动和用户态测试工具适配，
主机合同自检、AArch64 用户程序交叉编译、PetaLinux 5.4 内核模块编译及 `W=1` 复查通过。

本轮没有连接或加载目标板，因此结论仅为 **VM 离线构建 PASS**，不是模块加载、Linux IRQ、
DMA、PL 或数值板测 PASS。

## 环境与保护

- Windows 通过 SSH 连接 VM：`ens33=192.168.139.132/24`，TCP/22 可达。
- VM：Ubuntu 16.04，x86_64，内核 `4.15.0-142-generic`。
- ORB 共享目录：`/mnt/hgfs/ORB_SLAM3_detailed_comments`。
- PetaLinux：2020.1；SDK：`/opt/petalinux/2020.1/environment-setup-aarch64-xilinx-linux`。
- 内核构建树：`/home/zjf/peta_prj/linuxPsBase/petalinux/build/tmp/work-shared/zynqmp-generic/kernel-build-artifacts`。
- 开始前已保存完整仓库状态、目标文件哈希和目标 diff；仓库原有大量用户改动未修改。
- 未运行 `reset/checkout/clean/stash`，旧 `tools/ba_v2_linux` 未改。

证据根目录：

`/home/zjf/ba_v9_linux_runs/20261211_102120_v9_adapt`

## 新增源码

目录：`tools/ba_v9_linux/`

| 文件 | 用途 |
| --- | --- |
| `ba_v8.c` | V9 platform driver，模块名保持 `ba_v8` |
| `ba_v8.h` | 共享 UAPI、双槽布局、容量公式、错误码、周期字段 |
| `ba_v8_test.c` | 单槽 mmap/zero-copy fixture、info、软复位测试 |
| `ba_v9_dual_test.c` | 两 fd/两槽并发提交与 2-out 验证 |
| `ba_v9_contract_test.c` | 无硬件布局、结构体、容量自检 |
| `build_vm.sh` | VM 独立目录可重复构建脚本 |
| `run_board_gates.sh` | 合法/欠尺寸/PE_NUMERIC 恢复、IRQ 与 2-out 板测门禁脚本 |
| `README_V9.md` | 接口边界、构建方法和未完成项 |

### 主要实现

1. 固定 `arena_mib=4`，按手册冻结 4 MiB Arena 和两个互不重叠的 1.5 MiB input、
   64 KiB output、128 KiB workspace、256 KiB scratch 槽。
2. 所有容量用 64 位公式计算；不截断。M/N、40-bit DMA、对齐、槽容量均前置检查。
3. 输入槽采用普通 cacheable RAM 的 streaming DMA 映射；只允许 mmap 当前 fd 所有的输入槽。
   提交和完成分别对实际 payload/CMD/CPL/output/workspace/scratch 区间调用
   `dma_sync_single_for_device/cpu`，不把整个 Arena 映射为 uncached。
4. 保留两个独立 site/fd，允许两个 descriptor 在途；每条 completion 消费后推进 `CPL_CONS`。
5. 新增 `BA_V8_IOC_SOFT_RESET` 和 `queue_reset` sysfs 写入口。用户不传 magic；驱动仅在
   quiescent、CMD/CPL 已排空时向 `0x054` 写硬编码 `0x52535431`，然后重新配置队列。
6. 解析 `PE_NUMERIC=13`、`clock_config_id`、`perf_overflow` 和 8 项 64-bit 周期计数。
7. 已发布作业持有模块引用；超时/fatal 后 DMA 槽不会因 fd 关闭而被错误复用，只有 completion
   排空或安全软复位后才释放引用和租约。
8. CMD/CPL 结构体均有 256 B 编译期检查；本轮 UAPI 结构大小为 info=104 B、submit=160 B。

## 容量合同确认

用户已确认应区分两个上限：

- RTL/协议架构上限：`M<=64, N<=4096`；
- 4 MiB 双槽的验证目标：`M<=32, N<=4096`；
- 128 KiB workspace 的实际公式容量上限：`M<=42`。

| M | 公式结果 | 128 KiB 槽 |
| --- | ---: | --- |
| 32 | 76,800 B | 可容纳 |
| 42 | 131,040 B | 可容纳，余 32 B |
| 43 | 137,256 B | 超出 |
| 64 | 301,056 B | 超出 |

驱动和用户态 fixture 均按
`ba_v9_workspace_bytes(M) <= slot_workspace_capacity` 动态检查；合同测试显式断言
M42 允许、M43/M64 拒绝。`M>=43` 在发布 descriptor 前返回/预检为 `EINVAL`，不会越界写入
scratch。硬件的 M64 架构能力保持不变，当前软件只受本版布局容量约束。Arena、slot 容量和
偏移均集中定义，便于后续冻结 8 MiB 等新布局后再开放 M43..64。本轮未改变 4 MiB 双槽偏移。

## 实际执行的构建

最终独立构建命令：

```bash
bash /mnt/hgfs/ORB_SLAM3_detailed_comments/tools/ba_v9_linux/build_vm.sh \
  /home/zjf/ba_v9_linux_runs/20261211_102120_v9_adapt/final_build_v5
```

脚本实际执行：

- VM 原生 GCC：`-O2 -Wall -Wextra -Werror`，运行合同测试。
- PetaLinux SDK AArch64 GCC：`-O2 -Wall -Wextra -Werror` 编译三个用户程序。
- 匹配的 kernel-build-artifacts：编译 `ba_v8.ko`，并执行 `W=1` 复查。

最终标记：

`V9_VM_BUILD_PASS; no target load or PL validation performed.`

## 构建结果

- `ba_v8.ko`：ELF64 AArch64 relocatable。
- 用户程序：ELF64 little-endian AArch64，动态解释器 `/lib/ld-linux-aarch64.so.1`。
- 模块 alias：`xlnx,ba-v8-board-system-1.0`。
- 模块 vermagic：`5.4.0-xilinx-v2020.1 SMP mod_unload aarch64`。
- `Module.symvers` 存在，共 11,783 行。
- 用户程序零 warning；模块普通构建和 `W=1` 构建均无 warning。

最终产物 SHA-256：

| 产物 | SHA-256 |
| --- | --- |
| `ba_v8.ko` | `10cffca00511da5e753a0364dd881d177f411b7ff3005ff8aeb2b8090e0c1e50` |
| `ba_v8_test` | `df08c7fbb2fdd7b86116309c00d08dd8c58cd58bae86448c51307bcd07747305` |
| `ba_v9_dual_test` | `268949be37adbaf3e3fa60cc7d54976dc9a1552dfd045f979e8a2e0a597085ce` |
| `ba_v9_contract_test` | `20bdc4fc43bb53b499f55c51624d71a828f26e0746ed6f55720a363008519570` |

最终产物目录：

`/home/zjf/ba_v9_linux_runs/20261211_102120_v9_adapt/final_build_v5`

## 证据索引

- `inventory_before.log`：修改前完整仓库和 VM 状态。
- `target_hashes_before.txt`：旧 BA Linux 目标文件哈希。
- `build_lifecycle_fix.log`：生命周期修复后的首次全构建。
- `final_build_v5/build_vm.log`：最终可重复构建完整输出。
- `final_build_v5/SHA256SUMS.txt`：最终四个交付物哈希。
- `capacity_contract_final_v2.log`：最终源码与交付物哈希、vermagic、脚本语法及容量合同复核。

## 未完成项与下一步

1. 从目标板读取 `uname -r`，必须与模块 vermagic 严格匹配。
2. 在加载模块前核对运行时 DT compatible、`0x80010000/0x10000`、IRQ 和 PL
   `ID=0x38414244`、`ABI=0x00080001`、generation=8、reset magic。
3. 先在 tmpfs 部署并核对 SHA-256，再加载 `ba_v8.ko arena_mib=4`；不写启动介质。
4. 顺序执行：info/绑定 → 单槽最小 fixture → IRQ 增量 → 软复位 → 2-out →
   PE_NUMERIC 后正常作业恢复 → M=7..32 大窗口 → 性能计数。
5. 板测通过后，才把新 UAPI/zero-copy session 接入 ORB/g2o 正式后端。

目标板尚未执行的项目不得记为 PASS。
