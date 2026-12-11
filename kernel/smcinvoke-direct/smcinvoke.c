// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
 * Copyright (c) 2025 piano-kali port. Trimmed minimal subset of the upstream
 * smcinvoke driver: /dev/smcinvoke char device + INVOKE/SERVER/ACCEPT
 * ioctls + the SMC invoke path (qcom_scm_qtee_invoke_smc, owner=0x82,
 * SMC function ID 0x12820602). Callback server/kthread, qseecom proxy,
 * msm_ion, tzmem and memory-object management are intentionally dropped.
 */

#define pr_fmt(fmt) "smcinvoke: %s: " fmt, __func__

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/arm-smccc.h>
#include <linux/gfp.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/anon_inodes.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/ratelimit.h>
#include <linux/wait.h>
#include <linux/list.h>
#include <linux/sched.h>
#include <linux/kref.h>
#include <linux/of_platform.h>
#include <linux/dma-mapping.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>

/* ------------------------------------------------------------------ */
/* Minimal uapi (normally in include/uapi/linux/smcinvoke.h)          */
/* ------------------------------------------------------------------ */

#define SMCINVOKE_IOC_MAGIC			0x98

/* _IOWR(0x98, 1, struct smcinvoke_cmd_req)   == 0xc0209801 */
#define SMCINVOKE_IOCTL_INVOKE_REQ		_IOWR(0x98, 1, struct smcinvoke_cmd_req)
/* _IOWR(0x98, 2, struct smcinvoke_accept)   == 0xc0209802 */
#define SMCINVOKE_IOCTL_ACCEPT_REQ		_IOWR(0x98, 2, struct smcinvoke_accept)
/* _IOWR(0x98, 3, struct smcinvoke_server)   == 0xc0109803 */
#define SMCINVOKE_IOCTL_SERVER_REQ		_IOWR(0x98, 3, struct smcinvoke_server)

#define SMCINVOKE_USERSPACE_OBJ_NULL		-1

struct smcinvoke_buf {
	__u64 addr;
	__u64 size;
};

struct smcinvoke_obj {
	__s64 fd;
	__s64 cb_server_fd;
	__s64 reserved;
};

union smcinvoke_arg {
	struct smcinvoke_buf b;
	struct smcinvoke_obj o;
};

struct smcinvoke_cmd_req {
	__u32 op;
	__u32 counts;
	__s32 result;
	__u32 argsize;
	__u64 args;
	__s64 reserved;
};

/*
 * 56 bytes, matching upstream and the vendor userspace library, which issues
 * this as _IOWR(0x98, 2, 56) == 0xc0389802.  (A 32-byte variant would come
 * out as 0xc0209802 and never reach this handler.)
 */
struct smcinvoke_accept {
	__u32 has_resp;
	__s32 result;
	__u32 op;
	__u32 counts;
	__s32 reserved;
	__u32 argsize;
	__u64 txn_id;
	__s64 cbobj_id;
	__u64 buf_len;
	__u64 buf_addr;
};

struct smcinvoke_server {
	__u64 cb_buf_size;
	__s64 reserved;
};

/* ------------------------------------------------------------------ */
/* Object / counts encoding (from upstream smcinvoke_object.h)        */
/* ------------------------------------------------------------------ */

#define OBJECT_COUNTS_MAX_BI	0xF
#define OBJECT_COUNTS_MAX_BO	0xF
#define OBJECT_COUNTS_MAX_OI	0xF
#define OBJECT_COUNTS_MAX_OO	0xF

#define OBJECT_COUNTS_NUM_BI(k)	((size_t)(((k) >> 0) & OBJECT_COUNTS_MAX_BI))
#define OBJECT_COUNTS_NUM_BO(k)	((size_t)(((k) >> 4) & OBJECT_COUNTS_MAX_BO))
#define OBJECT_COUNTS_NUM_OI(k)	((size_t)(((k) >> 8) & OBJECT_COUNTS_MAX_OI))
#define OBJECT_COUNTS_NUM_OO(k)	((size_t)(((k) >> 12) & OBJECT_COUNTS_MAX_OO))
#define OBJECT_COUNTS_NUM_buffers(k)	\
			(OBJECT_COUNTS_NUM_BI(k) + OBJECT_COUNTS_NUM_BO(k))
#define OBJECT_COUNTS_NUM_objects(k)	\
			(OBJECT_COUNTS_NUM_OI(k) + OBJECT_COUNTS_NUM_OO(k))

#define OBJECT_COUNTS_INDEX_BI(k)	0
#define OBJECT_COUNTS_INDEX_BO(k)	\
			(OBJECT_COUNTS_INDEX_BI(k) + OBJECT_COUNTS_NUM_BI(k))
#define OBJECT_COUNTS_INDEX_OI(k)	\
			(OBJECT_COUNTS_INDEX_BO(k) + OBJECT_COUNTS_NUM_BO(k))
#define OBJECT_COUNTS_INDEX_OO(k)	\
			(OBJECT_COUNTS_INDEX_OI(k) + OBJECT_COUNTS_NUM_OI(k))
#define OBJECT_COUNTS_TOTAL(k)		\
			(OBJECT_COUNTS_INDEX_OO(k) + OBJECT_COUNTS_NUM_OO(k))

#define OBJECT_OP_RELEASE		0xFFFF

/* ------------------------------------------------------------------ */
/* Driver constants                                                    */
/* ------------------------------------------------------------------ */

#define SMCINVOKE_DEV			"smcinvoke"
#define SMCINVOKE_TZ_ROOT_OBJ		1
#define SMCINVOKE_TZ_OBJ_NULL		0
#define SMCINVOKE_ARGS_ALIGN_SIZE	(sizeof(u64))
#define SMCINVOKE_TZ_MIN_BUF_SIZE	4096
#define SMCINVOKE_IN_BUF_SIZE	0xb000UL	/* our driver sends the whole message at once; Android fragments */
#define SMCINVOKE_OUT_BUF_SIZE		(32 * 1024)	/* out = in + 4K on Android */

#define SMCINVOKE_OBJ_TYPE_TZ_OBJ	0
#define SMCINVOKE_OBJ_TYPE_SERVER	1

#define SMCINVOKE_SCM_EBUSY_WAIT_MS	30
#define SMCINVOKE_SCM_EBUSY_MAX_RETRY	200

/* SMC invoked via qcom_scm_qtee_invoke_smc():
 *   svc   = QCOM_SCM_SVC_SMCINVOKE       (0x06)
 *   cmd   = QCOM_SCM_SMCINVOKE_INVOKE    (0x02)
 *   owner = ARM_SMCCC_OWNER_TRUSTED_OS   (0x82)
 * => SMC function ID = 0x12820602
 */

/* ------------------------------------------------------------------ */
/* Data structures                                                     */
/* ------------------------------------------------------------------ */

struct smcinvoke_file_data {
	u32 context_type;
	union {
		u32 tzhandle;
		u16 server_id;
	};
	/*
	 * Handles TZ handed back through object-out arguments.  Userspace never
	 * releases them, so the secure side keeps the objects alive and its heap
	 * runs dry after a couple of runs.  Remember them here and hand them
	 * back when the file is closed.
	 */
	u32 objs[16];
	u32 nobjs;
};

#define CB_TXN_QUEUED	0
#define CB_TXN_TAKEN	1
#define CB_TXN_DONE	2

struct smcinvoke_cb_txn {
	struct list_head node;
	u32 txn_id;
	int state;		/* CB_TXN_* */
	void *req;		/* copy of the TZ callback request */
	size_t req_len;
};

struct smcinvoke_server_info {
	struct list_head node;
	u16 server_id;
	size_t cb_buf_size;
	u32 next_txn_id;
	struct list_head reqs;
	wait_queue_head_t req_wq;
	wait_queue_head_t rsp_wq;
	bool defunct;
};

