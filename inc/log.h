/* project/src/log.h —— 协议层私有：分级日志
 * 级别数值越大越啰嗦：ERR < WARN < INFO < DEBUG
 * 联调时设 DEBUG，交付前收敛到 WARN */
#ifndef LOG_H
#define LOG_H
#include <stdio.h>

typedef enum {
	LOG_ERR = 0,
	LOG_WARN,
	LOG_INFO,
	LOG_DEBUG
}log_level_t;

void		log_init(log_level_t lv, FILE *out);				/*日志模块初始化*/
void		log_set_level(log_level_t lv);						/*设置全局日志等级*/
log_level_t log_get_level(void);								/*获取当前全局日志等级*/
void		log_printf(log_level_t lv, const char *fmt, ...)	/*按指定等级打印日志*/
					__attribute__((format(printf,2,3)));

/* 用可变参数宏转发，标准 C99 就支持，不需要 ##__VA_ARGS__ 那种 GNU 写法 */
#define LOGE(...)	log_printf(LOG_ERR,	  __VA_ARGS__)
#define LOGW(...)	log_printf(LOG_WARN,  __VA_ARGS__)
#define LOGI(...)	log_printf(LOG_INFO,  __VA_ARGS__)
#define LOGD(...)	log_printf(LOG_DEBUG, __VA_ARGS__)

#endif