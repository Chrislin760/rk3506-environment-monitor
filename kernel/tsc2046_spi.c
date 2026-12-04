#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/spi/spi.h>
#include <linux/of.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>
#include <linux/wait.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>

#include "../inc/tsc2046_uapi.h"

/* 命令字节格式：START(1) A2A1A0 MODE(1) SER/DFR(1) PD1 PD0
 *
 * ★ PD 两位是电流关键：
 *   PD=00  转换完立刻进低功耗、输入断开，要靠 PENIRQ 唤醒
 *   PD=11  不省电，驱动器和 ADC 一直开着
 *
 * 本板 PENIRQ 浮空（没有上拉），用 PD=00 会造成：
 *   第一次转换读到真值 → 芯片进低功耗 → PENIRQ 醒不过来 →
 *   之后每次读到的都是开路值（X 顶 4095 / Y 掉 0，映射后就是 2047 / 0）。
 * 所以这里把 PD 置成 11，让芯片一直开着，不再依赖 PENIRQ。
 */
#define TSC_PD_ALWAYS_ON 0x03       /* PD1=1 PD0=1：不省电，PENIRQ 禁止 */

#define TSC_CMD_X       (0x90 | TSC_PD_ALWAYS_ON)   /* 读 X 差分 */
#define TSC_CMD_Y       (0xD0 | TSC_PD_ALWAYS_ON)   /* 读 Y 差分 */
#define TSC_CMD_X_SE    (0x94 | TSC_PD_ALWAYS_ON)   /* 读 X 单端 */
#define TSC_CMD_Y_SE    (0xD4 | TSC_PD_ALWAYS_ON)   /* 读 Y 单端 */

/* Z1：压力/接触电阻测量（A2A0=011，差分模式）。
 *
 * 为什么要它：本板 PENIRQ 没有外部上拉，PD=11 又会让芯片把 PENIRQ 输出
 * 整个关掉，所以 pendown 那根线永远读不到"按下"。结果是驱动只能当
 * "一直按着"处理，没摸屏幕时也往外推浮空读数 —— 界面上就是一个不动的
 * 幽灵点。
 *
 * 四线屏没被按时，X 层和 Y 层是断开的，Z1 测不到电流通路，读回值贴近 0；
 * 手指一按上去，两层导通，Z1 立刻跳到几百以上。所以拿 Z1 当"抬手判别"
 * 比 PENIRQ 更可靠，而且不依赖任何外部电路。
 */
#define TSC_CMD_Z1      (0xB0 | TSC_PD_ALWAYS_ON)   /* 读 Z1 */
#define TSC_SPI_HZ      1000000     /* dts 里 spi-max-frequency 也是 1MHz */
#define TSC_DEF_POLL_MS 20

/* 同一个点连续采样几次取中值？1 = 不滤波。留成宏方便后期加。 */
#define TSC_OVERSAMPLE  1

struct tsc_dev{
	struct spi_device *spi;
	struct gpio_desc *pendown;
	int irq;
	int poll_ms;

	struct cdev cdev;
	dev_t devno;
	struct class *cls;
	struct device *dev;
	spinlock_t lock;
	struct tsc_report latest;
	u32 seq;
	u32 acked;
	wait_queue_head_t wq;
	struct delayed_work poll;
	bool opened;
	bool logged; 
	int  warmup;          /* Z1 上电瞬态屏蔽计数，见 tsc_poll_work */
	struct mutex open_lock;

};

static int poll_ms = TSC_DEF_POLL_MS;
module_param(poll_ms,int,0644);
MODULE_PARM_DESC(poll_ms, "触摸采样周期(ms)，默认 20，协议要求 ≤50");
static bool invert_pendown;
module_param(invert_pendown, bool, 0644);
MODULE_PARM_DESC(invert_pendown, "1 = 反转 pendown 逻辑电平，默认 0");

static int debug_raw;
module_param(debug_raw, int, 0644);
MODULE_PARM_DESC(debug_raw, "1 = 打印每次 SPI 读回的原始字节");