#define SMCINVOKE_RESULT_INBOUND_REQ_NEEDED	3
/* vendor value; the 64-bit variant (0x72000601) is tried as a fallback */
static unsigned long cb_rsp_fnid = 0x32000601UL;
module_param(cb_rsp_fnid, ulong, 0644);
MODULE_PARM_DESC(cb_rsp_fnid, "SMC function ID for the callback response");
#define SMCINVOKE_CB_RSP_ARGINFO		0x22UL	/* 2 args: BUF_RW, VAL */

/* defined below; the callback marshaller needs it earlier */
static int get_tzhandle_from_uhandle(int32_t uhandle, int32_t cb_server_fd,
				     uint32_t *tzhandle);

#define TZHANDLE_GET_SERVER(h)	((u16)((h) & 0xFFFF))
#define TZHANDLE_GET_OBJID(h)	(((h) >> 16) & 0x7FFF)

#define OBJECT_ERROR_INVALID	2
#define OBJECT_ERROR_KMEM	7
#define OBJECT_ERROR_DEFUNCT	(-90)
#define OBJECT_ERROR_ABORT	(-91)

/* TZ-side wire format of the inbound buffer:
 * ---------------------------------------------------------------------------
 * | tzhandle | op | counts | ptr|size |ptr|size...|handle|handle|...| payload |
 * ---------------------------------------------------------------------------
 */
struct smcinvoke_buf_hdr {
	u32 offset;
	u32 size;
};

union smcinvoke_tz_args {
	struct smcinvoke_buf_hdr b;
	s32 handle;
};

/* Inbound request from TZ to a userspace callback object. */
struct smcinvoke_tzcb_req {
	s32 result;
	struct {
		u32 tzhandle;
		u32 op;
		u32 counts;
	} hdr;
	union smcinvoke_tz_args args[];
};

struct smcinvoke_msg_hdr {
	u32 tzhandle;
	u32 op;
	u32 counts;
};

struct smcinvoke_shm {
	void *vaddr;
	dma_addr_t paddr;
	size_t size;
	u64 bridge_handle;
	bool bridged;
	bool tzmem;
};

/* From include/dt-bindings/firmware/qcom,scm.h */
#define SMCINVOKE_VMID_HLOS	0x3

/* Exported by qcom_scm.c but not declared in the public header. */
extern int qcom_scm_shm_bridge_enable(struct device *scm_dev);

/*
 * qcom_scm.c builds the TZ memory pool but never declares or exports the
 * getter; the CI step "Install smcinvoke driver directly" adds the
 * EXPORT_SYMBOL_GPL for it, otherwise this module fails to link.
 */
extern struct qcom_tzmem_pool *qcom_scm_get_tzmem_pool(void);
/* qcom_tzmem.c: size_and_flags = size | (1 << QCOM_SHM_BRIDGE_NUM_VM_SHIFT) */
#define SMCINVOKE_BRIDGE_NUM_VM_SHIFT	9

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static DEFINE_MUTEX(g_smcinvoke_lock);
static LIST_HEAD(g_servers);
static u16 g_next_server_id = 1;

/* Caller must hold g_smcinvoke_lock. */
static struct smcinvoke_server_info *find_server_locked(u16 id)
{
	struct smcinvoke_server_info *s;

	list_for_each_entry(s, &g_servers, node)
		if (s->server_id == id)
			return s;
	return NULL;
}

static const struct file_operations g_smcinvoke_fops;

static struct miscdevice smcinvoke_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "smcinvoke",
	.fops = &g_smcinvoke_fops,
};


/* ------------------------------------------------------------------ */
/* SHM allocation                                                      */
/* ------------------------------------------------------------------ */

/*
 * The full upstream driver allocates TZ-visible buffers through
 * qtee_shmbridge_allocate_shm()/qtee_shmbridge_free_shm()
 * (include/linux/qtee_shmbridge.h, CONFIG_QTEE_SHMBRIDGE).  That header
 * is not part of the v7.4-rc4 baseline this driver is built against, so
 * the trimmed driver falls back to dma_alloc_coherent(), which yields
 * page-aligned, DMA-visible memory that the SMC call can address
 * directly.  On a tree that does carry qtee_shmbridge.h, replace the two
 * helpers below with the shmbridge calls - the buffer contract
 * (page-aligned virt + phys, freed with the matching deallocator) is
 * identical.
 */
static int smcinvoke_alloc_shm(struct smcinvoke_shm *shm, size_t size)
{
	size_t padded;
	struct qcom_tzmem_pool *pool;

	if (WARN_ON(!shm || !size))
		return -EINVAL;

	/* TZ side wants page multiples */
	padded = PAGE_ALIGN(size);
	if (padded == 0)
		return -EINVAL;

	/*
	 * Allocate through the TZ memory pool.  That pool already owns the
	 * single SHM bridge the secure world accepts.  Two alternatives were
	 * measured on this SM8750 board and both fail:
	 *   - qcom_scm_shm_bridge_create() on top of buddy pages returns
	 *     -EBUSY because tzmem already registered a bridge, and
	 *   - plain buddy pages without any bridge are rejected by QSEE
	 *     (QSEECOM_RESULT_FAILURE).
	 */
	pool = qcom_scm_get_tzmem_pool();
	if (!pool)
		return -ENODEV;

	shm->vaddr = qcom_tzmem_alloc(pool, padded, GFP_KERNEL);
	if (!shm->vaddr)
		return -ENOMEM;

	shm->paddr = qcom_tzmem_to_phys(shm->vaddr);
	shm->size = padded;
	shm->bridged = false;
	shm->tzmem = true;
	return 0;
}

static void smcinvoke_free_shm(struct smcinvoke_shm *shm)
{
	if (!shm || !shm->vaddr)
		return;

	if (shm->bridged)
		qcom_scm_shm_bridge_delete(shm->bridge_handle);

	if (shm->tzmem)
		qcom_tzmem_free(shm->vaddr);
	else
		free_pages_exact(shm->vaddr, shm->size);
	memset(shm, 0, sizeof(*shm));
}

/* ------------------------------------------------------------------ */
/* SCM invocation                                                      */
/* ------------------------------------------------------------------ */

/*
 * The Qualcomm vendor kernel encodes the SMC function ID with its own
 * private layout, not the standard ARM SMCCC one that mainline
 * ARM_SMCCC_CALL_VAL() produces:
 *
 *   vendor:   (type << 28) | (conv << 24) | (owner << 16) | (svc << 8 | cmd)
 *   mainline: (type << 31) | (conv << 30) | (owner << 24) | funcid
 *
 * For smcinvoke the vendor value (verified against the stock
 * si_core_module.ko on this board) is
 *
 *   owner = 0x82 (TRUSTED_OS), svc = 0x06, cmd = 0x02
 *   -> function ID 0x12820602, arginfo 0x4222
 *
 * qcom_scm_qtee_invoke_smc() would re-encode this through the mainline
 * macro and hand the secure world 0x72000602, which it rejects with
 * -EINVAL.  Issue the raw SMC ourselves so the vendor encoding is
 * preserved.
 */
/*
 * Both the SMC function ID and the arginfo are module parameters so the
 * encoding can be probed on hardware without a rebuild.  The vendor
 * sources and the disassembled si_core_module.ko disagree on the exact
 * value (0x32000602 vs 0x12820602), so try them at insmod time:
 *
 *   insmod smcinvoke.ko smc_fnid=0x32000602
 *
 * Known candidates:
 *   0x32000602  SMC32, owner 50 (TRUSTED_OS), svc 6, cmd 2   (vendor source)
 *   0x12820602  QTI private layout, owner 0x82              (.ko constant)
 *   0x72000602  mainline ARM_SMCCC_CALL_VAL, SMC64 owner 50
 *   0x42000602  mainline ARM_SMCCC_CALL_VAL, SMC64 owner 2
 */
