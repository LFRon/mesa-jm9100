# `tests/hwcap` — 硬件能力探针

一个不依赖任何测试框架的 GL 探针，用来回答“这块卡到底能做什么”，而不是“驱动声明了什么”。
所有结论都是**实测**：抬 cap → 跑用例 → 校验像素 / 查 dmesg。

## 子命令

| 子命令 | 作用 |
|---|---|
| `limits` | 打印 GL 版本、渲染器、全部相关 `GL_MAX_*` 上限 |
| `layers` | 分层渲染扫层数（每层一个全屏三角形，读中心像素），输出 PASS/FAIL |
| `layersN N` | 只测 N 层 |
| `layers_draw N` | 每层单独一次 draw call + uniform 写 `gl_Layer` |
| `mrt N` | N 路 MRT，每路期望色不同，校验全部附件 |
| `msaa N` | N 样本 FBO 完整性 + 渲染 |
| `tess` | 细分着色器可用性 |
| `compute` | compute shader + SSBO 读写（注意：Mesa 前端只接受 `#version 310 es`） |
| `dualsrc` | `GL_SRC1_COLOR` 双源混合 |
| `texsize N` | 维度 N 的纹理创建 + FBO 渲染 + 回读 |

## 编译与运行

```bash
gcc -O1 -DGL_GLEXT_PROTOTYPES -o tests/hwcap/hwcap tests/hwcap/hwcap.c -lGL -lX11

# 走沙箱，不碰已安装驱动
env LD_LIBRARY_PATH=/tmp/mwv207-sim LIBGL_DRIVERS_PATH=/tmp/mwv207-sim \
    MESA_LOADER_DRIVER_OVERRIDE=mwv207 stdbuf -oL tests/hwcap/hwcap layers
```

**必须 `stdbuf -oL`**：不加行缓冲时，`timeout` 杀掉的运行会把输出全丢掉，看起来像“卡死无输出”。

## 实测结论（2026-12，载荷 61）

- GL 4.0 core；`MAX_FRAMEBUFFER_LAYERS=8192`、`MAX_DRAW_BUFFERS=COLOR_ATTACHMENTS=8`、`MAX_SAMPLES=4`、纹理上限 8192
- 分层渲染：渲染 ≤194 层，**销毁路径 ≥128 层会 SIGSEGV**（120 层干净）
- 8 路 MRT 全路颜色正确（含每路独立 blend）；`PIPE_CAP_MAX_RENDER_TARGETS` 已由 4 抬到 8
- `dualsrc` 实测不可用（`GL_SRC1_COLOR` 输出全黑），尽管 cap 报 1
- 分层 N≥512 时驱动打 `reloc NNNN type : ...`（每层一条重定位），属已知限制

完整矩阵见 `docs/CAPABILITY-PROBE.md`（另见 `reports/` 下的历史结论）。
