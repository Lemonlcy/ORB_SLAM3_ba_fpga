# 本次运行：freiburg1_xyz 单目 RGB

2026-10-26：按用户最新指令，使用纯视觉MONOCULAR模式，只读取RGB图像。
采集范围已从最早的双目限定扩展到纯视觉单目/双目/RGB-D Local BA；惯性模式、Tracking Pose-only、Global BA及初始化仍不采集。

在Ubuntu16虚拟机终端进入共享的仓库根目录，再执行：

```bash
cd /你的共享挂载路径/ORB_SLAM3_detailed_comments
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
BA_CAPTURE_EXAMPLE=mono_tum JOBS=1 bash tools/build_ba_capture_cpu.sh
```

此命令重新配置本次独立build并构建mono_tum、ORB和g2o，保留旧build产物。脚本现在默认单线程和低内存模式：普通编译单元使用-Os -g0，Optimizer.cc单独使用-O0 -g0 -fno-inline；g2o/DBoW2不再覆盖回-O3。必须看到 `CPU capture build complete` 才继续。不要运行原build.sh或源码Examples目录中的旧二进制。

若旧的make仍在并行编译，先在旧终端Ctrl+C等它退出，再执行上述命令。无需删除build或make clean；CMake会重配并按新flags自动重编译。如果单线程仍出现virtual memory exhausted，请回传 `free -h`、`swapon --show`、`ulimit -v` 和首个错误；VM内存或swap不足仍需要在VM侧处理。本次改变的是构建资源消耗，不能据此宣称运行速度优化；-O0构建的耗时不作为最终性能基线。

构建成功后，在同一个终端、仓库根目录运行CPU基线：

```bash
SEQ="$PWD/Datasets/rgbd_dataset_freiburg1_xyz"
SETTINGS="$PWD/Examples/Monocular/TUM1.yaml"
bash tools/run_ba_capture.sh baseline tum_mono "$SETTINGS" "$SEQ"
```

mono_tum自己读取序列根目录的rgb.txt；不传associations_rgbd.txt，不读取depth目录。数据集名称虽含rgbd，但本次只用其RGB相机。标定使用Monocular/TUM1.yaml。

先确认正常初始化、跟踪和Local BA，再限量采集：

```bash
BA_CAPTURE_MAX=16 bash tools/run_ba_capture.sh capture tum_mono "$SETTINGS" "$SEQ"
```

每次运行创建新的Data/BA_baseline_*或Data/BA_capture_*目录，终端会打印Run directory。基线关闭采集；capture默认最多16次符合条件的LM trial。应看到：

```text
[ba-fpga-capture] input scope=monocular_local_ba seq=... ba=... kf=... iteration=... trial=... M=... N=... E=...
[ba-fpga-capture] solution seq=... cpu_ok=1 count=...
```

原始FP64输入/CPU输出保存于records，仍是兼容的baf64 v1；meta.json标记sensor=monocular和scope=pure_visual_monocular_local_ba。CPU失败和容量外样本照常保留，不改图或增加人为约束来塞入PL。

首次请回传构建日志或首个报错。基线结束后回传Run directory及run.log末尾；采集后再回传记录数量和相关日志。单目初始化/尺度和病态性由原算法处理，本次不修改其求解结果。

本机完成作用域单元测试、采集模板语法和Shell语法检查；完整Ubuntu16构建、真实轨迹和单目数据采集尚待用户VM执行。记录检查与v2转换仍按BA_FPGA_CAPTURE_RUN.md第4节在支持现代Python的开发机进行。

## 保存轨迹后退出崩溃：先抓调用栈

2026-10-26首次baseline处理到798张图像结束并生成关键帧轨迹，但退出时SIGSEGV，不能记作基线通过。最后的g2o统计行不能证明统计析构器就是根因；该次未启用采集。

GDB 上次在退出阶段没有生成 `exit_status.txt`，日志也没有调用栈。为避免 `thread apply all bt 40` 在坏栈上耗时过久，诊断脚本现在将主线程限制为20帧、所有线程限制为10帧，并将GDB输出另存为运行目录内的 `gdb_backtrace.log`。本次源码还增加了可选的低级调试符号（`-g1`），保持低内存编译和单线程；生成符号可能稍增编译耗时。

在Ubuntu16的共享源码目录中重新增量构建一次：

```bash
cd /mnt/hgfs/ORB_SLAM3_detailed_comments
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
BA_CAPTURE_DEBUG_SYMBOLS=ON JOBS=1 bash tools/build_ba_capture_cpu.sh
```

确认看到 `CPU capture build complete` 后，使用同一CPU基线命令重新运行GDB诊断：

```bash
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
SEQ="$PWD/Datasets/rgbd_dataset_freiburg1_xyz"
SETTINGS="$PWD/Examples/Monocular/TUM1.yaml"
BA_CAPTURE_GDB=1 bash tools/run_ba_capture.sh baseline tum_mono "$SETTINGS" "$SEQ"
```

若VM没有GDB，先在VM安装gdb。脚本在GDB下运行并输出主线程及所有线程的有限长度调用栈、寄存器和共享库信息，仍将失败状态传出，不掩盖退出崩溃。新的Run directory下有run.log、gdb_backtrace.log、run_info.txt和exit_status.txt。回传 `Program received signal`（或Thread received signal）附近的调用栈，或提供运行目录供读取日志。基线退出问题解决前不进入正式采集验收。

### 本次GDB自身卡住时

用户进程快照只剩GDB（PID3435、R状态持续高CPU），已无mono_tum；SIGINT未产生栈。这时停止该GDB进程，再用glibc的catchsegv直接诊断，不必重新编译：

```bash
# 仅适用于本次已核实的GDB PID；若进程已退出不再执行此行。
kill -TERM 3435
cd /mnt/hgfs/ORB_SLAM3_detailed_comments
export BA_CAPTURE_BUILD_DIR="$HOME/orb_ba_capture_cpu_build"
SEQ="$PWD/Datasets/rgbd_dataset_freiburg1_xyz"
SETTINGS="$PWD/Examples/Monocular/TUM1.yaml"
BA_CAPTURE_GDB=0 BA_CAPTURE_SEGFAULT_TRACE=1 \
bash tools/run_ba_capture.sh baseline tum_mono "$SETTINGS" "$SEQ"
```

若VM没有catchsegv，脚本会在运行前明确退出。此时回传 `command -v catchsegv`、`cat /proc/sys/kernel/core_pattern` 和 `ls -lh /var/crash`，再决定core分析方式。尚未定位应用崩溃原因；不要把调试器卡死与应用段错误合并成同一个已确认根因。
