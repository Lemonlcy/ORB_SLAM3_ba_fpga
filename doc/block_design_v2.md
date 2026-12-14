# Schur Elimination Accelerator — 设计文档 v2

*最后更新：2026-05-13*

> **v2 变更摘要**：AXI-Stream 数据通路 → 共享 BRAM + 全寄存器双缓冲 + 流水线重叠  
> `serial_to_bram` / `bram_to_serial` → `bram_bridge`  
> 内部 BRAM → 寄存器阵列, wrapper → 直接扁平寄存器  
> `zone_ready` 握手协议 (PS 控制块计数, PL 按需继续)

---

## 1. 架构概述

```
                            ┌──────────────────────────────┐
                            │       Shared BRAM             │
                            │    2048 depth × 32bit         │
                            │    True Dual Port (唯一BRAM)  │
                            │  ┌──────────┬──────────┐      │
                            │  │  Zone A  │  Zone B  │      │
                            │  │ (0~255)  │(256~511) │      │
                            │  └──────────┴──────────┘      │
                            └──────┬──────────┬────────────┘
                                   │          │
                          Port A   │          │  Port B
                      ┌────────────┘          └────────────┐
                      ▼                                   ▼
              ┌──────────────┐                  ┌──────────────────────────┐
              │ AXI BRAM     │                  │       top_wrapper        │
              │ Controller   │                  │   (唯一对外顶层 IP)       │
              │ (Xilinx IP)  │                  │                          │
              └──────┬───────┘                  │  ┌────────────────────┐  │
                     │                          │  │  AXI4-Lite 控制口   │  │
                     │ AXI4                     │  │ (CTRL/STATUS 寄存器) │  │
              ┌──────┴───────┐    AXI4-Lite     │  └────────────────────┘  │
              │   PS (CPU)   │ ←─────────────→ │                          │
              │              │                  │  ┌────────────────────┐  │
              │ 写B/D/BT到   │                  │  │    bram_bridge      │  │
              │ Zone A/B     │   zone_ready     │  │ (Reader/Writer FSM) │  │
              │ 读BDBT从     │ ←──────────────→ │  │ 乒乓管理 + 流水调度  │  │
              │ Zone A/B     │    write_end     │  └────────┬───────────┘  │
              │              │                  │           │              │
              │   IRQ_F2P    │ ←─── intr ───── │  ┌────────┴───────────┐  │
              └──────────────┘                  │  │ Bank0/1 寄存器阵列  │  │
                                                │  │ mat_mul_step1 (3FMA)│  │
                                                │  │ mat_mul_step2 (6FMA)│  │
                                                │  └────────────────────┘  │
                                                └──────────────────────────┘
```

**内部双缓冲流水线：**
```
Bank0: B_reg0/D_reg0/BT_reg0 → step1 → BD_reg0 → step2 → BDBT_reg0 → Writer → BRAM
Bank1: B_reg1/D_reg1/BT_reg1 → step1 → BD_reg1 → step2 → BDBT_reg1 → Writer → BRAM
重叠:  Reader(Bank1) ∥ step2(Bank0)    Writer(Bank0) ∥ step1(Bank1)
```

### 与旧方案对比

| 对比项 | 旧方案 (AXI-Stream) | 新方案 (全寄存器双缓冲) |
|--------|---------------------|-------------------------|
| 数据输入 | AXI-Stream 23拍×64bit | PS→BRAM Zone, PL 读 |
| 数据输出 | AXI-Stream 18拍×64bit | PL→BRAM Zone, PS 读 |
| 输入模块 | `serial_to_bram` | `bram_bridge` (Reader) |
| 输出模块 | `bram_to_serial` | `bram_bridge` (Writer) |
| 中断 | 无 | GPIO (write_end, 2拍, 每块一次) |
| 内部存储 | 5 块 BRAM | **0 块 BRAM** (双缓冲寄存器阵列) |
| 共享存储 | 无 | 1 块 shared_bram (2048×32bit) |
| 流水线 | 纯串行 | **I/O 与计算重叠** |
| 块计数 | — | **PS 侧管理** (zone_ready 握手) |

### 矩阵维度与数据规模

