/* Included by ba_v2_platform.c after rearm(). All operations hold d->lock.
 * Coherent DMA via noncoherent HP0; never mark the DT dma-coherent.
 * Active module reference is retained through terminal ACK, including quarantine.
 */
static bool ddr_busy(struct ba_device *d) {
  return d->ddr && (reg_read(d, 0x10c) & 0xf1);
}
static void ddr_pair(struct ba_device *d, u32 off, u64 value) {
  writel(lower_32_bits(value), d->control + off);
  writel(upper_32_bits(value), d->control + off + 4);
}
static u64 ddr_counter(struct ba_device *d, u32 off) {
  /* Counters frozen at terminal until ACK. */
  return reg_read(d, off) | ((u64)reg_read(d, off + 4) << 32);
}
static void ddr_mask_and_sync(struct ba_device *d) {
  unsigned long flags;
  spin_lock_irqsave(&d->irq_lock, flags);
  if (!d->masked) { disable_irq_nosync(d->irq); d->masked = true; }
  spin_unlock_irqrestore(&d->irq_lock, flags);
  synchronize_irq(d->irq);
}
static void ddr_ack(struct ba_device *d) {
  ddr_mask_and_sync(d);
  writel(d->ddr_generation, d->control + 0x154);
  writel(d->ddr_job, d->control + 0x158);
  readl(d->control + 0x10c);
  d->ddr_active = false;
  rearm(d);
  module_put(THIS_MODULE);
}
static bool ddr_recover(struct ba_device *d) {
  unsigned long end;
  if (!d->ddr_active)
    return !ddr_busy(d);
  if (!(reg_read(d, 0x10c) & 1)) {
    writel(1, d->control + 0x14c);
    readl(d->control + 0x10c);
  }
  end = jiffies + msecs_to_jiffies(2000);
  do {
    if (reg_read(d, 0x10c) & 1) {
      if (reg_read(d, 0x110) != d->ddr_job ||
          reg_read(d, 0x114) != d->ddr_generation)
        break;
      dma_rmb();
      ddr_ack(d);
      return true;
    }
    usleep_range(1000, 2000);
  } while (time_before(jiffies, end));
  d->quarantined = true;
  dev_crit(d->dev, "DDR DRAIN incomplete: retaining DMA arenas and module reference; do not reset/reuse\n");
  return false;
}
static long ddr_ioctl(struct ba_device *d, unsigned int op, void __user *user) {
  u32 i;
  if (!d->ddr)
    return -EOPNOTSUPP;
  if (op == BA_DDR_INFO) {
    struct ba_ddr_info a = {BA_DDR_UAPI_VERSION, 0x36414244, 0x10000, 15,
                            4U << 20, 16U << 20, 40, d->candidate};
    return copy_to_user(user, &a, sizeof(a)) ? -EFAULT : 0;
  }
  if (op == BA_DDR_QUERY_SW_FEATURES) {
    u32 features = BA_DDR_SW_MAPPED_INPUT;
    return copy_to_user(user, &features, sizeof(features)) ? -EFAULT : 0;
  }
  if (op == BA_DDR_CANCEL) {
    if (!d->ddr_active || (reg_read(d, 0x10c) & 1))
      return -EINVAL;
    writel(1, d->control + 0x14c);
    readl(d->control + 0x10c);
    return 0; /* Terminal/drain still owns the slot. */
  }
  if (op == BA_DDR_START || op == BA_DDR_PREPARE || op == BA_DDR_MAP_START) {
    struct ba_ddr_start a;
    u32 route, index, out_bytes, sum = 0;
    u64 expected, base, input, output, slot_bytes;
    __le32 *desc;
    char *slot;
    u64 begin, copy_ns;
    bool mapped;
    if (copy_from_user(&a, user, sizeof(a)))
      return -EFAULT;
    mapped = op == BA_DDR_MAP_START;
    if ((op == BA_DDR_START || mapped) &&
        (d->ddr_active || ddr_busy(d) || (reg_read(d, STATUS) & 255)))
      return -EBUSY;
    route = a.route ? a.route : (a.m == 2 ? 1 : 2);
    if (route < 1 || route > 2 || a.slot > 1 || a.flags > 1 || a.reserved ||
        !a.m || a.m > 64 || a.n > 4096 || a.e > 32768 || a.e > a.m * a.n ||
        a.u > a.m * (a.m + 1) / 2 || (route == 1 && a.m != 2) ||
        !a.timeout_ms || a.timeout_ms > 600000)
      return -EINVAL;
    expected = 4ULL * (40ULL * a.u + 9ULL * a.m + 16ULL * a.n + 19ULL * a.e + 2);
    if (expected != a.input_bytes ||
        a.input_bytes > (route == 1 ? 1U << 20 : 4U << 20))
      return -EMSGSIZE;
    index = route - 1;
    if (d->generations[index][a.slot] == U32_MAX || d->tag == U32_MAX)
      return -EOVERFLOW;
    slot_bytes = route == 1 ? 2U << 20 : 8U << 20;
    slot = (char *)d->arena[index] + slot_bytes * a.slot;
    base = (u64)d->arena_dma[index] + slot_bytes * a.slot;
    input = base + 0x1000;
    output = base + (route == 1 ? 0x101000 : 0x401000);
    if (d->ddr_active && d->ddr_route == route && d->ddr_slot == a.slot)
      return -EBUSY;
    a.route = route;
    if (mapped && a.input)
      return -EINVAL;
    if (!mapped && !a.input) {
      struct ba_ddr_start saved = d->prepared[index][a.slot];
      saved.input = 0;
      if (op != BA_DDR_START || !d->prepared_valid[index][a.slot] ||
          memcmp(&saved, &a, sizeof(a))) return -ESTALE;
      d->ddr_input_ns = d->prepared_copy_ns[index][a.slot];
      goto activate;
    }
    d->prepared_valid[index][a.slot] = false;
    begin = ktime_get_ns();
    if (!mapped && copy_from_user(slot + 0x1000, u64_to_user_ptr(a.input), a.input_bytes))
        return -EFAULT;
    memset(slot + 0x1000 + a.input_bytes, 0, ALIGN(a.input_bytes, 8) - a.input_bytes);
    copy_ns = mapped ? 0 : ktime_get_ns() - begin;
    a.route = route;
    a.job = ++d->tag;
    a.generation = ++d->generations[index][a.slot];
    desc = (__le32 *)slot;
    memset(desc, 0, 256);
    desc[0] = cpu_to_le32(0x36414244); desc[1] = cpu_to_le32(0x10000);
    desc[2] = cpu_to_le32(256);
    desc[4] = cpu_to_le32(a.job); desc[5] = cpu_to_le32(a.generation);
    desc[6] = cpu_to_le32(route); desc[7] = cpu_to_le32(a.slot);
    desc[8] = cpu_to_le32(a.m); desc[9] = cpu_to_le32(a.n);
    desc[10] = cpu_to_le32(a.e); desc[11] = cpu_to_le32(a.u);
    desc[12] = cpu_to_le32(lower_32_bits(input)); desc[13] = cpu_to_le32(upper_32_bits(input));
    desc[14] = cpu_to_le32(a.input_bytes);
    out_bytes = ALIGN(4 * (6 * a.m + 3 * a.n), 8);
    desc[15] = cpu_to_le32(out_bytes);
    desc[16] = cpu_to_le32(lower_32_bits(output)); desc[17] = cpu_to_le32(upper_32_bits(output));
    desc[20] = cpu_to_le32(1);
    desc[21] = cpu_to_le32(lower_32_bits((u64)a.timeout_ms * 100000));
    desc[22] = cpu_to_le32(upper_32_bits((u64)a.timeout_ms * 100000));
    desc[23] = cpu_to_le32(a.flags);
    for (i = 0; i < 64; ++i) sum += le32_to_cpu(desc[i]);
    desc[3] = cpu_to_le32(0U - sum);
    /* Publish user identity BEFORE starting: a bad user pointer never hides a submitted job. */
    if (copy_to_user(user, &a, sizeof(a)))
      return -EFAULT;
    d->prepared[index][a.slot] = a;
    d->prepared_copy_ns[index][a.slot] = copy_ns;
    d->prepared_valid[index][a.slot] = true;
    if (op == BA_DDR_PREPARE) return 0;
activate:
    d->ddr_input_ns = d->prepared_copy_ns[index][a.slot];
    if (!try_module_get(THIS_MODULE))
      return -ENODEV;
    d->prepared_valid[index][a.slot] = false;
    d->ddr_job = a.job; d->ddr_generation = a.generation;
    d->ddr_route = route; d->ddr_slot = a.slot;
    d->ddr_words = 6 * a.m + 3 * a.n;
    d->ddr_active = true;
    ddr_pair(d, 0x120, d->arena_dma[0]);
    ddr_pair(d, 0x128, (u64)d->arena_dma[0] + (4U << 20));
    ddr_pair(d, 0x130, d->arena_dma[1]);
    ddr_pair(d, 0x138, (u64)d->arena_dma[1] + (16U << 20));
    ddr_pair(d, 0x140, base);
    writel(route, d->control + 0x160); writel(a.slot, d->control + 0x164);
    writel(a.generation, d->control + 0x168); writel(a.job, d->control + 0x16c);
    /* dma_alloc_coherent handles cache attributes; ordering still required on HP0. */
    dma_wmb();
    d->irq_sample.irq_entry_ns = 0; d->irq_end_ns = 0;
    d->ddr_doorbell_ns = ktime_get_ns();
    writel(1, d->control + 0x148);
    readl(d->control + 0x10c);
    return 0;
  }
  if (op == BA_DDR_FINISH) {
    struct ba_ddr_finish a;
    __le32 *out;
    u32 sum = 0;
    unsigned long irqflags;
    bool valid = true;
    if (copy_from_user(&a, user, sizeof(a))) return -EFAULT;
    if (!d->ddr_active) return -ENOENT;
    if (a.job != d->ddr_job || a.generation != d->ddr_generation ||
        a.route != d->ddr_route || a.slot != d->ddr_slot) return -ESTALE;
    if (a.reserved || a.output_bytes < d->ddr_words * 4 || !a.output) return -EINVAL;
    if (!(reg_read(d, 0x10c) & 1)) return -EAGAIN;
    if (reg_read(d, 0x110) != a.job || reg_read(d, 0x114) != a.generation) {
      d->quarantined = true;
      return -ESTALE; /* Do not ACK or free somebody else's terminal. */
    }
    ddr_mask_and_sync(d);
    dma_rmb();
    a.status = reg_read(d, 0x118); a.location = reg_read(d, 0x11c);
    a.words = reg_read(d, 0x170); a.checksum = reg_read(d, 0x174);
    for (i = 0; i < 11; ++i) a.counters[i] = ddr_counter(d, 0x200 + 8 * i);
    a.input_copy_ns = d->ddr_input_ns; a.doorbell_ns = d->ddr_doorbell_ns;
    spin_lock_irqsave(&d->irq_lock, irqflags);
    a.irq_entry_ns = d->irq_sample.irq_entry_ns;
    a.irq_end_ns = d->irq_end_ns;
    spin_unlock_irqrestore(&d->irq_lock, irqflags);
    out = (__le32 *)((char *)d->arena[a.route - 1] +
          (a.route == 1 ? 2U << 20 : 8U << 20) * a.slot +
          (a.route == 1 ? 0x101000 : 0x401000));
    if (!a.status) {
      if (a.words != d->ddr_words) valid = false;
      for (i = 0; i < d->ddr_words; ++i) {
        u32 bits = le32_to_cpu(out[i]);
        sum += bits;
        if ((bits & 0x7f800000U) == 0x7f800000U) valid = false;
      }
      if (sum != a.checksum) valid = false;
      if (!valid) { a.status = 0x100; a.location = 1; }
    }
    /* Safe terminal has drained AXI; keep ownership on user-copy failure to permit retry. */
    if (!a.status && copy_to_user(u64_to_user_ptr(a.output), out, d->ddr_words * 4))
      return -EFAULT;
    a.finish_ns = ktime_get_ns();
    if (copy_to_user(user, &a, sizeof(a))) return -EFAULT;
    ddr_ack(d);
    return 0; /* hardware errors are explicit a.status, never a candidate success */
  }
  return -ENOTTY;
}
