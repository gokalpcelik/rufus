/*
 * Rufus for Linux - shared declarations
 * Copyright © 2026 gokalpcelik
 * License: GPL v3 or later (see ../LICENSE.txt)
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#define MiB (1024ULL * 1024ULL)
#define GiB (1024ULL * MiB)
#define SECTOR 512ULL	/* 4Kn drives are refused, see device.c */

/* util.c */
/* Machine readable progress; anything received on stdin, or its end, cancels */
extern bool front_end;
void info(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* Report an error and exit, running the registered cleanups */
_Noreturn void die(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* Run argv[0] (no shell), optionally feeding 'input' to its stdin; die on failure */
void run(const char* const argv[], const char* input);
/* Same, but return the exit status instead of dying */
int try_run(const char* const argv[], const char* input);
bool have_tool(const char* name);
void progress(const char* what, uint64_t done, uint64_t total);
void write_all(int fd, const void* buf, size_t len, const char* what);
char* xasprintf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
char* temp_dir(void);
void remove_tree(const char* path);
char* res_path(const char* relative);
uint8_t* load_file(const char* path, size_t* len);

/* device.c */
typedef struct {
	char name[64];		/* kernel name, e.g. "sdb" */
	char model[128];
	uint64_t size;
	unsigned sector_size;
	bool removable, usb, readonly, system;
	uint64_t diskseq;	/* changes whenever a medium is attached */
} disk_info;

typedef struct {
	const char* path;
	const char* source;	/* image being read, which must not be on the target */
	bool is_image;		/* regular file instead of a block device */
	bool force_non_usb, allow_loop, unmount, assume_yes;
	disk_info info;
	uint64_t size;
	uint64_t diskseq;	/* if set, the disk must still have this sequence number */
} target_t;

void list_devices(bool all, bool porcelain);
/* Run every safety check and ask for confirmation; die if the target must not be touched */
void open_target(target_t* t);

/* disk.c */
typedef enum { FS_FAT32, FS_NTFS, FS_EXFAT, FS_EXT2, FS_EXT3, FS_EXT4 } fs_t;
typedef enum { SCHEME_MBR, SCHEME_GPT } scheme_t;

typedef struct {
	uint64_t offset, size;	/* bytes */
} partition_t;

fs_t parse_fs(const char* name);
const char* fs_name(fs_t fs);
void check_fs_tool(fs_t fs);
/* Create one data partition, plus a small UEFI:NTFS partition at the end if requested */
void partition_disk(const target_t* t, scheme_t scheme, fs_t fs, bool uefi_ntfs,
	partition_t* data, partition_t* esp);
void format_partition(const target_t* t, const partition_t* p, fs_t fs, const char* label);
/* Block device node of partition 'num' (1 based) */
char* partition_node(const target_t* t, int num);
void make_label(char* out, size_t size, const char* in, fs_t fs);

/* A formatted partition made accessible as a directory */
typedef struct {
	const target_t* t;
	partition_t part;
	fs_t fs;
	char* dir;
	bool mounted;
} volume_t;

void volume_open(volume_t* v, const target_t* t, const partition_t* p, fs_t fs);
void volume_close(volume_t* v);

/* image.c */
void write_image(const target_t* t, const char* image, bool verify);
void write_blob(const target_t* t, const char* path, const partition_t* p);

/* iso.c */
typedef struct {
	char label[192];
	bool has_efi, has_bootmgr, has_bootmgr_efi, has_syslinux, has_grub, has_4gb_file, is_windows;
	bool has_ldlinux_c32;
	uint16_t sl_version;		/* major << 8 | minor, 0 if unknown */
	char cfg_path[512];		/* syslinux configuration file to use */
	char efi_img[512];		/* El Torito style EFI image found inside the ISO */
	uint64_t total_size;
} iso_report;

void iso_scan(const char* iso, iso_report* r);
void iso_extract(const char* iso, const iso_report* r, const char* dest, const char* usb_label);

/* freedos.c */
void check_freedos_files(void);
void install_freedos(const char* dir);

/* boot.c */
void write_mbr_code(const target_t* t, scheme_t scheme, bool syslinux);
void write_windows_pbr(const target_t* t, const partition_t* p, fs_t fs);
void write_freedos_pbr(const target_t* t, const partition_t* p);
/* Set the hidden and system attributes, where the volume is a mounted FAT one */
void set_hidden(const char* path);
void install_syslinux(const target_t* t, const partition_t* p, const iso_report* r, const char* dir);
