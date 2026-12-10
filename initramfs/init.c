// SPDX-License-Identifier: GPL-2.0
/* Stage 0 init: prove that userspace runs and keep the screen alive. */
#include <fcntl.h>
#include <stdio.h>
#include <sys/mount.h>
#include <sys/utsname.h>
#include <unistd.h>

static void dump(const char *path)
{
	char buf[512];
	ssize_t n;
	int fd = open(path, O_RDONLY);

	if (fd < 0)
		return;
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		if (write(1, buf, n) != n)
			break;
	close(fd);
}

int main(void)
{
	struct utsname u;
	int s;

	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	setvbuf(stdout, NULL, _IONBF, 0);
	uname(&u);
	printf("\n\n*** E15 MAINLINE IS ALIVE: Linux %s %s ***\n\n", u.release, u.machine);
	dump("/proc/meminfo");
	for (s = 0;; s += 5) {
		printf("alive for %d s\n", s);
		sleep(5);
	}
}
