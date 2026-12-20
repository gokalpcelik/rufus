/*
 * Rufus for Linux - ISO analysis and extraction.
 * The detection rules and config file fix-ups are adapted from src/iso.c,
 * Copyright © Pete Batard <pete@akeo.ie>, GPL v3 or later.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cdio/iso9660.h>
#include <cdio/logging.h>
#include <cdio/udf.h>

#include "common.h"

#define BLOCK 2048
#define CHUNK_BLOCKS 512
#define MAX_DEPTH 64

/* A file found on the image */
typedef struct {
	const char* dir;		/* "" for the root, else "/a/b" */
	const char* name;
	uint64_t size;
	bool is_dir;
	const char* symlink;		/* Rock Ridge link target, or NULL */
	time_t mtime;
	udf_dirent_t* udf;		/* set for UDF images */
	lsn_t lsn;			/* set for ISO9660 images */
} entry_t;

typedef void (*visitor_t)(const entry_t* e, void* ctx);

typedef struct {
	udf_t* udf;
	iso9660_t* iso;
	visitor_t visit;
	void* ctx;
	bool long_names, symlinks;
} image_t;

/* libudf references these, but only image files are ever opened (as in src/iso.c) */
CdIo_t* cdio_open(const char* source, driver_id_t driver) { (void)source; (void)driver; return NULL; }
void cdio_destroy(CdIo_t* cdio) { (void)cdio; }

static void cdio_quiet(cdio_log_level_t level, const char* message)
{
	if (level >= CDIO_LOG_ERROR)
		warn("libcdio: %s", message);
	if (level >= CDIO_LOG_ASSERT)
		die("cannot read this image");
}

static bool safe_name(const char* name)
{
	return name[0] != 0 && strcmp(name, ".") != 0 && strcmp(name, "..") != 0 && strchr(name, '/') == NULL;
}

static void walk_udf(image_t* img, udf_dirent_t* d, const char* dir, int depth)
{
	if (depth > MAX_DEPTH)
		die("directories are nested too deeply");
	while ((d = udf_readdir(d)) != NULL) {
		const char* name = udf_get_filename(d);
		if (!safe_name(name))
			continue;
		entry_t e = { .dir = dir, .name = name, .is_dir = udf_is_dir(d), .udf = d,
			.mtime = udf_get_modification_time(d) };
		if (!e.is_dir)
			e.size = udf_get_file_length(d);
		img->visit(&e, img->ctx);
		if (e.is_dir) {
			udf_dirent_t* sub = udf_opendir(d);
			char* path = xasprintf("%s/%s", dir, name);
			if (sub != NULL)
				walk_udf(img, sub, path, depth + 1);
			free(path);
		}
	}
}

/* 'iso_dir' holds the names as recorded on the image, 'dir' as they are to be extracted */
static void walk_iso(image_t* img, const char* iso_dir, const char* dir, int depth)
{
	CdioList_t* list = iso9660_ifs_readdir(img->iso, iso_dir);
	CdioListNode_t* node;

	if (depth > MAX_DEPTH)
		die("directories are nested too deeply");
	if (list == NULL)
		die("cannot read directory '%s' of the image", iso_dir);
	_CDIO_LIST_FOREACH(node, list) {
		iso9660_stat_t* s = _cdio_list_node_data(node);
		char name[1024];
		struct tm tm = s->tm;

		if (strcmp(s->filename, ".") == 0 || strcmp(s->filename, "..") == 0)
			continue;
		entry_t e = { .dir = dir, .name = name, .is_dir = (s->type == _STAT_DIR), .lsn = s->lsn };
		if (s->rr.b3_rock == yep) {
			snprintf(name, sizeof(name), "%s", s->filename);
			e.symlink = s->rr.psz_symlink;
			img->long_names |= strlen(name) > 64;
			img->symlinks |= (e.symlink != NULL);
		} else {
			if (strlen(s->filename) >= sizeof(name))
				continue;
			iso9660_name_translate_ext(s->filename, name, iso9660_ifs_get_joliet_level(img->iso));
		}
		if (!safe_name(name))
			continue;
		if (!e.is_dir)
			e.size = s->total_size;
		e.mtime = mktime(&tm);
		img->visit(&e, img->ctx);
		if (e.is_dir) {
			char* raw = xasprintf("%s/%s", iso_dir, s->rr.b3_rock == yep ? name : s->filename);
			char* path = xasprintf("%s/%s", dir, name);
			walk_iso(img, raw, path, depth + 1);
			free(raw);
			free(path);
		}
	}
	iso9660_filelist_free(list);
}

