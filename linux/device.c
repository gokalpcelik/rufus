/* Rufus for Linux - device enumeration and safety checks */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mntent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include "common.h"

#define MAX_DISKS 128

typedef struct {
	char name[MAX_DISKS][64];
	int count;
} disk_set;

static bool sys_read(const char* disk, const char* attr, char* out, size_t size)
{
	char path[PATH_MAX];
	FILE* f;

	snprintf(path, sizeof(path), "/sys/class/block/%s/%s", disk, attr);
	f = fopen(path, "r");
	out[0] = 0;
	if (f == NULL)
		return false;
	if (fgets(out, (int)size, f) == NULL)
		out[0] = 0;
	fclose(f);
	for (size_t n = strlen(out); n > 0 && isspace((unsigned char)out[n - 1]); )
		out[--n] = 0;
	return true;
}

static uint64_t sys_number(const char* disk, const char* attr)
{
	char buf[64];
	return sys_read(disk, attr, buf, sizeof(buf)) ? strtoull(buf, NULL, 10) : 0;
}

static void set_add(disk_set* set, const char* name)
{
	for (int i = 0; i < set->count; i++)
		if (strcmp(set->name[i], name) == 0)
			return;
	if (set->count >= MAX_DISKS)
		die("too many disks");
	snprintf(set->name[set->count++], sizeof(set->name[0]), "%s", name);
}

static bool set_has(const disk_set* set, const char* name)
{
	for (int i = 0; i < set->count; i++)
		if (strcmp(set->name[i], name) == 0)
			return true;
	return false;
}

/* Add the whole disks backing a kernel block device, following partitions, dm and md */
static void add_backing_disks(disk_set* set, const char* name, int depth)
{
	char path[PATH_MAX], real[PATH_MAX];
	DIR* dir;
	struct dirent* e;
	bool has_slaves = false;

	if (depth > 8)
		return;
	snprintf(path, sizeof(path), "/sys/class/block/%s/partition", name);
	if (access(path, F_OK) == 0) {
		snprintf(path, sizeof(path), "/sys/class/block/%s", name);
		if (realpath(path, real) != NULL) {
			*strrchr(real, '/') = 0;
			add_backing_disks(set, strrchr(real, '/') + 1, depth + 1);
		}
		return;
	}
	snprintf(path, sizeof(path), "/sys/class/block/%s/slaves", name);
	dir = opendir(path);
	if (dir != NULL) {
		while ((e = readdir(dir)) != NULL) {
			if (e->d_name[0] != '.') {
				has_slaves = true;
				add_backing_disks(set, e->d_name, depth + 1);
			}
		}
		closedir(dir);
	}
	if (!has_slaves)
		set_add(set, name);
}

static bool node_name(const char* node, char* out, size_t size)
{
	char path[PATH_MAX], real[PATH_MAX];
	struct stat st;

	if (stat(node, &st) != 0 || !S_ISBLK(st.st_mode))
		return false;
	snprintf(path, sizeof(path), "/sys/dev/block/%u:%u", major(st.st_rdev), minor(st.st_rdev));
	if (realpath(path, real) == NULL)
		return false;
	snprintf(out, size, "%s", strrchr(real, '/') + 1);
	return true;
}

/* btrfs spans several devices but only reports one of them as the mount source */
static void add_btrfs_siblings(disk_set* set, const char* name)
{
	DIR* top = opendir("/sys/fs/btrfs");
	struct dirent* e;

	while (top != NULL && (e = readdir(top)) != NULL) {
		char path[PATH_MAX];
		DIR* devs;
		struct dirent* d;

		snprintf(path, sizeof(path), "/sys/fs/btrfs/%s/devices/%s", e->d_name, name);
		if (e->d_name[0] == '.' || access(path, F_OK) != 0)
			continue;
		snprintf(path, sizeof(path), "/sys/fs/btrfs/%s/devices", e->d_name);
		devs = opendir(path);
		while (devs != NULL && (d = readdir(devs)) != NULL)
			if (d->d_name[0] != '.')
				add_backing_disks(set, d->d_name, 0);
		if (devs != NULL)
			closedir(devs);
	}
	if (top != NULL)
		closedir(top);
}

static void add_system_source(disk_set* set, const char* source)
{
	char name[64];
	if (node_name(source, name, sizeof(name))) {
		add_backing_disks(set, name, 0);
		add_btrfs_siblings(set, name);
	}
}

