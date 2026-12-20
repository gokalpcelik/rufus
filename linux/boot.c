/* Rufus for Linux - MBR, partition boot records and syslinux */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "common.h"
#include "file.h"
#include "br.h"
#include "fat32.h"
#include "ntfs.h"
#include "libfat.h"
#include "syslinux.h"
#include "setadv.h"
#include "syslxfs.h"

/* From linux/msdos_fs.h, which can't be included: its SECTOR_SIZE clashes with syslinux */
#define FAT_IOCTL_SET_ATTRIBUTES _IOW('r', 0x11, uint32_t)
#define FAT_ATTR_RO_HIDDEN_SYS (0x01 | 0x02 | 0x04)

/* Normally provided by src/syslinux.c */
uint8_t* syslinux_ldlinux_buf[2];
uint32_t syslinux_ldlinux_len[2];
uint32_t SECTOR_SHIFT = 9;
uint32_t SECTOR_SIZE = 512;
uint32_t LIBFAT_SECTOR_SHIFT = 9;
uint32_t LIBFAT_SECTOR_SIZE = 512;
uint32_t LIBFAT_SECTOR_MASK = 511;

/* Debug output of the syslinux installer */
void uprintf(const char* format, ...);
void uprintf(const char* format, ...) { (void)format; }

static int open_rw(const char* path)
{
	int fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		die("cannot open %s: %s", path, strerror(errno));
	return fd;
}

/*
 * Open a partition for boot record access. Block devices are accessed through
 * the partition node, exclusively, as the whole-disk page cache can be stale.
 */
static int open_partition(const target_t* t, const partition_t* p, uint64_t* offset)
{
	if (t->is_image) {
		*offset = p->offset;
		return open_rw(t->path);
	}
	char* node = partition_node(t, 1);
	int fd = open(node, O_RDWR | O_EXCL | O_CLOEXEC);
	if (fd < 0)
		die("cannot open %s (is it mounted?): %s", node, strerror(errno));
	free(node);
	*offset = 0;
	return fd;
}

static void close_rw(int fd, const char* path)
{
	if (fsync(fd) != 0 || close(fd) != 0)
		die("cannot write %s: %s", path, strerror(errno));
}

void write_mbr_code(const target_t* t, scheme_t scheme, bool syslinux)
{
	int fd = open_rw(t->path);
	FAKE_FD fake = { (void*)(intptr_t)fd, 0 };
	FILE* fp = (FILE*)&fake;
	int r;

	if (scheme == SCHEME_GPT) {
		info("Writing protective message MBR");
		r = write_rufus_msg_mbr(fp);
	} else if (syslinux) {
		info("Writing syslinux MBR");
		r = write_syslinux_mbr(fp);
	} else {
		info("Writing Windows 7 MBR");
		r = write_win7_mbr(fp);
	}
	if (!r)
		die("could not write the MBR");
	close_rw(fd, t->path);
}

/* Boot record that loads BOOTMGR, or the FreeDOS kernel */
static void write_pbr(const target_t* t, const partition_t* p, fs_t fs, bool freedos)
{
	uint64_t offset;
	int fd = open_partition(t, p, &offset);
	FAKE_FD fake = { (void*)(intptr_t)fd, offset };
	FILE* fp = (FILE*)&fake;

	info("Writing %s %s boot record", freedos ? "FreeDOS" : "Windows", fs_name(fs));
	if (fs == FS_NTFS) {
		if (!is_ntfs_fs(fp) || !write_ntfs_br(fp))
			die("could not write the NTFS boot record");
	} else {
		/* Primary and backup boot sectors */
		for (int i = 0; i < 2; i++, fake._offset += 6 * SECTOR)
			if (!is_fat_32_fs(fp) || !(freedos ? write_fat_32_fd_br(fp, 0) : write_fat_32_pe_br(fp, 0)))
				die("could not write the FAT32 boot record");
		/*
		 * The boot record also replaces FSInfo, leaving a free cluster count of 0.
		 * Mark it as unknown, in the primary and backup copies.
		 */
		const uint32_t unknown = 0xFFFFFFFF;
		for (int i = 1; i <= 7; i += 6)
			if (pwrite(fd, &unknown, sizeof(unknown), (off_t)(offset + i * SECTOR + 0x1e8)) != sizeof(unknown))
				die("could not update the FAT32 information sector");
	}
	close_rw(fd, t->path);
}

void write_windows_pbr(const target_t* t, const partition_t* p, fs_t fs)
{
	write_pbr(t, p, fs, false);
}

void write_freedos_pbr(const target_t* t, const partition_t* p)
{
	write_pbr(t, p, FS_FAT32, true);
}

typedef struct {
	int fd;
	uint64_t offset;
} fat_source;

static int fat_read(intptr_t pp, void* buf, size_t secsize, libfat_sector_t sector)
{
	const fat_source* s = (const fat_source*)pp;
	ssize_t n = pread(s->fd, buf, secsize, (off_t)(s->offset + sector * secsize));
	return n == (ssize_t)secsize ? (int)secsize : 0;
}

void set_hidden(const char* path)
{
	uint32_t attr = FAT_ATTR_RO_HIDDEN_SYS;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		/* Cosmetic: fails harmlessly outside a mounted FAT volume */
		(void)ioctl(fd, FAT_IOCTL_SET_ATTRIBUTES, &attr);
		close(fd);
	}
}

