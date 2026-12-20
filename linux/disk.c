/* Rufus for Linux - partitioning, formatting and mounting */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include "common.h"

static const char* const fs_names[] = { "fat32", "ntfs", "exfat", "ext2", "ext3", "ext4" };
static const char* const fs_tools[] = { "mkfs.vfat", "mkfs.ntfs", "mkfs.exfat", "mke2fs", "mke2fs", "mke2fs" };

fs_t parse_fs(const char* name)
{
	for (size_t i = 0; i < sizeof(fs_names) / sizeof(fs_names[0]); i++)
		if (strcasecmp(name, fs_names[i]) == 0)
			return (fs_t)i;
	die("unknown file system '%s'", name);
}

const char* fs_name(fs_t fs)
{
	return fs_names[fs];
}

/* Called before anything is erased */
void check_fs_tool(fs_t fs)
{
	if (!have_tool(fs_tools[fs]))
		die("%s is not installed", fs_tools[fs]);
}

/* Turn an arbitrary string into a label the file system accepts */
void make_label(char* out, size_t size, const char* in, fs_t fs)
{
	size_t max = (fs == FS_FAT32) ? 11 : (fs == FS_NTFS) ? 32 : (fs == FS_EXFAT) ? 15 : 16;
	size_t n = 0;

	for (; *in != 0 && n < max && n + 1 < size; in++) {
		unsigned char c = (unsigned char)*in;
		if (fs == FS_FAT32) {
			if (strchr("*?,;:/\\|+=<>[]\"", c) != NULL)
				continue;
			out[n++] = (c >= 0x80 || c < 0x20 || c == '.') ? '_' : (char)toupper(c);
		} else {
			/* Byte limits: stick to ASCII so that no character gets cut in half */
			out[n++] = (c >= 0x80 || c < 0x20) ? '_' : (char)c;
		}
	}
	while (n > 0 && out[n - 1] == ' ')
		n--;
	out[n] = 0;
}

void partition_disk(const target_t* t, scheme_t scheme, fs_t fs, bool uefi_ntfs,
	partition_t* data, partition_t* esp)
{
	const uint64_t align = MiB / SECTOR, total = t->size / SECTOR;
	uint64_t esp_sectors = 0, end, size;
	const char* type;
	char* script;

	if (scheme == SCHEME_MBR) {
		if (total > 0xFFFFFFFFULL)
			die("this disk is larger than 2 TiB; use --scheme gpt");
		type = (fs == FS_FAT32) ? "c" : (fs == FS_NTFS || fs == FS_EXFAT) ? "7" : "83";
		end = total;
	} else {
		type = (fs == FS_EXT2 || fs == FS_EXT3 || fs == FS_EXT4) ?
			"0FC63DAF-8483-4772-8E79-3D69D8477DE4" : "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7";
		end = total - 34;	/* backup GPT */
	}
	if (uefi_ntfs) {
		struct stat st;
		char* img = res_path("uefi/uefi-ntfs.img");
		if (stat(img, &st) != 0)
			die("cannot find %s", img);
		esp_sectors = (((uint64_t)st.st_size + MiB - 1) / MiB) * align;
		free(img);
	}
	size = (end - align - esp_sectors) / align * align;
	data->offset = align * SECTOR;
	data->size = size * SECTOR;

	script = xasprintf("label: %s\nunit: sectors\n\nstart=%llu, size=%llu, type=%s%s\n",
		scheme == SCHEME_MBR ? "dos" : "gpt", (unsigned long long)align,
		(unsigned long long)size, type, scheme == SCHEME_MBR ? ", bootable" : "");
	if (uefi_ntfs) {
		char* full = xasprintf("%sstart=%llu, size=%llu, %s\n", script,
			(unsigned long long)(align + size), (unsigned long long)esp_sectors,
			scheme == SCHEME_MBR ? "type=ef" : "type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name=UEFI:NTFS");
		free(script);
		script = full;
		esp->offset = (align + size) * SECTOR;
		esp->size = esp_sectors * SECTOR;
	}
	info("Partitioning (%s)", scheme == SCHEME_MBR ? "MBR" : "GPT");
	run((const char* const[]){ "sfdisk", "--quiet", "--wipe", "always", "--wipe-partitions", "always",
		t->path, NULL }, script);
	free(script);
	if (!t->is_image && have_tool("udevadm"))
		run((const char* const[]){ "udevadm", "settle", NULL }, NULL);
}

char* partition_node(const target_t* t, int num)
{
	size_t n = strlen(t->info.name);
	char* node = xasprintf("/dev/%s%s%d", t->info.name,
		isdigit((unsigned char)t->info.name[n - 1]) ? "p" : "", num);

	/* The node can take a moment to show up */
	for (int i = 0; i < 100; i++) {
		if (access(node, F_OK) == 0)
			return node;
		usleep(100000);
	}
	die("%s did not appear", node);
}

