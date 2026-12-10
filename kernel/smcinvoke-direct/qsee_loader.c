// SPDX-License-Identifier: GPL-2.0-only
/*
 * qsee_loader — minimal QSEECom app loader probe.
 *
 * The fingerprint TA is a classic QSEECom trustlet: it has to be handed to the
 * TEE with QSEOS_APP_START (TZ app manager) before anything can talk to it.
 * This module does that without the proprietary qseecom driver.
 *
 * SMC ids (TZ_SYSCALL_CREATE_SMC_ID(50, 1, cmd) | ARM_SMCCC fast-call bit):
 *   APP_START     0x72000101   args: mdt_len, img_len, phy_addr  (all VAL)
 *   APP_SHUTDOWN  0x72000102   args: app_id
 *   APP_LOOKUP    0x72000103   args: name_phys, name_len        (RW, VAL)
 *
 * Argument word (QTI layout): nargs in bits 3:0, two bits per argument
 * (00 = value, 01 = read-only buffer, 10 = read/write buffer) from bit 4.
 *
 * Buffers must live in memory the TEE can actually read: the SCM pool is
 * capped at 256 KiB, so a private pool is created with a 32 MiB ceiling.
 * Plain kmalloc memory is rejected by the secure world (0x80000001).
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
#include <linux/mm.h>
#include <linux/string.h>
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/firmware/qcom/qcom_tzmem.h>

#define TZ_APP_START_ID		0x72000101UL
#define TZ_APP_SHUTDOWN_ID	0x72000102UL
#define TZ_APP_LOOKUP_ID	0x72000103UL
/* TZ_OWNER_SIP(2) + TZ_SVC_INFO(6) + 3, fast-call bit -> 0x42000603 */
#define TZ_INFO_VERSION_ID	0x42000603UL

/* nargs in bits 3:0, 2 bits per arg from bit 4 (00 VAL, 01 RO, 10 RW) */
#define ARGINFO_2_RW_VAL	(2u | (2u << 4) | (0u << 6))
#define ARGINFO_3_VAL		(3u)

#define POOL_MAX_SIZE		(32 * 1024 * 1024)

/* Exported by qcom_scm.c through a CI patch, not declared in any header. */
extern struct qcom_tzmem_pool *qcom_scm_get_tzmem_pool(void);

static char *app_name = "gfus_v1";
module_param(app_name, charp, 0444);
MODULE_PARM_DESC(app_name, "TA name for APP_LOOKUP");

static char *img_path = "/lib/firmware/goodix/gfus_v1.img";
module_param(img_path, charp, 0444);
MODULE_PARM_DESC(img_path, "concatenated <name>.mdt + b00..b0N trustlet image");

static ulong mdt_len = 5120;
module_param(mdt_len, ulong, 0444);
MODULE_PARM_DESC(mdt_len, "size of the .mdt header segment");

/*
 * Each mistaken APP_START leaves the secure world wedged (even APP_LOOKUP
 * starts failing), so by default issue exactly one attempt with mdt_len.
 * sweep=1 walks the parameter space, which needs a reboot afterwards.
 */
static int sweep;
module_param(sweep, int, 0444);
MODULE_PARM_DESC(sweep, "try every mdt/img combination (wedges the TEE)");

static struct qcom_tzmem_pool *pool;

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

	name = qcom_tzmem_alloc(pool, 64, GFP_KERNEL);
	if (!name)
		return -ENOMEM;
	memset(name, 0, 64);
	strscpy(name, app_name, 64);

	memset(&res, 0, sizeof(res));
	arm_smccc_smc(TZ_APP_LOOKUP_ID, ARGINFO_2_RW_VAL,
		      qcom_tzmem_to_phys(name), len, 0, 0, 0, 0, &res);
	show("APP_LOOKUP", &res);
	qcom_tzmem_free(name);

	/* result[0]=a1 status, result[1]=a2 resp type (0xEE01 = app id),
	 * result[2]=a3 payload */
	if ((s32)res.a1 == 0 && (u32)res.a2 == 0xEE01) {
		*app_id = (u32)res.a3;
		return 0;
	}
	return -ENOENT;
}

static int do_start(size_t img_len, phys_addr_t pa, u32 *app_id)
{
	struct arm_smccc_res res;
	unsigned long mdt_choices[4];
	size_t len_choices[2] = { img_len, PAGE_ALIGN(img_len) };
	int mi, ai, retry;
	int nmdt = 0;

	/* the .mdt header size, then the usual suspects */
	mdt_choices[nmdt++] = mdt_len;
	if (sweep) {
		if (mdt_len != 5120)
			mdt_choices[nmdt++] = 5120;
		if (mdt_len != 568)
			mdt_choices[nmdt++] = 568;
		if (mdt_len != 4096)
			mdt_choices[nmdt++] = 4096;
	}

	for (ai = 0; ai < (sweep ? 2 : 1); ai++) {
		for (mi = 0; mi < nmdt; mi++) {
			unsigned long mdt = mdt_choices[mi];
			size_t len = len_choices[ai];

			for (retry = 0; retry < 5; retry++) {
				memset(&res, 0, sizeof(res));
				arm_smccc_smc(TZ_APP_START_ID, ARGINFO_3_VAL,
					      mdt, len, pa, 0, 0, 0, &res);
				if ((s32)res.a0 != -EBUSY)
					break;
				msleep(30);
			}
			pr_info("qsee_loader: APP_START mdt=%lu img=%zu -> a0=0x%lx a1=0x%lx a2=0x%lx a3=0x%lx\n",
				mdt, len, (unsigned long)res.a0,
				(unsigned long)res.a1, (unsigned long)res.a2,
				(unsigned long)res.a3);

			if ((s32)res.a1 == 0 && (u32)res.a2 == 0xEE01) {
				*app_id = (u32)res.a3;
				return 0;
			}
			if ((u32)res.a1 == 0) {
				/* the TEE accepted it without an app id reply;
				 * verify with a lookup instead of retrying */
				return 0;
			}
		}
	}
	return -EIO;
}

