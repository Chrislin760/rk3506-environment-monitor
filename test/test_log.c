/* project/test/test_log.c —— 日志模块单测
 * 用 tmpfile() 把输出接住，再读回来检查，不需要看终端 */
#include <stdio.h>
#include <string.h>


#include "log.h"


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

/* 把捕获文件的内容全部读进 buf */
static size_t slurp(FILE *f,char *buf,size_t cap)
{
	size_t n;

	fflush(f);
	rewind(f);
	n = fread(buf, 1, cap - 1, f);
	buf[n] = '\0';
	return n;
}

int main(void)
{
	char out[2048];
	char big[600];
	FILE *cap1;
	FILE *cap2;

	/* ---------- 用例 1/2：级别过滤 ---------- */
	printf("[1] 级别过滤\n");
	cap1 = tmpfile();
	CHECK(cap1 != NULL, "创建捕获文件失败");
	if (cap1 == NULL)
		return 1;

	log_init(LOG_WARN, cap1);
	LOGE("err-1");
	LOGW("warn-1");
	LOGI("info-1");
	LOGD("dbg-1");
	slurp(cap1, out, sizeof(out));

	CHECK(strstr(out, "err-1")	!= NULL, "ERR 级应输出");
	CHECK(strstr(out, "warn-1") != NULL, "WARN 级应输出");
	CHECK(strstr(out, "info-1") == NULL, "INFO 级应被过滤");
	CHECK(strstr(out, "dbg-1")	== NULL, "DEBUG 级应被过滤");

	printf("[2] 输出格式\n");
	CHECK(strstr(out, "[ERR ]") != NULL, "应含级别名 ERR ");
	CHECK(strstr(out, "[WARN]") != NULL, "应含级别名 WARN");
	CHECK(strstr(out, "] err-1") != NULL, "消息体应在级别名之后");

	/* ---------- 用例 3：动态切换级别 ---------- */
	printf("[3] 切换到 DEBUG\n");
	log_set_level(LOG_DEBUG);
	CHECK(log_get_level() == LOG_DEBUG, "get_level 应返回 DEBUG");
	LOGD("dbg-2");
	slurp(cap1, out, sizeof(out));
	CHECK(strstr(out, "dbg-2") != NULL, "切到 DEBUG 后应输出");

	/* ---------- 用例 4：输出关闭 ---------- */
	printf("[4] 输出置空\n");
	log_init(LOG_INFO, NULL);			/* 关掉输出 */
	LOGE("no-crash");					/* 不崩、不输出即算过 */
	CHECK(log_get_level() == LOG_INFO, "级别仍应保存");

	/* ---------- 用例 5：超长消息截断 ---------- */
	printf("[5] 超长消息\n");
	cap2 = tmpfile();
	CHECK(cap2 != NULL, "创建第二个捕获文件失败");
	if (cap2 != NULL) {
		memset(big, 'A', sizeof(big) - 1);
		big[sizeof(big) - 1] = '\0';

		log_init(LOG_INFO, cap2);
		LOGW("%s", big);
		slurp(cap2, out, sizeof(out));

		CHECK(strlen(out) > 0, "应有输出");
		CHECK(strlen(out) < 400, "应被截断到一行以内，不能整段刷屏");
		fclose(cap2);
	}

	fclose(cap1);

	printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
