/*
* SPDX-License-Identifier: GPL
*
* Copyright (c) 2020 ChangSha JingJiaMicro Electronics Co., Ltd.
* All rights reserved.
*
* Author:
*      shanjinkui <shanjinkui@jingjiamicro.com>
*
* The software and information contained herein is proprietary and
* confidential to JingJiaMicro Electronics. This software can only be
* used by JingJiaMicro Electronics Corporation. Any use, reproduction,
* or disclosure without the written permission of JingJiaMicro
* Electronics Corporation is strictly prohibited.
*/
#include <linux/version.h>
#include <drm/drm_gem_ttm_helper.h>
#include <drm/drm_prime.h>
#include <drm/drm_print.h>
#include <drm/drm_utils.h>
#include <drm/ttm/ttm_bo.h>
#include "mwv207_drm.h"
#include "mwv207_gem.h"
#include "mwv207_bo.h"
#include "mwv207_ttm.h"

/* FIX(jm9100-oss): PureLive 交互(proactive)分流阈值。
 * 本机 DMA32 zone 不存在、GPU 只有 32 位 PTE、无 IOMMU, GTT(TT) 物理
 * 硬顶 ~1.8GB。TT 填满后每次新分配都先撞 TT, TTM 用 GFP_DMA 在
 * ZONE_DMA 见底时 direct reclaim 自旋 -> 交互卡顿(打开设置页卡死)。
 * VRAM 是独立 ~2GB 池。TT 用量超过该阈值(MiB)时, 新 GTT BO 直接把
 * VRAM 放进 placement(TTM 优先落 VRAM), 不再先撞 TT。
 * 0 = 关闭 proactive, 退回旧的 "失败后 spill" 行为。
 * 可用 modprobe 参数现场调优: mwv207.gtt_spill_mb=600 */
static unsigned int gtt_spill_mb = 1200;
module_param(gtt_spill_mb, uint, 0644);
MODULE_PARM_DESC(gtt_spill_mb,
		"TT(GTT) usage in MiB above which new GTT BOs prefer VRAM (0=disable)");

/* FIX(jm9100-oss): 把 BO 强行迁到 GTT(系统内存)再 validate。成功返回 0。
 * 用于 fault 路径在 VRAM 换不出页时兜底, 避免直接 SIGBUS 杀掉客户端。 */
static int mwv207_gem_force_gtt(struct ttm_buffer_object *bo)
{
	struct ttm_operation_ctx ctx = {
		.interruptible = true,
		.no_wait_gpu = false,
	};
	struct mwv207_bo *jbo;

	if (!bo || !bo->resource || bo->resource->mem_type == TTM_PL_TT)
		return -EALREADY;
	jbo = mwv207_bo_from_gem(&bo->base);
	if (!jbo)
		return -EINVAL;

	/* FIX(jm9100-oss): 本函数名为 force_gtt, 原实现却传 0x2(=TTM_PL_VRAM),
	 * 等于"在 VRAM 换不出页时再强行塞回 VRAM", 永远失败 -> SIGBUS。
	 * 0x4 才是 TTM_PL_TT(GTT/系统内存)。 */
	mwv207_bo_placement_from_domain(jbo, 0x4, false);
	return ttm_bo_validate(bo, &jbo->placement, &ctx);
}