| 矩阵 | 维度 | 元素数 | 数据类型 |
|------|------|:------:|----------|
| **B** (B_i1l) | 6 × 3 | 18 | FP32 |
| **D** (D_inv) | 3 × 3 | 9 | FP32 |
| **BT** (B_i2l_T) | 3 × 6 | 18 | FP32 |
| **BD** (中间结果) | 6 × 3 | 18 | FP32 |
| **BDBT** (输出) | 6 × 6 | 36 | FP32 |

---

## 2. 共享 BRAM

### 规格

| 属性 | 值 |
|------|-----|
| 类型 | True Dual Port RAM |
| 深度 | **2048** × 32bit |
| Port A | PS 侧 AXI BRAM Controller (读写) |
| Port B | PL 侧 `bram_bridge` (读写) |
| 时钟 | 两端共用 `pl_clk` |
| 读延迟 | 2 拍 (Primitive Output Register) |

### 双缓冲分区

| Zone | 地址范围 | 用途 |
|------|----------|------|
| **Zone A** | `0x000 ~ 0x0FF` (0~255) | 偶数块 (block 0, 2, 4, …) |
| **Zone B** | `0x100 ~ 0x1FF` (256~511) | 奇数块 (block 1, 3, 5, …) |
| 保留 | `0x200 ~ 0x7FF` (512~2047) | 未来扩展 |

### Zone 内部布局

| 偏移 | 地址范围 | 大小 | 内容 | 方向 |
|:----:|----------|:----:|------|:----:|
| 0x00 | 0 ~ 17 | 18w | **B 矩阵** | PS→PL |
| 0x12 | 18 ~ 26 | 9w | **D 矩阵** | PS→PL |
| 0x1B | 27 ~ 44 | 18w | **BT 矩阵** | PS→PL |
| 0x2D | 45 ~ 62 | 18w | 保留 (对齐) | — |
| 0x3F | 63 ~ 98 | 36w | **BDBT 结果** | PL→PS |
| 0x63 | 99 ~ 255 | 157w | 保留 | — |

> Zone B 地址 = Zone A 地址 + `0x100`。所有矩阵行优先存储。

---

## 3. 模块：bram_bridge

### 概述

核心桥接和流水线调度模块，负责共享 BRAM Port B 的读写、双缓冲 Bank 管理、以及 mat_mul_step1/step2 的流水线启动。

`zone_ready` 是 PS↔PL 的握手信号：PS 写 1 表示"当前 Zone 数据已就绪，PL 可以读取"；PS 写 0 表示"这是最后一块，做完停止"。

### 3.1 流水线策略

```
Bank0: [Reader: BRAM→Bank0] → [step1 on Bank0] → [step2 on Bank0] → [Writer: Bank0→BRAM]
Bank1:        [Reader: BRAM→Bank1] → [step1 on Bank1] → [step2 on Bank1] → [Writer: Bank1→BRAM]

重叠窗口:
  ① step2(Bank0) ∥ Reader(Bank1)    — step2 计算与下一块 BRAM 读取重叠
  ② step1(Bank1) ∥ Writer(Bank0)    — step1 计算与上一块 BRAM 写回重叠
```

### 3.2 Reader 流水化优化

**问题**：共享 BRAM 有 2 拍读延迟。若串行读取，每次 3 拍，45 次 = 135 拍。

**优化**：地址发送与数据锁存流水化重叠。

```
优化前 (串行, 3拍/次):
  clk:  [addr0] [wait] [wait] [latch0+we] [addr1] [wait] [wait] [latch1+we] ...
  吞吐: 1次/3拍 → 45×3 = 135拍

优化后 (流水, 1拍/次稳态):
  clk:  [addr0] [addr1] [addr2] [latch0+we] [latch1+we] [latch2+we] [latch3+we] ...
         └─ 2拍启动延迟 ─┘  └────────── 稳态: 1次/拍 ──────────────┘
  吞吐: 2 + 45 + 2(drain) = 49拍
```

**Reader FSM**：

```
S_IDLE → S_PREFETCH (发2地址填流水线) → S_STREAM (每拍发地址+锁存2拍前数据)
→ S_DRAIN (排空最后2数据) → S_DONE
```

### 3.3 流水线 FSM

#### 顶层调度

