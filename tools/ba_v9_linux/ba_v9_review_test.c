/* SPDX-License-Identifier: GPL-2.0 */
/* Host-only regression checks for review findings that need no hardware. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "ba_v8.h"
#include "ba_v9_fixture_io.h"

static int expect_size(const char *path, void *buf, size_t cap,
		       off_t file_size, long expected)
{
	int fd = open(path, O_WRONLY | O_TRUNC);
	long actual;

	if (fd < 0 || ftruncate(fd, file_size)) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	close(fd);
	errno = 0;
	actual = ba_v9_load_binary(path, buf, cap);
	if (actual != expected) {
		fprintf(stderr, "file_size=%lld actual=%ld expected=%ld errno=%d\n",
			(long long)file_size, actual, expected, errno);
		return -1;
	}
	return 0;
}

int main(void)
{
	char path[] = "/tmp/ba_v9_fixture_XXXXXX";
	const size_t cap = BA_V9_SLOT_INPUT_CAPACITY;
	void *buf;
	int fd;
	int rc = 1;

	fd = mkstemp(path);
	if (fd < 0)
		return 1;
	close(fd);
	buf = malloc(cap);
	if (!buf)
		goto out;
	if (expect_size(path, buf, cap, 255, 255) ||
	    expect_size(path, buf, cap, 256, 256) ||
	    expect_size(path, buf, cap, (off_t)cap - 4, (long)cap - 4) ||
	    expect_size(path, buf, cap, cap, (long)cap) ||
	    expect_size(path, buf, cap, (off_t)cap + 1, -1))
		goto out;

	if (!ba_v9_request_shape_valid(32, 4096, 32768, 528, 256) ||
	    ba_v9_request_shape_valid(32, 4096, 32769, 528, 256) ||
	    ba_v9_request_shape_valid(2, 1, 3, 3, 256) ||
	    ba_v9_request_shape_valid(2, 1, 2, 4, 256) ||
	    ba_v9_request_shape_valid(2, 1, 2, 3, 255) ||
	    ba_v9_request_shape_valid(2, 1, 2, 3,
				      BA_V9_SLOT_INPUT_CAPACITY + 4U))
		goto out;
	if (!ba_v9_site_reclaimable(0, 0, 0, 1) ||
	    ba_v9_site_reclaimable(1, 0, 0, 1) ||
	    ba_v9_site_reclaimable(0, 1, 0, 1) ||
	    ba_v9_site_reclaimable(0, 0, 1, 1) ||
	    ba_v9_site_reclaimable(0, 0, 0, 0))
		goto out;

	printf("V9_REVIEW_TEST_PASS exact_cap=%zu min_payload=%u max_e=%u\n",
	       cap, BA_V8_MIN_PAYLOAD_BYTES, BA_V8_HW_MAX_E);
	rc = 0;
out:
	free(buf);
	unlink(path);
	return rc;
}