static vm_fault_t mwv207_gem_fault(struct vm_fault *vmf)
{
	struct ttm_buffer_object *bo = vmf->vma->vm_private_data;
	vm_fault_t ret;
	int err;

	ret = ttm_bo_vm_reserve(bo, vmf);
	if (ret)
		goto unlock_resv;

	/* FIX(jm9100-oss): 交互卡死修复 —— mwv207_bo_fault_reserve_notify()
	 * 返回的是 int errno（可能是负值，如 -ENOMEM）。原代码把它的返回值
	 * 直接赋给 vm_fault_t（unsigned int）并 return，负值会变成
	 * 0xFFFFFFF4 之类，其中含 VM_FAULT_COMPLETED(0x4000) 位。
	 * mm 核心看到 VM_FAULT_COMPLETED 会认为 fault handler 已经自己释放了
	 * mmap_lock，于是跳过解锁 —— mmap_lock 读锁泄漏，此后任何 munmap
	 * 写锁永久阻塞，Xorg 卡死在 __vm_munmap 的 D 状态（sysrq-w 看不到
	 * 持锁者，因为锁是"泄漏"的而不是被某个线程持有）。
	 * 这里把 errno 正确转换成 vm_fault_t。 */
	err = mwv207_bo_fault_reserve_notify(bo);
	if (err) {
		/* FIX(jm9100-oss): 显存/GTT 双双吃紧时 reserve_notify 换不出页。
		 * 先强行把 BO 迁到 GTT(系统内存)再继续, 而不是立刻 SIGBUS ——
		 * 2026-12-18 16:31 实测这条路径直接让整个 Xorg 收总线错误、
		 * 桌面会话跟着重启。 */
		if (err != -ERESTARTSYS)
			err = mwv207_gem_force_gtt(bo);
		if (err) {
			ret = VM_FAULT_SIGBUS;
			goto unlock_resv;
		}
	}

	ret = ttm_bo_vm_fault_reserved(vmf, vmf->vma->vm_page_prot, TTM_BO_VM_NUM_PREFAULT);
	if (ret == VM_FAULT_SIGBUS && !mwv207_gem_force_gtt(bo))
		ret = ttm_bo_vm_fault_reserved(vmf, vmf->vma->vm_page_prot,
					       TTM_BO_VM_NUM_PREFAULT);
	if (ret == VM_FAULT_RETRY && !(vmf->flags & FAULT_FLAG_RETRY_NOWAIT))
		return ret;

unlock_resv:
	dma_resv_unlock(bo->base.resv);
	return ret;
}

static const struct vm_operations_struct mwv207_ttm_vm_ops = {
	.fault = mwv207_gem_fault,
	.open = ttm_bo_vm_open,
	.close = ttm_bo_vm_close,
	.access = ttm_bo_vm_access
};

static int mwv207_gem_prime_pin(struct drm_gem_object *gem)
{
	struct mwv207_bo *jbo = mwv207_bo_from_gem(gem);
	int ret;

	ret = mwv207_bo_reserve(jbo, true);
	if (ret)
		return ret;
	ret = mwv207_bo_pin_reserved(jbo, 0x2);
	mwv207_bo_unreserve(jbo);
	return ret;
}

static void mwv207_gem_prime_unpin(struct drm_gem_object *gem)
{
	struct mwv207_bo *jbo = mwv207_bo_from_gem(gem);
	int ret;

	ret = mwv207_bo_reserve(jbo, true);
	if (ret)
		return;
	ret = mwv207_bo_unpin_reserved(jbo);
	mwv207_bo_unreserve(jbo);
}

const struct drm_gem_object_funcs mwv207_gem_object_funcs = {
	.free = mwv207_gem_free_object,
	.export = drm_gem_prime_export,
	.pin = mwv207_gem_prime_pin,
	.unpin = mwv207_gem_prime_unpin,
	.vmap = drm_gem_ttm_vmap,
	.vunmap = drm_gem_ttm_vunmap,
	.mmap = drm_gem_ttm_mmap,
	.vm_ops = &mwv207_ttm_vm_ops,
};