```
S_IDLE:
  bank=0, zone=0
  等 start → 启动 Reader(Bank0, ZoneA)

S_WAIT_BANK0_LOADED:
  Reader 完成 → 发 s1_start

S_STEP1_RUNNING:
  等 s1_busy↓ → 发 s2_start
  ⚡ 同时: 若 Bank1 空闲, 启动 Reader(Bank1, ZoneB)  // 重叠①

S_STEP2_RUNNING:
  等 s2_busy↓ → 启动 Writer(Bank0, ZoneA)
  ⚡ 同时: 若 Reader 完成 Bank1, 发 s1_start  // 重叠②

S_WAIT_WRITE:
  Writer 完成 → write_end=1 (2拍) → 中断
  zone=~zone, bank=~bank
  等 intr_clr 后检查 zone_ready:
    若 zone_ready=1 → Reader 读新 Zone → 继续流水线
    若 zone_ready=0 → 跳回 S_IDLE, busy=0, 等下次 start
```

#### Writer 子FSM

```
IDLE → S_READ_BDBT_REG → S_WRITE_BRAM
  从 BDBT_reg[bank] 组合逻辑 MUX (idx=35→0) 读 36 个 FP32
  写入 BRAM Zone[zone] addr 63→98, 共 36 拍
```

### 3.4 接口

```verilog
module bram_bridge (
    input  clk, resetn,
    input         start,           // 1拍正脉冲
    output        busy,
    output        write_end,       // 2拍脉冲 → GPIO
    input         intr_clr,
    input         zone_ready,      // PS→PL: 1=数据就绪继续, 0=停止
    output        active_bank,     // 当前计算 Bank (0/1)
    output        active_zone,     // 当前 BRAM Zone (0=A, 1=B)

    output [10:0] bram_addr,
    output        bram_en, output [3:0] bram_we, output [31:0] bram_wdata,
    input  [31:0] bram_rdata,

    // Bank 0 / Bank 1 寄存器写口 (B:18, D:9, BT:18)
    output [17:0] B_reg0_we, B_reg1_we;
    output [31:0] B_reg0_d_0..17, B_reg1_d_0..17;
    output [8:0]  D_reg0_we, D_reg1_we;
    output [31:0] D_reg0_d_0..8, D_reg1_d_0..8;
    output [17:0] BT_reg0_we, BT_reg1_we;
    output [31:0] BT_reg0_d_0..17, BT_reg1_d_0..17;

    // BDBT 寄存器读口 (每 Bank 36 个)
    input  [31:0] BDBT_reg0_0..35, BDBT_reg1_0..35;

    output        s1_start;  input s1_busy;
    output        s2_start;  input s2_busy;
);
```

---

## 4. 模块：mat_mul_step1（3 FMA 并行版）

完成 **B(6×3) × D(3×3) = BD(6×3)**。B 和 D 为扁平寄存器阵列 (组合逻辑 0 拍读出)。

### 设计决策

| 决策项 | 选择 |
|--------|------|
| 计算顺序 | 逐行: BD[0][0..2] → … → BD[5][0..2] |
| B 读出 | 18路 case MUX + bank MUX |
| D 读出 | 9路 case MUX (3 读口), `D_raddr_n = k*3 + n` |

### 状态机

```
S_IDLE → S_FETCH_ROW → S_SEND_3WAY → S_WAIT_3WAY → S_WRITE_BD / S_NEXT_MAC → … → S_DONE
```

| 状态 | 动作 |
|------|------|
| S_IDLE | 等 start, i=0, k=0 |
| S_FETCH_ROW | 设 `B_addr=i*3+k`, `D_raddr_n=k*3+n`; 组合逻辑当拍稳定 |
| S_SEND_3WAY | 3 FMA 同时发 A/B/C |
| S_WAIT_3WAY | 等 3 路 m_tvalid (17 拍) |
| S_WRITE_BD | k=2: write_cnt=0,1,2 依次写 BD_reg (3 拍) |
| S_NEXT_MAC | k<2→k++; k=2→i++,k=0; i=6→S_DONE |

### 接口

```verilog
module mat_mul_step1 (
    input  clk, resetn, start, bank_sel,
    input  [31:0] B_reg0_0..17, B_reg1_0..17,
    input  [31:0] D_reg0_0..8,  D_reg1_0..8,
    // 3 FMA 接口 ...
    output wea_BD;  output [4:0] addra_BD;  output [31:0] dina_BD;
    output busy
);
```

