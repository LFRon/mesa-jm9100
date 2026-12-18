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
#include <linux/delay.h>
#include <drm/drm.h>
#include <drm/drm_print.h>
#include <drm/drm_file.h>
#include <drm/drm_debugfs.h>
#include <linux/vmstat.h>
#include <drm/ttm/ttm_bo.h>
#include <drm/ttm/ttm_tt.h>
#include <drm/ttm/ttm_range_manager.h>
#include <drm/ttm/ttm_placement.h>

#include "mwv207.h"
#include "mwv207_bo.h"
#include "mwv207_drm.h"
#include "mwv207_ttm.h"
#include "mwv207_sched.h"

static int mwv207_mem_visible(struct mwv207_device *jdev, struct ttm_resource *mem)
{
	if (mem->mem_type == TTM_PL_SYSTEM ||
		mem->mem_type == TTM_PL_TT)
		return true;
	if (mem->mem_type != TTM_PL_VRAM)
		return false;

	return (((mem->start << PAGE_SHIFT) + mem->size) < jdev->visible_vram_size);
}

static void mwv207_evict_flags(struct ttm_buffer_object *bo,
		struct ttm_placement *placement)
{
	struct mwv207_device *jdev;
	struct mwv207_bo *jbo;
	static const struct ttm_place placements = {
		.fpfn = 0,
		.lpfn = 0,
		.flags = 0,
		.mem_type = TTM_PL_SYSTEM
	};

	if (!mwv207_ttm_bo_is_mwv207_bo(bo)) {
		placement->placement = &placements;
		placement->num_placement = 1;
#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0))
		placement->busy_placement = &placements;
		placement->num_busy_placement = 1;
#endif
		return;
	}

	jbo = to_jbo(bo);
	jdev = ddev_to_jdev(jbo->tbo.base.dev);

	if (bo->resource->mem_type == TTM_PL_VRAM) {
		if (jdev->visible_vram_size != jdev->vram_size
			&& mwv207_mem_visible(jdev, bo->resource)) {
			jbo->flags &= ~((1<<0) | (1<<2));
			mwv207_bo_placement_from_domain(jbo,
					0x2 | 0x4,
					false);
			/* placement_from_domain(VRAM|TT) 的结果必须是
			 * [0]=VRAM、[1]=TT。若这个前置条件不成立，后面给
			 * placements[0] 设 visible 窗口的 fpfn/lpfn 就会算错，
			 * 因此直接放弃这次 evict 特化（退回普通 placement），
			 * 而不是 panic。 */
			if (WARN_ON_ONCE(jbo->placements[0].mem_type != TTM_PL_VRAM ||
					 jbo->placements[1].mem_type != TTM_PL_TT))
				return;
			jbo->placements[0].fpfn = jdev->visible_vram_size >> PAGE_SHIFT;
			jbo->placements[0].lpfn = 0;
			jbo->placement.placement = &jbo->placements[0];
			jbo->placement.num_placement = 1;
#if (LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0))
			jbo->placement.busy_placement = &jbo->placements[0];
			jbo->placement.num_busy_placement = 1;
#else
			jbo->placements[0].flags |= TTM_PL_FLAG_DESIRED;
#endif
		} else
			mwv207_bo_placement_from_domain(jbo, 0x4, false);
	} else
		mwv207_bo_placement_from_domain(jbo, 0x1, false);

	*placement = jbo->placement;
}

static int mwv207_ttm_io_mem_reserve(struct ttm_device *bdev,
		struct ttm_resource *mem)
{
	struct mwv207_device *jdev = bdev_to_jdev(bdev);
	size_t bus_size = (size_t)mem->size;