static int mwv207_gem_create(struct mwv207_device *jdev,
		u64 size, u64 align, u32 preferred_domain,
		u32 flags, struct drm_gem_object **gobj)
{
	struct mwv207_bo *jbo;
	int ret;
	bool proactive_vram = false;
	/* FIX(jm9100-oss): proactive 分流 —— TT 高水位时让新 GTT BO 直接
	 * 优先 VRAM, 避免先撞满的 TT 触发 GFP_DMA direct reclaim 自旋。
	 * 读 TT usage 的方式与 mem_info_gtt_used_show() 一致(注意 6.6 的
	 * ttm_resource_manager_usage() 返回字节数, 不要乘 PAGE_SIZE)。 */
	if (gtt_spill_mb) {
		struct ttm_resource_manager *tt_man =
			ttm_manager_type(&jdev->bdev, TTM_PL_TT);
		u64 tt_used = tt_man ? ttm_resource_manager_usage(tt_man) : 0;
		/* FIX(jm9100-oss): 只分流纯 GPU BO(未置 bit0)。带 CPU_ACCESS 的
		 * BO 是上传/映射缓冲, 把它们塞进 VRAM 会把 2GB 显存吃干,
		 * 正是 CS 卡死的放大环节; 这类 BO 留在 TT, 由 populate 闸门快速
		 * 失败而不是污染 VRAM。*/
		if (tt_used > (u64)gtt_spill_mb * 1024 * 1024 &&
		    (preferred_domain & 0x4) && !(flags & (1 << 0))) {
			/* 把 VRAM 加入 placement: placement_from_domain() 按
			 * VRAM->TT->SYSTEM 顺序填充, TTM 优先落 VRAM。
			 * 置 bit0(CPU_ACCESS) 把 VRAM lpfn 限到 visible_vram_size,
			 * 保证落在 BAR2 的 CPU 可见窗口, io_mem_reserve 才允许
			 * mmap; 超出可见窗口的 BO 由 fault 时的滑动窗口处理。*/
			preferred_domain |= 0x2;
			flags |= (1 << 0);
			proactive_vram = true;
		}
	}

	/* FIX(jm9100-oss): DMA 压力驱动的 proactive 分流。TT 用量阈值(gtt_spill_mb)
	 * 只是间接指标；真正决定"会不会自旋"的是低 4GB 页还剩多少。这里直接以
	 * 实时余量为判据：DMA 页已紧张且请求的是 GTT，就把 VRAM 放到 placement
	 * 首位(TTM 按 VRAM->TT->SYSTEM 顺序落位)，让 BO 直接落全 VRAM(bit2)，
	 * 完全不碰 DMA 页，也就没有 reclaim 自旋。
	 * 只对不需要 CPU 访问(未置 bit0)的 BO 生效：这类 BO 落 BAR2 可见窗口之外
	 * 是合法的(BO 本就只给 GPU 用)；CPU 访问型 BO 仍走 TT/SYSTEM，由
	 * mwv207_ttm_tt_populate() 的闸门快速失败而不是自旋。 */
	if (!proactive_vram && (preferred_domain & 0x4) && !(flags & (1 << 0)) &&
	    mwv207_dma_pages_short(size)) {
		preferred_domain |= 0x2;
		flags |= (1 << 2);
		proactive_vram = true;
	}
	/* FIX(jm9100-oss): PureLive 长跑时把 GTT(TT)/DMA32 页池填到 ~1.8GB
	 * 物理上限(dma_mask=32、无 IOMMU、DMA32 zone 不存在,bare metal 只有
	 * 低 2GB 可寻址 RAM), SYSTEM(0x1) 兜底同源无效, 提高
	 * dma32_pages_limit 也无效。VRAM 是独立的 ~2GB 池且几乎全空,
	 * 分配失败时把 VRAM(0x2) 加进 placement 再试一次, 让 TTM 优先落
	 * VRAM(BAR2 256MB 可见区, CPU 侧 WC 映射照常可用)。
	 * 用显式 stage 布尔量推进, 避免恢复 flag 后重试分支互相回跳成死循环。*/
	bool cpu_flag_cleared = false;
	bool system_tried = false;
	bool vram_spill = false;

	*gobj = NULL;
retry:

	ret = mwv207_bo_create(jdev, size, align, ttm_bo_type_device,
			preferred_domain, flags, &jbo);
	if (ret) {
		if (ret != -ERESTARTSYS) {
			/* 原来的重试只覆盖两种窄情况: CPU_ACCESS flag 和
			 * VRAM-only(0x2)。PureLive 崩溃的 BO 是 GTT(0x4),
			 * 第一次带 CPU_ACCESS 失败、清 flag 再试仍失败, 就直接
			 * 把 -ENOMEM 返回给用户态, 没有最后一道兜底。*/
			/* 1) 先清 CPU_ACCESS flag 重试一次(原逻辑)。
			 * proactive 已置 bit0 是为了把 VRAM lpfn 限到可见窗口,
			 * 这里不能清掉, 否则 BO 落到 BAR2 外 mmap 会 -EINVAL。*/
			if ((flags & (1<<0)) && !cpu_flag_cleared && !proactive_vram) {
				flags &= ~(1<<0);
				cpu_flag_cleared = true;
				goto retry;
			}
			/* 2) 任何域都把 TTM_PL_SYSTEM(0x1) 加进 placement 再试:
			 * SYSTEM 用普通系统页, 提交路径会把 BO 迁到 TT/VRAM。
			 * 但 use_dma32=true 时 SYSTEM 页同样来自 DMA32 池, 对
			 * PureLive 这种把池填满的场景并不总能救回来。*/
			if (!system_tried && !(preferred_domain & 0x1)) {
				preferred_domain |= 0x1;
				system_tried = true;
				goto retry;
			}
			/* 3) SYSTEM 仍失败(TT/DMA32 池满)时把 VRAM 加进 placement:
			 * VRAM 池与 DMA32 独立且几乎全空。恢复 bit0(CPU_ACCESS)
			 * 使 placement 的 lpfn 限到 visible_vram_size, 保证落在
			 * BAR2 的 CPU 可见窗口内, io_mem_reserve 才允许 mmap。*/
			if (!vram_spill) {
				vram_spill = true;
				preferred_domain |= 0x2;
				flags |= (1<<0);
				goto retry;
			}
			DRM_DEBUG("Failed to allocate GEM object (%lld, %d, %llu, %d)\n",
				  size, preferred_domain, align, ret);
		}
		return ret;
	}

	*gobj = &jbo->tbo.base;
	(*gobj)->funcs = &mwv207_gem_object_funcs;

	return 0;
}

