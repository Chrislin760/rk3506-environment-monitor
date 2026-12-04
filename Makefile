# ==============================================================
# RK3506 环境监测终端 —— 顶层 Makefile
#
# 工程分四块，这一层只做「路由」，每块的具体规则仍在自己的目录里：
#
#   src/ + inc/      应用层（main.c app_task.c sysinfo.c）
#                    驱动层（board.c pwm_bl.c beep.c touch.c）
#                    协议层（protocol.c frame.c rx_path.c uart.c crc.c log.c）
#   test/hwtest.c    驱动层自测工具（脱开协议层）
#   kernel/          两个内核模块 tsc2046_spi.ko / key_input.ko
#   test/test_*.c    协议层单元测试（本机 gcc，1062 条断言）
#
# 目标：
#   make              交叉编译板端整机程序 build/rk3506_app
#   make hwtest       交叉编译驱动层自测工具 build/hwtest、build/tsc_cal
#   make modules      编译两个内核模块（转发给 kernel/Makefile）
#   make proto-test   跑协议层单元测试（转发给 test/Makefile 的 run）
#   make clean
#
# 工具链路径可覆盖，例如换一台机器：
#   make CROSS=/opt/gcc/bin/arm-none-linux-gnueabihf- KDIR=/path/to/kernel-6.1
# ==============================================================

SDK   ?= /home/linux/rk3506_linux6.1_sdk_v1.2.0
CROSS ?= $(SDK)/prebuilts/gcc/linux-x86/arm/gcc-arm-10.3-2021.07-x86_64-arm-none-linux-gnueabihf/bin/arm-none-linux-gnueabihf-
KDIR  ?= $(SDK)/kernel-6.1

CC      := $(CROSS)gcc
STRIP   := $(CROSS)strip

# -D_XOPEN_SOURCE=600：open()/usleep()/cfsetispeed() 等 POSIX 接口的开关。
# 注意 app_task.c 里自己 #define _DEFAULT_SOURCE 来放行 settimeofday()，
# 这里不要改成 -std=c99（会把 POSIX 名字全隐掉）。
CFLAGS  := -O2 -Wall -Wextra -std=gnu99 -Iinc -Isrc -D_XOPEN_SOURCE=600
LDLIBS  := -pthread -lrt

BUILD   := build
OBJ     := $(BUILD)/obj

# ---- 整机：应用、驱动、协议与可选温湿度接收 ----
APP_SRC := src/main.c src/app_task.c src/sysinfo.c src/env_sensor.c src/history.c \
           src/board.c src/pwm_bl.c src/beep.c src/touch.c \
           src/protocol.c src/frame.c src/rx_path.c src/uart.c \
           src/crc.c src/log.c
SQLITE_DIR := third_party/sqlite
APP_OBJ := $(patsubst src/%.c,$(OBJ)/%.o,$(APP_SRC)) $(OBJ)/sqlite3.o
APP_BIN := $(BUILD)/rk3506_app

# ---- 驱动层自测：只要驱动四件套，不碰协议层和应用层 ----
HW_SRC  := test/hwtest.c src/board.c src/pwm_bl.c src/beep.c src/touch.c
HW_OBJ  := $(patsubst %.c,$(OBJ)/%.o,$(notdir $(HW_SRC)))
CAL_SRC := test/tsc_cal.c
CAL_OBJ := $(OBJ)/tsc_cal.o

.PHONY: all app hwtest modules proto-test clean

all: app

# ==============================================================
# 1) 整机
# ==============================================================
app: $(APP_BIN)

$(APP_BIN): $(APP_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(APP_OBJ) -o $@ $(LDLIBS)
	@echo "[OK] $@"

# 所有用户态目标文件落在 build/obj/，源文件所在目录不进产物
$(OBJ)/history.o: inc/history.h $(SQLITE_DIR)/sqlite3.h
$(OBJ)/history.o: CFLAGS += -I$(SQLITE_DIR)
$(OBJ)/main.o $(OBJ)/app_task.o $(OBJ)/env_sensor.o: inc/history.h

$(OBJ)/sqlite3.o: $(SQLITE_DIR)/sqlite3.c $(SQLITE_DIR)/sqlite3.h
	@mkdir -p $(dir $@)
	$(CC) -Os -D_DEFAULT_SOURCE -DSQLITE_OMIT_LOAD_EXTENSION -c $< -o $@

$(OBJ)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# ==============================================================
# 2) 驱动层自测
#    驱动四件套各自有同名 .o，和整机共用 build/obj/（同一份 CFLAGS，
#    产物一致，没必要重复编译）。
# ==============================================================
hwtest: $(BUILD)/hwtest $(BUILD)/tsc_cal

$(BUILD)/hwtest: $(HW_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(HW_OBJ) -o $@ $(LDLIBS)
	@echo "[OK] $@"

$(BUILD)/tsc_cal: $(CAL_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(CAL_OBJ) -o $@ $(LDLIBS)
	@echo "[OK] $@"

$(OBJ)/hwtest.o: test/hwtest.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ)/tsc_cal.o: test/tsc_cal.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# ==============================================================
# 3) 内核模块
# ==============================================================
modules:
	$(MAKE) -C kernel KDIR=$(KDIR) CROSS_COMPILE=$(CROSS)
	@echo "[OK] kernel/tsc2046_spi.ko kernel/key_input.ko"

# ==============================================================
# 4) 协议层单元测试（本机 x86 gcc，跑 1062 条断言）
#    子 Makefile 里 CC = gcc 是写死的，不会被上面的 CROSS 带跑。
# ==============================================================
proto-test:
	$(MAKE) -C test run

# ==============================================================
clean:
	rm -rf $(BUILD)
	$(MAKE) -C kernel clean KDIR=$(KDIR) CROSS_COMPILE=$(CROSS) 2>/dev/null || true
	$(MAKE) -C test clean
