// SPDX-License-Identifier: GPL-2.0
/*
 * BA V9 platform driver for the ABI-compatible ba_v8_board_wrapper.
 *
 * V9 freezes a 4 MiB arena containing two non-overlapping job slots.  The
 * arena is normal cacheable RAM mapped once for bidirectional streaming DMA;
 * only each file's input slot may be mmap'ed.  Every ownership transfer uses
 * a range-limited dma_sync_single_* operation.
 */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/mm.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "ba_v8.h"

#define V8_REG_ID                 0x000
#define V8_REG_ABI                0x004
#define V8_REG_GENERATION         0x008
#define V8_REG_CAPS               0x00c
#define V8_REG_STATE              0x010
#define V8_REG_LAST_ERROR         0x014
#define V8_REG_RESET_MAGIC        0x018
#define V8_REG_CMD_BASE_LO        0x020
#define V8_REG_CMD_BASE_HI        0x024
#define V8_REG_CPL_BASE_LO        0x028
#define V8_REG_CPL_BASE_HI        0x02c
#define V8_REG_DEPTH              0x030
#define V8_REG_CMD_STRIDE         0x034
#define V8_REG_CPL_STRIDE         0x038
#define V8_REG_CONFIG_COMMIT      0x03c
#define V8_REG_CMD_PROD           0x040
#define V8_REG_CMD_CONS           0x044
#define V8_REG_CPL_PROD           0x048
#define V8_REG_CPL_CONS           0x04c
#define V8_REG_DOORBELL           0x050
#define V9_REG_SOFT_RESET         0x054
#define V8_REG_ARENA_BASE_LO      0x080
#define V8_REG_ARENA_BASE_HI      0x084
#define V8_REG_ARENA_LIMIT_LO     0x088
#define V8_REG_ARENA_LIMIT_HI     0x08c
#define V8_REG_LIVE_CMD_BASE_LO   0x200
#define V8_REG_LIVE_CMD_BASE_HI   0x204
#define V8_REG_LIVE_CPL_BASE_LO   0x208
#define V8_REG_LIVE_CPL_BASE_HI   0x20c
#define V8_REG_LIVE_DEPTH         0x210
#define V8_REG_LIVE_EPOCH         0x214
#define V8_REG_LIVE_ARENA_LO      0x218
#define V8_REG_LIVE_ARENA_HI      0x21c
#define V8_REG_LIVE_LIMIT_LO      0x220
#define V8_REG_LIVE_LIMIT_HI      0x224
#define V8_REG_FIRST_FATAL        0x304
#define V8_REG_LIVE_FATAL         0x308

#define V8_STATE_QUIESCENT        0x1
#define V8_STATE_CONFIGURED       0x3
#define V8_STATE_FATAL_BIT        0x4
#define V9_SOFT_RESET_KEY         0x52535431
#define V8_JOB_TOKEN              0x0000000005410001ULL
#define V8_DEFAULT_TIMEOUT_MS     30000
#define V8_WINDOW_TIMEOUT_MS      60000

static int arena_mib = BA_V9_ARENA_MIB;
module_param(arena_mib, int, 0444);
MODULE_PARM_DESC(arena_mib, "V9 CMA dual-slot arena size in MiB (8)");

struct v8_dev;
struct v8_site;

enum v8_job_state {
	JOB_FREE = 0,
	JOB_PUBLISHED,
	JOB_DONE,
	JOB_TIMEOUT,
};

struct v8_job_ctx {
	u32 state;
	struct v8_site *site;
	u32 publish_index;
	u64 job_id;
	u32 tag;
	u32 generation;
	u32 output_capacity;
	u32 workspace_bytes;
	u32 scratch_bytes;
	u32 payload_bytes;
	bool module_ref;
	int result;
	struct ba_v8_completion cpl;
	struct completion done;
};

struct v8_site {
	struct v8_dev *v;
	u32 id;
	atomic_t busy;
	atomic_t fd_open;
	atomic_t map_count;
	bool active;
	struct mutex submit_lock;
	u32 in_off;
	u32 out_off;
	u32 ws_off;
	u32 scr_off;
	struct v8_job_ctx job;
};

struct v8_dev {
	struct device *dev;
	void __iomem *regs;
	int irq;
	void *arena;
	dma_addr_t arena_dma;
	u32 arena_size;
	bool arena_mapped;
	struct v8_site sites[BA_V8_RING_DEPTH];
	struct v8_job_ctx *jobs_by_slot[BA_V8_RING_DEPTH];
	struct mutex publish_lock;
	struct mutex consume_lock;
	struct mutex reset_lock;
	atomic_t inflight;
	int max_inflight;
	u32 cpl_cons;
	bool fatal_seen;
	u32 fatal_state;
	u32 fatal_first;
	u32 fatal_live;
	atomic_t online;
	atomic_t op_count;
	wait_queue_head_t lifecycle_wait;
	bool arena_exposed;
	bool irq_registered;
	atomic_t irq_frozen;
	struct miscdevice misc;
};

static inline u32 v8_rd(struct v8_dev *v, u32 off)
{
	return readl(v->regs + off);
}

static inline void v8_wr(struct v8_dev *v, u32 off, u32 value)
{
	writel(value, v->regs + off);
}

static inline void v8_sync_cpu(struct v8_dev *v, u32 off, size_t bytes)
{
	if (bytes)
		dma_sync_single_for_cpu(v->dev, v->arena_dma + off, bytes,
					DMA_BIDIRECTIONAL);
}

static inline void v8_sync_device(struct v8_dev *v, u32 off, size_t bytes)
{
	if (bytes)
		dma_sync_single_for_device(v->dev, v->arena_dma + off, bytes,
					   DMA_BIDIRECTIONAL);
}