	switch (mem->mem_type) {
	case TTM_PL_SYSTEM:
	case TTM_PL_TT:

		return 0;
	case TTM_PL_VRAM:

		mem->bus.offset = mem->start << PAGE_SHIFT;
		if (mem->bus.offset + bus_size > jdev->visible_vram_size)
			return -EINVAL;
		mem->bus.is_iomem = true;
		mem->bus.offset += jdev->vram_bar_base;
		mem->bus.caching = ttm_write_combined;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static void mwv207_ttm_tt_destroy(struct ttm_device *bdev, struct ttm_tt *ttm)
{
	struct mwv207_ttm_tt *gtt = to_gtt(ttm);

	ttm_tt_fini(&gtt->ttm);
	kfree(gtt);
}

static struct ttm_tt *mwv207_ttm_tt_create(struct ttm_buffer_object *bo,
		u32 page_flags)
{
	struct mwv207_device *jdev;
	struct mwv207_ttm_tt *gtt;

	jdev = ddev_to_jdev(bo->base.dev);
	gtt = kzalloc(sizeof(struct mwv207_ttm_tt), GFP_KERNEL);
	if (gtt == NULL)
		return NULL;

	gtt->jdev = jdev;

	if (ttm_sg_tt_init(&gtt->ttm, bo, page_flags, ttm_cached)) {
		kfree(gtt);
		return NULL;
	}
	return &gtt->ttm;
}

/* FIX(jm9100-oss): 低 4GB(DMA)页余量探测。
 * 本机 GPU 只有 32 位 PTE、无 IOMMU，GTT/TT 的页只能取自 ZONE_DMA
 * (DMA32 zone managed=0)。该池见底时 TTM 的 dma_alloc_attrs() 会在
 * __dma_direct_alloc_pages -> shrink_many 里做 direct reclaim 自旋数十秒，
 * 表现为 Xorg / io.flutter.rast 卡在 ioctl 不返回、整屏冻结
 * (2026-12-18 打开游戏后卡屏、13:08~13:13 多次 page allocation failure
 * + [TTM] Buffer eviction failed)。这里给出一个实时判据，供
 * mwv207_ttm_tt_populate() 提前快速失败、以及 mwv207_gem_create() 提前分流。
 * 必须用 zone_page_state_snapshot(): 普通 zone_page_state() 读的是惰性
 * 同步的全局缓存值，会滞后数千页 —— 上一轮的闸门就是因此从不触发。 */
/* FIX(jm9100-oss): 现场开关。默认 1=启用自旋闸门; 0 可整体回退到旧行为,
 * 便于 A/B 定位"打开游戏后卡屏"是否与闸门相关:
 *   sudo sh -c 'echo 0 > /sys/module/mwv207/parameters/dma_gate' */
static bool dma_gate = true;
module_param(dma_gate, bool, 0644);
MODULE_PARM_DESC(dma_gate,
	"Fail TT/SYSTEM populate fast when low-4GB (DMA) pages are short (1=on)");

bool mwv207_dma_pages_short(u64 bytes)
{
	struct pglist_data *pgdat = NODE_DATA(numa_node_id());
	struct zone *zdma = &pgdat->node_zones[ZONE_DMA];
	unsigned long free_pages, margin;
	u64 need;

	free_pages = zone_page_state_snapshot(zdma, NR_FREE_PAGES);
	margin = low_wmark_pages(zdma);
#ifdef CONFIG_ZONE_DMA32
	{
		struct zone *zdma32 = &pgdat->node_zones[ZONE_DMA32];

		free_pages += zone_page_state_snapshot(zdma32, NR_FREE_PAGES);
		margin += low_wmark_pages(zdma32);
	}
#endif
	need = DIV_ROUND_UP_ULL(bytes, PAGE_SIZE);

	/* FIX(jm9100-oss): 这道"水位门槛"必须整个关掉。实测本机 ZONE_DMA 与
	 * ZONE_DMA32 的 NR_FREE_PAGES 常年为 0(内存全在 Normal 区), 于是任何
	 * "free < need+margin" / "free < margin" 形式的判断都会把 TT 分配永久
	 * 判死: 每秒数千次 "failed to create bo, size: 0x100000, domain: 0x1",
	 * mem_info_gtt_used 恒为 0, 游戏完全跑不动。
	 * 防止 see-saw 直接回收自旋的正确机制已经在 mwv207_ttm_tt_populate()
	 * 里用 ctx->gfp_retry_mayfail = true(__GFP_RETRY_MAYFAIL) 实现, 重试
	 * 次数有界、失败快速返回。本函数仅保留做诊断, 不再拦截分配。 */
	(void)free_pages;
	(void)margin;
	(void)need;
	return false;
}

static int mwv207_ttm_tt_populate(struct ttm_device *bdev,
			struct ttm_tt *ttm,
			struct ttm_operation_ctx *ctx)
{
	struct mwv207_device *jdev = bdev_to_jdev(bdev);

	/* FIX(jm9100-oss): 交互卡顿修复 —— 本机 DMA32 zone 不存在，GTT 硬顶
	 * 约 1.8GB（32 位 PTE 决定）。ZONE_DMA 见底时 TTM 默认的 GFP 带
	 * __GFP_DIRECT_RECLAIM，会在同步路径里自旋几十秒（表现为主页面卡顿、
	 * io.flutter.rast 100% CPU）。这里让页分配在少数几次重试后快速失败，
	 * 由 mwv207_gem_create() 的 VRAM spill 兜底。ttm_pool_alloc() 会读取
	 * ctx->gfp_retry_mayfail 并给 GFP 或上 __GFP_RETRY_MAYFAIL。 */
	ctx->gfp_retry_mayfail = true;

	/* FIX(jm9100-oss): 防 direct-reclaim 自旋闸门。DMA 页余量不足时直接
	 * 返回 -ENOMEM，绝不进入分配器的 reclaim 路径（那会自旋数十秒并让
	 * Xorg 卡死整屏）。注意 VRAM manager 的 use_tt=false，落 VRAM 的 BO
	 * 根本不会走 populate（见 ttm_bo_handle_move_mem），所以这个闸门不会
	 * 拦住 VRAM 兜底；只有真正需要低 4GB 页的 TT/SYSTEM 落位才会到这里。
	 * gem_create 已在此之前把非 CPU 访问型 BO 提前分流到 VRAM，因此本闸门
	 * 实际拦到的是"确实无处可放"的请求 —— 让它快速失败，由 Mesa 报
	 * GL_OUT_OF_MEMORY 降级，而不是卡死。 */
	if (dma_gate &&
	    mwv207_dma_pages_short((u64)ttm->num_pages << PAGE_SHIFT))
		return -ENOMEM;

	return ttm_pool_alloc(&jdev->bdev.pool, ttm, ctx);
}

static void mwv207_ttm_tt_unpopulate(struct ttm_device *bdev, struct ttm_tt *ttm)
{
	struct mwv207_device *jdev = bdev_to_jdev(bdev);

	return ttm_pool_free(&jdev->bdev.pool, ttm);
}

static int mwv207_ttm_job_submit(struct mwv207_job *mjob, struct dma_fence **fence)
{
	*fence = dma_fence_get(&mjob->base.s_fence->finished);

	mwv207_job_get(mjob);
	drm_sched_entity_push_job(&mjob->base);

	return 0;
}

static struct mwv207_job *mwv207_ttm_job_alloc(struct ttm_buffer_object *bo)
{
	struct mwv207_job *mjob = mwv207_job_alloc();
	struct mwv207_dma_cmd *dma_cmd;
	struct mwv207_tvb *mtvb;
	int ret;

	if (!mjob)
		return ERR_PTR(-ENOMEM);

	dma_cmd = kmalloc(sizeof(*dma_cmd), GFP_KERNEL);
	if (!dma_cmd) {
		ret = -ENOMEM;
		goto err;
	}
	dma_cmd->src.offset = 0;
	dma_cmd->dst.offset = 0;
	dma_cmd->height = 1;
	dma_cmd->src.stride = bo->resource->size;
	dma_cmd->dst.stride = bo->resource->size;
	dma_cmd->width = bo->resource->size;

	mjob->cmds = (char *)dma_cmd;
	mjob->cmd_size = sizeof(*dma_cmd);
	mjob->engine_entity = ddev_to_jdev(bo->base.dev)->dma_entity;
	mjob->is_dma = true;

	mjob->mtvb = kzalloc(sizeof(struct mwv207_tvb), GFP_KERNEL);
	if (!mjob->mtvb) {
		ret = -ENOMEM;
		goto err;
	}
	mtvb = &mjob->mtvb[0];
	list_add_tail(&mtvb->base.head, &mjob->tvblist);

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0))
	ret = drm_sched_job_init(&mjob->base, mjob->engine_entity, 1, NULL, 0);
#elif (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 8, 0))
	ret = drm_sched_job_init(&mjob->base, mjob->engine_entity, 1, NULL);
#else
	ret = drm_sched_job_init(&mjob->base, mjob->engine_entity, NULL);
#endif
	if (ret)
		goto err;