/* Write ldlinux.sys into a FAT32 volume. 'dir' is the volume's directory, still open */
static void create_ldlinux(const char* dir, const uint8_t* sys, size_t len)
{
	static unsigned char adv[2 * ADV_SIZE];
	char* path = xasprintf("%s/ldlinux.sys", dir);
	int fd;

	syslinux_reset_adv(adv);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		die("cannot create %s: %s", path, strerror(errno));
	write_all(fd, sys, len, path);
	write_all(fd, adv, sizeof(adv), path);
	if (close(fd) != 0)
		die("cannot write %s: %s", path, strerror(errno));
	free(path);
}

/*
 * Two steps: with dir set, create ldlinux.sys; with dir NULL (after the volume
 * is closed), find its sectors, patch it in place and write the boot sector.
 */
void install_syslinux(const target_t* t, const partition_t* p, const iso_report* r, const char* dir)
{
	/* Default to what the image uses, else to what its files suggest */
	int major = r->sl_version ? r->sl_version >> 8 : (r->has_ldlinux_c32 ? 6 : 4);
	int embedded = (major >= 5) ? 6 : 4;
	char* sys_path = res_path(embedded == 6 ? "syslinux/ldlinux_v6.sys" : "syslinux/ldlinux_v4.sys");
	char* bss_path = res_path(embedded == 6 ? "syslinux/ldlinux_v6.bss" : "syslinux/ldlinux_v4.bss");
	size_t sys_len, bss_len, total;
	uint8_t* sys = load_file(sys_path, &sys_len);
	uint8_t* bss = load_file(bss_path, &bss_len);

	free(sys_path);
	free(bss_path);
	if (dir != NULL) {
		create_ldlinux(dir, sys, sys_len);
		char* file = xasprintf("%s/ldlinux.sys", dir);
		set_hidden(file);
		free(file);
		free(sys);
		free(bss);
		return;
	}

	info("Installing syslinux %d", embedded);
	syslinux_ldlinux_buf[0] = sys;
	syslinux_ldlinux_len[0] = (uint32_t)sys_len;
	syslinux_ldlinux_buf[1] = bss;
	syslinux_ldlinux_len[1] = (uint32_t)bss_len;

	fat_source src;
	src.fd = open_partition(t, p, &src.offset);
	struct libfat_filesystem* fs = libfat_open(fat_read, (intptr_t)&src);
	if (fs == NULL)
		die("cannot read the FAT volume");
	total = (sys_len + 2 * ADV_SIZE + SECTOR - 1) / SECTOR;
	sector_t* sectors = calloc(total, sizeof(*sectors));
	int32_t cluster = libfat_searchdir(fs, 0, "LDLINUX SYS", NULL);
	if (sectors == NULL || cluster <= 0)
		die("cannot locate ldlinux.sys on the volume");
	size_t n = 0;
	for (libfat_sector_t s = libfat_clustertosector(fs, cluster); s != 0 && n < total; s = libfat_nextsector(fs, s))
		sectors[n++] = s;
	libfat_close(fs);
	if (n != total)
		die("ldlinux.sys is shorter than expected");

	/* Directory that holds the configuration file */
	char cfg_dir[sizeof(r->cfg_path)];
	snprintf(cfg_dir, sizeof(cfg_dir), "%s", r->cfg_path);
	char* slash = strrchr(cfg_dir, '/');
	if (slash != NULL && slash != cfg_dir)
		*slash = 0;
	else
		snprintf(cfg_dir, sizeof(cfg_dir), "/");

	/* syslinux_patch() works on syslinux_ldlinux_buf[0] */
	if (syslinux_patch(sectors, (int)n, 0, 0, cfg_dir, NULL) < 0)
		die("could not patch ldlinux.sys");

	/* Rewrite the patched file in place, sector by sector (the ADV is unchanged) */
	for (size_t i = 0; i < sys_len / SECTOR + (sys_len % SECTOR != 0); i++) {
		uint8_t sector[SECTOR];
		off_t pos = (off_t)(src.offset + sectors[i] * SECTOR);
		size_t chunk = (sys_len - i * SECTOR < SECTOR) ? sys_len - i * SECTOR : SECTOR;
		if (pread(src.fd, sector, SECTOR, pos) != (ssize_t)SECTOR)
			die("cannot read the volume");
		memcpy(sector, syslinux_ldlinux_buf[0] + i * SECTOR, chunk);
		if (pwrite(src.fd, sector, SECTOR, pos) != (ssize_t)SECTOR)
			die("cannot write the volume");
	}

	uint8_t boot[SECTOR];
	int fs_type;
	const char* err;
	if (pread(src.fd, boot, SECTOR, (off_t)src.offset) != (ssize_t)SECTOR)
		die("cannot read the boot sector");
	if ((err = syslinux_check_bootsect(boot, &fs_type)) != NULL)
		die("syslinux: %s", err);
	syslinux_make_bootsect(boot, VFAT);
	if (pwrite(src.fd, boot, SECTOR, (off_t)src.offset) != (ssize_t)SECTOR)
		die("cannot write the boot sector");
	close_rw(src.fd, t->path);
	free(sectors);
	free(sys);
	free(bss);
}
