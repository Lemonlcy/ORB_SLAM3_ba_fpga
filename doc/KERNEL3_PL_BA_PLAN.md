# Kernel3 局部 BA Schur PL 加速实施计划

> 工程：`ORB_SLAM3_detailed_comments`  
> 更新：2026-05-27（含 Vivado 基址；Kernel3 表格存 `Data/Kernel3/`；**PL 时钟 100 MHz**）

## 实施待办

- [x] 新增 `include/SchurFpgaConfig.h`（BRAM `0x80000000`、CTRL `0x80010000`）及 Zone/寄存器偏移常量
- [x] 实现 `src/SchurFpga.cc`：`/dev/mem` mmap、Zone 读写、CTRL/STATUS 握手、单块/连续批模式
- [x] 在 `Thirdparty/g2o/g2o/core/block_solver.hpp` 的 `solve()` 内用 `G2O_USE_SCHUR_FPGA` 替换 kernel3，并关闭 Schur OpenMP
- [x] `CMakeLists.txt` 增加 `ORB_SLAM3_SCHUR_FPGA` 选项并链接 `SchurFpga.cc`
- [x] 用 `Data/Kernel3/kernel3_input.csv` / `kernel3_output.csv` 做 golden 验证（CSV 已复制）
- [x] 建立 `Data/Kernel3/`：迁入 `README_format.txt`
- [x] 补充 `SCHUR_FPGA_BUILD.md`

---

## 背景与目标

**Kernel3 定义**（与采集格式 [`Data/Kernel3/README_format.txt`](Data/Kernel3/README_format.txt) 及 PL 设计 [`block_design_v2.md`](block_design_v2.md) 一致）：

- 输入：`B_{i1,l}`（6×3）、`D_l^{-1}`（3×3）、`B_{i2,l}^T`（3×6）
- 输出：`product = B_{i1,l} · D_l^{-1} · B_{i2,l}^T`（6×6）
- 在 g2o 中的作用：更新 `H_schur` 块 `(i1,i2)`

对应代码位置：`Thirdparty/g2o/g2o/core/block_solver.hpp` 的 `solve()` 内层循环：

```cpp
(*Hi1i2).noalias() -= BDinv*Bj->transpose();
```

其中 `BDinv = Bi * Dinv`（`Dinv` 为 landmark 的 3×3 逆块）。PL 直接吃 `Bi, Dinv, Bj^T`，**不必**在 PS 先算 `BDinv`。

**范围**：

| 模块 | 位置 |
|------|------|
| 目标工程 | 本仓库 `ORB_SLAM3_detailed_comments` |
| PL | 已实现（`top_wrapper` + `shared_bram`），bitstream 已集成 |
| PS 访问 | `/dev/mem` + 已知 BRAM / AXI-Lite 基址 |
| 不改 | ORB 前端（在 `ORB_SLAM3_COPY` 的 `stereo_euroc` + `fpga_data` 路径） |

---

## 数据目录（表格存 `Data/` 下）

与现有 `Data/Schur/`、`Data/LBA/` 并列，Kernel3 采集与验证文件统一放在 **`Data/Kernel3/`**：

| 路径 | 说明 |
|------|------|
| `Data/Kernel3/README_format.txt` | 字段与矩阵字符串格式说明（由根目录 `README_format.txt` 迁入） |
| `Data/Kernel3/kernel3_input.csv` | 输入：`call_id`, `timestamp`, `mat_id`, `kernel3Index`, `B_i1l`, `D_inv`, `B_i2l_T` |
| `Data/Kernel3/kernel3_output.csv` | 输出：`call_id`, `timestamp`, `mat_id`, `kernel3Index`, `product` |

**约定**：

- 运行时采集、`block_solver.hpp` 调试写盘、`tools/verify_kernel3_csv` 均使用上述路径，**不写工程根目录**。
- 若已有 `Data/kernel3_input_fp32.csv` / `kernel3_output_fp32.csv`，实施时迁入 `Data/Kernel3/` 或作为 golden 对照保留一份副本。
- Schur 汇总统计仍在 `Data/Schur/`（`schur_io_records.txt` 等），与 Kernel3 逐块 CSV 分离。

---

## 系统架构

```mermaid
flowchart TB
  subgraph PS [PS - g2o BlockSolver_6_3]
    LBA[Local BA / Optimizer]
    SchurLoop[Schur solve 循环]
    K1[D 求逆 3x3]
    K2[Bi*db 累加 bschur]
    K3hook[kernel3 调度层]
    LinSolve[Eigen 解 Hschur]
    LBA --> SchurLoop
    SchurLoop --> K1
    SchurLoop --> K2
    SchurLoop --> K3hook
    SchurLoop --> LinSolve
  end
  subgraph PL [PL - top_wrapper]
    BRAM[shared_bram ZoneA/B]
    MM[mat_mul_step1/2]
    K3hook -->|mmap 写 B,D,BT| BRAM
    BRAM --> MM
    MM -->|写 BDBT| BRAM
    K3hook -->|读 BDBT| BRAM
  end
```

