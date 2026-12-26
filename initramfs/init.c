// SPDX-License-Identifier: GPL-2.0
/* Stage 1 init: list bound platform devices and keep the screen alive. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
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

/* Short message to the screen/kernel log and straight to the USB serial port */
static void report(const char *fmt, int cpu)
{
	char msg[128];
	int fd, n;

	n = snprintf(msg, sizeof(msg), fmt, cpu);
	printf("%s", msg);
	fd = open("/dev/ttyGS0", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	if (fd < 0)
		return;
	if (write(fd, msg, n) == n)
		if (write(fd, "\r", 1) < 0)
			printf("tty write failed\n");
	close(fd);
}

/*
 * The kernel boots with maxcpus=1. Start the other cores one at a time, so
 * that if one of them resets the board we know which one it was.
 */
static void online_cpus(void)
{
	char path[64];
	int cpu, fd, ok;

	for (cpu = 1; cpu < 8; cpu++) {
		report("SMP test: starting cpu%d\n", cpu);
		sleep(3);
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
		fd = open(path, O_WRONLY);
		ok = fd >= 0 && write(fd, "1", 1) == 1;
		if (fd >= 0)
			close(fd);
		report(ok ? "SMP test: cpu%d is online\n" : "SMP test: cpu%d FAILED\n", cpu);
		sleep(2);
	}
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

/* Try to mount a partition read-only and list its top level */
static void probe_fs(const char *dev, const char *dir)
{
	static const char *const types[] = { "ext4", "f2fs", NULL };
	struct dirent *e;
	DIR *d;
	int i, n = 0;

	mkdir(dir, 0755);
	for (i = 0; types[i]; i++)
		if (!mount(dev, dir, types[i], MS_RDONLY, NULL))
			break;
	if (!types[i]) {
		printf("probe %s: mount failed (%s)\n", dev, strerror(errno));
		return;
	}
	printf("probe %s: mounted as %s (ro)\n", dev, types[i]);
	d = opendir(dir);
	while (d && (e = readdir(d)) && n++ < 25)
		printf("  %s\n", e->d_name);
	if (d)
		closedir(d);
	umount(dir);
}

static void probe_binder(void)
{
	mkdir("/binderfs", 0755);
	if (mount("binder", "/binderfs", "binder", 0, NULL))
		printf("binderfs: mount failed (%s)\n", strerror(errno));
	else
		printf("binderfs: mounted OK\n");
}

int main(void)
{
	struct utsname u;
	int s;

	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	/* Send our messages to the kernel log so they reach the USB serial log too */
	if (!freopen("/dev/kmsg", "w", stdout))
		freopen("/dev/console", "w", stdout);
	setvbuf(stdout, NULL, _IONBF, 0);
	uname(&u);
	printf("\n\n*** E15 MAINLINE IS ALIVE: Linux %s %s ***\n\n", u.release, u.machine);
	list_bound();
	for (s = 0;; s += 5) {
		if (s % 30 == 0)
			printf("alive for %d s\n", s);
		if (s == 10) {
			probe_binder();
			probe_fs("/dev/mmcblk0p23", "/mnt_system");
			probe_fs("/dev/mmcblk0p22", "/mnt_vendor");
			probe_fs("/dev/mmcblk0p25", "/mnt_data");
		}
		if (s == 40) {
			online_cpus();
			usb_log();
		}
		/* dump the full log over USB only now and then, to keep pastes short */
		if (s == 25 || (s >= 60 && s % 60 == 0))
			usb_log();
		sleep(5);
	}
}
