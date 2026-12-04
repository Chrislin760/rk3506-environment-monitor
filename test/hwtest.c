/**
 * @file    hwtest.c
 * @brief   驱动层硬件自测程序（不依赖协议层、不依赖应用层）
 * @note    对应任务书 表3-1 驱动层交付物「hwtest.c」
 *          （原名 bd_selftest.c，2026-11-28 按任务书改名）
 *
 * 对应 board.h 文件头的第 3 条设计原则：
 *   「每个函数都要能在脱开协议层的情况下自测」
 *
 * 用法：
 *   ./hwtest all              # 依次测背光、蜂鸣器、触摸、按键模拟
 *   ./hwtest off              # 背光关
 *   ./hwtest bl 1             # 背光 20%
 *   ./hwtest bl 5             # 背光 100%
 *   ./hwtest beep 1           # 蜂鸣器响
 *   ./hwtest beep 0           # 蜂鸣器停
 *   ./hwtest touch 10         # 读 10 秒触摸，打印坐标
 *   ./hwtest key 8            # 8 秒定时注入 KEY_5 / KEY_F，并回读 evdev
 *   ./hwtest sweep            # 背光 1→5 循环一遍，肉眼确认五档差异
 *   ./hwtest state            # 状态回读回归：逐档设 → 逐档读回，全 PASS 才算过
 *
 * 关于输出语言：板子串口终端是 GBK 编码，UTF-8 中文打上去是乱码，
 * 所以屏幕上打印的内容（printf 的格式串）一律用 ASCII；
 * 代码注释和文档里照旧写中文。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#include <errno.h>
#include <linux/input.h>

#include "board.h"

static void msleep(int ms)
{
	usleep((useconds_t)ms * 1000);
}

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int test_bl(int level)
{
	uint8_t on = 0, cur = 0;
	int ret;

	ret = bl_set_level(level);
	if (ret != BD_OK) {
		printf("bl_set_level(%d) FAILED: %d\n", level, ret);
		return ret;
	}

	msleep(300);
	ret = bl_get(&on, &cur);
	printf("bl_set_level(%d) OK  ->  bl_get: on=%d level=%d (ret=%d)\n",
	       level, (int)on, (int)cur, ret);
	return BD_OK;
}

static int test_sweep(void)
{
	int i;

	printf("backlight level 1->5, 1.2s each, check brightness by eye:\n");
	for (i = BD_BL_LEVEL_MIN; i <= BD_BL_LEVEL_MAX; i++) {
		printf("  level %d (spec %d%%)\n", i, i * 20);
		if (test_bl(i) != BD_OK)
			return -1;
		msleep(1200);
	}

	printf("backlight off\n");
	bl_power(0);
	return BD_OK;
}

static int test_beep(int on)
{
	uint8_t cur = 0;
	int ret;

	ret = beep_set(on);
	if (ret != BD_OK) {
		printf("beep_set(%d) FAILED: %d\n", on, ret);
		return ret;
	}

	msleep(200);
	ret = beep_get(&cur);
	printf("beep_set(%d) OK  ->  beep_get: on=%d (ret=%d)\n", on, (int)cur, ret);
	return BD_OK;
}

static int test_touch(int seconds)
{
	long t0 = now_ms(), last = 0;
	int xmax = 0, ymax = 0, cnt = 0, ret;

	ret = touch_get_range(&xmax, &ymax);
	printf("touch_get_range: xmax=%d ymax=%d (ret=%d)\n", xmax, ymax, ret);
	printf("reading %d s, press and drag on the screen...\n", seconds);

	while (now_ms() - t0 < seconds * 1000L) {
		int16_t x = 0, y = 0;

		ret = touch_get(&x, &y);
		if (ret == BD_OK) {
			cnt++;
			/* 每 200ms 打印一次，避免刷屏 */
			if (now_ms() - last > 200) {
				printf("  x=%4d y=%4d   (x=%2d%%, y=%2d%%)\n",
				       x, y, x * 100 / BD_TOUCH_MAX, y * 100 / BD_TOUCH_MAX);
				last = now_ms();
			}
		} else if (ret == BD_TOUCH_NONE) {
			/* 正常，无新数据 */
		} else {
			printf("  touch_get error: %d\n", ret);
			return ret;
		}

		msleep(5);
	}

	printf("touch samples: %d\n", cnt);
	printf("  check: drag from top-left to bottom-right, x and y both increase\n");
	printf("  check: edges should reach near 0 and 2047 (full scale)\n");
	return cnt > 0 ? BD_OK : BD_ERR_IO;
}

/* =====================================================================
 * 状态回读回归（对应 FR-BUS-004：背光/蜂鸣器状态可被查询）
 * =====================================================================
 * 这一条必须单独测，因为 bl_get 的 level 是软件缓存，不是去读硬件：
 *   设 3 档 → on=1 level=3
 *   关灯    → on=0 level=3   ← level 保持不变，下次开灯恢复这一档
 *   开灯    → on=1 level=3
 * 三条都成立，上层才能放心把 level 当"当前档位"填进报文。
 */

