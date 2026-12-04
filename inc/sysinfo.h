/* =========================================================================
 * sysinfo.h  ——  Linux 系统状态采集（/proc + statvfs）
 * 责任人：成员丙
 * ========================================================================= */
#pragma once

#ifndef __SYSINFO_H__
#define __SYSINFO_H__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include "app_data.h"

/* 初始化：先采一次样，建立 CPU 差值基线（丢弃第一帧） */
void sysinfo_init(void);

/* 采集一次并按需更新 g_status（内部持锁，可被任意线程调用） */
void sysinfo_update(void);

#endif /* __SYSINFO_H__ */
