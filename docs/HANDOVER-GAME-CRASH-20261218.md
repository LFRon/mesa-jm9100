# 游戏崩溃（Xash3D/cstrike）根因与修复 — 2026-12-18

## 现象
CS1.6(Xash3D FWGS, `-ref gles2`) 跑 40s 左右，桌面 Xorg 与游戏一起 SIGBUS 崩：
`Crash: signal 11 ... at (nil)`，栈 `st_setup_current<...>(st_atom_array.cpp:344)`；
同时 `mem_info_vram_used` 从 287MB 线性涨到 2043MB(满)，dmesg 出现
`mwv207: failed to create bo, size: 0x100000, domain: 0x1`，TTM `Buffer eviction failed`。

## 根因（三点叠加）
1. **提交时无条件强迁 VRAM**：`src/kernel-6.6/mwv207_submit.c` 的
   `mwv207_submit_validate()` 对每个 BO `mwv207_bo_placement_from_domain(jbo, 0x2=VRAM, 0)`。
   而 GL 栈整场持有 `pipe_resource`（`[RDEST]`=0 次回落，`[LIVEDBG]` 显示 kref≥7），
   被迁入的显存永不释放 → 45MB/s 涨满。
2. **换页回迁写错域**：`src/kernel-6.6/mwv207_gem.c mwv207_gem_force_gtt()` 名字是
   "force gtt"，实现却用 `0x2`(=VRAM)，页换不出时再把 BO 塞回 VRAM 必然失败 →
   `VM_FAULT_SIGBUS` 打死进程（这解释了栈顶在 `st_setup_current` 取回已失效 BO 指针）。
3. **DMA 水位门槛按请求大小**：`mwv207_dma_pages_short()` 用 `free < need + margin`，
   本机 ZONE_DMA 很小，4MB/8MB 单块分配永远 -ENOMEM（顺带解释了放大 uploader 时
   每秒数万次 `failed to create bo, size: 0x800000` 直至空指针崩）。

## 修复（commit 419d826）
- submit.c：新增 `submit_vram_pct`(默认 90)。CPU_ACCESS 且 `used+size > vram*90%`
  时保留 GTT；非 CPU 访问 BO 仍优先 VRAM（blit 需要 CPU 直访）。
- gem.c：`force_gtt` 的 `0x2` → `0x4`(TT)。
- ttm.c：dma gate 仅在 zone 低于低水位时拒绝（`gfp_retry_mayfail` 已保证有界重试）。
- UMD resource.c：`PIPE_USAGE_STREAM|DYNAMIC` 的 buffer 打 `MWV207_FLAG_REUSE`；
  winsys `pb_cache` 预算 32MB。

## 验证
| 版本 | VRAM | GTT | 存活 | crash |
|---|---|---|---|---|
| 未修 | 287→2043MB(40s) | — | ✗ | SIGBUS |
| KMD1288236+payload-67 | 149–253MB 稳定 | 15MB/s→1734MB | 120s ✓ | 0 |
| **AF08FB2D+payload-70(当前)** | 201→294MB 稳定 | 35MB/s→1733MB | 120s ✓ | 0 |

当前生效：KMD `srcversion=AF08FB2D2AC8B25DED7B3B0`（参数 submit_vram_pct=90、
gtt_spill_mb=1200、dma_gate=Y）；UMD `payload-70`（`/usr/local/lib/mwv207-oss/`）。

## 遗留（未解决）
GTT 仍以 ~35MB/s 增长到 1.8GB 硬上限（与 uploader 尺寸 1/4/8MB 无关），到顶后
出现分配失败但游戏不再崩溃。说明还有一条"每帧新建 BO、从不释放"的路径：
`[RESCALL]` 显示 1MB `bind=0x70 usage=0x3`（uploader 掩码）与 1MB
`bind=0x60010 usage=0x1 flags=0x1000`(PIPE_USAGE_STREAM) 两类高频分配，
但 uploader 尺寸放大后总量不变 ⇒ 泄漏源可能是 Xash3D 的 glBufferData/glTexImage2D
每帧新建对象，或 state tracker 的 VBO 换出未走 destroy。下一步建议：
1. 用 `MWV207_BO_TRACE=1` 打开 `[BOTRACE]` 并按 `return_address` 聚合调用方；
2. 抓 `nvtop`/`mem_info_gtt_used` 曲线确认线性后，对 `st_buffer` 与
   `cso_context` 的 vertex buffer 生命周期做断点核对。