static bool single_ended;
module_param(single_ended, bool, 0644);
MODULE_PARM_DESC(single_ended, "1 = 用单端模式命令(0x94/0xD4)，默认 0");
static int settle_us = 50;
module_param(settle_us, int, 0644);
MODULE_PARM_DESC(settle_us, "两次转换之间的稳定等待(us)，默认 50");

/* 纯轮询开关。
 *
 * 为什么需要它：TSC2046 按下时会拉低 PENIRQ，但只要一开始 SPI 转换，
 * PENIRQ 就会释放为高；转换结束手指还按着，它重新拉低 → 又一个下降沿。
 * 于是"中断→转换→再中断"形成正反馈，实测按住时 6000 次/秒，
 * workqueue 被饿死，poll_work 一次都跑不完，用户态只能拿到 0 个样本。
 *
 * 打开本开关后完全不用中断，每 poll_ms(20ms) 查一次 pendown，
 * 即 50Hz —— 协议只要求 ≤50ms 刷新，够用，且彻底避开自激。
 */
static bool force_poll = true;
module_param(force_poll, bool, 0644);
MODULE_PARM_DESC(force_poll, "1 = 不用中断，纯轮询（PENIRQ 自激时用），默认 1");

/* Z1 抬手判别阈值。0 = 关闭。
 *
 * 2026-11-28 本板实测（PD=11，dbg_z 采样）：
 *   没触摸：z1 = 0 ~ 2（连续 6 秒稳定，偶尔 insmod 后 0.5 秒内有 ~800 的瞬态）
 *   按住：  z1 = 470 ~ 610
 * 差两个数量级，所以取 50 当阈值，既不会漏掉轻触，也不会被浮空值误触发。
 * 上电瞬态用下面的 warmup 挡掉。
 */
static int pen_z1_min = 50;
module_param(pen_z1_min, int, 0644);
MODULE_PARM_DESC(pen_z1_min, "Z1 原始值低于此值判定为抬手，0=关闭，默认 50");

/* >0 时每 N 次轮询打印一次 Z1，专门用来标定 pen_z1_min，平时留 0 */
static int dbg_z;
module_param(dbg_z, int, 0644);
MODULE_PARM_DESC(dbg_z, ">0 时每 N 次轮询打印一次 Z1 读数");

static int tsc_read_adc(struct tsc_dev *d,u8 cmd,u16 *out)
{
	u8 tx[3]={cmd,0x00,0x00};
	u8 rx[3];
	struct spi_transfer xfer={
		.tx_buf=tx,
		.rx_buf=rx,
		.len=3,
		.speed_hz=TSC_SPI_HZ,
	};
	int ret;
	ret=spi_sync_transfer(d->spi,&xfer,1);
	if(ret)
	{
		return ret;
	}
		if (settle_us > 0)
		udelay(settle_us);

	ret=spi_sync_transfer(d->spi,&xfer,1);
	if(ret)
		return ret;
	*out=((u16)rx[1]<<8|rx[2])>>4;
	if(*out>TSC_ADC_MAX)
	{
		*out=TSC_ADC_MAX;
	}
		if (debug_raw)
		{
		dev_info(&d->spi->dev, "cmd=0x%02X rx=%02X %02X %02X -> %u\n",
			 cmd, rx[0], rx[1], rx[2], *out);
		}
	return 0;
}

static void tsc_selftest(struct tsc_dev *d)
{
	static const struct {
		u8          cmd;
		const char *name;
	} tbl[] = {
		{ 0x90, "X 差分" }, { 0xD0, "Y 差分" },
		{ 0x94, "X 单端" }, { 0xD4, "Y 单端" },
		{ 0x87, "TEMP0" },
	};
	u16 v;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(tbl); i++) {
		v = 0;
		ret = tsc_read_adc(d, tbl[i].cmd, &v);
		dev_info(&d->spi->dev, "自检 %-8s cmd=0x%02X ret=%d 值=%u\n",
			 tbl[i].name, tbl[i].cmd, ret, v);
	}
}


