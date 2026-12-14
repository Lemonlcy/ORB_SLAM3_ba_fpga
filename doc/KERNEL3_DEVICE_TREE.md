# Kernel3 Schur PL — 设备树配置说明

> 适用：Zynq + `top_wrapper` + `axi_bram_ctrl` + `shared_bram`  
> PS 软件：[`SchurFpga.cc`](src/SchurFpga.cc) 经 **`/dev/mem`** 访问物理地址，**不强制**专用内核驱动。  
> 基址：`axi_bram_ctrl` `0x80000000`，`top_wrapper_0` `0x80010000`

---

## 1. 你需要设备树做什么？

| 目的 | 是否必须 |
|------|----------|
| 让内核知道 PL 上有这两个 AXI 从设备 | **推荐**（Petalinux 标准流程） |
| 为 `write_end` 中断预留 `interrupts` 属性 | **可选**（当前 PS 代码用**轮询** `STATUS`，不依赖 IRQ） |
| 让 `/dev/mem` 能 mmap `0x80000000` 一带 | 视内核配置而定（见 §4） |
| 替代 `/dev/mem` 的 UIO 驱动节点 | **可选**（本期未实现） |

**结论**：走 Petalinux 时，**至少要把 Vivado 导出的 PL 节点合进设备树**；多数情况下 **不必单独写 Schur 驱动**，也 **不必为 smoke test 配中断**。

---

## 2. 推荐流程（Petalinux + XSA）

### 2.1 从 Vivado 导出硬件

1. Vivado → **File → Export → Export Hardware**（含 bitstream）→ 得到 `system.xsa`。
2. 确认 Address Editor 中与代码一致：
   - `axi_bram_ctrl` → `0x8000_0000`
   - `top_wrapper_0` → `0x8001_0000`

### 2.2 更新 Petalinux 硬件描述

```bash
cd <petalinux_project>
petalinux-config --get-hw-description=<path_to_xsa_dir>
```

会重新生成 **`pl.dtsi`**（或 `system-conf.dtsi` 里 include 的 PL 片段），其中通常已包含类似节点：

```dts
/* 名称以 Vivado BD 实例名为准，仅作示例 */
axi_bram_ctrl_0: axi_bram_ctrl@80000000 {
    compatible = "xlnx,axi-bram";
    reg = <0x0 0x80000000 0x0 0x2000>;
    xlnx,single-port-bram = <0x0>;
};

top_wrapper_0: top_wrapper@80010000 {
    compatible = "xlnx,top_wrapper-1.0";   /* 以 generated pl.dtsi 为准 */
    reg = <0x0 0x80010000 0x0 0x10000>;
    clocks = <&misc_clk_0>;                  /* 若有 */
    clock-names = "aclk";
    interrupts = <0 89 4>;                   /* 若 intr 接了 IRQ_F2P */
    interrupt-parent = <&intc>;
};
```

**你要做的**：以 **`project-spec/meta-user/recipes-bsp/device-tree/files/system-user.dtsi`** 为补丁入口，**不要手改** `pl.dtsi`（会被 XSA 覆盖），只在 `system-user.dtsi` 里 **追加/修正**。

### 2.3 `system-user.dtsi` 模板（Petalinux 2020.1 / ZynqMP）

在 Petalinux 工程：

`project-spec/meta-user/recipes-bsp/device-tree/files/system-user.dtsi`

**正确写法**（仅 fragment；**`&label` 必须已在 pl.dtsi 中存在**）：

```dts
/* 先 grep 80000000 确认 label，再取消注释；Schur 用 /dev/mem 时可整文件留空 */
/*
&YOUR_BRAM_LABEL {
    status = "okay";
};

&YOUR_TOP_WRAPPER_LABEL {
    status = "okay";
};
*/
```

若尚未核对 label，**不要**写示例里的 `&axi_bram_ctrl_0` / `&top_wrapper_0`，否则会报 `Label or path ... not found`。

**错误写法（会导致你遇到的 dtc 报错）**：

```dts
/dts-v1/;      /* ← 不要写！会报 system-user.dtsi:1.1-9 syntax error */
/plugin/;      /* ← 不要写！Petalinux 已把本文件当 overlay 片段 include */
&axi_bram_ctrl_0 { ... };
```

> Petalinux 会把 `system-user.dtsi` **include 进** `system-top.dts` 再生成 `system-top.dtbo`。  
> 该文件只能是 **`&label { ... };` 补丁**，不能是独立 `.dts` 根节点。

