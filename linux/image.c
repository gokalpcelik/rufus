/* Rufus for Linux - raw image writing */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "common.h"

#define CHUNK (4 * MiB)

static size_t read_full(int fd, void* buf, size_t len, const char* what)
{
	size_t done = 0;
	while (done < len) {
		ssize_t n = read(fd, (char*)buf + done, len - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			die("cannot read %s: %s", what, strerror(errno));
		if (n == 0)
			break;
		done += (size_t)n;
	}
	return done;
}

void write_image(const target_t* t, const char* image, bool verify)
{
	static uint8_t buf[CHUNK], check[CHUNK];
	struct stat st, tst;
	uint64_t size, done = 0;
	int in, out;

	in = open(image, O_RDONLY | O_CLOEXEC);
	if (in < 0 || fstat(in, &st) != 0)
		die("cannot open %s: %s", image, strerror(errno));
	if (!S_ISREG(st.st_mode) || st.st_size == 0)
		die("%s is not a usable image file", image);
	size = (uint64_t)st.st_size;
	if (size > t->size)
		die("the image (%llu bytes) does not fit on the target (%llu bytes)",
			(unsigned long long)size, (unsigned long long)t->size);
	if (stat(t->path, &tst) == 0 && tst.st_dev == st.st_dev && tst.st_ino == st.st_ino)
		die("source and target are the same file");

	/* Held until the end, so nothing can mount the disk while it is being written */
	out = open(t->path, O_WRONLY | O_CLOEXEC | (t->is_image ? 0 : O_EXCL));
	if (out < 0)
		die("cannot open %s: %s", t->path, strerror(errno));

	while (done < size) {
		size_t n = read_full(in, buf, CHUNK, image);
		if (n == 0)
			die("%s ended early", image);
		if (done == 0 && (n < 512 || buf[510] != 0x55 || buf[511] != 0xAA))
			warn("this image has no boot signature; it may not boot when written raw");
		write_all(out, buf, n, t->path);
		done += n;
		/* Keep the page cache small so that progress reflects the device */
		if (!t->is_image && fdatasync(out) != 0)
			die("cannot flush %s: %s", t->path, strerror(errno));
		progress("Writing", done, size);
	}
	if (fsync(out) != 0)
		die("cannot flush %s: %s", t->path, strerror(errno));

	if (verify) {
		int back = open(t->path, O_RDONLY | O_CLOEXEC);
		if (back < 0 || lseek(in, 0, SEEK_SET) != 0)
			die("cannot verify: %s", strerror(errno));
		posix_fadvise(back, 0, 0, POSIX_FADV_DONTNEED);
		for (done = 0; done < size; ) {
			size_t n = read_full(in, buf, CHUNK, image);
			if (n == 0 || read_full(back, check, n, t->path) != n || memcmp(buf, check, n) != 0)
				die("verification failed near offset %llu", (unsigned long long)done);
			done += n;
			progress("Verifying", done, size);
		}
		close(back);
	}
	if (close(out) != 0)
		die("cannot close %s: %s", t->path, strerror(errno));
	close(in);
}

/* Copy a small image (UEFI:NTFS) into a partition */
void write_blob(const target_t* t, const char* path, const partition_t* p)
{
	size_t len;
	uint8_t* buf = load_file(path, &len);
	int fd = open(t->path, O_WRONLY | O_CLOEXEC);

	if (len > p->size)
		die("%s does not fit in its partition", path);
	if (fd < 0 || pwrite(fd, buf, len, (off_t)p->offset) != (ssize_t)len || fsync(fd) != 0 || close(fd) != 0)
		die("cannot write %s: %s", t->path, strerror(errno));
	free(buf);
}
