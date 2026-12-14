# Kernel3 PL 加速 — 你需要执行的行动清单

> 工程：`ORB_SLAM3_detailed_comments`  
> 目标：在 Zynq 板上启用局部 BA 的 Schur **kernel3**（`B·D⁻¹·Bᵀ`）PL 加速，前端仍在 `ORB_SLAM3_COPY` 运行。  
> 相关文档：[`KERNEL3_PL_BA_PLAN.md`](KERNEL3_PL_BA_PLAN.md) · [`SCHUR_FPGA_BUILD.md`](SCHUR_FPGA_BUILD.md) · [`block_design_v2.md`](block_design_v2.md)

---

## 总览

```text
① 确认 bitstream 与数据  →  ② 编译（含 smoke test）  →  ③ PL 硬件自检  →  ④ 跑 SLAM  →  ⑤ 验证结果  →  ⑥（可选）合并到 COPY
```

---

## 行动 0（Petalinux 用户）：设备树与内核

### 你要做什么

1. 用 Vivado **Export Hardware (XSA)** 更新 Petalinux：`petalinux-config --get-hw-description=...`
2. 在 **`system-user.dtsi`** 中确保 `axi_bram_ctrl`、`top_wrapper` 节点 `status = "okay"`（实例名以生成的 `pl.dtsi` 为准）
3. 确认内核 **`CONFIG_DEVMEM=y`**；若 `/dev/mem` mmap 失败，检查 **`CONFIG_STRICT_DEVMEM`** 或按文档加 `reserved-memory`
4. **中断**：当前 PS 用轮询，**可不配** IRQ；详见 [`KERNEL3_DEVICE_TREE.md`](KERNEL3_DEVICE_TREE.md)

### 目的

- 设备树让内核识别 PL 外设；Schur 软件用 `/dev/mem` 直访 **0x80000000 / 0x80010000**，不依赖专用 `schur` 驱动。
- 厂商现成镜像若已能跑 ORB 前端同一 bitstream，Schur 往往 **无需改 DT**，以 smoke test 为准。

---

## 行动 1：确认 bitstream 与硬件地址

### 你要做什么

1. 确认开发板已加载包含 **`top_wrapper`** + **`shared_bram`** + **`axi_bram_ctrl`** 的 bitstream。
2. 在 Vivado Address Editor 中核对 PS 物理地址与代码一致：
   - `axi_bram_ctrl` → **`0x0080000000`**
   - `top_wrapper_0` → **`0x0080010000`**
3. 确认 PL 时钟为 **100 MHz**（已在计划中记录）。

### 目的

- PL 未加载或地址不一致时，PS 写 `/dev/mem` 会读错数据或挂死，后续 smoke test 和 SLAM 都无法正常工作。
- 基址已固化在 [`include/SchurFpgaConfig.h`](include/SchurFpgaConfig.h)，必须与 Vivado 导出一致。

---

## 行动 2：确认 golden 数据目录

### 你要做什么

检查以下文件是否存在：

```text
Data/Kernel3/
├── README_format.txt
├── kernel3_input.csv
└── kernel3_output.csv
```

（已由 `kernel3_*_fp32.csv` 复制并重命名；若缺失，从 `Data/` 根目录重新复制。）

### 目的

- 这些是你在数据采集阶段留下的 **kernel3 输入/输出 golden**。
- 板端或离线验证时，用来判断 PL 计算结果是否与 CPU 参考一致，避免「SLAM 能跑但算错」的情况。

---

## 行动 3：在 Zynq 上编译（启用 PL 加速）

### 你要做什么

在板子或 **ARM 交叉编译环境** 中：

```bash
cd ORB_SLAM3_detailed_comments
mkdir -p build && cd build
cmake .. -DORB_SLAM3_SCHUR_FPGA=ON -DORB_SLAM3_LOW_MEMORY_BUILD=ON
make -j1 schur_fpga_smoke_test   # 先只编 smoke test（内存占用最小）
# 需要完整 libORB_SLAM3.so 时再：
# make -j1
```

> **若在板子上出现 `virtual memory exhausted`**：不要用 `make -j$(nproc)`，务必 **`make -j1`**，并加上 **`-DORB_SLAM3_LOW_MEMORY_BUILD=ON`**；仍不够则按下文「编译内存不足」增加 swap。

确认 CMake 输出包含：

```text
ORB_SLAM3: Schur kernel3 PL acceleration ENABLED (G2O_USE_SCHUR_FPGA)
```

### 目的