若 `pl.dtsi` 里实例名不是 `axi_bram_ctrl_0` / `top_wrapper_0`，在 `pl.dtsi` 里搜 `80000000`、`80010000` 找到真实 label 再写 `&label`。

### 2.4 重新编译并部署

```bash
petalinux-build
petalinux-package --boot --fsbl ... --fpga ...   # 按你板级流程
# 更新板子上的 BOOT.BIN / image.ub / system.dtb
```

---

## 3. 中断（可选，当前 PS 未用）

`block_design_v2.md` 中 `top_wrapper.intr` → **IRQ_F2P**。若将来改用 `poll`/UIO 而不是轮询寄存器，需在设备树中配对：

1. Vivado **Zynq PS** → **PL-PS Interrupts** 勾选使用的 **Fabric Interrupt** 口（如 `IRQ_F2P[0]`）。
2. 在 `top_wrapper` IP 上把 `intr` 连到该口。
3. 导出 XSA 后，`pl.dtsi` 里会有 `interrupts = <0 N 4>;`。
4. **N** 为 Linux 中断号，与芯片有关，例如：
   - Zynq-7000：`89`～`91` 常见（IRQ_F2P[0..2]）
   - Zynq MPSoC：另一套 SPI 编号，**以 `pl.dtsi` 生成为准**

核对已启动系统：

```bash
cat /proc/interrupts | grep -i top
# 或
ls /sys/firmware/devicetree/base/amba_pl/
```

**当前 [`SchurFpga.cc`](src/SchurFpga.cc) 只轮询 `STATUS.write_end`，不配中断也能完成 smoke test 与 SLAM。**

---

## 4. `/dev/mem` 与 `reserved-memory`

[`SchurFpga`](src/SchurFpga.cc) 使用：

```c
mmap(..., SCHUR_BRAM_BASE);   // 0x80000000
mmap(..., SCHUR_CTRL_BASE);   // 0x80010000
```

### 4.1 内核配置

| 内核选项 | 影响 |
|----------|------|
| `CONFIG_DEVMEM=y` | 提供 `/dev/mem` |
| `CONFIG_STRICT_DEVMEM=n` | 允许 mmap 多数物理地址（**嵌入式常见**） |
| `CONFIG_STRICT_DEVMEM=y` | 仅允许访问「保留内存」等白名单区域 |

在 Petalinux：

```bash
petalinux-config -c kernel
# Device Drivers → /dev/mem virtual device support
# 关闭 STRICT_DEVMEM（若 mmap 失败再查此项）
```

### 4.2 若开启 STRICT_DEVMEM：增加 reserved-memory

在 `system-user.dtsi`：

```dts
/ {
    reserved-memory {
        #address-cells = <2>;
        #size-cells = <2>;
        schur_pl_region: schur-pl@80000000 {
            /* BRAM 8KiB + 控制寄存器 64KiB，可按 Address Editor 跨度加大 */
            reg = <0x0 0x80000000 0x0 0x00020000>;
            no-map;
        };
    };
};
```

**注意**：`no-map` 表示内核不把该区当普通 RAM；与 AXI 外设访问方式需与你们内核版本行为一致。若 mmap 仍失败，优先改 **STRICT_DEVMEM=n** 或改用 **UIO 驱动**（长期方案）。

### 4.3 验证 mmap

```bash
sudo ./tools/schur_fpga_smoke_test
# 失败且 dmesg 有 /dev/mem 相关拒绝 → 查 STRICT_DEVMEM 或 reserved-memory
dmesg | tail -20
```

---

## 5. 与 ORB 前端（COPY）设备树的关系

| 模块 | 设备树 / 用户态 | 工程 |
|------|-----------------|------|
| VDMA、AxiDma、OV5640 | 通常有 **专用 char 驱动** + DT 节点 | `ORB_SLAM3_COPY` |
| Schur `top_wrapper` + BRAM | **`/dev/mem` 直访**，无专用驱动 | `ORB_SLAM3_detailed_comments` |

同一 bitstream 若 **同时包含 ORB 前端 IP 与 Schur IP**，`pl.dtsi` 应包含 **两类节点**；Schur 部分 **不要求** 再创建 `/dev/schur` 节点，除非你自己写驱动。

---

## 6. 检查清单

| 步骤 | 命令 / 位置 | 通过标准 |
|------|-------------|----------|
| XSA 地址 | Vivado Address Editor | `0x80000000` / `0x80010000` |
| PL 进 DT | `pl.dtsi` 或 `/proc/device-tree/amba_pl/` | 能看到 bram / top_wrapper 节点 |
| DTB 已更新 | 板子启动后 `md5sum /boot/system.dtb` | 与本次 build 一致 |
| `/dev/mem` | `ls -l /dev/mem` + smoke test | smoke test **PASS** |
| 中断（可选） | `/proc/interrupts` | 使用 IRQ 方案时再查 |