static unsigned long smc_fnid = 0x72000602UL;
module_param(smc_fnid, ulong, 0644);
MODULE_PARM_DESC(smc_fnid, "SMC function ID for smcinvoke (default 0x72000602)");

static unsigned long smc_arginfo = 0x224UL;
module_param(smc_arginfo, ulong, 0644);
MODULE_PARM_DESC(smc_arginfo, "SMC arginfo word (default 0x224 = QTI layout, nargs in bits 3:0)");

/*
 * Deliver a TZ callback request to the userspace server that owns the target
 * callback object, wait for its answer, and leave that answer in the out
 * buffer so the SMC can be re-issued as a CB response.
 */
static void process_inbound_req(struct smcinvoke_shm *out_shm)
{
	struct smcinvoke_tzcb_req *req = out_shm->vaddr;
	struct smcinvoke_server_info *srv;
	struct smcinvoke_cb_txn *txn;
	u32 server_id;
	long wret;

	if (out_shm->size < sizeof(*req)) {
		pr_err("inbound request shorter than its header\n");
		return;
	}

	print_hex_dump(KERN_INFO, "smcinvoke cb req: ", DUMP_PREFIX_OFFSET,
		       16, 1, req, min_t(size_t, out_shm->size, 96), false);

	server_id = TZHANDLE_GET_SERVER(req->hdr.tzhandle);
	pr_info("inbound req: tzhandle=0x%x op=0x%x counts=0x%x server=%u\n",
		req->hdr.tzhandle, req->hdr.op, req->hdr.counts, server_id);

	txn = kzalloc(sizeof(*txn), GFP_KERNEL);
	if (!txn) {
		req->result = OBJECT_ERROR_KMEM;
		return;
	}
	txn->req = kmemdup(req, out_shm->size, GFP_KERNEL);
	if (!txn->req) {
		kfree(txn);
		req->result = OBJECT_ERROR_KMEM;
		return;
	}
	/*
	 * The userspace side only offers cb_buf_size bytes per callback, so
	 * never queue more than that - otherwise ACCEPT would have to drop the
	 * request even though its head fits.
	 */
	txn->req_len = out_shm->size;
	txn->state = CB_TXN_QUEUED;
	INIT_LIST_HEAD(&txn->node);

	mutex_lock(&g_smcinvoke_lock);
	srv = find_server_locked(server_id);
	if (!srv) {
		mutex_unlock(&g_smcinvoke_lock);
		pr_err("no server for id %u\n", server_id);
		req->result = OBJECT_ERROR_DEFUNCT;
		kfree(txn->req);
		kfree(txn);
		return;
	}
	if (srv->cb_buf_size && txn->req_len > srv->cb_buf_size)
		txn->req_len = srv->cb_buf_size;
	txn->txn_id = ++srv->next_txn_id;
	list_add_tail(&txn->node, &srv->reqs);
	mutex_unlock(&g_smcinvoke_lock);

	wake_up_interruptible_all(&srv->req_wq);

	wret = wait_event_interruptible_timeout(srv->rsp_wq,
						txn->state == CB_TXN_DONE,
						5 * HZ);

	mutex_lock(&g_smcinvoke_lock);
	list_del(&txn->node);
	if (txn->state == CB_TXN_DONE)
		memcpy(out_shm->vaddr, txn->req, txn->req_len);
	else
		req->result = OBJECT_ERROR_ABORT;
	mutex_unlock(&g_smcinvoke_lock);

	print_hex_dump(KERN_INFO, "smcinvoke cb rsp: ", DUMP_PREFIX_OFFSET,
		       16, 1, out_shm->vaddr, min_t(size_t, out_shm->size, 96),
		       false);
	pr_info("inbound req txn=%u done state=%d wret=%ld\n",
		txn->txn_id, txn->state, wret);

	kfree(txn->req);
	kfree(txn);
}


#define TZCB_ARG_ALIGN	8

static inline size_t tzcb_align(size_t v)
{
	return (v + (TZCB_ARG_ALIGN - 1)) & ~(size_t)(TZCB_ARG_ALIGN - 1);
}

/*
 * Convert a TZ callback request into the layout userspace expects: an array of
 * union smcinvoke_arg at buf_addr, with the payload bytes laid out after it.
 * The TZ wire format is 8-byte {offset,size} descriptors with the payload
 * inline, which is not the same thing.
 */
static int tzcb_to_user(const struct smcinvoke_tzcb_req *req, size_t req_len,
			u64 ubuf, u32 ulen)
{
	const union smcinvoke_tz_args *tz = req->args;
	u32 total = OBJECT_COUNTS_TOTAL(req->hdr.counts);
	size_t off = sizeof(union smcinvoke_arg) * total;
	u32 i;

	if (!ubuf || ulen < off)
		return -EINVAL;

	for (i = 0; i < total; i++) {
		union smcinvoke_arg a;

		memset(&a, 0, sizeof(a));

		if (i < OBJECT_COUNTS_INDEX_OI(req->hdr.counts)) {
			/* buffer in: give userspace an address and copy the data */
			size_t sz = tz[i].b.size;

			if (!sz)
				continue;
			if (tz[i].b.offset > req_len ||
			    sz > req_len - tz[i].b.offset)
				return -EINVAL;
			off = tzcb_align(off);
			if (off + sz > ulen)
				return -EINVAL;
			a.b.addr = ubuf + off;
			a.b.size = sz;
			if (copy_to_user((void __user *)(uintptr_t)(ubuf + i * sizeof(a)),
					 &a, sizeof(a)))
				return -EFAULT;
			if (copy_to_user((void __user *)(uintptr_t)a.b.addr,
					 (const u8 *)req + tz[i].b.offset, sz))
				return -EFAULT;
			off += sz;
		} else {
			/* buffer out (and objects, passed through as-is) */
			size_t sz = tz[i].b.size;

			if (i < OBJECT_COUNTS_INDEX_OO(req->hdr.counts)) {
				off = tzcb_align(off);
				/*
				 * TZ may ask for more room than the caller offered
				 * once the argument table is accounted for.  Hand
				 * out what is left instead of dropping the whole
				 * request - the library reports the short length
				 * back to TZ, which is better than a 5 s timeout.
				 */
				if (off >= ulen) {
					pr_warn_ratelimited("cb: no room for buffer %u (off %zu ulen %u)\n",
							    i, off, ulen);
					return -EINVAL;
				}
				if (sz > ulen - off) {
					pr_warn_ratelimited("cb: clamping buffer %u from %zu to %zu\n",
							    i, sz, ulen - off);
					sz = ulen - off;
				}
				a.b.addr = ubuf + off;
				a.b.size = sz;
				off += sz;
			} else {
				/*
				 * Object in: hand userspace the same encoding it
				 * used on the way in.  A local callback object is
				 * -2 - objid; anything else would need an fd that
				 * this trimmed driver does not track.
				 */
				s32 h = tz[i].handle;

				if (h & 0x80000000)
					a.o.fd = -2 - (s64)TZHANDLE_GET_OBJID(h);
				else
					a.o.fd = h;
				a.o.cb_server_fd = -1;
				a.o.reserved = -1;
			}
			if (copy_to_user((void __user *)(uintptr_t)(ubuf + i * sizeof(a)),
					 &a, sizeof(a)))
				return -EFAULT;
		}
	}
	return 0;
}

/*
 * Reverse direction: userspace answer -> TZ wire format.
 *
 * Mirrors marshal_out_tzcb_req(): carry the result, stop there when it is not
 * zero, copy buffer-out payloads into the offsets TZ itself asked for (they
 * are not recomputed) and translate object-out handles.
 */
