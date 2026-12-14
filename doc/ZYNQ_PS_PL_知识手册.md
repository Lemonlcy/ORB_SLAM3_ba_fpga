# ZYNQ ORB-SLAM3 前端加速 — PS/PL 互联知识手册

> **来源工程**：`ORB_SLAM3_COPY`（基于 [ORB-SLAM3](https://github.com/UZ-SLAMLab/ORB_SLAM3) 的 Zynq FPGA 加速 fork）  
> **用途**：可独立复制到其他工作区，作为 PS/PL 对接、驱动开发、SLAM 集成的参考文档。  
> **局限**：本手册内容从 **PS 端用户态代码** 逆向归纳；仓库内 **不含** Vivado 工程、bitstream、内核驱动源码。

---

## 一、30 秒速览

| 项目 | 内容 |
|------|------|
| 平台 | Xilinx Zynq（PS = ARM Linux，PL = FPGA） |
| PL 做什么 | OV5640 采集 → AXI VDMA → 8 层金字塔 ORB 特征提取 |
| PS 做什么 | 字符设备握手 → 解析 `fpga_data` → ORB-SLAM3 跟踪/建图/回环 |
| 主程序 | `Examples/Stereo/stereo_euroc.cc`（CMake 唯一启用的可执行目标） |
| 通信方式 | `/dev/*` 字符设备：`poll` + `write` 触发 + `read` 取数 |
| 加速边界 | PL：金字塔 + FAST + 描述子；PS：匹配 + BA + 回环 |

---

## 二、系统架构

```mermaid
flowchart LR
    subgraph PL [PL]
        CAM[OV5640]
        VDMA[AXI_VDMA]
        ORB[ORB_IP]
        DDR[(DDR)]
        CAM --> VDMA --> DDR
        DDR --> ORB --> DDR
    end
    subgraph PS [PS]
        DRV[Char_Driver]
        APP[stereo_euroc]
        FD[fpga_data]
        SLAM[ORB-SLAM3]
        APP --> DRV --> FD --> SLAM
    end
    DDR <--> DRV
```

**数据流（每帧）**：

1. PL 采集双目灰度图写入 DDR，ORB IP 逐层输出特征到 DDR  
2. PS `poll` 等待 VDMA 帧就绪，经 AXI DMA 设备读特征 + 图像  
3. PS 解析为 `fpga_data`，调用 `TrackStereo`  
4. ORBextractor 跳过 CPU 特征提取，直接组装 KeyPoint + 描述子  
5. SLAM 后端（Tracking / LocalMapping / LoopClosing）在 ARM 上运行  

---

## 三、设备节点与物理地址

### 3.1 字符设备（运行时必须存在）

| 设备节点 | 用途 |
|----------|------|
| `/dev/vdma1` | 左目/主通道 VDMA 帧同步 |
| `/dev/vdma2` | 右目 VDMA 帧同步 |
| `/dev/AxiDmaCFG` | ORB 加速器配置、通道选择 |
| `/dev/AxiDmaImage1` | 左目图像 DMA |
| `/dev/AxiDmaImage2` | 右目图像 DMA |
| `/dev/AxiDmaData` | ORB 特征结果 DMA |
| `/dev/OV5640-r` | 相机 pipeline 释放 / 下一帧触发 |
| `/dev/OV5640` | IMU 就绪触发（命名历史遗留） |
| `/dev/mem` | 物理 DDR mmap（IMU 等） |

### 3.2 DDR / 寄存器基址（用户态常量）

| 宏名 | 地址 | 说明 |
|------|------|------|
| `VDMA1_DDR` | `0x300F0000` | VDMA 通道 1 缓冲 |
| `VDMA2_DDR` | `0x500F0000` | VDMA 通道 2 缓冲 |
| `DATA_DDR` | `0x41000000` | 特征数据缓冲 |
| `XPAR_AXIDMA_0_REG` | `0x80020000` | AXI DMA 控制寄存器 |
| `CFG_LITE_BASEADDR` | `0x80080000` | 配置区（主程序未用） |
| `ICM20602_BASE_ADDR` | `0x40000000` | IMU 共享内存 |

> `XPAR_*` 命名来自 Vivado 导出；位域定义需查外部 Vivado 工程或驱动头文件。

### 3.3 VDMA IOCTL

```c
#define VDMA_IOCTL_MAGIC 'M'
#define CMD_GETWIN    _IO(VDMA_IOCTL_MAGIC, 0)
#define CMD_READ_DMA0 _IO(VDMA_IOCTL_MAGIC, 1)
#define CMD_READ_DMA1 _IO(VDMA_IOCTL_MAGIC, 2)
```

- **主路径**（`stereo_euroc.cc`）：VDMA 用 `poll`+`write`，图像/特征用 `AxiDma*` 的 `read`  
- **备用路径**（`camera.cpp`）：`ioctl(fd, CMD_READ_DMA0, buf)` 直接读 VDMA 缓冲  

---

## 四、单帧 PS/PL 握手时序

```mermaid
sequenceDiagram
    participant PS as stereo_euroc
    participant VDMA as vdma1_vdma2
    participant CFG as AxiDmaCFG
    participant IMG as AxiDmaImage
    participant DATA as AxiDmaData
    participant CAM as OV5640_r

    PS->>VDMA: poll 等帧就绪
    PS->>VDMA: write 启动双通道
    loop level 0..7
        PS->>CFG: write+poll
        PS->>IMG: write image2+poll
        PS->>DATA: write+poll
        PS->>CFG: write+poll
        PS->>IMG: write image1+poll
        PS->>DATA: write+poll
        PS->>DATA: read 左目特征
        PS->>CFG: write+poll
        PS->>IMG: write image2+poll
        PS->>DATA: write+poll
        PS->>DATA: read 右目特征
    end
    PS->>IMG: read 640x401 图像
    PS->>PS: TrackStereo
    PS->>VDMA: write 1 释放
    PS->>CAM: write 1 下一帧
```

### 逐步说明

1. **`poll(vdma1)`** 阻塞等帧；`usleep(5000)` 后向 vdma1/vdma2 各 `write` 1 字节启动传输  
2. **8 层金字塔循环**（`p = 0..7`）：  
   - 左目：CFG → Image2 → Data（write+poll）→ CFG → Image1 → Data → **read 左特征**  
   - 右目：CFG → Image2 → Data → **read 右特征**  
3. **读图像**：`read(AxiDmaImage1, Lbuf, 256640)`，`read(AxiDmaImage2, Rbuf, 256640)`  
4. **SLAM**：解析时间戳，构建 `cv::Mat`，`TrackStereo(...)`  
5. **释放**：`write(vdma1, 1)` + `write(OV5640-r, 1)`  

`write` 参数为单字节 `0/1`，语义由内核驱动定义。

---

## 五、数据格式

### 5.1 图像

| 项 | 值 |
|----|-----|
| 分辨率 | 640 × 400，灰度 `CV_8UC1` |
| 传输大小 | 640 × 401 = **256640 字节** |
| 时间戳 | 第 401 行偏移 `640*400` 处 6 字节 |

```cpp
for (int i = 0; i < 6; i++)
    Ltimestamp[i] = *(Lbuf + 640 * 400 + 5 - i);
Ltime1 = (Ltimestamp[2]<<24)|(Ltimestamp[3]<<16)|(Ltimestamp[4]<<8)|Ltimestamp[5];
Ltime2 = (Ltimestamp[0]<<8)|Ltimestamp[1];
Ltime = 28.0 * Ltime2 + Ltime1 / 150000000.0;  // 秒
```

### 5.2 特征点 DMA 记录（64 字节/点）

```
featurePointsNum = bytes_read / 64 - 1   // 循环从 i=1 开始
```

**Word0**（`dst_buf + 16*4*i`）：

```
[31:25] col_low  | [24:16] row | [15:7] angle | [6:0] score
```

**Word1**（`dst_buf + 4 + 16*4*i`）：

```
col = col_low + ((word1 & 0x7) << 7)
```

**描述子**（8 × uint32，Words 2–15）：

```cpp
descriptor_temp = ((*dst_buf3 >> 3) & 0x1FFFFFFF) + ((*dst_buf4 & 0x7) << 29);
// 存入 fpga_data.descriptor0..7[i][j], j=0..7
```

**结束标志**：`col==1023`（左目）或 `col==1023 || row==1023`（右目）

### 5.3 `fpga_data` 结构（`include/Fpga.h`）

```cpp
struct fpga_data {
    int featurePointsNum[8];
    int row_data[8][600], col_data[8][600];
    uint8_t angle_data[8][600], score_data[8][600];
    uint32_t descriptor0[600][8];  // 每层 descriptor1..7 同理
};
```

**金字塔尺寸**（`ORBextractor.cc` 硬编码）：

| L | 宽 | 高 |
|---|-----|-----|
| 0 | 640 | 400 |
| 1 | 533 | 333 |
| 2 | 444 | 278 |
| 3 | 370 | 231 |
| 4 | 309 | 193 |
| 5 | 257 | 161 |
| 6 | 214 | 134 |
| 7 | 179 | 112 |

### 5.4 IMU 共享内存（`imu.cpp`，可选路径）

mmap `@ 0x40000000`：`+8..+28` 为 acc/gyr，`+32/+36` 为时间戳；转换系数 `ICM_GYR_FCT=500/65536`，`ICM_ACC_FCT=2/65536`。

---

## 六、SLAM 软件集成链

```
stereo_euroc.cc
  → System::TrackStereo(fpga_data, fpga_data, imL, imR, ...)
  → Tracking::GrabImageStereo(...)
  → Frame(fpga_data 版构造函数)
  → Frame::ExtractORB(...) [左右各一线程]
  → ORBextractor::operator()(fpga_data, ...)
       · 注释掉 ComputePyramid / FAST / computeDescriptors
       · ComputeKeyPointsOctTree(fpga_data) → cv::KeyPoint
       · descriptor0..7 解包 → 32 字节 Mat
  → ORBmatcher / Tracking / LocalMapping / LoopClosing
```

**API 签名**（所有 Track 入口均需 `fpga_data`）：

```cpp
Sophus::SE3f TrackStereo(fpga_data left, fpga_data right,
                         const cv::Mat &imLeft, const cv::Mat &imRight,
                         double timestamp, vector<IMU::Point> vImu, string filename);
```

---

## 七、源工程关键文件索引

| 文件 | 作用 |
|------|------|
| `Examples/Stereo/stereo_euroc.cc` | PS/PL 主循环、设备 init、特征解析 |
| `include/Fpga.h` | `fpga_data` 定义 |
| `include/System.h` | Track API |
| `src/System.cc` | L244 TrackStereo |
| `src/Tracking.cc` | L1454 GrabImageStereo |
| `src/Frame.cc` | FPGA Frame 构造、ExtractORB |
| `src/ORBextractor.cc` | L780 ComputeKeyPointsOctTree(fpga)；L1043 operator()(fpga) |
| `src/sensor/camera.cpp` | VDMA ioctl 取图 |
| `src/sensor/imu.cpp` | IMU mmap + poll |
| `CMakeLists.txt` | L175 仅 `stereo_euroc` 启用 |
| `Examples/Stereo/EuRoC_AR0144.yaml` | 640×400 KannalaBrandt8 标定 |

**实验副本**（非生产路径）：`Examples/Stereo/stereo_euroc copy*.cc`

---

## 八、构建与运行（源工程）

```bash
mkdir -p build && cd build && cmake .. && make -j
# 产物：build/stereo_euroc, lib/libORB_SLAM3.so
```

```bash
./stereo_euroc Vocabulary/ORBvoc.txt Examples/Stereo/EuRoC_AR0144.yaml
```

前提：bitstream 已加载；上述 `/dev/*` 节点存在；通常需 root 或 udev 规则。

---

## 九、已知陷阱

1. **左右目交换**：主程序调用  
   `TrackStereo(right_fpgadata, left_fpgadata, imRight, imLeft, ...)`  
   硬件 Image1/Image2 与 SLAM Camera1/Camera2 映射可能不一致，改代码时需同步验证接线与 yaml。

2. **预热**：`test >= 30` 才进 SLAM，前 30 帧仅跑 PS/PL 握手。

3. **API 断裂**：多数原版 Example（kitti、tum_vi、realsense 等）无 `fpga_data`，与当前 `System.h` 不兼容。

4. **传感器路径未启用**：`stereo_inertial_15eg.cc` + `src/sensor/` 在 CMake 中注释，且 API 不匹配。

5. **mmap vs read**：生产用 `malloc`+驱动 `read`；实验副本用 `/dev/mem` mmap `@ DATA_DDR`。

---

## 十、仓库外依赖（新工作区常见任务）

在新工作区若需补全 PS/PL 全链路，通常要对接或开发：

| 缺失项 | 说明 |
|--------|------|
| Vivado Block Design | IP 互联、AXI 地址分配 |
| Bitstream / XSA | 与驱动版本匹配 |
| 内核 char driver | 实现 `/dev/vdma*`、`/dev/AxiDma*` |
| ORB IP 文档 | HLS/RTL 参数、层数、特征上限 600 |
| 设备树 | PL 外设地址、中断号 |
| Petalinux 集成 | 驱动编译、开机加载 bitstream |

**PS 端软件契约**（给 PL/驱动同事）：第三节设备节点 + 第四节时序 + 第五节数据格式。

---

## 十一、PS/PL 交互速查（可复制）

```
[每帧]
  poll(/dev/vdma1)
  write(/dev/vdma1,1); write(/dev/vdma2,1)

  for p in 0..7:
    # 左目特征
    write+poll(/dev/AxiDmaCFG)
    write+poll(/dev/AxiDmaImage2)
    write+poll(/dev/AxiDmaData)
    write+poll(/dev/AxiDmaCFG)
    write+poll(/dev/AxiDmaImage1)
    write+poll(/dev/AxiDmaData)
    read(/dev/AxiDmaData) → left_fpgadata[p]

    # 右目特征
    write+poll(/dev/AxiDmaCFG)
    write+poll(/dev/AxiDmaImage2)
    write+poll(/dev/AxiDmaData)
    read(/dev/AxiDmaData) → right_fpgadata[p]

  read(/dev/AxiDmaImage1) → Lbuf[256640]
  read(/dev/AxiDmaImage2) → Rbuf[256640]
  TrackStereo(fpga_data, fpga_data, imR, imL, t, ...)

  write(/dev/vdma1,1); write(/dev/OV5640-r,1)
```

---

## 十二、在新工作区如何使用本手册

1. **复制本文件**到新工作区根目录或 `docs/`  
2. **对照任务类型**：  
   - 写/改驱动 → 第三、四、五节 + 第十一节速查  
   - 改 SLAM 集成 → 第六、七节  
   - Vivado/PL 开发 → 第五节点格式 + 第十节缺失项  
3. **搜索关键字**：`AxiDma`、`fpga_data`、`vdma`、`640*401`、`1023`  
4. **源工程路径**：若需对照源码，克隆或引用 `ORB_SLAM3_COPY` 中第七节所列文件  

---

*文档版本：2026-05-26 | 归纳自 ORB_SLAM3_COPY 用户态代码*