/* Visit every entry. Returns the volume label */
static void walk_image(image_t* img, const char* path, iso_extension_mask_t mask, char* label, size_t label_size)
{
	udf_dirent_t* root = NULL;

	cdio_log_set_handler(cdio_quiet);
	if (label != NULL)
		label[0] = 0;
	img->udf = udf_open(path);
	if (img->udf != NULL)
		root = udf_get_root(img->udf, true, 0);
	if (root != NULL) {
		if (label != NULL && udf_get_logical_volume_id(img->udf, label, (unsigned)label_size) <= 0)
			label[0] = 0;
		walk_udf(img, root, "", 0);
		udf_close(img->udf);
		return;
	}
	if (img->udf != NULL)
		udf_close(img->udf);
	img->udf = NULL;

	img->iso = iso9660_open_ext(path, mask);
	if (img->iso == NULL)
		die("%s does not look like an ISO image", path);
	if (label != NULL) {
		char* id = NULL;
		if (iso9660_ifs_get_volume_id(img->iso, &id) && id != NULL)
			snprintf(label, label_size, "%s", id);
		free(id);
	}
	walk_iso(img, "", "", 0);
	iso9660_close(img->iso);
}

/* Extraction progress, in bytes. A total of 0 means none is wanted */
typedef struct {
	uint64_t done, total;
} meter_t;

/* Pass the content of an entry to a file descriptor */
static void copy_entry(image_t* img, const entry_t* e, int fd, const char* what, const meter_t* m)
{
	static uint8_t buf[CHUNK_BLOCKS * BLOCK];
	uint64_t left = e->size;

	for (lsn_t lsn = e->lsn; left > 0; ) {
		uint64_t blocks = (left + BLOCK - 1) / BLOCK;
		if (blocks > CHUNK_BLOCKS)
			blocks = CHUNK_BLOCKS;
		uint64_t got = blocks * BLOCK;
		if (e->udf != NULL) {
			/* Can return less than asked for, at the end of an extent */
			ssize_t n = udf_read_block(e->udf, buf, (size_t)blocks);
			if (n <= 0)
				die("cannot read %s from the image", what);
			got = (uint64_t)n;
		} else {
			if (iso9660_iso_seek_read(img->iso, buf, lsn, (long)blocks) != (long)(blocks * BLOCK))
				die("cannot read %s from the image", what);
			lsn += (lsn_t)blocks;
		}
		size_t len = left < got ? (size_t)left : (size_t)got;
		write_all(fd, buf, len, what);
		left -= len;
		/* Also where cancellation is noticed, so don't wait for the file to end */
		if (m != NULL && m->total != 0)
			progress("Extracting", m->done + e->size - left, m->total);
	}
}

/* Read a whole (small) file into a NUL terminated buffer */
static char* entry_to_buffer(image_t* img, const entry_t* e, size_t* len)
{
	FILE* tmp = tmpfile();
	char* buf;

	if (tmp == NULL || e->size > 16 * MiB)
		return NULL;
	copy_entry(img, e, fileno(tmp), e->name, NULL);
	buf = calloc(1, (size_t)e->size + 1);
	if (buf == NULL || pread(fileno(tmp), buf, (size_t)e->size, 0) != (ssize_t)e->size)
		die("cannot read %s", e->name);
	fclose(tmp);
	*len = (size_t)e->size;
	return buf;
}