static void v8_lifecycle_wake(struct v8_dev *v)
{
	wake_up_all(&v->lifecycle_wait);
}

static bool v8_begin_op(struct v8_dev *v)
{
	if (!atomic_read(&v->online))
		return false;
	atomic_inc(&v->op_count);
	smp_mb__after_atomic();
	if (!atomic_read(&v->online)) {
		if (atomic_dec_and_test(&v->op_count))
			v8_lifecycle_wake(v);
		return false;
	}
	return true;
}

static void v8_end_op(struct v8_dev *v)
{
	if (atomic_dec_and_test(&v->op_count))
		v8_lifecycle_wake(v);
}

static bool v8_user_refs_drained(struct v8_dev *v)
{
	int i;

	if (atomic_read(&v->op_count))
		return false;
	for (i = 0; i < BA_V8_RING_DEPTH; ++i)
		if (atomic_read(&v->sites[i].fd_open) ||
		    atomic_read(&v->sites[i].map_count))
			return false;
	return true;
}

static void v8_try_release_site(struct v8_site *s)
{
	if (ba_v9_site_reclaimable(atomic_read(&s->fd_open),
				   atomic_read(&s->map_count),
				   READ_ONCE(s->active),
				   READ_ONCE(s->job.state) == JOB_FREE))
		atomic_cmpxchg(&s->busy, 1, 0);
	v8_lifecycle_wake(s->v);
}

static void v8_freeze_irq_nosync(struct v8_dev *v)
{
	if (v->irq_registered && atomic_cmpxchg(&v->irq_frozen, 0, 1) == 0)
		disable_irq_nosync(v->irq);
}

static void v8_freeze_irq_sync(struct v8_dev *v)
{
	if (!v->irq_registered)
		return;
	if (atomic_cmpxchg(&v->irq_frozen, 0, 1) == 0)
		disable_irq(v->irq);
	else
		synchronize_irq(v->irq);
}

static void v8_rearm_irq(struct v8_dev *v)
{
	if (v->irq_registered && atomic_cmpxchg(&v->irq_frozen, 1, 0) == 1)
		enable_irq(v->irq);
}

static bool v8_fatal_observed(struct v8_dev *v)
{
	return (v8_rd(v, V8_REG_STATE) & V8_STATE_FATAL_BIT) ||
	       v8_rd(v, V8_REG_FIRST_FATAL) ||
	       v8_rd(v, V8_REG_LIVE_FATAL);
}

static void v8_capture_fatal(struct v8_dev *v)
{
	v->fatal_state = v8_rd(v, V8_REG_STATE);
	v->fatal_first = v8_rd(v, V8_REG_FIRST_FATAL);
	v->fatal_live = v8_rd(v, V8_REG_LIVE_FATAL);
	v->fatal_seen = true;
}

static void v8_fail_all_inflight(struct v8_dev *v)
{
	int i;

	for (i = 0; i < BA_V8_RING_DEPTH; ++i) {
		struct v8_job_ctx *job = v->jobs_by_slot[i];

		if (job && job->state == JOB_PUBLISHED) {
			job->result = -EIO;
			job->state = JOB_DONE;
			complete(&job->done);
		}
	}
}

static void v8_put_job_module_ref(struct v8_job_ctx *job)
{
	if (job->module_ref) {
		job->module_ref = false;
		module_put(THIS_MODULE);
	}
}

static int v8_envelope_check(struct v8_job_ctx *job)
{
	const u32 *c = job->cpl.word;
	u64 valid = (u64)c[12] | ((u64)c[13] << 32);

	if (c[0] != BA_V8_COMPLETION_MAGIC ||
	    c[1] != BA_V8_PROTOCOL_VERSION ||
	    c[2] != BA_V8_RING_STRIDE ||
	    c[4] != lower_32_bits(job->job_id) ||
	    c[5] != upper_32_bits(job->job_id) ||
	    c[6] != job->tag || c[7] != job->generation)
		return -EBADMSG;
	if (valid > job->output_capacity || upper_32_bits(valid))
		return -EOVERFLOW;
	if (c[3] == BA_V8_TERM_SUCCESS && valid == 0)
		return -EBADMSG;
	if (c[3] != BA_V8_TERM_SUCCESS && valid != 0)
		return -EBADMSG;
	return 0;
}

/* Caller holds consume_lock. */
static void v8_consume_pending(struct v8_dev *v)
{
	while (v8_rd(v, V8_REG_CPL_PROD) != v->cpl_cons) {
		u32 cons = v->cpl_cons;
		u32 ring_off = BA_V8_CPL_RING_OFFSET +
			(cons % BA_V8_RING_DEPTH) * BA_V8_RING_STRIDE;
		struct v8_job_ctx *job = v->jobs_by_slot[cons % BA_V8_RING_DEPTH];

		v8_sync_cpu(v, ring_off, BA_V8_RING_STRIDE);
		dma_rmb();
		if (job) {
			memcpy(&job->cpl, (u8 *)v->arena + ring_off,
			       sizeof(job->cpl));
			v8_sync_cpu(v, job->site->in_off, job->payload_bytes);
			v8_sync_cpu(v, job->site->out_off, job->output_capacity);
			v8_sync_cpu(v, job->site->ws_off, job->workspace_bytes);
			v8_sync_cpu(v, job->site->scr_off, job->scratch_bytes);
		}

		/* CPL_CONS is the level-sensitive IRQ source clear and lease release. */
		mb();
		v->cpl_cons++;
		v8_wr(v, V8_REG_CPL_CONS, v->cpl_cons);
		(void)v8_rd(v, V8_REG_STATE);
		v->jobs_by_slot[cons % BA_V8_RING_DEPTH] = NULL;
		atomic_dec_if_positive(&v->inflight);

		if (!job)
			continue;
		if (job->publish_index != cons) {
			job->result = -EBADMSG;
			job->state = JOB_DONE;
			v8_put_job_module_ref(job);
			complete(&job->done);
			continue;
		}
		if (job->state == JOB_PUBLISHED) {
			job->result = v8_envelope_check(job);
			job->state = JOB_DONE;
			v8_put_job_module_ref(job);
			complete(&job->done);
		} else {
			job->state = JOB_FREE;
			job->result = 0;
			WRITE_ONCE(job->site->active, false);
			v8_put_job_module_ref(job);
			complete(&job->done);
			v8_try_release_site(job->site);
		}
	}
}