static int tzcb_from_user(struct smcinvoke_tzcb_req *req, size_t req_len,
			  u64 ubuf, u32 ulen, s32 result)
{
	union smcinvoke_tz_args *tz = req->args;
	u32 total = OBJECT_COUNTS_TOTAL(req->hdr.counts);
	u32 i;

	req->result = result;
	pr_info("cb answer: result=%d counts=0x%x\n", result, req->hdr.counts);
	if (result)
		return 0;

	/*
	 * Clear everything past the buffers.  TZ reads that tail as a
	 * piggyback message (version/op/counts); stale bytes from the request
	 * look like an OBJECT_OP_RELEASE request and the whole answer is
	 * rejected with BADOBJ.  The vendor does the same memset in
	 * process_piggyback_cb_data().
	 */
	{
		u32 max_off = 0, max_sz = 0;
		unsigned int k;

		for (k = 0; k < OBJECT_COUNTS_NUM_BI(req->hdr.counts) +
				     OBJECT_COUNTS_NUM_BO(req->hdr.counts); k++) {
			if (tz[k].b.offset > max_off) {
				max_off = tz[k].b.offset;
				max_sz = tz[k].b.size;
			}
		}
		if (max_off) {
			size_t tail = max_off + max_sz;

			tail = (tail + SMCINVOKE_ARGS_ALIGN_SIZE - 1) &
			       ~(size_t)(SMCINVOKE_ARGS_ALIGN_SIZE - 1);
			if (tail < req_len) {
				memset((u8 *)req + tail, 0, req_len - tail);
				pr_info("cb tail cleared from 0x%zx to 0x%zx\n",
					tail, req_len);
			}
		}
	}

	for (i = 0; i < total; i++) {
		union smcinvoke_arg a;

		if (copy_from_user(&a, (void __user *)(uintptr_t)
				   (ubuf + i * sizeof(a)), sizeof(a)))
			return -EFAULT;

		if (i < OBJECT_COUNTS_INDEX_BO(req->hdr.counts))
			continue;	/* buffer in: already in place */

		if (i >= OBJECT_COUNTS_INDEX_OO(req->hdr.counts)) {
			u32 tzh;

			/* object out: userspace fd -> TZ handle */
			if (get_tzhandle_from_uhandle((s32)a.o.fd,
						      (s32)a.o.cb_server_fd,
						      &tzh))
				return -EINVAL;
			tz[i].handle = (s32)tzh;
			continue;
		}

		pr_info("cb arg[%u]: user addr=0x%llx size=%llu -> tz off=0x%x size=0x%x\n",
			i, (unsigned long long)a.b.addr,
			(unsigned long long)a.b.size,
			tz[i].b.offset, tz[i].b.size);

		/* buffer out: write where TZ expects it */
		if (a.b.size > tz[i].b.size)
			return -EINVAL;
		if (tz[i].b.offset > req_len ||
		    a.b.size > req_len - tz[i].b.offset)
			return -EINVAL;
		if (a.b.size &&
		    copy_from_user((u8 *)req + tz[i].b.offset,
				   (void __user *)(uintptr_t)a.b.addr,
				   a.b.size))
			return -EFAULT;
		tz[i].b.size = a.b.size;
	}
	return 0;
}

static int smcinvoke_scm_call(struct smcinvoke_shm *in_shm,
			       struct smcinvoke_shm *out_shm,
			       s32 *result, u64 *response_type)
{
	struct arm_smccc_res res;
	int retry, rounds;

	/* 1. the invoke itself */
	for (retry = 0; retry < SMCINVOKE_SCM_EBUSY_MAX_RETRY; retry++) {
		memset(&res, 0, sizeof(res));
		arm_smccc_smc(smc_fnid, smc_arginfo,
			      in_shm->paddr, in_shm->size,
			      out_shm->paddr, out_shm->size, 0, 0, &res);

		if ((s32)res.a0 != 2 && (s32)res.a0 != 1 && (s32)res.a0 != -12)
			break;

		pr_warn_ratelimited("secure side busy (a0=%d), retry %d/%d\n",
				    (s32)res.a0, retry + 1,
				    SMCINVOKE_SCM_EBUSY_MAX_RETRY);
		msleep(SMCINVOKE_SCM_EBUSY_WAIT_MS);
	}

	pr_info("smc id=0x%lx arginfo=0x%lx in=0x%llx/%zu out=0x%llx/%zu -> a0=0x%lx a1=0x%lx a2=0x%lx a3=0x%lx\n",
		smc_fnid, smc_arginfo,
		(u64)in_shm->paddr, in_shm->size,
		(u64)out_shm->paddr, out_shm->size,
		(unsigned long)res.a0, (unsigned long)res.a1,
		(unsigned long)res.a2, (unsigned long)res.a3);

	print_hex_dump(KERN_INFO, "smcinvoke in:  ", DUMP_PREFIX_OFFSET,
		       16, 1, in_shm->vaddr, 512, false);
	print_hex_dump(KERN_INFO, "smcinvoke out: ", DUMP_PREFIX_OFFSET,
		       16, 1, out_shm->vaddr, 128, false);

	if (response_type)
		*response_type = res.a1;
	if (result)
		*result = (s32)res.a2;

	if ((int)res.a0) {
		/*
		 * QCOM_SCM_WAITQ_SLEEP (2) means the secure side is still busy
		 * and the caller should retry.  The vendor client retries on
		 * -EBUSY, so map it instead of failing the whole invoke.
		 */
		if ((int)res.a0 == 2 || (int)res.a0 == 1 || (int)res.a0 == -12)
			return -EBUSY;
		pr_err("smc status 0x%lx\n", (unsigned long)res.a0);
		return -EIO;
	}

	/*
	 * 2. serve the callbacks TZ asks for.
	 *
	 * The order matters: TZ leaves the request in the out buffer, we fill
	 * that same buffer with the answer and send it back as a CB response.
	 * If the answer is accepted but TZ wants yet another callback it has
	 * already written the next request into the buffer, so go straight
	 * back to process_inbound_req() - do not resend anything.
	 */
	for (rounds = 0;
	     rounds < 8 && (u64)res.a1 == SMCINVOKE_RESULT_INBOUND_REQ_NEEDED;
	     rounds++) {
		process_inbound_req(out_shm);

		for (retry = 0; retry < SMCINVOKE_SCM_EBUSY_MAX_RETRY; retry++) {
			memset(&res, 0, sizeof(res));
			arm_smccc_smc(cb_rsp_fnid, SMCINVOKE_CB_RSP_ARGINFO,
				      out_shm->paddr, out_shm->size,
				      0, 0, 0, 0, &res);
			if ((s32)res.a0 != 2 && (s32)res.a0 != 1 && (s32)res.a0 != -12)
				break;
			pr_warn_ratelimited("cb rsp busy (a0=%d), retry %d/%d\n",
					    (s32)res.a0, retry + 1,
					    SMCINVOKE_SCM_EBUSY_MAX_RETRY);
			msleep(SMCINVOKE_SCM_EBUSY_WAIT_MS);
		}
		pr_info("cb rsp -> a0=0x%lx a1=0x%lx a2=0x%lx a3=0x%lx\n",
			(unsigned long)res.a0, (unsigned long)res.a1,
			(unsigned long)res.a2, (unsigned long)res.a3);

		if (response_type)
			*response_type = res.a1;
		if (result)
			*result = (s32)res.a2;

		if ((int)res.a0)
			return -EIO;

		pr_info("after cb rsp: a1=0x%lx out[0..15]=%08x %08x %08x %08x\n",
			(unsigned long)res.a1,
			((u32 *)out_shm->vaddr)[0], ((u32 *)out_shm->vaddr)[1],
			((u32 *)out_shm->vaddr)[2], ((u32 *)out_shm->vaddr)[3]);
	}

	/* what TZ left for the caller after the last callback */
	print_hex_dump(KERN_INFO, "smcinvoke final out: ", DUMP_PREFIX_OFFSET,
		       16, 1, out_shm->vaddr, 128, false);

	return 0;
}

/* ------------------------------------------------------------------ */
/* Object helpers                                                      */
/* ------------------------------------------------------------------ */

