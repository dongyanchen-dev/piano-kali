// SPDX-License-Identifier: GPL-2.0-only
/*
 * mi_fp - Xiaomi fingerprint power/reset glue for the piano board.
 *
 * The sensor sits behind a vendor platform node ("xiaomi,xiaomi-fp") whose
 * resources are:
 *
 *   fp_3v3_vreg-supply           3v3 rail
 *   pinctrl reset_high/reset_low reset line (gpio73)
 *   pinctrl irq_default          interrupt line  (gpio85)
 *   netlink-event                25
 *
 * The node lives under /firmware/piano-stock-overlay/target in the live DT,
 * which is not a simple-bus, so the kernel never creates a platform device for
 * it. We look it up by compatible and create the device ourselves.
 *
 * The SPI data path is a separate driver (ir_spi); this module only owns the
 * rails and the reset line and exposes /dev/xiaomi-fp with power ioctls.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/pinctrl/consumer.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/sysfs.h>
#include <linux/device.h>

#define DRV_NAME	"xiaomi-fp"

#define FP_IOC_MAGIC		0xF9
#define FP_IOC_ENABLE_POWER	_IO(FP_IOC_MAGIC, 1)
#define FP_IOC_DISABLE_POWER	_IO(FP_IOC_MAGIC, 2)
#define FP_IOC_ENABLE_SPI_CLK	_IO(FP_IOC_MAGIC, 3)
#define FP_IOC_DISABLE_SPI_CLK	_IO(FP_IOC_MAGIC, 4)
#define FP_IOC_RESET_HIGH	_IO(FP_IOC_MAGIC, 5)
#define FP_IOC_RESET_LOW	_IO(FP_IOC_MAGIC, 6)

struct mi_fp {
	struct device *dev;
	struct regulator *vreg;
	struct pinctrl *pinctrl;
	struct pinctrl_state *st_high;
	struct pinctrl_state *st_low;
	struct miscdevice misc;
	bool powered;
};

static struct mi_fp *g_fp;

static int mi_fp_power(struct mi_fp *fp, bool on)
{
	int ret = 0;

	if (!fp->vreg)
		return 0;
	if (on == fp->powered)
		return 0;

	if (on)
		ret = regulator_enable(fp->vreg);
	else
		ret = regulator_disable(fp->vreg);

	if (!ret)
		fp->powered = on;
	return ret;
}

static long mi_fp_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct mi_fp *fp = g_fp;

	if (!fp)
		return -ENODEV;

	switch (cmd) {
	case FP_IOC_ENABLE_POWER:
		return mi_fp_power(fp, true);
	case FP_IOC_DISABLE_POWER:
		return mi_fp_power(fp, false);
	case FP_IOC_ENABLE_SPI_CLK:
	case FP_IOC_DISABLE_SPI_CLK:
		return 0;
	case FP_IOC_RESET_HIGH:
		if (!fp->pinctrl || !fp->st_high)
			return -ENODEV;
		return pinctrl_select_state(fp->pinctrl, fp->st_high);
	case FP_IOC_RESET_LOW:
		if (!fp->pinctrl || !fp->st_low)
			return -ENODEV;
		return pinctrl_select_state(fp->pinctrl, fp->st_low);
	default:
		return -ENOTTY;
	}
}

static const struct file_operations mi_fp_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= mi_fp_ioctl,
	.compat_ioctl	= mi_fp_ioctl,
	.llseek		= noop_llseek,
};

static ssize_t fp_powered_show(struct device *dev, struct device_attribute *a,
			  char *buf)
{
	return sysfs_emit(buf, "%d\n", g_fp && g_fp->powered);
}
static DEVICE_ATTR_RO(fp_powered);

static struct attribute *mi_fp_attrs[] = { &dev_attr_fp_powered.attr, NULL };
ATTRIBUTE_GROUPS(mi_fp);

static int mi_fp_probe(struct platform_device *pdev)
{
	struct mi_fp *fp;
	long err;

	if (g_fp) {
		dev_info(&pdev->dev, "already up\n");
		return 0;
	}

	fp = devm_kzalloc(&pdev->dev, sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;
	fp->dev = &pdev->dev;

	/* 供电：DT 里是 fp_3v3_vreg-supply，名字必须写成 fp_3v3_vreg */
	fp->vreg = devm_regulator_get_optional(fp->dev, "fp_3v3_vreg");
	if (IS_ERR(fp->vreg)) {
		err = PTR_ERR(fp->vreg);
		dev_info(fp->dev, "no fp_3v3_vreg (%ld), continue\n", err);
		fp->vreg = NULL;
	}

	fp->pinctrl = devm_pinctrl_get(fp->dev);
	if (IS_ERR(fp->pinctrl)) {
		dev_info(fp->dev, "no pinctrl (%ld)\n", PTR_ERR(fp->pinctrl));
		fp->pinctrl = NULL;
	} else {
		fp->st_high = pinctrl_lookup_state(fp->pinctrl, "reset_high");
		if (IS_ERR(fp->st_high))
			fp->st_high = NULL;
		fp->st_low = pinctrl_lookup_state(fp->pinctrl, "reset_low");
		if (IS_ERR(fp->st_low))
			fp->st_low = NULL;
	}

	fp->misc.minor = MISC_DYNAMIC_MINOR;
	fp->misc.name = DRV_NAME;
	fp->misc.fops = &mi_fp_fops;
	fp->misc.parent = fp->dev;
	fp->misc.groups = mi_fp_groups;
	err = misc_register(&fp->misc);
	if (err)
		return err;

	g_fp = fp;
	dev_info(fp->dev, "ready: vreg=%s pinctrl=%s reset=%s\n",
		 fp->vreg ? "yes" : "no",
		 fp->pinctrl ? "yes" : "no",
		 (fp->st_high && fp->st_low) ? "yes" : "no");
	return 0;
}

static void mi_fp_teardown(void)
{
	struct mi_fp *fp = g_fp;

	if (!fp)
		return;
	mi_fp_power(fp, false);
	misc_deregister(&fp->misc);
	g_fp = NULL;
}

static int __init mi_fp_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;
	struct platform_device *have;

	np = of_find_compatible_node(NULL, NULL, "xiaomi,xiaomi-fp");
	if (!np) {
		pr_err(DRV_NAME ": no DT node\n");
		return -ENODEV;
	}
	pr_info(DRV_NAME ": node %pOF\n", np);

	have = of_find_device_by_node(np);
	if (have) {
		of_node_put(np);
		return mi_fp_probe(have);
	}

	pdev = of_platform_device_create(np, DRV_NAME, NULL);
	if (!pdev) {
		of_node_put(np);
		return -ENOMEM;
	}
	return mi_fp_probe(pdev);
}

static void __exit mi_fp_exit(void)
{
	mi_fp_teardown();
}

module_init(mi_fp_init);
module_exit(mi_fp_exit);

MODULE_DESCRIPTION("Xiaomi fingerprint power/reset glue (piano)");
MODULE_LICENSE("GPL");