static void run_mkfs(const char* node, const partition_t* p, fs_t fs, const char* label)
{
	char* start = xasprintf("%llu", (unsigned long long)(p->offset / SECTOR));

	switch (fs) {
	case FS_FAT32:
		run((const char* const[]){ "mkfs.vfat", "-F", "32", "-h", start, "-n",
			label[0] ? label : "NO NAME", node, NULL }, NULL);
		break;
	case FS_NTFS:
		/* Geometry and start sector are needed by the boot record */
		run((const char* const[]){ "mkfs.ntfs", "-F", "-f", "-q", "-p", start, "-H", "255", "-S", "63", "-s", "512",
			"-L", label, node, NULL }, NULL);
		break;
	case FS_EXFAT:
		run((const char* const[]){ "mkfs.exfat", "-L", label, node, NULL }, NULL);
		break;
	default:
		run((const char* const[]){ "mke2fs", "-q", "-F", "-t", fs_name(fs), "-L", label, node, NULL }, NULL);
		break;
	}
	free(start);
}

static void copy_range(int in, uint64_t in_off, int out, uint64_t out_off, uint64_t len)
{
	static char buf[4 * MiB];

	while (len > 0) {
		ssize_t n = pread(in, buf, len < sizeof(buf) ? len : sizeof(buf), (off_t)in_off);
		if (n <= 0 || pwrite(out, buf, (size_t)n, (off_t)out_off) != n)
			die("copy failed: %s", strerror(errno));
		in_off += (uint64_t)n;
		out_off += (uint64_t)n;
		len -= (uint64_t)n;
	}
}

void format_partition(const target_t* t, const partition_t* p, fs_t fs, const char* label)
{
	info("Formatting as %s, label '%s'", fs_name(fs), label);
	if (!t->is_image) {
		char* node = partition_node(t, 1);
		run_mkfs(node, p, fs, label);
		free(node);
		return;
	}
	/* Not every mkfs can work at an offset: format a sparse file and copy it into place */
	char* dir = temp_dir();
	char* tmp = xasprintf("%s/partition", dir);
	int fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	int out = open(t->path, O_WRONLY | O_CLOEXEC);

	if (fd < 0 || out < 0 || ftruncate(fd, (off_t)p->size) != 0)
		die("cannot prepare temporary partition: %s", strerror(errno));
	run_mkfs(tmp, p, fs, label);
	copy_range(fd, 0, out, p->offset, p->size);
	close(fd);
	if (close(out) != 0)
		die("cannot write %s: %s", t->path, strerror(errno));
	remove_tree(dir);
	free(tmp);
	free(dir);
}

/* State for cleanup if something fails while a volume is open */
static volume_t* open_volume;

static void cleanup_volume(void)
{
	if (open_volume == NULL)
		return;
	if (open_volume->mounted && umount2(open_volume->dir, MNT_DETACH) != 0)
		return;
	if (open_volume->mounted)
		rmdir(open_volume->dir);
	else
		remove_tree(open_volume->dir);
	open_volume = NULL;
}

/*
 * Block devices are mounted. For image files, which cannot be mounted without
 * a loop device, files are staged in a directory and copied in with mtools.
 */
void volume_open(volume_t* v, const target_t* t, const partition_t* p, fs_t fs)
{
	static bool registered;

	v->t = t;
	v->part = *p;
	v->fs = fs;
	v->mounted = false;
	v->dir = temp_dir();
	open_volume = v;
	if (!registered) {
		atexit(cleanup_volume);
		registered = true;
	}
	if (t->is_image)
		return;

	char* node = partition_node(t, 1);
	const unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
	if (fs == FS_FAT32) {
		if (mount(node, v->dir, "vfat", flags, "utf8,shortname=mixed") != 0)
			die("cannot mount %s: %s", node, strerror(errno));
	} else if (mount(node, v->dir, "ntfs3", flags, NULL) != 0) {
		run((const char* const[]){ "ntfs-3g", node, v->dir, "-o", "nosuid,nodev,noexec", NULL }, NULL);
	}
	v->mounted = true;
	free(node);
}

/* Copy the staged files into the FAT32 partition of an image file */
static void copy_into_image(const volume_t* v)
{
	char* image = xasprintf("%s@@%llu", v->t->path, (unsigned long long)v->part.offset);
	struct dirent** list;
	int n = scandir(v->dir, &list, NULL, alphasort), argc = 0;

	if (n < 0)
		die("cannot read %s: %s", v->dir, strerror(errno));
	const char** argv = calloc((size_t)n + 9, sizeof(*argv));
	if (argv == NULL)
		die("out of memory");
	/* -s recursive, -Q stop on first error, -m keep times */
	const char* fixed[] = { "mcopy", "-s", "-Q", "-m", "-i", image };
	for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
		argv[argc++] = fixed[i];
	for (int i = 0; i < n; i++)
		if (strcmp(list[i]->d_name, ".") != 0 && strcmp(list[i]->d_name, "..") != 0)
			argv[argc++] = xasprintf("%s/%s", v->dir, list[i]->d_name);
	if (argc > 6) {
		argv[argc++] = "::/";
		run(argv, NULL);
	}
	for (int i = 0; i < n; i++)
		free(list[i]);
	for (int i = 6; i < argc - 1; i++)
		free((char*)argv[i]);
	free(list);
	free(argv);
	free(image);
}

void volume_close(volume_t* v)
{
	if (v->mounted) {
		info("Flushing to disk (this can take a while)");
		if (umount2(v->dir, 0) != 0)
			die("cannot unmount %s: %s", v->dir, strerror(errno));
		rmdir(v->dir);
	} else {
		if (v->fs != FS_FAT32)
			die("copying files into an image file is only supported for FAT32");
		info("Copying files into the image");
		copy_into_image(v);
		remove_tree(v->dir);
	}
	free(v->dir);
	open_volume = NULL;
}
