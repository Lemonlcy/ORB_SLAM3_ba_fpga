# 纯视觉 Local BA 采集：Ubuntu 16 VM 操作

更新：2026-10-26。源码通过Windows共享目录修改；以下命令在Ubuntu VM终端执行。
本阶段只保存CPU的原始FP64系统和增量，不连接板卡、不调用旧Schur FPGA。

**最新选择：先跑freiburg1_xyz的单目RGB。请优先执行同目录BA_MONOCULAR_TUM_RUN.md。** 默认构建目标已改为mono_tum；下文RGB-D/双目命令保留为可选模式，需显式设置BA_CAPTURE_EXAMPLE。

用户已选择 `rgbd_dataset_freiburg1_xyz` 的RGB单目输入；按最新指令，采集允许纯视觉单目/双目/RGB-D。先前交接中“仅双目”的限制已更新；惯性和其他优化路径仍排除。

## 1. 本次改变

- 复用现有 `.input.baf64` / `.solution.baf64` v1 编码、环境变量和默认限额8。
- 只有 `LocalMapping::Run` 中 `!mbInertial` 且 `mSensor` 为 `System::MONOCULAR`、`System::STEREO` 或 `System::RGBD` 的调用，进入指定的视觉 `Optimizer::LocalBundleAdjustment`，再进入LM trial，才允许采集。惯性模式全部排除。
- 上下文由libg2o的一个out-of-line `thread_local` 实例管理；RAII在正常返回、提前返回和异常时恢复。Global BA、Tracking、惯性初始化路径不具有上述作用域。另一个Local BA重载未启用采集。
- LM `setLambda`之后建立trial上下文；在Schur改写前记录输入，CPU失败保存status=0/count=0，不读取_x；成功完成点回代后保存完整输出。非有限成功向量会作为无效CPU参考记录为status=0，不改变g2o返回结果。
- 每条输入附 `.meta.json`，包含scope、sensor、sequence、ba_call、keyframe_id、timestamp、iteration、trial、lambda、M/N/E及over_capacity；RGB-D scope为pure_visual_rgbd_local_ba，sensor为rgbd。iteration/trial从0计数；ba_call和文件sequence不同。
- 容量外记录仍保存完整FP64系统，绝不裁图。超过64/4096/32768只在sidecar标记。
- 采集默认关闭，MAX正整数限量，0不限；无效限额诊断后采用8。目录创建/写盘失败会提示；失败临时文件会清理。错误不接管CPU求解。
- 增加独立CPU参考CMake选项和脚本；新g2o、ORB、DBoW2库以及所选视觉示例输出在新build内，使用构建目标链接以避免加载源码目录旧libg2o。

## 2. 编译（先执行这一部分并回传日志）

在终端进入共享的仓库根，示例路径需换为你的VM挂载点：

```bash
cd /你的共享挂载点/ORB_SLAM3_detailed_comments
pwd
ls tools/build_ba_capture_cpu.sh
cmake --version
g++ --version

# 建议构建产物放VM本地磁盘，避免共享目录noexec/性能问题。
# 此目录必须为本次专用，不要指向旧build。
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
JOBS=4 bash tools/build_ba_capture_cpu.sh
```

脚本采用 `cmake <source>` 和 `make -j4`，不用新版 `cmake -S/-B/--parallel`；JOBS最多6，内存不足降为1或2。已有OpenCV、Eigen和Pangolin需可用；不会自动安装/替换依赖。Sophus作为本仓库头文件使用，不需要另跑原build.sh。

若本来依赖由自定义路径提供，把实际参数追加到脚本后：

```bash
JOBS=2 bash tools/build_ba_capture_cpu.sh -DOpenCV_DIR=/实际路径/OpenCVConfig所在目录 -DPangolin_DIR=/实际路径/PangolinConfig所在目录
```