static void tsc_push(struct tsc_dev *d,const struct tsc_report *r)
{
	unsigned long flags;
	spin_lock_irqsave(&d->lock,flags);
	d->latest=*r;
	d->seq++;
	spin_unlock_irqrestore(&d->lock,flags);
	wake_up_interruptible(&d->wq);

}

static bool tsc_has_new(struct tsc_dev *d)
{
	return READ_ONCE(d->seq)!=READ_ONCE(d->acked);
}

static void tsc_poll_work(struct work_struct *work)
{
	struct tsc_dev *d = container_of(to_delayed_work(work), struct tsc_dev, poll);
	struct tsc_report r = { .pressed = 0, .reserved = 0, .x = 0, .y = 0 };
	u16 x = 0, y = 0;
	int i, pressed;
	u8 cx = single_ended ? TSC_CMD_X_SE : TSC_CMD_X;
	u8 cy = single_ended ? TSC_CMD_Y_SE : TSC_CMD_Y;
	static int dbg_cnt;
	static int z_cnt;

	/* 有 pendown 脚就以它为准；没有就认为一直在按（纯轮询模式，只在有中断时才跑） */
	if (!d->pendown) {
		pressed = 1;
	} else {
		int raw = gpiod_get_value_cansleep(d->pendown);

		pressed = invert_pendown ? !raw : raw;
		/* debug_raw=1 时打前 40 次：raw 是 gpiod 返回的逻辑值，
		 * 按住屏幕若仍为 0，说明 dts 的 ACTIVE_LOW 没生效 */
		if (debug_raw && dbg_cnt < 40) {
			dbg_cnt++;
			dev_info(&d->spi->dev, "poll raw=%d invert=%d pressed=%d\n",
				 raw, invert_pendown, pressed);
		}
	}

	/* Z1 抬手判别。开了 pen_z1_min 就以 Z1 为准，直接覆盖 pendown 的结论。
	 *
	 * 注意是"覆盖"不是"只往 0 压"：本板 pendown 脚静止时逻辑值是 0，
	 * 如果只做降级，pressed 会永远是 0，怎么摸都出不来样本。 */
	{
		u16 z1 = 0;

		if (pen_z1_min > 0 || dbg_z > 0) {
			if (tsc_read_adc(d, TSC_CMD_Z1, &z1) == 0) {
				/* 上电头 50 次（约 1 秒）Z1 有残留电荷造成的瞬态，
				 * 实测能到 800，会被误判成"按住"，所以先挡掉 */
				if (d->warmup < 50) {
					d->warmup++;
					pressed = 0;
				} else if (pen_z1_min > 0) {
					pressed = ((int)z1 >= pen_z1_min) ? 1 : 0;
				}
			} else {
				z1 = 0xFFFF;    /* 读失败，标一个不可能的值 */
			}
		}

		if (!pressed) {
			/* 调试时把抬手分支的 z1 也打出来，否则调阈值只能瞎猜 */
			if (dbg_z > 0 && (++z_cnt % dbg_z) == 0)
				dev_info(&d->spi->dev, "z1=%u RELEASED (thr=%d)\n",
					 z1, pen_z1_min);

			tsc_push(d, &r);          /* 抬起，通知用户态一次，然后停 */
			if (!d->logged) {
				dev_info(&d->spi->dev, "首个样本就是抬起(pressed=0)，本轮不采样\n");
				d->logged = true;
			}
			if (d->irq <= 0)
				schedule_delayed_work(&d->poll,
						      msecs_to_jiffies(d->poll_ms));

			return;
		}
		for (i = 0; i < TSC_OVERSAMPLE; i++) {
			if (tsc_read_adc(d, cx, &x) || tsc_read_adc(d, cy, &y))
				goto retry;
		}

		/* z1 和 x/y 打在同一行：这样一眼能看出"这一行到底是不是真摸" */
		if (dbg_z > 0 && (++z_cnt % dbg_z) == 0)
			dev_info(&d->spi->dev, "z1=%u x=%u y=%u (thr=%d)\n",
				 z1, x, y, pen_z1_min);
	}

	r.pressed  = 1;
	r.x        = x;
	r.y        = y;
	tsc_push(d, &r);

retry:
	if (pressed)
		schedule_delayed_work(&d->poll, msecs_to_jiffies(d->poll_ms));
}