static int g_fail;

static void check(const char *what, int got, int want)
{
	if (got == want) {
		printf("  PASS  %-38s = %d\n", what, got);
	} else {
		printf("  FAIL  %-38s = %d (want %d)\n", what, got, want);
		g_fail++;
	}
}

static int test_state(void)
{
	uint8_t on = 0, lv = 0;
	int i, ret;

	printf("=== 1/3 backlight: set level, read back ===\n");
	for (i = BD_BL_LEVEL_MIN; i <= BD_BL_LEVEL_MAX; i++) {
		ret = bl_set_level(i);
		if (ret != BD_OK) {
			printf("  bl_set_level(%d) ret=%d\n", i, ret);
			g_fail++;
			continue;
		}
		msleep(120);
		on = lv = 0;
		ret = bl_get(&on, &lv);
		if (ret != BD_OK) {
			printf("  bl_get ret=%d\n", ret);
			g_fail++;
			continue;
		}
		check("level after bl_set_level()", lv, i);
		check("on    after bl_set_level()", on, 1);
	}

	printf("=== 2/3 backlight: off keeps level, on restores ===\n");
	bl_power(0);
	msleep(150);
	on = lv = 0;
	bl_get(&on, &lv);
	check("on    after bl_power(0)", on, 0);
	check("level after bl_power(0) kept", lv, BD_BL_LEVEL_MAX);

	bl_power(1);
	msleep(150);
	on = lv = 0;
	bl_get(&on, &lv);
	check("on    after bl_power(1)", on, 1);
	check("level after bl_power(1) restored", lv, BD_BL_LEVEL_MAX);

	printf("=== 3/3 beeper ===\n");
	beep_set(1);
	msleep(150);
	on = 0;
	beep_get(&on);
	check("beep after beep_set(1)", on, 1);

	beep_set(0);
	msleep(150);
	on = 0xFF;
	beep_get(&on);
	check("beep after beep_set(0)", on, 0);

	printf("=== result: %s (%d failed) ===\n",
	       g_fail ? "FAIL" : "ALL PASS", g_fail);

	/* 测完把设备恢复到上电默认状态 */
	bl_power(0);
	beep_set(0);

	return g_fail ? BD_ERR_IO : BD_OK;
}

/* =====================================================================
 * 按键模拟（SRS 第 3.1 节：模拟实现 KEY_5、KEY_F 定时按下、松开）
 * =====================================================================
 * 数据通路：
 *
 *   hwtest ──write 2B──> /dev/keypad ──> key_input.ko
 *          ──> input_report_key() ──> evdev ──> /dev/input/eventN
 *
 * 所以这里做两件事，正好把整条链都验证掉：
 *   1) 往 /dev/keypad 写，模拟「按下 / 松开」；
 *   2) 同时从 evdev 把事件读回来打印 —— 能读到，就证明事件真的
 *      进了内核 input 子系统，而不是只在自己进程里空转。
 *
 * 演示时如果想看「系统级」的效果，另开一个终端跑 evtest 选
 * rk3506-keypad，同一批事件会同时出现在那边。
 */

#define KEY_HOLD_MS     200     /* 按住时长 */
#define KEY_PERIOD_MS   1000    /* 每个按键的注入周期 */

static const char *ev_type_name(int type)
{
	switch (type) {
	case EV_SYN: return "EV_SYN";
	case EV_KEY: return "EV_KEY";
	default:     return "EV_?";
	}
}

static const char *ev_key_name(int code)
{
	switch (code) {
	case 6:  return "KEY_5";
	case 33: return "KEY_F";
	default: return "?";
	}
}

/* 在 /proc/bus/input/devices 里按设备名找到对应的 eventN。
 * 不能写死 event0：板子上触摸屏 evdev 可能先占了 event0。 */
static int find_keypad_event(char *out, size_t outlen)
{
	FILE *f;
	char line[256];
	int hit = 0;

	f = fopen("/proc/bus/input/devices", "r");
	if (!f)
		return -1;

	while (fgets(line, sizeof(line), f)) {
		char *p, *ev;
		int i = 0;

		if (!hit) {
			if (strstr(line, "rk3506-keypad"))
				hit = 1;
			continue;
		}

		/* 同一条记录里 N: Name= 之后才是 H: Handlers=eventN */
		p = strstr(line, "Handlers=");
		if (!p)
			continue;

		ev = strstr(p, "event");
		if (!ev)
			break;

		while (ev[i] && ev[i] != '\n' && ev[i] != '\r' &&
		       ev[i] != ' ' && i < (int)outlen - 1) {
			out[i] = ev[i];
			i++;
		}
		out[i] = '\0';

		fclose(f);
		return 0;
	}

	fclose(f);
	return -1;
}