### 性能

| 指标 | 值 |
|------|:--:|
| 预计周期 | **~41 拍** (0 拍读 + 17拍FMA主导 + 3拍写BD) |

---

## 5. 模块：mat_mul_step2（6 FMA 并行版）

完成 **BD(6×3) × BT(3×6) = BDBT(6×6)**。BD 和 BT 为扁平寄存器阵列。

### 设计决策

| 决策项 | 选择 |
|--------|------|
| 计算顺序 | 逐行: BDBT[0][0..5] → … → BDBT[5][0..5] |
| BD 读出 | 18路 case MUX + bank MUX (六路共享同一值) |
| BT 读出 | 18路 case MUX + bank MUX (6 读口), `BT_raddr_j = k*6 + j` |

### 状态机

```
S_IDLE → S_FETCH_ROW → S_SEND_6WAY → S_WAIT_6WAY → S_WRITE_6WAY / S_NEXT_MAC → … → S_DONE
```

| 状态 | 动作 |
|------|------|
| S_IDLE | 等 start, i=0, k=0 |
| S_FETCH_ROW | 设 `BD_addr=i*3+k`, `BT_raddr_j=k*6+j` |
| S_SEND_6WAY | 6 FMA 同时发 A/B/C |
| S_WAIT_6WAY | 等 6 路 m_tvalid (17 拍) |
| S_WRITE_6WAY | k=2: write_cnt=0~5 依次写 6 结果 (6 拍) |
| S_NEXT_MAC | k<2→k++; k=2→i++,k=0; i=6→S_DONE |

### 接口

```verilog
module mat_mul_step2 (
    input  clk, resetn, start, bank_sel,
    input  [31:0] BD_reg0_0..17, BD_reg1_0..17,
    input  [31:0] BT_reg0_0..17, BT_reg1_0..17,
    // 6 FMA 接口 ...
    output wea_BDBT;  output [5:0] addra_BDBT;  output [31:0] dina_BDBT;
    output busy
);
```

### 性能

| 指标 | 值 |
|------|:--:|
| 预计周期 | **~59 拍** (0 拍读 + 17拍FMA主导 + 6拍串行写) |

---

## 6. Floating-point FMA IP 配置

| 参数 | 值 |
|------|-----|
| IP 核 | `floating_point` v7.1 |
| 模式 | Fused Multiply-Add: `Result = (A*B) + C` |
| 精度 | Single (32-bit) |
| **实测延迟** | **17 拍** |
| ARESETn | ✅ (每轮复位 ≥2 拍) |
| RESULT TREADY | ✅ |
| Use Maximum Latency | ✅ |

### FMA 实例

| 模块 | FMA 数量 | DSP |
|------|:-------:|:---:|
| mat_mul_step1 | 3 | ~6 |
| mat_mul_step2 | 6 | ~12 |
| **总计** | **9** | **~18** |

---

## 7. 寄存器映射（集成于 `top_wrapper` 内部）

> 控制寄存器逻辑内嵌在 `top_wrapper` 中，通过 AXI4-Lite 接口对外暴露。
> PS 通过该接口读写 CTRL/STATUS，`top_wrapper` 的中断信号 `intr` 直接连到 Zynq IRQ_F2P。

### 寄存器定义

| 寄存器 | 偏移 | 位 | 访问 | 用途 |
|--------|:----:|:--:|:----:|------|
| `CTRL` | 0x00 | [0] | RW | **start** — PS 写 1 启动, PL 自动清零 |
| | | [1] | RW | **intr_clr** — PS 写 1 清除中断 |
| | | [2] | RW | **zone_ready** — PS 写 1: 数据就绪继续; 0: 停止 |
| | | [31:3] | — | 保留 |
| `STATUS` | 0x04 | [0] | RO | **busy** |
| | | [1] | RO | **write_end** (中断状态) |
| | | [3:2] | RO | **active_zone** (0=A, 1=B) |
| | | [5:4] | RO | **active_bank** (0/1) |
| `RESERVED2` | 0x08 | — | — | 保留 |
| `RESERVED3` | 0x0C | — | — | 保留 |

### zone_ready 握手协议

