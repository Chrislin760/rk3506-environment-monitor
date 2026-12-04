/**
 * @file    touch.c
 * @brief   SPI 触摸屏采集（用户态，读 /dev/tsc2046）
 * @note    对应任务书 表3-1 驱动层交付物「touch.c」
 *          平台：vanxoak-hd-rk3506g-hmi-nand-v1，Linux 6.1.118
 *
 * 实现路径：
 *   /dev/tsc2046 —— 本组自写的 tsc2046_spi.ko，SPI1 CS0，
 *   返回原始 12 位 AD 值 0~4095（结构见 inc/tsc2046_uapi.h）。
 *
 * 抬手判定不在这一层做：
 *   本板 PENIRQ 没有外部上拉，驱动只能用 PD=11 让芯片常开才读得到坐标，
 *   而 PD=11 会硬件关掉 PENIRQ 输出。所以驱动改用 Z1 测接触电阻判抬手，
 *   低于阈值就推一个 pressed=0 的样本上来。这里只认 pressed 位。
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include "board_internal.h"
#include "tsc2046_uapi.h"

#define TOUCH_NODE       "/dev/" TSC_DEV_NAME

/*
 * 触摸标定（2026-11-28 在本板实测，用 test/tsc_cal.c）
 *
 * 一、为什么不能简单右移
 *   电阻屏的 AD 值和物理位置不是 1:1：面板引脚有串联电阻，驱动电压在整块
 *   玻璃上落不满，实测只用到 ADC 量程的四成多。所以必须用「贴边实测的极值」
 *   做线性拉伸。
 *
 * 二、为什么 x 和 y 要交叉（本板实测结论）
 *   触摸软排线相对屏幕旋转了 90°，驱动报上来的 raw x 其实是屏幕的**纵向**，
 *   raw y 才是**横向**，而且 raw y 是反的（左大右小）。
 *   证据是 2026-11-28 的拖动测向（./tsc_cal drag）：
 *     水平拖（左→右）：raw y 变化 1377，raw x 只变化 412  → 横向由 raw y 决定
 *     垂直拖（上→下）：raw x 变化 1308，raw y 只变化 138  → 纵向由 raw x 决定
 *   另外 raw y 的跨度(1830)比 raw x 的跨度(1602)长，横向是 800 像素、纵向
 *   480 像素，也能印证 raw y 才是横向。
 *
 * 三、下面四个数怎么来的
 *   四角实测（./tsc_cal，每角按住 8 秒取 2%~98% 分位，剔掉手指抖动）：
 *     TL 左上：raw x≈203  raw y≈1900      TR 右上：raw x≈190  raw y≈110
 *     BL 左下：raw x≈1792 raw y≈1930      BR 右下：raw x≈1771 raw y≈120
 *   所以：
 *     屏幕横向 ← raw y，左端 1930、右端 100
 *     屏幕纵向 ← raw x，上端 190、下端 1792
 *
 * 四、换屏幕 / 换机器要重测
 *   ./tsc_cal        （四角，出建议值）
 *   ./tsc_cal drag   （拖动测向，确认 x/y 有没有交叉）
 *
 * 命名刻意写成 "屏幕的哪一端 ← 哪个 raw 轴的哪个值"，不写 XMIN/XMAX，
 * 免得后来人看见 XMIN 里放着一个 raw y 的值直接懵。
 */
#define TOUCH_X_AT_LEFT_RAW_Y     1930   /* 屏幕最左边 → raw y 的最大值 */
#define TOUCH_X_AT_RIGHT_RAW_Y     100   /* 屏幕最右边 → raw y 的最小值 */
#define TOUCH_Y_AT_TOP_RAW_X       190   /* 屏幕最上边 → raw x 的最小值 */
#define TOUCH_Y_AT_BOTTOM_RAW_X   1792   /* 屏幕最下边 → raw x 的最大值 */

/* ---------------- 内部状态 ---------------- */

static int  g_touch_fd    = -1;

/* ---------------- 初始化 ---------------- */

/* 非阻塞打开：靠 read() 的返回值区分「没新数据」和「真出错」 */
int touch_init(void)
{
	g_touch_fd = open(TOUCH_NODE, O_RDONLY | O_NONBLOCK);
	if (g_touch_fd < 0) {
		fprintf(stderr,
			"[touch] 打开 %s 出错，errno=%d (%s)\n",
			TOUCH_NODE, errno, strerror(errno));
		fprintf(stderr,
			"[touch] 先 insmod tsc2046_spi.ko，"
			"并确认 dts 的 compatible 已改成 mylab,tsc2046\n");
		return BD_ERR_IO;
	}
	return BD_OK;
}

void touch_close(void)
{
	if (g_touch_fd >= 0) {
		close(g_touch_fd);
		g_touch_fd = -1;
	}
}

/* ---------------- 对外接口 ---------------- */

/* 把一个 raw AD 值线性映射到协议要求的 0 ~ BD_TOUCH_MAX。
 *
 * rmin > rmax 是**合法**的，表示这一轴要做反向映射：
 * 比如横向是 "raw y = 1930 对应 0，raw y = 100 对应 2047"，
 * 代进公式 (raw-rmin)*MAX/(rmax-rmin)，分子分母同时为负，结果正好是正的。 */
static int16_t touch_map(uint16_t raw, int rmin, int rmax)
{
	int32_t v;

	if (rmax == rmin)
		return 0;

	v = ((int32_t)raw - rmin) * BD_TOUCH_MAX / (rmax - rmin);

	if (v < 0)
		v = 0;
	if (v > BD_TOUCH_MAX)
		v = BD_TOUCH_MAX;

	return (int16_t)v;
}

int touch_get(int16_t *x, int16_t *y)
{
	struct tsc_report r;
	ssize_t n;

	if (!x || !y)
		return BD_ERR_PARAM;
	if (g_touch_fd < 0)
		return BD_ERR_NOINIT;

	n = read(g_touch_fd, &r, sizeof(r));
	if (n < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return BD_TOUCH_NONE;      /* 没新数据，不是错误 */
		return BD_ERR_IO;
	}
	if (n != (ssize_t)sizeof(r))
		return BD_ERR_IO;

	/* 抬手判定由驱动负责：本板 PENIRQ 不可用，驱动改用 Z1 测接触电阻，
	 * Z1 低于阈值就推一个 pressed=0 的样本上来（详见 tsc2046_spi.c）。 */
	if (!r.pressed)
		return BD_TOUCH_NONE;          /* 抬手：保持上一次坐标 */

	/* 原始 12 位 AD 值 → 拉伸到协议要求的 0~2047。
	 * 注意本板 x/y 是交叉的：横向取 raw y（反向），纵向取 raw x。 */
	*x = touch_map(r.y, TOUCH_X_AT_LEFT_RAW_Y, TOUCH_X_AT_RIGHT_RAW_Y);
	*y = touch_map(r.x, TOUCH_Y_AT_TOP_RAW_X, TOUCH_Y_AT_BOTTOM_RAW_X);
	return BD_OK;
}

int touch_get_range(int *xmax, int *ymax)
{
	if (g_touch_fd < 0)
		return BD_ERR_NOINIT;

	/* touch_get() 返回的已经是标定后的协议坐标，所以上界是 BD_TOUCH_MAX，
	 * 不是 ADC 的 4095。ADC 满量程只是中间量，对外不暴露。 */
	if (xmax)
		*xmax = BD_TOUCH_MAX;
	if (ymax)
		*ymax = BD_TOUCH_MAX;

	return BD_OK;
}