static irqreturn_t v8_irq(int irq, void *data)
{
	return IRQ_WAKE_THREAD;
}

static irqreturn_t v8_irq_thread(int irq, void *data)
{
	struct v8_dev *v = data;

	mutex_lock(&v->consume_lock);
	v8_consume_pending(v);
	if (v8_fatal_observed(v)) {
		v8_capture_fatal(v);
		v8_fail_all_inflight(v);
		v8_freeze_irq_nosync(v);
	}
	mutex_unlock(&v->consume_lock);
	return IRQ_HANDLED;
}

static int v8_check_identity(struct v8_dev *v)
{
	if (v8_rd(v, V8_REG_ID) != BA_V8_HW_ID ||
	    v8_rd(v, V8_REG_ABI) != BA_V8_HW_ABI ||
	    v8_rd(v, V8_REG_GENERATION) != BA_V8_HW_GENERATION ||
	    v8_rd(v, V8_REG_LAST_ERROR) != 0) {
		dev_err(v->dev, "identity gate failed: id=%08x abi=%08x gen=%u last=%u\n",
			v8_rd(v, V8_REG_ID), v8_rd(v, V8_REG_ABI),
			v8_rd(v, V8_REG_GENERATION), v8_rd(v, V8_REG_LAST_ERROR));
		return -ENODEV;
	}
	if (v8_rd(v, V8_REG_RESET_MAGIC) != V9_SOFT_RESET_KEY) {
		dev_err(v->dev, "V9 soft-reset key register mismatch\n");
		return -ENODEV;
	}
	return 0;
}

static int v8_configure(struct v8_dev *v)
{
	u64 cmd = v->arena_dma + BA_V8_CMD_RING_OFFSET;
	u64 cpl = v->arena_dma + BA_V8_CPL_RING_OFFSET;
	u64 limit = v->arena_dma + v->arena_size;

	v8_wr(v, V8_REG_CMD_BASE_LO, lower_32_bits(cmd));
	v8_wr(v, V8_REG_CMD_BASE_HI, upper_32_bits(cmd));
	v8_wr(v, V8_REG_CPL_BASE_LO, lower_32_bits(cpl));
	v8_wr(v, V8_REG_CPL_BASE_HI, upper_32_bits(cpl));
	v8_wr(v, V8_REG_DEPTH, BA_V8_RING_DEPTH);
	v8_wr(v, V8_REG_CMD_STRIDE, BA_V8_RING_STRIDE);
	v8_wr(v, V8_REG_CPL_STRIDE, BA_V8_RING_STRIDE);
	v8_wr(v, V8_REG_ARENA_BASE_LO, lower_32_bits(v->arena_dma));
	v8_wr(v, V8_REG_ARENA_BASE_HI, upper_32_bits(v->arena_dma));
	v8_wr(v, V8_REG_ARENA_LIMIT_LO, lower_32_bits(limit));
	v8_wr(v, V8_REG_ARENA_LIMIT_HI, upper_32_bits(limit));
	v->arena_exposed = true;
	v8_wr(v, V8_REG_CONFIG_COMMIT, 1);
	(void)v8_rd(v, V8_REG_STATE);

	if (v8_rd(v, V8_REG_STATE) != V8_STATE_CONFIGURED ||
	    v8_rd(v, V8_REG_LIVE_CMD_BASE_LO) != lower_32_bits(cmd) ||
	    v8_rd(v, V8_REG_LIVE_CMD_BASE_HI) != upper_32_bits(cmd) ||
	    v8_rd(v, V8_REG_LIVE_CPL_BASE_LO) != lower_32_bits(cpl) ||
	    v8_rd(v, V8_REG_LIVE_CPL_BASE_HI) != upper_32_bits(cpl) ||
	    v8_rd(v, V8_REG_LIVE_DEPTH) != BA_V8_RING_DEPTH ||
	    v8_rd(v, V8_REG_LIVE_ARENA_LO) != lower_32_bits(v->arena_dma) ||
	    v8_rd(v, V8_REG_LIVE_ARENA_HI) != upper_32_bits(v->arena_dma) ||
	    v8_rd(v, V8_REG_LIVE_LIMIT_LO) != lower_32_bits(limit) ||
	    v8_rd(v, V8_REG_LIVE_LIMIT_HI) != upper_32_bits(limit))
		return -EIO;
	v->cpl_cons = v8_rd(v, V8_REG_CPL_CONS);
	return 0;
}

static bool v8_queue_empty(struct v8_dev *v)
{
	return v8_rd(v, V8_REG_CMD_PROD) == v8_rd(v, V8_REG_CMD_CONS) &&
	       v8_rd(v, V8_REG_CPL_PROD) == v8_rd(v, V8_REG_CPL_CONS);
}

