# shader-arena 回归

复现 mwv207 \"着色器二进制 arena 溢出 -> SIGBUS\"（Xorg glamor 链接着色器时整机桌面崩溃）。

同一个 program 反复改变 blend/blend color/采样器状态，驱动会为每个不同组合烘焙一个新变体，
不断往该 shader_state 的 arena BO 里追加机器码。

- 旧驱动：写前不检查越界，变体撑满后 memcpy 越过 BO 映射 -> SIGBUS（本机实测第 16384 次绘制时崩）
- 修后（nir/mwv207_compiler.c 的 mwv207_shader_arena_reserve）：写前预留、按 2 倍扩容并拷回旧内容，
  显存紧张时退 GTT，两者都失败则跳过本次写入而不崩

用法（沙箱驱动，不碰已安装驱动）：

    gcc -O1 -o arena_stress tests/shader-arena/arena_stress.c -lGL -lX11
    env DISPLAY=:0 LD_LIBRARY_PATH=/tmp/mwv207-sim LIBGL_DRIVERS_PATH=/tmp/mwv207-sim \
        MESA_LOADER_DRIVER_OVERRIDE=mwv207 ./arena_stress 30000

期望输出最后一行为 `DONE 30000 次绘制未崩溃`。
