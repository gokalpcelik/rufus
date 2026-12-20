/*
 * Rufus for Linux - sector I/O used by ms-sys (replaces src/ms-sys/file.c).
 * The "handle" in FAKE_FD is a file descriptor.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common.h"
#include "file.h"

int64_t write_sectors(void* h, uint64_t ss, uint64_t start, uint64_t n, const void* buf)
{
	ssize_t r = pwrite((int)(intptr_t)h, buf, n * ss, (off_t)(start * ss));
	return (r == (ssize_t)(n * ss)) ? r : -1;
}

int64_t read_sectors(void* h, uint64_t ss, uint64_t start, uint64_t n, void* buf)
{
	ssize_t r = pread((int)(intptr_t)h, buf, n * ss, (off_t)(start * ss));
	return (r == (ssize_t)(n * ss)) ? r : -1;
}

int read_data(FILE* fp, uint64_t pos, void* data, uint64_t len)
{
	FAKE_FD* fd = (FAKE_FD*)fp;
	return pread((int)(intptr_t)fd->_handle, data, len, (off_t)(fd->_offset + pos)) == (ssize_t)len;
}

int write_data(FILE* fp, uint64_t pos, const void* data, uint64_t len)
{
	FAKE_FD* fd = (FAKE_FD*)fp;
	return pwrite((int)(intptr_t)fd->_handle, data, len, (off_t)(fd->_offset + pos)) == (ssize_t)len;
}

int contains_data(FILE* fp, uint64_t pos, const void* data, uint64_t len)
{
	unsigned char buf[MAX_DATA_LEN];

	if (len > sizeof(buf) || !read_data(fp, pos, buf, len))
		return 0;
	return memcmp(data, buf, len) == 0;
}