static bool is_system_path(const char* dir)
{
	static const char* paths[] = { "/", "/boot", "/boot/efi", "/efi", "/usr", "/var", "/home" };
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
		if (strcmp(dir, paths[i]) == 0)
			return true;
	return false;
}

/* Disks that hold the running system or active swap */
static void system_disks(disk_set* set)
{
	FILE* f = setmntent("/proc/self/mounts", "r");
	struct mntent* m;
	char line[PATH_MAX + 128];

	set->count = 0;
	if (f == NULL)
		die("cannot read /proc/self/mounts");
	while ((m = getmntent(f)) != NULL)
		if (is_system_path(m->mnt_dir))
			add_system_source(set, m->mnt_fsname);
	endmntent(f);

	f = fopen("/proc/swaps", "r");
	if (f == NULL)
		return;
	while (fgets(line, sizeof(line), f) != NULL) {
		char source[PATH_MAX];
		if (line[0] == '/' && sscanf(line, "%4095s", source) == 1) {
			struct stat st;
			if (stat(source, &st) == 0 && S_ISBLK(st.st_mode)) {
				add_system_source(set, source);
			} else if (stat(source, &st) == 0) {	/* swap file */
				char path[PATH_MAX], real[PATH_MAX];
				snprintf(path, sizeof(path), "/sys/dev/block/%u:%u", major(st.st_dev), minor(st.st_dev));
				if (realpath(path, real) != NULL)
					add_backing_disks(set, strrchr(real, '/') + 1, 0);
			}
		}
	}
	fclose(f);
}

static bool get_disk_info(const char* name, const disk_set* system, disk_info* d)
{
	char path[PATH_MAX], real[PATH_MAX], vendor[64], model[64];

	snprintf(path, sizeof(path), "/sys/class/block/%s", name);
	if (realpath(path, real) == NULL)
		return false;
	memset(d, 0, sizeof(*d));
	snprintf(d->name, sizeof(d->name), "%s", name);
	sys_read(name, "device/vendor", vendor, sizeof(vendor));
	sys_read(name, "device/model", model, sizeof(model));
	snprintf(d->model, sizeof(d->model), "%s%s%s", vendor, vendor[0] ? " " : "", model);
	d->size = sys_number(name, "size") * 512;
	d->sector_size = (unsigned)sys_number(name, "queue/logical_block_size");
	d->removable = sys_number(name, "removable") != 0;
	d->readonly = sys_number(name, "ro") != 0;
	d->diskseq = sys_number(name, "diskseq");
	d->usb = strstr(real, "/usb") != NULL;
	d->system = set_has(system, name);
	return true;
}

static bool is_virtual(const char* name)
{
	static const char* prefixes[] = { "loop", "ram", "zram", "dm-", "md", "sr", "fd", "nbd" };
	for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
		if (strncmp(name, prefixes[i], strlen(prefixes[i])) == 0)
			return true;
	return false;
}

void list_devices(bool all, bool porcelain)
{
	disk_set system;
	disk_info d;
	DIR* dir = opendir("/sys/block");
	struct dirent* e;
	int shown = 0;

	if (dir == NULL)
		die("cannot read /sys/block");
	system_disks(&system);
	if (!porcelain)
		info("%-16s %10s %-4s %-9s %s", "DEVICE", "SIZE", "BUS", "REMOVABLE", "MODEL");
	while ((e = readdir(dir)) != NULL) {
		if (e->d_name[0] == '.' || is_virtual(e->d_name) || !get_disk_info(e->d_name, &system, &d) || d.size == 0)
			continue;
		if (!all && (!d.usb || d.system))
			continue;
		if (porcelain) {
			/* For front ends: only disks that can be written without extra options */
			if (d.usb && !d.system && !d.readonly)
				info("%s\t%llu\t%llu\t%s", d.name, (unsigned long long)d.size,
					(unsigned long long)d.diskseq, d.model);
			continue;
		}
		info("/dev/%-11s %6.1f GiB %-4s %-9s %s%s", d.name, (double)d.size / GiB, d.usb ? "usb" : "-",
			d.removable ? "yes" : "no", d.model, d.system ? "  [system disk]" : "");
		shown++;
	}
	closedir(dir);
	if (shown == 0 && !porcelain)
		info(all ? "No disks found." : "No USB disks found (use --all to list every disk).");
}