/* ------------------------------------------------------------------ scan */

typedef struct {
	image_t img;
	iso_report* r;
	bool efi_syslinux_cfg;
	int cfg_rank;
} scan_t;

static bool name_in(const char* name, const char* const* list)
{
	for (; *list != NULL; list++)
		if (strcasecmp(name, *list) == 0)
			return true;
	return false;
}

static bool ends_with(const char* s, const char* suffix)
{
	size_t n = strlen(s), m = strlen(suffix);
	return n >= m && strcasecmp(s + n - m, suffix) == 0;
}

static uint16_t syslinux_version(const char* buf, size_t len)
{
	const char* key = "ISOLINUX ";
	for (size_t i = 0; len > 16 && i < len - 16; i++) {
		unsigned major, minor;
		if (memcmp(buf + i, key, 9) == 0 && sscanf(buf + i + 9, "%u.%u", &major, &minor) == 2 &&
			major > 0 && major < 256 && minor < 256)
			return (uint16_t)(major << 8 | minor);
	}
	return 0;
}

static void scan_visit(const entry_t* e, void* ctx)
{
	static const char* const syslinux_cfg[] = { "isolinux.cfg", "syslinux.cfg", "extlinux.conf", NULL };
	static const char* const isolinux_bin[] = { "isolinux.bin", "boot.bin", NULL };
	static const char* const efi_boot[] = { "bootia32.efi", "bootx64.efi", "bootarm.efi", "bootaa64.efi",
		"bootriscv64.efi", "bootloongarch64.efi", NULL };
	static const char* const wininst[] = { "install.wim", "install.esd", "install.swm", NULL };
	scan_t* s = ctx;
	iso_report* r = s->r;
	char path[PATH_MAX];

	if (e->is_dir) {
		if (strncasecmp(e->dir, "/boot/grub", 10) == 0 || (strcasecmp(e->dir, "/boot") == 0 &&
			strncasecmp(e->name, "grub", 4) == 0))
			r->has_grub = true;
		return;
	}
	snprintf(path, sizeof(path), "%s/%s", e->dir, e->name);
	r->total_size += (e->size + 4095) / 4096 * 4096;
	if (e->size > 0xFFFFFFFFULL)
		r->has_4gb_file = true;

	if (e->dir[0] == 0) {
		if (strcasecmp(e->name, "bootmgr") == 0)
			r->has_bootmgr = true;
		if (strcasecmp(e->name, "bootmgr.efi") == 0)
			r->has_bootmgr_efi = r->has_efi = true;
	}
	if (strncasecmp(e->dir, "/efi/", 5) == 0 && name_in(e->name, efi_boot) && e->size >= 256)
		r->has_efi = true;
	if (ends_with(e->dir, "/sources") && name_in(e->name, wininst))
		r->is_windows = true;
	if (strcasecmp(e->name, "ldlinux.c32") == 0)
		r->has_ldlinux_c32 = true;
	if (r->efi_img[0] == 0 && strncasecmp(e->name, "efi", 3) == 0 && ends_with(e->name, ".img"))
		if (strlen(path) < sizeof(r->efi_img))
			strcpy(r->efi_img, path);

	if (name_in(e->name, syslinux_cfg) && strlen(path) < sizeof(r->cfg_path)) {
		/* openSUSE live images need this one. Else the shortest path wins, the last one on a tie */
		int rank = (strcasecmp(path, "/boot/i386/loader/isolinux.cfg") == 0 ||
			strcasecmp(path, "/boot/x86_64/loader/isolinux.cfg") == 0) ? 1 : 0;
		if (!r->has_syslinux || rank > s->cfg_rank ||
			(rank == s->cfg_rank && strlen(path) <= strlen(r->cfg_path))) {
			strcpy(r->cfg_path, path);
			s->cfg_rank = rank;
		}
		r->has_syslinux = true;
	}
	if (name_in(e->name, isolinux_bin) && r->sl_version == 0) {
		size_t len;
		char* buf = entry_to_buffer(&s->img, e, &len);
		if (buf != NULL)
			r->sl_version = syslinux_version(buf, len);
		free(buf);
	}
}