static int get_fd_for_obj(u32 obj_type, u32 obj, s32 *fd)
{
	int unused_fd = -1, ret = -EINVAL;
	struct file *f = NULL;
	struct smcinvoke_file_data *cxt = NULL;

	cxt = kzalloc(sizeof(*cxt), GFP_KERNEL);
	if (!cxt)
		return -ENOMEM;

	if (obj_type == SMCINVOKE_OBJ_TYPE_TZ_OBJ) {
		cxt->context_type = SMCINVOKE_OBJ_TYPE_TZ_OBJ;
		cxt->tzhandle = obj;
	} else if (obj_type == SMCINVOKE_OBJ_TYPE_SERVER) {
		cxt->context_type = SMCINVOKE_OBJ_TYPE_SERVER;
		cxt->server_id = obj;
	} else {
		goto out;
	}

	unused_fd = get_unused_fd_flags(O_RDWR);
	if (unused_fd < 0)
		goto out;

	f = anon_inode_getfile(SMCINVOKE_DEV, &g_smcinvoke_fops, cxt, O_RDWR);
	if (IS_ERR(f))
		goto out;

	*fd = unused_fd;
	fd_install(*fd, f);
	return 0;

out:
	if (unused_fd >= 0)
		put_unused_fd(unused_fd);
	kfree(cxt);
	return ret;
}

/* ------------------------------------------------------------------ */
/* Userspace handle -> TZ handle mapping                              */
/* ------------------------------------------------------------------ */

#define SMCINVOKE_USERSPACE_OBJ_NULL	(-1)

#define UHANDLE_IS_FD(h)	((h) >= 0)
#define UHANDLE_IS_NULL(h)	((h) == SMCINVOKE_USERSPACE_OBJ_NULL)
#define UHANDLE_IS_CB_OBJ(h)	((h) < SMCINVOKE_USERSPACE_OBJ_NULL)

/*
 * A file descriptor that points at a /dev/smcinvoke object carries its TZ
 * handle in private_data; anything else is not a TZ object we can pass to
 * the secure world.
 */
static bool is_remote_obj(int32_t uhandle, struct smcinvoke_file_data **tzobj)
{
	struct fd f = fdget(uhandle);
	struct file *file = fd_file(f);
	bool ret = false;

	if (file && file->f_op == &g_smcinvoke_fops) {
		*tzobj = file->private_data;
		ret = true;
	}
	fdput(f);
	return ret;
}

/* A server object: the file the CB objects of that server belong to. */
static bool is_tz_server(int32_t uhandle, struct smcinvoke_file_data **srvobj)
{
	struct fd f = fdget(uhandle);
	struct file *file = fd_file(f);
	struct smcinvoke_file_data *cxt = NULL;
	bool ret = false;

	if (file && file->f_op == &g_smcinvoke_fops) {
		cxt = file->private_data;
		if (cxt && cxt->context_type == SMCINVOKE_OBJ_TYPE_SERVER) {
			*srvobj = cxt;
			ret = true;
		}
	}
	fdput(f);
	return ret;
}

static int get_tzhandle_from_uhandle(int32_t uhandle, int32_t cb_server_fd,
				     uint32_t *tzhandle)
{
	struct smcinvoke_file_data *tzobj = NULL;
	struct smcinvoke_file_data *srvobj = NULL;
	u32 server_id;
	int32_t obj_id;

	if (UHANDLE_IS_NULL(uhandle)) {
		*tzhandle = SMCINVOKE_TZ_OBJ_NULL;
		return 0;
	}

	if (UHANDLE_IS_FD(uhandle) && is_remote_obj(uhandle, &tzobj)) {
		*tzhandle = tzobj->tzhandle;
		return 0;
	}

	/*
	 * Callback object: userspace encodes it as -2 - obj_id with the owning
	 * server passed in cb_server_fd.  TZ wants
	 * ((0x8000 | obj_id) << 16) | server_id.
	 */
	if (uhandle < SMCINVOKE_USERSPACE_OBJ_NULL && cb_server_fd >= 0 &&
	    is_tz_server(cb_server_fd, &srvobj)) {
		obj_id = -2 - uhandle;
		if (obj_id < 0 || obj_id > 0x7FFF)
			return -EBADF;
		server_id = srvobj->server_id & 0xFFFF;
		*tzhandle = ((0x8000u | (u32)obj_id) << 16) | server_id;
		return 0;
	}

	return -EBADF;
}

/* ------------------------------------------------------------------ */
/* Marshalling                                                         */
/* ------------------------------------------------------------------ */

static size_t compute_in_msg_size(const struct smcinvoke_cmd_req *req,
				  const union smcinvoke_arg *args_buf)
{
	size_t total_size = sizeof(struct smcinvoke_msg_hdr) +
			    OBJECT_COUNTS_TOTAL(req->counts) *
			    sizeof(union smcinvoke_tz_args);
	size_t i = 0;

	total_size = ALIGN(total_size, SMCINVOKE_ARGS_ALIGN_SIZE);

	while (i < OBJECT_COUNTS_NUM_buffers(req->counts))
		total_size = total_size +
			     ALIGN(args_buf[i++].b.size, SMCINVOKE_ARGS_ALIGN_SIZE);

	return PAGE_ALIGN(total_size);
}

static int marshal_in_invoke_req(const struct smcinvoke_cmd_req *req,
				 const union smcinvoke_arg *args_buf,
				 u32 tzhandle, u8 *buf, size_t buf_size)
{
	int i = 0;
	int ret;
	size_t offset;
	union smcinvoke_tz_args *tz_args;
	const struct smcinvoke_msg_hdr msg_hdr = {
		tzhandle, req->op, req->counts};

	offset = sizeof(struct smcinvoke_msg_hdr) +
		 sizeof(union smcinvoke_tz_args) *
		 OBJECT_COUNTS_TOTAL(req->counts);

	if (buf_size < offset)
		return -EINVAL;

	*(struct smcinvoke_msg_hdr *)buf = msg_hdr;
	tz_args = (union smcinvoke_tz_args *)(buf + sizeof(struct smcinvoke_msg_hdr));

	if (!args_buf)
		return 0;

	/* BI: copy user payloads in, remember offset/size */
	for (i = 0; i < OBJECT_COUNTS_NUM_BI(req->counts); i++) {
		offset = ALIGN(offset, SMCINVOKE_ARGS_ALIGN_SIZE);
		if (args_buf[i].b.size > buf_size - offset)
			return -EINVAL;

		tz_args[i].b.offset = offset;
		tz_args[i].b.size = args_buf[i].b.size;
		if (copy_from_user(buf + offset,
				   u64_to_user_ptr(args_buf[i].b.addr),
				   args_buf[i].b.size))
			return -EFAULT;
		offset += args_buf[i].b.size;
	}

	/* BO: reserve space, payload comes back from TZ */
	for (i = OBJECT_COUNTS_INDEX_BO(req->counts);
	     i < OBJECT_COUNTS_INDEX_BO(req->counts) +
	     OBJECT_COUNTS_NUM_BO(req->counts); i++) {
		offset = ALIGN(offset, SMCINVOKE_ARGS_ALIGN_SIZE);
		if (args_buf[i].b.size > buf_size - offset)
			return -EINVAL;

		tz_args[i].b.offset = offset;
		tz_args[i].b.size = args_buf[i].b.size;
		offset += args_buf[i].b.size;
	}

	/* OI: real TZ handle for the input object */
	for (i = OBJECT_COUNTS_INDEX_OI(req->counts);
	     i < OBJECT_COUNTS_INDEX_OI(req->counts) +
	     OBJECT_COUNTS_NUM_OI(req->counts); i++) {
		u32 tzh = 0;

		pr_info("oi[%d]: fd=%d cb_srv=%d hdr=%zu tzoff=%zu\n", i,
			args_buf[i].o.fd, args_buf[i].o.cb_server_fd,
			sizeof(struct smcinvoke_msg_hdr),
			(size_t)((u8 *)&tz_args[i] - buf));
		ret = get_tzhandle_from_uhandle(args_buf[i].o.fd,
						 args_buf[i].o.cb_server_fd,
						 &tzh);
		if (ret) {
			pr_err("bad input object fd %lld\n",
			       (long long)args_buf[i].o.fd);
			return ret;
		}
		/* the whole 8-byte slot must be written: TZ reads handle+size */
		tz_args[i].b.offset = (u32)tzh;
		tz_args[i].b.size = 0;
		pr_info("oi[%d]: ret=%d tzh=0x%x slot=%u/%u\n", i, ret, tzh,
			tz_args[i].b.offset, tz_args[i].b.size);
	}

	/* OO: tz handle of the output object (TZ fills, driver wraps in fd) */
	for (i = OBJECT_COUNTS_INDEX_OO(req->counts);
	     i < OBJECT_COUNTS_INDEX_OO(req->counts) +
	     OBJECT_COUNTS_NUM_OO(req->counts); i++)
	{
		tz_args[i].b.offset = (u32)args_buf[i].o.fd;
		tz_args[i].b.size = 0;
		pr_info("oo[%d]: fd=%d -> slot=%u/0\n", i,
			args_buf[i].o.fd, tz_args[i].b.offset);
	}

	return 0;
}

