/* Rufus for Linux - command line */
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>

#include "common.h"

static void usage(FILE* f)
{
	fprintf(f,
		"rufus-cli - create bootable USB drives (Linux port of Rufus)\n\n"
		"  rufus-cli list [--all]\n"
		"  rufus-cli freedos TARGET [--label NAME]          FreeDOS boot drive (BIOS, US keyboard)\n"
		"  rufus-cli format TARGET [--fs FS] [--label NAME] [--scheme mbr|gpt]\n"
		"  rufus-cli write  TARGET IMAGE [--no-verify]      copy a disk image or isohybrid as is\n"
		"  rufus-cli create TARGET ISO [--fs fat32|ntfs] [--label NAME] [--scheme mbr|gpt] [--uefi-only]\n\n"
		"TARGET is a whole disk such as /dev/sdb. All of its content is destroyed.\n"
		"FS is fat32 (default), ntfs, exfat, ext2, ext3 or ext4.\n\n"
		"  --unmount         unmount the target's partitions instead of refusing\n"
		"  --yes             don't ask for confirmation\n"
		"  --force-non-usb   allow a disk that is not on USB (never the system disk)\n"
		"  --image           TARGET is a disk image file of the wanted size\n"
		"  --allow-loop      allow loop devices (testing)\n");
}

static bool has_room(const target_t* t, uint64_t need)
{
	return t->size > 64 * MiB && need < t->size - 64 * MiB;
}

