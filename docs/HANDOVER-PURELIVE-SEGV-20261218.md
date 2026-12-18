# PureLive Linux ARM64 闪退（SIGSEGV）分析移交

> 日期：2026-12-18
> 来源：驱动侧（jm9100-oss）现场只读调查，移交给应用侧继续定位
> 结论先行：**崩溃是纯用户态 SIGSEGV，没有任何内核/GPU 驱动报错证据**；现象集中在
> media_kit_video 的 Linux 原生视频路径（独立 GLES3 渲染线程 + EGLImage 共享纹理 +
> VideoOutput 生命周期）。请应用侧优先排查该路径的并发/生命周期问题。

## 1. 现象与时间线

应用：`/opt/pure_live/pure_live`，5.8.0 build 5152（`version.json` 确认），aarch64。

systemd 用户会话日志中 PureLive 进程以 `status=11/SEGV` 退出的记录：

| 时间 | 进程 / 说明 |
|---|---|
| 12-15 12:11:17 | 崩溃前最后日志 `VideoOutput.Resize 960x544` |
| 12-16 14:28:46 | 崩溃前最后日志 `VideoOutput.Resize 1280x720` |
| 12-17 12:34:52 | 崩溃前 1 秒加载 ffmpeg-kit |
| **12-18 11:36:38** | PID 1538327（08:49 启动）；最后业务日志 11:35:25 `playback-timing ... engine=reused` |
| **12-18 12:20:17** | PID 1794864（12:08 启动）；最后业务日志 12:18:35 `playback-timing` |
| **12-18 12:20:34** | PID 1808451（12:20:23 启动，仅存活约 11 秒）；最后日志 `VideoOutput.Resize 960x540` |

当前运行的 PID 1813174 于 12:23:36 启动，调查时已稳定运行 20 分钟以上。

共同特征：

- 全部是 `Main process exited, code=killed, status=11/SEGV`，由 systemd 记录，无应用级
  Dart 异常/Flutter 错误日志；
- 崩溃前都在播放或刚进入播放（日志中反复出现 `engine=new` / `VideoOutput.Resize` /
  `NativeVideoController: Texture ID ...`）；
- 崩溃前驱动日志（`mwv207 flush` / `mwv207 blit`）正常，没有 `failed to create bo`、
  `GL_OUT_OF_MEMORY` 等错误。

## 2. 排除驱动侧的证据

| 检查 | 结果 |
|---|---|
| 崩溃时刻 `dmesg` | 无 mwv207/GPU 报错、无 TDR、无 OOM、无 kernel segfault 记录 |
| 最近一次 GPU 超时 | 12-18 09:43:38 `mwv207: job from 'Renderer' to 'mwv207_3d0', timed out!`，与任何一次 SEGV 时间都不重合 |
| KMD | `BDC6BEA821729CFACC459B6`；崩溃前后无新内核日志 |
| UMD | payload-63（`oss-63`），`libmwv207_dri.so` md5 `9170bdce7c505803c6ea7eb52bf10e66`，`libmwv207_drv_video.so` md5 `1b56c7aa8dd8a10d026c6bc55317d513` |
| 崩溃前驱动日志 | 仅正常统计行，无错误/失败路径 |

每次启动固定出现一条：

```
Mesa: error: GL_INVALID_OPERATION in glBindTexture(non-gen name)
```

这是应用侧在某个 GL context 中绑定了非本 context 生成（或已删除）的纹理名，不是崩溃的
直接原因，但和下文“跨 context 纹理”线索一致，建议一并检查。

## 3. 为什么之前没有 core 转储

- `core_pattern=core`，`core_uses_pid=1`，进程 cwd 为 `/home/admin`；
- 实际运行进程的 `Max core file size` soft limit 为 **0**（systemd unit 写的是
  `LimitCORE=infinity`，但进程继承到的是 0），所以前几次崩溃没有落盘 core。
- 已对当前运行的 PID 1813174 临时 `prlimit --core=unlimited:unlimited`（仅本次运行，
  未改持久配置）。下一次崩溃应生成 `/home/admin/core.<pid>`。

## 4. 可疑代码路径（media_kit_video Linux，供应用侧核对）