/*
 * True when the invoke produced at least one object-out slot but TZ left the
 * handle empty -- the signal that we read the wrong buffer.
 */
static bool has_zero_oo(const struct smcinvoke_cmd_req *req, void *args)
{
	const union smcinvoke_arg *a = args;
	size_t i, n = OBJECT_COUNTS_NUM_OO(req->counts);

	for (i = 0; i < n; i++) {
		const union smcinvoke_arg *p = &a[OBJECT_COUNTS_INDEX_OO(req->counts) + i];

		if (p->o.fd == SMCINVOKE_USERSPACE_OBJ_NULL)
			return true;
	}
	return false;
}

static int marshal_out_invoke_req(const u8 *buf, size_t buf_size,
				  const struct smcinvoke_cmd_req *req,
				  union smcinvoke_arg *args_buf,
				  struct smcinvoke_file_data *owner)
{
	int i = 0, ret = -EINVAL;
	union smcinvoke_tz_args *tz_args;
	size_t offset;

	offset = sizeof(struct smcinvoke_msg_hdr) +
		 OBJECT_COUNTS_TOTAL(req->counts) *
		 sizeof(union smcinvoke_tz_args);

	if (offset > buf_size)
		return -EINVAL;

	tz_args = (union smcinvoke_tz_args *)(buf + sizeof(struct smcinvoke_msg_hdr));

	if (!args_buf)
		return 0;

	/* BO: copy payload back to user */
	for (i = OBJECT_COUNTS_INDEX_BI(req->counts) +
	     OBJECT_COUNTS_NUM_BI(req->counts);
	     i < OBJECT_COUNTS_INDEX_BI(req->counts) +
	     OBJECT_COUNTS_NUM_BI(req->counts) +
	     OBJECT_COUNTS_NUM_BO(req->counts); i++) {
		if (buf_size - tz_args->b.offset < tz_args->b.size ||
		    tz_args->b.offset > buf_size)
			return -EINVAL;

		args_buf[i].b.size = tz_args->b.size;
		if (copy_to_user(u64_to_user_ptr(args_buf[i].b.addr),
				 buf + tz_args->b.offset, tz_args->b.size))
			return -EFAULT;
		tz_args++;
	}

	/*
	 * Object-in arguments live between the buffers and the object-out
	 * ones; step over them or every OO slot below reads the OI handle
	 * instead of the handle TZ produced.
	 */
	tz_args += OBJECT_COUNTS_NUM_OI(req->counts);

	/* OO: wrap the tz handle TZ produced in a fresh anon-inode fd */
	for (i = OBJECT_COUNTS_INDEX_OI(req->counts) +
	     OBJECT_COUNTS_NUM_OI(req->counts);
	     i < OBJECT_COUNTS_TOTAL(req->counts); i++) {
		s32 fd = SMCINVOKE_USERSPACE_OBJ_NULL;

		/* TZ leaves the slot untouched when it produced no object;
		 * wrapping 0/-1 in an fd would hand the client a bogus handle
		 * that crashes it later, so report the error instead. */
		if ((s32)tz_args->handle <= 0) {
			pr_warn("oo[%d]: TZ produced no object (0x%x)\n", i,
				tz_args->handle);
			return -EINVAL;
		}

		ret = get_fd_for_obj(SMCINVOKE_OBJ_TYPE_TZ_OBJ,
				     (u32)tz_args->handle, &fd);
		if (ret)
			return ret;

		/* remember it so the handle goes back to TZ on close */
		if (owner && owner->nobjs < ARRAY_SIZE(owner->objs))
			owner->objs[owner->nobjs++] = (u32)tz_args->handle;

		args_buf[i].o.fd = fd;
		tz_args++;
	}

	return 0;
}

/* ------------------------------------------------------------------ */
/* ioctl implementations                                              */
/* ------------------------------------------------------------------ */

static long process_invoke_req(struct file *filp, unsigned int cmd,
			       unsigned long arg)
{
	long ret = -1;
	struct smcinvoke_cmd_req req = {0};
	struct smcinvoke_file_data *tzobj = filp->private_data;
	union smcinvoke_arg *args_buf = NULL;
	struct smcinvoke_shm in_shm = {0}, out_shm = {0};
	u8 *in_msg, *out_msg;
	size_t inmsg_size, nr_args;
	u64 response_type;
	bool tz_acked = false;

	if (_IOC_SIZE(cmd) != sizeof(req)) {
		pr_err("command size for invoke req is invalid\n");
		return -EINVAL;
	}

	if (tzobj->context_type != SMCINVOKE_OBJ_TYPE_TZ_OBJ) {
		pr_err("invalid context_type %u\n", tzobj->context_type);
		return -EPERM;
	}

	ret = copy_from_user(&req, (void __user *)arg, sizeof(req));
	if (ret) {
		pr_err("copying invoke req failed\n");
		return -EFAULT;
	}

	if (req.argsize != sizeof(union smcinvoke_arg)) {
		pr_err("arguments size for invoke req is invalid\n");
		return -EINVAL;
	}

	nr_args = OBJECT_COUNTS_NUM_buffers(req.counts) +
		  OBJECT_COUNTS_NUM_objects(req.counts);

	if (nr_args) {
		args_buf = kcalloc(nr_args, req.argsize, GFP_KERNEL);
		if (!args_buf)
			return -ENOMEM;

		ret = copy_from_user(args_buf, u64_to_user_ptr(req.args),
				     nr_args * req.argsize);
		if (ret) {
			ret = -EFAULT;
			goto out;
		}
	}

	/*
	 * TZ sizes its input buffer expectations from this length: the reference
	 * implementation on this platform passes 0xb000 bytes for every invoke
	 * (measured with kprobe on a working Android: pa_in=0xb6c09000
	 * sz_in=0xb000 pa_out=0xb6c14000 sz_out=0x8000).  Handing it the bare
	 * message size made the second callback of a start fail with BADOBJ.
	 */
	inmsg_size = compute_in_msg_size(&req, args_buf);
	if (inmsg_size < SMCINVOKE_IN_BUF_SIZE)
		inmsg_size = SMCINVOKE_IN_BUF_SIZE;
	ret = smcinvoke_alloc_shm(&in_shm, inmsg_size);
	if (ret) {
		ret = -ENOMEM;
		pr_err("shm alloc failed for in msg in invoke req\n");
		goto out;
	}
	in_msg = in_shm.vaddr;

	ret = smcinvoke_alloc_shm(&out_shm, SMCINVOKE_OUT_BUF_SIZE);
	if (ret) {
		ret = -ENOMEM;
		pr_err("shm alloc failed for out msg in invoke req\n");
		goto out;
	}
	out_msg = out_shm.vaddr;

	ret = marshal_in_invoke_req(&req, args_buf, tzobj->tzhandle,
				    in_msg, in_shm.size);
	if (ret) {
		pr_err("failed to marshal in invoke req, ret :%d\n", ret);
		goto out;
	}

	ret = smcinvoke_scm_call(&in_shm, &out_shm, &req.result,
				 &response_type);
	if (!ret)
		tz_acked = true;

	/* On success TZ owns responsibility to release local object refs */
	if (!tz_acked)
		goto out;

	/* if invoke op resulted in an err, no need to marshal out */
	if (!req.result) {
		/*
		 * The vendor driver reads the response out of the *in* buffer:
		 * the SMC is bidirectional and TZ writes its reply back over
		 * the message it consumed.  Try out first (some TZ builds do
		 * that), then fall back to in when no object came back.
		 */
		ret = marshal_out_invoke_req(out_msg, out_shm.size,
					     &req, args_buf, tzobj);
		if (!ret && has_zero_oo(&req, args_buf))
			ret = marshal_out_invoke_req(in_shm.vaddr, in_shm.size,
						     &req, args_buf, tzobj);
		if (ret)
			goto out;

		ret = copy_to_user(u64_to_user_ptr(req.args), args_buf,
				   nr_args * req.argsize);
		if (ret)
			goto out;
	}

	/* copy result of invoke op back to user */
	ret = copy_to_user((void __user *)arg, &req, sizeof(req));
	if (ret)
		goto out;

out:
	if (ret)
		pr_err("invoke returning with ret = %ld\n", ret);

	smcinvoke_free_shm(&in_shm);
	smcinvoke_free_shm(&out_shm);
	kfree(args_buf);
	return ret;
}

