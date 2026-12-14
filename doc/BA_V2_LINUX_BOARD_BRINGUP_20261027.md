# AXU15EG Linux v2 BA bring-up (2026-10-27)

This records Linux tests, separately from earlier standalone tests. Numerical acceptance and a speedup claim are still pending.

## Runtime and mapping

The surveyed target runs `5.4.0-xilinx-v2020.1`, AArch64, from SD ext4 `/dev/mmcblk1p2`. Its existing DT has two separate resources:

* `/amba_pl@0/ba_v2_axi_bram_mailbox@80010000`: control, `0x80010000/0x10000`, compatible `xlnx,ba-v2-axi-bram-mailbox-2.0`, clock `s00_axi_aclk`, GIC cells `<0 89 4>`.
* `/amba_pl@0/axi_bram_ctrl@80000000`: mailbox, `0x80000000/0x1000`, compatible `xlnx,axi-bram-ctrl-4.1`, clock `s_axi_aclk`.

The custom platform driver reserves/maps both resources using kernel APIs. The peer must be unbound. Without a `ba,mailbox` phandle, the module requires the explicit surveyed peer path:

```sh
insmod ba_v2_platform.ko mailbox_node=/amba_pl@0/axi_bram_ctrl@80000000
```

The driver obtains the IRQ using `platform_get_irq()`, requires level high, and exposes exclusive `/dev/ba_v2` (0600). Actual Linux virq was **54**; `/proc/interrupts` displays GIC hwirq 121. The driver does not hardcode either number. The ISR masks the source; userspace drains/ACKs pending sources and rearms only after the IRQ level clears. Both clocks use balanced kernel clock APIs.

No DTS, boot image, FPGA bitstream or hardware project was changed. This module is loaded for the running session only; no automatic module installation was performed.

## Actual Linux tests completed

* ID `0x3241424d`, ABI `0x00020001`, capacities `736/240`, BRAM latency 1 verified.
* Idle BRAM scratch/readback/restore, exclusive-open rejection and ioctl bounds checks passed.
* Four malformed-header response IRQ/ACK/rearm cycles passed, with stable IRQ count when idle.
* All 16 captured ORB systems replayed twice on Linux: **32 complete hardware jobs**. Every output block, tag, sequence, checksum, finite value, count and successful terminal was checked. Results were metrics-only.
* Input chunk sizes 127 and 13, continuous jobs, explicit cancellation and subsequent normal execution passed.
* A 1 ms software deadline failed with `mailbox timeout`, without creating a candidate output; a subsequent normal job passed.
* A process holding `/dev/ba_v2` was killed with SIGKILL during an active job. The kernel logged `owner close cleanup initial_status=00000001 recovered=1`; a subsequent job passed. IRQ count was stable afterward.

## Build and ORB execution

An isolated AArch64 build with `ORB_SLAM3_BA_V2_FPGA=ON`, legacy backend OFF and `Optimizer.cc` at `-O1` completed with exit 0. Runtime mode still defaults to CPU. The optional `ORB_SLAM3_OPTIMIZER_OPT_LEVEL` defaults to 0 to preserve the previous low-memory build behavior.

`tools/ba_v2_linux/board/run_v2_smoke.sh RUNTIME_DIRECTORY off|shadow [FRAMES]` runs the same isolated bundle against a newly created RGB index. It sets headless mode, uses existing board dependencies, clears capture mode, records hashes/IRQ counts/exits, and requires actual FPGA and CPU comparison messages in shadow mode. It does not enable commit.

Live ORB shadow execution, formal numerical thresholds and end-to-end performance acceptance remain separate checks. A small backward residual alone does not bound solution error for ill-conditioned BA systems; compare increments and trajectory behavior before selecting a production gate. Missing/invalid thresholds in commit mode retain CPU.

## Evidence locations

* Windows audit: `E:/Xilinx_workspace/ba_step_vitis/reports/linux_fpga_bringup_20261027_001/` (before snapshots, incremental diff, UART logs, build logs).
* VM driver/kernel copy: `/home/zjf/ba_v2_cross_runs/20261027_linux_fpga_YLSq18/`.
* VM ORB build: `/home/zjf/ba_v2_cross_runs/20261027_185305_orb_v2_build_8w1XWb/`.
* Board workspace: `/ba_workspace/ba_cpu_stage_20261027_001/`; `logs/latest_linux_fpga_path.txt` and `logs/latest_linux_diag_v2_path.txt` identify the two fixture log directories.

Only the checks explicitly listed above had completed when this document was written. Consult later run logs for live ORB results.
