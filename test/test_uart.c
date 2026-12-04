/* project/test/test_uart.c —— 串口层自测（进程内自建 pty，不依赖 socat）
 *
 * 为什么不用 socat：socat 是中间转发进程，关掉一端的 fd，
 * 它不一定把断线信号透传给另一端，断线用例在它上面不可靠。
 * 这里用 posix_openpt 直接建一对 pty：
 *	 写 master -> 从 slave 读		（模拟上位机发指令）
 *	 关 master -> slave 收到 HUP/EIO （模拟串口被拔） */
#define _XOPEN_SOURCE	600		/* posix_openpt / grantpt / unlockpt / ptsname */
#define _DEFAULT_SOURCE			/* cfmakeraw */

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include "uart.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)											 \
	do {															 \
		if (cond) {													 \
			++g_pass;												 \
		} else {													 \
			++g_fail;												 \
			printf("	[FAIL] %s  (第 %d 行)\n", msg, __LINE__);		\
		}															 \
	} while (0)

/* 建一对 pty：*master 返回主端 fd，path 写入从端设备路径 */
static int pty_pair(int *master, char *path, size_t path_len)
{
	const char *name;
	int mfd;

	mfd = posix_openpt(O_RDWR | O_NOCTTY);
	if (mfd < 0)
		return -1;
	if (grantpt(mfd) != 0 || unlockpt(mfd) != 0) {
		close(mfd);
		return -1;
	}
	name = ptsname(mfd);
	if (name == NULL) {
		close(mfd);
		return -1;
	}
	snprintf(path, path_len, "%s", name);
	*master = mfd;
	return 0;
}

/* 主端也设成原始模式，避免它自己的行缓冲干扰 */
static void set_raw(int fd)
{
	struct termios tio;

	if (tcgetattr(fd, &tio) != 0)
		return;
	cfmakeraw(&tio);
	tcsetattr(fd, TCSANOW, &tio);
}

/* 累计读满 want 字节；连续 3 次超时就放弃 */
static int read_all(int fd, uint8_t *buf, size_t want, int timeout_ms)
{
	size_t got = 0;
	int idle = 0;

	while (got < want) {
		int n = uart_read(fd, buf + got, want - got, timeout_ms);
		if (n < 0)
			return -1;
		if (n == 0) {
			if (++idle >= 3)
				break;
			continue;
		}
		got += (size_t)n;
		idle = 0;
	}
	return (int)got;
}

int main(void)
{
	const uint8_t frame[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};
	const uint8_t f2[]	  = {0x55,0xAA,0x03,0x00,0x00,0x00,0x00,0x50};
	const uint8_t f3[]	  = {0x55,0xAA,0x02,0x05,0x00,0x00,0x00,0x7C};
	char slave_path[64];
	uint8_t three[24];
	uint8_t buf[64];
	int master = -1;
	int fd_dev, n;

	printf("[1] 建立 pty 对并打开从端\n");
	CHECK(pty_pair(&master, slave_path, sizeof(slave_path)) == 0, "创建 pty 失败");
	if (master < 0) {
		printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
		return 1;
	}
	printf("	slave = %s\n", slave_path);
	set_raw(master);

	fd_dev = uart_open(slave_path, 115200);
	CHECK(fd_dev >= 0, "打开从端失败");
	if (fd_dev < 0) {
		close(master);
		printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
		return 1;
	}

	printf("[2] 单帧收发\n");
	CHECK(uart_write(master, frame, sizeof(frame)) == (int)sizeof(frame),
		  "主端应写满 8 字节");
	n = uart_read(fd_dev, buf, sizeof(buf), 500);
	CHECK(n == 8, "从端应读到 8 字节");
	CHECK(n == 8 && memcmp(buf, frame, 8) == 0, "内容必须逐字节一致");

	printf("[3] 无数据时超时返回 0\n");
	n = uart_read(fd_dev, buf, sizeof(buf), 100);
	CHECK(n == 0, "没数据应返回 0（超时），不能返回 -1");

	printf("[4] 三帧连续到达\n");
	memcpy(three, frame, 8);
	memcpy(three + 8, f2, 8);
	memcpy(three + 16, f3, 8);
	CHECK(uart_write(master, three, sizeof(three)) == (int)sizeof(three),
		  "主端应写满 24 字节");
	n = read_all(fd_dev, buf, sizeof(three), 200);
	CHECK(n == 24, "应累计读到 24 字节");
	CHECK(n == 24 && memcmp(buf, three, 24) == 0, "三帧内容与顺序必须一致");

	printf("[5] 关闭主端 = 断线\n");
	close(master);						/* 相当于把串口拔掉 */
	n = uart_read(fd_dev, buf, sizeof(buf), 500);
	CHECK(n < 0, "主端关闭后应返回 -1 表示断线");
	printf("	uart_read 返回 %d\n", n);

	printf("[6] 非法参数\n");
	CHECK(uart_open("/dev/not_exist_uart", 115200) < 0, "不存在的设备应返回 -1");
	CHECK(uart_open(slave_path, 12345) < 0, "不支持的波特率应返回 -1");

	uart_close(fd_dev);

	printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
