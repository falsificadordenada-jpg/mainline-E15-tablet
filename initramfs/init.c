// SPDX-License-Identifier: GPL-2.0
/* Stage 1 init: list bound platform devices and keep the screen alive. */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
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

/* Copy the kernel log to the USB serial port (if a PC has it open) */
static void usb_log(void)
{
	char rec[1024];
	ssize_t n;
	int out = open("/dev/ttyGS0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	int in = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);

	if (out < 0 || in < 0)
		goto out;
	if (write(out, "\r\n=== E15 log ===\r\n", 19) < 0)
		goto out;
	while ((n = read(in, rec, sizeof(rec) - 1)) > 0) {
		rec[n] = 0;
		if (write(out, rec, n) < 0)
			break;
		if (write(out, "\r", 1) < 0)
			break;
	}
out:
	if (in >= 0)
		close(in);
	if (out >= 0)
		close(out);
}

static void list_bound(void)
{
	char path[512], target[512];
	struct dirent *e;
	DIR *d = opendir("/sys/bus/platform/devices");

	if (!d)
		return;
	while ((e = readdir(d))) {
		ssize_t n;

		snprintf(path, sizeof(path), "/sys/bus/platform/devices/%s/driver", e->d_name);
		n = readlink(path, target, sizeof(target) - 1);
		if (n < 0)
			continue;
		target[n] = 0;
		printf("bound: %s -> %s\n", e->d_name, strrchr(target, '/') + 1);
	}
	closedir(d);
}

int main(void)
{
	struct utsname u;
	int s;

	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	setvbuf(stdout, NULL, _IONBF, 0);
	uname(&u);
	printf("\n\n*** E15 MAINLINE IS ALIVE: Linux %s %s ***\n\n", u.release, u.machine);
	list_bound();
	for (s = 0;; s += 5) {
		printf("alive for %d s\n", s);
		if (s == 10) {
			printf("--- /proc/partitions ---\n");
			dump("/proc/partitions");
		}
		usb_log();
		sleep(5);
	}
}