/* Set by the scan, so that extraction reads the same names */
static iso_extension_mask_t extract_mask = ISO_EXTENSION_ALL;

void iso_scan(const char* iso, iso_report* r)
{
	scan_t s = { .r = r };

	memset(r, 0, sizeof(*r));
	s.img.visit = scan_visit;
	s.img.ctx = &s;
	walk_image(&s.img, iso, ISO_EXTENSION_ALL & ~ISO_EXTENSION_JOLIET, r->label, sizeof(r->label));
	for (size_t n = strlen(r->label); n > 0 && isspace((unsigned char)r->label[n - 1]); )
		r->label[--n] = 0;
	/* Prefer Joliet, unless Rock Ridge carries information Joliet would lose */
	extract_mask = (s.img.long_names || s.img.symlinks) ?
		(ISO_EXTENSION_ALL & ~ISO_EXTENSION_JOLIET) : ISO_EXTENSION_ALL;
}

/* --------------------------------------------------------- config fix-ups */

/* "a b" -> "a\x20b", as boot loaders want it */
static char* escape_spaces(const char* s)
{
	char* out = calloc(1, strlen(s) * 4 + 1), *p = out;
	if (out == NULL)
		die("out of memory");
	for (; *s != 0; s++) {
		if (*s == ' ') {
			memcpy(p, "\\x20", 4);
			p += 4;
		} else {
			*p++ = *s;
		}
	}
	return out;
}

/* Replace 'from' with 'to' in the lines that start with one of the boot loader keywords */
static bool replace_in_file(const char* path, const char* from, const char* to)
{
	static const char* const tokens[] = { "options", "append", "linux", "linuxefi", "$linux", "search", "for" };
	size_t len, from_len = strlen(from);
	char* text, *line, *out_buf = NULL;
	size_t out_len = 0;
	FILE* out;
	bool changed = false;

	if (from_len == 0 || strcmp(from, to) == 0)
		return false;
	text = (char*)load_file(path, &len);
	if (memchr(text, 0, len) != NULL) {	/* binary or UTF-16 */
		free(text);
		return false;
	}
	out = open_memstream(&out_buf, &out_len);
	if (out == NULL)
		die("out of memory");
	for (line = text; *line != 0; ) {
		char* end = strchr(line, '\n');
		size_t n = end ? (size_t)(end - line) + 1 : strlen(line);
		char* p = line + strspn(line, " \t");
		bool match = false;

		for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]) && !match; i++) {
			size_t tl = strlen(tokens[i]);
			match = strncasecmp(p, tokens[i], tl) == 0 && (p[tl] == ' ' || p[tl] == '\t');
		}
		for (char* c = line; c < line + n; ) {
			if (match && c + from_len <= line + n && memcmp(c, from, from_len) == 0) {
				fputs(to, out);
				c += from_len;
				changed = true;
			} else {
				fputc(*c++, out);
			}
		}
		line += n;
	}
	fclose(out);
	if (changed) {
		int fd = open(path, O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0)
			die("cannot patch %s: %s", path, strerror(errno));
		write_all(fd, out_buf, out_len, path);
		if (close(fd) != 0)
			die("cannot patch %s: %s", path, strerror(errno));
	}
	free(out_buf);
	free(text);
	return changed;
}

