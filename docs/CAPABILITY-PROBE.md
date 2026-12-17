# MWV207 / JM9100 硬件能力矩阵（实测）

本文只写**测出来的**，不写厂商文档或驱动声明的。测法：`tests/hwcap`（抬 cap → 跑用例 →
校验像素/回读），驱动版本 `payload-63`（KMD srcversion `258733717D337A0A5728C14`、
`MAX_RENDER_TARGETS` 已由 4 抬到 8）。测点：`DISPLAY=:0`，沙箱
`LD_LIBRARY_PATH=/tmp/mwv207-sim LIBGL_DRIVERS_PATH=/tmp/mwv207-sim MESA_LOADER_DRIVER_OVERRIDE=mwv207`。

## 1. 基本信息

| 项 | 实测值 |
|---|---|
| GL 版本 | `4.0 (Core Profile) Mesa 24.1.2 (git-b7cf4a5085)` |
| Renderer | `MWV207 (JingjiaMicro Corporation)` |
| GLSL 前端上限 | **4.00**（compute 只能用 `#version 310 es`） |

## 2. 上限（`glGetIntegerv`）

| 项目 | 值 | 备注 |
|---|---:|---|
| MAX_FRAMEBUFFER_LAYERS | 8192 | 声明值，实际见下 |
| MAX_ARRAY_TEXTURE_LAYERS | 8192 | |
| MAX_DRAW_BUFFERS | **8** | 原 cap 报 4，实测 8 可用 |
| MAX_COLOR_ATTACHMENTS | **8** | 同上 |
| MAX_SAMPLES | 4 | |
| MAX_TEXTURE_SIZE | 8192 | |
| MAX_3D_TEXTURE_SIZE | 8192 | |
| MAX_CUBE_MAP_TEXTURE_SIZE | 8192 | |
| MAX_RENDERBUFFER_SIZE | 8192 | |
| MAX_VERTEX_ATTRIBS | 16 | |
| MAX_PATCH_VERTICES | 32 | |
| MAX_TESS_GEN_LEVEL | 64 | |
| MAX_SHADER_STORAGE_BUFFER_BINDINGS | 4 | |
| MAX_UNIFORM_BUFFER_BINDINGS | 90 | |
| MAX_COMPUTE_WORK_GROUP_INVOCATIONS | 1024 | |
| MAX_DUAL_SOURCE_DRAW_BUFFERS | 1 | **声明 1，实测不可用**（见 §3） |
| MAX_SHADER_STORAGE_BLOCK_SIZE | 65536（64 KB） | |

## 3. 逐项实测

| 能力 | 结果 | 细节 |
|---|---|---|
| 8 路 MRT（独立 RT） | **可用** | RT0..RT7 颜色全对；每路独立 blend（`GL_CONSTANT_ALPHA`）也正确 ⇒ `0x5258+(n-1)` 路径 OK |
| 分层渲染（`gl_Layer`） | **可用，≤194 层** | 每层一个全屏三角形、读中心像素；196 层起 GPU 挂死（靠 TDR 恢复） |
| 分层 → 销毁 | **≥128 层崩溃** | 120 层干净；128 层 SIGSEGV —— 销毁路径的层数上限低于渲染上限，这是待修的真 bug |
| 分层 N≥512 | 降级 | 驱动打印每层一条 `reloc NNNN type : ...`，命令流按层线性增长 |
| MSAA 2×/4× | 可用 | FBO complete，渲染结果正确 |
| 曲面细分（tessellation） | 可用 | 中心像素符合期望 |
| compute + SSBO | 可用（受限） | 必须 `#version 310 es`；SSBO 读写正确 |
| 双源混合 `GL_SRC1_COLOR` | **不可用** | 输出 (0,0,0)，应为绿 ⇒ cap 撒谎，应在驱动里降为 0 |
| 大纹理 2048/4096/8192 | 可用 | 创建 + FBO 渲染 + 回读均正确 |
| Viewport array（GL 4.1） | **未实现** | `MAX_VIEWPORTS` 查询直接 `GL_INVALID_ENUM`；厂商寄存器里存在 `0x039C0`/`0x1E800-0x1E940` 的数组视口定义，驱动一处未用 ⇒ 疑似实现缺口，待探针验证 |

## 4. 已知缺失（4.1/4.2 强制项）

- `GL_ARB_shader_precision`（4.1 强制）
- `GL_ARB_texture_compression_bptc`（4.2 强制）

其余 4.0 相关 ARB 扩展（draw_buffers_blend / sample_shading / texture_gather /
texture_cube_map_array / gpu_shader5 / transform_feedback3 / shader_subroutine /
seamless_cube_map / texture_query_lod / texture_storage / tessellation_shader /
explicit_attrib_location / sampler_objects / texture_rg / draw_indirect）全部具备。

## 5. 复现

```bash
gcc -O1 -DGL_GLEXT_PROTOTYPES -o tests/hwcap/hwcap tests/hwcap/hwcap.c -lGL -lX11
env LD_LIBRARY_PATH=/tmp/mwv207-sim LIBGL_DRIVERS_PATH=/tmp/mwv207-sim \
    MESA_LOADER_DRIVER_OVERRIDE=mwv207 stdbuf -oL tests/hwcap/hwcap layers
bash tools/gate-umd.sh          # 一条命令跑门槛（台账/接线/编译/能力回归）
```
