/* project/src/uart.c —— 串口收发实现 */
#define _DEFAULT_SOURCE		/* 必须放第一行：-std=c99 会屏蔽 B115200/CRTSCTS */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include "uart.h"

/* 波特率数字 -> termios 的 speed_t，不支持的返回 0 */
static speed_t baud_to_speed(int baud)
{
	switch(baud){
		case 9600:		return B9600;
		case 19200:		return B19200;
		case 38400:		return B38400;
		case 57600:		return B57600;
		case 115200:	return B115200;
		default:		return 0;
	}
}

int uart_open(const char *dev,int baud)
{
	struct termios tio;
	speed_t sp;
	int fd;

	if(dev == NULL)
		return -1;

	sp = baud_to_speed(baud);
	if(sp == 0)
		return -1;					/* 不支持的波特率 */

	/* O_NONBLOCK：读不满立刻返回，配合 poll 用
	 * O_NOCTTY：别把这个串口变成进程的控制终端 */
	fd = open(dev,O_RDWR | O_NOCTTY | O_NONBLOCK);
	if(fd < 0)
		return -1;

	if(tcgetattr(fd,&tio) != 0){
		close(fd);
		return -1;
	}

	/* 原始模式：关掉一切"终端"行为，串口只当字节管道 */
	tio.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP
					| INLCR | IGNCR | ICRNL | IXON);
	tio.c_oflag &= ~OPOST;			/* 不做 \n -> \r\n 转换 */
	tio.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
	tio.c_cflag &= ~(CSIZE | PARENB | CSTOPB);	/* 先清：字符长度/校验/停止位 */
	tio.c_cflag |= CS8 | CLOCAL | CREAD;		/* 8 数据位、忽略 Modem 线、允许接收 */
#ifdef CRTSCTS
		tio.c_cflag &= ~CRTSCTS;	/* 关硬件流控：协议要求无流控 */
#endif

	tio.c_cc[VMIN]	= 0;			/* 非规范模式：不等固定字节数 */
	tio.c_cc[VTIME] = 0;			/* 不等固定时间 */

	cfsetispeed(&tio,sp);
	cfsetospeed(&tio,sp);

	if(tcsetattr(fd,TCSANOW,&tio) != 0){
		close(fd);
		return -1;
	}

	tcflush(fd,TCIOFLUSH);			/* 丢掉打开前积压的旧数据 */
	return fd;
}

void uart_close(int fd)
{
	if (fd >= 0)
		close(fd);
}

int uart_read(int fd,uint8_t *buf,size_t len,int timeout_ms)
{
	struct pollfd pfd;
	ssize_t n;
	int ret;

	if(fd < 0 || buf == NULL || len ==0)
		return -1;

	pfd.fd		= fd;
	pfd.events	=POLLIN;
	pfd.revents = 0;

	ret = poll(&pfd,1,timeout_ms);
	if(ret < 0)
		return (errno == EINTR) ? 0 : -1;	/* 被信号打断不算错 */
	if(ret == 0)
		return 0;							/* 超时，没数据 */

	if(pfd.revents & (POLLERR | POLLNVAL))
		return -1;


	/* 先读再判挂断：POLLHUP 时可能还有数据没读完，别丢 */
	n = read(fd,buf,len);
	if(n>0)
		return (int)n;
	if(n == 0)
		return -1;							/* EOF：设备被拔掉 / 对端关闭 */
	if(errno == EAGAIN || errno == EWOULDBLOCK)
		return (pfd.revents & POLLHUP) ? -1 : 0;

	return -1;
}

int uart_write(int fd, const uint8_t *buf,size_t len)
{
	size_t off = 0;

	if (fd < 0 || buf == NULL)
		return -1;

	while(off < len){
		ssize_t n =write(fd, buf + off , len - off);

		if (n > 0){
			off += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;					/* 被信号打断，重试 */
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)){
			struct pollfd pfd;
			pfd.fd		= fd;
			pfd.events	= POLLOUT;
			pfd.revents = 0;
			if(poll(&pfd, 1 , 100) <= 0)
				break;					/* 100ms 还写不进去，先返回已写量 */
			continue;
		}
		break;							/* 真错误 */
	}

	return (int)off;
}