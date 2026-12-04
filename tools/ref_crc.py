#!/usr/bin/env python3
"""CRC8 / CRC16 独立参考实现，用于与 C 实现交叉对拍。

刻意不复用 C 代码、不依赖第三方库，避免「自算自校」。

用法:
    python3 ref_crc.py                              # 校验 11 条老师样例帧 + 打印基准值
    python3 ref_crc.py --emit ../test/crc_vectors.h  # 生成全范围向量，供 test_crc.c 逐组比对
"""
import random
import sys


# ---------------------------------------------------------------- 参考实现

def crc8(data, poly=0x07, init=0x00, xorout=0x00):
    """CRC-8/ATM: poly 0x07, init 0x00, xorout 0x00, 不反转。"""
    crc = init
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ poly) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc ^ xorout


def crc16_modbus(data):
    """CRC-16/MODBUS: poly 0xA001(反向), init 0xFFFF, 不反转输出。"""
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc & 0xFFFF


# ---------------------------------------------------------------- 老师样例帧

# 帧内已含正确 CRC8，属于外部真值，比任何自算自校都可信
SAMPLES = [
    ("开启背光  ", "55 aa 01 01 00 00 00 82"),
    ("关闭背光  ", "55 aa 01 00 00 00 00 94"),
    ("开启蜂鸣器", "55 aa 03 01 00 00 00 46"),
    ("关闭蜂鸣器", "55 aa 03 00 00 00 00 50"),
    ("背光1档   ", "55 aa 02 01 00 00 00 24"),
    ("背光2档   ", "55 aa 02 02 00 00 00 1e"),
    ("背光3档   ", "55 aa 02 03 00 00 00 08"),
    ("背光4档   ", "55 aa 02 04 00 00 00 6a"),
    ("背光5档   ", "55 aa 02 05 00 00 00 7c"),
    ("校时帧1   ", "55 aa 04 07 ea 0a 18 0f 1d 17 64"),
    ("校时帧2   ", "55 aa 04 07 ea 0a 18 0f 1d 19 4e"),
]


def check_samples():
    """用 11 条样例帧验证 Python 参考实现本身是对的。返回失败条数。"""
    print("=== CRC8 对拍（11 条老师样例帧）===")
    bad = 0
    for name, s in SAMPLES:
        bs = bytes(int(x, 16) for x in s.split())
        calc = crc8(bs[:-1])
        ok = calc == bs[-1]
        bad += 0 if ok else 1
        print("%s 算出 0x%02X 帧内 0x%02X  %s"
              % (name, calc, bs[-1], "PASS" if ok else "FAIL"))
    print("    -> %d/%d 通过" % (len(SAMPLES) - bad, len(SAMPLES)))
    return bad


def print_crc16_baseline():
    print("\n=== CRC16 基准值 ===")
    cases = [
        ("空串",                b""),
        ("单字节 00",            b"\x00"),
        ("单字节 FF",            b"\xff"),
        ("123456789(标准值)",   b"123456789"),
        ("55 AA 01 01 00 00 00", bytes([0x55, 0xAA, 0x01, 0x01, 0, 0, 0])),
        ("00..2D (46 字节)",    bytes(range(46))),
    ]
    for name, v in cases:
        c = crc16_modbus(v)
        print("%-22s -> 0x%04X  (高字节 0x%02X 在前, 低字节 0x%02X 在后)"
              % (name, c, c >> 8, c & 0xFF))

    # 标准校验值：CRC-16/MODBUS("123456789") = 0x4B37
    ref = crc16_modbus(b"123456789")
    if ref != 0x4B37:
        print("    [FAIL] 标准值应为 0x4B37，实得 0x%04X" % ref)
        return 1
    print("    -> 标准值 123456789 = 0x4B37 校验通过")
    return 0


# ---------------------------------------------------------------- 全范围向量

def build_vectors():
    """覆盖全部字节取值范围：单字节穷举 + 关键组合 + 随机长度 + 边界。"""
    rows = []

    # 1) 单字节穷举 0x00~0xFF —— 直接满足计划书 3.3.2 第 4 条的「全部字节取值范围」
    for b in range(256):
        d = bytes([b])
        rows.append((d, crc8(d), crc16_modbus(d)))

    # 2) 两字节关键组合：协议里实际会出现的那些字节
    key = (0x00, 0x55, 0xAA, 0xFF)
    for a in key:
        for b in key:
            d = bytes([a, b])
            rows.append((d, crc8(d), crc16_modbus(d)))

    # 3) 随机长度 1~48（上行帧最多 46 字节参与校验）
    random.seed(20261128)      # 固定种子：任何机器任何时候生成的向量都一致
    for _ in range(120):
        n = random.randint(1, 48)
        d = bytes(random.getrandbits(8) for _ in range(n))
        rows.append((d, crc8(d), crc16_modbus(d)))

    # 4) 边界：全 0、全 FF、递增 46 字节（正是真实帧上 crc16 的计算范围）
    for d in (bytes([0x00]) * 46, bytes([0xFF]) * 46, bytes(range(46))):
        rows.append((d, crc8(d), crc16_modbus(d)))

    return rows


def emit_vectors(path):
    rows = build_vectors()
    meta = []
    flat = []
    off = 0

    for d, c8, c16 in rows:
        meta.append((off, len(d), c8, c16))
        flat.extend(d)
        off += len(d)

    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* 由 tools/ref_crc.py --emit 生成，请勿手改。\n")
        f.write(" * 参考值全部由 Python 独立实现算出，与 src/crc.c 不共享任何代码，\n")
        f.write(" * 目的是让 C 侧「自算自校」的假通过变为不可能。\n")
        f.write(" * 全部数据放在一个扁平数组里，靠偏移表定位，不使用复合字面量，\n")
        f.write(" * 任何 C99 编译器都能吃下，不依赖 GCC 扩展。\n")
        f.write(" */\n")
        f.write("#ifndef CRC_VECTORS_H\n#define CRC_VECTORS_H\n\n")

        f.write("static const unsigned char VEC_DATA[] = {\n")
        for i in range(0, len(flat), 12):
            f.write("    " + ",".join("0x%02X" % x for x in flat[i:i + 12]) + ",\n")
        f.write("};\n\n")

        f.write("struct crc_vec { unsigned off; unsigned n;")
        f.write(" unsigned char c8; unsigned short c16; };\n\n")
        f.write("static const struct crc_vec VEC[] = {\n")
        for off_, n, c8, c16 in meta:
            f.write("    {%u, %u, 0x%02X, 0x%04X},\n" % (off_, n, c8, c16))
        f.write("};\n\n")

        f.write("#define VEC_N        (sizeof(VEC) / sizeof(VEC[0]))\n")
        f.write("#define VEC_PTR(i)   (VEC_DATA + VEC[i].off)\n\n")
        f.write("#endif /* CRC_VECTORS_H */\n")

    print("\n=== 已生成 %d 组向量（数据 %d 字节）-> %s ==="
          % (len(rows), len(flat), path))
    return 0


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--emit":
        sys.exit(emit_vectors(sys.argv[2]))

    bad = check_samples() + print_crc16_baseline()
    print("\n===== %s =====" % ("PASS" if bad == 0 else "FAIL %d" % bad))
    sys.exit(0 if bad == 0 else 1)