static long process_server_req(struct file *filp, unsigned int cmd,
			       unsigned long arg)
{
	struct smcinvoke_server server_req = {0};
	struct smcinvoke_server_info *server_info = NULL;
	s32 server_fd = SMCINVOKE_USERSPACE_OBJ_NULL;
	int ret;

	if (_IOC_SIZE(cmd) != sizeof(server_req)) {
		pr_err("invalid command size received for server request\n");
		return -EINVAL;
	}

	ret = copy_from_user(&server_req, (void __user *)arg,
			     sizeof(server_req));
	if (ret) {
		pr_err("copying server request from user failed\n");
		return -EFAULT;
	}

	server_info = kzalloc(sizeof(*server_info), GFP_KERNEL);
	if (!server_info)
		return -ENOMEM;

	server_info->cb_buf_size = server_req.cb_buf_size;
	server_info->next_txn_id = 0;
	INIT_LIST_HEAD(&server_info->reqs);
	init_waitqueue_head(&server_info->req_wq);
	init_waitqueue_head(&server_info->rsp_wq);

	mutex_lock(&g_smcinvoke_lock);
	server_info->server_id = g_next_server_id++;
	list_add_tail(&server_info->node, &g_servers);
	mutex_unlock(&g_smcinvoke_lock);

	ret = get_fd_for_obj(SMCINVOKE_OBJ_TYPE_SERVER,
			     server_info->server_id, &server_fd);
	if (ret) {
		mutex_lock(&g_smcinvoke_lock);
		list_del(&server_info->node);
		mutex_unlock(&g_smcinvoke_lock);
		kfree(server_info);
		return ret;
	}

	/* server fd handed back as the ioctl return value */
	return server_fd;
}

static long process_accept_req(struct file *filp, unsigned int cmd,
			       unsigned long arg)
{
	struct smcinvoke_file_data *server_obj = filp->private_data;
	struct smcinvoke_server_info *srv;
	struct smcinvoke_cb_txn *txn = NULL;
	struct smcinvoke_accept user_args = {0};
	u64 ubuf;
	u32 ulen, argsize;

	if (_IOC_SIZE(cmd) != sizeof(user_args)) {
		pr_err("command size invalid for accept request\n");
		return -EINVAL;
	}

	if (copy_from_user(&user_args, (void __user *)arg,
			   sizeof(user_args))) {
		pr_err("copying accept request from user failed\n");
		return -EFAULT;
	}

	if (user_args.argsize != sizeof(union smcinvoke_arg)) {
		pr_err("arguments size is invalid for accept thread\n");
		return -EINVAL;
	}

	/* ACCEPT is only served on server objects */
	if (server_obj->context_type != SMCINVOKE_OBJ_TYPE_SERVER) {
		pr_err("invalid object type received for accept req\n");
		return -EPERM;
	}

	mutex_lock(&g_smcinvoke_lock);
	srv = find_server_locked(server_obj->server_id);
	if (!srv) {
		mutex_unlock(&g_smcinvoke_lock);
		return -EINVAL;
	}
	mutex_unlock(&g_smcinvoke_lock);

	ubuf = user_args.buf_addr;
	ulen = user_args.buf_len;
	argsize = user_args.argsize;

	if (!user_args.has_resp) {
		struct smcinvoke_tzcb_req *r;

		/*
		 * Block until a request shows up, like the vendor driver does.
		 * Returning early makes the library's accept threads give up
		 * and the callback is then never answered.
		 */
		if (wait_event_interruptible(srv->req_wq,
					     !list_empty(&srv->reqs) ||
					     srv->defunct))
			return -ERESTARTSYS;

		mutex_lock(&g_smcinvoke_lock);
		{
			struct smcinvoke_cb_txn *t;

			list_for_each_entry(t, &srv->reqs, node) {
				if (t->state == CB_TXN_QUEUED) {
					t->state = CB_TXN_TAKEN;
					txn = t;
					break;
				}
			}
		}
		if (txn && (!ubuf || !ulen)) {
			txn = NULL;
		} else if (txn) {
			struct smcinvoke_tzcb_req *rq = txn->req;

			if (tzcb_to_user(rq, txn->req_len, ubuf, ulen))
				txn = NULL;
		}
		if (txn) {
			r = txn->req;
			memset(&user_args, 0, sizeof(user_args));
			user_args.argsize = argsize;
			user_args.txn_id = txn->txn_id;
			/*
			 * Userspace identifies the target object with the same
			 * handle it used on the way in: -2 - objid for a local
			 * callback object.  Leaving this at 0 makes the library
			 * answer OBJECT_ERROR_BADOBJ.
			 */
			user_args.cbobj_id =
				-2 - (s64)TZHANDLE_GET_OBJID(r->hdr.tzhandle);
			user_args.result = r->result;
			user_args.op = r->hdr.op;
			user_args.counts = r->hdr.counts;
			user_args.buf_len = txn->req_len;
			user_args.buf_addr = ubuf;
		}
		mutex_unlock(&g_smcinvoke_lock);

		if (!txn)
			return -EAGAIN;

		if (copy_to_user((void __user *)arg, &user_args,
				 sizeof(user_args)))
			return -EFAULT;

		pr_info("accept: handed txn=%u op=0x%x to userspace\n",
			user_args.txn_id, user_args.op);
		return 0;
	}

	/* has_resp: the userspace answer to an earlier request. */
	mutex_lock(&g_smcinvoke_lock);
	list_for_each_entry(txn, &srv->reqs, node) {
		if (txn->txn_id == user_args.txn_id)
			break;
	}
	if (&txn->node == &srv->reqs) {
		mutex_unlock(&g_smcinvoke_lock);
		pr_err("accept: no txn %u\n", user_args.txn_id);
		return -EINVAL;
	}
	/*
	 * Only the thread that was handed this request may answer it.  The
	 * library retries has_resp with a stale txn_id, and every extra pass
	 * re-marshals the buffer from a buffer that no longer holds the answer
	 * - which is what turned the second callback's payload into garbage.
	 */
	if (txn->state != CB_TXN_TAKEN) {
		mutex_unlock(&g_smcinvoke_lock);
		pr_info("accept: txn %u already answered, ignoring\n",
			user_args.txn_id);
		return 0;
	}
	if (ubuf && ulen) {
		if (tzcb_from_user(txn->req, txn->req_len, ubuf, ulen,
				   user_args.result)) {
			mutex_unlock(&g_smcinvoke_lock);
			pr_err("accept: marshalling the answer failed\n");
			return -EFAULT;
		}
	}
	txn->state = CB_TXN_DONE;
	mutex_unlock(&g_smcinvoke_lock);

	wake_up_interruptible_all(&srv->rsp_wq);
	pr_info("accept: txn=%u answered\n", user_args.txn_id);
	return 0;
}