/* The key is never accepted from userspace.  Callers hold reset_lock. */
static int v9_soft_reset(struct v8_dev *v)
{
	u32 state;
	int ret;
	int i;

	if (!v8_queue_empty(v))
		return -EBUSY;
	state = v8_rd(v, V8_REG_STATE);
	if (!(state & V8_STATE_QUIESCENT))
		return -EBUSY;

	v8_wr(v, V9_REG_SOFT_RESET, V9_SOFT_RESET_KEY);
	mb();
	(void)v8_rd(v, V8_REG_STATE);
	ret = readl_poll_timeout(v->regs + V8_REG_STATE, state,
				 state == V8_STATE_QUIESCENT, 100, 100000);
	if (ret)
		return ret;
	v->fatal_seen = false;
	v->fatal_state = 0;
	v->fatal_first = 0;
	v->fatal_live = 0;
	v->cpl_cons = 0;
	v->arena_exposed = false;
	memset(v->jobs_by_slot, 0, sizeof(v->jobs_by_slot));
	atomic_set(&v->inflight, 0);
	v->max_inflight = 0;
	for (i = 0; i < BA_V8_RING_DEPTH; ++i) {
		struct v8_job_ctx *job = &v->sites[i].job;

		if (job->module_ref || job->state != JOB_FREE ||
		    READ_ONCE(v->sites[i].active)) {
			v8_sync_cpu(v, v->sites[i].in_off, job->payload_bytes);
			v8_sync_cpu(v, v->sites[i].out_off, job->output_capacity);
			v8_sync_cpu(v, v->sites[i].ws_off, job->workspace_bytes);
			v8_sync_cpu(v, v->sites[i].scr_off, job->scratch_bytes);
		}
		v8_put_job_module_ref(job);
		job->result = -ECANCELED;
		job->state = JOB_FREE;
		WRITE_ONCE(v->sites[i].active, false);
		complete_all(&job->done);
		v8_try_release_site(&v->sites[i]);
	}
	return 0;
}

static int v9_reset_and_configure(struct v8_dev *v)
{
	int ret = 0;
	u32 state = v8_rd(v, V8_REG_STATE);

	if (state != V8_STATE_QUIESCENT) {
		ret = v9_soft_reset(v);
		if (ret)
			return ret;
	}
	v8_sync_cpu(v, BA_V8_CMD_RING_OFFSET, BA_V8_RING_REGION_BYTES);
	memset((u8 *)v->arena + BA_V8_CMD_RING_OFFSET, 0, BA_V8_RING_REGION_BYTES);
	v8_sync_device(v, BA_V8_CMD_RING_OFFSET, BA_V8_RING_REGION_BYTES);
	dma_wmb();
	return v8_configure(v);
}

static void v8_build_descriptor(struct v8_dev *v, u32 prod,
				const struct v8_site *s,
				const struct ba_v8_submit *job,
				struct v8_job_ctx *jc)
{
	u32 off = BA_V8_CMD_RING_OFFSET +
		(prod % BA_V8_RING_DEPTH) * BA_V8_RING_STRIDE;
	struct ba_v8_descriptor *desc = (void *)((u8 *)v->arena + off);
	u32 *d = desc->word;
	u64 input = v->arena_dma + s->in_off;
	u64 output = v->arena_dma + s->out_off;
	u64 workspace = v->arena_dma + s->ws_off;
	u64 scratch = v->arena_dma + s->scr_off;

	v8_sync_cpu(v, off, BA_V8_RING_STRIDE);
	memset(desc, 0, sizeof(*desc));
	d[0] = BA_V8_DESCRIPTOR_MAGIC;
	d[1] = BA_V8_PROTOCOL_VERSION;
	d[2] = BA_V8_RING_STRIDE;
	d[4] = lower_32_bits(jc->job_id);
	d[5] = upper_32_bits(jc->job_id);
	d[6] = jc->tag;
	d[7] = jc->generation;
	d[8] = 2;
	d[9] = job->M;
	d[10] = job->N;
	d[11] = job->E;
	d[12] = job->U;
	d[13] = BA_V8_PROTOCOL_VERSION;
	d[14] = 4;
	d[16] = lower_32_bits(input);
	d[17] = upper_32_bits(input);
	d[18] = job->payload_bytes;
	d[20] = lower_32_bits(output);
	d[21] = upper_32_bits(output);
	d[22] = jc->output_capacity;
	d[24] = lower_32_bits(workspace);
	d[25] = upper_32_bits(workspace);
	d[26] = jc->workspace_bytes;
	d[28] = lower_32_bits(scratch);
	d[29] = upper_32_bits(scratch);
	d[30] = jc->scratch_bytes;
	d[32] = lower_32_bits(V8_JOB_TOKEN);
	d[33] = upper_32_bits(V8_JOB_TOKEN);
}

static int v9_validate_request(const struct ba_v8_submit *job,
			       u32 *out_cap, u32 *ws_cap, u32 *scr_cap)
{
	u64 output;
	u64 workspace;
	u64 scratch;

	if (!ba_v9_request_shape_valid(job->M, job->N, job->E, job->U,
				       job->payload_bytes) ||
	    job->flags & ~BA_V8_SUBMIT_F_MAPPED_INPUT || job->reserved0)
		return -EINVAL;
	if (!(job->flags & BA_V8_SUBMIT_F_MAPPED_INPUT) && !job->payload_user)
		return -EINVAL;
	if (!job->output_user)
		return -EINVAL;

	output = job->output_capacity ? job->output_capacity :
		ba_v9_output_dma_bytes(job->M, job->N);
	workspace = job->workspace_bytes ? job->workspace_bytes :
		ba_v9_workspace_bytes(job->M);
	scratch = job->scratch_bytes ? job->scratch_bytes :
		ba_v9_scratch_bytes(job->N);
	if (output != ba_v9_output_dma_bytes(job->M, job->N) ||
	    workspace < ba_v9_workspace_bytes(job->M) ||
	    scratch < ba_v9_scratch_bytes(job->N))
		return -EINVAL;
	if (output > BA_V9_SLOT_OUTPUT_CAPACITY ||
	    workspace > BA_V9_SLOT_WORKSPACE_CAPACITY ||
	    scratch > BA_V9_SLOT_SCRATCH_CAPACITY ||
	    output > U32_MAX || workspace > U32_MAX || scratch > U32_MAX)
		return -EINVAL;
	*out_cap = output;
	*ws_cap = workspace;
	*scr_cap = scratch;
	return 0;
}

