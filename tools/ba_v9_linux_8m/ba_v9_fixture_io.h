/* SPDX-License-Identifier: GPL-2.0 */
#ifndef BA_V9_FIXTURE_IO_H
#define BA_V9_FIXTURE_IO_H

#include <errno.h>
#include <stdio.h>

/* Accept a fixture exactly as large as cap; reject only if one more byte exists. */
static inline long ba_v9_load_binary(const char *path, void *dst, size_t cap)
{
	FILE *f = fopen(path, "rb");
	size_t n;
	int extra;

	if (!f)
		return -1;
	n = fread(dst, 1, cap, f);
	if (ferror(f)) {
		fclose(f);
		errno = EIO;
		return -1;
	}
	if (n == cap) {
		extra = fgetc(f);
		if (extra != EOF) {
			fclose(f);
			errno = EFBIG;
			return -1;
		}
		if (ferror(f)) {
			fclose(f);
			errno = EIO;
			return -1;
		}
	}
	fclose(f);
	return (long)n;
}

#endif
