CC     = gcc
# -Werror：计划书 2.5.4 要求「编译无告警」，用编译器把这条钉死，警告回不来
CFLAGS = -Wall -Wextra -Werror -std=c99 -I../src -I../inc -pthread -D_XOPEN_SOURCE=600
LIB    = ../src/crc.c ../src/frame.c ../src/rx_path.c

all: test_crc test_frame test_rx_path test_uart test_log test_protocol

# 向量由 Python 独立实现生成；crc_vectors.h 已随仓库提交，正常编译不需要重跑
crc_vectors.h:
	python3 ../tools/ref_crc.py --emit crc_vectors.h

refcrc:
	python3 ../tools/ref_crc.py

test_crc: test_crc.c ../src/crc.c crc_vectors.h
	$(CC) $(CFLAGS) -o $@ test_crc.c ../src/crc.c

test_frame: test_frame.c ../src/crc.c ../src/frame.c
	$(CC) $(CFLAGS) -o $@ $^

test_rx_path: test_rx_path.c $(LIB)
	$(CC) $(CFLAGS) -o $@ $^

test_uart: test_uart.c ../src/uart.c
	$(CC) $(CFLAGS) -o $@ $^

test_log: test_log.c ../src/log.c
	$(CC) $(CFLAGS) -o $@ $^

test_protocol: test_protocol.c ../src/protocol.c ../src/crc.c \
               ../src/frame.c ../src/rx_path.c ../src/uart.c ../src/log.c
	$(CC) $(CFLAGS) -o $@ $^

# asan = 只编译带检查的版本，不运行；运行用 asanrun。
# ASan：越界读写、用后释放、重复释放、栈溢出、内存泄漏
# UBSan：有符号溢出、除零、非法移位、未对齐访问、指针类型不匹配
SAN = -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer

asan:
	$(CC) $(CFLAGS) $(SAN) -o test_crc_asan test_crc.c ../src/crc.c
	$(CC) $(CFLAGS) $(SAN) -o test_frame_asan test_frame.c ../src/crc.c ../src/frame.c
	$(CC) $(CFLAGS) $(SAN) -o test_rx_path_asan test_rx_path.c $(LIB)
	$(CC) $(CFLAGS) $(SAN) -o test_uart_asan test_uart.c ../src/uart.c
	$(CC) $(CFLAGS) $(SAN) -o test_log_asan test_log.c ../src/log.c
	$(CC) $(CFLAGS) $(SAN) -o test_protocol_asan test_protocol.c \
	      ../src/protocol.c ../src/crc.c ../src/frame.c ../src/rx_path.c \
	      ../src/uart.c ../src/log.c

# ASAN_OPTIONS 里关掉 halt_on_error 之外的默认值：让每个错误都打完再退出，
# 便于一次看清全部问题；detect_leaks=1 是本项目唯一会主动查堆泄漏的手段。
asanrun: asan
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 ./test_crc_asan
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 ./test_frame_asan
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 ./test_rx_path_asan
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 ./test_uart_asan
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 ./test_log_asan
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 ./test_protocol_asan

run: all
	./test_crc
	./test_frame
	./test_rx_path
	./test_uart
	./test_log
	./test_protocol

clean:
	rm -f test_crc test_frame test_rx_path test_uart test_log test_protocol \
	      test_crc_asan test_frame_asan test_rx_path_asan test_uart_asan \
	      test_log_asan test_protocol_asan

.PHONY: all run clean asan asanrun refcrc
