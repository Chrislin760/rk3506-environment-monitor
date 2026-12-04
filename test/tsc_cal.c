/**
 * @file    tsc_cal.c
 * @brief   TSC2046 标定工具（直接读 /dev/tsc2046，打印**原始 AD 值**）
 *
 * 为什么单独写一个：bd_test touch 打印的是 board.c 里已经映射过
 * （TOUCH_RAW_XMIN/XMAX 拉伸 + 钳位到 0~2047）的坐标，钳位之后
 * 真实边界信息就丢了，没法反推 TOUCH_RAW_* 该填多少。
 * 这个工具只读驱动原始值，不经过任何映射。
 *
 * 两个子命令：
 *   ./tsc_cal            四角标定，4 轮 × 8 秒，出 TOUCH_RAW_* 建议值
 *   ./tsc_cal drag       拖动测向，横向/纵向各 6 秒，判断 X/Y 轴与方向
 *   ./tsc_cal 6          四角标定，每轮 6 秒
 *   ./tsc_cal drag 8     拖动测向，每段 8 秒
 *
 * 注意：输出**全部用 ASCII**。板子串口终端编码是 GBK，打中文会变成
 * "锟斤拷"那种乱码，连摸哪个角都看不清，所以一律英文。
 *
 * 编译（虚拟机内）：
 *   arm-none-linux-gnueabihf-gcc -O2 -o tsc_cal tsc_cal.c -I../inc
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <stdint.h>

#include "tsc2046_uapi.h"

#define MAX_SAMPLE 4096

static struct tsc_report g_buf[MAX_SAMPLE];
static int g_cnt;

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int cmp_u16(const void *a, const void *b)
{
	unsigned short x = *(const unsigned short *)a;
	unsigned short y = *(const unsigned short *)b;

	return (x > y) - (x < y);
}

/* 取第 pct 百分位（pct = 2 表示 2%） */
static int percentile(unsigned short *arr, int n, int pct)
{
	int idx;

	if (n <= 0)
		return 0;
	qsort(arr, (size_t)n, sizeof(arr[0]), cmp_u16);
	idx = n * pct / 100;
	if (idx < 0)
		idx = 0;
	if (idx >= n)
		idx = n - 1;
	return arr[idx];
}

static int pct_x(int pct)
{
	static unsigned short a[MAX_SAMPLE];
	int i;

	for (i = 0; i < g_cnt; i++)
		a[i] = g_buf[i].x;
	return percentile(a, g_cnt, pct);
}

static int pct_y(int pct)
{
	static unsigned short a[MAX_SAMPLE];
	int i;

	for (i = 0; i < g_cnt; i++)
		a[i] = g_buf[i].y;
	return percentile(a, g_cnt, pct);
}

/* 求一段样本里某个轴的平均值，use_x=1 取 x，0 取 y */
static int mean_range(int from, int to, int use_x)
{
	int i, s = 0, c = 0;

	if (from < 0)
		from = 0;
	if (to > g_cnt)
		to = g_cnt;
	for (i = from; i < to; i++) {
		s += use_x ? g_buf[i].x : g_buf[i].y;
		c++;
	}
	return c ? s / c : 0;
}

static void countdown(int sec)
{
	int i;

	for (i = sec; i > 0; i--) {
		printf("  %d...\n", i);
		fflush(stdout);
		sleep(1);
	}
}

/* 采集 seconds 秒，返回拿到的按下样本数 */
static int capture(int fd, int seconds)
{
	long t0 = now_ms();
	int n = 0;

	g_cnt = 0;

	while (now_ms() - t0 < seconds * 1000L) {
		struct tsc_report r;
		ssize_t ret;

		ret = read(fd, &r, sizeof(r));
		if (ret == (ssize_t)sizeof(r)) {
			if (!r.pressed)
				continue;
			if (g_cnt < MAX_SAMPLE)
				g_buf[g_cnt++] = r;
			n++;
		} else if (ret < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				usleep(3000);
				continue;
			}
			perror("read");
			break;
		}
	}
	return n;
}

/* ---------------- 四角标定 ---------------- */

static void report_phase(const char *name, int n)
{
	int xmin, xmax, ymin, ymax;

	if (g_cnt < 20) {
		printf("  [%s] samples %d -- TOO FEW (finger not on panel, or driver dead)\n\n",
		       name, n);
		return;
	}

	xmin = pct_x(2);
	xmax = pct_x(98);
	ymin = pct_y(2);
	ymax = pct_y(98);

	printf("  [%s] samples %d\n", name, n);
	printf("       x raw %4d ~ %4d   (2%%~98%%: %4d ~ %4d)\n",
	       pct_x(0), pct_x(100), xmin, xmax);
	printf("       y raw %4d ~ %4d   (2%%~98%%: %4d ~ %4d)\n\n",
	       pct_y(0), pct_y(100), ymin, ymax);
}

/* ---------------- 拖动测向 ---------------- */