---

## 7. 常见问题

**Q：`Label or path axi_bram_ctrl_0 not found` / `top_wrapper_0 not found`？**  
A：`pl.dtsi` 里 **没有** 这两个 label（名称与 Vivado 实例名不一致，或 XSA 未包含 Schur IP）。两种处理方式：

**方式 1 — 先让编译通过（Schur 用 `/dev/mem`，通常不必改 DT）**

把 `system-user.dtsi` **清空或只留注释**，不要引用不存在的 `&label`：

```dts
/*
 * Schur kernel3: PS 经 /dev/mem 访问 0x80000000 / 0x80010000，
 * 无需在此追加节点；PL 节点由 Vivado 导出 pl.dtsi 自动生成。
 */
```

然后：

```bash
petalinux-build -c device-tree -x cleansstate
petalinux-build
```

**方式 2 — 确要 patch PL 节点时，先查真实 label**

在 Petalinux 工程根目录：

```bash
grep -r "80000000\|80010000" \
  components/plnx_workspace/device-tree/ \
  project-spec/configs/device-tree/
```

输出里 `@80000000` **上一行** 的 `label:` 才是 `&label` 名，例如可能是：

```dts
axi_bram_ctrl_0: axi-bram@80000000 { ... }   /* &axi_bram_ctrl_0 */
/* 或 */
bram_ctrl: bram@80000000 { ... }              /* &bram_ctrl */
```

把 `system-user.dtsi` 改成实际存在的 label。若 **grep 无结果**，说明当前 XSA/pl.dtsi **未包含** Schur IP，需 Vivado 重新 Export Hardware 后再 `petalinux-config --get-hw-description`。

**Q：`system-user.dtsi:1.1-9 syntax error` / `Unable to parse input tree`？**  
A：几乎总是 **`system-user.dtsi` 第一行写了 `/dts-v1/;` 或 `/plugin/;`**。删掉这两行，只保留 `&节点名 { ... };`。改完后：

```bash
cd /home/zjf/peta_prj/linxPsBase/petalinux
petalinux-build -c device-tree -x cleansstate
petalinux-build
```

**Q：`&axi_bram_ctrl_0` 报 undefined label？**  
A：label 与 `pl.dtsi` 不一致。在工程里搜实际名称：

```bash
grep -r "80000000\|80010000" project-spec/configs/ components/plnx_workspace/device-tree/
```

把 `system-user.dtsi` 里的 `&axi_bram_ctrl_0` 改成 `pl.dtsi` 里 **`@80000000` 前面的 label**（例如 `&axi_bram_ctrl_0` 或 `&my_bram_ctrl`）。

**Q：没有 Petalinux，只有厂商给的现成镜像？**  
A：若 bitstream 已含 Schur IP且地址不变，**可能无需改 DT** 即可 smoke test；若 mmap 失败，向厂商要 **带 PL 节点的 dts** 或内核 `CONFIG_STRICT_DEVMEM` 配置说明。

**Q：`pl.dtsi` 里没有 `top_wrapper`？**  
A：重新 `petalinux-config --get-hw-description`；确认 Vivado BD 里 IP 在 **Auto Address** 且导出 XSA 时包含 PL。

**Q：设备树配了但 smoke test timeout？**  
A：多为 **bitstream 未加载** 或 **基址不一致**，不一定是 DT 问题；先用 Vivado 地址与 `SchurFpgaConfig.h` 对齐。

**Q：要不要为 `axi_bram_ctrl` 配 `memory-region`？**  
A：一般 **不需要**；BRAM 控制器由 AXI 访问，PS 侧通过其映射地址读写即可，与 DDR `reserved-memory` 不同。

---

## 8. 相关文件

| 文件 | 说明 |
|------|------|
| [`include/SchurFpgaConfig.h`](include/SchurFpgaConfig.h) | PS 物理基址 |
| [`block_design_v2.md`](block_design_v2.md) | PL 互联与 IRQ |
| [`KERNEL3_行动清单.md`](KERNEL3_行动清单.md) | 板端执行步骤 |
| [`SCHUR_FPGA_BUILD.md`](SCHUR_FPGA_BUILD.md) | 编译与 smoke test |

---

*文档版本：2026-05-27 | PS 使用 /dev/mem 轮询方案，中断节点为可选增强*