```
PL 侧逻辑:
  Writer 完成 → write_end=2拍 → 等 intr_clr → 读 zone_ready
    zone_ready=1 → Reader 读取下一个 Zone → 继续
    zone_ready=0 → S_IDLE, busy=0

PS 侧逻辑 (在中断 ISR 中):
  每收到一次 write_end 中断:
    读 STATUS[active_zone] → 知道哪个 Zone 刚完成
    从该 Zone 读 BDBT 结果
    若有下一块: 写新 B/D/BT 到该 Zone, 置 CTRL={zone_ready=1, intr_clr=1}
    若是最后一块: 置 CTRL={zone_ready=0, intr_clr=1}
```

### PS 软件流程

#### 单块模式

```
1. PS 写 B/D/BT 到 Zone A (addr 0~44)
2. PS 写 CTRL={zone_ready=1, start=1}
3. 等 GPIO 中断
4. PS 读 Zone A addr 63~98 获取 BDBT
5. PS 写 CTRL={zone_ready=0, intr_clr=1}  // PL 回到 S_IDLE
```

#### 连续多块模式 (PS 侧计数)

```
1. PS 预写 Block 0 → Zone A, Block 1 → Zone B
2. PS 写 CTRL={zone_ready=1, start=1}
3. 循环 (PS 内部计数 N 块):
   a. 等 GPIO 中断
   b. 读 STATUS[active_zone], 从该 Zone 读 BDBT
   c. 若还有下一块: 写新数据到刚读完的 Zone
   d. 写 CTRL={zone_ready=(是否还有下一块), intr_clr=1}
4. busy=0 全部完成
```

---

## 8. 顶层连线 (top_wrapper)

### 内部结构

```
top_wrapper
├── bram_bridge u_bridge
│    bank_sel → step1/step2 + 各寄存器阵列
│    B/D/BT 写口 → Bank0/1 寄存器阵列
│    BDBT 读口 ← Bank0/1 BDBT 寄存器阵列
│    s1_start/s2_start → step1/step2
│    write_end → GPIO
│
├── Bank0: B(18)+D(9)+BT(18)+BD(18)+BDBT(36)
├── Bank1: 同上
│
├── mat_mul_step1 u_s1 (3 FMA)
│    输入: B/D 寄存器 (bank_sel 选通)
│    输出: wea/addra/dina → BD 寄存器 (当前 Bank)
│
└── mat_mul_step2 u_s2 (6 FMA)
    输入: BD/BT 寄存器 (bank_sel 选通)
    输出: wea/addra/dina → BDBT 寄存器 (当前 Bank)
```

### 接口

| 方向 | 信号 | 位宽 | 说明 |
|------|------|------|------|
| in | `clk`, `resetn` | 1 | |
| **AXI4-Lite 控制口** |||
| in | `s_axi_*` | — | PS ↔ top_wrapper 控制面 (CTRL/STATUS) |
| out | `intr` | 1 | → Zynq IRQ_F2P (write_end 中断) |
| **共享 BRAM Port B** |||
| out | `bram_addr` | 11 | 2048深度 |
| out | `bram_en` | 1 | |
| out | `bram_we` | 4 | |
| out | `bram_wdata` | 32 | |
| in | `bram_rdata` | 32 | |

---

## 9. 时序与性能分析

### 流水线级数

| 流水级 | 模块 | 延迟 | 说明 |
|:------:|------|:----:|------|
| **Stage 0** | Reader (优化后) | **~49 拍** | BRAM读流水化 + 寄存器写 |
| **Stage 1** | mat_mul_step1 | **~41 拍** | 寄存器 0 拍读出 |
| **Stage 2** | mat_mul_step2 | **~59 拍** | 寄存器 0 拍读出 + 6拍串行写 |
| **Stage 3** | Writer | **~36 拍** | BRAM 写 |

> **瓶颈**：Step2 (59 拍)。

### 流水线时序图

```
          |______ Block 0 ______|______ Block 1 ______|______ Block 2 ______|
Reader:   [读A→B0 49拍]          [读B→B1 49拍]          [读A→B0 49拍]
step1:              [B×D 41]               [B×D 41]               [B×D 41]
step2:                        [BD×BT 59]               [BD×BT 59]
Writer:                                  [B0→A 36]                [B1→B 36]
intr:                                              ↑WE                    ↑WE
```

### 性能指标

