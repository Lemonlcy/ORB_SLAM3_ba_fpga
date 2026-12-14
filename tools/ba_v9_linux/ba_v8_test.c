/* SPDX-License-Identifier: GPL-2.0 */
/* V9 single-slot zero-copy fixture runner and queue reset utility. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "ba_v8.h"
#include "ba_v9_fixture_io.h"

_Static_assert(sizeof(struct ba_v8_descriptor) == 256, "descriptor ABI");
_Static_assert(sizeof(struct ba_v8_completion) == 256, "completion ABI");

static const char *const perf_name[BA_V8_PERF_COUNT] = {
	"frontend", "pose", "back", "backend",
	"load", "cholesky", "triangular", "xp"
};

static void show_info(const struct ba_v8_info *i)
{
	printf("uapi=%u features=0x%x site=%u mmap_token=%u\n",
	       i->uapi_version, i->features, i->site_id, i->input_mmap_pgoff);
	printf("id=0x%08x abi=0x%08x generation=%u state=0x%x last=0x%x\n",
	       i->id, i->abi, i->generation, i->state, i->last_error);
	printf("cmd=%u/%u cpl=%u/%u fatal=0x%x/0x%x epoch=%u irq=%u\n",
	       i->cmd_prod, i->cmd_cons, i->cpl_prod, i->cpl_cons,
	       i->first_fatal, i->live_fatal, i->live_epoch, i->irq);
	printf("arena=0x%llx/0x%x caps in=0x%x out=0x%x ws=0x%x scr=0x%x max_inflight=%u\n",
	       (unsigned long long)i->arena_dma, i->arena_size,
	       i->input_capacity, i->output_capacity,
	       i->workspace_capacity, i->scratch_capacity, i->max_inflight);
}

static int get_info(int fd, struct ba_v8_info *info)
{
	if (ioctl(fd, BA_V8_IOC_INFO, info)) {
		perror("BA_V8_IOC_INFO");
		return -1;
	}
	if (info->uapi_version != BA_V8_UAPI_VERSION ||
	    info->id != BA_V8_HW_ID || info->abi != BA_V8_HW_ABI ||
	    info->generation != BA_V8_HW_GENERATION ||
	    info->arena_size != BA_V8_ARENA_BYTES ||
	    !(info->features & BA_V8_FEATURE_MAPPED_INPUT)) {
		fprintf(stderr, "driver/hardware identity mismatch\n");
		return -1;
	}
	return 0;
}

static int load_gold(const char *path, uint32_t **words, size_t *count)
{
	FILE *f = fopen(path, "r");
	uint32_t *v;
	size_t cap = BA_V8_OUTPUT_BYTES / 4;
	size_t n = 0;

	if (!f)
		return -1;
	v = calloc(cap, sizeof(*v));
	if (!v) {
		fclose(f);
		return -1;
	}
	while (n < cap && fscanf(f, "%x", &v[n]) == 1)
		n++;
	fclose(f);
	if (!n) {
		free(v);
		return -1;
	}
	*words = v;
	*count = n;
	return 0;
}

static int compare_words(const uint32_t *out, const uint32_t *gold, size_t n)
{
	size_t i;
	unsigned exact = 0, nonfinite = 0, composite_fail = 0;
	float max_abs = 0.0f, max_rel = 0.0f;

	for (i = 0; i < n; ++i) {
		float a, g, absd, rel, denom;

		memcpy(&a, &out[i], 4);
		memcpy(&g, &gold[i], 4);
		if (!isfinite(a))
			nonfinite++;
		if (out[i] == gold[i])
			exact++;
		absd = fabsf(a - g);
		denom = fmaxf(fabsf(g), 1e-12f);
		rel = absd / denom;
		if (!(absd <= 1e-8f || rel <= 0.01f))
			composite_fail++;
		if (absd > max_abs)
			max_abs = absd;
		if (rel > max_rel)
			max_rel = rel;
	}
	printf("words=%zu exact=%u mismatch=%zu nonfinite=%u composite_fail=%u max_abs=%.9g max_rel=%.9g\n",
	       n, exact, n - exact, nonfinite, composite_fail, max_abs, max_rel);
	return nonfinite || composite_fail;
}

int main(int argc, char **argv)
{
	struct ba_v8_info info;
	struct ba_v8_submit job;
	uint32_t *gold = NULL;
	uint32_t *output = NULL;
	void *input = MAP_FAILED;
	void *payload_copy = NULL;
	size_t gold_words = 0;
	long payload_bytes;
	unsigned expect_status = 0, expect_error = 0, repeat = 1;
	unsigned workspace_override = 0;
	unsigned expect_errno = 0;
	const char *guard = "user";
	const char *input_mode = "mmap";
	long page_size;
	int fd = -1;
	int rc = 1;
	unsigned run, i;

	if (argc < 2) {
		fprintf(stderr, "usage: %s info | reset | run PAYLOAD GOLD M N E U [status error workspace repeat errno guard input_mode]\n", argv[0]);
		return 2;
	}
	fd = open("/dev/ba_v8_0", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror("open /dev/ba_v8_0");
		return 2;
	}
	if (get_info(fd, &info))
		goto out;
	show_info(&info);
	if (!strcmp(argv[1], "info")) {
		printf("V9_INFO_RESULT=PASS\n");
		rc = 0;
		goto out;
	}
	if (!strcmp(argv[1], "reset")) {
		if (ioctl(fd, BA_V8_IOC_SOFT_RESET)) {
			perror("BA_V8_IOC_SOFT_RESET");
			goto out;
		}
		if (get_info(fd, &info))
			goto out;
		show_info(&info);
		rc = info.state == 3 && !info.first_fatal && !info.live_fatal ? 0 : 1;
		printf("V9_RESET_RESULT=%s\n", rc ? "FAIL" : "PASS");
		goto out;
	}
	if (strcmp(argv[1], "run") || argc < 8 || argc > 15) {
		fprintf(stderr, "usage: %s run PAYLOAD GOLD M N E U [status error workspace repeat errno guard input_mode]\n", argv[0]);
		rc = 2;
		goto out;
	}
	if (argc >= 9) expect_status = strtoul(argv[8], NULL, 0);
	if (argc >= 10) expect_error = strtoul(argv[9], NULL, 0);
	if (argc >= 11) workspace_override = strtoul(argv[10], NULL, 0);
	if (argc >= 12) repeat = strtoul(argv[11], NULL, 0);
	if (argc >= 13) expect_errno = strtoul(argv[12], NULL, 0);
	if (argc >= 14) guard = argv[13];
	if (argc >= 15) input_mode = argv[14];
	if (strcmp(guard, "user") && strcmp(guard, "driver")) {
		fprintf(stderr, "guard must be user or driver\n");
		goto out;
	}
	if (strcmp(input_mode, "mmap") && strcmp(input_mode, "copy")) {
		fprintf(stderr, "input_mode must be mmap or copy\n");
		goto out;
	}
	if (!repeat)
		repeat = 1;

	page_size = sysconf(_SC_PAGESIZE);
	if (!strcmp(input_mode, "mmap")) {
		input = mmap(NULL, info.input_capacity, PROT_READ | PROT_WRITE,
			     MAP_SHARED, fd,
			     (off_t)info.input_mmap_pgoff * page_size);
		if (input == MAP_FAILED) {
			perror("mmap input");
			goto out;
		}
	} else {
		payload_copy = malloc(info.input_capacity);
		if (!payload_copy)
			goto out;
		input = payload_copy;
	}
	payload_bytes = ba_v9_load_binary(argv[2], input, info.input_capacity);
	if (payload_bytes <= 0) {
		fprintf(stderr, "invalid payload bytes=%ld\n", payload_bytes);
		goto out;
	}
	if (load_gold(argv[3], &gold, &gold_words)) {
		fprintf(stderr, "gold load failed\n");
		goto out;
	}
	output = calloc(info.output_capacity / 4, sizeof(*output));
	if (!output)
		goto out;

	memset(&job, 0, sizeof(job));
	job.M = strtoul(argv[4], NULL, 0);
	job.N = strtoul(argv[5], NULL, 0);
	job.E = strtoul(argv[6], NULL, 0);
	job.U = strtoul(argv[7], NULL, 0);
	job.payload_bytes = payload_bytes;
	job.payload_user = (uint64_t)(uintptr_t)payload_copy;
	job.output_user = (uint64_t)(uintptr_t)output;
	job.workspace_bytes = workspace_override;
	job.timeout_ms = 30000;
	job.flags = !strcmp(input_mode, "mmap") ?
		BA_V8_SUBMIT_F_MAPPED_INPUT : 0;
	if ((!ba_v9_request_shape_valid(job.M, job.N, job.E, job.U,
					job.payload_bytes) ||
	     !ba_v9_default_capacity_fits(job.M, job.N) ||
	    (job.workspace_bytes &&
	     (job.workspace_bytes < ba_v9_workspace_bytes(job.M) ||
	      job.workspace_bytes > BA_V9_SLOT_WORKSPACE_CAPACITY))) &&
	    !strcmp(guard, "user")) {
		if (expect_errno == EINVAL) {
			printf("USER_CAPACITY_REJECT_PASS errno=%u (%s)\n",
			       EINVAL, strerror(EINVAL));
			rc = 0;
			goto verify_info;
		}
		fprintf(stderr, "request fails V9 shape/capacity preflight\n");
		goto out;
	}

	printf("required output=%llu dma_output=%llu workspace=%llu scratch=%llu\n",
	       (unsigned long long)ba_v9_output_bytes(job.M, job.N),
	       (unsigned long long)ba_v9_output_dma_bytes(job.M, job.N),
	       (unsigned long long)ba_v9_workspace_bytes(job.M),
	       (unsigned long long)ba_v9_scratch_bytes(job.N));
	for (run = 0; run < repeat; ++run) {
		if (ioctl(fd, BA_V8_IOC_SUBMIT, &job)) {
			if (expect_errno && errno == (int)expect_errno) {
				printf("DRIVER_REJECT_PASS errno=%u (%s)\n",
				       expect_errno, strerror(expect_errno));
				rc = 0;
				goto verify_info;
			}
			perror("BA_V8_IOC_SUBMIT");
			goto out;
		}
		if (expect_errno) {
			fprintf(stderr, "expected errno=%u but submit succeeded\n",
				expect_errno);
			goto out;
		}
		printf("run=%u status=%u error=%u stage=%u bytes=%u clock=%u overflow=0x%x\n",
		       run, job.cpl_status, job.cpl_error, job.cpl_stage,
		       job.cpl_output_bytes, job.clock_config_id, job.perf_overflow);
		for (i = 0; i < BA_V8_PERF_COUNT; ++i)
			printf("perf_%s=%llu cycles (%.3f us at 100MHz)\n",
			       perf_name[i], (unsigned long long)job.perf_cycles[i],
			       job.perf_cycles[i] / 100.0);
		if (job.cpl_status != expect_status || job.cpl_error != expect_error) {
			fprintf(stderr, "unexpected terminal %u/%u expected %u/%u\n",
				job.cpl_status, job.cpl_error,
				expect_status, expect_error);
			goto out;
		}
		if (expect_status == BA_V8_TERM_SUCCESS) {
			if (job.cpl_output_bytes != gold_words * 4 ||
			    compare_words(output, gold, gold_words))
				goto out;
		} else if (job.cpl_output_bytes) {
			fprintf(stderr, "failed completion returned output bytes\n");
			goto out;
		}
	}
	verify_info:
	if (get_info(fd, &info))
		goto out;
	show_info(&info);
	rc = info.first_fatal || info.live_fatal ? 1 : 0;
	printf("V9_SINGLE_RESULT=%s\n", rc ? "FAIL" : "PASS");
out:
	if (input != MAP_FAILED && input != payload_copy)
		munmap(input, info.input_capacity);
	free(payload_copy);
	free(output);
	free(gold);
	if (fd >= 0)
		close(fd);
	return rc;
}
