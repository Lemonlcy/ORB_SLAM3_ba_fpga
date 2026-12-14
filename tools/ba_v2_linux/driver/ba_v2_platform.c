// Legacy BA v2 plus explicit candidate006/007 DDR DMA transport; no PL math.
#include "../../../Thirdparty/g2o/g2o/core/ba_v2/ioctl.h"
#include <linux/clk.h>
#include <linux/dma-mapping.h>
#include "../../../Thirdparty/g2o/g2o/core/ba_v2/ddr_ioctl.h"
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/jiffies.h>
#include <linux/kref.h>
#include <linux/ktime.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_clk.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/preempt.h>
#include <linux/random.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#define STATUS 4
static char *mailbox_node;
module_param(mailbox_node, charp, 0444);
MODULE_PARM_DESC(mailbox_node, "Explicit existing BRAM DT path when ba,mailbox phandle is absent");
static bool fast_payload;
module_param(fast_payload, bool, 0444);
MODULE_PARM_DESC(fast_payload, "Opt-in 32-bit relaxed payload writes with block publication barriers/readback");
static bool measure_irq;
module_param(measure_irq, bool, 0444);
MODULE_PARM_DESC(measure_irq, "Opt-in IRQ/wakeup monotonic timestamps for diagnostic replay only");
struct ba_device {
  struct miscdevice misc;
  struct device *dev;
  void __iomem *control, *mailbox;
  struct clk *clock, *mailbox_clock;
  bool clock_enabled, mailbox_clock_enabled;
  int irq;
  struct mutex lock;
  struct kref refs;
  wait_queue_head_t wait;
  spinlock_t irq_lock;
  bool masked;
  atomic_t events;
  bool online, owner, quarantined;
  u32 tag;
  struct ba_v2_irq_sample irq_sample;
  bool ddr, ddr_active;
  u32 candidate, ddr_job, ddr_generation, ddr_route, ddr_slot, ddr_words;
  u32 generations[2][2];
  struct ba_ddr_start prepared[2][2];
  bool prepared_valid[2][2];
  u64 prepared_copy_ns[2][2];
  void *arena[2];
  dma_addr_t arena_dma[2];
  u64 ddr_input_ns, ddr_doorbell_ns, irq_end_ns;
};
struct ba_file {
  struct ba_device *d;
  u32 seen;
};
static void drop_device(struct kref *ref) {
  struct ba_device *d = container_of(ref, struct ba_device, refs);
  if (d->arena[0]) dma_free_coherent(d->dev, 4U << 20, d->arena[0], d->arena_dma[0]);
  if (d->arena[1]) dma_free_coherent(d->dev, 16U << 20, d->arena[1], d->arena_dma[1]);
  put_device(d->dev);
  kfree(d);
}
static u32 reg_read(struct ba_device *d, u32 off) {
  return readl(d->control + off);
}
// The surveyed mailbox is Device-nGnRE and accepts 32-bit accesses. Keep the
// descriptor/control path ordered. Never use memcpy_toio here: arm64 may emit
// wider accesses. Hold d->lock and retain input credit throughout publication.
static int mailbox_write(struct ba_device *d, u32 offset, const u32 *data,
                         u32 count) {
  u32 i, observed;
  bool relaxed = fast_payload && offset >= 0x80;
  if (relaxed && count) {
    // Keep this bounded <=736-word burst and its drain on the same CPU.
    // IRQs remain enabled; no allocation or sleeping operation occurs here.
    preempt_disable();
    wmb();
    for (i = 0; i < count; ++i)
      writel_relaxed(data[i], d->mailbox + offset + 4 * i);
    wmb();
    observed = readl(d->mailbox + offset + 4 * (count - 1));
    preempt_enable();
    return observed == data[count - 1] ? 0 : -EIO;
  }
  for (i = 0; i < count; ++i)
    writel(data[i], d->mailbox + offset + 4 * i);
  wmb();
  return 0;
}
static u32 mailbox_publish_readback(struct ba_device *d) {
  // Control and BRAM are distinct AXI resources: drain the BRAM path itself
  // before the ordered SUBMIT to the control path. Header word31 is ordinary RAM.
  wmb();
  return readl(d->mailbox + 0x7c);
}
static void write_command(struct ba_device *d, u32 cmd) {
  wmb();
  writel(cmd, d->control);
  readl(d->control + STATUS);
}
static void rearm(struct ba_device *d) {
  unsigned long flags;
  if ((reg_read(d, STATUS) & 0x80) || (d->ddr && (reg_read(d, 0x10c) & 1)))
    return;
  // This target uses a GIC IRQ without sleeping irqchip bus callbacks.
  // Serialize enable with the handler's disable, not just its software flag.
  spin_lock_irqsave(&d->irq_lock, flags);
  if (d->masked) {
    d->masked = false;
    enable_irq(d->irq);
  }
  spin_unlock_irqrestore(&d->irq_lock, flags);
}
#include "ba_ddr_impl.h"
static irqreturn_t ba_irq(int irq, void *arg) {
  struct ba_device *d = arg;
  unsigned long flags;
  bool timing = measure_irq || READ_ONCE(d->ddr_active);
  u64 entry = timing ? ktime_get_ns() : 0;
  u32 event;
  spin_lock_irqsave(&d->irq_lock, flags);
  if (!d->masked) {
    disable_irq_nosync(irq);
    d->masked = true;
  }
  spin_unlock_irqrestore(&d->irq_lock, flags);
  event = (u32)atomic_inc_return(&d->events);
  if (timing) {
    spin_lock_irqsave(&d->irq_lock, flags);
    d->irq_sample.sequence = event;
    d->irq_sample.irq_entry_ns = entry;
    d->irq_sample.wake_end_ns = 0;
    d->irq_sample.wake_begin_ns = ktime_get_ns();
    spin_unlock_irqrestore(&d->irq_lock, flags);
  }
  wake_up_interruptible(&d->wait);
  if (timing) {
    spin_lock_irqsave(&d->irq_lock, flags);
    if (d->irq_sample.sequence == event)
      d->irq_sample.wake_end_ns = ktime_get_ns();
    spin_unlock_irqrestore(&d->irq_lock, flags);
  }
  if (timing) {
    spin_lock_irqsave(&d->irq_lock, flags);
    d->irq_end_ns = ktime_get_ns();
    spin_unlock_irqrestore(&d->irq_lock, flags);
  }
  return IRQ_HANDLED;
}
// Called under lock. Never sends reset while hardware is active/busy.
static bool recover_locked(struct ba_device *d) {
  unsigned long end = jiffies + msecs_to_jiffies(2000);
  bool dirty = false;
  if (d->ddr && !ddr_recover(d)) return false;
  if ((reg_read(d, STATUS) & 255) == 0 && !(reg_read(d, 0x2c) & 16)) {
    rearm(d);
    return true;
  }
  do {
    u32 s = reg_read(d, STATUS);
    dirty = true;
    if ((s & 1) && !(s & 64))
      write_command(d, 2);
    s = reg_read(d, STATUS);
    if ((s & 8) && !(s & 1)) {
      writel(reg_read(d, 0x30), d->control + 0x40);
      readl(d->control + STATUS);
    }
    s = reg_read(d, STATUS);
    if (s & 4)
      write_command(d, 8);
    s = reg_read(d, STATUS);
    if ((s & 16) && !(s & (1 | 2 | 8)) &&
        (reg_read(d, 0x48) != 0 || reg_read(d, 0x20) == reg_read(d, 0x24)))
      write_command(d, 16);
    s = reg_read(d, STATUS);
    if (!(s & 255) && !(reg_read(d, 0x2c) & 16)) {
      if (dirty)
        write_command(d, 4);
      if ((reg_read(d, STATUS) & 255) == 0) {
        rearm(d);
        return true;
      }
    }
    usleep_range(1000, 2000);
  } while (time_before(jiffies, end));
  WRITE_ONCE(d->quarantined, true);
  wake_up_interruptible(&d->wait);
  return false;
}
static int ba_open(struct inode *inode, struct file *file) {
  struct ba_device *d = container_of(file->private_data, struct ba_device, misc);
  struct ba_file *f;
  int rc = 0;
  if (!(file->f_mode & FMODE_WRITE))
    return -EPERM;
  f = kzalloc(sizeof(*f), GFP_KERNEL);
  if (!f)
    return -ENOMEM;
  mutex_lock(&d->lock);
  if (!d->online)
    rc = -ENODEV;
  else if (d->quarantined)
    rc = -EIO;
  else if (d->owner || ddr_busy(d) || (reg_read(d, STATUS) & 255) || (reg_read(d, 0x2c) & 16))
    rc = -EBUSY;
  else {
    d->owner = true;
    kref_get(&d->refs);
    f->d = d;
    f->seen = atomic_read(&d->events);
    file->private_data = f;
    rearm(d);
  }
  mutex_unlock(&d->lock);
  if (rc)
    kfree(f);
  return rc;
}
static int ba_release(struct inode *inode, struct file *file) {
  struct ba_file *f = file->private_data;
  struct ba_device *d = f->d;
  mutex_lock(&d->lock);
  if (d->online) {
    u32 status = reg_read(d, STATUS);
    bool dirty = (status & 255) || (reg_read(d, 0x2c) & 16);
    bool recovered = recover_locked(d);
    if (dirty)
      dev_info(d->dev, "owner close cleanup initial_status=%08x recovered=%u\n", status, recovered);
  }
  d->owner = false;
  mutex_unlock(&d->lock);
  kfree(f);
  kref_put(&d->refs, drop_device);
  return 0;
}
static unsigned int ba_poll(struct file *file, poll_table *wait) {
  struct ba_file *f = file->private_data;
  struct ba_device *d = f->d;
  poll_wait(file, &d->wait, wait);
  if (!READ_ONCE(d->online) || READ_ONCE(d->quarantined))
    return POLLERR | POLLHUP;
  return atomic_read(&d->events) != READ_ONCE(f->seen) ? POLLIN | POLLRDNORM : 0;
}
static ssize_t ba_read(struct file *file, char __user *buf, size_t n, loff_t *pos) {
  struct ba_file *f = file->private_data;
  struct ba_device *d = f->d;
  u32 event;
  int rc;
  if (n != 4)
    return -EINVAL;
  if (!READ_ONCE(d->online) || READ_ONCE(d->quarantined))
    return -ENODEV;
  if (atomic_read(&d->events) == f->seen) {
    if (file->f_flags & O_NONBLOCK)
      return -EAGAIN;
    rc = wait_event_interruptible(d->wait, !READ_ONCE(d->online) || READ_ONCE(d->quarantined) ||
                                               atomic_read(&d->events) != f->seen);
    if (rc)
      return rc;
  }
  if (!READ_ONCE(d->online) || READ_ONCE(d->quarantined))
    return -ENODEV;
  mutex_lock(&d->lock);
  if (!d->online) {
    mutex_unlock(&d->lock);
    return -ENODEV;
  }
  event = (u32)atomic_read(&d->events) - f->seen;
  if (copy_to_user(buf, &event, 4)) {
    mutex_unlock(&d->lock);
    return -EFAULT;
  }
  f->seen += event;
  mutex_unlock(&d->lock);
  return 4;
}
static long ba_ioctl(struct file *file, unsigned int op, unsigned long arg) {
  struct ba_file *f = file->private_data;
  struct ba_device *d = f->d;
  void __user *user = (void __user *)arg;
  struct ba_v2_reg reg;
  struct ba_v2_words *words = 0;
  struct ba_v2_submit_chunk *chunk = 0;
  u32 value = 0, s;
  unsigned int i;
  long rc = 0;
  if (op == BA_V2_READ_WORDS || op == BA_V2_WRITE_WORDS) {
    words = memdup_user(user, sizeof(*words));
    if (IS_ERR(words))
      return PTR_ERR(words);
  }
  if (op == BA_V2_SUBMIT_CHUNK) {
    chunk = memdup_user(user, sizeof(*chunk));
    if (IS_ERR(chunk))
      return PTR_ERR(chunk);
  }
  mutex_lock(&d->lock);
  if (!d->online) {
    rc = -ENODEV;
    goto done;
  }
  if (d->quarantined) {
    rc = -EIO;
    goto done;
  }
  if (op == BA_DDR_INFO || op == BA_DDR_START || op == BA_DDR_FINISH ||
      op == BA_DDR_CANCEL || op == BA_DDR_PREPARE || op == BA_DDR_MAP_START ||
      op == BA_DDR_QUERY_SW_FEATURES) {
    rc = ddr_ioctl(d, op, user);
    goto done;
  }
  if (d->ddr_active) { rc = -EBUSY; goto done; }
  switch (op) {
  case BA_V2_QUERY_API:
    value = BA_V2_UAPI_VERSION;
    if (copy_to_user(user, &value, 4))
      rc = -EFAULT;
    break;
  case BA_V2_QUERY_FEATURES:
    value = BA_V2_FEATURE_SUBMIT_CHUNK |
            (fast_payload ? BA_V2_FEATURE_FAST_PAYLOAD : 0) |
            (measure_irq ? BA_V2_FEATURE_IRQ_SAMPLE : 0);
    if (copy_to_user(user, &value, 4))
      rc = -EFAULT;
    break;
  case BA_V2_IRQ_SAMPLE: {
    struct ba_v2_irq_sample sample;
    unsigned long flags;
    if (!measure_irq) {
      rc = -EOPNOTSUPP;
      break;
    }
    spin_lock_irqsave(&d->irq_lock, flags);
    sample = d->irq_sample;
    spin_unlock_irqrestore(&d->irq_lock, flags);
    sample.sampled_ns = ktime_get_ns();
    sample.status = reg_read(d, STATUS);
    sample.phase = reg_read(d, 0x2c);
    if (copy_to_user(user, &sample, sizeof(sample)))
      rc = -EFAULT;
    break;
  }
  case BA_V2_SCRATCH_TEST: {
    struct ba_v2_scratch test;
    if ((reg_read(d, STATUS) & 255) || (reg_read(d, 0x2c) & 16)) {
      rc = -EBUSY;
      break;
    }
    // Last input payload word, never output/control memory. Restore before return.
    test.original = readl(d->mailbox + 0xbfc);
    test.pattern = 0xa5c39e1b;
    writel(test.pattern, d->mailbox + 0xbfc);
    test.observed = readl(d->mailbox + 0xbfc);
    writel(test.original, d->mailbox + 0xbfc);
    test.restored = readl(d->mailbox + 0xbfc);
    if (test.observed != test.pattern || test.restored != test.original)
      rc = -EIO;
    else if (copy_to_user(user, &test, sizeof(test)))
      rc = -EFAULT;
    break;
  }
  case BA_V2_READ_REG:
    if (copy_from_user(&reg, user, sizeof(reg))) {
      rc = -EFAULT;
      break;
    }
    if ((reg.offset & 3) || reg.offset < 4 || reg.offset > 0x5c || reg.offset == 0x40) {
      rc = -EINVAL;
      break;
    }
    reg.value = reg_read(d, reg.offset);
    if (copy_to_user(user, &reg, sizeof(reg)))
      rc = -EFAULT;
    break;
  case BA_V2_READ_WORDS:
    if (!words->count || words->count > 256 || (words->offset & 3) || words->offset < 0xc00 ||
        words->offset > 0x1000 - 4 * words->count) {
      rc = -EINVAL;
      break;
    }
    if (!(reg_read(d, STATUS) & 8)) {
      rc = -EAGAIN;
      break;
    }
    for (i = 0; i < words->count; i++)
      words->data[i] = readl(d->mailbox + words->offset + 4 * i);
    if (copy_to_user(user, words, sizeof(*words)))
      rc = -EFAULT;
    break;
  case BA_V2_WRITE_WORDS:
    if (!words->count || words->count > 736 || (words->offset & 3) ||
        words->offset > 0xc00 - 4 * words->count) {
      rc = -EINVAL;
      break;
    }
    if (reg_read(d, STATUS) & (2 | 4 | 16 | 64)) {
      rc = -EBUSY;
      break;
    }
    rc = mailbox_write(d, words->offset, words->data, words->count);
    break;
  case BA_V2_SUBMIT_CHUNK: {
    const u32 *h = chunk->header;
    bool begin = h[2] == 1 || h[2] == 3;
    if (h[0] != 0x3241424c || h[1] != 0x00020000 || !h[3] ||
        h[2] < 1 || h[2] > 4 || h[5] > 736 ||
        (begin && (h[4] || h[5])) ||
        (!begin && (!h[4] || h[4] == 0xffffffffU || !h[5] ||
                    h[7] || h[8] || h[9] || h[10]))) {
      rc = -EINVAL;
      break;
    }
    for (i = 11; i < 32; ++i) {
      if (h[i]) {
        rc = -EINVAL;
        break;
      }
    }
    if (rc)
      break;
    s = reg_read(d, STATUS);
    if ((s & (2 | 4 | 16 | 64)) ||
        (!(s & 1) && (reg_read(d, 0x2c) & 16))) {
      rc = -EBUSY;
      break;
    }
    if (h[5]) {
      rc = mailbox_write(d, 0x80, chunk->payload, h[5]);
      if (rc)
        break;
    }
    rc = mailbox_write(d, 0, h, 32);
    if (rc)
      break;
    if (mailbox_publish_readback(d) != h[31]) {
      rc = -EIO;
      break;
    }
    write_command(d, 1);
    break;
  }
  case BA_V2_COMMAND:
    if (copy_from_user(&value, user, 4)) {
      rc = -EFAULT;
      break;
    }
    s = reg_read(d, STATUS);
    if ((value == 1 && !(s & (2 | 4 | 16 | 64)) && ((s & 1) || !(reg_read(d, 0x2c) & 16))) ||
        (value == 2 && (s & 1) && !(s & 64)) ||
        (value == 4 && !(s & 255) && !(reg_read(d, 0x2c) & 16)) || (value == 8 && (s & 4)) ||
        (value == 16 && (s & 16) && !(s & (2 | 8)) &&
         (reg_read(d, 0x48) != 0 || reg_read(d, 0x20) == reg_read(d, 0x24)))) {
      if (value == 1 && fast_payload)
        mailbox_publish_readback(d);
      write_command(d, value);
    } else
      rc = -EINVAL;
    break;
  case BA_V2_OUTPUT_ACK:
    if (copy_from_user(&value, user, 4)) {
      rc = -EFAULT;
      break;
    }
    if ((reg_read(d, STATUS) & (8 | 64)) != 8 || reg_read(d, 0x30) != value) {
      rc = -EINVAL;
      break;
    }
    wmb();
    writel(value, d->control + 0x40);
    readl(d->control + STATUS);
    break;
  case BA_V2_REARM:
    rearm(d);
    break;
  case BA_V2_RECOVER:
    if (!recover_locked(d))
      rc = -EIO;
    break;
  case BA_V2_ALLOC_TAG:
    if (d->tag == 0xffffffffU) {
      d->quarantined = true;
      wake_up_interruptible(&d->wait);
      rc = -EOVERFLOW;
      break;
    }
    value = ++d->tag;
    if (copy_to_user(user, &value, 4))
      rc = -EFAULT;
    break;
  default:
    rc = -ENOTTY;
  }
done:
  mutex_unlock(&d->lock);
  kfree(words);
  kfree(chunk);
  return rc;
}
static int ba_mmap(struct file *file, struct vm_area_struct *vma) {
  struct ba_file *f = file->private_data;
  struct ba_device *d = f->d;
  const unsigned long token = vma->vm_pgoff;
  const unsigned long bytes = vma->vm_end - vma->vm_start;
  u32 route, slot;
  size_t input_bytes, slot_bytes;
  void *cpu;
  dma_addr_t dma;
  int rc;
  if (!(vma->vm_flags & VM_SHARED) || !(vma->vm_flags & VM_WRITE)) return -EINVAL;
  if (token == BA_DDR_MMAP_SMALL0_PGOFF || token == BA_DDR_MMAP_SMALL1_PGOFF) {
    route = 1; slot = token - BA_DDR_MMAP_SMALL0_PGOFF;
    input_bytes = 1U << 20; slot_bytes = 2U << 20;
  } else if (token == BA_DDR_MMAP_GENERAL0_PGOFF || token == BA_DDR_MMAP_GENERAL1_PGOFF) {
    route = 2; slot = token - BA_DDR_MMAP_GENERAL0_PGOFF;
    input_bytes = 4U << 20; slot_bytes = 8U << 20;
  } else return -EINVAL;
  if (bytes != input_bytes) return -EINVAL;
  mutex_lock(&d->lock);
  if (!d->online || !d->ddr) rc = -ENODEV;
  else if (d->quarantined) rc = -EIO;
  else if (d->ddr_active && d->ddr_route == route && d->ddr_slot == slot) rc = -EBUSY;
  else {
    cpu = (char *)d->arena[route - 1] + slot_bytes * slot + 0x1000;
    dma = d->arena_dma[route - 1] + slot_bytes * slot + 0x1000;
    vma->vm_pgoff = 0;
    rc = dma_mmap_coherent(d->dev, vma, cpu, dma, input_bytes);
  }
  mutex_unlock(&d->lock);
  return rc;
}
#ifdef CONFIG_COMPAT
static long ba_compat_ioctl(struct file *file, unsigned int op, unsigned long arg) {
  return ba_ioctl(file, op, (unsigned long)compat_ptr(arg));
}
#endif
static const struct file_operations ba_fops = {.owner = THIS_MODULE,
                                               .open = ba_open,
                                               .release = ba_release,
                                               .read = ba_read,
                                               .poll = ba_poll,
                                               .mmap = ba_mmap,
                                               .unlocked_ioctl = ba_ioctl,
#ifdef CONFIG_COMPAT
                                               .compat_ioctl = ba_compat_ioctl,
#endif
                                               .llseek = no_llseek};