**数据通路**（对齐 `block_design_v2.md` §2–7）：

- PS 经 **AXI BRAM Controller → Port A** 写 Zone A/B（偏移 0–44：B/D/BT；读 63–98：BDBT）
- PL **Port B** 由 `bram_bridge` 读写
- **AXI4-Lite**：`CTRL`（start / intr_clr / zone_ready）、`STATUS`（busy / write_end / active_zone）
- 连续多块：`zone_ready` 握手 + Zone 乒乓（首块 ~185 拍，后续 ~59 拍；**@100 MHz** 约 **1.85 μs / 0.59 μs** 每块）

---

## 实施步骤

### 1. 硬件地址配置（已确认）

Vivado Address Editor 分配（PS 经 `/dev/mem` mmap 的**物理地址**）：

| IP 实例 | 基址 | 用途 |
|---------|------|------|
| `axi_bram_ctrl` | `0x0080000000` | `shared_bram` Port A（PS 读写 B/D/BT/BDBT） |
| `top_wrapper_0` | `0x0080010000` | AXI4-Lite 控制口（CTRL / STATUS） |

与前端 COPY 工程常用段（如 `XPAR_AXIDMA_0_REG` `0x80020000`、`DATA_DDR` `0x41000000`）**不重叠**。

新增 `include/SchurFpgaConfig.h`：

```cpp
// Vivado: axi_bram_ctrl → shared_bram
#define SCHUR_BRAM_BASE       0x0080000000u
#define SCHUR_BRAM_SIZE       (2048u * 4u)   // 2048 x 32bit = 8 KiB

// Vivado: top_wrapper_0 S00_AXI
#define SCHUR_CTRL_BASE       0x0080010000u
#define SCHUR_CTRL_SIZE       0x00010000u    // 64 KiB（按 Address Editor 跨度）

// AXI4-Lite 寄存器偏移（block_design_v2.md §7）
#define SCHUR_REG_CTRL        0x00u   // [0] start, [1] intr_clr, [2] zone_ready
#define SCHUR_REG_STATUS      0x04u   // [0] busy, [1] write_end, [3:2] active_zone
```

**mmap 计算**：Zone A 绝对地址 = `SCHUR_BRAM_BASE + zone * 0x100 * 4`（Zone B 的 `zone=1`）；Zone 内矩阵偏移见下表（单位：32-bit word）。

Zone 布局常量（与文档一致）：

| 内容 | Zone 内 word 偏移 |
|------|-------------------|
| B (18×fp32) | 0 |
| D (9×fp32) | 18 |
| BT (18×fp32) | 27 |
| BDBT (36×fp32) | 63 |
| Zone B 基址 | +0x100 |

行优先、列主序与 Eigen `Matrix<double,6,3>` **一致**（按行展平 18 个 double→float）。

### 2. PS 驱动：`SchurFpga` 类

新增：

- `include/SchurFpga.h` — 单例或进程内共享实例
- `src/SchurFpga.cc`

职责：

1. `open("/dev/mem")` + `mmap` BRAM 与 CTRL（可参考 `ORB_SLAM3_COPY` 中 `src/sensor/imu.cpp` 的 `/dev/mem` 模式）
2. **寄存器访问**（`volatile uint32_t*`，小端）：
   - `writeZone(zone, B, D, BT)` — 45 个 FP32 顺序写入
   - `readBdbt(zone, out6x6)` — 从 offset 63 读 36 个 FP32
   - `startSingle()` / `runBatch(count, callback)` — 实现 §7 单块/连续多块流程
3. **完成等待**（优先轮询）：
   - **轮询**：`STATUS[1] write_end` + `CTRL intr_clr`
   - **可选增强**：`poll` + GPIO/UIO（若 IRQ 已接 `IRQ_F2P`）
4. **FP32 转换**：Eigen `Matrix<double,6,3>` / `3,3` → `float[18]` / `float[9]`；结果读回后 `cast<double>()` 写回 `PoseMatrixType`

**连续批处理**（提升局部 BA 吞吐）：

