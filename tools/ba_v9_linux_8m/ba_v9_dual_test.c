/* SPDX-License-Identifier: GPL-2.0 */
/* Submit distinct A/B fixtures through both mmap input slots concurrently. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "ba_v8.h"
#include "ba_v9_fixture_io.h"

struct worker {
	int fd;
	struct ba_v8_info info;
	struct ba_v8_submit job;
	uint32_t *output;
	pthread_barrier_t *barrier;
	int rc;
};

static void *submit_one(void *arg)
{
	struct worker *w = arg;

	pthread_barrier_wait(w->barrier);
	w->rc = ioctl(w->fd, BA_V8_IOC_SUBMIT, &w->job);
	if (w->rc)
		w->rc = -errno;
	return NULL;
}

static int load_gold(const char *path, uint32_t **out, size_t *count)
{
	FILE *f = fopen(path, "r");
	uint32_t *v = calloc(BA_V8_OUTPUT_BYTES / 4, sizeof(*v));
	size_t n = 0;

	if (!f || !v) {
		if (f) fclose(f);
		free(v);
		return -1;
	}
	while (n < BA_V8_OUTPUT_BYTES / 4 && fscanf(f, "%x", &v[n]) == 1)
		n++;
	fclose(f);
	if (!n) {
		free(v);
		return -1;
	}
	*out = v;
	*count = n;
	return 0;
}

static int composite_ok(const uint32_t *actual, const uint32_t *gold, size_t n)
{
	size_t i;
	unsigned bad = 0, nonfinite = 0;

	for (i = 0; i < n; ++i) {
		float a, g, absd, rel;

		memcpy(&a, &actual[i], 4);
		memcpy(&g, &gold[i], 4);
		if (!isfinite(a))
			nonfinite++;
		absd = fabsf(a - g);
		rel = absd / fmaxf(fabsf(g), 1e-12f);
		if (!(absd <= 1e-8f || rel <= 0.01f))
			bad++;
	}
	printf("composite_bad=%u nonfinite=%u words=%zu\n", bad, nonfinite, n);
	return !bad && !nonfinite;
}

int main(int argc, char **argv)
{
	struct worker w[2];
	void *input[2] = { MAP_FAILED, MAP_FAILED };
	uint32_t *gold[2] = { NULL, NULL };
	size_t gold_words[2] = { 0, 0 };
	const char *payload_path[2];
	const char *gold_path[2];
	pthread_t thread[2];
	pthread_barrier_t barrier;
	long bytes[2];
	long page_size = sysconf(_SC_PAGESIZE);
	unsigned repeat = 1, run;
	int i, rc = 1;

	if (argc < 9 || argc > 10) {
		fprintf(stderr, "usage: %s PAYLOAD_A GOLD_A PAYLOAD_B GOLD_B M N E U [repeat]\n", argv[0]);
		return 2;
	}
	payload_path[0] = argv[1];
	gold_path[0] = argv[2];
	payload_path[1] = argv[3];
	gold_path[1] = argv[4];
	if (argc == 10)
		repeat = strtoul(argv[9], NULL, 0);
	if (!repeat)
		return 2;
	memset(w, 0, sizeof(w));
	for (i = 0; i < 2; ++i) {
		w[i].fd = -1;
		if (load_gold(gold_path[i], &gold[i], &gold_words[i]))
			goto out;
	}
	for (i = 0; i < 2; ++i) {
		w[i].fd = open("/dev/ba_v8_0", O_RDWR | O_CLOEXEC);
		if (w[i].fd < 0 || ioctl(w[i].fd, BA_V8_IOC_INFO, &w[i].info)) {
			perror("open/info");
			goto out;
		}
		if (w[i].info.uapi_version != BA_V8_UAPI_VERSION ||
		    w[i].info.site_id > 1)
			goto out;
		input[i] = mmap(NULL, w[i].info.input_capacity,
				PROT_READ | PROT_WRITE, MAP_SHARED, w[i].fd,
				(off_t)w[i].info.input_mmap_pgoff * page_size);
		if (input[i] == MAP_FAILED) {
			perror("mmap");
			goto out;
		}
		bytes[i] = ba_v9_load_binary(payload_path[i], input[i],
					      w[i].info.input_capacity);
		if (bytes[i] <= 0)
			goto out;
		w[i].output = calloc(w[i].info.output_capacity / 4, sizeof(uint32_t));
		if (!w[i].output)
			goto out;
		w[i].job.M = strtoul(argv[5], NULL, 0);
		w[i].job.N = strtoul(argv[6], NULL, 0);
		w[i].job.E = strtoul(argv[7], NULL, 0);
		w[i].job.U = strtoul(argv[8], NULL, 0);
		w[i].job.payload_bytes = bytes[i];
		w[i].job.output_user = (uint64_t)(uintptr_t)w[i].output;
		w[i].job.flags = BA_V8_SUBMIT_F_MAPPED_INPUT;
		w[i].job.timeout_ms = 30000;
		w[i].job.job_tag = 0x0900a000U + (unsigned)i;
		if (!ba_v9_request_shape_valid(w[i].job.M, w[i].job.N,
					       w[i].job.E, w[i].job.U,
					       w[i].job.payload_bytes) ||
		    !ba_v9_default_capacity_fits(w[i].job.M, w[i].job.N)) {
			fprintf(stderr, "fixture exceeds current slot capacity\n");
			goto out;
		}
	}
	if (w[0].info.site_id == w[1].info.site_id) {
		fprintf(stderr, "driver assigned duplicate sites\n");
		goto out;
	}

	for (run = 0; run < repeat; ++run) {
		struct ba_v8_info before, after;

		if (ioctl(w[0].fd, BA_V8_IOC_SOFT_RESET) ||
		    ioctl(w[0].fd, BA_V8_IOC_INFO, &before)) {
			perror("reset/info before dual round");
			goto out;
		}
		pthread_barrier_init(&barrier, NULL, 3);
		for (i = 0; i < 2; ++i) {
			w[i].barrier = &barrier;
			w[i].rc = 0;
			if (pthread_create(&thread[i], NULL, submit_one, &w[i]))
				goto out;
		}
		pthread_barrier_wait(&barrier);
		for (i = 0; i < 2; ++i)
			pthread_join(thread[i], NULL);
		pthread_barrier_destroy(&barrier);
		for (i = 0; i < 2; ++i) {
			printf("run=%u site=%u rc=%d status=%u error=%u bytes=%u backend_cycles=%llu\n",
			       run, w[i].info.site_id, w[i].rc,
			       w[i].job.cpl_status, w[i].job.cpl_error,
			       w[i].job.cpl_output_bytes,
			       (unsigned long long)w[i].job.perf_cycles[BA_V8_PERF_BACKEND]);
			if (w[i].rc || w[i].job.cpl_status || w[i].job.cpl_error ||
			    w[i].job.cpl_output_bytes != gold_words[i] * 4 ||
			    !composite_ok(w[i].output, gold[i], gold_words[i]))
				goto out;
		}
		if (ioctl(w[0].fd, BA_V8_IOC_INFO, &after)) {
			perror("info after dual round");
			goto out;
		}
		printf("round=%u cmd=%u/%u cpl=%u/%u delta=%u/%u max_inflight=%u\n",
		       run, after.cmd_prod, after.cmd_cons,
		       after.cpl_prod, after.cpl_cons,
		       after.cmd_prod - before.cmd_prod,
		       after.cpl_prod - before.cpl_prod, after.max_inflight);
		if (after.cmd_prod != after.cmd_cons ||
		    after.cpl_prod != after.cpl_cons ||
		    after.cmd_prod - before.cmd_prod != 2 ||
		    after.cpl_prod - before.cpl_prod != 2 ||
		    after.max_inflight < 2 || after.first_fatal || after.live_fatal)
			goto out;
	}
	if (ioctl(w[0].fd, BA_V8_IOC_INFO, &w[0].info) ||
	    w[0].info.cmd_prod != w[0].info.cmd_cons ||
	    w[0].info.cpl_prod != w[0].info.cpl_cons ||
	    w[0].info.max_inflight < 2 || w[0].info.first_fatal ||
	    w[0].info.live_fatal)
		goto out;
	printf("V9_DUAL_RESULT=PASS max_inflight=%u\n", w[0].info.max_inflight);
	rc = 0;
out:
	for (i = 0; i < 2; ++i) {
		if (input[i] != MAP_FAILED)
			munmap(input[i], w[i].info.input_capacity);
		free(w[i].output);
		if (w[i].fd >= 0)
			close(w[i].fd);
		free(gold[i]);
	}
	return rc;
}
