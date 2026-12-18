/*
* Copyright (c) 2020 ChangSha JingJiaMicro Electronics Co., Ltd.
* All rights reserved.
*
* Author:
*      shanjinkui <shanjinkui@jingjiamicro.com>
*
* Permission is hereby granted, free of charge, to any person obtaining a
* copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation
* the rights to use, copy, modify, merge, publish, distribute, sublicense,
* and/or sell copies of the Software, and to permit persons to whom the
* Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice (including the next
* paragraph) shall be included in all copies or substantial portions of the
* Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
* IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
* ChangSha JingJiaMicro Electronics Co., Ltd. AND/OR ITS SUPPLIERS BE LIABLE
* FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
* OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/
#include "util/u_inlines.h"
#include "util/u_process.h"
#include <string.h>
#include <stdlib.h>
#include "util/u_memory.h"
#include "util/u_transfer.h"
#include "util/format/u_format.h"
#include "util/os_time.h"
#include "util/u_debug.h"
#include "drm-uapi/drm_fourcc.h"

#include "mwv207_cmd.h"
#include "mwv207_context.h"
#include "mwv207_screen.h"
/* TEMP-DEBUG: 1MB 上传缓冲存活/引用计数直方图 */
#define MWV207_DBG_MAX 65536
static struct pipe_resource *mwv207_dbg_live[MWV207_DBG_MAX];
static unsigned mwv207_dbg_live_n;
static void mwv207_dbg_live_add(struct pipe_resource *r)
{
   if (mwv207_dbg_live_n < MWV207_DBG_MAX)
      mwv207_dbg_live[mwv207_dbg_live_n++] = r;
   if ((mwv207_dbg_live_n % 200) == 0) {
      unsigned h[8] = {0};
      for (unsigned i = 0; i < mwv207_dbg_live_n; i++) {
         unsigned c = mwv207_dbg_live[i]->reference.count;
         h[c < 8 ? c : 7]++;
      }
      fprintf(stderr, "[LIVEDBG] n=%u rc1=%u rc2=%u rc3=%u rc4=%u rc5=%u rc6=%u rc7p=%u\n",
              mwv207_dbg_live_n, h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
   }
}
#include "mwv207_blit.h"

/* 上传暂存等待上限: GPU 正常时 blit 在 1 ms 量级结束, 100 ms 足够;
 * 超时说明 GPU 已卡死, 此时新建一份暂存比把进程挂住好。 */
#define MWV207_STAGING_REUSE_TIMEOUT_NS  (100ull * 1000000ull)
#define MWV207_STAGING_RETIRE_TIMEOUT_NS (2000ull * 1000000ull)
/* 暂存缓存预算: 环里最多留这么多字节的上传暂存 */
#define MWV207_STAGING_CACHE_BUDGET      (96ull * 1024ull * 1024ull)

/* C2（零拷贝异步翻转移植）: 会被 DRI3/Present 直接翻转的 scanout 缓冲若走
 * "平铺 + 线性影子"，UMD 每帧要把整帧平铺内容拷进线性影子
 * （mwv207_flush_resource -> mwv207_copy_image），这就是 present 固定
 * 0.4–2.7 ms 的来源。大窗口/全屏才值得省这次拷贝；小窗口保留平铺以维持
 * 渲染带宽（PE 写平铺 ~38 GB/s vs 线性 ~6.7 GB/s）。
 * 阈值按缓冲像素数；MWV207_SCANOUT_LINEAR_MIN=0 可整体关掉此分流做 A/B。 */
#define MWV207_SCANOUT_LINEAR_MIN_DEFAULT (1280u * 720u)

static bool mwv207_tile_supported_format(enum pipe_format format)
{
   if (util_format_get_blocksize(format) > 8)
      return false;

   if (util_format_is_compressed(format))
      return false;

   /* FIX(jm9100-oss): the 16-bit normalized formats must stay LINEAR.
    * mwv207_transfer_map()/unmap() move texel data through a linear staging
    * resource and copy it into the tiled resource with a 2D blit
    * (mwv207_blit_resource_box()).  For these formats the blit does not
    * preserve the texel layout (the sampled result loses the red channel and
    * the read-back comes back byte-swapped), while the untranslated CPU path
    * used for LINEAR resources is exact.  16-bit normalized formats are rare
    * enough that giving up super-tiling for them is the safe trade. */
   switch (format) {
   case PIPE_FORMAT_R16_UNORM:
   case PIPE_FORMAT_R16_SNORM:
   case PIPE_FORMAT_R16G16_UNORM:
   case PIPE_FORMAT_R16G16_SNORM:
   case PIPE_FORMAT_R16G16B16A16_UNORM:
   case PIPE_FORMAT_R16G16B16A16_SNORM:
      return false;
   default:
      break;
   }

   return true;
}

static enum pipe_error
mwv207_can_tile(struct mwv207_resource *res)
{

   const bool enable_scanout_tile = debug_get_bool_option("MWV207_SCANOUT_TILE", true);

   if (!mwv207_tile_supported_format(res->base.format))
      return PIPE_ERROR_BAD_INPUT;

   if (res->base.bind & PIPE_BIND_LINEAR)
      return PIPE_ERROR_BAD_INPUT;

   if (res->base.bind & PIPE_BIND_SCANOUT) {
      /* 构造/合成进程（Xorg）的扫描出缓冲保持线性。
       * 它每个 frame 会对同一张 1080p 图提交很多批绘制，若走"平铺 + 线性影子"，
       * 每批 flush 都要把整张图拷进影子（实测把桌面整体拖慢一倍）；而窗口客户端
       * 的缓冲每帧只提交一两次，平铺带来的带宽收益远大于一次影子拷贝。 */
      static int is_server = -1;
      if (is_server < 0) {
         const char *name = util_get_process_name();
         is_server = (name && strstr(name, "Xorg")) ? 1 : 0;
      }
      /* C2: 大尺寸客户端 scanout 缓冲强制线性，跳过"平铺 + 线性影子"整帧拷贝。
       * 这类缓冲会被 DRI3/Present 直接翻转，线性化后 get_handle 直接导出本体，
       * KMS/WIN0 拿到的就是渲染缓冲本身，无需影子。小窗口保留平铺（平铺渲染
       * 带宽收益 > 一次影子拷贝）。MWV207_SCANOUT_LINEAR_MIN=0 可关闭做 A/B。 */
      const int64_t linear_min = debug_get_num_option("MWV207_SCANOUT_LINEAR_MIN",
                                                       MWV207_SCANOUT_LINEAR_MIN_DEFAULT);
      if (linear_min > 0 && !is_server &&
          (uint64_t)res->base.width0 * (uint64_t)res->base.height0 >= (uint64_t)linear_min &&
          res->base.array_size == 1 &&
          res->base.depth0 == 1 &&
          res->base.last_level == 0)
         return PIPE_ERROR_BAD_INPUT;  /* 强制线性 */

      if (enable_scanout_tile && !is_server &&
          res->base.array_size == 1 &&
          res->base.depth0 == 1 &&
          res->base.last_level == 0)
         return PIPE_OK;
      else
         return PIPE_ERROR_BAD_INPUT;
   }

   return PIPE_OK;
}

static enum pipe_error
mwv207_get_tile_info(struct mwv207_screen *screen,
                     struct mwv207_resource *res,
                     uint32_t size)
{
   enum pipe_error result = PIPE_OK;
   uint32_t tile_size = 0;
   struct mwv207_tile_info *tile = &res->ts;

   tile->clear_values[0] = 0x0;
   tile->clear_values[1] = 0x0;

   if (CACHE_MODE == 0x1)
      tile->layer_offset = align((res->level_infos[0].size >> 9) / res->base.array_size, 64);
   else
      tile->layer_offset = align((res->level_infos[0].size >> 8) / res->base.array_size, 64);

   tile_size = tile->layer_offset * res->base.array_size * res->base.depth0;

   tile->bo = screen->ws->bo_create(screen->ws, tile_size,
      MWV207_DOMAIN_VRAM, MWV207_FLAG_CPU_ACCESS);

   /* FIX(jm9100-oss): 平铺元数据 BO 也可能分配失败; 原来紧接着就
    * bo_map(tile->bo) 解引用 bo->logical, 同样是段错误来源。失败时
    * 返回错误, 让 mwv207_set_miptree 把资源降级成线性模式。*/
   if (!tile->bo)
      return PIPE_ERROR_OUT_OF_MEMORY;

   void *dst = screen->ws->bo_map(screen->ws, tile->bo);
   memset((void *)dst, (uint8_t)0, tile_size);
   screen->ws->bo_unmap(screen->ws, tile->bo);

   tile->compressed_format = mwv207_get_compressed_format(res->base.format);
   tile->compressed = (tile->compressed_format != -1);
   tile->enable = false;
   res->linear_output = false;

   if (res->base.depth0 > 1 || res->base.array_size > 1 || res->base.last_level != 0)
      tile->compressed = false;

   return result;
}

static bool
mwv207_screen_can_create_resource(struct pipe_screen *pscreen,
                                  const struct pipe_resource *templ)
{
   if (templ->nr_samples > 4)
      return false;

   return true;
}

static void
mwv207_set_miptree(struct mwv207_screen *screen,
                   struct mwv207_resource *res,
                   struct winsys_handle *whandle)
{
   uint32_t totalBytes = 0;
   uint32_t width, height, depth;
   uint32_t align_w = 64, align_h = 64, align_size = 256;

   if (whandle == NULL) {
      if (res->base.usage == PIPE_USAGE_STAGING)
         res->mode = MWV207_LINEAR;
      else if (mwv207_can_tile(res) == PIPE_OK)
         res->mode = MWV207_SUPERTILED;
      else
         res->mode = MWV207_LINEAR;
   } else {
      if (whandle->modifier == DRM_FORMAT_MOD_VIVANTE_SUPER_TILED)
         res->mode = MWV207_SUPERTILED;
      else
         res->mode = MWV207_LINEAR;
   }

   /* 临时诊断: MWV207_RES_DEBUG=1 打印每个资源的最终 tiling 决策。
    * 用途: 区分 pbuffer / 窗口后备 / FBO 纹理各自是线性还是平铺 (填充率差 4x)。*/
   if (debug_get_bool_option("MWV207_RES_DEBUG", false))
      _debug_printf("mwv207 res: %ux%u fmt=%s bind=0x%x usage=0x%x handle=%d mod=0x%llx mode=%s\n",
                    res->base.width0, res->base.height0,
                    util_format_short_name(res->base.format),
                    res->base.bind, res->base.usage, whandle ? 1 : 0,
                    (unsigned long long)(whandle ? whandle->modifier : 0),
                    res->mode == MWV207_SUPERTILED ? "tiled" : "linear");

   if (util_format_is_compressed(res->base.format)) {
      align_w = (util_format_is_etc(res->base.format) || util_format_is_s3tc(res->base.format)) ? 16 : 1;
      align_h = align_size = 1;
   }

   mwv207_get_sample_info(res->base.nr_samples, &res->sample_info.xscale,
      &res->sample_info.yscale, &res->sample_info.nr_samples);

   if (res->sample_info.nr_samples > 1)
      res->sample_info.is_msaa = true;

   for (uint32_t i = 0; i <= res->base.last_level; i++) {
      struct mwv207_level_info *level = &res->level_infos[i];

      width  = u_minify(res->base.width0, i);
      height = u_minify(res->base.height0, i);
      depth  = util_num_layers(&res->base, i);

      level->width = width;
      level->height = height;
      level->depth = depth;

      if (whandle) {
         level->alloced_width = ALIGN_NP2(width * res->sample_info.xscale, 1);
         level->alloced_height = ALIGN_NP2(height * res->sample_info.yscale, 1);
         level->stride = whandle->stride;
         level->offset = whandle->offset + totalBytes;
      } else {
         level->alloced_width = ALIGN_NP2(width * res->sample_info.xscale, align_w);
         level->alloced_height = ALIGN_NP2(height * res->sample_info.yscale, align_h);
         level->stride = util_format_get_stride(res->base.format, level->alloced_width);
         level->offset = totalBytes;
      }

      level->layer_size = level->stride * util_format_get_nblocksy(res->base.format, level->alloced_height);
      level->layer_size = align(level->layer_size, align_size);

      level->size = level->layer_size * depth;
      level->size = align(level->size, 0x1000);
      totalBytes += level->size;

   }

   res->offset = 0;
   res->size = totalBytes;
   if (whandle)
      res->size += whandle->offset;

   if (res->mode != MWV207_LINEAR) {
      if (mwv207_get_tile_info(screen, res, 0) != PIPE_OK) {
         /* 平铺元数据 BO 分配不到: 降级为线性, 不把 tiling 打开。 */
         res->mode = MWV207_LINEAR;
         res->ts.bo = NULL;
         res->ts.enable = false;
      }
   }

   mwv207_get_image_info(res);

   res->rg = NULL;
   res->ba = NULL;

   if ((util_format_get_blocksize(res->base.format) == 16) &&
       !util_format_is_compressed(res->base.format))
      res->res_128_bit = true;
   else
      res->res_128_bit = false;

   res->linear = NULL;

   if ((res->base.bind & PIPE_BIND_SCANOUT) && (res->mode == MWV207_SUPERTILED)) {
      struct pipe_resource templ = res->base;
      templ.usage |= PIPE_USAGE_STAGING;
      templ.bind |= PIPE_BIND_LINEAR;
      res->linear = screen->base.resource_create(&screen->base, &templ);
      /* 新影子内容是未定义的，先标记为脏，第一帧就会同步一次。 */
      res->sync_needed = true;
   }
}

static void
mwv207_resource_destroy(struct pipe_screen *pscreen, struct pipe_resource *pres)
{
   struct mwv207_screen *screen = mwv207_screen(pscreen);
   struct mwv207_resource *res = mwv207_resource(pres);

   util_range_destroy(&res->valid_buffer_range);

   if (pres->width0 >= 1048576 && getenv("MWV207_BO_TRACE"))
      fprintf(stderr, "[RDEST] size=%u\n", pres->width0);

   screen->ws->bo_reference(screen->ws, &res->bo, NULL);

   if (pres->target != PIPE_BUFFER) {
      if (res->ts.bo)
         screen->ws->bo_reference(screen->ws, &(res->ts.bo), NULL);

      if (res->rg)
         pscreen->resource_destroy(pscreen, res->rg);

      if (res->ba)
         pscreen->resource_destroy(pscreen, res->ba);

      if (res->linear)
         pscreen->resource_destroy(pscreen, res->linear);
   }

   FREE(res);
}

static struct pipe_resource *
resource_create(struct pipe_screen *pscreen,
                const struct pipe_resource *templ,
                struct winsys_handle *whandle,
                unsigned external_usage)
{
   struct mwv207_screen *screen = mwv207_screen(pscreen);
   struct mwv207_resource *res = CALLOC_STRUCT(mwv207_resource);
   enum mwv207_bo_flag flag = MWV207_FLAG_CPU_ACCESS;
   enum mwv207_bo_domain domain = MWV207_DOMAIN_VRAM;

   res->base = *templ;
   res->mode = MWV207_LINEAR;

   pipe_reference_init(&res->base.reference, 1);
   res->base.screen = pscreen;

   if (templ->target == PIPE_BUFFER)
      res->size = templ->width0;
   else
      mwv207_set_miptree(screen, res, whandle);

   if (templ->width0 >= 1048576 && getenv("MWV207_BO_TRACE"))
      fprintf(stderr, "[RESCALL] size=%u usage=%#x bind=%#x flags=%#x caller_off=%td\n",
              templ->width0, templ->usage, templ->bind, templ->flags,
              (char *)__builtin_return_address(0) - (char *)resource_create);

   if ((res->base.flags & (PIPE_RESOURCE_FLAG_DRV_PRIV<<0)) || res->mode != MWV207_LINEAR)
      flag = MWV207_FLAG_NO_CPU_ACCESS;

   if (res->base.flags & (PIPE_RESOURCE_FLAG_DRV_PRIV<<1))
      flag |= MWV207_FLAG_SUBALLOC;

   if (res->base.flags & (PIPE_RESOURCE_FLAG_DRV_PRIV<<2))
      flag |= MWV207_FLAG_REUSE;

   if (res->base.bind & PIPE_BIND_SHARED)
      flag = MWV207_FLAG_2D_ACCESS;

   /* FIX(jm9100-oss): 上传/流式缓冲必须允许 pb_cache 复用。u_upload_create_default()
    * 默认用 1MB 的 PIPE_USAGE_STREAM buffer, 每次 u_upload_flush 都会丢掉旧块再要新块;
    * 不给 MWV207_FLAG_REUSE 时每次都新建一块 1MB GEM, GPU 未退场期间大量 1MB BO
    * 同时在场(实测 3000 次/秒), GTT 先被吃满, 随后经 gtt_spill_mb 溢进 VRAM,
    * 最终 VRAM 2GB 全满 -> 分配全部失败 -> 游戏卡死、Xorg 被拖崩。*/
   if (res->base.target == PIPE_BUFFER &&
       (res->base.usage & (PIPE_USAGE_STREAM | PIPE_USAGE_DYNAMIC)))
      flag |= MWV207_FLAG_REUSE;

   /* DRV_PRIV<<3: 回读暂存请求放在 VRAM。BLT 引擎 tiled->linear 写 VRAM 约
    * 12 GB/s, 写 GTT(系统内存) 只有 ~27 MB/s 量级(小 box 甚至固定 1.5 ms 级),
    * 所以回读暂存必须先落 VRAM, 再由 DMA 引擎搬到 GTT 给 CPU 读。 */
   if (res->base.flags & (PIPE_RESOURCE_FLAG_DRV_PRIV<<3))
      domain = MWV207_DOMAIN_VRAM;
   else if (res->base.usage & PIPE_USAGE_STAGING)
      domain = MWV207_DOMAIN_GTT;

   /* 顶点/索引/常量等 buffer 放在 VRAM 时, CPU 侧走 write-combined 映射:
    * 实测 4 MB 写 2.0 GB/s、读 0.18 GB/s, 而 GTT(系统内存)是 cached 映射,
    * 同一台机器上写 11.7 GB/s、读 13.0 GB/s。glBufferSubData/glMapBufferRange
    * 频繁的 buffer 因此改放 GTT。MWV207_BUFFER_VRAM=1 可退回旧行为做 A/B。*/
   if (res->base.target == PIPE_BUFFER &&
       !debug_get_bool_option("MWV207_BUFFER_VRAM", false))
      domain = MWV207_DOMAIN_GTT;

   if (whandle)
      res->bo = screen->ws->bo_from_handle(screen->ws, whandle, res->size);
   else
      res->bo = screen->ws->bo_create(screen->ws, res->size, domain, flag);

   /* FIX(jm9100-oss): BO 创建失败绝不能返回一个 bo==NULL 的 resource。
    * 原来这里直接 return &res->base, 上层拿到后第一次 bo_map(ctx->ws,
    * res->bo) 会 deref bo->logical, 直接段错误 —— 表现就是应用只打一行
    * "failed to create bo" 然后窗口无声消失(用户反馈的 PureLive 卡死)。
    * 对照 vendor 22.3.7 的写法: 释放并报告失败, 让 Mesa 走常规 error path。
    * (from_handle 路径的 BO 归 winsys export table 所有, 此处无需释放 BO。)*/
   if (res->bo && res->size >= 1048576 && getenv("MWV207_BO_TRACE"))
      mwv207_dbg_live_add(&res->base);

   if (!res->bo) {
      if (res->linear)
         pscreen->resource_destroy(pscreen, res->linear);
      FREE(res);
      return NULL;
   }

   return &res->base;
}

static struct pipe_resource *
mwv207_resource_create(struct pipe_screen *pscreen, const struct pipe_resource *templ)
{
   return resource_create(pscreen, templ, NULL, 0);
}

static struct pipe_resource *
mwv207_resource_from_handle(struct pipe_screen *pscreen,
                            const struct pipe_resource *templ,
                            struct winsys_handle *whandle,
                            unsigned usage)
{
   return resource_create(pscreen, templ, whandle, usage);
}

static bool
mwv207_resource_get_handle(struct pipe_screen *pscreen,
                           struct pipe_context *context,
                           struct pipe_resource *tex,
                           struct winsys_handle *whandle,
                           unsigned usage)
{
   struct mwv207_screen *screen = mwv207_screen(pscreen);
   struct mwv207_resource *res = mwv207_resource(tex);
   bool ret;

   if (whandle->type == WINSYS_HANDLE_TYPE_SHMID)
      return false;

   if (res->base.target != PIPE_BUFFER)
      whandle->stride = res->level_infos[0].stride;

   if (res->linear)
      return pscreen->resource_get_handle(pscreen, context, res->linear, whandle, usage);
   else
      ret = (screen->ws->bo_get_handle(screen->ws, res->bo, whandle) == 0);

   if (ret) {
      if (res->mode == MWV207_SUPERTILED && !res->linear)
         whandle->modifier = DRM_FORMAT_MOD_VIVANTE_SUPER_TILED;
      else
         whandle->modifier = DRM_FORMAT_MOD_LINEAR;
   }

   return ret;
}

static void
mwv207_flush_resource(struct pipe_context *pctx,
                      struct pipe_resource *resource)
{
   struct mwv207_context *ctx = mwv207_context(pctx);
   struct mwv207_resource *res = (struct mwv207_resource *)resource;

   if (res->ts.enable && !res->linear)
      mwv207_disable_tile(ctx , res);

   if (res->linear && (res->need_decompress || res->sync_needed)) {
      struct mwv207_level_info pLevel = res->level_infos[0];
      struct mwv207_resource *linear = mwv207_resource(res->linear);
      struct mwv207_region_info info;
      info.src = res;
      info.dst = linear;

      info.src_info.first_level = 0;
      info.src_info.first_layer = 0;
      info.src_info.layer_count = 1;

      info.dst_info.first_level = 0;
      info.dst_info.first_layer = 0;
      info.dst_info.layer_count = 1;

      info.src_box.x = 0;
      info.src_box.y = 0;
      info.src_box.z = 0;
      info.src_box.width  = pLevel.width;
      info.src_box.height = pLevel.height;
      info.src_box.depth  = 1;
      info.dst_box = info.src_box;
      info.flip_y = false;

      info.src_format = res->base.format;
      info.dst_format = linear->base.format;

      mwv207_copy_image(ctx, info);

      res->need_decompress = false;
      if (res->linear)
         res->sync_needed = false;
   }
}

/* 等 GPU 结束对 resource 的使用, 但只等到 timeout_ns。返回 true 表示已完成。
 * GPU 卡死时无限等待会把调用的客户端进程一起挂住 (实测 Xorg 卡在 D 状态),
 * 所以上传暂存复用这类内部路径一律走有界等待、超时走回退。 */
static bool
mwv207_wait_resource_timeout(struct pipe_context *pctx,
                             struct pipe_resource *resource,
                             int64_t timeout_ns)
{
   struct mwv207_context *ctx = mwv207_context(pctx);
   struct mwv207_resource *res = (struct mwv207_resource *)resource;

   mwv207_submit(ctx, NULL, true);
   return ctx->ws->bo_wait(ctx->ws, res->bo, timeout_ns);
}

void
mwv207_wait_resource(struct pipe_context *pctx,
                     struct pipe_resource *resource)
{
   mwv207_wait_resource_timeout(pctx, resource, OS_TIMEOUT_INFINITE);
}

/* ===== 小块回读快速路径 =====
 * 实测(见 docs/HANDOFF-READBACK.md §11.28 与 reports/READBACK-PATH-20261113.md):
 * 硬件做平铺->线性永远按整面算, 800x600 读 1 像素也要 1.5 ms。而小块回读
 * 只需要把 box 覆盖到的几个 4x4 微瓦片拷出来, CPU 完全可以自己反平铺。
 *
 * 256x256 RGBA8 (stride=1024, SUPERTILED) 实测布局, 65536 个 4 字节字全部
 * 与逐像素参考唯一匹配:
 *   off(x,y) = 16384*((y>>6)*(stride/256) + (x>>6))     // 64x64 像素块, 行优先
 *            + 4096*(((x>>5)&1) + 2*((y>>5)&1))         // 64->32 二分
 *            + 1024*(((x>>4)&1) + 2*((y>>4)&1))         // 32->16
 *            +  256*(((x>>3)&1) + 2*((y>>3)&1))         // 16->8
 *            +   64*(((x>>2)&1) + 2*((y>>2)&1))         // 8->4 (4x4 微瓦片)
 *            +    4*((y&3)*4 + (x&3));                  // 微瓦片内行优先
 * 即 64->32->16->8->4 的递归 2x2 四叉树; 64x64 块按行优先铺满整面, 每块行
 * 跨 stride*64 字节。只对 blocksize==4 的格式成立, 其它格式继续走 GPU。
 *
 * 正确性前提: 读之前像素内存里必须是真实数据。fast-clear 只把 clear 值记在
 * TS 里, 此时像素内存是旧内容, 所以 ts.enable 时先调 mwv207_disable_tile()
 * 让硬件把 clear 值落盘 (代价是整面 self-copy, 但远小于 GPU 整面 untile),
 * 再按普通平铺数据读。正常渲染之后 ts.enable 为 false, 直接读。
 */
#define MWV207_READBACK_FAST_MAX_PIXELS (64u * 64u)

static void
mwv207_readback_fast_copy(uint8_t *dst, const uint8_t *bo, uint32_t bo_stride,
                          const struct pipe_box *box)
{
   const unsigned dst_stride = box->width * 4;
   const uint32_t block_cols = bo_stride >> 8;

   for (unsigned row = 0; row < box->height; row++) {
      const unsigned y = box->y + row;
      uint8_t *d = dst + (size_t)row * dst_stride;
      const uint8_t *row_base = bo
         + 16384u * ((y >> 6) * block_cols)
         + 4096u * 2 * ((y >> 5) & 1) + 1024u * 2 * ((y >> 4) & 1)
         + 256u * 2 * ((y >> 3) & 1) + 64u * 2 * ((y >> 2) & 1)
         + 16u * (y & 3);
      unsigned x = box->x, end = box->x + box->width;

      while (x < end) {
         const uint8_t *t = row_base
            + 16384u * (x >> 6)
            + 4096u * ((x >> 5) & 1) + 1024u * ((x >> 4) & 1)
            + 256u * ((x >> 3) & 1) + 64u * ((x >> 2) & 1)
            + 4u * (x & 3);
         const unsigned n = MIN2(4u - (x & 3), end - x);

         memcpy(d, t, n * 4);
         d += n * 4;
         x += n;
      }
   }
}

static bool
mwv207_transfer_map_fast(struct pipe_context *pctx, struct mwv207_resource *res,
                         unsigned level, const struct pipe_box *box,
                         unsigned usage, struct mwv207_transfer *trans,
                         void **out_ptr)
{
   struct mwv207_context *ctx = mwv207_context(pctx);
   static int enabled = -1;
   struct mwv207_level_info *lvl;
   const uint8_t *bo;
   uint8_t *buf;
   size_t bytes;

   if (enabled < 0)
      enabled = debug_get_bool_option("MWV207_READBACK_FAST", true);
   if (!enabled)
      return false;

   if (!(usage & PIPE_MAP_READ) || (usage & PIPE_MAP_WRITE) ||
       (usage & PIPE_MAP_UNSYNCHRONIZED))
      return false;
   /* 带线性影子(scanout)的资源有平铺<->线性双向同步状态, 不在这条路上赌 */
   if (res->mode != MWV207_SUPERTILED || res->linear || res->need_decompress ||
       res->sync_needed)
      return false;
   /* fast-clear 只把 clear 值记在 TS 里, 像素内存是旧内容。这里先让硬件把
    * clear 值落盘 (整面 self-copy, 800x600 实测 130-400 us), 再按普通平铺
    * 数据读; 否则只能退回 GPU 的整面 tiled->linear 转换 (1.5 ms 级)。
    * 与 mwv207_flush_resource() 对 ts.enable 的处理一致。 */
   if (res->ts.enable) {
      mwv207_disable_tile(mwv207_context(pctx), res);
      mwv207_wait_resource(pctx, &res->base);
   }
   if (res->base.target != PIPE_TEXTURE_2D ||
       res->base.array_size != 1 || res->base.depth0 != 1 ||
       res->sample_info.is_msaa || res->res_128_bit)
      return false;
   if (level != 0 || box->z != 0 || box->depth != 1 ||
       box->x < 0 || box->y < 0 || box->width <= 0 || box->height <= 0)
      return false;
   if (util_format_get_blocksize(res->base.format) != 4)
      return false;
   if ((uint64_t)box->width * box->height > MWV207_READBACK_FAST_MAX_PIXELS)
      return false;

   lvl = &res->level_infos[level];
   /* 布局前提: 64 像素对齐的非压缩平铺, stride 必是 256 的倍数 */
   if (lvl->stride < 256 || (lvl->stride & 255) ||
       (unsigned)box->x + box->width > lvl->alloced_width ||
       (unsigned)box->y + box->height > lvl->alloced_height)
      return false;

   bo = ctx->ws->bo_map(ctx->ws, res->bo);
   if (!bo)
      return false;

   bytes = (size_t)box->width * box->height * 4;
   buf = malloc(bytes);
   if (!buf)
      return false;

   mwv207_readback_fast_copy(buf, bo + res->offset + lvl->offset,
                             lvl->stride, box);

   trans->fast_buf = buf;
   trans->base.stride = box->width * 4;
   trans->base.layer_stride = bytes;
   *out_ptr = buf;
   return true;
}

/* FIX(jm9100-oss): bo_map 失败(NULL)时统一释放 transfer 并返回 NULL。
 * 2026-12-18 13:12 的 Xorg SIGSEGV 就是因为这里没判空: VRAM/DMA 分配失败后
 * bo_map 返回 NULL, 代码继续做 (uint8_t *)NULL + offset, 随后 util_copy_box
 * (u_surface.c:77) 解引用 -> 崩在 mwv207_dri.so 偏移 0x62c7e4。
 * 干净地返回 NULL 时 Mesa 会走 GL_OUT_OF_MEMORY / glamor 软件 pixmap 降级。 */
static void *
mwv207_transfer_map_fail(struct mwv207_context *ctx, struct mwv207_transfer *trans)
{
   if (trans->staging_res)
      pipe_resource_reference(&trans->staging_res, NULL);
   if (trans->fast_buf) {
      free(trans->fast_buf);
      trans->fast_buf = NULL;
   }
   pipe_resource_reference(&trans->base.resource, NULL);
   slab_free(&ctx->transfer_pool, trans);
   return NULL;
}

static void *
mwv207_transfer_map(struct pipe_context *pctx,
                    struct pipe_resource *pres,
                    unsigned level,
                    unsigned usage,
                    const struct pipe_box *box,
                    struct pipe_transfer **transfer)
{
   struct mwv207_context *ctx = mwv207_context(pctx);
   struct mwv207_resource *res = mwv207_resource(pres);

   void *ptr;
   struct mwv207_transfer *trans = slab_alloc(&ctx->transfer_pool);

   if (!trans)
      return NULL;

   memset(trans, 0, sizeof(*trans));
   pipe_resource_reference(&trans->base.resource, pres);

   trans->base.resource = pres;
   trans->base.level = level;
   trans->base.usage = usage;
   trans->base.box = *box;

   if (pres->target == PIPE_BUFFER) {
      /* FIX(jm9100-oss): P6 —— 缓冲区写入（glBufferSubData / 映射写）必须
       * 等 GPU 吃完该 BO。WebRender 每帧往 UBO 里写大量"每 draw 的变换矩阵"，
       * 如果上一批命令还在流水线里，CPU 的新写入会让在途 draw 用上新矩阵，
       * 表现为某一批图元被缩放/平移到别处（Firefox 标签栏出现"微缩 chrome"）。
       * 只在纯写时等待：读路径本身已有 valid_buffer_range 判断。 */
      /* FIX(jm9100-oss): N19 —— PERSISTENT/UNSYNCHRONIZED 的写映射由调用者自己
       * 负责顺序：Mesa 的常量/顶点上传用的是 1 MB 环形缓冲，每次 map 的区间都不同
       * （实测 box.x 每次递增 24 B），环形推进本身避免了与在途 GPU 读写冲突。
       * 此前这里按 valid_buffer_range 相交就强制提交 + 无限等待，导致
       * client-array 形态每 draw 2 次 ioctl、26–44 µs/draw（VBO 形态只要 0.5 µs）。
       * 非 PERSISTENT 的普通写（glBufferSubData / WebRender UBO）仍保留等待，
       * 那是 P6 修过的场景，不能回退。 */
      /* MWV207_BUFWAIT_ALL=1: 回退到 N19 之前的"任何映射写前都等待"行为。
       * 仅用于 A/B 定位 WebRender 常量环回绕造成的画错（正常保持默认）。 */
      static int bufwait_all = -1;
      if (bufwait_all < 0)
         bufwait_all = debug_get_bool_option("MWV207_BUFWAIT_ALL", false);
      bool cpu_managed = !bufwait_all &&
         (usage & (PIPE_MAP_PERSISTENT | PIPE_MAP_UNSYNCHRONIZED)) != 0;
      if (!cpu_managed) {
         if (usage & PIPE_MAP_WRITE)
            mwv207_wait_resource(pctx, pres);
         if ((usage & PIPE_MAP_READ) ||
              util_ranges_intersect(&res->valid_buffer_range,
                                    box->x,box->x + box->width))
            mwv207_wait_resource(pctx, pres);
      }

      ptr = ctx->ws->bo_map(ctx->ws, res->bo);
      if (!ptr)
         return mwv207_transfer_map_fail(ctx, trans);

      trans->base.stride = 0;
      trans->base.layer_stride = 0;
      ptr = ((uint8_t *)ptr) + res->offset + util_format_get_stride(pres->format, box->x);
   } else {
      if (!(usage & PIPE_MAP_UNSYNCHRONIZED))
         mwv207_wait_resource(pctx, pres);

      if (res->mode == MWV207_SUPERTILED) {
         void *fast_ptr;

         if (mwv207_transfer_map_fast(pctx, res, level, box, usage, trans,
                                      &fast_ptr)) {
            *transfer = &trans->base;
            return fast_ptr;
         }
      }

      if (res->mode != MWV207_LINEAR) {
         struct pipe_resource templ = *pres;
         templ.usage |= PIPE_USAGE_STAGING;
         templ.bind |= PIPE_BIND_LINEAR;
         static int readback_vram = -1;
         if (readback_vram < 0)
            readback_vram = debug_get_bool_option("MWV207_READBACK_VRAM", true);
         /* 写路径(上传暂存)必须留在 GTT: CPU 侧写 GTT 是 cached 的 11.7 GB/s,
          * 写 VRAM 只有 2 GB/s。只有读回需要 VRAM 暂存。 */
         const bool vram_staging = readback_vram &&
            (usage & PIPE_MAP_READ) && !(usage & PIPE_MAP_WRITE);
         if (vram_staging)
            templ.flags |= (PIPE_RESOURCE_FLAG_DRV_PRIV<<3);
         /* 复用上一轮 retire 环里尺寸相同的 staging: 每次重新 create 会让
          * 内核为整张纹理大小重新分配/填充页, 实测 2048x2048 纹理每次上传
          * 固定花 13-20 ms。复用前先等它上一次 blit 读完。 */
         struct pipe_resource *cached = NULL;
         static int reuse_staging = -1;
         if (reuse_staging < 0)
            reuse_staging = debug_get_bool_option("MWV207_STAGING_REUSE", true);
         if (reuse_staging) {
            for (unsigned i = 0; i < ARRAY_SIZE(ctx->retired_staging); i++) {
               struct pipe_resource *cur = ctx->retired_staging[i];

               if (!cur || cur->width0 != templ.width0 || cur->height0 != templ.height0 ||
                   cur->depth0 != templ.depth0 || cur->array_size != templ.array_size ||
                   cur->last_level != templ.last_level || cur->format != templ.format ||
                   (vram_staging && cur->flags != templ.flags))
                  continue;
               ctx->retired_staging[i] = NULL;
               /* 注意 winsys 的 bo_wait 返回 bool: true 表示已完成 */
               if (!mwv207_wait_resource_timeout(pctx, cur,
                     MWV207_STAGING_REUSE_TIMEOUT_NS)) {
                  /* GPU 迟迟不结束: 把这份暂存放回原槽位, 本次新建一份 */
                  ctx->retired_staging[i] = cur;
                  debug_printf("mwv207: 暂存复用等待超时, 改为新建\n");
                  break;
               }
               cached = cur;
               break;
            }
         }
         static int readback_debug = -1;
         if (readback_debug < 0)
            readback_debug = debug_get_bool_option("MWV207_READBACK_DEBUG", false);
         int64_t rd_t0 = readback_debug ? os_time_get_nano() : 0;

         trans->staging_res = cached ? cached :
            pctx->screen->resource_create(pctx->screen, &templ);
         if (!trans->staging_res && vram_staging) {
            /* VRAM 分配失败时退回 GTT 暂存, 保证回读仍然可用(会慢一些)。 */
            templ.flags &= ~(PIPE_RESOURCE_FLAG_DRV_PRIV<<3);
            trans->staging_res = pctx->screen->resource_create(pctx->screen, &templ);
         }

         if (!trans->staging_res)
            /* FIX(jm9100-oss): 这里原来裸 return NULL —— trans 已 slab_alloc、
             * 且已 pipe_resource_reference(&trans->base.resource, pres)（673-677 行），
             * 直接返回会泄漏 transfer 结构与对 pres 的强引用，那张纹理的显存因此
             * 永远回收不了。VRAM 耗尽时这条分支每次失败漏一次，越漏越紧 -->
             * 必须走统一清理。 */
            return mwv207_transfer_map_fail(ctx, trans);

         struct mwv207_resource *staging_res = mwv207_resource(trans->staging_res);

         if (usage & PIPE_MAP_READ) {
            int64_t rd_t1 = readback_debug ? os_time_get_nano() : 0;
            mwv207_blit_resource_box(pctx, &staging_res->base, pres, level, box);
            int64_t rd_t2 = readback_debug ? os_time_get_nano() : 0;
            mwv207_wait_resource(pctx, &staging_res->base);
            if (readback_debug)
               _debug_printf("mwv207 readback: box=%ux%u vram=%d create=%.1fus blit=%.1fus wait=%.1fus\n",
                             box->width, box->height, (int)vram_staging,
                             (rd_t1 - rd_t0) / 1000.0, (rd_t2 - rd_t1) / 1000.0,
                             (os_time_get_nano() - rd_t2) / 1000.0);
         }

         trans->base.stride = staging_res->level_infos[level].stride;
         trans->base.layer_stride = staging_res->level_infos[level].layer_size;

         ptr = ctx->ws->bo_map(ctx->ws, staging_res->bo);
         if (!ptr)
            return mwv207_transfer_map_fail(ctx, trans);
         ptr = ((uint8_t *)ptr) + staging_res->offset +
               staging_res->level_infos[level].offset +
               util_format_get_stride(staging_res->base.format, box->x) +
               util_format_get_nblocksy(pres->format, box->y) * trans->base.stride +
               box->z * trans->base.layer_stride;

      } else {

         if (res->res_128_bit)
            mwv207_merge_128bit(pctx, pres);

         trans->base.stride = res->level_infos[level].stride;
         trans->base.layer_stride = res->level_infos[level].layer_size;

         ptr = ctx->ws->bo_map(ctx->ws, res->bo);
         if (!ptr)
            return mwv207_transfer_map_fail(ctx, trans);
         ptr = ((uint8_t *)ptr) + res->offset +
               res->level_infos[level].offset +
               util_format_get_stride(pres->format, box->x) +
               util_format_get_nblocksy(pres->format, box->y) * trans->base.stride +
               box->z * trans->base.layer_stride;
      }

      /* 小块直接映射 VRAM 暂存读(CPU 读 WC 约 0.18 GB/s), 大块走 DMA 到 GTT
       * (CPU 读 cached 约 13 GB/s, DMA 约 2.5 GB/s)。实测 100x100 直读 0.56 ms,
       * 走 DMA 1.28 ms; 800x600 整面直读 10.8 ms, 走 DMA 1.84 ms。
       * 交叉点约 64 KB。 */
      const unsigned box_bytes = util_format_get_stride(res->base.format, box->width) * box->height;
      static int readback_nodma = -1;
      if (readback_nodma < 0)
         readback_nodma = debug_get_bool_option("MWV207_READBACK_NODMA", false);
      if (!readback_nodma && (usage & PIPE_MAP_READ) && !(usage & PIPE_MAP_WRITE) &&
          box_bytes >= (64u << 10)) {
         struct pipe_resource templ = *pres;
         templ.usage |= PIPE_USAGE_STAGING;
         templ.bind |= PIPE_BIND_LINEAR;
         templ.flags |= (PIPE_RESOURCE_FLAG_DRV_PRIV<<2);

         /* 实验开关: 把 DMA 目标放到 VRAM(物理连续、不走 GTT 页表), 用来
          * 量化 GTT 物理页碎片对拷贝速率的影响。CPU 读 VRAM 是 WC(0.18
          * GB/s), 所以只适合量 DMA 时间, 不是可用的默认路径。 */
         static int rb_pdma_vram = -1;
         if (rb_pdma_vram < 0)
            rb_pdma_vram = debug_get_bool_option("MWV207_READBACK_PDMA_VRAM", false);
         if (rb_pdma_vram)
            templ.flags |= (PIPE_RESOURCE_FLAG_DRV_PRIV<<3);

         /* 回读缓冲同样复用 retire 环里的同尺寸条目。实测（4 MB、
          * 1024x1024 RGBA8）复用只快 5-8% —— 这段路主要卡在本机内存读
          * 带宽（约 2 GB/s）和 DMA 引擎（约 2.5 GB/s）上，不是分配开销；
          * 复用留着是为了避免每次 4-16 MB 的 BO 分配与页操作。
          * 见 reports/READBACK-PATH-20261113.md。 */
         static int rb_reuse = -1;
         if (rb_reuse < 0)
            rb_reuse = debug_get_bool_option("MWV207_READBACK_REUSE", true);
         struct pipe_resource *rb_cached = NULL;
         if (rb_reuse && !rb_pdma_vram) {
            for (unsigned i = 0; i < ARRAY_SIZE(ctx->retired_staging); i++) {
               struct pipe_resource *cur = ctx->retired_staging[i];

               if (!cur || cur->width0 != templ.width0 || cur->height0 != templ.height0 ||
                   cur->depth0 != templ.depth0 || cur->array_size != templ.array_size ||
                   cur->last_level != templ.last_level || cur->format != templ.format)
                  continue;
               ctx->retired_staging[i] = NULL;
               if (!mwv207_wait_resource_timeout(pctx, cur,
                     MWV207_STAGING_REUSE_TIMEOUT_NS)) {
                  ctx->retired_staging[i] = cur;
                  break;
               }
               rb_cached = cur;
               break;
            }
         }
         struct pipe_resource *pdma = rb_cached ? rb_cached :
            pctx->screen->resource_create(pctx->screen, &templ);
         struct mwv207_resource *dma = mwv207_resource(pdma);

         if (trans->staging_res) {
            mwv207_dma(ctx, trans->staging_res, pdma, level, box);
            pipe_resource_reference(&trans->staging_res, NULL);
            trans->staging_res = pdma;
         } else {
            mwv207_dma(ctx, pres, pdma, level, box);
            trans->staging_res = pdma;
         }

         static int rb_debug = -1;
         if (rb_debug < 0)
            rb_debug = debug_get_bool_option("MWV207_READBACK_DEBUG", false);
         int64_t dd_t0 = 0, dd_t1 = 0;
         if (rb_debug) dd_t0 = os_time_get_nano();
         mwv207_wait_resource(pctx, pdma);
         if (rb_debug) {
            dd_t1 = os_time_get_nano();
            _debug_printf("mwv207 readback dma: box=%ux%u bytes=%u wait=%.1fus\n",
                          box->width, box->height, box_bytes, (dd_t1 - dd_t0) / 1000.0);
         }

         ptr = ctx->ws->bo_map(ctx->ws, dma->bo);
         if (!ptr)
            return mwv207_transfer_map_fail(ctx, trans);
         ptr = ((uint8_t *)ptr) + dma->offset +
               dma->level_infos[level].offset +
               util_format_get_stride(dma->base.format, box->x) +
               util_format_get_nblocksy(pres->format, box->y) * trans->base.stride +
               box->z * trans->base.layer_stride;

         /* Mesa 的 readpixels_memcpy() 只在 dstStride == staging stride 时
          * 走一次大 memcpy，否则退化成逐行拷贝（800x600 是 600 次小 memcpy）。
          * 这里预先压紧到 box 宽度对应的连续布局，让上层能命中快路径。
          * 一次读+写 1.92 MB 约 230 us，比 600 次逐行拷贝便宜。 */
         {
            const unsigned row_bytes = util_format_get_stride(dma->base.format, box->width);
            if (trans->base.stride > row_bytes && box->height > 1 &&
                (size_t)row_bytes * box->height >= (256u << 10)) {
               uint8_t *packed = malloc((size_t)row_bytes * box->height);
               if (packed) {
                  const uint8_t *srow = ptr;
                  uint8_t *drow = packed;
                  for (unsigned y = 0; y < box->height; y++) {
                     memcpy(drow, srow, row_bytes);
                     srow += trans->base.stride;
                     drow += row_bytes;
                  }
                  free(trans->fast_buf);
                  trans->fast_buf = packed;
                  ptr = packed;
                  trans->base.stride = row_bytes;
                  trans->base.layer_stride = (unsigned)row_bytes * box->height;
               }
            }
         }
      }
   }

   *transfer = &trans->base;
   return ptr;
}

/* 暂存缓存占用的近似字节数 (只用于预算控制)。 */
static uint64_t
mwv207_staging_bytes(const struct pipe_resource *res)
{
   if (!res)
      return 0;
   return (uint64_t)res->width0 * res->height0 * res->depth0 * res->array_size *
          util_format_get_blocksize(res->format) * (res->last_level + 1);
}

/* 上传暂存的延迟释放: 把 staging 资源挂到上下文的小环里, 环满时才等待最老的
 * 一个。这样 GPU 侧 blit 读它的数据不会被下一次上传覆盖 (见 context.h 注释),
 * 同时 transfer_map() 可以复用同尺寸的一份, 省掉每次 4-16 MB 的 BO 分配。
 * 环里的总量有预算上限, 避免大纹理把显存/系统内存全占满。 */
void
mwv207_retire_staging(struct pipe_context *pctx, struct pipe_resource *resource)
{
   struct mwv207_context *ctx = mwv207_context(pctx);
   struct pipe_resource **slot = &ctx->retired_staging[ctx->retired_staging_next];
   uint64_t total = mwv207_staging_bytes(resource);

   for (unsigned i = 0; i < ARRAY_SIZE(ctx->retired_staging); i++)
      total += mwv207_staging_bytes(ctx->retired_staging[i]);

   if (total > MWV207_STAGING_CACHE_BUDGET) {
      /* 超预算: 不再缓存这份暂存, 等 GPU 读完直接释放 */
      mwv207_wait_resource_timeout(pctx, resource, MWV207_STAGING_RETIRE_TIMEOUT_NS);
      pipe_resource_reference(&resource, NULL);
      return;
   }

   if (*slot) {
      if (!mwv207_wait_resource_timeout(pctx, *slot,
            MWV207_STAGING_RETIRE_TIMEOUT_NS))
         debug_printf("mwv207: 暂存延迟释放等待超时, 直接替换\n");
      pipe_resource_reference(slot, NULL);
   }
   *slot = resource;
   ctx->retired_staging_next =
      (ctx->retired_staging_next + 1) % ARRAY_SIZE(ctx->retired_staging);
}

static void
mwv207_transfer_unmap(struct pipe_context *pctx, struct pipe_transfer *ptrans)
{
   struct mwv207_context *ctx = mwv207_context(pctx);
   struct mwv207_resource *res = mwv207_resource(ptrans->resource);
   struct mwv207_transfer *trans = (struct mwv207_transfer *)ptrans;

   if (trans->fast_buf) {
      free(trans->fast_buf);
      trans->fast_buf = NULL;
      /* FIX(jm9100-oss): 这个早退分支原来从不释放 trans->staging_res。
       * 回读 DMA 路径(pdma)在 packing 时设置了 fast_buf, unmap 走这里
       * 只 free(fast_buf) 就 return, pdma 的 pipe_resource 引用泄漏 ——
       * 每次 >=256KB 的 glReadPixels 泄漏一个 7.6MB GTT BO。BO-live 探针
       * 实测 [6MB..8MB) create=548 destroy=366 live=182 ≈ 1.38GB, 正是
       * GTT 冲到 1.74GB 触发 direct reclaim 自旋的来源。
       * 这里补上 bo_unmap + 归还 retire 环(供 rb_cached 复用), 与非
       * fast_buf 分支一致。 */
      if (trans->staging_res) {
         struct mwv207_resource *sres = mwv207_resource(trans->staging_res);
         ctx->ws->bo_unmap(ctx->ws, sres->bo);
         if (trans->staging_res->flags & (PIPE_RESOURCE_FLAG_DRV_PRIV<<2)) {
            struct pipe_resource *keep = NULL;
            pipe_resource_reference(&keep, &sres->base);
            mwv207_retire_staging(pctx, keep);
         }
         pipe_resource_reference(&trans->staging_res, NULL);
      }
      pipe_resource_reference(&trans->base.resource, NULL);
      slab_free(&ctx->transfer_pool, ptrans);
      return;
   }

   if (trans->staging_res) {
      struct mwv207_resource *staging_res = mwv207_resource(trans->staging_res);

      ctx->ws->bo_unmap(ctx->ws, staging_res->bo);

      if (trans->base.usage & PIPE_MAP_WRITE) {
         struct pipe_resource *keep = NULL;

         mwv207_blit_resource_box(pctx, &res->base, &staging_res->base,
            ptrans->level, &ptrans->box);

         /* 把 staging 的引用转交到"延迟释放"环: 立刻 ignore 会让 pb_cache 把
          * 同一块内存交给下一次上传, 而 GPU 还在读它做本次 blit —— 这正是
          * Firefox chrome 字形/图标被撕裂的原因。 */
         pipe_resource_reference(&keep, &staging_res->base);
         mwv207_retire_staging(pctx, keep);
      }

      pipe_resource_reference(&trans->staging_res, NULL);
   } else {
      ctx->ws->bo_unmap(ctx->ws, res->bo);
      res->src_dirty = true;
   }

   if (res->base.target == PIPE_BUFFER)
      util_range_add(&res->base, &res->valid_buffer_range,
                     ptrans->box.x, ptrans->box.x + ptrans->box.width);

   if (res->linear)
      pctx->flush_resource(pctx, trans->base.resource);

   pipe_resource_reference(&trans->base.resource, NULL);

   slab_free(&ctx->transfer_pool, ptrans);
}

static void
mwv207_flush_region(struct pipe_context *pctx,
                    struct pipe_transfer *ptrans,
                    const struct pipe_box *box)
{
   struct mwv207_resource *res = mwv207_resource(ptrans->resource);

   if (ptrans->resource->target == PIPE_BUFFER)
      util_range_add(&res->base,
                     &res->valid_buffer_range,
                     ptrans->box.x + box->x,
                     ptrans->box.x + box->x + box->width);
}

void
mwv207_context_resource_init(struct pipe_context *pctx)
{
   pctx->buffer_map   = mwv207_transfer_map;
   pctx->buffer_unmap = mwv207_transfer_unmap;
   pctx->texture_map   = mwv207_transfer_map;
   pctx->texture_unmap = mwv207_transfer_unmap;
   pctx->flush_resource = mwv207_flush_resource;
   pctx->transfer_flush_region = mwv207_flush_region;
}

/* Firefox 的 DMABUF_SURFACE_EXPORT / WEBRENDER_COMPOSITOR 在两个进程之间
 * 传递 dmabuf: 一个进程导出, 另一个进程导入。Mesa 的 EGL 导入校验会调用
 * pipe_screen::is_dmabuf_modifier_supported 判断 us 支持的 modifier,
 * 驱动不实现时它返回 0 个 plane, EGL 直接失败(BAD_MATCH)。
 * 这里把导出用的两个 modifier 明确声明为可导入, 让 dmabuf 往返闭合。 */
static bool
mwv207_screen_is_dmabuf_modifier_supported(struct pipe_screen *pscreen,
                                           uint64_t modifier,
                                           enum pipe_format format,
                                           bool *external_only)
{
   if (external_only)
      *external_only = util_format_is_yuv(format);

   switch (modifier) {
   case DRM_FORMAT_MOD_LINEAR:
      return !util_format_is_compressed(format);
   case DRM_FORMAT_MOD_VIVANTE_SUPER_TILED:
      return mwv207_tile_supported_format(format);
   default:
      return false;
   }
}

static unsigned
mwv207_screen_get_dmabuf_modifier_planes(struct pipe_screen *pscreen,
                                         uint64_t modifier,
                                         enum pipe_format format)
{
   /* 我们的平铺/线性资源都是单 plane(打包格式), YUV 由导入方按 plane 数描述 */
   return util_format_get_num_planes(format);
}

static const uint64_t supported_modifiers[] = {
   DRM_FORMAT_MOD_LINEAR,
   DRM_FORMAT_MOD_VIVANTE_SUPER_TILED,
};

static void
mwv207_screen_query_dmabuf_modifiers(struct pipe_screen *pscreen,
                                     enum pipe_format format, int max,
                                     uint64_t *modifiers,
                                     unsigned int *external_only, int *count)
{
   int i, num_modifiers = 0;

   if (max > ARRAY_SIZE(supported_modifiers))
      max = ARRAY_SIZE(supported_modifiers);

   if (!max) {
      modifiers = NULL;
      max = ARRAY_SIZE(supported_modifiers);
   }

   if (util_format_is_yuv(format) || !mwv207_tile_supported_format(format))
      max = 1;

   for (i = 0; num_modifiers < max; i++) {
      if (modifiers)
         modifiers[num_modifiers] = supported_modifiers[i];

      if (external_only)
         external_only[num_modifiers] = util_format_is_yuv(format) ? 1 : 0;

      num_modifiers++;
   }

   *count = num_modifiers;
}

static struct pipe_resource *
mwv207_resource_create_modifiers(struct pipe_screen *pscreen,
                                 const struct pipe_resource *templat,
                                 const uint64_t *modifiers, int count)
{
   uint64_t modifier = DRM_FORMAT_MOD_INVALID;
   struct pipe_resource templ = *templat;
   int i;

   for (i = 0; i < count; ++i) {
      if (modifiers[i] != DRM_FORMAT_MOD_INVALID)
         modifier = modifiers[i];

      if (modifier == DRM_FORMAT_MOD_VIVANTE_SUPER_TILED)
         break;
   }

   if (modifier == DRM_FORMAT_MOD_INVALID)
      return NULL;

   assert(modifier == DRM_FORMAT_MOD_LINEAR ||
          modifier == DRM_FORMAT_MOD_VIVANTE_SUPER_TILED);

   if (modifier == DRM_FORMAT_MOD_LINEAR)
      templ.bind |= PIPE_BIND_LINEAR;

   return resource_create(pscreen, &templ, NULL, 0);
}

void
mwv207_screen_resource_init(struct pipe_screen *pscreen)
{
   pscreen->can_create_resource = mwv207_screen_can_create_resource;
   pscreen->resource_create  = mwv207_resource_create;
   pscreen->resource_destroy = mwv207_resource_destroy;

   pscreen->resource_get_handle  = mwv207_resource_get_handle;
   pscreen->resource_from_handle = mwv207_resource_from_handle;

   pscreen->query_dmabuf_modifiers = mwv207_screen_query_dmabuf_modifiers;
   pscreen->is_dmabuf_modifier_supported = mwv207_screen_is_dmabuf_modifier_supported;
   pscreen->get_dmabuf_modifier_planes = mwv207_screen_get_dmabuf_modifier_planes;
   pscreen->resource_create_with_modifiers = mwv207_resource_create_modifiers;
}