static int do_version_probe(void)
{
	struct arm_smccc_res res;
	unsigned long feature;

	/* Calibration: this SMC is known to succeed and returns a version in
	 * ret[0], which pins down what each register means. */
	for (feature = 0; feature < 2; feature++) {
		memset(&res, 0, sizeof(res));
		arm_smccc_smc(TZ_INFO_VERSION_ID, 1, feature, 0, 0, 0, 0, 0, &res);
		pr_info("qsee_loader: VERSION f=%lu -> a0=0x%lx a1=0x%lx a2=0x%lx a3=0x%lx\n",
			feature, (unsigned long)res.a0, (unsigned long)res.a1,
			(unsigned long)res.a2, (unsigned long)res.a3);
	}
	return 0;
}

static int __init qsee_loader_init(void)
{
	struct file *f;
	void *buf;
	phys_addr_t pa;
	loff_t size;
	ssize_t n;
	u32 app_id = 0;
	int ret;

	pr_info("qsee_loader: app=%s image=%s mdt_len=%lu\n",
		app_name, img_path, mdt_len);

	do_version_probe();

	/*
	 * Use the pool the SCM driver already owns.  The CI patch only raises
	 * its ceiling (SZ_256K -> SZ_32M); the area - and therefore the single
	 * SHM bridge the secure world accepts - is created by the very first
	 * allocation, which must be the image below, never a small one.
	 */
	pool = qcom_scm_get_tzmem_pool();
	if (!pool) {
		pr_err("qsee_loader: SCM tzmem pool unavailable\n");
		return -ENODEV;
	}

	/* 1. read the split trustlet */
	f = filp_open(img_path, O_RDONLY, 0);
	if (IS_ERR(f)) {
		pr_err("qsee_loader: cannot open %s (%ld)\n", img_path, PTR_ERR(f));
		return PTR_ERR(f);
	}
	size = i_size_read(file_inode(f));
	if (size <= 0 || size > POOL_MAX_SIZE) {
		pr_err("qsee_loader: bad image size %lld\n", size);
		fput(f);
		return -EINVAL;
	}

	/*
	 * 2. Allocate the image before anything else touches this pool.  The
	 * secure world accepts a single SHM bridge and tzmem picks the area
	 * size on the very first allocation - so ask for a generous 16 MiB up
	 * front, otherwise a later image that is even slightly bigger than the
	 * first one cannot be placed without another reboot.
	 */
	{
		size_t alloc = PAGE_ALIGN(size);

		if (alloc < (size_t)SZ_16M)
			alloc = SZ_16M;
		buf = qcom_tzmem_alloc(pool, alloc, GFP_KERNEL);
		if (!buf) {
			pr_err("qsee_loader: tzmem_alloc(%zu) failed (is the SCM pool still capped at 256K?)\n",
			       alloc);
			fput(f);
			return -ENOMEM;
		}
		pr_info("qsee_loader: pool area %zu bytes, image %lld bytes\n",
			alloc, size);
	}
	pa = qcom_tzmem_to_phys(buf);
	pr_info("qsee_loader: image buffer phys=0x%llx size=%lld\n",
		(u64)pa, size);

	n = kernel_read(f, buf, size, NULL);
	fput(f);
	if (n != size) {
		pr_err("qsee_loader: read %zd of %lld\n", n, size);
		qcom_tzmem_free(buf);
		return -EIO;
	}

	/* 3. is it already in the TEE? (served from the area above) */
	if (!do_lookup(&app_id)) {
		pr_info("qsee_loader: app already loaded, id=%u\n", app_id);
		qcom_tzmem_free(buf);
		return 0;
	}
	pr_info("qsee_loader: not loaded, handing the image to the TEE\n");

	/* 4. hand it to the TEE */
	ret = do_start(size, pa, &app_id);
	if (ret) {
		pr_err("qsee_loader: APP_START failed (%d)\n", ret);
		qcom_tzmem_free(buf);
		return ret;
	}
	pr_info("qsee_loader: APP_START ok, app_id=%u\n", app_id);

	/* 5. verify by looking it up again */
	if (!do_lookup(&app_id))
		pr_info("qsee_loader: verified, app_id=%u\n", app_id);
	else
		pr_warn("qsee_loader: lookup after start still fails\n");

	qcom_tzmem_free(buf);
	return 0;
}

static void __exit qsee_loader_exit(void)
{
	/* the pool belongs to qcom_scm - never free it here */
	pr_info("qsee_loader: unloaded\n");
}

module_init(qsee_loader_init);
module_exit(qsee_loader_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Minimal QSEECom TA loader probe (no qseecom driver)");