static long v8_submit(struct v8_site *s, struct ba_v8_submit *job)
{
	struct v8_dev *v = s->v;
	struct v8_job_ctx *jc = &s->job;
	u32 prod;
	u32 output_capacity;
	u32 workspace_bytes;
	u32 scratch_bytes;
	u32 cmd_off;
	u32 cpl_off;
	u64 valid_output;
	long wait_ret;
	int ret;
	int i;

	ret = v9_validate_request(job, &output_capacity,
				  &workspace_bytes, &scratch_bytes);
	if (ret)
		return ret;

	ret = mutex_lock_interruptible(&s->submit_lock);
	if (ret)
		return ret;
	if (jc->state == JOB_PUBLISHED || jc->state == JOB_TIMEOUT ||
	    READ_ONCE(s->active)) {
		ret = -EBUSY;
		goto out_unlock;
	}
	if ((job->flags & BA_V8_SUBMIT_F_MAPPED_INPUT) &&
	    atomic_read(&s->map_count) == 0) {
		ret = -EINVAL;
		goto out_unlock;
	}
	if (v->fatal_seen || v8_fatal_observed(v)) {
		v8_capture_fatal(v);
		ret = -EIO;
		goto out_unlock;
	}

	if (!(job->flags & BA_V8_SUBMIT_F_MAPPED_INPUT)) {
		v8_sync_cpu(v, s->in_off, job->payload_bytes);
		if (copy_from_user((u8 *)v->arena + s->in_off,
				   (void __user *)(unsigned long)job->payload_user,
				   job->payload_bytes)) {
			ret = -EFAULT;
			goto out_unlock;
		}
	}
	WRITE_ONCE(s->active, true);

	mutex_lock(&v->publish_lock);
	{
		unsigned long deadline = jiffies +
			msecs_to_jiffies(V8_WINDOW_TIMEOUT_MS);

		while (v8_rd(v, V8_REG_CMD_PROD) - v8_rd(v, V8_REG_CMD_CONS) >=
		       BA_V8_RING_DEPTH) {
			if (time_after(jiffies, deadline)) {
				ret = -EBUSY;
				break;
			}
			if (v8_fatal_observed(v)) {
				v8_capture_fatal(v);
				ret = -EIO;
				break;
			}
			usleep_range(100, 200);
		}
	}
	if (ret)
		goto out_publish;

	prod = v8_rd(v, V8_REG_CMD_PROD);
	jc->publish_index = prod;
	jc->site = s;
	jc->job_id = 0x0900000000000000ULL | (u64)(prod + 1);
	jc->tag = job->job_tag ? job->job_tag : 0x09000000U + prod + 1;
	jc->generation = 9000 + prod;
	jc->output_capacity = output_capacity;
	jc->workspace_bytes = workspace_bytes;
	jc->scratch_bytes = scratch_bytes;
	jc->payload_bytes = job->payload_bytes;
	jc->result = 0;
	if (!try_module_get(THIS_MODULE)) {
		ret = -ENODEV;
		goto out_publish;
	}
	jc->module_ref = true;
	jc->state = JOB_PUBLISHED;
	reinit_completion(&jc->done);

	v8_build_descriptor(v, prod, s, job, jc);
	v->jobs_by_slot[prod % BA_V8_RING_DEPTH] = jc;
	if (atomic_inc_return(&v->inflight) > v->max_inflight)
		v->max_inflight = atomic_read(&v->inflight);
	cmd_off = BA_V8_CMD_RING_OFFSET +
		(prod % BA_V8_RING_DEPTH) * BA_V8_RING_STRIDE;
	cpl_off = BA_V8_CPL_RING_OFFSET +
		(prod % BA_V8_RING_DEPTH) * BA_V8_RING_STRIDE;
	v8_sync_device(v, s->in_off, job->payload_bytes);
	v8_sync_device(v, s->out_off, output_capacity);
	v8_sync_device(v, s->ws_off, workspace_bytes);
	v8_sync_device(v, s->scr_off, scratch_bytes);
	v8_sync_device(v, cpl_off, BA_V8_RING_STRIDE);
	v8_sync_device(v, cmd_off, BA_V8_RING_STRIDE);
	dma_wmb();
	v8_wr(v, V8_REG_CMD_PROD, prod + 1);
	v8_wr(v, V8_REG_DOORBELL, 1);
	(void)v8_rd(v, V8_REG_STATE);
	mutex_unlock(&v->publish_lock);

	wait_ret = wait_for_completion_interruptible_timeout(
		&jc->done, msecs_to_jiffies(job->timeout_ms ?
					       job->timeout_ms : V8_DEFAULT_TIMEOUT_MS));
	if (wait_ret <= 0) {
		mutex_lock(&v->consume_lock);
		if (jc->state == JOB_DONE) {
			ret = jc->result;
			mutex_unlock(&v->consume_lock);
			if (ret)
				goto out_done;
		} else {
			jc->state = JOB_TIMEOUT;
			jc->result = wait_ret == 0 ? -ETIMEDOUT : (int)wait_ret;
			ret = jc->result;
			mutex_unlock(&v->consume_lock);
			goto out_unlock;
		}
	}
	if (jc->result) {
		ret = jc->result;
		goto out_done;
	}

	job->cpl_magic = jc->cpl.word[0];
	job->cpl_status = jc->cpl.word[3];
	job->cpl_error = jc->cpl.word[8];
	job->cpl_stage = jc->cpl.word[9];
	valid_output = (u64)jc->cpl.word[12] |
		((u64)jc->cpl.word[13] << 32);
	job->cpl_output_bytes = (u32)valid_output;
	job->cpl_path = jc->cpl.word[14];
	job->clock_config_id = jc->cpl.word[16];
	job->perf_overflow = jc->cpl.word[17];
	for (i = 0; i < BA_V8_PERF_COUNT; ++i)
		job->perf_cycles[i] = (u64)jc->cpl.word[24 + 2 * i] |
			((u64)jc->cpl.word[25 + 2 * i] << 32);

	if (job->cpl_status == BA_V8_TERM_SUCCESS) {
		if (valid_output != ba_v9_output_bytes(job->M, job->N) ||
		    copy_to_user((void __user *)(unsigned long)job->output_user,
				 (u8 *)v->arena + s->out_off,
				 (size_t)valid_output)) {
			ret = -EFAULT;
			goto out_done;
		}
	}
	ret = 0;

out_done:
	jc->state = JOB_FREE;
	WRITE_ONCE(s->active, false);
	v8_try_release_site(s);
	goto out_unlock;
out_publish:
	mutex_unlock(&v->publish_lock);
	v8_put_job_module_ref(jc);
	jc->state = JOB_FREE;
	WRITE_ONCE(s->active, false);
	v8_try_release_site(s);
out_unlock:
	mutex_unlock(&s->submit_lock);
	return ret;
}