不要照抄占位路径。Ubuntu16系统自带依赖版本未必满足仓库要求；配置失败请发第一处CMake错误和版本输出，不改算法绕过。

成功输出：`CPU capture build complete`。日志位于 `$BA_CAPTURE_BUILD_DIR/build_*.log`，另有compile_commands.json、source_tracked.patch、runtime_libraries.txt和artifact_hashes.txt。脚本明确关闭 `ORB_SLAM3_SCHUR_FPGA`，并拒绝含旧宏的编译命令。

本轮请只运行 `$BA_CAPTURE_BUILD_DIR/bin/rgbd_tum`，不要运行源码 `Examples/RGB-D/` 中旧二进制。原build、原lib和已存在示例产物不由本脚本重编译覆盖。若以后要跑双目，配置 `BA_CAPTURE_EXAMPLE=stereo_euroc`（或stereo_kitti/stereo_tum_vi）重新执行构建脚本。

## 3. 先CPU基线，再录制

当前选定序列为RGB-D，使用rgbd_tum、TUM1.yaml和现有associations_rgbd.txt。保持正常图形显示可用（示例默认打开viewer）。下面也保留双目示例供以后使用，不能用双目命令加载RGB-D序列。

每次执行run脚本都创建全新 `Data/BA_baseline_*` 或 `Data/BA_capture_*`；轨迹和用户已有统计文件保存在该运行目录，原记录不会被覆盖。

### 本次：TUM RGB-D freiburg1_xyz

在VM终端共享仓库根目录执行：

```bash
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
BA_CAPTURE_EXAMPLE=rgbd_tum JOBS=4 bash tools/build_ba_capture_cpu.sh

SEQ="$PWD/Datasets/rgbd_dataset_freiburg1_xyz"
SETTINGS="$PWD/Examples/RGB-D/TUM1.yaml"
ASSOC="$SEQ/associations_rgbd.txt"

bash tools/run_ba_capture.sh baseline tum_rgbd "$SETTINGS" "$SEQ" "$ASSOC"
# 确认CPU基线正常后：
BA_CAPTURE_MAX=16 bash tools/run_ba_capture.sh capture tum_rgbd "$SETTINGS" "$SEQ" "$ASSOC"
```

2026-10-26在Windows共享源码中检查：现有关联文件有792对记录，所有引用图像存在，RGB时间戳严格递增，最大RGB/深度时间差约17.23ms。配置沿用仓库TUM1.yaml，DepthMapFactor=5000；未改动数据或标定。

RGB-D日志标记应为 `input scope=rgbd_local_ba`；同样只采集Local BA，不采Tracking Pose-only、Global BA、初始化和惯性路径。实际VM跟踪/Local BA及数值残差尚待运行验证。

### EuRoC（序列根目录含mav0，非本次数据集）

在同一个终端、仓库根执行，把SEQ和TIMES设置为实际文件：

```bash
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
SEQ=/你的EuRoC序列根目录
TIMES="$PWD/Examples/Stereo/EuRoC_TimeStamps/MH01.txt"
SETTINGS="$PWD/Examples/Stereo/EuRoC.yaml"

bash tools/run_ba_capture.sh baseline euroc "$SETTINGS" "$SEQ" "$TIMES"
# 确认基线正常跟踪和运行后，再执行：
BA_CAPTURE_MAX=16 bash tools/run_ba_capture.sh capture euroc "$SETTINGS" "$SEQ" "$TIMES"
```

MH01.txt仅用于对应序列；其他序列需改成对应时间戳，不能混用。

### KITTI（序列目录含image_0、image_1、times.txt）

```bash
SEQ=/你的KITTI/sequences/00
SETTINGS="$PWD/Examples/Stereo/KITTI00-02.yaml"
bash tools/run_ba_capture.sh baseline kitti "$SETTINGS" "$SEQ"
BA_CAPTURE_MAX=16 bash tools/run_ba_capture.sh capture kitti "$SETTINGS" "$SEQ"
```