/* Refuse mounted partitions, or unmount them if asked to */
static void handle_mounts(const target_t* t)
{
	FILE* f = setmntent("/proc/self/mounts", "r");
	struct mntent* m;
	char* mounted[64];
	int count = 0;
	struct stat source = { 0 };

	if (t->source != NULL && stat(t->source, &source) != 0)
		die("%s: %s", t->source, strerror(errno));
	if (f == NULL)
		die("cannot read /proc/self/mounts");
	while ((m = getmntent(f)) != NULL) {
		disk_set set = { .count = 0 };
		char name[64];

		if (!node_name(m->mnt_fsname, name, sizeof(name)))
			continue;
		add_backing_disks(&set, name, 0);
		add_btrfs_siblings(&set, name);
		if (!set_has(&set, t->info.name))
			continue;
		struct stat dir;
		if (t->source != NULL && stat(m->mnt_dir, &dir) == 0 && dir.st_dev == source.st_dev)
			die("%s is stored on %s", t->source, t->path);
		if (!t->unmount)
			die("%s is mounted on %s; unmount it or pass --unmount", m->mnt_fsname, m->mnt_dir);
		if (count >= 64)
			die("too many mounted file systems on %s", t->path);
		mounted[count++] = strdup(m->mnt_dir);
	}
	endmntent(f);
	/* Reverse order, so that nested mounts go first */
	while (count-- > 0) {
		info("Unmounting %s", mounted[count]);
		if (umount2(mounted[count], 0) != 0)
			die("cannot unmount %s: %s", mounted[count], strerror(errno));
		free(mounted[count]);
	}
}

static void confirm(const target_t* t, const char* name)
{
	char answer[128];

	if (t->assume_yes)
		return;
	printf("ALL DATA on %s will be destroyed. Type '%s' to continue: ", t->path, name);
	fflush(stdout);
	if (fgets(answer, sizeof(answer), stdin) == NULL)
		die("aborted");
	answer[strcspn(answer, "\n")] = 0;
	if (strcmp(answer, name) != 0)
		die("aborted");
}

void open_target(target_t* t)
{
	struct stat st;
	disk_set system;
	char name[64], path[PATH_MAX];
	int fd;

	if (stat(t->path, &st) != 0)
		die("%s: %s", t->path, strerror(errno));

	if (t->is_image) {
		if (!S_ISREG(st.st_mode))
			die("--image expects a regular file");
		t->size = (uint64_t)st.st_size;
		if (t->size < 8 * MiB || t->size % SECTOR != 0)
			die("image file must be at least 8 MiB and a multiple of %llu bytes", SECTOR);
		confirm(t, t->path);
		return;
	}

	if (!S_ISBLK(st.st_mode))
		die("%s is not a block device (use --image for a disk image file)", t->path);
	if (!node_name(t->path, name, sizeof(name)))
		die("cannot identify %s", t->path);
	snprintf(path, sizeof(path), "/sys/class/block/%s/partition", name);
	if (access(path, F_OK) == 0)
		die("%s is a partition; give the whole disk", t->path);
	system_disks(&system);
	if (!get_disk_info(name, &system, &t->info))
		die("cannot read information about %s", t->path);
	if (t->diskseq != 0 && t->info.diskseq != t->diskseq)
		die("%s is not the drive that was selected any more", t->path);
	/* No option overrides this one */
	if (t->info.system)
		die("%s holds the running system or active swap", t->path);
	if (strncmp(name, "loop", 4) == 0) {
		if (!t->allow_loop)
			die("loop devices are for testing; pass --allow-loop");
	} else if (is_virtual(name)) {
		die("%s is not a supported kind of device", t->path);
	} else if (!t->info.usb && !t->force_non_usb) {
		die("%s is not a USB disk; pass --force-non-usb if you really mean it", t->path);
	}
	if (t->info.readonly)
		die("%s is read-only", t->path);
	if (t->info.sector_size != SECTOR)
		die("%s has %u byte sectors; only 512 is supported", t->path, t->info.sector_size);
	if (t->info.size < 8 * MiB)
		die("%s is too small or has no medium", t->path);
	t->size = t->info.size;

	info("Target: %s - %s, %.1f GiB", t->path, t->info.model, (double)t->size / GiB);
	confirm(t, name);
	handle_mounts(t);

	/* Fails if anything (mount, swap, RAID, LVM) still holds the disk or a partition */
	fd = open(t->path, O_RDWR | O_EXCL | O_CLOEXEC);
	if (fd < 0)
		die("cannot get exclusive access to %s: %s", t->path, strerror(errno));
	close(fd);
}
