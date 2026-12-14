# AXU15EG / PetaLinux 2020.1 分阶段手动检查

2026-10-27。本目录是待在 VM/板卡执行的脚本，不是已执行的 Linux 测试记录。
现有 CPU/FPGA 软件和 PetaLinux 用户文件不修改；所有阶段使用新日志/build/SDK 目录，失败返回非零。
先读日志再进入下一阶段，不要一次串行启动全部脚本。不需要 sudo 运行 VM 构建。

## 1. VM：保护与清点（现在先执行这一步）

```bash
cd /mnt/hgfs/ORB_SLAM3_detailed_comments
bash tools/ba_v2_linux/cross_compile/01_vm_inventory.sh
```

每次输出 `LOG_DIR=/home/zjf/ba_v2_cross_runs/日期_阶段_随机后缀`。
保存 ORB/PetaLinux status、staged/unstaged diff、未跟踪清单、关键源码/DT/config 快照和哈希。
PetaLinux 非 git 工程会明确标注并保留文件快照。未跟踪大数据集不复制或删除，只记录清单。
脚本检查 hgfs 实际挂载、源码 HEAD/哈希；请将 console.log、system.decoded.dts（如有）同步给 agent。
Windows 本轮源码状态在 E:/Xilinx_workspace/ba_step_vitis/reports/linux_orb_cross_20261027_001/。

## 2. AXU15EG：只读调查当前运行 Linux

单独把 `00_board_inventory.sh` 复制到板卡用户目录，在板卡 shell 运行：

```sh
sh 00_board_inventory.sh
```

保存终端打印的 `BOARD_SURVEY_LOG` 所在整个目录（默认 /tmp，重启会丢失）。
VM 的 uname/DT/ldconfig 不能代替板卡证据。不写寄存器、不加载模块、不改 SD/镜像/bitstream。
未启动最新 image/PL 时仍采集当前事实，标记与构建产物不一致，不自动部署。
最终还需在板卡对已编译 CPU ELF 执行 ldd；这一步没有被调查脚本假装完成。

## 3. SDK：优先复用已有且匹配当前 rootfs 的安装

已有可用 SDK 时，跳过 SDK 生成/安装，直接用实际路径执行：

```bash
bash tools/ba_v2_linux/cross_compile/03_sdk_smoke.sh /实际路径/environment-setup-aarch64-xilinx-linux
```

如果仅有本工程 `images/linux/sdk.sh`，先在当前终端 source PetaLinux **2020.1** 的 settings.sh，然后：

```bash
bash tools/ba_v2_linux/cross_compile/02_sdk_prepare.sh install
```

如果尚无 sdk.sh 且需要当前工程重新生成：

```bash
bash tools/ba_v2_linux/cross_compile/02_sdk_prepare.sh generate
```

generate 执行 `petalinux-build --sdk`，已有 sdk.sh 时拒绝覆盖；生成会更新正常构建缓存和日志。
install 执行 `petalinux-package --sysroot -s ... -d 新日志目录/sdk`，不覆盖已安装 SDK。
SDK 较大，先检查磁盘；不使用清理/force 参数。命令依据 [UG1144 2020.1](https://docs.amd.com/api/khub/documents/twVJ4HwNBZfpMpC342e6wQ/content)。
用 setup_paths.txt 的实际 AArch64 setup 路径再执行 03。每个阶段在独立 shell source SDK，不污染用户父 shell。
03 记录编译器/sysroot/ELF/NEEDED 和 SDK 内依赖路径；不运行 AArch64 ELF。

## 4. CPU-only ORB 交叉编译（清点/SDK smoke 通过后）

```bash
bash tools/ba_v2_linux/cross_compile/04_orb_cpu_cross.sh /实际路径/environment-setup-aarch64-xilinx-linux
```

默认使用 SDK 的 OEToolchainConfig.cmake；如位置不同，设置 BA_V2_TOOLCHAIN 为真实文件。
构建在 VM 本地新目录、单线程低内存，全部 FPGA 开关 OFF，DBoW2/g2o 从源码重编译。
由于 g2o CMake 会写源码内 config.h，脚本先按文件列表/哈希创建本地源码快照，避免污染共享仓库；不复制数据集、词典或旧二进制。发现源码 symlink 时停止等待检查。
先检查 target OpenCV >=3.2、Eigen、Pangolin、Boost serialization 并链接依赖 smoke，再构建 mono_tum。
严格限制依赖到 SDK target sysroot；缺失依赖会停止，不选择 host x86 库、不自动 apt/yum 或改 rootfs。
本阶段未实现 headless。若目标没有 Pangolin/OpenGL/X11，请返回日志，再确定目标依赖或 Viewer 禁用补丁。
不对 AArch64 ELF 运行宿主 ldd，使用 file/readelf 记录；不安装/部署产物到板卡。

## 5. 分离 BRAM/控制节点映射决策（待实物核对，暂不加载旧 driver 草案）

清单中的控制节点 compatible 是 `xlnx,ba-v2-axi-bram-mailbox-2.0`、时钟名 `s00_axi_aclk`，
BRAM 属于独立 `axi_bram_ctrl_0` 节点。上一轮 driver 草案要求同节点两个 named reg、
`ba,mailbox-v2` compatible 和 `s_axi_aclk`，**不能直接绑定当前 DT**。

建议保留现有两个节点：在 system-user.dtsi 给 BA 节点增加显式 `ba,mailbox = <&axi_bram_ctrl_0>` 关系；
未来自定义 driver 从自身控制 reg 和 phandle 指向的 BRAM reg 分别解析、request/map 两段资源，
检查 BRAM 没有被 UIO/其他驱动占用；时钟按现有 `s00_axi_aclk` 获取；
从 BA 节点 `platform_get_irq()` 获取 virq 并核对 level-high。DT `<0 89 4>` 不等于可硬编码 virq，不能填裸机 ID 121。
如 BRAM 已被驱动占用，要先确定唯一资源所有者及匹配的绑定方案，不能绕过资源申请直接 map。
此处只是方案，不生成/加载未经核对的 DT、不改自动生成 pl.dtsi。

下一步必须先得到板上运行 DT/kernel/UIO/driver 信息，再适配并用匹配内核树编译 driver。
随后才做 Linux fixture、IRQ/连续任务/超时取消恢复、真实 ORB off/shadow 对比。
原 16 组裸机回放不能作为 Linux 通过；数值门限仍未确定，commit 不能默认开启。

## 返回哪些日志

首轮请返回 01 的 console.log 和板上 00 的日志（若当前可启动 Linux）。
随后返回 03 的 console.log/ELF header/SDK dependency paths，最后是 04 的配置或编译失败上下文。
不要只贴最后一行 make Error：保留完整 LOG_DIR。每次脚本退出状态在 result.txt。
可用 BA_V2_PETA 指定不同 PetaLinux 根目录；默认路径是 /home/zjf/peta_prj/linuxPsBase/petalinux。
