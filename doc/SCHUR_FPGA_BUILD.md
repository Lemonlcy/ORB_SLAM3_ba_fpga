# Schur Kernel3 PL 加速 — 构建与运行

局部 BA 中 g2o Schur 补的内层 **kernel3**（`B·D⁻¹·Bᵀ`）卸载到 PL `top_wrapper` + `shared_bram`。  
ORB 前端仍在 `ORB_SLAM3_COPY` 的 PS 路径；本仓库只加速 **后端 Schur**。

## 硬件

| IP | 物理基址 | 用途 |
|----|----------|------|
| `axi_bram_ctrl` | `0x0080000000` | PS 读写 shared_bram（B/D/BT/BDBT） |
| `top_wrapper_0` | `0x0080010000` | AXI4-Lite：start / intr_clr / zone_ready |

- PL 时钟：**100 MHz**
- 协议详见 [`block_design_v2.md`](block_design_v2.md)

## 编译

默认 **CPU** Schur（与 x86 开发机兼容）：

```bash
mkdir -p build && cd build
cmake ..
make -j$(nproc)    # PC 上可并行；Zynq 板上请用 make -j1
```

启用 **PL kernel3**（Zynq 板或交叉编译）：

```bash
cmake .. -DORB_SLAM3_SCHUR_FPGA=ON -DORB_SLAM3_LOW_MEMORY_BUILD=ON
make -j1 schur_fpga_smoke_test   # 板子上先只编 smoke test
# make -j1                       # 需要完整库时再编
```

板载编译若出现 **`virtual memory exhausted`**：务必 `-j1`、`-DORB_SLAM3_LOW_MEMORY_BUILD=ON`，必要时增加 2GB swap（见 `KERNEL3_行动清单.md`）。

定义 `G2O_USE_SCHUR_FPGA` 后，`block_solver.hpp` 在 kernel3 处调用 `SchurFpga`；Schur landmark 循环 **关闭 OpenMP**，避免多线程争用 BRAM。

## 运行

- 需要 **root** 或能 `mmap` **`/dev/mem`** 的权限。
- bitstream 须已加载且地址与 `include/SchurFpgaConfig.h` 一致。
- 若 `/dev/mem` 或 PL 不可用，`SchurFpga` 初始化失败时会 **自动回退 CPU** 计算（打印 `[SchurFpga] open /dev/mem` 等错误）。

```bash
sudo ./Examples/Stereo/stereo_euroc   # 或你的 SLAM 入口
```

### PL 硬件自检（推荐在 SLAM 之前）

```bash
cmake .. -DORB_SLAM3_SCHUR_FPGA=ON
make schur_fpga_smoke_test
sudo ./tools/schur_fpga_smoke_test
```

使用 `block_design_v2.md` §12 的 B/D/BT 测试向量，期望 BDBT 与文档 6×6 表一致；输出 `PASS` 后再跑 SLAM。

## 验证数据

Golden CSV 目录：**`Data/Kernel3/`**

| 文件 | 说明 |
|------|------|
| `kernel3_input.csv` | B、D⁻¹、B^T 输入 |
| `kernel3_output.csv` | 期望 product |
| `README_format.txt` | 字段格式 |

已有 `Data/kernel3_*_fp32.csv` 可作对照；建议复制为上述标准文件名。

Schur 汇总统计仍在 **`Data/Schur/`**（`schur_build_ms` 等）。

## 与 ORB_SLAM3_COPY 合并

稳定后可将以下文件 cherry-pick 到 COPY 工程：

- `include/SchurFpgaConfig.h`, `include/SchurFpga.h`, `src/SchurFpga.cc`
- `Thirdparty/g2o/g2o/core/schur_fpga_hook.h`
- `Thirdparty/g2o/g2o/core/block_solver.hpp` 中 FPGA 分支
- `CMakeLists.txt` 中 `ORB_SLAM3_SCHUR_FPGA` 选项

前端仍用 `stereo_euroc` + `fpga_data`；后端 LBA 走同一 bitstream 上的 Schur IP。

## 相关文档

- [`KERNEL3_PL_BA_PLAN.md`](KERNEL3_PL_BA_PLAN.md) — 实施计划
- [`block_design_v2.md`](block_design_v2.md) — PL 设计与握手