static long smcinvoke_ioctl(struct file *filp, unsigned int cmd,
			    unsigned long arg)
{
	long ret;

	switch (cmd) {
	case SMCINVOKE_IOCTL_INVOKE_REQ:	/* 0xc0209801 */
		ret = process_invoke_req(filp, cmd, arg);
		break;
	case SMCINVOKE_IOCTL_ACCEPT_REQ:	/* 0xc0209802 */
		ret = process_accept_req(filp, cmd, arg);
		break;
	case SMCINVOKE_IOCTL_SERVER_REQ:	/* 0xc0109803 */
		ret = process_server_req(filp, cmd, arg);
		break;
	default:
		ret = -ENOIOCTLCMD;
		break;
	}

	return ret;
}

/* ------------------------------------------------------------------ */
/* File operations                                                     */
/* ------------------------------------------------------------------ */

static int smcinvoke_open(struct inode *nodp, struct file *filp)
{
	struct smcinvoke_file_data *tzcxt;

	tzcxt = kzalloc(sizeof(*tzcxt), GFP_KERNEL);
	if (!tzcxt)
		return -ENOMEM;

	tzcxt->tzhandle = SMCINVOKE_TZ_ROOT_OBJ;
	tzcxt->context_type = SMCINVOKE_OBJ_TYPE_TZ_OBJ;
	filp->private_data = tzcxt;

	return 0;
}

static void smcinvoke_release_tz_object(struct smcinvoke_shm *in_shm,
					 struct smcinvoke_shm *out_shm,
					 u32 tzhandle)
{
	s32 result;

	/* OBJECT_OP_RELEASE (0xFFFF) against the dying tz handle */
	*(struct smcinvoke_msg_hdr *)in_shm->vaddr = (struct smcinvoke_msg_hdr){
		tzhandle, OBJECT_OP_RELEASE, 0};

	smcinvoke_scm_call(in_shm, out_shm, &result, NULL);
}

static int smcinvoke_release(struct inode *nodp, struct file *filp)
{
	struct smcinvoke_file_data *file_data = filp->private_data;
	struct smcinvoke_shm in_shm = {0}, out_shm = {0};

	if (!file_data)
		return 0;

	/*
	 * Objects TZ handed this file must go back before the early returns
	 * below - the main device file *is* the root object, so it would
	 * otherwise skip every cleanup step.
	 */
	if (file_data->nobjs &&
	    !smcinvoke_alloc_shm(&in_shm, SMCINVOKE_TZ_MIN_BUF_SIZE) &&
	    !smcinvoke_alloc_shm(&out_shm, SMCINVOKE_TZ_MIN_BUF_SIZE)) {
		u32 k;

		for (k = 0; k < file_data->nobjs; k++)
			smcinvoke_release_tz_object(&in_shm, &out_shm,
						    file_data->objs[k]);
		smcinvoke_free_shm(&out_shm);
		smcinvoke_free_shm(&in_shm);
		pr_info("released %u tz objects on close\n", file_data->nobjs);
	}

	/* Root object is indestructible */
	if (file_data->context_type == SMCINVOKE_OBJ_TYPE_TZ_OBJ &&
	    file_data->tzhandle == SMCINVOKE_TZ_ROOT_OBJ)
		goto out;

	if (file_data->context_type == SMCINVOKE_OBJ_TYPE_SERVER) {
		struct smcinvoke_server_info *srv;

		mutex_lock(&g_smcinvoke_lock);
		srv = find_server_locked(file_data->server_id);
		if (srv) {
			srv->defunct = true;
			list_del(&srv->node);
			wake_up_interruptible_all(&srv->req_wq);
			wake_up_interruptible_all(&srv->rsp_wq);
		}
		mutex_unlock(&g_smcinvoke_lock);
		if (srv) {
			struct smcinvoke_cb_txn *t, *n;

			list_for_each_entry_safe(t, n, &srv->reqs, node) {
				list_del(&t->node);
				kfree(t->req);
				kfree(t);
			}
			kfree(srv);
		}
		goto out;
	}

	if (file_data->context_type == SMCINVOKE_OBJ_TYPE_TZ_OBJ) {
		if (smcinvoke_alloc_shm(&in_shm, SMCINVOKE_TZ_MIN_BUF_SIZE))
			goto out;

		if (smcinvoke_alloc_shm(&out_shm, SMCINVOKE_TZ_MIN_BUF_SIZE)) {
			smcinvoke_free_shm(&in_shm);
			goto out;
		}

		smcinvoke_release_tz_object(&in_shm, &out_shm,
					     file_data->tzhandle);
		smcinvoke_free_shm(&in_shm);
		smcinvoke_free_shm(&out_shm);
	}

out:
	kfree(file_data);
	filp->private_data = NULL;
	return 0;
}

static const struct file_operations g_smcinvoke_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= smcinvoke_ioctl,
	.compat_ioctl	= smcinvoke_ioctl,
	.open		= smcinvoke_open,
	.release	= smcinvoke_release,
};

/* ------------------------------------------------------------------ */
/* Device registration (misc: no DT node needed)                      */
/* ------------------------------------------------------------------ */

static int smcinvoke_init(void)
{
	int rc;

	rc = misc_register(&smcinvoke_misc);
	if (rc) {
		pr_err("misc_register failed %d\n", rc);
		return rc;
	}

	/*
	 * Turn the TZ shared-memory bridge on before the first invoke; the
	 * vendor driver does the same from qtee_shmbridge_allocate_shm().
	 * A failure here is not fatal - some TZ builds do not need it.
	 */
	rc = qcom_scm_shm_bridge_enable(smcinvoke_misc.this_device);
	if (rc)
		pr_warn("shm_bridge_enable returned %d (continuing)\n", rc);

	/*
	 * TZ accepts exactly one SHM bridge and tzmem sizes its area on the
	 * first allocation.  A cold boot therefore starts with no area at all,
	 * the first invoke grabs 4 KiB for its input and the 32 KiB output can
	 * never be placed (each growth wants a second bridge).  Reserve a large
	 * chunk once up front and hand it straight back: the area stays, and
	 * every later allocation is served from it.
	 */
	{
		struct qcom_tzmem_pool *pool = qcom_scm_get_tzmem_pool();
		void *prime;

		if (pool) {
			prime = qcom_tzmem_alloc(pool, SZ_16M, GFP_KERNEL);
			if (prime) {
				qcom_tzmem_free(prime);
				pr_info("primed TZ memory pool with %d MiB\n", 16);
			} else {
				pr_warn("could not prime the TZ memory pool\n");
			}
		}
	}

	return 0;
}

static void smcinvoke_exit(void)
{
	misc_deregister(&smcinvoke_misc);
	mutex_lock(&g_smcinvoke_lock);
	while (!list_empty(&g_servers)) {
		struct smcinvoke_server_info *srv;

		srv = list_first_entry(&g_servers,
				       struct smcinvoke_server_info, node);
		list_del(&srv->node);
		kfree(srv);
	}
	mutex_unlock(&g_smcinvoke_lock);
}

module_init(smcinvoke_init);
module_exit(smcinvoke_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("Qualcomm SMC Invoke driver (minimal smcinvoke port)");
MODULE_AUTHOR("piano-kali");