| 指标 | 单块 | 连续 N 块 |
|------|:----:|:--------:|
| 首块延迟 | ~185 拍 | ~185 拍 |
| 后续块间隔 | — | ~59 拍 |
| N 块总延迟 | N×185 | 185+(N-1)×59 |
| @200MHz, N=1 | **0.93 μs** | — |
| @200MHz, N=10 | 9.25 μs | **~3.6 μs** |

---

## 10. 资源估算

### 寄存器

| 名称 | 数量 | FF |
|------|:----:|:-----:|
| B_reg[0..1] | 2 × 18 | 1152 |
| D_reg[0..1] | 2 × 9 | 576 |
| BT_reg[0..1] | 2 × 18 | 1152 |
| BD_reg[0..1] | 2 × 18 | 1152 |
| BDBT_reg[0..1] | 2 × 36 | 2304 |
| **合计** | **198 × 32bit** | **~6336** |

### 总体资源

| 资源 | 用量 | XC7Z045 占比 |
|------|:----:|:----------:|
| BRAM | 1 块 | <0.1% |
| DSP | ~18 | ~2% |
| FF | ~8,000 | ~1.8% |
| LUT | ~3,000 | ~1.4% |

---

## 11. Block Design 连接

```
PS (Zynq MP)
 ├── M_AXI_GP0 → AXI Interconnect → top_wrapper (S00_AXI)  ← AXI4-Lite 控制口
 └── S_AXI_HP0 ← AXI BRAM Controller
                       │
                Port A │
                ┌──────┴──────┐
                │ shared_bram │  2048×32bit, ZoneA/ZoneB
                └──────┬──────┘
                Port B │
 ┌─────────────────────┘
 │  top_wrapper (唯一顶层 IP)
 │  ├── S00_AXI ← AXI4-Lite (CTRL/STATUS 寄存器)
 │  ├── intr → IRQ_F2P (write_end 中断)
 │  ├── bram_* ↔ shared_bram Port B
 │  ├── bram_bridge (Reader/Writer + zone_ready 握手)
 │  ├── Bank0/1 寄存器阵列
 │  ├── mat_mul_step1 (3 FMA)
 │  └── mat_mul_step2 (6 FMA)
```

---

## 12. 验证计划

### 测试平台

`tb_bram_bridge.sv`（替代 `tb_single_test.sv`）:
- BRAM model: 2048×32bit TDP
- 预加载 Zone A/B 测试数据
- 多块测试: 连续 3 块, 验证流水线重叠和 zone_ready 握手

### 测试数据 (FP32)

| 矩阵 | 值 |
|------|-----|
| B | 1.0 ~ 18.0 |
| D | 19.0 ~ 27.0 |
| BT | 28.0 ~ 45.0 |

### BDBT 期望值 (6×6, B=1..18, D=19..27, BT=28..45)

| i\j | 0 | 1 | 2 | 3 | 4 | 5 |
|:---:|------:|------:|------:|------:|------:|------:|
| 0 | 14760 | 15192 | 15624 | 16056 | 16488 | 16920 |
| 1 | 35982 | 37035 | 38088 | 39141 | 40194 | 41247 |
| 2 | 57204 | 58878 | 60552 | 62226 | 63900 | 65574 |
| 3 | 78426 | 80721 | 83016 | 85311 | 87606 | 89901 |
| 4 | 99648 | 102564 | 105480 | 108396 | 111312 | 114228 |
| 5 | 120870 | 124407 | 127944 | 131481 | 135018 | 138555 |

### 验证项

| 测试项 | 检查点 |
|--------|--------|
| Reader 流水化 | B/D/BT 寄存器值与期望一致 |
| Step1 BD | BD_reg 正确 |
| Step2 BDBT | BDBT_reg 正确 |
| Writer | 共享 BRAM 输出区与期望一致 |
| write_end | 2 拍高电平 |
| zone_ready 握手 | zone_ready=0 时 PL 停止, =1 时继续 |
| 流水线重叠 | step2(Block N) 与 Reader(Block N+1) 时间重叠 |

---

## 13. 风险与注意事项