int mwv207_gem_dumb_create(struct drm_file *file, struct drm_device *dev,
		     struct drm_mode_create_dumb *args)
{
	struct mwv207_device *jdev = dev->dev_private;
	struct drm_gem_object *gobj;
	u32 handle;
	int ret;

	args->pitch = ALIGN(args->width * DIV_ROUND_UP(args->bpp, 8), 64);
	args->size = args->pitch * args->height;
	ret = mwv207_gem_create(jdev, args->size, 0x10000,
			0x2,
			(1<<0),
			&gobj);
	if (ret)
		return ret;

	ret = drm_gem_handle_create(file, gobj, &handle);
	mwv207_gem_object_put(gobj);
	if (ret)
		return ret;

	args->handle = handle;
	return 0;
}

void mwv207_gem_free_object(struct drm_gem_object *gobj)
{
	struct mwv207_bo *jbo;

	if (!gobj)
		return;

	jbo = mwv207_bo_from_gem(gobj);
#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 12, 0))
	mwv207_bo_unref(jbo);
#elif (LINUX_VERSION_CODE < KERNEL_VERSION(6, 19, 0))
	ttm_bo_put(&jbo->tbo);
#else
	ttm_bo_fini(&jbo->tbo);
#endif
}

int  mwv207_gem_create_ioctl(struct drm_device *dev, void *data,
			    struct drm_file *filp)
{
	struct mwv207_device *jdev = dev->dev_private;
	union drm_mwv207_gem_create *args = data;
	struct drm_gem_object *gobj;
	int ret;

	if (args->in.size == 0)
		return -EINVAL;
	if (args->in.alignment & (args->in.alignment - 1))
		return -EINVAL;
	if (args->in.preferred_domain & ~0x7)
		return -EINVAL;
	if (args->in.flags & ~((1<<0)|(1<<1)|(1<<2)))
		return -EINVAL;

	ret = mwv207_gem_create(jdev, args->in.size, args->in.alignment,
			args->in.preferred_domain,
			args->in.flags, &gobj);
	if (ret)
		return ret;

	ret = drm_gem_handle_create(filp, gobj, &args->out.handle);
	mwv207_gem_object_put(gobj);

	return ret;
}

int  mwv207_gem_mmap_ioctl(struct drm_device *dev, void *data,
			    struct drm_file *filp)
{
	union drm_mwv207_gem_mmap *args = data;
	struct drm_gem_object *obj;

	if (args->in.pad)
		return -EINVAL;

	obj = drm_gem_object_lookup(filp, args->in.handle);
	if (!obj)
		return -ENOENT;
	args->out.offset = mwv207_bo_mmap_offset(obj);
	mwv207_gem_object_put(obj);

	return 0;
}

int  mwv207_gem_wait_ioctl(struct drm_device *dev, void *data,
			    struct drm_file *filp)
{
	struct drm_mwv207_gem_wait *args = (struct drm_mwv207_gem_wait *)data;
	long timeout;
	bool write;
	int ret;

	if (args->op & ~(0x00000002 | 0x00000001))
		return -EINVAL;

	write = args->op & 0x00000002;
	timeout = drm_timeout_abs_to_jiffies(args->timeout);

	ret = drm_gem_dma_resv_wait(filp, args->handle, write, timeout);
	if (ret == -ETIME)
		ret = timeout ? -ETIMEDOUT : -EBUSY;

	return ret;
}

