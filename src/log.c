/* project/src/log.c —— 分级日志实现 */
#define _DEFAULT_SOURCE		/* gettimeofday / localtime_r */


#include <stdarg.h>
#include <sys/time.h>
#include <time.h>


#include "log.h"


#define LOG_LINE_MAX		256		/* 单条消息体上限，超长截断 */


static log_level_t	s_level = LOG_INFO;
static FILE			*s_out;			/* NULL = 不输出，用于测试关闭日志 */


static const char * level_name(log_level_t lv)
{
	switch(lv) {
		case LOG_ERR:	return "ERR ";
		case LOG_WARN:	return "WARN";
		case LOG_INFO:	return "INFO";
		case LOG_DEBUG: return "DBG ";
		default:		return "????";
	}
}

void log_init(log_level_t lv, FILE *out)
{
	s_level = lv;
	s_out	= out;
}

void log_set_level(log_level_t lv)
{
	s_level = lv;
}

log_level_t log_get_level(void)
{
	return s_level;
}

void log_printf(log_level_t lv, const char *fmt, ...)
{
	struct timeval	tv;						/*存放当前时间：秒 + 微秒，用于时间戳*/
	struct tm		tm_now;					/*分解时间：年/月/日/时/分/秒，用于格式化可读时间*/
	char			body[LOG_LINE_MAX];		/*日志行缓冲区，拼接完整日志字符串*/
	time_t			sec;					/*UTC时间戳，1970-01-01至今的总秒数*/
	va_list			ap;						/*可变参数列表，解析 ... 参数，配合vsnprintf使用*/

	if (fmt == NULL || s_out ==NULL ||lv > s_level)
		return ;

	va_start(ap,fmt);
	vsnprintf(body,sizeof(body), fmt, ap);	/* 自动截断，不会越界 */
	va_end(ap);

	gettimeofday(&tv, NULL);
	sec = (time_t)tv.tv_sec;
	localtime_r(&sec, &tm_now);

	/* 一条日志一次 fprintf：多线程下不会把两行搅在一起 */
	fprintf(s_out, "[%02d:%02d:%02d.%03ld][%s] %s\n",
			tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec,
			(long)(tv.tv_usec / 1000),
			level_name(lv), body);
	fflush(s_out);
}