static long v8_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct v8_site *s = file->private_data;
	struct v8_dev *v = s->v;
	struct ba_v8_info info;
	struct ba_v8_submit job;
	long ret;

	if (!v8_begin_op(v))
		return -ENODEV;
	switch (cmd) {
	case BA_V8_IOC_INFO:
		memset(&info, 0, sizeof(info));
		info.uapi_version = BA_V8_UAPI_VERSION;
		info.features = BA_V8_FEATURE_MAPPED_INPUT |
			BA_V8_FEATURE_TWO_OUTSTANDING |
			BA_V8_FEATURE_SOFT_RESET | BA_V8_FEATURE_PERF8;
		info.id = v8_rd(v, V8_REG_ID);
		info.abi = v8_rd(v, V8_REG_ABI);
		info.generation = v8_rd(v, V8_REG_GENERATION);
		info.caps = v8_rd(v, V8_REG_CAPS);
		info.state = v8_rd(v, V8_REG_STATE);
		info.last_error = v8_rd(v, V8_REG_LAST_ERROR);
		info.cmd_prod = v8_rd(v, V8_REG_CMD_PROD);
		info.cmd_cons = v8_rd(v, V8_REG_CMD_CONS);
		info.cpl_prod = v8_rd(v, V8_REG_CPL_PROD);
		info.cpl_cons = v8_rd(v, V8_REG_CPL_CONS);
		info.first_fatal = v8_rd(v, V8_REG_FIRST_FATAL);
		info.live_fatal = v8_rd(v, V8_REG_LIVE_FATAL);
		info.live_epoch = v8_rd(v, V8_REG_LIVE_EPOCH);
		info.irq = v->irq;
		info.arena_dma = v->arena_dma;
		info.arena_size = v->arena_size;
		info.max_inflight = v->max_inflight;
		info.site_id = s->id;
		info.input_mmap_pgoff = s->id ? BA_V8_MMAP_SLOT1_INPUT_PGOFF :
			BA_V8_MMAP_SLOT0_INPUT_PGOFF;
		info.input_capacity = BA_V9_SLOT_INPUT_CAPACITY;
		info.output_capacity = BA_V9_SLOT_OUTPUT_CAPACITY;
		info.workspace_capacity = BA_V9_SLOT_WORKSPACE_CAPACITY;
		info.scratch_capacity = BA_V9_SLOT_SCRATCH_CAPACITY;
		ret = copy_to_user((void __user *)arg, &info, sizeof(info)) ?
			-EFAULT : 0;
		break;
	case BA_V8_IOC_SUBMIT:
		if (copy_from_user(&job, (void __user *)arg, sizeof(job))) {
			ret = -EFAULT;
			break;
		}
		ret = v8_submit(s, &job);
		if (ret)
			break;
		ret = copy_to_user((void __user *)arg, &job, sizeof(job)) ?
			-EFAULT : 0;
		break;
	case BA_V8_IOC_SOFT_RESET:
		mutex_lock(&v->reset_lock);
		mutex_lock(&v->publish_lock);
		mutex_lock(&v->consume_lock);
		ret = v9_soft_reset(v);
		if (!ret)
			ret = v9_reset_and_configure(v);
		if (!ret)
			v8_rearm_irq(v);
		mutex_unlock(&v->consume_lock);
		mutex_unlock(&v->publish_lock);
		mutex_unlock(&v->reset_lock);
		break;
	default:
		ret = -ENOTTY;
		break;
	}
	v8_end_op(v);
	return ret;
}

static int v8_open(struct inode *inode, struct file *file)
{
	struct v8_dev *v = container_of(file->private_data, struct v8_dev, misc);
	int ret = -EBUSY;
	int i;

	if (!v8_begin_op(v))
		return -ENODEV;
	for (i = 0; i < BA_V8_RING_DEPTH; ++i) {
		if (atomic_cmpxchg(&v->sites[i].busy, 0, 1) == 0) {
			atomic_set(&v->sites[i].fd_open, 1);
			file->private_data = &v->sites[i];
			ret = 0;
			break;
		}
	}
	v8_end_op(v);
	return ret;
}

