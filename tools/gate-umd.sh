#!/bin/bash
# UMD/KMD 侧 gate：一条命令跑完「能提交」的最低门槛。
#
# 用法：
#   tools/gate-umd.sh              # 台账一致性 + 构建接线 + 编译 + 能力回归
#   tools/gate-umd.sh --no-build   # 只做静态检查（CI 的 pre-commit 阶段）
#   tools/gate-umd.sh --no-cap     # 跳过需要 DISPLAY 的能力回归
#
# 设计原则：
#   * 任何一步失败立即退出 1，输出以 [FAIL] 开头，便于 CI 抓取。
#   * 能力回归读的是「装/未装都行」的沙箱路径，不碰已安装驱动，不需要重启。
set -euo pipefail

W=$(cd "$(dirname "$0")/.." && pwd)
MESA=${MESA_SRC:-$W/ref/oh-mesa/User_source_code/mesa-24.1.2}
OURS=$W/src/mwv207-umd
SIM=/tmp/mwv207-sim
DO_BUILD=1
DO_CAP=1

for a in "$@"; do
   case $a in
      --no-build) DO_BUILD=0 ;;
      --no-cap)   DO_CAP=0 ;;
      *) echo "[FAIL] 未知参数: $a" >&2; exit 2 ;;
   esac
done

fail() { echo "[FAIL] $*" >&2; exit 1; }
ok()   { echo "[ OK ] $*"; }
step() { echo; echo "== $* =="; }

step "1/4 FIX 台账一致性"
python3 "$W/tools/fix-ledger.py" --check || fail "台账与源码不一致（跑 tools/fix-ledger.py --write 后提交）"
ok "台账与源码一致"

step "2/4 构建接线（meson 注册 + 源码链接）"
[ -f "$MESA/meson.build" ] || fail "找不到上游树 $MESA（用 MESA_SRC= 指路）"
grep -q "driver_mwv207" "$MESA/src/gallium/targets/dri/meson.build" \
   || fail "上游 dri/meson.build 未注册 driver_mwv207 —— fork 接线断了"
# Mesa 24.1 在 src/gallium/meson.build 里按 subdir 注册（不存在 drivers/meson.build 聚合文件）
grep -q "subdir('drivers/mwv207')" "$MESA/src/gallium/meson.build" \
   || fail "上游 src/gallium/meson.build 未 subdir('drivers/mwv207')"
grep -q "subdir('winsys/mwv207/drm')" "$MESA/src/gallium/meson.build" \
   || fail "上游 src/gallium/meson.build 未 subdir('winsys/mwv207/drm')"
for pair in "drivers/mwv207" "winsys/mwv207"; do
   dst="$MESA/src/gallium/$pair"
   [ -L "$dst" ] || fail "$dst 不是符号链接（被上游覆盖了？跑 tools/build-umd.sh 重建）"
   [ "$(readlink -f "$dst")" = "$(readlink -f "$OURS/$pair")" ] \
      || fail "$dst 指向 $(readlink -f "$dst")，不是本仓 $OURS/$pair"
done
ok "meson 注册完整、两个符号链接指向本仓"

if [ "$DO_BUILD" = 1 ]; then
   step "3/4 编译（含 KMD 语法级检查）"
   "$W/tools/build-umd.sh" build >/tmp/gate-umd-build.log 2>&1 \
      || { tail -30 /tmp/gate-umd-build.log; fail "UMD 编译失败（完整日志 /tmp/gate-umd-build.log）"; }
   ok "UMD 编译通过：$(ls -la "$MESA/build-full/src/gallium/targets/dri/libmwv207_dri.so" | awk '{print $5" bytes"}')"
   "$W/tools/build-umd.sh" sim >/dev/null 2>&1 || fail "沙箱链接更新失败（tools/build-umd.sh sim）"
   ok "沙箱已刷新：$SIM/mwv207_dri.so"
else
   step "3/4 编译（已跳过 --no-build）"
fi

if [ "$DO_CAP" = 1 ]; then
   step "4/4 能力回归（沙箱，需 DISPLAY）"
   [ -x "$SIM/mwv207_dri.so" ] || fail "沙箱缺 $SIM/mwv207_dri.so（跑 tools/build-umd.sh sim）"
   [ -x "$W/tests/hwcap/hwcap" ] || gcc -O1 -DGL_GLEXT_PROTOTYPES -o "$W/tests/hwcap/hwcap" \
        "$W/tests/hwcap/hwcap.c" -lGL -lX11 || fail "hwcap 编译失败"
   run_hwcap() {
      env LD_LIBRARY_PATH="$SIM" LIBGL_DRIVERS_PATH="$SIM" MESA_LOADER_DRIVER_OVERRIDE=mwv207 \
          stdbuf -oL "$W/tests/hwcap/hwcap" "$@"
   }
   # 最低门槛：GL 4.0 + 8 路 MRT + 分层渲染 8 层
   # 注意：不能用 `run_hwcap ... | grep -q`。grep -q 命中即退出，探针还在写 stdout
   # 会吃 SIGPIPE，在 pipefail 下整条流水线算失败（曾因此误报「分层 8 层失败」）。
   lim=$(run_hwcap limits 2>/dev/null || true)
   echo "$lim" | grep -q "GL_VERSION" || fail "hwcap limits 无输出（DISPLAY 不可用？）"
   echo "$lim" | grep -qE "MAX_COLOR_ATTACHMENTS += *8" \
      || fail "MAX_COLOR_ATTACHMENTS 不是 8（8 路 MRT 能力回退）"
   lay=$(run_hwcap layersN 8 2>/dev/null || true)
   echo "$lay" | grep -q "PASS" || fail "分层渲染 8 层失败（输出: $lay）"
   mrt=$(run_hwcap mrt 4 2>/dev/null || true)
   echo "$mrt" | grep -qE "全部正确|PASS" || fail "4 路 MRT 失败（输出: $mrt）"
   ok "能力回归通过（8 路 MRT / 8 层分层 / 4 路 MRT）"
else
   step "4/4 能力回归（已跳过 --no-cap）"
fi

echo
echo "[ OK ] gate 全绿"
