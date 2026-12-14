# AXU15EG 离线工作区

本目录准备于2026-10-27。启动后工作区位于 `/ba_workspace/ba_cpu_stage_20261027_001`。
当前二进制是 CPU-only，v2/旧FPGA编译开关均OFF；无板上运行/数值验收通过的预设结论。

## 已准备

- `bin/mono_tum`：AArch64单目入口，支持 `ORB_SLAM3_HEADLESS=1` 关闭Viewer。
- `lib/`：已成功交叉编译的ORB/g2o/DBoW2及SDK中的Pangolin、Boost serialization、GLEW；没有替换系统libc。
- `vocabulary/ORBvoc.txt`、`configs/TUM1.yaml`、`datasets/rgbd_dataset_freiburg1_xyz/`：本次真实单目RGB数据。
- `data/tum_mono_smoke_120/`：同一序列前120帧RGB索引，RGB链接到完整数据集。
- `src/`：与CPU库对应的构建源码快照，单目入口增加headless选项；当前transport源码另存为`ba_v2_current_transport`以供对照。
- `bin/ba_v2_fixture`、`fixtures/`：16组真实FP64输入/CPU参考输出及已转换v2记录/manifest，供后续Linux回放。
- `tools/ba_v2_linux/`、`docs/`：调查、运行脚本、驱动草案、协议/交接文档。
- `manifests/`、`logs/`：文件哈希、构建来源/依赖清点和每次运行日志。

## 上板执行顺序

```bash
cd /ba_workspace/ba_cpu_stage_20261027_001
bash tools/ba_v2_linux/board/verify_stage_files.sh
bash tools/ba_v2_linux/board/check_cpu_runtime.sh
bash tools/ba_v2_linux/board/run_cpu_baseline.sh smoke
```

先保存并检查上述日志。120帧CPU运行确认正常后才运行完整序列：

```bash
bash tools/ba_v2_linux/board/run_cpu_baseline.sh full
```

运行脚本强制CPU、关闭capture、关闭Viewer，在独立logs子目录保存轨迹和退出状态。
原有退出139尚未证明修复；即使已保存轨迹，非零退出仍判失败，保留日志/core，不吞掉信号。
关闭Viewer只避免图形窗口，不会移除Pangolin链接依赖。无显示窗口的真实运行仍须本次上板验证。

可选的软件协议模型测试（明确不访问PL）：

```bash
bash tools/ba_v2_linux/board/run_fixture_model.sh
```

这不是16组Linux FPGA回放，不得作为IRQ/硬件求解/数值验收证据。

## Linux FPGA阶段仍待完成

运行内核/DT已调查，但当前驱动草案不能直接绑定现有分离BRAM/control节点。
本包没有可加载内核模块，也不自动修改DT/启动文件或打开/dev/mem。不要直接加载driver草案。
需按实际内核5.4和当前DT映射关系适配、编译、验证驱动后，才使用fixture的device子命令。
数值门限未批准；v2 feature/shadow/commit的后续构建需独立进行，不能把CPU版当成已接入FPGA。

离线文件哈希/ELF检查和SDK编译成功不等于板上运行通过。工作区复制不会修改FAT启动文件或PL基线。