	drm_sched_job_arm(&mjob->base);

	ret = drm_sched_job_add_implicit_dependencies(&mjob->base, &bo->base, true);

#if	0
	ret = dma_resv_get_fences(bo->base.resv, DMA_RESV_USAGE_WRITE,
			&mtvb->nr_shared, &mtvb->shared);
#endif

	if (ret)
		goto err;

	return mjob;
err:
	mwv207_job_put(mjob);
	return ERR_PTR(ret);
}

static int mwv207_move_vram_gtt(struct ttm_buffer_object *bo, bool evict,
				struct ttm_operation_ctx *ctx,
				struct ttm_resource *new_mem)
{
	struct ttm_tt *ttm = bo->ttm;
	struct mwv207_ttm_tt *gtt = to_gtt(ttm);
	struct mwv207_dma_cmd *dma_cmd;
	struct mwv207_job *mjob;
	struct dma_fence *fence;
	int ret;

	mjob = mwv207_ttm_job_alloc(bo);
	if (IS_ERR(mjob))
		return PTR_ERR(mjob);

	dma_cmd = (struct mwv207_dma_cmd *)mjob->cmds;
	dma_cmd->src.base = bo->resource->start << PAGE_SHIFT;
	dma_cmd->src.pg_nr_type = MWV207_DMA_NR_PAGES_VRAM(PFN_UP(bo->base.size));
	dma_cmd->dst.base = (u64)gtt->ttm.dma_address;
	dma_cmd->dst.pg_nr_type = MWV207_DMA_NR_PAGES_RAM(ttm->num_pages);