- 对每个 landmark 的 `it_inner` 循环，先统计 `(i1,i2)` 对数量 N
- 若 N≥2：预写 Block0→ZoneA、Block1→ZoneB，`start` + 循环 N 次中断握手（文档 §7「连续多块模式」）
- 若 N==1：单块模式
- 每块完成后在 PS 执行 `(*Hi1i2) -= BDBT`（与现逻辑一致）

### 3. 挂接 g2o `block_solver.hpp`

修改 `Thirdparty/g2o/g2o/core/block_solver.hpp` 的 `solve()`：

- 增加编译开关 `#ifdef G2O_USE_SCHUR_FPGA`（CMake `option` 控制）
- 在 kernel3 位置（约 L622）：
  - **FPGA 路径**：`SchurFpga::instance().multiplySubtract(Hi1i2, *Bi, Dinv, *Bj)`
  - **CPU 路径**：保留 `(*Hi1i2).noalias() -= BDinv*Bj->transpose()`
- **OpenMP**：启用 FPGA 时，对 Schur 的 landmark 并行 `#pragma omp parallel for` **关闭**（`#ifndef G2O_USE_SCHUR_FPGA` 包裹），避免多线程同时 mmap/写 BRAM
- **精度**：FPGA 为 FP32；保留 CPU 回退用于 x86 回归

可选：扩展现有 Schur IO 统计，增加 `kernel3_pl_calls`、`kernel3_pl_ms` 字段便于对比加速比。

### 4. CMake 与构建

在 `CMakeLists.txt`：

```cmake
option(ORB_SLAM3_SCHUR_FPGA "Offload Schur kernel3 to PL" OFF)
if(ORB_SLAM3_SCHUR_FPGA)
  target_compile_definitions(${PROJECT_NAME} PRIVATE G2O_USE_SCHUR_FPGA)
  # 将 SchurFpga.cc 加入 add_library 源列表
endif()
```

`block_solver.hpp` 为 header-only 模板，**无需**改 g2o 库源，只需上层 `-DG2O_USE_SCHUR_FPGA` 与链接 `SchurFpga.cc`。

**交叉编译**：Zynq 上 `cmake -DORB_SLAM3_SCHUR_FPGA=ON`；PC 上默认 OFF，用已有 `kernel3_*.csv` 做黄金对比。

### 5. 与已采集数据集的验证

| 文件 | 用途 |
|------|------|
| `Data/Kernel3/kernel3_input.csv` | `B_i1l`, `D_inv`, `B_i2l_T`, `mat_id` |
| `Data/Kernel3/kernel3_output.csv` | 期望 `product` |

验证分三级：

1. **离线 PS**（无板）：解析 `Data/Kernel3/*.csv` → CPU double 参考 vs FP32 模拟 → 确认误差界
2. **离线 PL 仿真**（若有 Vivado/xsim）：BRAM 预加载 → 对比 `block_design_v2.md` §12 期望表
3. **板端联调**：跑局部 BA → 抽样对比 CSV；统计 `Data/Schur/schur_io_summary.txt` 中 `schur_build_ms`（当前均值 ~2.79 ms/次）是否下降

可选：新增 `tools/verify_kernel3_csv.cc`，默认读 `Data/Kernel3/`，调 `SchurFpga` 或 CPU 路径、输出 max abs error。

**采集代码**（若需在 FPGA/CPU 路径写 golden）：在 `block_solver.hpp` 或独立 helper 中写盘到 `Data/Kernel3/`，每 10 次 Schur 调用抽样 1 次（与 `README_format.txt` 一致）；启动前 `mkdir -p Data/Kernel3`。

### 6. 运行时与权限

- 运行 SLAM 的用户需能 `mmap` `/dev/mem`（通常 **root** 或 `CAP_SYS_RAWIO`）
- 与前端 DMA 设备 **无冲突**（Schur 使用独立 BRAM/AXI-Lite 地址段）
- 文档化：增加 `SCHUR_FPGA_BUILD.md`（运行开关、地址配置、预期加速）

### 7. 后续合并到 `ORB_SLAM3_COPY`（非本期必做）

板端完整链路时，将 `SchurFpga.*`、`SchurFpgaConfig.h`、`block_solver.hpp` 改动 cherry-pick 到 COPY，与 `pre_readme.md` 所述 `stereo_euroc` 共存；前端仍走 `fpga_data`，后端 LBA 自动走 kernel3 PL。

---

## 风险与对策

| 风险 | 对策 |
|------|------|
| FP32 vs double 导致 BA 发散 | 保留 CPU 路径；对比轨迹/重投影误差 |
| OpenMP 与 BRAM 竞争 | FPGA 构建关闭 Schur 并行 |
| `STATUS` 读 `bridge_write_end` 非锁存（文档 §16） | 以轮询 `write_end` + `intr_clr` 握手为准 |
| 矩阵展平顺序错误 | 用 `Data/Kernel3/kernel3_output.csv` 做 golden；对照 `block_design_v2` Zone 表 |
| PS/PL 同时访问 BRAM | 严格按 handshake：PL `write_end` 后再 PS 读 BDBT |