static int v8_release(struct inode *inode, struct file *file)
{
	struct v8_site *s = file->private_data;

	if (s->job.state == JOB_PUBLISHED || s->job.state == JOB_TIMEOUT)
		wait_for_completion_timeout(&s->job.done,
					    msecs_to_jiffies(60000));
	if (s->job.state == JOB_DONE) {
		s->job.state = JOB_FREE;
		WRITE_ONCE(s->active, false);
	}
	atomic_set(&s->fd_open, 0);
	v8_try_release_site(s);
	return 0;
}

static void v8_vma_open(struct vm_area_struct *vma)
{
	struct v8_site *s = vma->vm_private_data;

	__module_get(THIS_MODULE);
	atomic_inc(&s->map_count);
	v8_lifecycle_wake(s->v);
}

static void v8_vma_close(struct vm_area_struct *vma)
{
	struct v8_site *s = vma->vm_private_data;

	atomic_dec(&s->map_count);
	v8_try_release_site(s);
	module_put(THIS_MODULE);
}

static const struct vm_operations_struct v8_vm_ops = {
	.open = v8_vma_open,
	.close = v8_vma_close,
};

static int v8_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct v8_site *s = file->private_data;
	unsigned long bytes = vma->vm_end - vma->vm_start;
	unsigned long token = vma->vm_pgoff;
	unsigned long pfn;
	u32 expected = s->id ? BA_V8_MMAP_SLOT1_INPUT_PGOFF :
		BA_V8_MMAP_SLOT0_INPUT_PGOFF;
	int ret = 0;

	if (!v8_begin_op(s->v))
		return -ENODEV;
	if (token != expected || bytes != BA_V8_INPUT_BYTES ||
	    (vma->vm_flags & VM_EXEC) || READ_ONCE(s->active) ||
	    READ_ONCE(s->job.state) != JOB_FREE ||
	    atomic_read(&s->map_count) != 0) {
		ret = -EINVAL;
		goto out;
	}
	/* Ownership is handed to the CPU before userspace can write this VMA. */
	v8_sync_cpu(s->v, s->in_off, bytes);
	if (is_vmalloc_addr((u8 *)s->v->arena + s->in_off))
		pfn = vmalloc_to_pfn((u8 *)s->v->arena + s->in_off);
	else
		pfn = virt_to_phys((u8 *)s->v->arena + s->in_off) >> PAGE_SHIFT;
	vma->vm_flags |= VM_DONTEXPAND | VM_DONTDUMP | VM_DONTCOPY;
	vma->vm_ops = &v8_vm_ops;
	vma->vm_private_data = s;
	vma->vm_pgoff = 0;
	if (remap_pfn_range(vma, vma->vm_start, pfn, bytes,
			    vma->vm_page_prot)) {
		ret = -EAGAIN;
		goto out;
	}
	v8_vma_open(vma);
out:
	v8_end_op(s->v);
	return ret;
}

static const struct file_operations v8_fops = {
	.owner = THIS_MODULE,
	.open = v8_open,
	.release = v8_release,
	.unlocked_ioctl = v8_ioctl,
	.mmap = v8_mmap,
	.llseek = no_llseek,
};

static ssize_t queue_reset_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct v8_dev *v = dev_get_drvdata(dev);
	int ret;

	if (!sysfs_streq(buf, "1") && !sysfs_streq(buf, "reset"))
		return -EINVAL;
	if (!v8_begin_op(v))
		return -ENODEV;
	mutex_lock(&v->reset_lock);
	mutex_lock(&v->publish_lock);
	mutex_lock(&v->consume_lock);
	ret = v9_soft_reset(v);
	if (!ret)
		ret = v9_reset_and_configure(v);
	if (!ret)
		v8_rearm_irq(v);
	mutex_unlock(&v->consume_lock);
	mutex_unlock(&v->publish_lock);
	mutex_unlock(&v->reset_lock);
	v8_end_op(v);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(queue_reset);