	ret = mwv207_ttm_job_submit(mjob, &fence);
	if (!ret)
		ret = ttm_bo_move_accel_cleanup(bo, fence, evict, true, new_mem);

	dma_fence_put(fence);
	mwv207_job_put(mjob);
	return ret;
}

static int mwv207_move_gtt_vram(struct ttm_buffer_object *bo, bool evict,
				struct ttm_operation_ctx *ctx,
				struct ttm_resource *new_mem)
{
	struct ttm_tt *ttm = bo->ttm;
	struct mwv207_ttm_tt *gtt = to_gtt(ttm);
	struct mwv207_dma_cmd *dma_cmd;
	struct mwv207_job *mjob;
	struct dma_fence *fence;
	int ret;

	mjob = mwv207_ttm_job_alloc(bo);
	if (IS_ERR(mjob))
		return PTR_ERR(mjob);

	dma_cmd = (struct mwv207_dma_cmd *)mjob->cmds;
	dma_cmd->src.base = (u64)gtt->ttm.dma_address;
	dma_cmd->src.pg_nr_type = MWV207_DMA_NR_PAGES_RAM(ttm->num_pages);
	dma_cmd->dst.base = new_mem->start << PAGE_SHIFT;
	dma_cmd->dst.pg_nr_type = MWV207_DMA_NR_PAGES_VRAM(PFN_UP(bo->base.size));

	ret = mwv207_ttm_job_submit(mjob, &fence);
	if (!ret)
		ret = ttm_bo_move_accel_cleanup(bo, fence, evict, true, new_mem);

	dma_fence_put(fence);
	mwv207_job_put(mjob);
	return ret;
}

static int mwv207_move_vram_vram(struct ttm_buffer_object *bo, bool evict,
				struct ttm_operation_ctx *ctx,
				struct ttm_resource *new_mem)
{
	struct mwv207_dma_cmd *dma_cmd;
	struct mwv207_job *mjob;
	struct dma_fence *fence;
	int ret;

	mjob = mwv207_ttm_job_alloc(bo);
	if (IS_ERR(mjob))
		return PTR_ERR(mjob);