static int ba_probe(struct platform_device *pdev) {
  struct ba_device *d;
  struct resource *control, mailbox;
  struct device_node *peer_node;
  struct platform_device *peer;
  u32 id, abi, caps, latency;
  int rc;
  d = kzalloc(sizeof(*d), GFP_KERNEL);
  if (!d)
    return -ENOMEM;
  d->dev = get_device(&pdev->dev);
  mutex_init(&d->lock);
  kref_init(&d->refs);
  init_waitqueue_head(&d->wait);
  spin_lock_init(&d->irq_lock);
  atomic_set(&d->events, 0);
  control = platform_get_resource(pdev, IORESOURCE_MEM, 0);
  peer_node = of_parse_phandle(pdev->dev.of_node, "ba,mailbox", 0);
  if (!peer_node && mailbox_node && *mailbox_node)
    peer_node = of_find_node_by_path(mailbox_node);
  if (!peer_node) {
    dev_err(&pdev->dev, "Supply ba,mailbox or explicit mailbox_node; no guessed peer\n");
    rc = -EINVAL;
    goto fail;
  }
  if (!of_device_is_compatible(peer_node, "xlnx,axi-bram-ctrl-4.1") ||
      !of_device_is_available(peer_node)) {
    of_node_put(peer_node);
    rc = -ENODEV;
    goto fail;
  }
  peer = of_find_device_by_node(peer_node);
  if (!peer) {
    of_node_put(peer_node);
    rc = -EPROBE_DEFER;
    goto fail;
  }
  device_lock(&peer->dev);
  rc = peer->dev.driver ? -EBUSY : of_address_to_resource(peer_node, 0, &mailbox);
  device_unlock(&peer->dev);
  put_device(&peer->dev);
  if (rc) {
    of_node_put(peer_node);
    goto fail;
  }
  d->mailbox_clock = of_clk_get_by_name(peer_node, "s_axi_aclk");
  of_node_put(peer_node);
  if (IS_ERR(d->mailbox_clock)) {
    rc = PTR_ERR(d->mailbox_clock);
    d->mailbox_clock = NULL;
    goto fail;
  }
  if (!control || control->start != 0x80010000ULL || resource_size(control) != 0x10000 ||
      mailbox.start != 0x80000000ULL || resource_size(&mailbox) != 0x1000) {
    rc = -EINVAL;
    goto fail;
  }
  d->control = devm_ioremap_resource(&pdev->dev, control);
  if (IS_ERR(d->control)) {
    rc = PTR_ERR(d->control);
    goto fail;
  }
  d->mailbox = devm_ioremap_resource(&pdev->dev, &mailbox);
  if (IS_ERR(d->mailbox)) {
    rc = PTR_ERR(d->mailbox);
    goto fail;
  }
  d->irq = platform_get_irq(pdev, 0);
  if (d->irq < 0) {
    rc = d->irq;
    goto fail;
  }
  if (irq_get_trigger_type(d->irq) != IRQ_TYPE_LEVEL_HIGH) {
    rc = -EINVAL;
    goto fail;
  }
  // A real DT clock provider is required; no guessed PS clock register writes.
  d->clock = devm_clk_get(&pdev->dev, "s00_axi_aclk");
  if (IS_ERR(d->clock)) {
    rc = PTR_ERR(d->clock);
    goto fail;
  }
  rc = clk_prepare_enable(d->clock);
  if (rc)
    goto fail;
  d->clock_enabled = true;
  rc = clk_prepare_enable(d->mailbox_clock);
  if (rc)
    goto fail;
  d->mailbox_clock_enabled = true;
  // Reset routing and loaded PL must be verified BEFORE binding this driver.
  id = reg_read(d, 8);
  abi = reg_read(d, 12);
  caps = reg_read(d, 0x58);
  latency = reg_read(d, 0x5c);
  dev_info(&pdev->dev, "ID=%08x ABI=%08x capacities=%08x latency=%u\n", id, abi, caps, latency);
  if (id != 0x3241424d || abi != 0x00020001 || caps != ((736U << 16) | 240U) || latency != 1) {
    rc = -ENODEV;
    goto fail;
  }
  /* Only trusted new DT matches authorize touching the extension window. */
  d->candidate = of_device_is_compatible(pdev->dev.of_node, "xlnx,ba-v3-ddr-mailbox-7.0") ? 7 :
                 of_device_is_compatible(pdev->dev.of_node, "xlnx,ba-v3-ddr-mailbox-6.0") ? 6 : 0;
  if (d->candidate) {
    if (of_property_read_bool(pdev->dev.of_node, "dma-coherent") ||
        reg_read(d, 0x100) != 0x36414244 || reg_read(d, 0x104) != 0x10000 ||
        reg_read(d, 0x108) != 15 || (reg_read(d, 0x10c) & 0xf1) || reg_read(d, 0x168) != 0) {
      rc = -ENODEV; goto fail;
    }
    rc = dma_set_mask_and_coherent(d->dev, DMA_BIT_MASK(40));
    if (rc) goto fail;
    d->ddr = true;
    d->arena[0] = dma_alloc_coherent(d->dev, 4U << 20, &d->arena_dma[0], GFP_KERNEL);
    d->arena[1] = dma_alloc_coherent(d->dev, 16U << 20, &d->arena_dma[1], GFP_KERNEL);
    if (!d->arena[0] || !d->arena[1]) { rc = -ENOMEM; goto fail; }
    if (((u64)d->arena_dma[0] & 63) || ((u64)d->arena_dma[1] & 63) ||
        (u64)d->arena_dma[0] + (4U << 20) > (1ULL << 40) ||
        (u64)d->arena_dma[1] + (16U << 20) > (1ULL << 40) ||
        !((u64)d->arena_dma[0] + (4U << 20) <= (u64)d->arena_dma[1] ||
          (u64)d->arena_dma[1] + (16U << 20) <= (u64)d->arena_dma[0])) {
      rc = -ERANGE; goto fail;
    }
    dev_info(d->dev, "candidate%u DDR v1 cap=0xf mask40 SMALL=%pad/4MiB GENERAL=%pad/16MiB HP0 noncoherent\n",
             d->candidate, &d->arena_dma[0], &d->arena_dma[1]);
  }
  get_random_bytes(&d->tag, 4);
  d->tag &= 0x3fffffffU;
  d->online = true;
  rc = request_irq(d->irq, ba_irq, 0, "ba_v2", d);
  if (rc)
    goto fail;
  d->misc.minor = MISC_DYNAMIC_MINOR;
  d->misc.name = "ba_v2";
  d->misc.fops = &ba_fops;
  d->misc.parent = &pdev->dev;
  d->misc.mode = 0600;
  rc = misc_register(&d->misc);
  if (rc) {
    free_irq(d->irq, d);
    goto fail;
  }
  platform_set_drvdata(pdev, d);
  dev_info(&pdev->dev, "BA v2 registered; Linux IRQ %d from DT (not BSP ID)\n", d->irq);
  dev_info(&pdev->dev, "combined submit available; fast_payload=%u (default off)\n", fast_payload);
  dev_info(&pdev->dev, "IRQ diagnostic timestamps measure_irq=%u (default off)\n", measure_irq);
  return 0;
fail:
  if (d->mailbox_clock_enabled)
    clk_disable_unprepare(d->mailbox_clock);
  if (d->mailbox_clock)
    clk_put(d->mailbox_clock);
  if (d->clock_enabled)
    clk_disable_unprepare(d->clock);
  kref_put(&d->refs, drop_device);
  return rc;
}
static int ba_remove(struct platform_device *pdev) {
  struct ba_device *d = platform_get_drvdata(pdev);
  misc_deregister(&d->misc);
  mutex_lock(&d->lock);
  if (d->owner)
    recover_locked(d);
  WRITE_ONCE(d->online, false);
  mutex_unlock(&d->lock);
  free_irq(d->irq, d);
  clk_disable_unprepare(d->mailbox_clock);
  clk_put(d->mailbox_clock);
  clk_disable_unprepare(d->clock);
  wake_up_interruptible(&d->wait);
  kref_put(&d->refs, drop_device);
  return 0;
}
// v3 candidate004 retains the v2 register/mailbox ABI; probe still validates it.
static const struct of_device_id ba_of_match[] = {
    {.compatible = "xlnx,ba-v3-ddr-mailbox-7.0"},
    {.compatible = "xlnx,ba-v3-ddr-mailbox-6.0"},
    {.compatible = "xlnx,ba-v2-axi-bram-mailbox-2.0"},
    {.compatible = "xlnx,ba-v3-axi-bram-mailbox-3.0"},
    {}};
MODULE_DEVICE_TABLE(of, ba_of_match);
static struct platform_driver ba_driver = {
    .probe = ba_probe,
    .remove = ba_remove,
    .driver = {.name = "ba_v2", .of_match_table = ba_of_match, .suppress_bind_attrs = true}};
module_platform_driver(ba_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Exclusive BA legacy and candidate006/007 DMA transport");
