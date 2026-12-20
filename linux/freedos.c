/*
 * Rufus for Linux - FreeDOS files.
 * The layout follows ExtractFreeDOS() in src/dos.c and SetDOSLocale() in
 * src/dos_locale.c, Copyright © Pete Batard <pete@akeo.ie>, GPL v3 or later.
 * Only the US keyboard and code page 437 are set up.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "common.h"

/* The first two go to the root, the others to LOCALE */
static const char* const files[] = { "COMMAND.COM", "KERNEL.SYS", "DISPLAY.EXE", "KEYB.EXE", "MODE.COM",
	"KEYBOARD.SYS", "KEYBRD2.SYS", "KEYBRD3.SYS", "KEYBRD4.SYS", "EGA.CPX", "EGA2.CPX", "EGA3.CPX",
	"EGA4.CPX", "EGA5.CPX", "EGA6.CPX", "EGA7.CPX", "EGA8.CPX", "EGA9.CPX", "EGA10.CPX", "EGA11.CPX",
	"EGA12.CPX", "EGA13.CPX", "EGA14.CPX", "EGA15.CPX", "EGA16.CPX", "EGA17.CPX", "EGA18.CPX" };
#define NB_FILES (sizeof(files) / sizeof(files[0]))

static char* source_path(size_t i)
{
	char* relative = xasprintf("freedos/%s", files[i]);
	char* path = res_path(relative);
	free(relative);
	return path;
}

/* Called before anything is erased */
void check_freedos_files(void)
{
	for (size_t i = 0; i < NB_FILES; i++) {
		char* path = source_path(i);
		if (access(path, R_OK) != 0)
			die("cannot read %s; set RUFUS_RES_DIR", path);
		free(path);
	}
}

static void write_file(const char* path, const void* data, size_t len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0)
		die("cannot create %s: %s", path, strerror(errno));
	write_all(fd, data, len, path);
	if (close(fd) != 0)
		die("cannot write %s: %s", path, strerror(errno));
}

void install_freedos(const char* dir)
{
	static const char autoexec[] = "@echo off\r\nset PATH=.;\\;\\LOCALE\r\n"
		"echo Using US keyboard with US codepage [437]\r\n";
	char* locale = xasprintf("%s/LOCALE", dir);

	info("Copying FreeDOS");
	if (mkdir(locale, 0755) != 0)
		die("cannot create %s: %s", locale, strerror(errno));
	for (size_t i = 0; i < NB_FILES; i++) {
		size_t len;
		char* from = source_path(i);
		char* to = xasprintf("%s/%s", i < 2 ? dir : locale, files[i]);
		uint8_t* data = load_file(from, &len);

		write_file(to, data, len);
		if (i < 2)
			set_hidden(to);
		progress("Copying", i + 1, NB_FILES);
		free(data);
		free(from);
		free(to);
	}
	char* path = xasprintf("%s/AUTOEXEC.BAT", dir);
	write_file(path, autoexec, sizeof(autoexec) - 1);
	free(path);
	free(locale);
}