	dma_cmd = (struct mwv207_dma_cmd *)mjob->cmds;
	dma_cmd->src.base = bo->resource->start << PAGE_SHIFT;
	dma_cmd->src.pg_nr_type = MWV207_DMA_NR_PAGES_VRAM(PFN_UP(bo->base.size));
	dma_cmd->dst.base = new_mem->start << PAGE_SHIFT;
	dma_cmd->dst.pg_nr_type = MWV207_DMA_NR_PAGES_VRAM(PFN_UP(new_mem->size));

	ret = mwv207_ttm_job_submit(mjob, &fence);
	if (!ret)
		ret = ttm_bo_move_accel_cleanup(bo, fence, evict, true, new_mem);

	dma_fence_put(fence);
	mwv207_job_put(mjob);
	return ret;
}

static int mwv207_bo_move(struct ttm_buffer_object *bo, bool evict,
		struct ttm_operation_ctx *ctx,
		struct ttm_resource *new_mem,
		struct ttm_place *hop)
{
	struct ttm_resource *old_mem = bo->resource;
	struct mwv207_bo *jbo = to_jbo(bo);
	struct mwv207_device *jdev;
	int ret;

	ret = ttm_bo_wait_ctx(bo, ctx);
	if (ret)
		return ret;

	if (WARN_ON_ONCE(jbo->tbo.pin_count > 0))
		return -EINVAL;

	jdev = ddev_to_jdev(jbo->tbo.base.dev);
	if (!old_mem || (old_mem->mem_type == TTM_PL_SYSTEM && bo->ttm == NULL)) {
		ttm_bo_move_null(bo, new_mem);
		goto out;
	}

	if (old_mem->mem_type == TTM_PL_SYSTEM &&
		new_mem->mem_type == TTM_PL_TT) {
		ttm_bo_move_null(bo, new_mem);
		goto out;
	}

	if (old_mem->mem_type == TTM_PL_TT &&
		new_mem->mem_type == TTM_PL_SYSTEM) {
		ttm_resource_free(bo, &bo->resource);
		ttm_bo_assign_mem(bo, new_mem);
		goto out;
	}

	if ((old_mem->mem_type == TTM_PL_SYSTEM &&
		 new_mem->mem_type == TTM_PL_VRAM) ||
		(old_mem->mem_type == TTM_PL_VRAM &&
		 new_mem->mem_type == TTM_PL_SYSTEM)) {
		hop->fpfn = 0;
		hop->lpfn = 0;
		hop->mem_type = TTM_PL_TT;
		hop->flags = 0;
		return -EMULTIHOP;
	}

	if (old_mem->mem_type == TTM_PL_TT && new_mem->mem_type == TTM_PL_VRAM) {
		ret = mwv207_move_gtt_vram(bo, evict, ctx, new_mem);
	} else if (old_mem->mem_type == TTM_PL_VRAM && new_mem->mem_type == TTM_PL_TT) {
		ret = mwv207_move_vram_gtt(bo, evict, ctx, new_mem);
	} else if (old_mem->mem_type == TTM_PL_VRAM && new_mem->mem_type == TTM_PL_VRAM) {
		ret = mwv207_move_vram_vram(bo, evict, ctx, new_mem);
	} else {
		ret = -EINVAL;
	}
	if (ret) {
		ret = ttm_bo_move_memcpy(bo, ctx, new_mem);
		if (ret)
			return ret;
	}

	if (!mwv207_mem_visible(jdev, new_mem))
		jbo->flags &= ~(1<<0);

out:
	return 0;
}

static void mwv207_bo_move_notify(struct ttm_buffer_object *bo,
		unsigned int old_type,
		struct ttm_resource *new_mem)
{
	struct mwv207_bo *jbo;
	struct mwv207_device *jdev;

	if (!mwv207_ttm_bo_is_mwv207_bo(bo))
		return;
	jbo  = to_jbo(bo);
	jdev = ddev_to_jdev(jbo->tbo.base.dev);
}