static irqreturn_t tsc_irq(int irq,void *data)
{
	struct tsc_dev *d =data;
	mod_delayed_work(system_wq,&d->poll,0);
	return IRQ_HANDLED;
}

static int tsc_open(struct inode *inode,struct file *file)
{
	struct tsc_dev *d=container_of(inode->i_cdev,struct tsc_dev,cdev);
	mutex_lock(&d->open_lock);
	if(d->opened)
	{
		mutex_unlock(&d->open_lock);
		return -EBUSY;
	}
	d->opened=true;
	mutex_unlock(&d->open_lock);
	file->private_data=d;

	/* ★ 必须在这里重启轮询。
	 *
	 * tsc_release() 里 cancel_delayed_work_sync(&d->poll) 之后没有重排，
	 * 所以如果没有这一步，驱动一辈子只能工作一次：
	 *   第一次 open 能采到数据 → close 时 cancel → 之后再 open 永远 0 样本
	 *   （用户态唯一的反应就是"读到一个残留样本，然后死掉"）
	 *
	 * schedule_delayed_work 对已经挂着的 work 是空操作，重复调用安全。
	 */
	if (d->irq <= 0)
		schedule_delayed_work(&d->poll, msecs_to_jiffies(d->poll_ms));

	return 0;
}

static int tsc_release(struct inode *inode, struct file *file)
{
	struct tsc_dev *d = file->private_data;

	cancel_delayed_work_sync(&d->poll);
	mutex_lock(&d->open_lock);
	d->opened = false;
	mutex_unlock(&d->open_lock);
	return 0;
}

