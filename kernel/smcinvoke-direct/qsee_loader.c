// SPDX-License-Identifier: GPL-2.0-only
/*
 * qsee_loader — minimal QSEECom app loader probe.
 *
 * The fingerprint TA is a classic QSEECom trustlet: it must be handed to the
 * TEE with QSEOS_APP_START (TZ app manager) before anything can talk to it.
 * This module does exactly that, with no qseecom driver in the tree.
 *
 * SMC ids (TZ_SYSCALL_CREATE_SMC_ID(50, 1, cmd) | ARM_SMCCC fast-call bit):
 *   APP_START     0x72000101   args: mdt_len, img_len, phy_addr  (all VAL)
 *   APP_SHUTDOWN  0x72000102   args: app_id
 *   APP_LOOKUP    0x72000103   args: name_phys, name_len        (RW, VAL)
 *
 * Argument word (QTI layout): nargs in bits 3:0, two bits per argument
 * (00 = value, 01 = read-only buffer, 10 = read/write buffer) from bit 4.
 *
 * The image is the b00..b0N split trustlet concatenated into one file:
 *   cat fingerpr_ann.b0* > /lib/firmware/goodix/fingerpr_ann.img
 * mdt_len is the size of the b00 header segment.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/firmware/qcom/qcom_tzmem.h>

#define TZ_APP_START_ID		0x72000101UL
#define TZ_APP_SHUTDOWN_ID	0x72000102UL
#define TZ_APP_LOOKUP_ID	0x72000103UL

/* nargs in bits 3:0, 2 bits per arg from bit 4 (00 VAL, 01 RO, 10 RW) */
#define ARGINFO_2_RW_VAL	(2u | (2u << 4) | (0u << 6))
#define ARGINFO_3_VAL		(3u)

static char *app_name = "fingerpr_ann";
module_param(app_name, charp, 0444);
MODULE_PARM_DESC(app_name, "TA name for APP_LOOKUP");

static char *img_path = "/lib/firmware/goodix/fingerpr_ann.img";
module_param(img_path, charp, 0444);
MODULE_PARM_DESC(img_path, "concatenated b00..b0N trustlet image");

static ulong mdt_len = 568;
module_param(mdt_len, ulong, 0444);
MODULE_PARM_DESC(mdt_len, "size of the b00 header segment");

extern struct qcom_tzmem_pool *qcom_scm_get_tzmem_pool(void);

static void show(const char *tag, const struct arm_smccc_res *r)
{
	pr_info("qsee_loader: %-12s a0=0x%lx a1=0x%lx a2=0x%lx a3=0x%lx\n",
		tag, (unsigned long)r->a0, (unsigned long)r->a1,
		(unsigned long)r->a2, (unsigned long)r->a3);
}

static int do_lookup(u32 *app_id)
{
	struct arm_smccc_res res;
	char *name;
	size_t len = strlen(app_name);

	name = kzalloc(64, GFP_KERNEL);
	if (!name)
		return -ENOMEM;
	strscpy(name, app_name, 64);

	memset(&res, 0, sizeof(res));
	arm_smccc_smc(TZ_APP_LOOKUP_ID, ARGINFO_2_RW_VAL,
		      virt_to_phys(name), len, 0, 0, 0, 0, &res);
	show("APP_LOOKUP", &res);
	kfree(name);

	/* result[0]=a1 status, result[1]=a2 resp type (0xEE01 = app id),
	 * result[2]=a3 payload */
	if ((s32)res.a1 == 0 && (u32)res.a2 == 0xEE01) {
		*app_id = (u32)res.a3;
		return 0;
	}
	return -ENOENT;
}

static int do_start(const void *img, size_t img_len, phys_addr_t pa, u32 *app_id)
{
	struct arm_smccc_res res;
	int retry;

	for (retry = 0; retry < 20; retry++) {
		memset(&res, 0, sizeof(res));
		arm_smccc_smc(TZ_APP_START_ID, ARGINFO_3_VAL,
			      mdt_len, img_len, pa, 0, 0, 0, &res);
		if ((s32)res.a0 != -EBUSY)
			break;
		msleep(30);
	}
	show("APP_START", &res);

	if ((s32)res.a1 == 0 && (u32)res.a2 == 0xEE01) {
		*app_id = (u32)res.a3;
		return 0;
	}
	return -EIO;
}

static int __init qsee_loader_init(void)
{
	struct qcom_tzmem_pool *pool;
	struct file *f;
	void *buf = NULL;
	phys_addr_t pa;
	loff_t size;
	ssize_t n;
	u32 app_id = 0;
	int ret = -EIO;

	pr_info("qsee_loader: app=%s image=%s mdt_len=%lu\n",
		app_name, img_path, mdt_len);

	/* 1. is it already in the TEE? */
	if (!do_lookup(&app_id)) {
		pr_info("qsee_loader: app already loaded, id=%u\n", app_id);
		return 0;
	}
	pr_info("qsee_loader: not loaded, loading image\n");

	/* 2. read the split trustlet */
	f = filp_open(img_path, O_RDONLY, 0);
	if (IS_ERR(f)) {
		pr_err("qsee_loader: cannot open %s (%ld)\n", img_path, PTR_ERR(f));
		return PTR_ERR(f);
	}
	size = i_size_read(file_inode(f));
	if (size <= 0 || size > 64 * 1024 * 1024) {
		pr_err("qsee_loader: bad image size %lld\n", size);
		fput(f);
		return -EINVAL;
	}

	/* 3. TEE-visible memory: contiguous and physically addressable */
	pool = qcom_scm_get_tzmem_pool();
	if (!pool) {
		pr_err("qsee_loader: no tzmem pool\n");
		fput(f);
		return -ENODEV;
	}
	buf = qcom_tzmem_alloc(pool, size, GFP_KERNEL);
	if (!buf) {
		pr_err("qsee_loader: tzmem_alloc(%lld) failed\n", size);
		fput(f);
		return -ENOMEM;
	}
	pa = qcom_tzmem_to_phys(buf);

	n = kernel_read(f, buf, size, NULL);
	fput(f);
	if (n != size) {
		pr_err("qsee_loader: read %zd of %lld\n", n, size);
		goto out_free;
	}
	pr_info("qsee_loader: image %lld bytes at phys 0x%llx\n",
		size, (u64)pa);

	/* 4. hand it to the TEE */
	ret = do_start(buf, size, pa, &app_id);
	if (ret) {
		pr_err("qsee_loader: APP_START failed (%d)\n", ret);
		goto out_free;
	}
	pr_info("qsee_loader: APP_START ok, app_id=%u\n", app_id);

	/* 5. verify by looking it up again */
	if (!do_lookup(&app_id))
		pr_info("qsee_loader: verified, app_id=%u\n", app_id);
	else
		pr_warn("qsee_loader: lookup after start still fails\n");
	ret = 0;

out_free:
	qcom_tzmem_free(buf);
	return ret;
}

static void __exit qsee_loader_exit(void)
{
	pr_info("qsee_loader: unloaded\n");
}

module_init(qsee_loader_init);
module_exit(qsee_loader_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Minimal QSEECom TA loader probe (no qseecom driver)");
