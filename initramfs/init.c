// SPDX-License-Identifier: GPL-2.0
/* Stage 1 init: list bound platform devices and keep the screen alive. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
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
 * MT6753 core power control (SPM block). The stock 3.18 kernel asks the
 * firmware to start a core (PSCI CPU_ON) and then powers the core on itself
 * (spm_mtcmos_ctrl_cpuN). Mainline only does the first half, so do the rest
 * here. Register offsets and bits come from the stock MT6735/MT6753 sources.
 */
#define SPM_BASE		0x10006000UL
#define SPM_POWERON_CONFIG	0x000
#define SPM_PWR_STATUS		0x60c
#define SPM_PWR_STATUS_2ND	0x610

#define PWR_RST_B		(1u << 0)
#define PWR_ISO			(1u << 1)
#define PWR_ON			(1u << 2)
#define PWR_ON_2ND		(1u << 3)
#define PWR_CLK_DIS		(1u << 4)
#define SRAM_CKISO		(1u << 5)
#define SRAM_ISOINT_B		(1u << 6)

static volatile uint32_t *spm;

static uint32_t rd(unsigned int off)
{
	return spm[off / 4];
}

static void wr(unsigned int off, uint32_t val)
{
	spm[off / 4] = val;
	__sync_synchronize();
}

static void set_bits(unsigned int off, uint32_t bits)
{
	wr(off, rd(off) | bits);
}

static void clr_bits(unsigned int off, uint32_t bits)
{
	wr(off, rd(off) & ~bits);
}

/* Wait until (reg & mask) == want; never loop forever */
static int wait_bits(unsigned int off, uint32_t mask, uint32_t want)
{
	int i;

	for (i = 0; i < 1000; i++) {
		if ((rd(off) & mask) == want)
			return 0;
		usleep(100);
	}
	printf("SPM timeout: reg 0x%x = 0x%x\n", off, rd(off));
	return -1;
}

/* Power up one domain: core or cluster top */
static int domain_on(unsigned int con, uint32_t status,
		     unsigned int pdn, uint32_t pdn_clear, uint32_t pdn_ack)
{
	set_bits(con, PWR_ON);
	usleep(10);
	set_bits(con, PWR_ON_2ND);
	if (wait_bits(SPM_PWR_STATUS, status, status) ||
	    wait_bits(SPM_PWR_STATUS_2ND, status, status))
		return -1;
	clr_bits(con, PWR_ISO);
	clr_bits(pdn, pdn_clear);
	if (wait_bits(pdn, pdn_ack, 0))
		return -1;
	usleep(10);
	set_bits(con, SRAM_ISOINT_B);
	usleep(1);
	clr_bits(con, SRAM_CKISO);
	clr_bits(con, PWR_CLK_DIS);
	set_bits(con, PWR_RST_B);
	return 0;
}

static int core_power_on(int cpu)
{
	/* PWR_STATUS bits of cpu0..cpu7 */
	static const uint32_t status[8] = {
		1u << 13, 1u << 12, 1u << 11, 1u << 10,
		1u << 20, 1u << 19, 1u << 18, 1u << 17,
	};
	int n = cpu & 3;

	wr(SPM_POWERON_CONFIG, (0xb16u << 16) | 1);

	if (cpu < 4)	/* boot cluster: one L1 control register per core */
		return domain_on(0x218 + (n - 1) * 4, status[cpu],
				 0x264 + (n - 1) * 8, 1u << 0, 1u << 8);

	/* second cluster: power its top (and L2) first */
	if (!(rd(SPM_PWR_STATUS) & (1u << 16)) &&
	    domain_on(0x2b0, 1u << 16, 0x2b8, (1u << 2) | (1u << 0), 1u << 0))
		return -1;
	return domain_on(0x2a0 + n * 4, status[cpu],
			 0x2b4, (1u << (4 + n)) | (1u << n), 1u << (16 + n));
}

static int spm_map(void)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	void *m;

	if (fd < 0)
		return -1;
	m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, SPM_BASE);
	close(fd);
	if (m == MAP_FAILED)
		return -1;
	spm = m;
	return 0;
}

/*
 * The kernel boots with maxcpus=1. Start the other cores one at a time, so
 * that if one of them resets the board we know which one it was.
 */
static void online_cpus(void)
{
	char path[64];
	int cpu, fd, ok;
	pid_t pid;

	if (spm_map()) {
		printf("SMP test: cannot map SPM (%s)\n", strerror(errno));
		return;
	}
	for (cpu = 1; cpu < 8; cpu++) {
		report("SMP test: starting cpu%d\n", cpu);
		printf("SPM power status 0x%x\n", rd(SPM_PWR_STATUS));
		sleep(2);

		/*
		 * The write below blocks while the kernel waits for the core,
		 * so a child powers the core shortly after CPU_ON was sent.
		 */
		pid = fork();
		if (!pid) {
			usleep(200000);
			_exit(core_power_on(cpu) ? 1 : 0);
		}
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
		fd = open(path, O_WRONLY);
		ok = fd >= 0 && write(fd, "1", 1) == 1;
		if (fd >= 0)
			close(fd);
		if (pid > 0)
			waitpid(pid, NULL, 0);
		report(ok ? "SMP test: cpu%d is online\n" : "SMP test: cpu%d FAILED\n", cpu);
		sleep(1);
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