| 风险 | 缓解措施 |
|------|----------|
| **zone_ready 握手延迟** | PS 在 ISR 中写完新数据后同时置 `zone_ready=1` 和 `intr_clr=1`。PL 等 `intr_clr` 后才检查 `zone_ready`——此时 PS 已完成写入, 无数据竞争 |
| **Reader 流水化时序** | Prefetch→Stream→Drain, Stream 阶段每拍同时发地址+锁存 2 拍前数据 |
| **write_end 脉宽** | 2 拍, GPIO 上升沿触发 |
| **寄存器 case MUX 时序** | step1 B(18+2:1) / D(9+2:1), step2 BD(18+2:1) / BT(18+2:1×6)。若时序不收敛, BT 复制为 2 副本各供 3 路 |
| **FMA 反馈扇出** | Step1 B[i][k]→3 FMA, Step2 BD[i][k]→6 FMA; 必要时插流水寄存器 |
| **寄存器总用量** | ~6336 FF (XC7Z045 ~1.4%), 资源充裕 |

---

## 14. 踩坑记录

| 问题 | 根因 | 修复 |
|------|------|------|
| AXI-Stream valid 同态清除 | S_SEND 中 tvalid 与 tready 同沿清 0 | 拆为 S_SEND → S_SEND_HOLD |
| BRAM 读数据偏移 2 地址 | BRAM IP 2 拍 Output Register | FSM 增加 READ_WAIT1→READ_WAIT2 |
| FMA 延迟 17 拍 | floating_mul_add 全流水 | MAC 反馈链天然对齐 |
| BRAM 写冲突警告 | 仿真模型同地址同时读写 | 不影响功能, Collision Check=None |
| `output reg bram_clkb/rstb` 双重驱动 | 声明为 `reg` 但用 `assign` 硬连线 | 改为 `output wire` (Vivado VRFC 报错) |
| `4'd19` 字面量截断 | `D_reg_addr <= rd_count[3:0] - 4'd19`，19 超出 4 bit 范围被截为 3 | 改为 `rd_count - 6'd19`，用全 6 bit 减法避免位宽截断 |
| Reader FSM 数据偏移 1 拍 | `RD_STREAM` 中用 `rd_data_d` 写寄存器，但 `rd_data_d <= bram_doutb` 为非阻塞赋值，同一周期未更新 | 改为直接用 `bram_doutb` 写寄存器 (1 拍读延迟下数据已在输出端) |
| DRAIN 覆写 BT[17] 为 0 | DRAIN 中再次写 BT[17] 时 `bram_enb` 已清零，`bram_doutb=0` 覆写正确值 | 删除 DRAIN 中重复的 BT 写操作（STREAM 的最后一次迭代已写入） |
| BRAM 仿真模型竞态导致 Reader 数据偏移 1 拍 | `tb_top_wrapper.sv` 中 BRAM 模型用 `bram_doutb_reg <= bram_mem[bram_addrb]` 非阻塞赋值，Reader 在同一周期读 `bram_doutb` 读到的是旧值（delta 周期竞态） | 改为组合逻辑输出 `assign bram_doutb = bram_mem[bram_addrb]`，地址由 Reader 提前 1 拍发送保证 1 拍有效延迟 |
| step1/step2 寄存器写地址方向与读取方向相反 | step1 写 BD 从 addr 17→0 递减，但 step2 的 flat MUX 从 addr 0 开始读；step2 写 BDBT 从 addr 35→0 递减，但 Writer 从 addr 0 开始读 | `mat_mul_step1.v`: `bd_base_waddr` 改为从 0 递增（`+3/行`）；`mat_mul_step2.v`: `bdbt_base_waddr` 改为从 0 递增（`+6/行`） |
| Vivado xsim `shortreal` 函数参数 bug | `tb_top_wrapper.sv` 中用 `expected_bdbt(int i, j)` 函数计算期望值，xsim 中函数参数 `i` 被忽略，`bd_val(i,0)` 始终返回 i=0 的结果（138,144,150） | 改用预计算查找表 `int exp_bdbt[0:35]`，用 `$shortrealtobits(字面常量)` 初始化，避免运行时函数调用 |
| `bram_bridge` 多驱动：BRAM 信号 (`bram_enb`/`bram_web`/`bram_addrb`/`bram_dinb`) 被 Reader FSM 和 Writer FSM 两个 `always` 块同时驱动 | Reader 和 Writer 各自独立控制 BRAM，但 Vivado 不允许同一 reg 在多个 `always` 块中赋值 | 引入内部信号 `rd_bram_*` / `wr_bram_*`，新增组合逻辑仲裁 `always @(*)` 块统一输出 BRAM 信号 |
| `bram_bridge` 多驱动：`rd_state`/`wr_state` 被顶层 FSM 和 Reader/Writer 子 FSM 两个 `always` 块同时驱动 | 顶层 FSM 直接操作子 FSM 的状态寄存器（`rd_state <= RD_PREFETCH` 等） | 引入 1 拍脉冲信号 `rd_start`/`wr_start`，顶层 FSM 只发启动脉冲，子 FSM 在 `IDLE` 状态响应脉冲自行跳转，`DONE` 后自行回 `IDLE` |
| `bram_bridge` 仲裁竞争：`wr_state` 跳转与 `wr_bram_enb` 赋值同时发生，组合逻辑仲裁立即选错分支 | `WR_WRITE_BRAM` 中 `wr_bram_enb<=1` 和 `wr_state<=WR_DONE` 同为非阻塞赋值，仲裁 `always @(*)` 看到 `wr_state!=WR_WRITE_BRAM` 选了 Reader 分支，导致最后一个 BDBT 写入丢失 | 仲裁条件从 `wr_state == WR_WRITE_BRAM` 改为 `wr_bram_enb`（直接用写使能信号判断），避免状态跳转竞争 |
| **准则：禁止多驱动** | **一个 net（wire/reg）只能有一个驱动源**。同一信号不得在多个 `always` 块中赋值，也不得同时被 `assign` 和 `always` 块驱动。子模块间用内部信号 + 仲裁/MUX 隔离 | 所有修改遵循此准则，全面检查 `top_wrapper.v` / `bram_bridge.v` / `mat_mul_step1.v` / `mat_mul_step2.v` 确认零多驱动 |