- `-DORB_SLAM3_SCHUR_FPGA=ON` 会：
  - 编译 [`src/SchurFpga.cc`](src/SchurFpga.cc)（`/dev/mem` 驱动）
  - 在 [`block_solver.hpp`](Thirdparty/g2o/g2o/core/block_solver.hpp) 中把 kernel3 从 CPU 切到 PL
  - 关闭 Schur 循环的 OpenMP，避免多线程争用 BRAM
- 默认 **OFF** 时行为与原版 CPU 一致，适合在 x86 PC 上日常开发。

---

## 行动 4：PL 硬件自检（smoke test）

### 你要做什么

```bash
sudo ./tools/schur_fpga_smoke_test
```

**期望输出：** 打印 6×6 的 BDBT 矩阵，最后一行类似：

```text
PASS: all 36 elements within tol=1.0 ...
```

若失败：

| 现象 | 可能原因 |
|------|----------|
| `open /dev/mem` 失败 | 未用 root，或无 `/dev/mem` 权限 |
| `write_end timeout` | bitstream 未加载、PL 未复位、基址错误 |
| 数值 FAIL | BRAM Zone 布局或矩阵展平顺序与 PL 不一致 |

### 目的

- **在跑 SLAM 之前**，用 `block_design_v2.md` §12 的标准测试向量单独验证 PL 矩阵乘法链路。
- 不依赖 g2o、不依赖相机数据，失败时能快速区分是 **硬件/驱动问题** 还是 **SLAM 集成问题**。
- 比直接跑 SLAM 更容易定位故障。

---

## 行动 5：以 root 运行 SLAM（触发局部 BA）

### 你要做什么

使用你平时的 SLAM 入口，例如：

```bash
sudo ./Examples/Stereo/stereo_euroc Vocabulary/ORBvoc.txt Examples/Stereo/<你的标定>.yaml
```

（若实际跑在 `ORB_SLAM3_COPY`，需先把 Schur 相关改动合并过去，见行动 7。）

### 目的

- 局部 BA 在 **LocalMapping** 线程中触发 g2o `BlockSolver::solve()`，其中 Schur 内层 kernel3 会走 PL。
- 必须用 **root**：`SchurFpga` 通过 `/dev/mem` 映射 BRAM 与控制寄存器，普通用户通常无权限。
- 若 PL 初始化失败，代码会 **自动回退 CPU** 并打印 `[SchurFpga]` 错误，SLAM 仍可运行但无加速。

---

## 行动 6：验证结果

### 6.1 运行是否正常

**你要做什么：** 观察终端是否有 `[SchurFpga] WaitWriteEnd timeout` 等错误；确认程序不崩溃、不卡死在优化阶段。

**目的：** 确认 PS↔PL 握手在真实 Schur 负载下稳定。

### 6.2 精度是否可接受

**你要做什么：** 对比启用/关闭 PL 的轨迹或重投影误差（同一数据集）：

```bash
# CPU 对照
cmake .. -DORB_SLAM3_SCHUR_FPGA=OFF && make -j
# 跑同一序列，保存轨迹

# PL 加速
cmake .. -DORB_SLAM3_SCHUR_FPGA=ON && make -j
sudo ./... # 再跑同一序列
```

**目的：** PL 使用 **FP32**，与 CPU double 会有微小差异；若轨迹明显发散，说明数值或矩阵布局有问题，需回到 smoke test 和 CSV golden 排查。

### 6.3 性能是否有收益

**你要做什么：** 查看 Schur 统计（若已开启采集）：

```text
Data/Schur/schur_io_summary.txt
```

关注 `schur_build_ms` 是否相对纯 CPU 有所下降。

**目的：** 确认 PL 加速在整体 Schur 构建中是否带来可测的时间收益（kernel3 只是 Schur 的一部分，收益幅度取决于单次 BA 中 kernel3 调用次数）。

### 6.4 与 golden CSV 对比（可选、更严格）

**你要做什么：** 从 `Data/Kernel3/kernel3_input.csv` 取一条记录，用 PL 算 `product`，与同 `kernel3Index` 的 `kernel3_output.csv` 比较。

**目的：** 在矩阵级别验证 PL 与当初 CPU 采集结果一致，不依赖整条 SLAM 轨迹。

---

## 行动 7（可选）：合并到 ORB_SLAM3_COPY

### 你要做什么

在 detailed_comments 上 **行动 4～6 全部通过** 后，将以下文件 cherry-pick 到 [`ORB_SLAM3_COPY`](../ORB_SLAM3_COPY)：

