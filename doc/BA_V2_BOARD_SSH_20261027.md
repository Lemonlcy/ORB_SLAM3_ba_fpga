# AXU15EG 直连 SSH（2026-10-27）

已从 Windows 通过密码实际登录，返回 `uid=0(root)`、`5.4.0-xilinx-v2020.1`、`aarch64`，并确认 `/dev/ba_v2` 存在。主机密钥已与 COM11 上读取的公钥核对。

连接方式：板卡 PS RJ45 与电脑 Realtek USB 千兆网卡直连；两端已协商到 1 Gbps。Windows 原有地址 `110.65.45.15/24` 保留，未修改电脑网络配置。

```powershell
ssh -o HostKeyAlgorithms=+ssh-rsa root@110.65.45.16
```

账号 `root`，密码为用户提供的现有 root 密码。旧版 Dropbear 仅提供 `ssh-rsa` 主机密钥，因此 Windows OpenSSH 9.4 需要上述单次连接选项；未修改全局 SSH 配置。

本次通过 COM11 临时执行：

```sh
ip link set eth0 up
ip addr add 110.65.45.16/24 dev eth0
```

板卡地址仅在运行中生效，重启后需要重新配置。复用前先运行 `ip -br addr` 检查已有地址，避免重复添加；未写入 `/etc/network/interfaces`，未添加默认网关，也未修改 SD 启动文件。

主机 RSA 密钥 SHA-256：

```text
SHA256:GYBvJU3psg5VtoO00TLQ0ru5Efv/gdNt3CryqEtDVG0
```

非交互 SSH 的 PATH 可能不含 `/sbin`，执行网络命令可用 `/sbin/ip`，或在该次命令中设置 `PATH=/usr/sbin:/usr/bin:/sbin:/bin`。

连接前曾观察到两端无载波；重新启用网口和检查连接后链路恢复。如果两端灯不亮、Windows 显示“未连接”、板卡 `carrier=0`，先处理物理链路。

证据：`E:/Xilinx_workspace/ba_step_vitis/reports/linux_fpga_bringup_20261027_001/ssh_login_result.json`、`ssh_connect_prep.txt` 和 `network_survey.txt`。