---

## PL 时钟（已确认）

- **频率**：**100 MHz**（Vivado Block Design / `report_clocks` 确认）
- `block_design_v2.md` 中延迟按 **200 MHz** 撰写；换算到 100 MHz 时**周期数不变**，墙钟时间 **×2**：

| 指标 | @200 MHz（文档） | @100 MHz（本板） |
|------|------------------|------------------|
| 单块首延迟 | ~185 拍 ≈ 0.93 μs | ~185 拍 ≈ **1.85 μs** |
| 连续块间隔 | ~59 拍 ≈ 0.30 μs | ~59 拍 ≈ **0.59 μs** |
| N=10 连续总时间 | ~3.6 μs | ~**7.2 μs** |

PS 驱动与握手逻辑**与频率无关**；性能评估、加速比对比时使用 100 MHz 数值。

---

## 关键文件一览

| 文件 | 动作 |
|------|------|
| `Thirdparty/g2o/g2o/core/block_solver.hpp` | kernel3 分支 + OpenMP 守卫 |
| `include/SchurFpgaConfig.h` | 新建，硬件基址 |
| `include/SchurFpga.h`, `src/SchurFpga.cc` | 新建，/dev/mem 驱动 |
| `CMakeLists.txt` | `ORB_SLAM3_SCHUR_FPGA` 选项 |
| `Data/Kernel3/README_format.txt` | 验证契约（由根目录 `README_format.txt` 迁入） |
| `Data/Kernel3/kernel3_input.csv`, `kernel3_output.csv` | 采集/ golden 数据 |
| `block_design_v2.md` | PL 协议参考（已存在） |

---

## 附录：执行计划 — 待写入源码（Agent 模式自动应用）

> Cursor **Plan 模式**无法创建 `.h/.cc` 文件。请在聊天区切换到 **Agent 模式** 后再次发送「执行计划」，或按下列内容手动创建文件。

### CMakeLists.txt（在 `project()` 后、`add_library` 前）

```cmake
option(ORB_SLAM3_SCHUR_FPGA "Offload Schur kernel3 to PL via top_wrapper" OFF)
if(ORB_SLAM3_SCHUR_FPGA)
  message(STATUS "ORB_SLAM3: Schur kernel3 PL acceleration ENABLED")
endif()
```

在 `add_library` 源列表末尾条件追加：

```cmake
if(ORB_SLAM3_SCHUR_FPGA)
  list(APPEND ORB_SLAM3_SOURCES src/SchurFpga.cc include/SchurFpga.h include/SchurFpgaConfig.h)
endif()
```

（或直接把 `src/SchurFpga.cc` 写入现有 `add_library` 列表，并在其后加：）

```cmake
if(ORB_SLAM3_SCHUR_FPGA)
  target_compile_definitions(${PROJECT_NAME} PRIVATE G2O_USE_SCHUR_FPGA)
endif()
```

### block_solver.hpp 修改要点

1. 在 `#include "../stuff/misc.h"` 后：

```cpp
#ifdef G2O_USE_SCHUR_FPGA
#include "schur_fpga_hook.h"
#endif
```

2. 将 Schur landmark 循环的 OpenMP 改为：

```cpp
#if defined(G2O_OPENMP) && !defined(G2O_USE_SCHUR_FPGA)
# pragma omp parallel for default (shared) schedule(dynamic, 10)
#endif
```

3. 将 `(*Hi1i2).noalias() -= BDinv*Bj->transpose();` 替换为：

```cpp
#ifdef G2O_USE_SCHUR_FPGA
        schur_fpga::multiplySubtract6x6(
            Hi1i2->data(), Bi->data(), Dinv.data(), Bj->data());
#else
        (*Hi1i2).noalias() -= BDinv*Bj->transpose();
#endif
```

4. FPGA 路径下 `PoseLandmarkMatrixType BDinv = (*Bi)*(Dinv);` 可保留（仍用于 CPU 分支）或仅 `#ifndef G2O_USE_SCHUR_FPGA` 内计算。

### 编译与运行

```bash
cd build && cmake .. -DORB_SLAM3_SCHUR_FPGA=ON && make -j
sudo ./your_slam_binary   # 需要 /dev/mem
```

完整 `SchurFpga.cc` / hook 实现见 Agent 模式执行时自动生成（约 250 行）。