/* 把 evdev 里积压的事件全部读出来打印（非阻塞读，EAGAIN 即读完） */
static int drain_events(int fd)
{
	struct input_event ev;
	int got = 0;

	while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
		printf("      %-6s code=%3d %-5s value=%d\n",
		       ev_type_name(ev.type), ev.code,
		       (ev.type == EV_KEY) ? ev_key_name(ev.code) : "-", ev.value);
		got++;
	}

	return got;
}

static int test_key(int seconds)
{
	char evname[32], path[64];
	const int keys[2] = { BD_KEY_5, BD_KEY_F };
	int fd, i, rounds = 0, events = 0, ret;
	long t0;

	if (find_keypad_event(evname, sizeof(evname)) != 0) {
		printf("rk3506-keypad NOT found in /proc/bus/input/devices\n");
		printf("  -> insmod key_input.ko first (this item is optional)\n");
		return BD_ERR_NOTSUP;
	}

	snprintf(path, sizeof(path), "/dev/input/%s", evname);
	fd = open(path, O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		printf("open %s failed (errno=%d)\n", path, errno);
		return BD_ERR_IO;
	}

	printf("event node: %s\n", path);
	printf("KEY_5=%d KEY_F=%d, hold %dms every %dms, total %ds\n",
	       keys[0], keys[1], KEY_HOLD_MS, KEY_PERIOD_MS, seconds);

	t0 = now_ms();
	while (now_ms() - t0 < seconds * 1000L) {
		long tick = now_ms();

		for (i = 0; i < 2; i++) {
			const char *nm = (keys[i] == BD_KEY_5) ? "KEY_5" : "KEY_F";

			ret = key_simulate(keys[i], 1);
			if (ret != BD_OK) {
				printf("  key_simulate(%s, 1) FAILED: %d\n", nm, ret);
				close(fd);
				return ret;
			}
			printf("  [%2d] %s DOWN\n", rounds + 1, nm);
			msleep(KEY_HOLD_MS);

			ret = key_simulate(keys[i], 0);
			if (ret != BD_OK) {
				printf("  key_simulate(%s, 0) FAILED: %d\n", nm, ret);
				close(fd);
				return ret;
			}
			printf("  [%2d] %s UP\n", rounds + 1, nm);

			msleep(20);                   /* 让 evdev 有时间落地 */
			events += drain_events(fd);   /* 回读，证明真的进了 input 层 */
		}

		rounds++;

		/* 两轮之间补到 1 秒，让演示看起来是「定时」而不是狂按 */
		while (now_ms() - tick < KEY_PERIOD_MS &&
		       now_ms() - t0 < seconds * 1000L)
			msleep(10);
	}

	drain_events(fd);
	close(fd);

	printf("rounds=%d, events read back=%d (expect 4 per press-release pair)\n",
	       rounds, events);
	printf("  expect: EV_KEY value=1 -> EV_SYN, then EV_KEY value=0 -> EV_SYN\n");
	printf("  if events==0 but no error: another reader may have taken them\n");
	return events > 0 ? BD_OK : BD_ERR_IO;
}

int main(int argc, char **argv)
{
	const char *cmd;
	int ret;

	if (argc < 2) {
		printf("usage: %s all|off|sweep|state|bl <1-5>|beep <0|1>|touch <s>|key <s>\n",
		       argv[0]);
		return 1;
	}

	ret = bd_init();
	if (ret != BD_OK)
		printf("bd_init returned %d -- some path missing, continue anyway\n", ret);

	cmd = argv[1];

	if (!strcmp(cmd, "bl") && argc >= 3) {
		test_bl(atoi(argv[2]));
	} else if (!strcmp(cmd, "beep") && argc >= 3) {
		test_beep(atoi(argv[2]));
	} else if (!strcmp(cmd, "touch")) {
		test_touch(argc >= 3 ? atoi(argv[2]) : 10);
	} else if (!strcmp(cmd, "key")) {
		test_key(argc >= 3 ? atoi(argv[2]) : 8);
	} else if (!strcmp(cmd, "off")) {
		printf("bl_power(0)=%d\n", bl_power(0));
	} else if (!strcmp(cmd, "state")) {
		test_state();
	} else if (!strcmp(cmd, "sweep")) {
		test_sweep();
	} else if (!strcmp(cmd, "all")) {
		printf("=== 1/4 backlight ===\n");
		test_sweep();
		printf("\n=== 2/4 beeper ===\n");
		test_beep(1);
		msleep(800);
		test_beep(0);
		printf("\n=== 3/4 touch ===\n");
		test_touch(10);
		printf("\n=== 4/4 key simulate (optional) ===\n");
		test_key(5);
	} else {
		printf("unknown subcommand: %s\n", cmd);
		bd_deinit();
		return 1;
	}

	bd_deinit();
	return 0;
}