| 文件 |
|------|
| `include/SchurFpgaConfig.h` |
| `include/SchurFpga.h` |
| `src/SchurFpga.cc` |
| `Thirdparty/g2o/g2o/core/schur_fpga_hook.h` |
| `Thirdparty/g2o/g2o/core/block_solver.hpp`（FPGA 分支） |
| `CMakeLists.txt`（`ORB_SLAM3_SCHUR_FPGA` 选项） |
| `tools/schur_fpga_smoke_test.cc` |

在 COPY 中同样 `cmake -DORB_SLAM3_SCHUR_FPGA=ON` 编译，用 `stereo_euroc` + `fpga_data` 跑完整链路。

### 目的

- **detailed_comments**：后端 Schur 加速验证环境（含注释、数据采集）。
- **COPY**：Zynq 前端（PL ORB 特征 + `stereo_euroc`）生产工程。
- 合并后，**同一 bitstream** 上可同时使用 ORB PL 与 Schur PL，形成完整加速 SLAM。

---

## 快速检查表

| # | 行动 | 命令/位置 | 通过标准 |
|---|------|-----------|----------|
| 1 | bitstream + 基址 | Vivado / 板子启动 | 地址与 `SchurFpgaConfig.h` 一致 |
| 2 | golden 数据 | `Data/Kernel3/*.csv` | 三个文件存在 |
| 3 | 编译 | `cmake -DORB_SLAM3_SCHUR_FPGA=ON && make` | CMake 提示 ENABLED |
| 4 | smoke test | `sudo ./tools/schur_fpga_smoke_test` | 输出 `PASS` |
| 5 | 跑 SLAM | `sudo ./Examples/...` | 无 timeout，不崩溃 |
| 6 | 验证 | 轨迹 + `schur_io_summary.txt` | 精度可接受，耗时下降 |
| 7 | 合并 COPY | cherry-pick | 前端+后端板端联调 OK |

---

## 编译内存不足（virtual memory exhausted）

### 原因

ORB-SLAM3 源文件很大（`Tracking.cc`、`KeyFrame.cc` 等），默认 **`-O3 -march=native`** 加上 **`make -j8`** 时，多个 `g++` 同时跑会把 Zynq 上有限的 RAM + swap 耗尽。

### 你要做什么（按顺序尝试）

**方案 A — 只验证 PL（推荐先做）**

smoke test **不依赖** `libORB_SLAM3.so`，不必编整个工程：

```bash
cd build
rm -rf *    # 若曾用 -j 并行失败，建议清空重建
cmake .. -DORB_SLAM3_SCHUR_FPGA=ON -DORB_SLAM3_LOW_MEMORY_BUILD=ON
make -j1 schur_fpga_smoke_test
sudo ../tools/schur_fpga_smoke_test
```

**方案 B — 编完整库，降低单次编译占用**

```bash
cmake .. -DORB_SLAM3_SCHUR_FPGA=ON -DORB_SLAM3_LOW_MEMORY_BUILD=ON
make -j1
```

**方案 C — 增加 swap（板载 RAM ≤ 1GB 时建议）**

```bash
sudo fallocate -l 2G /swapfile
sudo chmod 600 /swapfile
sudo mkswap /swapfile
sudo swapon /swapfile
free -h
# 然后再 make -j1
```

**方案 D — 在 PC 上交叉编译**

在内存充足的 x86 主机用 Petalinux / 工具链交叉编译 ARM 产物，再拷贝到板子，避免在板上编 ORB-SLAM3。

### 目的

- **方案 A**：用最小目标确认 PL 硬件正常，不被全量编译卡住。
- **B/C**：在板上编库时的标准降内存手段。
- **D**：嵌入式上编大型 C++ 工程的常规做法。

---

## 常见问题

**Q：PC 上能跑 smoke test 吗？**  
A：不能。需要 Zynq 板、`/dev/mem` 和已加载的 bitstream。

**Q：没有 root 怎么办？**  
A：为运行用户配置 `/dev/mem` 访问权限，或使用 `sudo`。否则只能走 CPU 回退路径。

**Q：smoke test 过但 SLAM 慢或错？**  
A：smoke 只测单块标准向量；SLAM 中矩阵数值范围大，需做行动 6 的精度与 CSV 对比。

**Q：前端还要改吗？**  
A：本期不改。前端仍在 COPY 的 PL ORB；本清单只覆盖 **后端 kernel3**。

---

*文档版本：2026-05-27 | 对应 KERNEL3 PL 加速实施完成后的板端联调流程*