static void run_drag(int fd, int seconds, const char *title, const char *how)
{
	int n, m;
	int xs, xe, ys, ye;
	int xspan, yspan;
	int xdom;

	printf("=== %s ===\n", title);
	printf("  %s\n", how);
	countdown(3);
	printf("  >>> CAPTURING - drag now, one smooth slow stroke\n");
	fflush(stdout);
	n = capture(fd, seconds);
	printf("  <<< done\n");

	if (g_cnt < 20) {
		printf("  samples %d -- TOO FEW\n\n", n);
		return;
	}

	m = g_cnt / 6;
	if (m < 1)
		m = 1;

	xs = mean_range(0, m, 1);
	xe = mean_range(g_cnt - m, g_cnt, 1);
	ys = mean_range(0, m, 0);
	ye = mean_range(g_cnt - m, g_cnt, 0);

	xspan = pct_x(98) - pct_x(2);
	yspan = pct_y(98) - pct_y(2);

	printf("  samples %d\n", n);
	printf("  raw x: %4d -> %4d  (delta %+5d, travel %4d)\n",
	       xs, xe, xe - xs, xspan);
	printf("  raw y: %4d -> %4d  (delta %+5d, travel %4d)\n",
	       ys, ye, ye - ys, yspan);

	xdom = (xspan > yspan);
	printf("  ==> driven axis: raw %s  (x travel %d vs y travel %d)\n",
	       xdom ? "X" : "Y", xspan, yspan);
	if (xdom)
		printf("  ==> direction: raw X %s\n\n", (xe > xs) ? "INCREASES" : "DECREASES");
	else
		printf("  ==> direction: raw Y %s\n\n", (ye > ys) ? "INCREASES" : "DECREASES");
}

/* ---------------- main ---------------- */

static int do_quad(int fd, int seconds)
{
	static const char *names[4] = {
		"TL (top-left)", "TR (top-right)", "BL (bottom-left)", "BR (bottom-right)"
	};
	int i;
	int s_xmin = 4096, s_xmax = -1, s_ymin = 4096, s_ymax = -1;

	printf("TSC2046 4-corner calibration: 4 rounds, %d s each\n", seconds);
	printf("Each round: 3s countdown, then %d s capture.\n", seconds);
	printf("Use your FINGERTIP (not nail), press the very edge, do NOT slide.\n\n");

	for (i = 0; i < 4; i++) {
		int n;

		printf("=== Round %d/4 : %s ===\n", i + 1, names[i]);
		countdown(3);
		printf("  >>> CAPTURING - hold still\n");
		fflush(stdout);

		n = capture(fd, seconds);
		printf("  <<< done, you can release\n");
		report_phase(names[i], n);

		if (g_cnt >= 20) {
			int a, b, c, d;

			a = pct_x(2);
			b = pct_x(98);
			c = pct_y(2);
			d = pct_y(98);
			if (a < s_xmin) s_xmin = a;
			if (b > s_xmax) s_xmax = b;
			if (c < s_ymin) s_ymin = c;
			if (d > s_ymax) s_ymax = d;
		}
	}

	if (s_xmax < 0) {
		printf("no valid samples in 4 rounds, check: dmesg | tail -20\n");
		return 1;
	}

	printf("================ SUMMARY ================\n");
	printf("raw AD envelope over 4 corners (2%%~98%%):\n");
	printf("  x: %4d ~ %4d\n", s_xmin, s_xmax);
	printf("  y: %4d ~ %4d\n", s_ymin, s_ymax);
	printf("\nIf the four corners formed a proper rectangle, these go to board.c:\n\n");
	printf("#define TOUCH_RAW_XMIN  %4d\n", s_xmin);
	printf("#define TOUCH_RAW_XMAX  %4d\n", s_xmax);
	printf("#define TOUCH_RAW_YMIN  %4d\n", s_ymin);
	printf("#define TOUCH_RAW_YMAX  %4d\n", s_ymax);
	printf("\nIf the corners did NOT form a rectangle, run: ./tsc_cal drag\n");

	return 0;
}

static int do_drag(int fd, int seconds)
{
	printf("TSC2046 drag direction test: 2 strokes, %d s each\n", seconds);
	printf("Press with FINGERTIP, keep contact, do not lift during a stroke.\n\n");

	run_drag(fd, seconds, "STROKE 1/2 : HORIZONTAL",
		 "Drag from the LEFT edge to the RIGHT edge, straight and slow.");
	run_drag(fd, seconds, "STROKE 2/2 : VERTICAL",
		 "Drag from the TOP edge to the BOTTOM edge, straight and slow.");

	printf("================ HOW TO READ ================\n");
	printf("Stroke 1 tells which raw axis is HORIZONTAL on screen.\n");
	printf("Stroke 2 tells which raw axis is VERTICAL on screen.\n");
	printf("Normal panel  : stroke1 -> raw X increases rightward,\n");
	printf("                stroke2 -> raw Y increases downward.\n");
	printf("Swapped panel : stroke1 drives raw Y, stroke2 drives raw X\n");
	printf("                (touch flex mounted rotated 90 deg).\n");

	return 0;
}

int main(int argc, char **argv)
{
	int seconds;
	int fd;

	if (argc >= 2 && !strcmp(argv[1], "drag"))
		seconds = (argc >= 3) ? atoi(argv[2]) : 6;
	else
		seconds = (argc >= 2) ? atoi(argv[1]) : 8;

	if (seconds < 2 || seconds > 60) {
		printf("bad seconds %d, use 2~60\n", seconds);
		return 1;
	}

	fd = open("/dev/" TSC_DEV_NAME, O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		printf("open /dev/%s failed: %s\n", TSC_DEV_NAME, strerror(errno));
		printf("check module: lsmod | grep tsc2046\n");
		return 1;
	}

	if (argc >= 2 && !strcmp(argv[1], "drag")) {
		do_drag(fd, seconds);
		close(fd);
		return 0;
	}

	seconds = (argc >= 2) ? atoi(argv[1]) : 8;
	do_quad(fd, seconds);
	close(fd);
	return 0;
}