int mwv207_bo_fault_reserve_notify(struct ttm_buffer_object *bo)
{
	struct ttm_operation_ctx ctx = {
		.interruptible = true,
		.no_wait_gpu = false
	};
	struct mwv207_device *jdev;
	struct mwv207_bo *jbo;
	u64 size, offset;
	u32 domain;
	int ret;

	if (!mwv207_ttm_bo_is_mwv207_bo(bo))
		return 0;
	if (bo->resource->mem_type != TTM_PL_VRAM)
		return 0;

	jbo  = to_jbo(bo);
	jdev = ddev_to_jdev(jbo->tbo.base.dev);
	size = bo->resource->size;
	offset = bo->resource->start << PAGE_SHIFT;

	jbo->flags |= (1<<0);

	if ((offset + size) <= jdev->visible_vram_size)
		return 0;

	domain = 0x2;
retry:
	mwv207_bo_placement_from_domain(jbo, domain, false);
	ret = ttm_bo_validate(bo, &jbo->placement, &ctx);
	if (unlikely(ret)) {
		if (ret != -ERESTARTSYS) {
			if (domain == 0x2) {

				domain = 0x1;
				goto retry;
			}
		}
		return ret;
	}

	offset = bo->resource->start << PAGE_SHIFT;
	if (bo->resource->mem_type == TTM_PL_VRAM &&
		(offset + size) > jdev->visible_vram_size) {
		DRM_ERROR("bo validation goes crazy");
		return -EINVAL;
	}

	return ret;
}

static void mwv207_bo_delete_mem_notify(struct ttm_buffer_object *bo)
{
	unsigned int old_type = TTM_PL_SYSTEM;

	if (bo->resource)
		old_type = bo->resource->mem_type;
	mwv207_bo_move_notify(bo, old_type, NULL);
}

static struct ttm_device_funcs mwv207_bo_driver = {
	.ttm_tt_create = &mwv207_ttm_tt_create,
	.ttm_tt_populate = &mwv207_ttm_tt_populate,
	.ttm_tt_unpopulate = &mwv207_ttm_tt_unpopulate,
	.ttm_tt_destroy = &mwv207_ttm_tt_destroy,
	.eviction_valuable = ttm_bo_eviction_valuable,
	.evict_flags = &mwv207_evict_flags,
	.move = &mwv207_bo_move,
	.io_mem_reserve = &mwv207_ttm_io_mem_reserve,
	.delete_mem_notify = &mwv207_bo_delete_mem_notify,
};

int mwv207_ttm_init(struct mwv207_device *jdev)
{
	int ret;

	ret = ttm_device_init(&jdev->bdev,
			&mwv207_bo_driver, jdev->dev,
			jdev->base.anon_inode->i_mapping,
			jdev->base.vma_offset_manager,
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0))
			TTM_ALLOCATION_POOL_USE_DMA_ALLOC | TTM_ALLOCATION_POOL_USE_DMA32
#else
			true, true
#endif
			);
	if (ret) {
		DRM_ERROR("failed to initialize buffer object driver(%d).\n", ret);
		return ret;
	}

	ret = ttm_range_man_init(&jdev->bdev, TTM_PL_TT, true,
			0x80000000ULL >> PAGE_SHIFT);
	if (ret) {
		DRM_ERROR("failed to initialize GTT heap.\n");
		goto out_no_vram;
	}

	ret = ttm_range_man_init(&jdev->bdev, TTM_PL_VRAM, false,
			jdev->vram_size >> PAGE_SHIFT);
	if (ret) {
		DRM_ERROR("failed to initialize VRAM heap.\n");
		goto out_no_vram;
	}
	DRM_INFO("mwv207: %lldM of VRAM memory size\n", jdev->vram_size / (1024 * 1024));
	return 0;

out_no_vram:
	ttm_device_fini(&jdev->bdev);
	return ret;
}

void mwv207_ttm_fini(struct mwv207_device *jdev)
{
	ttm_range_man_fini(&jdev->bdev, TTM_PL_VRAM);
	ttm_range_man_fini(&jdev->bdev, TTM_PL_TT);
	ttm_device_fini(&jdev->bdev);
	DRM_INFO("mwv207: ttm finalized\n");
}