/* Red Hat 8 era installers need inst.repo instead of inst.stage2 (see src/rufus.c) */
static bool is_rh8_derivative(const char* label)
{
	const char* pattern = "^(AlmaLinux-[89]|Fedora.*-3[3-9]|CentOS.*-[89]|Circle.*-[89]|OL-[89]|"
		"RHEL-[89]|Rocky-[89]|MIRACLE-LINUX-[89])";
	regex_t re;
	bool r;

	if (regcomp(&re, pattern, REG_EXTENDED | REG_NOSUB) != 0)
		return false;
	r = regexec(&re, label, 0, NULL, 0) == 0;
	regfree(&re);
	return r;
}

/* ------------------------------------------------------------- extraction */

typedef struct {
	image_t img;
	const iso_report* r;
	const char* dest;
	char* iso_label;
	char* usb_label;
	bool rh8;
	meter_t meter;
} extract_t;

/* Characters FAT and NTFS can't store */
static void sanitize(char* path)
{
	for (; *path != 0; path++)
		if (strchr("*?<>:|\"\\", *path) != NULL || (unsigned char)*path < 0x20)
			*path = '_';
}

static char* dest_path(const extract_t* x, const char* dir, const char* name)
{
	char* rel = xasprintf("%s/%s", dir, name);
	sanitize(rel);
	char* full = xasprintf("%s%s", x->dest, rel);
	free(rel);
	return full;
}

static void make_dir(const char* path)
{
	if (mkdir(path, 0755) != 0 && errno != EEXIST)
		die("cannot create %s: %s", path, strerror(errno));
}

/* Some images have files in directories that were never declared */
static void make_parents(char* path, size_t root_len)
{
	for (char* p = strchr(path + root_len + 1, '/'); p != NULL; p = strchr(p + 1, '/')) {
		*p = 0;
		make_dir(path);
		*p = '/';
	}
}

static void set_mtime(const char* path, time_t t)
{
	struct timespec ts[2] = { { t, 0 }, { t, 0 } };
	(void)utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW);
}

/* Debian keeps links to files in /firmware: copy what they point to */
static bool resolve_link(extract_t* x, const entry_t* e, entry_t* target)
{
	if (x->img.iso == NULL || strcasecmp(e->dir, "/firmware") != 0 || e->symlink[0] == '/')
		return false;
	char* path = xasprintf("%s/%s", e->dir, e->symlink);
	iso9660_stat_t* s = iso9660_ifs_stat_translate(x->img.iso, path);
	free(path);
	if (s == NULL)
		return false;
	bool ok = s->type != _STAT_DIR;
	*target = *e;
	target->size = s->total_size;
	target->lsn = s->lsn;
	iso9660_stat_free(s);
	return ok;
}

static void extract_visit(const entry_t* e, void* ctx)
{
	extract_t* x = ctx;
	entry_t link;
	char* path = dest_path(x, e->dir, e->name);

	if (e->is_dir) {
		make_parents(path, strlen(x->dest));
		make_dir(path);
		free(path);
		return;
	}
	/* Our own ldlinux.sys must not be replaced */
	if (e->dir[0] == 0 && x->r->has_syslinux && strcasecmp(e->name, "ldlinux.sys") == 0) {
		free(path);
		return;
	}
	if (e->symlink != NULL) {
		if (!resolve_link(x, e, &link)) {
			info("Skipping symbolic link %s/%s -> %s", e->dir, e->name, e->symlink);
			free(path);
			return;
		}
		e = &link;
	}
	make_parents(path, strlen(x->dest));
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) {
		if (errno != EEXIST)
			die("cannot create %s: %s", path, strerror(errno));
		warn("%s/%s clashes with another file name; skipped", e->dir, e->name);
		free(path);
		return;
	}
	copy_entry(&x->img, e, fd, path, &x->meter);
	if (close(fd) != 0)
		die("cannot write %s: %s", path, strerror(errno));
	set_mtime(path, e->mtime);
	x->meter.done += (e->size + 4095) / 4096 * 4096;
	progress("Extracting", x->meter.done, x->meter.total);

	if (e->size < 4 * MiB && (ends_with(e->name, ".cfg") || strcasecmp(e->name, "extlinux.conf") == 0 ||
		(strcasecmp(e->dir, "/loader/entries") == 0 && ends_with(e->name, ".conf")))) {
		bool patched = replace_in_file(path, x->iso_label, x->usb_label);
		if (x->rh8)
			patched |= replace_in_file(path, "inst.stage2", "inst.repo");
		if (patched)
			info("Patched %s/%s", e->dir, e->name);
	}
	free(path);
}