static int v8_probe(struct platform_device *pdev)
{
	static const u32 layout[BA_V8_RING_DEPTH][4] = {
		{ BA_V8_SLOT0_INPUT_OFFSET, BA_V8_SLOT0_OUTPUT_OFFSET,
		  BA_V8_SLOT0_WORKSPACE_OFFSET, BA_V8_SLOT0_SCRATCH_OFFSET },
		{ BA_V8_SLOT1_INPUT_OFFSET, BA_V8_SLOT1_OUTPUT_OFFSET,
		  BA_V8_SLOT1_WORKSPACE_OFFSET, BA_V8_SLOT1_SCRATCH_OFFSET },
	};
	struct v8_dev *v;
	int ret;
	int stop_ret = 0;
	int i;

	if (arena_mib != BA_V9_ARENA_MIB) {
		dev_err(&pdev->dev, "V9 frozen layout requires arena_mib=%u\n",
			BA_V9_ARENA_MIB);
		return -EINVAL;
	}
	v = devm_kzalloc(&pdev->dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return -ENOMEM;
	v->dev = &pdev->dev;
	v->arena_size = BA_V8_ARENA_BYTES;
	mutex_init(&v->publish_lock);
	mutex_init(&v->consume_lock);
	mutex_init(&v->reset_lock);
	atomic_set(&v->inflight, 0);
	atomic_set(&v->online, 0);
	atomic_set(&v->op_count, 0);
	atomic_set(&v->irq_frozen, 0);
	init_waitqueue_head(&v->lifecycle_wait);
	platform_set_drvdata(pdev, v);

	for (i = 0; i < BA_V8_RING_DEPTH; ++i) {
		struct v8_site *s = &v->sites[i];

		s->v = v;
		s->id = i;
		s->in_off = layout[i][0];
		s->out_off = layout[i][1];
		s->ws_off = layout[i][2];
		s->scr_off = layout[i][3];
		atomic_set(&s->busy, 0);
		atomic_set(&s->fd_open, 0);
		atomic_set(&s->map_count, 0);
		mutex_init(&s->submit_lock);
		init_completion(&s->job.done);
	}

	v->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(v->regs))
		return PTR_ERR(v->regs);
	ret = dma_set_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(40));
	if (ret)
		return ret;

	v->arena = dma_alloc_attrs(&pdev->dev, v->arena_size, &v->arena_dma,
				   GFP_KERNEL, DMA_ATTR_NON_CONSISTENT);
	if (!v->arena)
		return -ENOMEM;
	v->arena_mapped = true;
	if ((u64)v->arena_dma + v->arena_size > (1ULL << 40)) {
		ret = -ERANGE;
		goto err_unmap;
	}
	v8_sync_cpu(v, 0, v->arena_size);

	ret = v8_check_identity(v);
	if (ret)
		goto err_unmap;
	mutex_lock(&v->reset_lock);
	ret = v9_reset_and_configure(v);
	mutex_unlock(&v->reset_lock);
	if (ret)
		goto err_reset;

	v->irq = platform_get_irq(pdev, 0);
	if (v->irq < 0) {
		ret = v->irq;
		goto err_reset;
	}
	ret = request_threaded_irq(v->irq, v8_irq, v8_irq_thread,
				   IRQF_ONESHOT, "ba_v8", v);
	if (ret)
		goto err_reset;
	v->irq_registered = true;

	v->misc.minor = MISC_DYNAMIC_MINOR;
	v->misc.name = "ba_v8_0";
	v->misc.fops = &v8_fops;
	v->misc.parent = &pdev->dev;
	v->misc.mode = 0600;
	ret = misc_register(&v->misc);
	if (ret) {
		goto err_irq;
	}
	ret = device_create_file(&pdev->dev, &dev_attr_queue_reset);
	if (ret) {
		goto err_misc;
	}
	atomic_set(&v->online, 1);

	dev_info(&pdev->dev,
		 "BA V9 ready (8MiB CMA): dma=%pad bytes=0x%x irq=%d dual-slot cacheable zero-copy\n",
		 &v->arena_dma, v->arena_size, v->irq);
	return 0;

err_misc:
	misc_deregister(&v->misc);
err_irq:
	v8_freeze_irq_sync(v);
	free_irq(v->irq, v);
	v->irq_registered = false;
err_reset:
	mutex_lock(&v->reset_lock);
	mutex_lock(&v->publish_lock);
	mutex_lock(&v->consume_lock);
	if (v->arena_exposed) {
		v8_consume_pending(v);
		stop_ret = v9_soft_reset(v);
	}
	mutex_unlock(&v->consume_lock);
	mutex_unlock(&v->publish_lock);
	mutex_unlock(&v->reset_lock);
	if (stop_ret) {
		dev_crit(&pdev->dev,
			 "probe rollback could not stop DMA (%d); retaining arena until reboot\n",
			 stop_ret);
		return ret;
	}
err_unmap:
	if (v->arena_mapped) {
		dma_free_attrs(&pdev->dev, v->arena_size, v->arena,
			       v->arena_dma, DMA_ATTR_NON_CONSISTENT);
		v->arena_mapped = false;
	}
	return ret;
}

static int v8_remove(struct platform_device *pdev)
{
	struct v8_dev *v = platform_get_drvdata(pdev);
	int ret;
	long waited;

	atomic_set(&v->online, 0);
	smp_mb__after_atomic();
	device_remove_file(&pdev->dev, &dev_attr_queue_reset);
	misc_deregister(&v->misc);

	/* Stop new publication, quiesce the threaded handler, then wake waiters. */
	mutex_lock(&v->publish_lock);
	v8_freeze_irq_sync(v);
	mutex_lock(&v->consume_lock);
	v8_consume_pending(v);
	v8_fail_all_inflight(v);
	mutex_unlock(&v->consume_lock);
	mutex_unlock(&v->publish_lock);

	wait_event(v->lifecycle_wait, atomic_read(&v->op_count) == 0);
	mutex_lock(&v->reset_lock);
	mutex_lock(&v->publish_lock);
	mutex_lock(&v->consume_lock);
	v8_consume_pending(v);
	ret = v->arena_exposed ? v9_soft_reset(v) : 0;
	mutex_unlock(&v->consume_lock);
	mutex_unlock(&v->publish_lock);
	mutex_unlock(&v->reset_lock);
	free_irq(v->irq, v);
	v->irq_registered = false;

	while (!v8_user_refs_drained(v)) {
		waited = wait_event_timeout(v->lifecycle_wait,
					    v8_user_refs_drained(v),
					    msecs_to_jiffies(30000));
		if (!waited)
			dev_warn(&pdev->dev,
				 "unbind waiting for open fd/VMA references to drain\n");
	}
	if (ret) {
		dev_crit(&pdev->dev,
			 "queue reset before DMA unmap failed (%d); retaining arena until reboot\n",
			 ret);
		return 0;
	}
	if (v->arena_mapped) {
		dma_free_attrs(&pdev->dev, v->arena_size, v->arena,
			       v->arena_dma, DMA_ATTR_NON_CONSISTENT);
		v->arena_mapped = false;
	}
	return 0;
}

static const struct of_device_id v8_of_match[] = {
	{ .compatible = "xlnx,ba-v8-board-system-1.0" },
	{ }
};
MODULE_DEVICE_TABLE(of, v8_of_match);

static struct platform_driver v8_driver = {
	.probe = v8_probe,
	.remove = v8_remove,
	.driver = {
		.name = "ba_v8",
		.of_match_table = v8_of_match,
	},
};
module_platform_driver(v8_driver);

MODULE_DESCRIPTION("BA V9 dual-slot cacheable DMA driver");
MODULE_LICENSE("GPL");
