/* Rufus for Linux - helpers */
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "common.h"

static void vmsg(const char* prefix, const char* fmt, va_list ap)
{
	fflush(stdout);
	fputs(prefix, stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
}

void info(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

void warn(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vmsg("warning: ", fmt, ap);
	va_end(ap);
}

_Noreturn void die(const char* fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vmsg("error: ", fmt, ap);
	va_end(ap);
	exit(EXIT_FAILURE);
}

char* xasprintf(const char* fmt, ...)
{
	char* s;
	va_list ap;
	va_start(ap, fmt);
	if (vasprintf(&s, fmt, ap) < 0)
		die("out of memory");
	va_end(ap);
	return s;
}

int try_run(const char* const argv[], const char* input)
{
	int fds[2] = { -1, -1 }, status;
	pid_t pid;

	fflush(NULL);
	if (input != NULL && pipe(fds) != 0)
		die("pipe: %s", strerror(errno));
	pid = fork();
	if (pid < 0)
		die("fork: %s", strerror(errno));
	if (pid == 0) {
		if (input != NULL) {
			dup2(fds[0], STDIN_FILENO);
			close(fds[0]);
			close(fds[1]);
		}
		execvp(argv[0], (char* const*)argv);
		fprintf(stderr, "error: cannot run %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	if (input != NULL) {
		close(fds[0]);
		signal(SIGPIPE, SIG_IGN);
		write_all(fds[1], input, strlen(input), argv[0]);
		close(fds[1]);
	}
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			die("waitpid: %s", strerror(errno));
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void run(const char* const argv[], const char* input)
{
	int r = try_run(argv, input);
	if (r != 0)
		die("%s failed (status %d)", argv[0], r);
}

bool have_tool(const char* name)
{
	const char* path = getenv("PATH");
	char* copy = strdup(path != NULL ? path : "/usr/bin:/bin");
	bool found = false;

	for (char* save = NULL, *d = strtok_r(copy, ":", &save); d != NULL && !found; d = strtok_r(NULL, ":", &save)) {
		char* full = xasprintf("%s/%s", d, name);
		found = (access(full, X_OK) == 0);
		free(full);
	}
	free(copy);
	return found;
}

bool front_end;

static void check_cancel(void)
{
	struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };

	if (poll(&p, 1, 0) > 0)
		die("cancelled");
}

void progress(const char* what, uint64_t done, uint64_t total)
{
	static int last = -1;
	int pct = total ? (int)(done * 100 / total) : 100;

	if (front_end)
		check_cancel();
	if (pct > 100)
		pct = 100;
	if (pct == last)
		return;
	last = pct;
	if (front_end)
		printf("@PROGRESS %d %s\n", pct, what);
	else if (isatty(STDOUT_FILENO))
		printf("\r%s: %3d%%%s", what, pct, pct == 100 ? "\n" : "");
	else if (pct % 10 == 0)
		printf("%s: %d%%\n", what, pct);
	fflush(stdout);
	if (pct == 100)
		last = -1;
}

void write_all(int fd, const void* buf, size_t len, const char* what)
{
	const char* p = buf;
	while (len > 0) {
		ssize_t n = write(fd, p, len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			die("write to %s failed: %s", what, n < 0 ? strerror(errno) : "short write");
		p += n;
		len -= (size_t)n;
	}
}

static int remove_entry(const char* path, const struct stat* st, int type, struct FTW* ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

void remove_tree(const char* path)
{
	nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
}

/* Private scratch directory. Use TMPDIR to move it off a small tmpfs */
char* temp_dir(void)
{
	const char* base = getenv("TMPDIR");
	char* dir = xasprintf("%s/rufus-XXXXXX", base != NULL ? base : "/var/tmp");
	if (mkdtemp(dir) == NULL)
		die("cannot create temporary directory %s: %s", dir, strerror(errno));
	return dir;
}

char* res_path(const char* relative)
{
	const char* base = getenv("RUFUS_RES_DIR");
	/* Should the binary ever be setuid, ignore the caller's environment */
	if (base == NULL || geteuid() != getuid())
		base = RUFUS_RES_DIR;
	return xasprintf("%s/%s", base, relative);
}

uint8_t* load_file(const char* path, size_t* len)
{
	struct stat st;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	uint8_t* buf;
	size_t done = 0;

	if (fd < 0 || fstat(fd, &st) != 0)
		die("cannot open %s: %s", path, strerror(errno));
	buf = malloc((size_t)st.st_size + 1);
	if (buf == NULL)
		die("out of memory");
	while (done < (size_t)st.st_size) {
		ssize_t n = read(fd, buf + done, (size_t)st.st_size - done);
		if (n <= 0)
			die("cannot read %s", path);
		done += (size_t)n;
	}
	close(fd);
	buf[done] = 0;
	*len = done;
	return buf;
}