---

## 15. 实施步骤（以 `top_wrapper` IP 为目标）

| 步骤 | 内容 | 依赖 |
|:----:|------|------|
| **1** | 定义 `top_wrapper` 顶层端口、寄存器映射和内部组件边界 | — |
| **2** | 创建 `shared_bram` IP (2048×32bit TDP) | 1 |
| **3** | 创建 `bram_bridge.v` (Reader/Writer FSM + `zone_ready` 握手 + 流水线调度) | 1,2 |
| **4** | 修改 `mat_mul_step1.v`：B/D 扁平寄存器 + `bank_sel` + case MUX，删除 `addrb_B/doutb_B/READ_WAIT` | 1 |
| **5** | 修改 `mat_mul_step2.v`：BD/BT 扁平寄存器 + `bank_sel` + case MUX，删除 `addrb_BD/doutb_BD/READ_WAIT` | 1 |
| **6** | 在 `top_wrapper` 内实现 AXI4-Lite 控制寄存器 (CTRL/STATUS/zone_ready) | 1 |
| **7** | 组装 `top_wrapper`：接入 AXI 寄存器、`bram_bridge`、Bank0/1 寄存器阵列、`mat_mul_step1`、`mat_mul_step2`、`intr` 输出 | 2~6 |
| **8** | 单独仿真 `bram_bridge` + 寄存器阵列 | 3 |
| **9** | 单独仿真 `mat_mul_step1` (新接口) | 4 |
| **10** | 单独仿真 `mat_mul_step2` (新接口) | 5 |
| **11** | 创建 `tb_top_wrapper.sv` 全链路仿真 (含 AXI 控制 + BRAM + 中断) | 7 |
| **12** | Block Design 集成：`top_wrapper` + `shared_bram` + AXI BRAM Controller，`intr` 直连 IRQ_F2P | 6~11 |

---

*最后更新：2026-05-13*

## 16. **shared_bram IP**

module shared_bram(clka, rsta, ena, wea, addra, dina, douta, clkb, rstb, enb, 
  web, addrb, dinb, doutb)
  input clka;
  input rsta;
  input ena;
  input [3:0]wea;
  input [31:0]addra;
  input [31:0]dina;
  output [31:0]douta;
  input clkb;
  input rstb;
  input enb;
  input [3:0]web;
  input [31:0]addrb;
  input [31:0]dinb;
  output [31:0]doutb;
endmodule

注意：当前 STATUS 读的是 bridge_write_end 而非锁存的中断状态位。