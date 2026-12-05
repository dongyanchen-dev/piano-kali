// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/firmware/qcom/qcom_scm.h>

#define TA_KM "keymaster"
#define TA_CM "cm"

static int __init qsee_test_init(void)
{
	int ret;
	u32 app_id;

	app_id = 0;
	ret = qcom_scm_qseecom_app_get_id(TA_KM, &app_id);
	pr_info("qsee_test: %s ret=%d app_id=%u\n", TA_KM, ret, app_id);

	app_id = 0;
	ret = qcom_scm_qseecom_app_get_id(TA_CM, &app_id);
	pr_info("qsee_test: %s ret=%d app_id=%u\n", TA_CM, ret, app_id);

	return 0;
}

static void __exit qsee_test_exit(void)
{
}

module_init(qsee_test_init);
module_exit(qsee_test_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("QSEE control probe (known TEE apps)");
MODULE_SOFTDEP("prevent: qcom_scm");