路径前缀：`third_party/media_kit_video/linux/`（本仓库源码，与 `/opt/pure_live/lib/libmedia_kit_video_plugin.so`
对应；`libmedia_kit_video_plugin.so` 在 5.8.0 安装包中）。

1. **GL 渲染线程与对象生命周期**
   - `video_output.cc:541 video_output_notify_render()` 把 lambda 投递到共享
     `GLRenderThread`，lambda 捕获裸 `VideoOutput* self`；
   - `video_output.cc:43 video_output_dispose()` 只置 `self->destroyed = TRUE`，但队列中
     已投递/正在执行的 lambda 仍会访问 `self` 及 `texture_gl`；
   - `video_output_manager.cc:71 video_output_manager_dispose()` 从 hash 表移除后对象
     引用计数归零，若 GL 线程队列里还有该对象的任务，存在 use-after-free 窗口。
2. **TextureGL mailbox 跨线程访问**
   - `texture_gl.cc:380 texture_gl_populate_texture()` 在 Flutter raster 线程读写
     `front_index` / `buffers[]` / `flutter_texture` / `mailbox_state`；
   - `texture_gl.cc:216 texture_gl_check_and_resize()` 与 `texture_gl_render()` 在
     独立 GL 线程重建 3 个 RenderBuffer（销毁/重建 `egl_image`、`texture`、`fbo`、
     `render_sync`）；
   - `texture_gl.cc:139 texture_gl_dispose()` 在平台线程先 `retire_flutter_texture`，
     再 `PostAndWait` 到 GL 线程释放其余资源；与 resize / populate 并发时，
     `resizing` 标志之外缺少对 `buffers[]` 的统一互斥。
3. **Resize / 切换直播间时序**
   - 日志显示崩溃前多次 `VideoOutput.Resize`（960x540 / 960x544 / 1280x720），并在
     `engine=new` 重建 VideoOutput；
   - `media_kit_video_plugin.cc:30` 的 method call 在平台线程执行
     `video_output_manager_create/set_size/dispose`；`video_output.cc:409 video_output_set_size`
     直接改 `width/height`（注释也说明未加锁）。
4. **GLRenderThread 的 PostAndWait**
   - `gl_render_thread.cc:51`：若在 GL 线程内部调用会自等死锁；`Post()` 不检查任务
     是否属于已释放对象。

以上均为代码结构层面的风险点，**尚未用 core/gdb 证实**，请应用侧以实际转储为准。

## 5. 建议应用侧下一步

1. 复现时保留 core：确保启动环境 core limit 非 0（或把崩溃进程 cwd 固定到可写目录），
   崩溃后对 `/home/admin/core.<pid>` 做 `gdb /opt/pure_live/pure_live core.<pid>`
   取 `bt full`、`thread apply all bt`。
2. 若 core 不可用，可用 `gdb -p <pid>` 或 `catch signal SIGSEGV` 启动方式抓取；
   `ptrace_scope=1`，同用户父进程可直接 attach。
3. 复现路径：进入直播间播放 → 切房间/触发 `engine=new` → 调整窗口尺寸（出现
   `VideoOutput.Resize`），观察是否在 media_kit_video 的 GL 线程 / raster 线程崩溃。
4. 临时规避：关闭硬件加速（`enableHardwareAcceleration=false`）或强制软渲染路径，
   验证是否只在独立 GLES3 线程路径出现。
5. 核对 `GL_INVALID_OPERATION in glBindTexture(non-gen name)`：检查 `texture_gl.cc`
   中 `flutter_texture` 的创建/退休/删除是否严格绑定到创建它的 Flutter raster context，
   以及 `drain_retired_textures()` 的时机。

## 6. 现场数据附录

- 当前运行进程：PID 1813174，启动 2026-12-18 12:23:36，cwd `/home/admin`，
  core limit 已临时放开为 unlimited。
- 驱动版本：KMD `BDC6BEA821729CFACC459B6`；UMD payload-63。
- 日志命令：
  - `journalctl --since "2026-12-18 00:00" | grep -E "pure_live.*(SEGV|Main process exited)"`
  - `journalctl _PID=<pid> | grep -v "mwv207 flush\|mwv207 blit"`
  - `echo 666 | sudo -S dmesg -T`
- 驱动侧已做：只读调查、未改任何持久配置；仅对当前 PID 临时放开 core limit。