int main(int argc, char** argv)
{
	enum { O_ALL = 1000, O_FS, O_LABEL, O_SCHEME, O_NOVERIFY, O_UEFI, O_UNMOUNT, O_YES, O_FORCE, O_IMAGE, O_LOOP, O_PORCELAIN, O_FRONT, O_DISKSEQ };
	static const struct option options[] = {
		{ "all", no_argument, NULL, O_ALL }, { "fs", required_argument, NULL, O_FS },
		{ "label", required_argument, NULL, O_LABEL }, { "scheme", required_argument, NULL, O_SCHEME },
		{ "no-verify", no_argument, NULL, O_NOVERIFY }, { "uefi-only", no_argument, NULL, O_UEFI },
		{ "unmount", no_argument, NULL, O_UNMOUNT }, { "yes", no_argument, NULL, O_YES },
		{ "force-non-usb", no_argument, NULL, O_FORCE }, { "image", no_argument, NULL, O_IMAGE },
		{ "allow-loop", no_argument, NULL, O_LOOP }, { "help", no_argument, NULL, 'h' },
		{ "porcelain", no_argument, NULL, O_PORCELAIN }, { "front-end", no_argument, NULL, O_FRONT },
		{ "diskseq", required_argument, NULL, O_DISKSEQ },
		{ NULL, 0, NULL, 0 }
	};
	target_t t = { 0 };
	const char* label = NULL;
	bool all = false, porcelain = false, verify = true, uefi_only = false, fs_set = false;
	scheme_t scheme = SCHEME_MBR;
	fs_t fs = FS_FAT32;
	int c;

	while ((c = getopt_long(argc, argv, "h", options, NULL)) != -1) {
		switch (c) {
		case O_ALL: all = true; break;
		case O_FS: fs = parse_fs(optarg); fs_set = true; break;
		case O_LABEL: label = optarg; break;
		case O_SCHEME:
			if (strcasecmp(optarg, "gpt") == 0)
				scheme = SCHEME_GPT;
			else if (strcasecmp(optarg, "mbr") != 0)
				die("unknown partition scheme '%s'", optarg);
			break;
		case O_NOVERIFY: verify = false; break;
		case O_UEFI: uefi_only = true; break;
		case O_UNMOUNT: t.unmount = true; break;
		case O_YES: t.assume_yes = true; break;
		case O_FORCE: t.force_non_usb = true; break;
		case O_IMAGE: t.is_image = true; break;
		case O_LOOP: t.allow_loop = true; break;
		case O_PORCELAIN: porcelain = true; break;
		case O_FRONT: front_end = true; break;
		case O_DISKSEQ: t.diskseq = strtoull(optarg, NULL, 10); break;
		case 'h': usage(stdout); return 0;
		default: usage(stderr); return 2;
		}
	}
	/* If the front end goes away, finish cleaning up instead of dying on output */
	if (front_end)
		signal(SIGPIPE, SIG_IGN);
	argc -= optind;
	argv += optind;
	if (argc < 1) {
		usage(stderr);
		return 2;
	}

	/* System tools such as sfdisk live in sbin. A privileged run uses a fixed PATH */
	if (geteuid() == 0)
		setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
	else {
		char* path = xasprintf("%s:/usr/sbin:/sbin", getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
		setenv("PATH", path, 1);
		free(path);
	}

	const char* cmd = argv[0];
	if (strcmp(cmd, "list") == 0 && argc == 1) {
		list_devices(all, porcelain);
		return 0;
	}
	bool format = strcmp(cmd, "format") == 0 && argc == 2;
	bool write = strcmp(cmd, "write") == 0 && argc == 3;
	bool create = strcmp(cmd, "create") == 0 && argc == 3;
	bool freedos = strcmp(cmd, "freedos") == 0 && argc == 2;
	if (!format && !write && !create && !freedos) {
		usage(stderr);
		return 2;
	}
	t.path = argv[1];
	t.source = write || create ? argv[2] : NULL;
	if (!t.is_image && geteuid() != 0)
		die("root privileges are needed to write to a device (try sudo)");

	if (write) {
		struct stat st;
		if (stat(t.source, &st) != 0 || !S_ISREG(st.st_mode))
			die("%s is not a readable file", t.source);
		open_target(&t);
		write_image(&t, t.source, verify);
		sync();
		info("Done.");
		return 0;
	}

	/* Check everything that can be checked before anything is erased */
	if (!have_tool("sfdisk"))
		die("sfdisk is not installed");

	partition_t data, esp;
	char volume_label[64];

	if (format) {
		check_fs_tool(fs);
		open_target(&t);
		make_label(volume_label, sizeof(volume_label), label ? label : "", fs);
		partition_disk(&t, scheme, fs, false, &data, &esp);
		format_partition(&t, &data, fs, volume_label);
		sync();
		info("Done.");
		return 0;
	}

	if (freedos) {
		if (scheme != SCHEME_MBR || fs != FS_FAT32)
			die("FreeDOS drives are always MBR and FAT32");
		check_fs_tool(FS_FAT32);
		if (t.is_image && !have_tool("mcopy"))
			die("mtools is needed for --image");
		check_freedos_files();
		open_target(&t);
		make_label(volume_label, sizeof(volume_label), label ? label : "FREEDOS", FS_FAT32);
		partition_disk(&t, SCHEME_MBR, FS_FAT32, false, &data, &esp);
		format_partition(&t, &data, FS_FAT32, volume_label);
		write_mbr_code(&t, SCHEME_MBR, false);
		write_freedos_pbr(&t, &data);
		volume_t dos;
		volume_open(&dos, &t, &data, FS_FAT32);
		install_freedos(dos.dir);
		volume_close(&dos);
		sync();
		info("Done.");
		return 0;
	}

	static iso_report r;
	info("Analysing %s", t.source);
	iso_scan(t.source, &r);
	info("  Label '%s', %llu MiB%s%s%s%s", r.label, (unsigned long long)((r.total_size + MiB - 1) / MiB), r.is_windows ? ", Windows" : "",
		r.has_efi || r.efi_img[0] ? ", UEFI" : "", r.has_syslinux ? ", syslinux" : "", r.has_grub ? ", GRUB" : "");
	if (!fs_set)
		fs = r.has_4gb_file ? FS_NTFS : FS_FAT32;
	if (fs != FS_FAT32 && fs != FS_NTFS)
		die("only fat32 and ntfs can be used to create a drive from an ISO");
	if (fs == FS_FAT32 && r.has_4gb_file)
		die("this image has a file over 4 GB, which FAT32 cannot hold; use --fs ntfs");
	if (fs == FS_NTFS && t.is_image)
		die("this needs NTFS, which is only supported on a block device, not with --image");

	bool efi = r.has_efi || r.efi_img[0] != 0;
	bool bios = !uefi_only && scheme == SCHEME_MBR;
	bool use_syslinux = bios && r.has_syslinux && fs == FS_FAT32;
	bool use_bootmgr = bios && !use_syslinux && r.has_bootmgr;
	bool uefi_ntfs = fs == FS_NTFS && efi;
	if (!efi && !use_syslinux && !use_bootmgr)
		die("there is no way to make this image bootable by extracting it; try 'write' instead");

	check_fs_tool(fs);
	if (t.is_image && !have_tool("mcopy"))
		die("mtools is needed for --image");
	if (use_syslinux || uefi_ntfs) {
		char* needed = res_path(uefi_ntfs ? "uefi/uefi-ntfs.img" : "syslinux/ldlinux_v6.sys");
		if (access(needed, R_OK) != 0)
			die("cannot read %s; set RUFUS_RES_DIR", needed);
		free(needed);
	}

	open_target(&t);
	if (!has_room(&t, r.total_size))
		die("the content of this image does not fit on %s", t.path);
	make_label(volume_label, sizeof(volume_label), label ? label : r.label, fs);
	if (bios && !use_syslinux && !use_bootmgr)
		warn("BIOS boot is not supported for this image; the drive will only boot with UEFI");

	partition_disk(&t, scheme, fs, uefi_ntfs, &data, &esp);
	format_partition(&t, &data, fs, volume_label);
	if (uefi_ntfs) {
		char* img = res_path("uefi/uefi-ntfs.img");
		info("Writing UEFI:NTFS");
		write_blob(&t, img, &esp);
		free(img);
	}
	if (use_syslinux || use_bootmgr)
		write_mbr_code(&t, scheme, use_syslinux);
	if (use_bootmgr)
		write_windows_pbr(&t, &data, fs);

	volume_t v;
	volume_open(&v, &t, &data, fs);
	iso_extract(t.source, &r, v.dir, volume_label);
	if (use_syslinux)
		install_syslinux(&t, &data, &r, v.dir);
	volume_close(&v);
	if (use_syslinux)
		install_syslinux(&t, &data, &r, NULL);
	sync();
	info("Done.");
	return 0;
}
