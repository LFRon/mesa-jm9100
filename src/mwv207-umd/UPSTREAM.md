# `src/mwv207-umd` 的 fork 基线（上游固定与所有权边界）

本文件回答一个问题：**这套驱动到底站在哪个上游版本上、哪些目录算我们的、怎么把 vendor
基线重新取回来对账。** 没有这份记录，任何“和厂商代码比对”的动作都是猜的。

## 1. 上游树与固定点

| 项 | 值 |
|---|---|
| 上游构建宿主 | `ref/oh-mesa/User_source_code/mesa-24.1.2`（自带 `.git`） |
| 上游 HEAD（记录时） | `b7cf4a5 Revert "va: JPEG baseline 拒绝非 8 列对齐的宽度, 交回客户端软解"` |
| **厂商基线提交** | **`854efd8 baseline`** —— 驱动 52 个文件在此首次入库，未做任何我们自己的修改 |
| 树内修复序列（按时间） | `3cb2d35` video-codec 移植 → `6cb20bd` 10-bit HEVC 黑屏 → `cd90d9f` GLES 3.2/robust access/16-bit fmt → `5499360` VRAM cap 单位 + winsys 两处 → `b2ab2c9` 遮挡查询/条件渲染 |
| 迁出提交 | `9466c83`（驱动源码移到 `src/mwv207-umd`，上游树只留符号链接）、`887d37b`（修相对路径） |
| 迁出后修复 | 全部在 `jm9100-oss` 主仓历史里（`git log --oneline main`） |

> 注意：`854efd8` 之后的 5 个提交里，驱动目录同时被“修改”和“新增文件”（video-codec 是一次性
> 整体移植，`git diff --stat 854efd8 b2ab2c9` = 66 文件 / +26294 行）。所以**严格意义上的 vendor
> 原始基线只有 `854efd8` 的 52 个文件**，video-codec 从一开始就是我们搬进来的，不属于 vendor 基线。

## 2. 重新取回 vendor 基线对账

```bash
# 只取驱动目录，不打扰工作树
git -C ref/oh-mesa/User_source_code/mesa-24.1.2 worktree add /tmp/mesa-vendor 854efd8
diff -ru /tmp/mesa-vendor/src/gallium/drivers/mwv207 src/mwv207-umd/drivers/mwv207 | less
diff -ru /tmp/mesa-vendor/src/gallium/winsys/mwv207  src/mwv207-umd/winsys/mwv207  | less
git -C ref/oh-mesa/User_source_code/mesa-24.1.2 worktree remove /tmp/mesa-vendor
```

## 3. 所有权边界

| 目录 | 归属 | 说明 |
|---|---|---|
| `src/mwv207-umd/drivers/mwv207/**`、`src/mwv207-umd/winsys/mwv207/**` | **我们的** | 可自由改；所有改动必须带 `FIX(jm9100-oss)` 标记，登记进 `docs/FIX-LEDGER.md` |
| `src/kernel-6.6/**`（mwv207_*） | **我们的** | 同上 |
| `src/xddx-mwv207/**` | **我们的** | 同上 |
| `ref/oh-mesa/User_source_code/mesa-24.1.2/**` 其余部分 | 上游 Mesa | **只读**；需要改上游才能修的问题（如 loader pci id）必须单独记 FIX 并写清原因 |

## 4. 换上游版本的流程

1. 用 `ref/oh-mesa` 拉新版本，取该版本里 `src/gallium/{drivers,winsys}/mwv207` 作为新 vendor 基线；
2. 与 `854efd8` 的 52 文件做三方比对，把 vendor 自身变化与我们的 FIX 分开；
3. 重放 `docs/FIX-LEDGER.md` 里的登记项（ID 稳定，行号漂移不影响）；
4. 跑 `tools/gate-umd.sh`，全绿才允许进 `src/mwv207-umd`。

## 5. 当前缺口（诚实记录）

- 台账只是**登记**，`FIX-*` 还没逐个拆成独立提交；`tools/fix-ledger.py --check` 只能保证“标记与台账不漂移”。
- 上游 `src/loader` 里还有 1 处我们的 pci id 改动，目前不在 `src/` 下、未纳入台账扫描范围（`SCAN_DIRS`）。
