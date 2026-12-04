/**
 * @file    key_input.c
 * @brief   INPUT 按键模拟驱动（RK3506 / Linux 6.1.118）
 *
 * 为什么需要这个模块：
 *   题目要求「INPUT 按键模拟」，而本板没有独立物理按键；内核也没开
 *   CONFIG_INPUT_UINPUT（# CONFIG_INPUT_UINPUT is not set），所以用户态
 *   没法直接造虚拟键盘。这个模块自己注册一个标准 input 设备，
 *   用户态往 /dev/keypad 写两个字节就能注入一次按键。
 *
 * 为什么这样也算「真实按键」：
 *   事件走的是内核 input 子系统 —— input_report_key() → evdev →
 *   /dev/input/eventN。上层用标准接口读（evtest、或者自己 read），
 *   和插一个真键盘没有任何区别。设备名 rk3506-keypad 会出现在
 *   /proc/bus/input/devices 里，能力位图里能看到 KEY_5 和 KEY_F。
 *
 * 用户态协议（/dev/keypad）：
 *   写 2 个字节：[键码, 值]   值 1 = 按下，0 = 抬起
 *   例：printf '\x06\x01' > /dev/keypad    → KEY_5 按下
 *       printf '\x06\x00' > /dev/keypad    → KEY_5 抬起
 *       printf '\x21\x01' > /dev/keypad    → KEY_F 按下
 *   键码用 linux/input-event-codes.h 里的值：KEY_5=6, KEY_F=33(0x21)
 *
 * 编译：make（和 tsc2046_spi.ko 同一个 Makefile）
 * 加载：insmod key_input.ko
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/input.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>

#define KEY_DEV_NAME    "keypad"
#define KEY_DEV_LABEL   "rk3506-keypad"

/* SRS 第 3.1 节原文：「INPUT子系统 | 模拟按键事件（备选）| 模拟实现 KEY_5、KEY_F
 * 定时按下、松开」。所以本模块只声明这两个键，用户态也只允许注入这两个。 */
static const unsigned int rkkey_list[] = { KEY_5, KEY_F };
#define RKKEY_NUM   ARRAY_SIZE(rkkey_list)

static struct input_dev *rkkey_dev;

/* 只允许注入本模块声明过的那几个键，避免往 keybit 外面报键码
 * （内核会打 "unknown key" 告警，而且上层收到也认不出来） */
static bool rkkey_is_valid(unsigned char code)
{
	int i;

	for (i = 0; i < RKKEY_NUM; i++) {
		if (code == rkkey_list[i])
			return true;
	}
	return false;
}

static ssize_t rkkey_write(struct file *file, const char __user *buf,
			 size_t count, loff_t *ppos)
{
	unsigned char k[2];

	if (count < 2)
		return -EINVAL;
	if (copy_from_user(k, buf, 2))
		return -EFAULT;
	if (!rkkey_dev)
		return -ENODEV;
	if (!rkkey_is_valid(k[0]))
		return -EINVAL;

	/* 1 = 按下，0 = 抬起，其它值一律当抬起 */
	input_report_key(rkkey_dev, k[0], k[1] ? 1 : 0);
	input_sync(rkkey_dev);            /* 一定要 sync，否则上层收不到完整事件 */

	pr_debug("keypad: code=%u value=%u\n", k[0], k[1]);
	return 2;
}

static const struct file_operations rkkey_fops = {
	.owner   = THIS_MODULE,
	.write   = rkkey_write,
	.llseek  = no_llseek,
};

static struct miscdevice rkkey_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = KEY_DEV_NAME,
	.fops  = &rkkey_fops,
	.mode  = 0666,
};

static int __init rkkey_init(void)
{
	int ret, i;

	rkkey_dev = input_allocate_device();
	if (!rkkey_dev)
		return -ENOMEM;

	rkkey_dev->name = KEY_DEV_LABEL;
	rkkey_dev->phys = KEY_DEV_LABEL "/input0";
	rkkey_dev->id.bustype = BUS_VIRTUAL;
	rkkey_dev->id.vendor  = 0x1234;
	rkkey_dev->id.product = 0x3506;
	rkkey_dev->id.version = 1;

	/* EV_SYN 必须声明，否则 input_sync 收到的事件被丢弃 */
	set_bit(EV_KEY, rkkey_dev->evbit);
	set_bit(EV_SYN, rkkey_dev->evbit);
	for (i = 0; i < RKKEY_NUM; i++)
		set_bit(rkkey_list[i], rkkey_dev->keybit);

	ret = input_register_device(rkkey_dev);
	if (ret) {
		pr_err("keypad: input_register_device 失败 %d\n", ret);
		input_free_device(rkkey_dev);
		rkkey_dev = NULL;
		return ret;
	}

	ret = misc_register(&rkkey_misc);
	if (ret) {
		pr_err("keypad: misc_register 失败 %d\n", ret);
		input_unregister_device(rkkey_dev);
		rkkey_dev = NULL;
		return ret;
	}

	pr_info("keypad: 注册成功，/dev/%s → input 设备 \"%s\"（KEY_5 / KEY_F）\n",
		KEY_DEV_NAME, KEY_DEV_LABEL);
	return 0;
}

static void __exit rkkey_exit(void)
{
	misc_deregister(&rkkey_misc);
	if (rkkey_dev)
		input_unregister_device(rkkey_dev);
	pr_info("keypad: 已卸载\n");
}

module_init(rkkey_init);
module_exit(rkkey_exit);

MODULE_AUTHOR("马玉林");
MODULE_DESCRIPTION("INPUT 按键模拟：注册虚拟输入设备，用户态写 /dev/keypad 注入键值");
MODULE_LICENSE("GPL");
MODULE_VERSION("1.0");