static void copy_file(const char* from, const char* to)
{
	size_t len;
	uint8_t* buf = load_file(from, &len);
	int fd = open(to, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd >= 0) {
		write_all(fd, buf, len, to);
		if (close(fd) != 0)
			die("cannot write %s: %s", to, strerror(errno));
	}
	free(buf);
}

/* Point syslinux at the configuration file the image uses */
static void write_syslinux_cfg(const extract_t* x)
{
	const char* cfg = x->r->cfg_path;
	char* path = xasprintf("%s/syslinux.cfg", x->dest);
	bool overwrite = strstr(cfg, "/loader/isolinux.cfg") != NULL;
	FILE* f;

	if (strcasecmp(cfg, "/syslinux.cfg") == 0 || (!overwrite && access(path, F_OK) == 0)) {
		free(path);
		return;
	}
	f = fopen(path, "w");
	if (f == NULL)
		die("cannot create %s: %s", path, strerror(errno));
	char* dir = strdup(cfg);
	char* slash = strrchr(dir, '/');
	fprintf(f, "DEFAULT loadconfig\n\nLABEL loadconfig\n  CONFIG %s\n", cfg);
	if (slash != NULL && slash != dir) {
		*slash = 0;
		fprintf(f, "  APPEND %s/\n", dir);
	}
	if (fclose(f) != 0)
		die("cannot write %s: %s", path, strerror(errno));
	free(dir);
	free(path);
}

/* Some images only carry their EFI boot files inside a FAT image */
static void extract_efi_img(const extract_t* x)
{
	char* rel = xasprintf("%s", x->r->efi_img);
	sanitize(rel);
	char* img = xasprintf("%s%s", x->dest, rel);
	char* dest = xasprintf("%s/", x->dest);

	info("Extracting EFI boot files from %s", x->r->efi_img);
	if (!have_tool("mcopy") || try_run((const char* const[]){ "mcopy", "-s", "-n", "-i", img, "::/EFI",
		dest, NULL }, NULL) != 0)
		warn("could not extract them (is mtools installed?); the drive may not boot with UEFI");
	free(rel);
	free(img);
	free(dest);
}

void iso_extract(const char* iso, const iso_report* r, const char* dest, const char* usb_label)
{
	extract_t x = { .r = r, .dest = dest, .meter.total = r->total_size };
	const char* base = strrchr(iso, '/');

	x.iso_label = escape_spaces(r->label);
	x.usb_label = escape_spaces(usb_label);
	/* Without a label on either side, there is nothing to rewrite */
	if (x.usb_label[0] == 0)
		x.iso_label[0] = 0;
	x.rh8 = is_rh8_derivative(r->label) && strstr(base ? base : iso, "netinst") == NULL;
	x.img.visit = extract_visit;
	x.img.ctx = &x;
	walk_image(&x.img, iso, extract_mask, NULL, 0);

	if (r->has_syslinux) {
		/* EFI syslinux looks for syslinux.cfg, not isolinux.cfg */
		char* from = xasprintf("%s/EFI/boot/isolinux.cfg", dest);
		char* to = xasprintf("%s/EFI/boot/syslinux.cfg", dest);
		if (access(from, F_OK) == 0)
			copy_file(from, to);
		free(from);
		free(to);
		write_syslinux_cfg(&x);
	}
	if (!r->has_efi && r->efi_img[0] != 0)
		extract_efi_img(&x);
	free(x.iso_label);
	free(x.usb_label);
}