static ssize_t tsc_read(struct file *file, char __user *buf, size_t count, loff_t *ppos)
{
	struct tsc_dev *d = file->private_data;
	struct tsc_report r;
	unsigned long flags;
	int ret;

	if (count < sizeof(r))
		return -EINVAL;

	if (!tsc_has_new(d)) {
		if (file->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(d->wq, tsc_has_new(d));
		if (ret)
			return ret;
	}

	spin_lock_irqsave(&d->lock, flags);
	r = d->latest;
	d->acked = d->seq;
	spin_unlock_irqrestore(&d->lock, flags);

	if (copy_to_user(buf, &r, sizeof(r)))
		return -EFAULT;

	return sizeof(r);
}
static const struct file_operations tsc_fops={
	.owner=THIS_MODULE,
	.open=tsc_open,
	.release=tsc_release,
	.read=tsc_read,
	.llseek=no_llseek,
};

static int tsc_probe(struct spi_device *spi)
{
	struct tsc_dev *d;
	int ret;

	d = devm_kzalloc(&spi->dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;

	d->spi     = spi;
	d->poll_ms = poll_ms;
	/* 协议要求采集周期 ≤50ms；下限 5ms 防止误传 0 把 CPU 打满 */
	if (d->poll_ms < 5)
		d->poll_ms = 5;
	if (d->poll_ms > 50) {
		dev_warn(&spi->dev, "poll_ms=%d 超过协议上限 50ms，已钳到 50\n", d->poll_ms);
		d->poll_ms = 50;
	}
	spin_lock_init(&d->lock);
	mutex_init(&d->open_lock);
	init_waitqueue_head(&d->wq);
	INIT_DELAYED_WORK(&d->poll, tsc_poll_work);

	spi->bits_per_word = 8;
	spi->mode          = SPI_MODE_0;   /* tsc2046：C POL=0, CPHA=0 */
	ret = spi_setup(spi);
	if (ret) {
		dev_err(&spi->dev, "spi_setup 失败: %d\n", ret);
		return ret;
	}

	/* pendown 脚可选，没有就退化成纯轮询 */
	d->pendown = devm_gpiod_get_optional(&spi->dev, "pendown", GPIOD_IN);
	if (IS_ERR(d->pendown)) {
		ret = PTR_ERR(d->pendown);
		dev_err(&spi->dev, "获取 pendown-gpio 失败: %d\n", ret);
		return ret;
	}

	/* 字符设备：申请设备号 → 初始化 cdev → 加进内核 */
	ret = alloc_chrdev_region(&d->devno, 0, 1, TSC_DEV_NAME);
	if (ret) {
		dev_err(&spi->dev, "alloc_chrdev_region 失败: %d\n", ret);
		return ret;
	}

	cdev_init(&d->cdev, &tsc_fops);
	d->cdev.owner = THIS_MODULE;
	ret = cdev_add(&d->cdev, d->devno, 1);
	if (ret) {
		dev_err(&spi->dev, "cdev_add 失败: %d\n", ret);
		goto err_unregister;
	}

	/* 6.1 内核是单参数 class_create，写 (THIS_MODULE, name) 会报参数过多 */
	d->cls = class_create(THIS_MODULE, TSC_DEV_NAME);
	if (IS_ERR(d->cls)) {
		ret = PTR_ERR(d->cls);
		dev_err(&spi->dev, "class_create 失败: %d\n", ret);
		goto err_cdev;
	}

	/* udev/mdev 据此自动创建 /dev/tsc2046 */
	d->dev = device_create(d->cls, &spi->dev, d->devno, NULL, TSC_DEV_NAME);
	if (IS_ERR(d->dev)) {
		ret = PTR_ERR(d->dev);
		dev_err(&spi->dev, "device_create 失败: %d\n", ret);
		goto err_class;
	}

	/* force_poll=1 时压根不申请中断，直接走轮询（见文件上方说明） */
	d->irq = force_poll ? 0 : spi->irq;
	if (d->irq > 0) {
		ret = devm_request_irq(&spi->dev, d->irq, tsc_irq, 0,
				       TSC_DEV_NAME, d);
		if (ret) {
			dev_warn(&spi->dev, "申请中断 %d 失败(%d)，改为纯轮询\n", d->irq, ret);
			d->irq = 0;
		}
	}

	if (!d->irq) {
		dev_warn(&spi->dev, "无中断，走纯轮询模式：每 %dms 查一次 pendown\n",
			 d->poll_ms);
		schedule_delayed_work(&d->poll, msecs_to_jiffies(d->poll_ms));
	}

	spi_set_drvdata(spi, d);
	tsc_selftest(d);
	dev_info(&spi->dev, "probe 成功，设备号 %d:%d，/dev/%s，irq=%d，poll=%dms\n",
		 MAJOR(d->devno), MINOR(d->devno), TSC_DEV_NAME, d->irq, d->poll_ms);
	return 0;

err_class:
	class_destroy(d->cls);
err_cdev:
	cdev_del(&d->cdev);
err_unregister:
	unregister_chrdev_region(d->devno, 1);
	return ret;
}

static void tsc_remove(struct spi_device *spi)
{
	struct tsc_dev *d = spi_get_drvdata(spi);

	cancel_delayed_work_sync(&d->poll);
	if (d->irq > 0)
		devm_free_irq(&spi->dev, d->irq, d);

	device_destroy(d->cls, d->devno);
	class_destroy(d->cls);
	cdev_del(&d->cdev);
	unregister_chrdev_region(d->devno, 1);

	dev_info(&spi->dev, "remove 完成\n");
}

/*
 * 注意这里写的是 "mylab,tsc2046"，不是 "ti,tsc2046"。
 * 写成内核那个值，ads7846 会先匹配走，本驱动根本 probe 不到。
 */
static const struct of_device_id tsc_of_match[] = {
	{ .compatible = "mylab,tsc2046" },
	{ }
};
MODULE_DEVICE_TABLE(of, tsc_of_match);

static struct spi_driver tsc_driver = {
	.driver = {
		.name           = TSC_DEV_NAME,
		.of_match_table = tsc_of_match,
	},
	.probe  = tsc_probe,
	.remove = tsc_remove,
};
module_spi_driver(tsc_driver);

MODULE_AUTHOR("马玉林");
MODULE_DESCRIPTION("TSC2046 四线电阻触摸屏 SPI 字符设备驱动 (RK3506)");
MODULE_LICENSE("GPL");
MODULE_VERSION("1.0");