复测脚本：`/tmp/gt3.sh`（120s 采样 VRAM/GTT + 进程存活 + crash 计数）。

## 追查记录（第二轮，2026-12-18 18:35–18:50）

### 重要更正：水位门槛是"自伤"，已彻底关闭（commit 25a91d6）
`/proc/zoneinfo`：本机 **ZONE_DMA free=0、ZONE_DMA32 free=0**（内存全在 Normal 区），
low watermark DMA=1571 页。所以 `mwv207_dma_pages_short()` 任何
`free < need + margin` / `free < margin` 形式都恒真 ⇒ **TT 分配永久失败**：
实测每秒数千次 `mwv207: failed to create bo, size: 0x100000, domain: 0x1`，
`mem_info_gtt_used` 恒 0，游戏完全不渲染(GTT 曲线 0 不是"没泄漏"，是"没分配")。
→ 该函数改为 `return false`（仅保留诊断），防自旋真正靠 `mwv207_ttm.c:220`
`ctx->gfp_retry_mayfail = true`。**已 stage，需重启生效**。
前一版"GTT 35MB/s 涨到 1.8GB"是在这个门槛尚未杀死分配时的测量，仍有效但需重测。

### 泄漏对象已锁定：1MB 上传环缓冲（u_upload）
`MWV207_BO_TRACE=1` 跑 25s 的统计：
- `[RESCALL]` 84512 次，**全部**是 `size=1048576 usage=0x3(STREAM) bind=0x70 flags=0x10`，
  caller_off 唯一值 -790376（调用点唯一）。bind=0x70=VERTEX|INDEX|CONSTANT、
  flags=0x10=SINGLE_THREAD_USE ⇒ 就是 `u_upload_create_default()` 的环缓冲
  （`mwv207_context.c:76`）。
- 同窗口 `[BOTRACE] gem`=145、`destroy`=9、`close`=9 ⇒ 建 84512 次、销毁 ~0
  （实际只有落到 gem_create 的 ~1% 是新建 GEM，其余被 pb_cache/slab 吸收）。
- 结论：环缓冲引用（pipe_resource refcount）在命令流/transfer 侧有 ~1% 未释放，
  折算 ~35MB/s 线性涨。

### 下一步（重启后按序做）
1. `sudo reboot` → 确认 `cat /sys/module/mwv207/srcversion` 与 staged .ko 一致；
2. 先跑 `/tmp/gt3.sh` 确认 GTT 能正常增长且游戏渲染（证明门槛已解除）；
3. 再跑 `MWV207_BO_TRACE=1` 版 `/tmp/gt4.sh`，用 `[BOTRACE] gem/destroy` 计数
   定位未释放引用来自 CS(`mwv207_drm_cs.c` add_bo/destroy) 还是 transfer
   (`mwv207_transfer_map` 的 staging)——嫌疑：驱动从不调用 `u_upload_unmap()`
   （Mesa 24.1.2 `u_upload_mgr.h:91` 仍有该 API），以及 CS 侧 ref 配对。

## 结论（第三轮，2026-12-18 18:50–18:58，重启到 ED8425CF7C9C62466EE00B6 后）

**"GTT 泄漏"不存在，是坏门槛造成的假象。** 门槛关闭后：

| 场景 | VRAM | GTT | 结果 |
|---|---|---|---|
| 游戏 150s（`tools/test-game-load.sh 150`） | 278–283MB 全程平稳 | 531→1105MB 后**连续 130s 一条直线** | fails=0 crash=0 |
| 三轮"跑 30s→退出→静置 5s"基线 | 227→270MB 后稳定 | **377→378→378→378MB，零累积** | 无泄漏 |

- 之前的 "GTT 35MB/s 线性涨" 全部来自 `mwv207_dma_pages_short()` 恒真导致的
  **分配失败→重试→再造 BO** 的重试风暴，而非引用泄漏。门槛一关，曲线立刻平。
- 游戏运行期的 1.0–1.7GB GTT 是该负载的**工作集**（含 1MB 上传环 + 管线），
  进程退出后回落到固定基线（~378MB，其中大部分是 Xorg）。

交付状态（均已生效）：KMD `ED8425CF7C9C62466EE00B6`（submit_vram_pct=90、
gtt_spill_mb=1200、dma_gate 已失效化）+ UMD payload-70。
回归脚本：`tools/test-game-load.sh [秒数] [--trace]`（随仓库保存，重启不丢）。
