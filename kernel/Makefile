# tsc2046 触摸屏 SPI 驱动 —— 外部模块编译
#
# 用法（在 SDK 所在的那台 Linux 主机上）：
#   make                    # 用下面默认的 KDIR / CROSS_COMPILE
#   make KDIR=/path/to/kernel-6.1 CROSS_COMPILE=arm-none-linux-gnueabihf-
#   make clean
#
# 产物 tsc2046_spi.ko，推到板子上 insmod 即可。

obj-m += tsc2046_spi.o
obj-m += key_input.o

# ---- 下面两条按你实际的 SDK 路径改 ----
KDIR ?= /home/linux/rk3506_linux6.1_sdk_v1.2.0/kernel-6.1
CROSS_COMPILE ?= /home/linux/rk3506_linux6.1_sdk_v1.2.0/prebuilts/gcc/linux-x86/arm/gcc-arm-10.3-2021.07-x86_64-arm-none-linux-gnueabihf/bin/arm-none-linux-gnueabihf-

ARCH ?= arm
PWD  := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean

.PHONY: all clean