标定yaml按实际序列选择。TUM-VI可用 `baseline|capture tum_vi SETTINGS SEQUENCE TIMESTAMPS`，同样调用纯视觉 `stereo_tum_vi`，不调用惯性示例。

默认捕获16个符合条件的LM solve attempts，不是16帧图像；可能来自同一次BA的多个iteration/trial。限额到达后ORB继续正常运行；录制开销不用于性能评估。

成功采集应看到：

```text
[ba-fpga-capture] input scope=stereo_local_ba seq=... ba=... kf=... iteration=... trial=... M=... N=... E=...
[ba-fpga-capture] solution seq=... cpu_ok=1 count=...
```

每个sequence应有input/solution成对文件和meta.json。CPU求解失败则cpu_ok=0/count=0，保留记录。
若Captured input records为0，不视为成功：先检查是否实际双目、是否LocalMapping进入BA、是否正常跟踪、是否加载本次新库。

手工启动也仍支持：

```bash
export ORB_BA_FPGA_CAPTURE_DIR=/全新的已创建目录
export ORB_BA_FPGA_CAPTURE_MAX=16
```

但run脚本会自己设置这两个变量，限额请通过 `BA_CAPTURE_MAX` 给脚本；baseline模式明确unset以关闭采集。

## 4. 检查与回传

先回传构建日志末尾和CPU基线run.log，再提供采集run.log末尾、records目录文件列表、run_info.txt。记录路径均在脚本打印的Run directory内。

已有FPGA仓库验证脚本使用现代Python语法，不能直接假设Ubuntu16自带Python3.5可运行。首轮建议在Windows开发机检查共享目录原始记录，使用支持这些脚本的Python（至少3.7；建议现有3.9+环境），无需升级VM系统Python：

```powershell
python E:/Xilinx_workspace/ba_step_ip_dev/scripts/validate_ba_fpga_capture.py D:/Git/ORB_SLAM3_detailed_comments/Data/BA_capture_实际运行目录/records --require-solution --output D:/Git/ORB_SLAM3_detailed_comments/Data/BA_capture_实际运行目录/capture_report.json

python E:/Xilinx_workspace/ba_step_ip_dev/scripts/prepare_ba_v2_capture.py D:/Git/ORB_SLAM3_detailed_comments/Data/BA_capture_实际运行目录/records E:/Xilinx_workspace/ba_step_ip_dev/reports/ba_v2_capture_全新输出目录
```

后续可根据你同步的实际目录由当前agent执行这两步。转换目录必须不存在。超容量、数值转换拒收和CPU失败样本保留原始FP64文件，不删记录、不放宽阈值。检查/打包成功不等于PL已通过真实ORB数值验收。

## 5. 本机已执行的验证及限制

- C++11作用域测试：默认关闭、非双目、无LocalBA的通用LM、多线程隔离、嵌套异常恢复、LM重试元数据、原子序号，通过；另外以独立DLL测试共享上下文存储，通过。
- 用实际Eigen/g2o头文件对记录器固定6×6/3×3/6×3模板实例化做编译语法检查，通过。
- 合成solution写盘：成功/CPU失败/NaN/目录错误检查通过；原validate脚本能解析，独立Python编码校验v1字节和CRC通过。合成文件不计作真实ORB样本。
- Bash脚本语法和增量diff空白检查通过。
- Windows检查环境为MinGW GCC8.1；尚未在Ubuntu16完整编译ORB，也没有运行数据集。实际调用过滤还需VM运行日志和meta.json验证。不能把以上测试写成CPU视觉运行/采集/板测通过。

本次修改前状态、既有用户diff、原文件备份及增量补丁保存在：
E:/Xilinx_workspace/ba_step_ip_dev/reports/orb_capture_patch_20261026/。
未reset/checkout/clean/stash用户仓库；旧Schur统计、已修改Optimizer内容、旧FPGA路径和数据集保留。
