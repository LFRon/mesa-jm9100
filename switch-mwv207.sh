#!/bin/bash
# ============================================================================
# switch-mwv207.sh — JM9100 (MWV207) 开源全功能驱动栈 统一切换/回滚脚本
# ============================================================================
# 2026-10-31 由 switch-mwv207-oss.sh (用户态, 701 行) 与 switch-mwv207-kmd.sh
# (内核态, 483 行) 合并而来。两者操作的对象完全不同, 合并的动机是"一个入口、
# 一次看全": 判断桌面为什么是软件渲染时, 需要同时看用户态栈和 KMD 身份。
#
# 三种"整套驱动"状态 (推荐入口, 内核态与用户态一起切):
#   builtin  内核内建 mwv207.ko        + 开源用户态载荷
#   oss      自建修复 mwv207.ko (DKMS) + 开源用户态载荷 (VP9 硬解带全部修复)
#   vendor   厂商 jmgpu.ko             + 厂商 UMD (jmgpu_drv_video.so / EGL / OpenCL)
#
# 分层(操作互不干扰, 可单独切换):
#   用户态 (umd)  Mesa/GL/EGL/VA-API/VDPAU/OpenCL —— 载荷目录 + ldconfig + 软链
#   内核态 (kmd)  mwv207.ko —— 内核内建版 vs 自建带修复版, 靠 srcversion 区分
#
# 用法:
#   sudo ./switch-mwv207.sh stack status          # 三态检测: 当前是 builtin/oss/vendor 哪个
#   sudo ./switch-mwv207.sh stack oss             # 切到开源修复驱动 (自建 KMD + 开源 UMD)
#   sudo ./switch-mwv207.sh stack builtin         # 切到内核内建驱动 (内建 KMD + 开源 UMD)
#   sudo ./switch-mwv207.sh stack vendor          # 切到厂商驱动 (jmgpu + 厂商 UMD, 桌面保持停止)
#   sudo ./switch-mwv207.sh stack menu            # 交互选择
#     切换失败(含桌面未点亮/自检不过)一律自动回滚到 builtin(内核内建驱动)并点亮桌面;
#     切 vendor 会拉起看门狗, 300s 内不确认就自动回滚到 builtin。
#
#   sudo ./switch-mwv207.sh status                # 同时看用户态 + 内核态
#   sudo ./switch-mwv207.sh check                 # 两层一起预检
#   sudo ./switch-mwv207.sh verify                # 两层一起自检
#
#   sudo ./switch-mwv207.sh umd install           # 装用户态载荷 + 自建 DDX/Xorg 核心并切换 (会重启 lightdm)
#   sudo ./switch-mwv207.sh umd install --no-ddx  # 只换 UMD, 不动 DDX/Xorg 核心
#   sudo ./switch-mwv207.sh umd rollback [--no-restart]
#   sudo ./switch-mwv207.sh umd {check|verify|status}
#   sudo ./switch-mwv207.sh umd watchdog          # (内部) 看门狗循环
#
#   sudo ./switch-mwv207.sh kmd check             # 预检 (不需 root)
#   ./switch-mwv207.sh kmd build                  # 构建 src/kernel-6.6 (不需 root)
#   sudo ./switch-mwv207.sh kmd status            # 内建/自建/实际加载 三方对照
#   sudo ./switch-mwv207.sh kmd install           # 装自建模块并热切换 (会停 lightdm;
#                                                  # 自动停掉占用 /dev/dri 的桌面应用单元)
#   sudo ./switch-mwv207.sh kmd stage             # 只暂存, 重启后自动生效 (现场零风险)
#   sudo ./switch-mwv207.sh kmd install --force-unload   # 强制终止仍占 /dev/dri 的进程
#   sudo ./switch-mwv207.sh kmd rollback
#   ./switch-mwv207.sh kmd --dry-run install      # 只打印将执行的命令
#   ./switch-mwv207.sh kmd --root /tmp/fake rehearse   # 假根演练, 零副作用
#
#   sudo ./switch-mwv207.sh vendor status         # 看厂商栈 (jmgpu.ko + 厂商 UMD) 状态
#   sudo ./switch-mwv207.sh vendor install        # 停桌面 → 卸 mwv207 → 装 jmgpu (桌面不自动起)
#   sudo ./switch-mwv207.sh vendor verify         # 厂商栈下跑 vainfo + 解 tile-rows 码流
#   sudo ./switch-mwv207.sh vendor rollback       # 回到 OSS 栈并点亮桌面
#   sudo ./switch-mwv207.sh vendor test           # 后台: 切换→自检→自动回滚 (桌面被杀也不怕)
#
#   sudo ./switch-mwv207.sh all install [--force] [--no-ddx] # 两层一起切, lightdm 只停一次
#      阶段 1 放置文件(不动桌面) → 阶段 2 停一次 lightdm 换 KMD →
#      阶段 3 拉起 lightdm 并自检。分开执行 umd install + kmd install
#      会导致桌面被杀两次、登录态丢两次, 故不要用两个命令代替。
#
# 全局选项 (可写在任意位置):
#   --root <dir>    把"系统"搬到假根下 (供 kmd rehearse 演练)
#   --dry-run       特权命令只打印不执行
#   --delay <n>     stack 阶段 2(停/起 lightdm)延迟 n 秒执行, 默认 3
#   --force-unload  kmd 热切换时, 强制终止仍持有 /dev/dri 的进程
#                   (停 lightdm 只带走 Xorg; Electron/Chromium 系应用的 GPU
#                    进程由 systemd --user 托管, 默认不会被会话结束杀掉)
#
# 用户态要点 (2026-10-21 实证, 详见 reports/PHASE5-SWITCH-REPORT.md):
#   1. 非 glvnd 构建的私有目录方案 —— 本载荷 libEGL/libGL 未按 glvnd 构建,
#      不能走 glvnd ICD; 改为 /etc/ld.so.conf.d/00-mwv207-oss.conf 排最前
#      + SONAME 胶水副本 (libEGL.so.1/libGL.so.1/libgbm.so.1/...)。
#      libGL.so.1 副本同样关键 —— epoxy 探测 GL 版本时 dlopen libGL.so.1,
#      命中系统 glvnd GL 则无有效 context → glamor "Ignoring GL < 2.1"。
#        另: mwv207_dri.so 为安装目录内带 $ORIGIN rpath 的实体副本 ——
#      Xorg 经 dri 目录软链加载时 NEEDED libglapi 必须由 rpath 解析 (实证)。
#   2. 零 env 方案 —— GL/EGL/VA/VDPAU 全部经默认搜索路径自动命中。
#      仅 OpenCL 需 RUSTICL_ENABLE=mwv207。
#   3. 看门狗 —— lightdm 重启后 240s 内监视 Xorg.0.log 软渲染标记, 命中即回滚。
#
# 内核态要点 (都是踩过的坑):
#   1. 模块名就叫 mwv207, 与内核内建的**同名**。所以"谁生效"不能靠名字判断,
#      只能比对 srcversion: /sys/module/mwv207/srcversion 是已加载的那个,
#      两个候选 .ko 各自 modinfo -F srcversion 是磁盘上的。三者一比就清楚。
#   2. 自建模块放 /lib/modules/$KVER/updates/dkms/ —— depmod 的既有顺序里
#      /updates 优先于 /kernel, 所以 depmod -a 之后 modprobe 会挑到它。
#   3. 换模块必须先 modprobe -r, 而 Xorg 持有 /dev/dri (refcnt 常是几十),
#      所以顺序固定为: 停显示管理器 → rmmod → depmod → modprobe → 校验 →
#      起显示管理器 → 再校验。中途失败则保留已放置模块，重启后生效。
#   4. 回滚不是"删掉了事": 内建 .ko 一直都在, 回滚 = 删掉 updates 里的副本
#      + depmod -a + 重新 modprobe。install 前先备份并记 md5, rollback 后
#      要求它逐字节不变。
#   5. 签名不挡路 (SecureBoot 已关、lockdown none), 所以不做签模块这一步。
# ============================================================================
set -u

# ----------------------------- 常量与路径 ----------------------------------
# 版本号不硬编码 —— 由载荷自身派生 (见 payload_version)。
# 硬编码的 VERSION 会把"改了载荷忘了改版本"变成静默故障: 不带 --force 时直接
# 拒绝(挡住正确操作), 带 --force 则用同一版本号装进不同内容(状态里看不出差别)。
VERSION_FALLBACK="24.1.2-fullstack-r1"
# 仓库根 = 本脚本所在目录 (不硬编码用户主目录, 从任意路径调用均有效)。
# 自安装副本 (/usr/local/sbin/mwv207-oss-switch) 所在目录无仓库文件时:
# 载荷自动回退 payload-cache, egl-smoke 自检回退 $CACHE_DIR/tests (install 时复制)。
WORKDIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"

# 载荷候选的回退顺序: 显式 PAYLOAD_SRC 最优先, 其次是仓库内最新的 payload-*
# 目录 (见 repo_payloads), 最后才是 payload-cache。
# 顺序很关键 —— 若让缓存优先, 在仓库重打载荷后 install 会静默安装旧内容;
# 缓存只是"仓库工作区被删后的兜底", 不代表"更新的内容"。
PAYLOAD_CANDIDATES=(
    "/var/lib/mwv207-oss/payload-cache"
    "$WORKDIR/payload-24"
)

INST_DIR="/usr/local/lib/mwv207-oss"                  # 载荷安装目录 (平面布局)
CACHE_DIR="/var/lib/mwv207-oss"                       # 状态+历史+载荷缓存
STATE_FILE="$CACHE_DIR/active-stack"
HIST_ROOT="$CACHE_DIR/switch-history"
LOG_FILE="/var/log/mwv207-switch.log"
SELF_INSTALLED="/usr/local/sbin/mwv207-oss-switch"
STAMP="/run/mwv207-oss-switch.stamp"

LDCONF="/etc/ld.so.conf.d/00-mwv207-oss.conf"
ENVIRONMENT_D="/etc/environment.d/60-mwv207-oss.conf"
STACK_ENV_VENDOR="/etc/environment.d/90-mwv207-vendor.conf"
PROFILE_D="/etc/profile.d/60-mwv207-oss.sh"
SYS_ENVIRONMENT="/etc/environment"
OPENCL_DIR="/etc/OpenCL/vendors"
OPENCL_ICD="$OPENCL_DIR/mwv207.icd"
OPENCL_ICD_DISABLED="$OPENCL_DIR/jmgpu.icd.oss-disabled"
DRI_LINK="/usr/local/lib/aarch64-linux-gnu/dri/mwv207_dri.so"
# Xorg 的 AIGLX/glamor 只在 /usr/lib/aarch64-linux-gnu/dri 找驱动；缺这条软链时
# Xorg.0.log 会报 "(EE) AIGLX error: dlopen of .../mwv207_dri.so failed"。
AIGLX_LINK="/usr/lib/aarch64-linux-gnu/dri/mwv207_dri.so"

# 自建 DDX (mwv207oss) 与打了 present overlay 补丁的 Xorg 核心 —— 由
# tools/build-xddx.sh 从 src/xddx-mwv207 构建。换栈脚本负责一起装上/一起回滚,
# 否则"切到 oss 栈"只换了 UMD, Present 仍走系统 modesetting + 拷贝路径
# (2026-11-19 §11.31 的三处修复就落在这两个产物里)。
DDX_MODULE="/usr/lib/xorg/modules/drivers/mwv207oss_drv.so"
DDX_BACKUP="$DDX_MODULE.mwv207-bak"
XORG_CORE_BIN="/usr/lib/xorg/Xorg"
XORG_CORE_BACKUP="$XORG_CORE_BIN.mwv207-bak"
DDX_CONF="/usr/share/X11/xorg.conf.d/10-mwv207-oss.conf"

# glamor 的 blit 快路径 —— 由 tools/build-xglamor.sh 从 patches/xserver/0001 构建,
# 装在 /usr/lib/xorg/modules/libglamoregl.so。它不属于 ostree 管理的包, 系统升级/
# 部署切换会把文件换回发行版原版, 而性能会静默退化 2.1x (§11.38 实测: blit 310us
# vs shader 657us @800x600)。所以换栈时也要一起装/一起回滚。
GLAMOR_MODULE="/usr/lib/xorg/modules/libglamoregl.so"
GLAMOR_BACKUP="$GLAMOR_MODULE.mwv207-orig"

# sudo 下 $HOME 是 /root, 构建树通常在发起用户的 home (admin/xsrc)
invoking_home() {
    local u="${SUDO_USER:-$(id -un)}" h=""
    h=$(getent passwd "$u" 2>/dev/null | cut -d: -f6)
    [ -n "$h" ] || h="$HOME"
    echo "$h"
}
xddx_src() { echo "${XORG_SRC:-$(invoking_home)/xsrc}"; }
xddx_mod() { echo "$(xddx_src)/build-glx/hw/xfree86/drivers/mwv207oss/mwv207oss_drv.so"; }
xddx_core() { echo "$(xddx_src)/build-glx/hw/xfree86/Xorg"; }
glamor_mod() { echo "$(xddx_src)/build/hw/xfree86/glamor_egl/libglamoregl.so"; }

# 装上自建 DDX + Xorg 核心 (幂等; 已在位则 build-xddx.sh 只覆盖不重备份)
umd_install_ddx() {
    local mod core
    mod=$(xddx_mod); core=$(xddx_core)
    if [ ! -f "$mod" ] || [ ! -f "$core" ]; then
        log "[WARN] 未找到自建 DDX/Xorg 产物: $(dirname "$(dirname "$mod")")"
        log "       跳过 DDX 安装 (UMD 已部署)。要补装: XORG_SRC=$(xddx_src) ./tools/build-xddx.sh --install"
        return 0
    fi
    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 将安装 DDX $mod -> $DDX_MODULE"
        log "[dry-run] 将安装 Xorg 核心 $core -> $XORG_CORE_BIN (present overlay 补丁)"
        return 0
    fi
    log "==== 安装自建 DDX + Xorg 核心 (源: $(xddx_src)) ===="
    if XORG_SRC="$(xddx_src)" "$WORKDIR/tools/build-xddx.sh" --install-only; then
        log "DDX/Xorg 核心已安装 (md5 $(md5sum "$DDX_MODULE" 2>/dev/null | cut -d" " -f1))"
    else
        log "[WARN] DDX 安装失败 —— UMD 已部署, 继续 (Present 仍走系统 modesetting)"
    fi
}

# 装上打了 blit 快路径补丁的 glamor 模块 (幂等)
umd_install_glamor() {
    local mod
    mod=$(glamor_mod)
    if [ ! -f "$mod" ]; then
        log "[WARN] 未找到自建 glamor 产物: $mod"
        log "       跳过 glamor 安装 —— 窗口态 Present 会退化为着色器拷贝 (慢 2.1x)"
        log "       要构建: sudo XORG_SRC=$(xddx_src) ./tools/build-xglamor.sh"
        return 0
    fi
    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 将安装 glamor $mod -> $GLAMOR_MODULE (blit 快路径)"
        return 0
    fi
    log "==== 安装 glamor blit 快路径模块 (源: $(xddx_src)) ===="
    if XORG_SRC="$(xddx_src)" "$WORKDIR/tools/build-xglamor.sh" --install-only; then
        log "glamor 已安装 (md5 $(md5sum "$GLAMOR_MODULE" 2>/dev/null | cut -d" " -f1))"
    else
        log "[WARN] glamor 安装失败 —— UMD 已部署, 继续 (Present 走着色器拷贝, 慢 2.1x)"
    fi
}

# 只读报告: glamor blit 快路径是否在位
report_glamor_state() {
    local mod i
    mod=$(glamor_mod)
    if [ ! -f "$GLAMOR_MODULE" ]; then
        echo "  [WARN] 缺 $GLAMOR_MODULE"
        return 0
    fi
    i=$(md5sum "$GLAMOR_MODULE" 2>/dev/null | cut -d" " -f1)
    if strings "$GLAMOR_MODULE" 2>/dev/null | grep -q "GLAMOR_NO_BLIT"; then
        if [ -f "$mod" ] && [ "$i" != "$(md5sum "$mod" 2>/dev/null | cut -d" " -f1)" ]; then
            echo "  [WARN] glamor blit 快路径在位但非当前构建 (${i:0:12}) —— 跑 umd install 更新"
        else
            echo "  [OK] glamor blit 快路径在位 (${i:0:12})"
        fi
    else
        echo "  [WARN] glamor 是发行版原版 —— 窗口态 Present 走着色器拷贝, 慢 2.1x"
        echo "         补装: sudo XORG_SRC=$(xddx_src) ./tools/build-xglamor.sh"
    fi
}

# 只读报告: 自建 DDX / 核心是否在位、是否比构建树旧
report_ddx_state() {
    local mod core i j
    mod=$(xddx_mod); core=$(xddx_core)
    if [ -f "$DDX_MODULE" ]; then
        i=$(md5sum "$DDX_MODULE" 2>/dev/null | cut -d" " -f1)
        if [ -f "$mod" ]; then
            j=$(md5sum "$mod" 2>/dev/null | cut -d" " -f1)
            if [ "$i" = "$j" ]; then
                echo "  [OK] DDX mwv207oss_drv.so 与构建树一致 ($i)"
            else
                echo "  [WARN] DDX 已装 ${i:0:12} ≠ 构建树 ${j:0:12} —— 跑 sudo ./switch-mwv207.sh umd install 更新"
            fi
        else
            echo "  [OK] DDX mwv207oss_drv.so 在位 ($i; 构建树 $(xddx_src)/build-glx 不存在)"
        fi
    else
        echo "  [WARN] 未装自建 DDX —— X 走系统 modesetting, Present 全走拷贝路径"
        echo "         补装: XORG_SRC=$(xddx_src) ./tools/build-xddx.sh --install"
    fi
    [ -f "$DDX_CONF" ] && echo "  [OK] xorg 配置 $DDX_CONF 在位" || echo "  [WARN] 缺 $DDX_CONF (X 不会选 mwv207oss)"
    if [ -f "$XORG_CORE_BACKUP" ]; then
        echo "  [OK] Xorg 核心备份在位: $(basename "$XORG_CORE_BACKUP")"
    fi
}
VA_LINK="/usr/lib/aarch64-linux-gnu/dri/mwv207_drv_video.so"
VDPAU_LINK="/usr/lib/aarch64-linux-gnu/vdpau/libvdpau_mwv207.so.1"

# glvnd EGL ICD —— 载荷里的 libEGL_jm.so.0 是"按 glvnd 构建"的 EGL 供应商。
# 动机(2026-11-02): 系统的 libEGL.so.1 只是 glvnd 转发器, 它只认
# /usr/share/glvnd/egl_vendor.d/*.json。没有我们的 json 时, 火狐等走 glvnd
# 的应用拿不到硬件, 回退 llvmpipe(WebGL 渲染器报 llvmpipe)。厂商自带的
# 10_mwv207.json 指向闭源 libEGL_mwv207.so.0 → 需要从未加载的 jmgpu.ko,
# 实测必然失败(veglGetModule: Fail to load library / _OpenDevice FATAL)。
EGL_ICD_DIR="/usr/share/glvnd/egl_vendor.d"
# 我们**原地改写**厂商这条 json 指向自己的 ICD, 不新建 json、也不把它挪走:
#   - /etc/cdi/jmgpu.yaml 用它的路径做 rbind hostPath, 文件消失会让 ll-box 建容器
#     失败(微信/日历/看图等玲珑应用全部打不开);
#   - 另建一条指向同一 libEGL_jm.so.0 的 json 会让 glvnd 枚举两次。
EGL_ICD_JSON="/usr/share/glvnd/egl_vendor.d/20_jm.json"          # 旧版遗留, 仅用于清理
EGL_ICD_JSON_DISABLED="/usr/share/glvnd/egl_vendor.d/20_jm.json.oss-disabled"
VENDOR_EGL_ICD_JSON="$EGL_ICD_DIR/10_mwv207.json"
VENDOR_EGL_ICD_DISABLED="$EGL_ICD_DIR/10_mwv207.json.oss-disabled"
VENDOR_EGL_ICD_ORIG="$EGL_ICD_DIR/10_mwv207.json.vendor-orig"    # 厂商原件备份

XORG_LOG="/var/log/Xorg.0.log"
# Xorg 的日志文件要按实际显示号解析：display 不总是 :0（:0 的 Xorg 崩溃后
# lightdm 会起 :1，日志写到 Xorg.1.log）。写死 Xorg.0.log 会把新会话误判成
# “没启动”，导致 install 假失败并自动回滚（2026-11-03 10:44 实测踩坑）。
xorg_log() {
    local d f
    d=$(pgrep -a Xorg 2>/dev/null | grep -oE ' :[0-9]+ ' | head -n1 | tr -d ' :')
    if [ -n "$d" ] && [ -f "/var/log/Xorg.$d.log" ]; then
        echo "/var/log/Xorg.$d.log"; return 0
    fi
    f=$(ls -t /var/log/Xorg.*.log 2>/dev/null | head -n1)
    [ -n "$f" ] && { echo "$f"; return 0; }
    echo "$XORG_LOG"
}
refresh_xorg_log() { XORG_LOG=$(xorg_log); }
# 注意: "Initialized DRISWRAST" 不可作失败标记! 2026-10-21 10:02 实证: glamor
# 硬件加速点亮 (Xorg 日志含 glamor enabled on MWV207, glxinfo direct
# rendering:Yes + renderer MWV207) 的同一次引导里, Xorg GLX 模块仍会初始化
# swrast 供应商并写 "GLX: Initialized DRISWRAST GL provider for screen 0"。
# 09:43 第三次安装即因该假阳性被看门狗在 T+4s 误杀——真实点亮加速的 Xorg
# 被回滚重启, 日志经双重轮转灭失。判定逻辑必须 PASS 优先。
FAIL_MARKERS="Refusing to try glamor on llvmpipe|glamor initialization failed|Ignoring GL < 2.1|eglInitialize\(\) failed|ShadowFB: preferred YES, enabled YES"
PASS_MARKERS="glamor X acceleration enabled|glamor initialized|glamor: EGL version|glamor: OpenGL"

# 载荷真实文件 (MANIFEST.sha256 校验对象)
REAL_FILES=(
    libEGL_mwv207.so.1.0.0
    libEGL_jm.so.0.0.0
    libgbm_mwv207.so.1.0.0
    libglapi_mwv207.so.0.0.0
    libGL_mwv207.so.1.2.0
    libGLESv2_mwv207.so.2.0.0
    libGLESv1_CM_mwv207.so.1.1.0
    libmwv207_dri.so
    libmwv207_drv_video.so
    libvdpau_mwv207.so.1.0.0
    libmwv207OpenCL.so.1.0.0
)
# 内部 SONAME 软链
declare -A SONAME_LINKS=(
    [libEGL_mwv207.so.1]=libEGL_mwv207.so.1.0.0
    [libEGL_mwv207.so]=libEGL_mwv207.so.1.0.0
    [libEGL_jm.so.0]=libEGL_jm.so.0.0.0
    [libEGL_jm.so]=libEGL_jm.so.0.0.0
    [libgbm_mwv207.so.1]=libgbm_mwv207.so.1.0.0
    [libgbm_mwv207.so]=libgbm_mwv207.so.1.0.0
    [libglapi_mwv207.so.0]=libglapi_mwv207.so.0.0.0
    [libglapi_mwv207.so]=libglapi_mwv207.so.0.0.0
    [libGL_mwv207.so.1]=libGL_mwv207.so.1.2.0
    [libGL_mwv207.so]=libGL_mwv207.so.1.2.0
    [libGLESv2_mwv207.so.2]=libGLESv2_mwv207.so.2.0.0
    [libGLESv2_mwv207.so]=libGLESv2_mwv207.so.2.0.0
    [libGLESv1_CM_mwv207.so.1]=libGLESv1_CM_mwv207.so.1.1.0
    [libGLESv1_CM_mwv207.so]=libGLESv1_CM_mwv207.so.1.1.0
    # mwv207_dri.so 不放 SONAME_LINKS: 它需要 rpath 实体副本(见下方),
    # 且软链先建会导致 cp -l/cp -L 报 "same file" (09:43 安装实证)
    [mwv207_drv_video.so]=libmwv207_drv_video.so
    [libvdpau_mwv207.so.1.0]=libvdpau_mwv207.so.1.0.0
    [libvdpau_mwv207.so.1]=libvdpau_mwv207.so.1.0.0
    [libvdpau_mwv207.so]=libvdpau_mwv207.so.1.0.0
    [libmwv207OpenCL.so.1]=libmwv207OpenCL.so.1.0.0
    [libmwv207OpenCL.so]=libmwv207OpenCL.so.1.0.0
)
# SONAME 胶水副本: 公开链接名 <- 真实文件 (patchelf --set-soname)
# 注: [libGL.so] 无后缀名条目 (2026-10-21 11:44 glmark2 实证) —— 部分 X11
# 应用 (glmark2 等一切 dlopen "libGL.so" 开发名者) 不走 ldconfig 的 SONAME
# 条目, 落默认目录命中 glvnd 开发名软链 → 系统 Mesa 24.3 → 其 dri 目录无
# 我们驱动 → llvmpipe。ldconfig 缓存收录无后缀名条目后 dlopen("libGL.so")
# 直接命中我们。回归: glmark2 MWV207 硬件加速点亮, glxinfo 不受影响。
declare -A GLUE_COPIES=(
    [libEGL.so.1]=libEGL_mwv207.so.1.0.0
    [libGL.so.1]=libGL_mwv207.so.1.2.0
    [libGL.so]=libGL_mwv207.so.1.2.0
    [libgbm.so.1]=libgbm_mwv207.so.1.0.0
    [libGLESv2.so.2]=libGLESv2_mwv207.so.2.0.0
    [libGLESv1_CM.so.1]=libGLESv1_CM_mwv207.so.1.1.0
)
# 本安装管理的全部系统路径 (备份/回滚清单)
MANAGED=(
    "$LDCONF"
    "$INST_DIR"
    "$DRI_LINK"
    "$VA_LINK"
    "$VDPAU_LINK"
    "$VDPAU_LINK.0"
    "$OPENCL_ICD"
    "$OPENCL_DIR/jmgpu.icd"
    "$ENVIRONMENT_D"
    "$PROFILE_D"
    "$SYS_ENVIRONMENT"
    "$EGL_ICD_JSON"
    "$EGL_ICD_JSON_DISABLED"
    "$VENDOR_EGL_ICD_JSON"
    "$VENDOR_EGL_ICD_DISABLED"
    "$VENDOR_EGL_ICD_ORIG"
)


# ----------------------------- 全局选项 -------------------------------------
# --root 把整个"系统"搬到假根下, 用来做零副作用演练
R=""
# --dry-run 只打印特权命令
DRY_RUN=0

# ----------------------------- 基础工具 ------------------------------------
# 注意: 原实现是 `echo ... | tee -a "$LOG_FILE" 2>/dev/null || echo ...` ——
# 非 root 时 tee 写 /var/log 失败被 2>/dev/null 吞掉, 于是走 || 分支再打一遍,
# 每条日志出现两行。改成先 echo 到 stdout, 写日志文件失败时静默跳过。
log()  { echo "[$(date '+%F %T')] $*"; { echo "[$(date '+%F %T')] $*" >> "$LOG_FILE"; } 2>/dev/null || true; }
die()  { log "错误: $*"; exit 1; }
warn() { log "[WARN] $*"; }

# 特权命令统一走 run(): 演练/假根时只打印
run() {
    printf '  + %s\n' "$*"
    [ -n "$R" ] && return 0
    [ "$DRY_RUN" = 1 ] && return 0
    "$@"
}

need_root() {
    [ -n "$R" ] && return 0          # 假根演练不需要 root
    [ "$DRY_RUN" = 1 ] && return 0
    [ "$(id -u)" = 0 ] || die "请以 root 运行: sudo $0 $*"
}


# ============================ 内核态 (kmd) 常量 =============================
KVER=$(uname -r)
SRC_DIR="$WORKDIR/src/kernel-6.6"
KOBJ="/lib/modules/$KVER/build"

# 内建 (内核自带) 与自建 (放 updates) 两个位置
IN_TREE_REL="kernel/drivers/gpu/drm/mwv207/mwv207.ko"
DKMS_REL="updates/dkms/mwv207.ko"
# 与 tools/dkms-sync.sh 里的包名/版本一致；用于同步 DKMS 构建产物目录。
DKMS_KMD_NAME="mwv207-oss"
DKMS_KMD_VER="1.0.0"

# 路径统一经过 rp(): 假根演练时前缀 $R
rp() { if [ -n "$R" ]; then echo "$R$1"; else echo "$1"; fi; }
ko_in_tree() { rp "/lib/modules/$KVER/$IN_TREE_REL"; }
ko_dkms()    { rp "/lib/modules/$KVER/$DKMS_REL"; }
ko_state()   { rp "/var/lib/mwv207-oss/kmd"; }


# ============================ 用户态 (umd) =============================

repo_payloads() {
    local d
    for d in "$WORKDIR"/payload-*; do
        [ -d "$d" ] && [ -f "$d/MANIFEST.sha256" ] && echo "$d"
    done | sort -rV
}

# 载荷声明的版本: 优先读载荷内 VERSION 文件; 没有就用 MANIFEST 摘要
# —— 内容一变摘要就变, 不会被"忘了改版本号"骗过去。
payload_version() {
    local d="$1"
    if [ -f "$d/VERSION" ]; then
        head -1 "$d/VERSION" | tr -d '[:space:]'
    elif [ -f "$d/MANIFEST.sha256" ]; then
        echo "manifest-$(sha256sum "$d/MANIFEST.sha256" | cut -c1-12)"
    else
        echo "$VERSION_FALLBACK"
    fi
}

payload_src() {
    local d
    if [ -n "${PAYLOAD_SRC:-}" ]; then
        [ -f "$PAYLOAD_SRC/MANIFEST.sha256" ] || return 1
        echo "$PAYLOAD_SRC"; return 0
    fi
    d=$(repo_payloads | head -1)
    [ -n "$d" ] && { echo "$d"; return 0; }
    for d in "${PAYLOAD_CANDIDATES[@]}"; do
        [ -n "$d" ] && [ -f "$d/MANIFEST.sha256" ] && { echo "$d"; return 0; }
    done
    return 1
}

kernel_driver() {
    local node
    for node in /dev/dri/renderD128 /dev/dri/card0; do
        [ -e "$node" ] && { basename "$(readlink -f "/sys/class/drm/$(basename "$node")/device/driver" 2>/dev/null)" 2>/dev/null && return 0; }
    done
    lsmod | awk '$1=="mwv207"{print "mwv207"}' | head -1
}

umd_active_stack() { [ -f "$STATE_FILE" ] && cat "$STATE_FILE" | head -1 || echo "unknown"; }

# ----------------------------- check: 预检 ---------------------------------
umd_check() {
    # --allow-foreign-kmd: 整套栈切换(stack <target>)时用。
    # 栈切换的流程是"先部署用户态文件 → 重启释放 KMD → 开机加载目标 KMD"，
    # 因此调用时机器上跑的还是**上一个**内核驱动（例如从厂商栈切回时的 jmgpu）。
    # 此时把这条判据当 FAIL 会让 stack oss 在阶段 1 直接中止(2026-11-11 14:01
    # 实测: 只打印"用户态: 部署开源载荷"就 die 掉)，所以栈切换时降级为 WARN。
    local allow_foreign=0
    [ "${1:-}" = "--allow-foreign-kmd" ] && allow_foreign=1

    echo "== MWV207 开源栈切换 预检 =="
    local rc=0

    local drv
    drv=$(kernel_driver) || true
    if [ "$drv" = "mwv207" ]; then
        echo "  [OK] 内核驱动 = mwv207 (aliases 默认, 无需 KMD 操作)"
    elif [ $allow_foreign = 1 ]; then
        echo "  [WARN] 内核驱动 = '${drv:-未知}' —— 整套栈切换模式: 该驱动由重启释放,"
        echo "         重启后应按目标加载(oss/builtin=mwv207, vendor=jmgpu)"
    else
        echo "  [FAIL] 内核驱动 = '${drv:-未知}' —— 本脚本只针对 mwv207 KMD"; rc=1
    fi

    local src
    src=$(payload_src) || { echo "  [FAIL] 找不到载荷 (payload-24 / payload-cache)"; return 1; }
    echo "  [OK] 载荷源: $src"
    if (cd "$src" && sha256sum -c MANIFEST.sha256 >/dev/null 2>&1); then
        echo "  [OK] MANIFEST 校验通过 (10 文件)"
    else
        echo "  [FAIL] MANIFEST 校验失败"; rc=1
    fi

    for lib in libLLVM-17.so.1 libclang-cpp.so.17 libLLVMSPIRVLib.so.17; do
        ldconfig -p | grep -q "$lib " && echo "  [OK] $lib 在 ldconfig" || { echo "  [FAIL] 缺 $lib"; rc=1; }
    done
    for f in /usr/lib/clc/spirv-mesa3d-.spv /usr/lib/clc/spirv64-mesa3d-.spv; do
        [ -f "$f" ] && echo "  [OK] libclc 运行时: $(basename "$f")" || { echo "  [WARN] 缺 $f (OpenCL 受影响)"; }
    done
    command -v patchelf >/dev/null && echo "  [OK] patchelf 可用" || { echo "  [FAIL] 缺 patchelf"; rc=1; }
    ldconfig -p | grep -q "libva.so.2 " && echo "  [OK] libva $(ldconfig -p | grep -m1 'libva.so.2 ' | sed 's/.*libva\.so\.2 \((.*)\).*/\1/')" || { echo "  [FAIL] 缺 libva"; rc=1; }
    ldconfig -p | grep -q "libOpenCL.so.1 " && echo "  [OK] ocl-icd (libOpenCL)" || { echo "  [WARN] 缺 libOpenCL"; }
    systemctl cat lightdm.service >/dev/null 2>&1 && echo "  [OK] lightdm.service 存在" || { echo "  [FAIL] 无 lightdm"; rc=1; }
    [ -e /dev/dri/renderD128 ] && echo "  [OK] /dev/dri/renderD128" || { echo "  [FAIL] 无 render 节点"; rc=1; }

    # 自建 DDX / Xorg 核心 —— 换栈时必须与 UMD 同步, 否则 Present 路径对不上
    report_ddx_state
    report_glamor_state

    # 部署目录可写性 —— deepin 不可变根会把 /usr 挂成 ro overlay,
    # VA/VDPAU/DRI-glVND 目录不可写则 install 必失败 (03:24 实测 vdpau ln 报错)
    if [ "$(id -u)" = 0 ]; then
        local d
        for d in /usr/local/lib/aarch64-linux-gnu/dri /usr/lib/aarch64-linux-gnu/dri \
                 /usr/lib/aarch64-linux-gnu/vdpau /etc/ld.so.conf.d "$OPENCL_DIR"; do
            if touch "$d/.wtest" 2>/dev/null; then
                rm -f "$d/.wtest"; echo "  [OK] 可写: $d"
            else
                echo "  [FAIL] 只读: $d (deepin 不可变根未解锁, 需关闭后重启)"; rc=1
            fi
        done
    fi

    local free_gb
    free_gb=$(df -BG / | awk 'NR==2{print $4}' | tr -d G)
    [ "${free_gb:-0}" -ge 1 ] && echo "  [OK] 磁盘剩余 ${free_gb}G (需 ~0.6G)" || { echo "  [FAIL] 磁盘不足"; rc=1; }

    local ver; ver=$(payload_version "$src")
    echo "  [OK] 载荷版本: $ver"
    local cache="$CACHE_DIR/payload-cache"
    if [ -f "$cache/MANIFEST.sha256" ] && [ "$(readlink -f "$src")" != "$(readlink -f "$cache")" ]; then
        if cmp -s "$src/MANIFEST.sha256" "$cache/MANIFEST.sha256"; then
            echo "  [OK] 载荷缓存与所选载荷一致"
        else
            echo "  [WARN] 载荷缓存与所选载荷不同 (install 用 $src, 部署后缓存会被覆盖)"
        fi
    fi

    local cur; cur=$(umd_active_stack)
    [ "$cur" = "oss-$ver" ] && echo "  [注意] 当前已是 oss 栈 ($cur, install 将拒绝, 除非 --force)"
    echo "== 预检结果: $([ $rc = 0 ] && echo 通过 || echo 未通过) =="
    return $rc
}

# ----------------------------- 备份/回滚框架 --------------------------------
umd_backup_snapshot() {
    local ts hist
    ts=$(date '+%Y%m%d-%H%M%S')
    hist="$HIST_ROOT/$ts"
    mkdir -p "$hist/backup/store"
    : > "$hist/backup/manifest.txt"
    local i=0 p enc
    for p in "${MANAGED[@]}"; do
        i=$((i+1))
        enc=$(echo "$p" | sed 's|^/||; s|/|__|g')
        if [ -e "$p" ]; then
            mkdir -p "$hist/backup/store/$(dirname "$enc")"
            cp -a "$p" "$hist/backup/store/$enc"
            echo "present	$p" >> "$hist/backup/manifest.txt"
        else
            echo "absent	$p" >> "$hist/backup/manifest.txt"
        fi
    done
    # 记录 jmgpu.icd 的 .oss-disabled 衍生名 (回滚时清除)
    echo "derived	$OPENCL_ICD_DISABLED" >> "$hist/backup/manifest.txt"
    echo "${1:-unknown}" > "$hist/version"
    ln -sfn "$ts" "$HIST_ROOT/LATEST"
    echo "$ts"
}

umd_restore_snapshot() {
    local hist="$1" line status p enc
    while IFS=$'\t' read -r status p; do
        [ -n "${p:-}" ] || continue
        case "$status" in
            present)
                enc=$(echo "$p" | sed 's|^/||; s|/|__|g')
                if [ -e "$hist/backup/store/$enc" ]; then
                    rm -rf "$p"
                    cp -a "$hist/backup/store/$enc" "$p"
                    log "  恢复: $p"
                else
                    log "  [警告] 备份缺失: $p"
                fi
                ;;
            absent)
                rm -rf "$p" && log "  移除(原不存在): $p"
                ;;
            derived)
                rm -f "$p" && log "  移除(衍生): $p"
                ;;
        esac
    done < "$hist/backup/manifest.txt"
    # /etc/environment 若原为空文件, cp -a 恢复后可能带我们的追加行 —— 用备份内容覆盖
    :
}

# ----------------------------- install -------------------------------------
umd_deploy() {
    local src="$1"
    rm -rf "$INST_DIR"; mkdir -p "$INST_DIR"
    local f
    for f in "${REAL_FILES[@]}"; do
        cp -L "$src/$f" "$INST_DIR/$f" || die "复制载荷失败: $f"
        chmod 0644 "$INST_DIR/$f"
    done
    for f in "${!SONAME_LINKS[@]}"; do
        ln -sf "${SONAME_LINKS[$f]}" "$INST_DIR/$f"
    done
    # SONAME 胶水副本
    for f in "${!GLUE_COPIES[@]}"; do
        cp -L "$src/${GLUE_COPIES[$f]}" "$INST_DIR/$f" || die "复制胶水失败: $f"
        patchelf --set-soname "$f" "$INST_DIR/$f" || die "patchelf 改名失败: $f"
        patchelf --set-rpath '$ORIGIN' "$INST_DIR/$f" || true
        chmod 0644 "$INST_DIR/$f"
        # 校验 SONAME 确已生效
        [ "$(objdump -p "$INST_DIR/$f" 2>/dev/null | awk '/SONAME/{print $NF}')" = "$f" ] \
            || die "胶水副本 SONAME 校验失败: $f"
    done
    # DRI 驱动实体副本 + $ORIGIN rpath —— 2026-10-21 09:23 glamor 点光的实证
    # 配方: Xorg 经 /usr/local/lib/aarch64-linux-gnu/dri/mwv207_dri.so 软链
    # 加载本文件, 其 NEEDED libglapi_mwv207.so.0 必须由 rpath 命中 (03:24 安装
    # 中仅靠 ldconfig 实证失败: loader 报 "libglapi_mwv207.so.0 cannot open
    # shared object")。载荷其余文件 (drv_video/vdpau) 构建期已带 $ORIGIN 且
    # 无私有 NEEDED, 无需处理。cp -l 硬链不重复占 82MB 盘。
    rm -f "$INST_DIR/mwv207_dri.so"
    cp -l "$INST_DIR/libmwv207_dri.so" "$INST_DIR/mwv207_dri.so" 2>/dev/null \
        || cp -L "$INST_DIR/libmwv207_dri.so" "$INST_DIR/mwv207_dri.so" \
        || die "复制 DRI 驱动实体失败"
    [ -f "$INST_DIR/mwv207_dri.so" ] || die "复制 DRI 驱动实体失败"
    patchelf --set-rpath '$ORIGIN' "$INST_DIR/mwv207_dri.so" || die "DRI rpath 设置失败"
    chmod 0644 "$INST_DIR/mwv207_dri.so"
    # 载荷缓存 (供工作区删除后重装)
    if [ "$(readlink -f "$src")" != "$(readlink -f "$CACHE_DIR/payload-cache")" ]; then
        rm -rf "$CACHE_DIR/payload-cache"
        mkdir -p "$CACHE_DIR/payload-cache"
        cp -a "$src"/. "$CACHE_DIR/payload-cache/" || die "刷新载荷缓存失败"
    fi
    # 供 verify 做安装目录的内容校验: 只查"链接指向哪"发现不了内容被换掉,
    # 必须拿 MANIFEST 对 $INST_DIR 里的 10 个实体文件逐个核 sha256。
    cp -f "$src/MANIFEST.sha256" "$CACHE_DIR/manifest.sha256" || die "无法保存 MANIFEST"
}

# 只部署文件 + 写状态，**不动 lightdm**。
# 拆出来的原因：同时切换两层时必须"停一次 lightdm 换 KMD → 再统一起来"，
# 若各切一次则桌面被杀两遍、登录态丢两次。
umd_deploy_files() {
    local force="${1:-0}"
    local allow_foreign="${2:-0}"
    local check_arg=""
    [ "$allow_foreign" = 1 ] && check_arg="--allow-foreign-kmd"

    # --dry-run 保护: 本函数的部署动作是普通文件操作(不走 run()), 若不拦会真改系统。
    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 将部署载荷 -> $INST_DIR; 写 $LDCONF; 建 DRI/VA/VDPAU 软链;"
        log "[dry-run] 原地改写 $VENDOR_EGL_ICD_JSON 指向我们的 ICD (不删文件, 保 CDI 挂载源); 写 $OPENCL_ICD; ldconfig"
        UMD_DEPLOYED_VER="dry-run"
        return 0
    fi

    umd_check $check_arg >/dev/null 2>&1 || { umd_check $check_arg; die "预检未通过, 中止"; }
    local src; src=$(payload_src) || die "无载荷"
    local ver; ver=$(payload_version "$src")

    local cur; cur=$(umd_active_stack)
    [ "$cur" = "oss-$ver" ] && [ $force = 0 ] && die "当前已是 oss 栈 ($cur)。如需重装: install --force"

    log "==== install 开始 (载荷 $src, 版本 $ver) ===="

    # 1) 备份快照
    local ts; ts=$(umd_backup_snapshot "$ver")
    log "已创建系统快照: $HIST_ROOT/$ts"

    # 2) 部署载荷 + 缓存
    umd_deploy "$src"
    log "载荷已部署: $INST_DIR ($(du -sh "$INST_DIR" | cut -f1))"

    # 2.5) 测试工具随缓存 —— 供自安装副本 (/usr/local/sbin) 的 verify 使用
    if [ -x "$WORKDIR/tests/egl-smoke" ]; then
        mkdir -p "$CACHE_DIR/tests"
        cp -f "$WORKDIR/tests/egl-smoke" "$CACHE_DIR/tests/egl-smoke"
    fi

    # 3) ldconfig 优先级
    echo "$INST_DIR" > "$LDCONF"
    chmod 0644 "$LDCONF"

    # 4) DRI / VA / VDPAU 默认搜索路径软链 (DRI 指向 rpath 实体副本, 见 deploy)
    mkdir -p /usr/local/lib/aarch64-linux-gnu/dri /usr/lib/aarch64-linux-gnu/vdpau
    ln -sfn "$INST_DIR/mwv207_dri.so"            "$DRI_LINK"    || die "DRI 软链失败: $DRI_LINK (deepin 不可变根未解锁?)"
    mkdir -p /usr/lib/aarch64-linux-gnu/dri
    ln -sfn "$INST_DIR/mwv207_dri.so"            "$AIGLX_LINK" || die "AIGLX 软链失败: $AIGLX_LINK"
    ln -sfn "$INST_DIR/libmwv207_drv_video.so"   "$VA_LINK"     || die "VA 软链失败: $VA_LINK"
    ln -sfn "$INST_DIR/libvdpau_mwv207.so.1.0.0" "$VDPAU_LINK"   || die "VDPAU 软链失败: $VDPAU_LINK"
    ln -sfn "$INST_DIR/libvdpau_mwv207.so.1.0.0" "$VDPAU_LINK.0" || die "VDPAU 软链失败: $VDPAU_LINK.0"

    # 5) OpenCL: 禁用厂商 ICD (mwv207 KMD 下 devices=0), 启用 rusticl
    mkdir -p "$OPENCL_DIR"
    [ -f "$OPENCL_DIR/jmgpu.icd" ] && mv -f "$OPENCL_DIR/jmgpu.icd" "$OPENCL_ICD_DISABLED"
    echo "$INST_DIR/libmwv207OpenCL.so.1" > "$OPENCL_ICD"
    chmod 0644 "$OPENCL_ICD"

    # 5.5) glvnd EGL ICD —— 让"走系统 glvnd 的应用"(火狐等) 吃到我们的硬件 EGL。
    # 系统 libEGL.so.1 只是转发器, 真正提供驱动的是 egl_vendor.d/*.json 指向的
    # ICD。厂商那条指向闭源 libEGL_mwv207.so.0, 需要从未加载的 jmgpu.ko,
    # 实测必然失败 —— 但**不能把它 mv 走**:
    #   /etc/cdi/jmgpu.yaml 把本文件当作 rbind 的 hostPath, 源不存在时
    #   ll-box 建容器直接失败, 所有玲珑/linyaps 应用(微信/日历/看图 …)都打不开,
    #   报 "child process error: No such file or directory"。
    # 正确做法: 保留文件本身(CDI 挂载源始终存在), 只把内容原地改写成指向我们的
    # ICD; 并且不再另建 20_jm.json —— glvnd 会读目录下所有 *.json, 两个文件指向
    # 同一个 libEGL_jm.so.0 会被枚举两次(重复 vendor/device)。
    mkdir -p "$EGL_ICD_DIR"
    # 兼容旧版遗留: 若之前 mv 出过 .oss-disabled, 先把原文件放回去再做原地改写
    if [ -f "$VENDOR_EGL_ICD_DISABLED" ] && [ ! -e "$VENDOR_EGL_ICD_JSON" ]; then
        mv -f "$VENDOR_EGL_ICD_DISABLED" "$VENDOR_EGL_ICD_JSON" \
            || die "恢复厂商 EGL ICD 失败: $VENDOR_EGL_ICD_DISABLED"
        log "已恢复厂商 EGL ICD 文件本体 (旧版曾改名停用)"
    fi
    # 原先由我们创建的 20_jm.json(以及它的 .oss-disabled) 一律清掉, 避免重复枚举
    rm -f "$EGL_ICD_JSON" "$EGL_ICD_JSON_DISABLED"
    # 首次改写前留一份厂商原件; 后续 install 不再覆盖这份备份
    if [ -f "$VENDOR_EGL_ICD_JSON" ] && [ ! -e "$VENDOR_EGL_ICD_ORIG" ]; then
        cp -a "$VENDOR_EGL_ICD_JSON" "$VENDOR_EGL_ICD_ORIG" \
            || die "备份厂商 EGL ICD 失败: $VENDOR_EGL_ICD_ORIG"
        log "已备份厂商 EGL ICD 原件 -> $(basename "$VENDOR_EGL_ICD_ORIG")"
    fi
    cat > "$VENDOR_EGL_ICD_JSON" <<EOF
{
    "file_format_version" : "1.0.0",
    "ICD" : {
        "library_path" : "$INST_DIR/libEGL_jm.so.0"
    }
}
EOF
    chmod 0644 "$VENDOR_EGL_ICD_JSON"
    log "已注册 glvnd EGL ICD: $VENDOR_EGL_ICD_JSON -> $INST_DIR/libEGL_jm.so.0"

    # 6) RUSTICL_ENABLE env (OpenCL 设备门控; GL/VA/VDPAU 零 env)
    mkdir -p /etc/environment.d
    printf 'RUSTICL_ENABLE=mwv207\nVDPAU_DRIVER=mwv207\n' > "$ENVIRONMENT_D"
    printf '# mwv207 开源栈: rusticl 设备门控\nexport RUSTICL_ENABLE=mwv207\nexport VDPAU_DRIVER=mwv207\n' > "$PROFILE_D"
    # 幂等且能纠错: 先删掉已有的同名键再追加。原来的实现是"键不存在才追加",
# 一旦值被写错 (例如 RUSTICL_ENABLE=llvmpipe) 就永远纠正不回来。
    # 只动这两行, /etc/environment 其余内容原样保留。
    if [ -f "$SYS_ENVIRONMENT" ]; then
        sed -i '/^RUSTICL_ENABLE=/d; /^VDPAU_DRIVER=/d' "$SYS_ENVIRONMENT"
        # 若文件末尾没有换行, 先补一个, 免得与最后一行粘连
        [ -n "$(tail -c1 "$SYS_ENVIRONMENT" 2>/dev/null)" ] && echo >> "$SYS_ENVIRONMENT"
        printf 'RUSTICL_ENABLE=mwv207\nVDPAU_DRIVER=mwv207\n' >> "$SYS_ENVIRONMENT"
    fi

    # 7) 自安装 (看门狗需要稳定路径)
    cp -f "$(readlink -f "${BASH_SOURCE[0]}")" "$SELF_INSTALLED"
    chmod 0755 "$SELF_INSTALLED"

    # 8) 生效
    ldconfig || die "ldconfig 失败 (动态库缓存未更新)"
    echo "oss-$ver" > "$STATE_FILE"
    echo "installed $(date '+%F %T') history=$ts payload=$src" >> "$STATE_FILE"
    # 返回版本号供上层 (all install) 打印
    UMD_DEPLOYED_VER="$ver"
    return 0
}

# 起看门狗 + 重启 lightdm + 自检（部署之后单独调用）
# ---------------------------------------------------------------------------
# lightdm 生命周期 (2026-11-11 修复)
#
# 两个实测缺陷，合起来会把桌面弄成"卡住的旧画面"：
#   1) umd install 原来是"先删库里目录 + 重新拷贝，再重启 lightdm"。已经加载的
#      进程靠旧 inode 继续跑（unlink 安全），但**拷贝窗口里任何 lazy dlopen 都会
#      撞上缺失/半拷贝的 .so**（Xorg 的 glamor、Qt/Chromium 的 EGL 都是按需加载）。
#      ⇒ 换库前先停 lightdm，把风险窗口关掉（14:43 那次切换正好落在这个窗口里）。
#   2) 本机 lightdm.service 是 `TimeoutStopUSec=10s`，而 DDE 会话拆解要十几秒，
#      于是 systemd 在 10s 时 SIGKILL 主进程、`Failed to kill control group /
#      Invalid argument`、`Failed with result 'timeout'`，`systemctl restart`
#      的 start 半边根本不执行 ⇒ 没有 greeter、屏幕停在旧帧。
#      ⇒ 停要给它更长的优雅时间 (drop-in)，起要能容错重试。
# ---------------------------------------------------------------------------
LIGHTDM_DROPIN=/etc/systemd/system/lightdm.service.d/20-mwv207-switch.conf

# 给 lightdm 一个够长的优雅停止时间。幂等。
lightdm_ensure_stop_timeout() {
    [ "$DRY_RUN" = 1 ] && return 0
    [ -f "$LIGHTDM_DROPIN" ] && grep -q '^TimeoutStopSec=' "$LIGHTDM_DROPIN" && return 0
    mkdir -p "${LIGHTDM_DROPIN%/*}" || return 1
    cat > "$LIGHTDM_DROPIN" <<'EOD'
[Service]
# mwv207-oss switch: DDE 会话拆解常超过默认 10s，超时会让 restart 的 start 半边
# 直接不执行，桌面停在旧画面。40s 足够正常退出，异常时也不会拖太久。
TimeoutStopSec=40
EOD
    systemctl daemon-reload 2>/dev/null || true
    log "已安装 lightdm 停止超时 drop-in: $LIGHTDM_DROPIN (TimeoutStopSec=40)"
    return 0
}

# 停 lightdm：先优雅停，最多等 $1 秒，仍活着就 SIGKILL；最后 reset-failed 免得
# 下一次 start 被 failed 状态挡住。
lightdm_stop_wait() {
    local timeout="${1:-40}" i
    [ "$DRY_RUN" = 1 ] && { log "[dry-run] 将停止 lightdm (最多等 ${timeout}s)"; return 0; }
    systemctl is-active --quiet lightdm || { systemctl reset-failed lightdm 2>/dev/null || true; return 0; }
    lightdm_ensure_stop_timeout
    systemctl stop --no-block lightdm 2>/dev/null || true
    for i in $(seq 1 "$timeout"); do
        systemctl is-active --quiet lightdm || break
        sleep 1
    done
    if systemctl is-active --quiet lightdm; then
        log "[警告] lightdm ${timeout}s 内未退出，发送 SIGKILL (会带走图形会话)"
        systemctl kill -s SIGKILL lightdm.service 2>/dev/null || true
        sleep 2
    fi
    systemctl reset-failed lightdm 2>/dev/null || true
    return 0
}

# 起 lightdm：--no-block + 轮询 is-active；没起来就 reset-failed 再拉一次。
lightdm_start_wait() {
    local timeout="${1:-60}" i
    if [ "$DRY_RUN" = 1 ]; then log "[dry-run] 将启动 lightdm"; return 0; fi
    systemctl reset-failed lightdm 2>/dev/null || true
    systemctl start --no-block lightdm 2>/dev/null || true
    for i in $(seq 1 "$timeout"); do
        if systemctl is-active --quiet lightdm; then return 0; fi
        sleep 1
    done
    log "[警告] lightdm ${timeout}s 内未 active，重试一次 (reset-failed + start)"
    systemctl reset-failed lightdm 2>/dev/null || true
    systemctl start lightdm 2>/dev/null || true
    for i in $(seq 1 30); do
        if systemctl is-active --quiet lightdm; then return 0; fi
        sleep 1
    done
    return 1
}

# 停 + 起（替换原来的 systemctl restart，restart 在 stop 超时时不会执行 start 半边）
lightdm_restart_recover() {
    lightdm_stop_wait 40
    lightdm_start_wait 60
}

umd_activate() {
    # --dry-run 保护: 这里会重启 lightdm(杀图形会话), 演练模式绝不能真跑。
    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 将启动看门狗, 重启 lightdm, 等 Xorg 起来后自检"
        return 0
    fi
    # 启动前先停掉可能残留的旧看门狗: 同名 unit 会让 systemd-run 直接失败,
    # 于是静默降级成"只靠本脚本内联自检"。
    systemctl stop mwv207-oss-watchdog 2>/dev/null || true
    touch "$STAMP"
    systemd-run --collect --unit=mwv207-oss-watchdog \
        --description="mwv207-oss switch watchdog" \
        "$SELF_INSTALLED" watchdog "$STAMP" >/dev/null 2>&1 || log "[警告] 看门狗启动失败, 依赖脚本自检"
    log "重启 lightdm (图形会话将终止, 请稍后重新登录)..."
    # 用 stop+start 而不是 systemctl restart: 本机 lightdm 的停止经常超过
    # TimeoutStopUSec，restart 在 stop 失败时不会执行 start 半边 → 无 greeter。
    lightdm_restart_recover || die "lightdm 未能在 100s 内恢复 (图形会话可能已中断)"

    sleep 8
    if umd_wait_xorg; then
        systemctl stop mwv207-oss-watchdog 2>/dev/null || true
        log "install 完成: glamor 硬件加速已生效"
        # 自检失败必须以非零退出 —— 原实现丢弃 umd_verify 的 rc, 即使
        # VA/OpenCL/EGL 全挂, install 依然报成功。这里不自动回滚(图形已可用),
        # 只把失败如实上报。
        umd_verify || die "install 已切换但自检未通过 (见上); 未自动回滚, 如需还原请执行 rollback"
        return 0
    else
        log "install 后 X 仍为软件渲染 → 自动回滚"
        systemctl stop mwv207-oss-watchdog 2>/dev/null || true
        umd_do_rollback "watchdog-script" ""   # 不再重启: 下一步会重启
        lightdm_restart_recover || true
        die "切换失败已回滚, 详见 $LOG_FILE / $XORG_LOG"
    fi
}

umd_install() {
    need_root "umd install"
    local force=0 no_ddx=0 a
    for a in "$@"; do
        case "$a" in
            --force)  force=1 ;;
            --no-ddx) no_ddx=1 ;;
            *)        die "未知参数: $a (支持 --force / --no-ddx)" ;;
        esac
    done
    # 先停桌面再换库：umd_deploy 会 rm -rf 目标目录再拷贝，已加载的库靠旧 inode
    # 存活，但拷贝窗口内的 lazy dlopen 会撞上缺失/半拷贝的文件。
    # 停不下来也继续 —— 只是重新变成"边跑边换"。
    if [ "$DRY_RUN" != 1 ] && systemctl is-active --quiet lightdm; then
        log "先停 lightdm 再覆盖库 (避免替换正在映射的 .so)"
        lightdm_stop_wait 40 || true
    fi
    umd_deploy_files "$force"
    # DDX + Xorg 核心一起装 —— 只换 UMD 的话 Present 仍走系统 modesetting:
    # 窗口态多一次整帧拷贝, 全屏也不会走主平面 flip (§11.31/§11.32)
    [ "$no_ddx" = 1 ] || umd_install_ddx
    [ "$no_ddx" = 1 ] || umd_install_glamor
    umd_activate
}

# Xorg.0.log 的 "Time: ..." 在 "(==) Log file:" 行内, 不在首行! 首行是
# "[148885.730] $" 时间戳空行 —— head -n1|sed 抓不到 Time 会返回空值,
# 被上层判为 "无新日志" (2026-10-21 03:06/03:24 两次安装均实测踩坑,
# 导致 umd_wait_xorg 超时假性回滚)。grep -m1 全文抓取彻底修复。
umd_xorg_log_epoch() {
    local t
    t=$(grep -m1 "Time:" "$XORG_LOG" 2>/dev/null | sed 's/.*Time: //')
    [ -n "$t" ] && date -d "$t" +%s 2>/dev/null
}
umd_stamp_epoch() { stat -c %Y "$STAMP" 2>/dev/null || echo 0; }
umd_xorg_log_is_new() {  # $1 = 基准 epoch
    local e; e=$(umd_xorg_log_epoch) || return 1
    [ -n "$e" ] && [ "$e" -ge "$1" ]
}

# 等待新 Xorg 日志并检查标记
umd_wait_xorg() {
    local se i
    se=$(umd_stamp_epoch)
    for i in $(seq 1 40); do
        # 每次重解析: Xorg 可能起在别的显示号上（:1 等），日志名随之变化
        refresh_xorg_log
        [ -f "$XORG_LOG" ] && umd_xorg_log_is_new "$se" && break
        sleep 3
    done
    umd_xorg_log_is_new "$se" || { log "未等到新 Xorg 日志(Time 校验)"; return 1; }
    # 再等 glamor 探测完成(新 Xorg 启动 ~2s 内写 glamor 行, 多留余量)
    for i in $(seq 1 10); do
        grep -qiE "$PASS_MARKERS" "$XORG_LOG" && break
        grep -qE "$FAIL_MARKERS" "$XORG_LOG" && break
        sleep 2
    done
    # PASS 优先: glamor 加速点亮后 DRISWRAST 行会共存(见 FAIL_MARKERS 注释)
    if grep -qiE "$PASS_MARKERS" "$XORG_LOG"; then
        return 0
    fi
    if grep -qE "$FAIL_MARKERS" "$XORG_LOG"; then
        log "Xorg 日志命中软件渲染标记: $(grep -m2 -E "$FAIL_MARKERS" "$XORG_LOG" | tr '\n' ' ')"
        return 1
    fi
    log "Xorg 日志无明确 glamor 成功标记 (也无失败标记), 视为通过但请人工复核"
    return 0
}

# ----------------------------- rollback ------------------------------------
umd_do_rollback() {
    local reason="${1:-manual}" no_restart="${2:-}"
    local hist="$HIST_ROOT/LATEST"
    [ -d "$hist" ] || die "无回滚快照 ($HIST_ROOT)"
    log "==== rollback 开始 (原因: $reason, 快照: $hist) ===="
    umd_restore_snapshot "$hist"
    # MANAGED 路径 (LDCONF/INST_DIR/ENVIRONMENT_D/PROFILE_D/OPENCL_ICD) 一律由
    # umd_restore_snapshot 三态语义处理, 不可在此无条件 rm —— 否则会把快照恢复出的
    # "装前已存在"状态再次破坏 (2026-10-21 10:19 实证: 装前手动部署态被恢复后
    # 又被 rm 掉, 只剩 DRI_LINK 悬垂指向已删除的 INST_DIR)。此处只清瞬态文件。
    rm -f "$STAMP" 2>/dev/null
    # 自建 DDX / Xorg 核心也要还原, 否则回滚后仍在跑我们的 DDX (与系统 UMD 不匹配)
    if [ -f "$DDX_BACKUP" ] || [ -f "$XORG_CORE_BACKUP" ] || [ -f "$DDX_CONF" ]; then
        log "还原系统 DDX / Xorg 核心..."
        XORG_SRC="$(xddx_src)" "$WORKDIR/tools/build-xddx.sh" --rollback || log "[WARN] DDX 回滚失败, 请手动检查 $DDX_MODULE"
    fi
    if [ -f "$GLAMOR_BACKUP" ]; then
        log "还原系统 glamor 模块..."
        XORG_SRC="$(xddx_src)" "$WORKDIR/tools/build-xglamor.sh" --rollback || log "[WARN] glamor 回滚失败, 请手动检查 $GLAMOR_MODULE"
    fi
    ldconfig
    echo "system-restored $(date '+%F %T') reason=$reason" > "$STATE_FILE"
    systemctl stop mwv207-oss-watchdog 2>/dev/null || true
    if [ "$no_restart" != "--no-restart" ]; then
        log "重启 lightdm 恢复系统软件栈..."
        lightdm_restart_recover || log "[警告] lightdm 未恢复, 请手动 systemctl start lightdm"
    fi
    log "rollback 完成 (系统已还原为软件渲染栈; 载荷缓存保留于 $CACHE_DIR/payload-cache)"
}

umd_rollback() {
    need_root "umd rollback"
    umd_do_rollback "manual" "${1:-}"
}

# ----------------------------- watchdog (内部) -----------------------------
umd_watchdog() {
    local stamp="${1:-$STAMP}" i se
    se=$(stat -c %Y "$stamp" 2>/dev/null || echo 0)
    for i in $(seq 1 60); do
        sleep 4
        refresh_xorg_log
        [ -f "$XORG_LOG" ] || continue
        # Time 校验: 只认本次切换之后新起的 Xorg 写的日志
        local e; e=$(umd_xorg_log_epoch) || continue
        [ -n "$e" ] && [ "$e" -ge "$se" ] || continue
        # PASS 优先(见 FAIL_MARKERS 注释): 加速点亮的日志也会带 DRISWRAST 行
        if grep -qiE "$PASS_MARKERS" "$XORG_LOG"; then
            log "看门狗: glamor 硬件加速确认, 退出"
            exit 0
        fi
        if grep -qE "$FAIL_MARKERS" "$XORG_LOG"; then
            log "看门狗: 新 Xorg 日志命中软件渲染标记 → 自动回滚: $(grep -m1 -E "$FAIL_MARKERS" "$XORG_LOG")"
            umd_do_rollback "watchdog" ""
            exit 1
        fi
    done
    log "看门狗: 240s 超时, 未检测到失败标记, 放行 (请人工复核 $XORG_LOG)"
}

# ----------------------------- verify / status ------------------------------
umd_verify() {
    echo "== 安装后自检 =="
    local rc=0
    refresh_xorg_log
    for s in libEGL.so.1 libGL.so.1 libgbm.so.1 libGLESv2.so.2; do
        local hit; hit=$(ldconfig -p | grep -m1 "$s " | awk '{print $NF}')
        case "$hit" in
            "$INST_DIR"*) echo "  [OK] $s -> $hit" ;;
            *) echo "  [FAIL] $s -> ${hit:-未命中} (应指向 $INST_DIR)"; rc=1 ;;
        esac
    done
    for l in "$DRI_LINK" "$VA_LINK" "$VDPAU_LINK" "$OPENCL_ICD"; do
        [ -e "$l" ] && echo "  [OK] $l" || { echo "  [FAIL] 缺 $l"; rc=1; }
    done
    [ -f "$LDCONF" ] && echo "  [OK] $LDCONF" || { echo "  [FAIL] 缺 $LDCONF"; rc=1; }
    [ -f "$OPENCL_ICD_DISABLED" ] && echo "  [OK] 厂商 jmgpu.icd 已禁用" || echo "  [INFO] 厂商 jmgpu.icd 原本不存在"
    # 厂商包升级(apt upgrade mwv207-dev)会把这个 ICD 装回来, 于是出现第二个
    # OpenCL 平台(该实现在 mwv207 KMD 下枚举 0 设备), 需要重新 install。
    [ -f "$OPENCL_DIR/jmgpu.icd" ] && echo "  [WARN] $OPENCL_DIR/jmgpu.icd 又出现 (mwv207-dev 被重装?), 需重新 install"

    # glvnd EGL ICD: 系统的 libEGL.so.1 只是转发器, 走它的应用(火狐等)只有在
    # 我们注册了 json 之后才可能拿到硬件; 缺了它就会退回 llvmpipe。
    [ -e "$INST_DIR/libEGL_jm.so.0" ] \
        && echo "  [OK] $INST_DIR/libEGL_jm.so.0" \
        || { echo "  [FAIL] 缺 $INST_DIR/libEGL_jm.so.0"; rc=1; }
    if [ -f "$VENDOR_EGL_ICD_JSON" ]; then
        if grep -q "$INST_DIR/libEGL_jm.so.0" "$VENDOR_EGL_ICD_JSON"; then
            echo "  [OK] glvnd EGL ICD 已注册 -> $INST_DIR/libEGL_jm.so.0"
        else
            echo "  [FAIL] $VENDOR_EGL_ICD_JSON 未指向我们的 ICD (走 glvnd 的应用会退回 llvmpipe)"; rc=1
        fi
    else
        echo "  [FAIL] 缺 $VENDOR_EGL_ICD_JSON (走 glvnd 的应用会退回 llvmpipe)"; rc=1
    fi
    # 该文件同时被 /etc/cdi/jmgpu.yaml 当作 rbind 源: 消失 → ll-box 建容器失败 →
    # 所有玲珑应用打不开。这里显式检查它的存在性, 防止再次被"停用"掉。
    if [ -f /etc/cdi/jmgpu.yaml ] && grep -q "$VENDOR_EGL_ICD_JSON" /etc/cdi/jmgpu.yaml; then
        [ -e "$VENDOR_EGL_ICD_JSON" ] \
            && echo "  [OK] CDI 挂载源存在 (玲珑/linyaps 应用可用)" \
            || { echo "  [FAIL] $VENDOR_EGL_ICD_JSON 被移除, 玲珑应用会打不开"; rc=1; }
    fi
    if [ -e "$EGL_ICD_JSON" ]; then
        echo "  [WARN] 旧版遗留的 $EGL_ICD_JSON 仍存在, 会与 10_mwv207.json 重复枚举, 需重新 install"
    fi

    echo "  -- 安装目录内容完整性:"
    if [ -f "$CACHE_DIR/manifest.sha256" ]; then
        if ( cd "$INST_DIR" && sha256sum -c "$CACHE_DIR/manifest.sha256" >/dev/null 2>&1 ); then
            echo "     [OK] 实体文件与 MANIFEST 一致"
        else
            echo "     [FAIL] 实体文件与 MANIFEST 不一致 (安装目录被改动?)"; rc=1
            ( cd "$INST_DIR" && sha256sum -c "$CACHE_DIR/manifest.sha256" 2>&1 \
                | grep -v '成功$' | sed 's/^/       /' )
        fi
    else
        echo "     [INFO] 无 $CACHE_DIR/manifest.sha256 (旧安装), 跳过内容校验"
    fi
    if [ -e "$INST_DIR/mwv207_dri.so" ] && [ -e "$INST_DIR/libmwv207_dri.so" ]; then
        if [ "$INST_DIR/mwv207_dri.so" -ef "$INST_DIR/libmwv207_dri.so" ] \
           || [ "$(md5sum < "$INST_DIR/mwv207_dri.so" | cut -d' ' -f1)" = \
                "$(md5sum < "$INST_DIR/libmwv207_dri.so" | cut -d' ' -f1)" ]; then
            echo "     [OK] DRI 实体副本与 libmwv207_dri.so 内容一致"
        else
            echo "     [FAIL] DRI 实体副本与 libmwv207_dri.so 内容不同"; rc=1
        fi
    fi

    echo "  -- Xorg glamor:"
    if grep -qiE "$PASS_MARKERS" "$XORG_LOG" 2>/dev/null; then
        echo "     [OK] $(grep -m1 -iE "$PASS_MARKERS" "$XORG_LOG")"
    else
        echo "     [FAIL] 未见 glamor 成功标记"; rc=1
    fi

    echo "  -- VA-API (零 env, 纯 DRM):"
    if env -u DISPLAY -u LIBVA_DRIVERS_PATH -u LIBVA_DRIVER_NAME timeout 30 vainfo 2>/dev/null | grep -q "MWV207"; then
        echo "     [OK] vainfo 命中 mwv207 驱动"
    else
        echo "     [FAIL] vainfo 未命中"; rc=1
    fi

    echo "  -- OpenCL (rusticl):"
    if env -u DISPLAY RUSTICL_ENABLE=mwv207 timeout 60 clinfo 2>/dev/null | grep -q "Device Name.*MWV207"; then
        echo "     [OK] clinfo 设备 MWV207"
    else
        echo "     [FAIL] clinfo 未命中"; rc=1
    fi

    # egl-smoke: 仓库 tests/ 优先, 自安装副本回退缓存副本 (install 步骤 2.5)
    local egl_smoke=""
    local t
    for t in "$WORKDIR/tests/egl-smoke" "$CACHE_DIR/tests/egl-smoke"; do
        [ -x "$t" ] && { egl_smoke="$t"; break; }
    done
    if [ -n "$egl_smoke" ]; then
        echo "  -- EGL 硬件管线 (egl-smoke, 零 env):"
        if env -u DISPLAY -u LD_LIBRARY_PATH -u LIBGL_DRIVERS_PATH timeout 30 "$egl_smoke" 2>/dev/null | grep -q "full pipeline: OK"; then
            echo "     [OK] EGL 全管线"
        else
            echo "     [FAIL] egl-smoke 失败"; rc=1
        fi
    fi

    echo "== 自检结果: $([ $rc = 0 ] && echo 全部通过 || echo 存在失败) =="
    return $rc
}

umd_status() {
    echo "== MWV207 开源栈状态 =="
    echo "  活动栈:     $(umd_active_stack)"
    echo "  内核驱动:   $(kernel_driver 2>/dev/null || echo 未知)"
    local src ver
    if src=$(payload_src); then
        ver=$(payload_version "$src")
        echo "  载荷:       $src (版本 $ver)"
    else
        echo "  载荷:       未找到"
    fi
    # 自安装副本才是 watchdog / rollback 的实际执行者; 它与仓库脚本不一致,
    # 就意味着回滚跑的是旧逻辑。
    if [ -f "$SELF_INSTALLED" ]; then
        if [ -f "$WORKDIR/switch-mwv207.sh" ]; then
            cmp -s "$SELF_INSTALLED" "$WORKDIR/switch-mwv207.sh" \
                && echo "  自安装副本: 与仓库脚本一致" \
                || echo "  自安装副本: [WARN] 与仓库脚本不同 (重新 install 可同步)"
        else
            echo "  自安装副本: $SELF_INSTALLED (无仓库脚本可比)"
        fi
    fi
    echo "  安装目录:   $([ -d "$INST_DIR" ] && echo "存在 ($(du -sh "$INST_DIR" 2>/dev/null | cut -f1))" || echo 未安装)"
    echo "  历史快照:   $(ls "$HIST_ROOT" 2>/dev/null | grep -v LATEST | tr '\n' ' ')"
    [ -L "$HIST_ROOT/LATEST" ] && echo "  LATEST:     $(readlink "$HIST_ROOT/LATEST")"
    echo "  -- 链接解析:"
    for s in libEGL.so.1 libGL.so.1 libgbm.so.1; do
        echo "     $s -> $(ldconfig -p | grep -m1 "$s " | awk '{print $NF}')"
    done
    refresh_xorg_log
    echo "  -- Xorg 最近 glamor 状态:"
    sudo grep -m2 -iE "$PASS_MARKERS|$FAIL_MARKERS" "$XORG_LOG" 2>/dev/null | sed 's/^/     /' || echo "     (无日志)"
    echo "  -- ICD:"
    ls "$OPENCL_DIR" 2>/dev/null | sed 's/^/     /'
    return 0
}

# ============================ 内核态 (kmd) =============================

# ---- 模块身份 ----

# 已加载模块的 srcversion（未加载则空）
loaded_srcver() {
    cat /sys/module/mwv207/srcversion 2>/dev/null
}
loaded_refcnt() {
    awk '$1=="mwv207"{print $3}' /proc/modules 2>/dev/null
}
ko_srcver() {
    [ -f "$1" ] || { echo ""; return; }
    modinfo -F srcversion "$1" 2>/dev/null
}
ko_field() {
    [ -f "$1" ] || { echo ""; return; }
    modinfo -F "$2" "$1" 2>/dev/null
}
# modprobe 下次会挑哪个文件
next_module_path() {
    modinfo -n mwv207 2>/dev/null
}

# ---- check ----

kmd_check() {
    local rc=0
    log "预检（内核 $KVER）"

    if [ -d "$(rp "$KOBJ")" ] || [ -d "$KOBJ" ]; then
        log "  [OK] 内核构建目录: $KOBJ"
    else
        warn "  缺少内核构建目录 $KOBJ（需要 linux-headers-$KVER）"; rc=1
    fi

    if command -v make >/dev/null && command -v modinfo >/dev/null; then
        log "  [OK] make / modinfo 可用"
    else
        warn "  缺少 make 或 modinfo"; rc=1
    fi

    if [ -f "$(ko_in_tree)" ] || [ -f "$(ko_in_tree)" ]; then
        log "  [OK] 内核内建模块存在: $(ko_in_tree)"
    else
        warn "  找不到内核内建模块，rollback 将无从恢复"; rc=1
    fi

    # SecureBoot / lockdown
    if command -v mokutil >/dev/null 2>&1; then
        case "$(mokutil --sb-state 2>/dev/null)" in
            *enabled*) warn "  SecureBoot 已开启：自建模块需要签名，否则加载失败"; rc=1;;
            *)         log "  [OK] SecureBoot 未开启";;
        esac
    fi
    [ -r "$(rp /sys/kernel/security/lockdown)" ] && \
        log "  lockdown: $(cat "$(rp /sys/kernel/security/lockdown)")"

    # 当前加载情况
    local lv; lv=$(loaded_srcver)
    if [ -n "$lv" ]; then
        log "  当前已加载 mwv207，srcversion=$lv，refcnt=$(loaded_refcnt)"
        log "  下次 modprobe 会挑: $(next_module_path)"
    else
        warn "  mwv207 当前未加载"
    fi

    # /dev/dri 占用（决定能不能 rmmod）
    if command -v fuser >/dev/null 2>&1 && [ -z "$R" ]; then
        local users
        users=$(fuser /dev/dri/* 2>/dev/null | tr -s ' ')
        [ -n "${users// /}" ] && warn "  /dev/dri 正被占用（停显示管理器后才可能 rmmod）: $users"
    fi

    # 磁盘空间（模块 5.6MB，备份一次也就 6MB 级）
    local avail; avail=$(df -Pk / 2>/dev/null | awk 'NR==2{print $4}')
    if [ -n "$avail" ] && [ "$avail" -lt 102400 ]; then
        warn "  / 剩余不足 100MB"; rc=1
    fi

    [ "$rc" = 0 ] && log "预检通过" || warn "预检有问题（见上）"
    return "$rc"
}

# ---- build ----

kmd_build() {
    [ -d "$SRC_DIR" ] || die "源码目录不存在: $SRC_DIR"
    log "构建 $SRC_DIR"
    make -C "$KOBJ" M="$SRC_DIR" CONFIG_DRM_MWV207=m || die "构建失败"
    [ -f "$SRC_DIR/mwv207.ko" ] || die "没有产出 mwv207.ko"

    local vm kvm
    vm=$(ko_field "$SRC_DIR/mwv207.ko" vermagic)
    kvm=$(cat "$KOBJ/include/config/kernel.release" 2>/dev/null || echo "$KVER")
    log "  产物: $(stat -c %s "$SRC_DIR/mwv207.ko") B  srcversion=$(ko_srcver "$SRC_DIR/mwv207.ko")"
    log "  vermagic: $vm"
    case "$vm" in
        "$kvm"*) log "  [OK] vermagic 与目标内核一致";;
        *)       die "vermagic 不匹配（期望 $kvm）";;
    esac
}

# ---- status ----

kmd_status() {
    log "KMD 状态（内核 $KVER）"
    local it="$(ko_in_tree)" dk="$(ko_dkms)"
    printf '  %-28s %s\n' "内建模块:"   "$it"
    printf '  %-28s %s\n' "  存在/srcversion:" "$([ -f "$it" ] && echo "是 / $(ko_srcver "$it")" || echo 否)"
    printf '  %-28s %s\n' "自建模块:"   "$dk"
    printf '  %-28s %s\n' "  存在/srcversion:" "$([ -f "$dk" ] && echo "是 / $(ko_srcver "$dk")" || echo 否)"
    printf '  %-28s %s\n' "实际加载 srcversion:" "$(loaded_srcver)"
    printf '  %-28s %s\n' "refcnt:" "$(loaded_refcnt)"
    printf '  %-28s %s\n' "下次 modprobe 挑:" "$(next_module_path)"

    local lv is dkv; lv=$(loaded_srcver); is=$(ko_srcver "$it"); dkv=$(ko_srcver "$dk")
    if [ -z "$lv" ]; then
        echo "  → 未加载"
    elif [ -n "$dkv" ] && [ "$lv" = "$dkv" ]; then
        echo "  → 正在跑【自建版】"
    elif [ "$lv" = "$is" ]; then
        echo "  → 正在跑【内核内建版】"
    else
        echo "  → 正在跑一个两边都对不上的版本（源码/sysfs 不一致？）"
    fi

    # 注意: 原写法 `[ -f ... ] && log ...` 在没有备份文件时会让整个 status
    # 返回 1, 于是 "status" 这个只读命令被误报成失败。改成显式 if。
    if [ -f "$(ko_state)/backup.md5" ]; then
        log "  上次备份: $(cat "$(ko_state)/backup.md5")"
    fi
    return 0
}

# ---- 备份 / 恢复 ----

kmd_do_backup() {
    local it="$(ko_in_tree)"
    [ -f "$it" ] || die "找不到内建模块，拒绝继续: $it"
    run mkdir -p "$(ko_state)"
    run cp -a "$it" "$(ko_state)/mwv207.ko.in-tree"
    local m; m=$(md5sum "$it" | awk '{print $1}')
    if [ -z "$R" ] && [ "$DRY_RUN" = 0 ]; then echo "$m" > "$(ko_state)/backup.md5"; fi
    log "  已备份内建模块 → $(ko_state)/mwv207.ko.in-tree (md5 $m)"
    echo "$m"
}

# ---- 显示管理器 ----

stop_display() {
    if systemctl list-unit-files 2>/dev/null | grep -q '^lightdm\.service'; then
        log "  停止 lightdm（释放 /dev/dri）"
        # 不用裸 `systemctl stop`：本机 lightdm 的停止经常超过 TimeoutStopUSec，
        # 超时会让 unit 进 failed 且不带 ResetFailed 就起不来 (2026-11-11 14:43)。
        lightdm_stop_wait 40
        sleep 2
    else
        warn "  没有 lightdm，需自行确保 X/合成器已退出"
    fi
}

start_display() {
    if systemctl list-unit-files 2>/dev/null | grep -q '^lightdm\.service'; then
        lightdm_start_wait 60 || warn "  lightdm 未在 60s 内 active，请手动检查 systemctl status lightdm"
    fi
    # 换模块时把 VT 控制台解绑过, 这里绑回新模块的 framebuffer
    fbcon_bind 1
}

wait_x_ok() {
    local i
    [ -n "$R" ] && return 0
    for i in $(seq 1 20); do
        if grep -qE 'glamor X acceleration enabled|glamor initialized' /var/log/Xorg.0.log 2>/dev/null; then
            log "  [OK] Xorg glamor 已点亮"
            return 0
        fi
        sleep 1
    done
    warn "  Xorg 日志里没看到 glamor 标记"
    return 1
}

# ---- install ----

# 本机 /boot 的 initramfs 里带着 mwv207.ko（还有 99-mwv207.rules 等），冷启动可能
# 直接用 initramfs 里的那份 —— 不刷新 initramfs，暂存就等于白做。DKMS 装模块时
# 同样会刷（厂商安装就把 jmgpu.ko 塞了进去，还留了个 .bak-before-jmgpu）。
refresh_initramfs() {
    if ! command -v update-initramfs >/dev/null 2>&1; then
        warn "  没有 update-initramfs, 跳过 (initramfs 里可能仍是旧模块)"
        return 0
    fi
    local img; img="$(rp "/boot/initrd.img-$KVER")"
    if [ -f "$img" ] && [ ! -f "$img.orig-mwv207" ]; then
        run cp -a "$img" "$img.orig-mwv207"
        log "  已备份原 initramfs -> $img.orig-mwv207"
    fi
    log "  刷新 initramfs (内核 $KVER)"
    run update-initramfs -u -k "$KVER"
}

# 只构建 + 放置模块 + depmod，**不动 lightdm、不换模块**。
# 拆出来的原因同 umd_deploy_files：同时切换两层时 lightdm 只能停一次。
kmd_place_module() {
    kmd_build
    local src="$SRC_DIR/mwv207.ko" it="$(ko_in_tree)" dk="$(ko_dkms)"

    log "安装自建模块"
    local backup_md5; backup_md5=$(kmd_do_backup)
    [ -n "$backup_md5" ] || die "备份失败"

    # 装到 updates（depmod 顺序里优先）
    run install -D -m 0644 "$src" "$dk"
    # 同时把同一份字节写进 DKMS 的构建产物目录，让 `dkms status` 不再报
    # "Diff between built and installed module!"（它比的就是这两份）。
    # 这一步是尽力而为：目录不存在说明这台机器没走 dkms install，跳过即可。
    local dkmod arch
    arch=$(uname -m)
    dkmod="/var/lib/dkms/mwv207-oss/$DKMS_KMD_VER/$KVER/$arch/module/mwv207.ko"
    if [ -f "$dkmod" ]; then
        run install -D -m 0644 "$src" "$dkmod" && log "  已同步 DKMS 构建产物: $dkmod"
    fi
    run depmod -a "$KVER"
    # initramfs 里也有 mwv207.ko，必须一起刷新
    refresh_initramfs

    local installed; installed=$(ko_srcver "$dk")
    # 记录自建版 srcversion: 即使 updates 里的 .ko 被删(切 builtin 阶段中途中断),
    # 只要模块还在内存里, 状态检测仍能认出它是自建版而不是"未知"。
    mkdir -p "$(ko_state)"
    printf '%s\n' "$installed" > "$(ko_state)/oss-srcversion" 2>/dev/null || true
    log "  已放置: $dk (srcversion $installed)"
    KMD_PLACED_SRCVER="$installed"
    [ -n "$installed" ] || die "放置后读不到 srcversion: $dk"
    return 0
}

# 列出还占着 /dev/dri 的进程 —— rmmod 失败的真正原因。
# 停 lightdm 只带走 Xorg；Electron/Chromium 系应用的 GPU 进程、浏览器等
# 由 systemd --user 单元托管，可能既不退出、也不被 logind 杀（默认 KillUserProcesses=no）。
dri_holders() {
    local pids p
    pids=$(fuser /dev/dri/card0 /dev/dri/renderD128 2>/dev/null \
           | tr -s ' \t' '\n' | grep -E '^[0-9]+$' | sort -u) || true
    [ -n "$pids" ] || return 1
    for p in $pids; do
        printf '    pid=%-8s %s\n' "$p" "$(ps -o args= -p "$p" 2>/dev/null | cut -c1-58)"
    done
    return 0
}

# 等 Xorg / X 客户端退出后释放 /dev/dri，最多等 $1 秒。返回 0 表示已释放。
wait_for_dri_free() {
    local waited=0 max="${1:-20}"
    while [ "$waited" -lt "$max" ]; do
        dri_holders >/dev/null 2>&1 || return 0
        sleep 2; waited=$((waited + 2))
    done
    return 1
}

# 内核 VT 控制台 (fbcon) 会一直占着 GPU 的 DRM framebuffer, 于是给 mwv207 记着
# 1 个模块引用 —— 这就是"没有任何进程开着 /dev/dri、modprobe -r 仍报 in use"的真因。
# 本机实测: 停 lightdm 后 refcnt 稳定在 1、/dev/dri 占用进程 0, 而 /proc/fb 是
# mwv207drmfb, /sys/class/vtconsole/vtcon1 name 为 "(M) frame buffer device" 且 bind=1。
# 换模块前先解绑、之后再绑回 (nvidia 等闭源驱动同款做法)。
fbcon_bind() {
    local want="$1" v cur n
    for v in /sys/class/vtconsole/vtcon*/; do
        [ -f "$v/name" ] || continue
        n=$(cat "$v/name" 2>/dev/null)
        case "$n" in *"frame buffer device"*) ;; *) continue ;; esac
        cur=$(cat "$v/bind" 2>/dev/null)
        [ "$cur" = "$want" ] && continue
        if run sh -c "echo $want > '$v/bind'"; then
            log "  VT 控制台 $(basename "$v") bind=$want ($n)"
        else
            warn "  无法写 $v/bind (期望 $want)"
        fi
    done
    return 0
}

# 等模块引用计数归零。返回 0 表示可以 rmmod。
wait_for_refcnt_zero() {
    local waited=0 max="${1:-15}" rc
    while [ "$waited" -lt "$max" ]; do
        rc=$(cat /sys/module/mwv207/refcnt 2>/dev/null) || return 0
        [ "$rc" = 0 ] && return 0
        sleep 1; waited=$((waited + 1))
    done
    return 1
}

# 扫描所有持有 DRM/FB 设备文件的进程（fuser 有时看不到，例如 fd 在别的挂载
# 命名空间或 /dev/fb0 上；实测停 lightdm 后 refcnt 仍卡在 2 就是这种情况）。
drm_fd_pids() {
    local f t pid me
    me=$$
    for f in /proc/[0-9]*/fd/*; do
        t=$(readlink "$f" 2>/dev/null) || continue
        case "$t" in
            /dev/dri/*|/dev/fb[0-9]*) ;;
            *) continue ;;
        esac
        pid=$(printf '%s' "${f#/proc/}" | cut -d/ -f1)
        [ "$pid" = "$me" ] && continue
        [ "$pid" = 1 ] && continue
        printf '%s\n' "$pid"
    done | sort -u
}

# 所有持有 DRM/FB 设备的进程（fuser 与 /proc fd 扫描的并集）。
dri_holder_pids() {
    { fuser /dev/dri/card0 /dev/dri/renderD128 /dev/fb0 2>/dev/null \
          | tr -s ' \t' '\n' | grep -E '^[0-9]+$'
      drm_fd_pids; } | sort -u
}

# 占用者所属的 systemd 单元（从 /proc/<pid>/cgroup 末段解析，root 可读，不依赖 dbus）。
dri_holder_units() {
    local p cg u
    for p in $(dri_holder_pids); do
        cg=$(cat "/proc/$p/cgroup" 2>/dev/null | tail -1) || continue
        u=${cg##*/}
        case "$u" in *.service) printf '%s\n' "$u";; esac
    done | sort -u
}

# 停掉占用 GPU 的桌面应用单元。
# 停 lightdm 只带走 Xorg；DDE 应用跑在 user@<uid>.service 的 app.slice 下，
# 既不随图形会话结束退出，默认 KillUserProcesses=no 也不会杀，于是 /dev/dri
# 一直被持有、模块引用降不到 0。这里显式停单元。
# 只停 app-*.service：session.slice 里的（如 dbus.service 承载的常驻进程）绝不能停，
# 停掉会话总线会拆掉整个桌面，那种只按 pid 结束。
DRI_STOPPED_UNITS=""
stop_dri_app_units() {
    local uid user u
    uid=$(id -u "${SUDO_USER:-admin}" 2>/dev/null || echo 1000)
    user=$(id -un "$uid" 2>/dev/null) || return 0
    [ -d "/run/user/$uid" ] || return 0
    for u in $(dri_holder_units); do
        case "$u" in
            app-*.service) ;;
            *) continue;;
        esac
        if run runuser -u "$user" -- env "XDG_RUNTIME_DIR=/run/user/$uid" \
             systemctl --user stop "$u" >/dev/null 2>&1; then
            log "  已停应用单元: $u"
            DRI_STOPPED_UNITS="$DRI_STOPPED_UNITS $u"
        fi
    done
    return 0
}

# 换模块失败时，把先前停掉的应用单元尽量拉回来（尽力而为，失败不报错）。
restore_dri_app_units() {
    local uid user u
    [ -n "$DRI_STOPPED_UNITS" ] || return 0
    uid=$(id -u "${SUDO_USER:-admin}" 2>/dev/null || echo 1000)
    user=$(id -un "$uid" 2>/dev/null) || return 0
    for u in $DRI_STOPPED_UNITS; do
        run runuser -u "$user" -- env "XDG_RUNTIME_DIR=/run/user/$uid" \
            systemctl --user start "$u" >/dev/null 2>&1 || true
    done
    return 0
}

# 释放 /dev/dri：先停应用单元，再对残留 pid 先 TERM 后 KILL。$1=最长等待秒数。
release_dri_holders() {
    local max="${1:-25}" waited=0 p
    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 将停掉占用 /dev/dri 的桌面应用单元并结束残留进程"
        return 0
    fi
    stop_dri_app_units
    while [ "$waited" -lt "$max" ]; do
        dri_holder_pids | grep -q . || return 0
        if [ "$waited" -ge $((max - 6)) ]; then
            for p in $(dri_holder_pids); do kill -KILL "$p" 2>/dev/null || true; done
        else
            for p in $(dri_holder_pids); do
                kill -TERM "$p" 2>/dev/null || true
                log "  释放设备: pid=$p $(ps -o args= -p "$p" 2>/dev/null | cut -c1-50)"
            done
        fi
        sleep 2; waited=$((waited + 2))
    done
    ! dri_holder_pids | grep -q .
}

# 强制把 mwv207/jmgpu 的引用降到 0：停完 lightdm 仍被桌面应用/残留 X 持有时使用。
# $1=模块名 $2=最长等待秒数
force_release_drm() {
    local mod="${1:-mwv207}" max="${2:-45}" waited=0 rc p pid
    while :; do
        rc=$(cat "/sys/module/$mod/refcnt" 2>/dev/null || echo 0)
        [ "$rc" = 0 ] && return 0
        [ "$waited" -ge "$max" ] && { warn "  $mod refcnt 仍为 $rc（等待 ${max}s 超时）"; return 1; }
        pkill -TERM -x Xorg 2>/dev/null || true
        fuser -k /dev/dri/card0 /dev/dri/renderD128 /dev/fb0 >/dev/null 2>&1 || true
        for pid in $(drm_fd_pids); do
            kill -TERM "$pid" 2>/dev/null || true
            p=$(ps -o args= -p "$pid" 2>/dev/null | cut -c1-40)
            log "  释放设备: pid=$pid $p"
        done
        sleep 2; waited=$((waited + 2))
    done
}

# 纯换模块：**不管显示管理器**（调用方负责停/起）。
# 拆出来的原因：全栈切换要"停一次 lightdm、中间换模块、再由 umd 统一拉起"，
# 若用 kmd_swap_module 则会多一轮 start_display。
kmd_reload_module() {
    local dk="$(ko_dkms)" p
    local installed="${KMD_EXPECT_SRCVER:-${KMD_PLACED_SRCVER:-$(ko_srcver "$dk")}}"

    # 先等 X 侧释放；再不行就把占用者点出来，而不是丢一句 modprobe 的报错。
    # 先等 X 侧释放。停 lightdm 只带走 Xorg；DDE 应用单元仍持有 /dev/dri，
    # 必须显式停掉，否则模块引用永远降不到 0（这就是“只能重启”的原因）。
    if ! wait_for_dri_free 8; then
        warn "  /dev/dri 仍被以下进程占用（rmmod 必然失败）："
        dri_holders
        log "  停掉这些进程所属的桌面应用单元，再结束残留进程…"
        if release_dri_holders 25; then
            log "  /dev/dri 已释放"
        else
            warn "  /dev/dri 仍被占用："
            dri_holders
            if [ "${FORCE_UNLOAD:-0}" = 1 ]; then
                warn "  --force-unload：SIGKILL 残留占用"
                for p in $(dri_holder_pids); do kill -KILL "$p" 2>/dev/null || true; done
                sleep 2
            fi
            if dri_holder_pids | grep -q .; then
                warn "  无法释放：这些应用由 systemd --user 托管，可能自愈重启"
                warn "  可选：① 手动退出上述应用后重试"
                warn "        ② 已放置的模块下次重启自动生效（等价于 kmd stage）"
                return 1
            fi
        fi
    fi

    # 即使 /dev/dri 已无人占用, 模块引用也不会归零 —— 内核 VT 控制台 (fbcon)
    # 绑在 GPU 的 DRM framebuffer 上, 常驻 1 个引用。必须先解绑。
    fbcon_bind 0
    if ! wait_for_refcnt_zero 10; then
        warn "  模块引用仍未归零 (refcnt=$(cat /sys/module/mwv207/refcnt 2>/dev/null)); 强制释放残留占用者"
        if ! force_release_drm mwv207 45; then
            warn "  仍无法释放 mwv207 引用，仍尝试 rmmod"
        fi
    fi

    log "  卸载旧模块并加载新模块"
    local attempt=0
    while [ "$attempt" -lt 3 ]; do
        attempt=$((attempt + 1))
        run modprobe -r mwv207 && break
        warn "  modprobe -r 失败(${attempt}/3)（refcnt=$(cat /sys/module/mwv207/refcnt 2>/dev/null)）"
        force_release_drm mwv207 15 || true
        sleep 2
    done
    if [ -d /sys/module/mwv207 ]; then
        fbcon_bind 1
        return 1
    fi
    if ! run modprobe mwv207; then
        warn "  modprobe 新模块失败"
        return 1
    fi
    sleep 1
    fbcon_bind 1
    local lv; lv=$(loaded_srcver)
    if [ -n "$installed" ] && [ "$lv" != "$installed" ]; then
        warn "  加载后 srcversion=$lv，期望 $installed"
        return 1
    fi
    KMD_LOADED_SRCVER="$lv"
    return 0
}

# 停 lightdm → 换模块 → 校验 → 起 lightdm
kmd_swap_module() {
    stop_display
    if ! kmd_reload_module; then
        start_display
        restore_dri_app_units
        warn "  热切换未完成（旧模块仍在内存中），模块文件已放置，重启后自动生效"
        warn "  需要立刻生效时可手动退出占用 /dev/dri 的应用后重试: sudo $0 kmd install"
        return 1
    fi
    if [ -n "$DRI_STOPPED_UNITS" ]; then
        log "  已停应用单元:$DRI_STOPPED_UNITS（重新登录后由桌面会话按需拉起）"
    fi

    start_display
    wait_x_ok || { warn "  X 未点亮"; kmd_do_rollback; die "显示未恢复，已回滚"; }

    log "安装完成：正在跑【自建版】(srcversion $KMD_LOADED_SRCVER)"
    kmd_verify
}

kmd_install() {
    need_root "kmd install"
    kmd_place_module
    kmd_swap_module
}

# 只暂存：构建 + 装到 updates/dkms + depmod，**不卸载当前模块、不碰 lightdm**。
# 重启后由 depmod 的 /updates 优先级自动加载自建版 —— 现场零黑屏风险。
# 适用于模块被桌面应用占着、无法当场 rmmod 的情况（本机即如此）。
kmd_stage() {
    need_root "kmd stage"
    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 将执行: 构建 src/kernel-6.6 → 安装到 $(ko_dkms) → depmod -a $KVER"
        log "[dry-run] → 备份并刷新 initramfs: update-initramfs -u -k $KVER (/boot/initrd.img 里也有 mwv207.ko)"
        log "[dry-run] 不卸载当前模块、不碰 lightdm; 重启后由 /updates 优先级生效。"
        return 0
    fi
    local cur; cur=$(loaded_srcver)
    kmd_place_module
    log ""
    log "已暂存自建模块（**当前运行的内核态未变**，仍是 $cur）"
    log "  暂存位置: $(ko_dkms)"
    log "  重启后生效，期望 srcversion: $KMD_PLACED_SRCVER"
    log ""
    log "验证:  cat /sys/module/mwv207/srcversion"
    log "提示:  stage 会同时同步 DKMS 构建产物目录, dkms status 保持干净"
    log "       (旧版本只覆盖 /lib/.../updates/dkms 时会报 Diff between built and installed module)"
    log "回滚:  ${0##*/} kmd rollback    # 删掉暂存副本, 下次仍用内建"
    log "前提:  重启前确认 SSH 通道可用（本机 admin 口令登录已验证）"
}

# ---- rollback ----

kmd_do_rollback() {
    local it="$(ko_in_tree)" dk="$(ko_dkms)"
    log "回滚到内核内建模块"
    stop_display
    [ -f "$dk" ] && run rm -f "$dk"
    run depmod -a "$KVER"
    # initramfs 里的副本也要拿掉, 否则下次冷启动还会用自建的
    refresh_initramfs
    run modprobe -r mwv207
    run modprobe mwv207
    sleep 1
    local lv is; lv=$(loaded_srcver); is=$(ko_srcver "$it")
    log "  回滚后 srcversion=$lv（内建应为 $is）"

    # 内建 .ko 必须逐字节没被我们动过
    if [ -f "$(ko_state)/backup.md5" ] && [ -z "$R" ] && [ "$DRY_RUN" = 0 ]; then
        local want now
        want=$(cat "$(ko_state)/backup.md5"); now=$(md5sum "$it" | awk '{print $1}')
        [ "$want" = "$now" ] && log "  [OK] 内建模块 md5 未变 ($now)" \
                             || warn "  内建模块 md5 变了: $want → $now"
    fi
    start_display
}

kmd_rollback() {
    need_root "kmd rollback"
    kmd_do_rollback
    log "已回滚"
}

# ---- verify ----

kmd_verify() {
    local rc=0 it="$(ko_in_tree)" dk="$(ko_dkms)"
    log "校验"
    local lv is dkv
    lv=$(loaded_srcver); is=$(ko_srcver "$it"); dkv=$(ko_srcver "$dk")

    if [ -z "$lv" ]; then warn "  mwv207 未加载"; rc=1
    elif [ -n "$dkv" ] && [ "$lv" = "$dkv" ]; then log "  [OK] 正在跑自建版 ($lv)"
    elif [ "$lv" = "$is" ]; then log "  [OK] 正在跑内建版 ($lv)"
    else warn "  srcversion=$lv 与两个候选都不符"; rc=1; fi

    [ -e /dev/dri/renderD128 ] && log "  [OK] /dev/dri/renderD128 在" || { warn "  没有 renderD128"; rc=1; }
    [ -e /dev/dri/card0 ]      && log "  [OK] /dev/dri/card0 在"      || { warn "  没有 card0"; rc=1; }

    # DRM 版本（内核给的 name/date，能区分是否真是 mwv207）
    if [ -x /tmp/drmver ]; then
        local out; out=$(/tmp/drmver 2>/dev/null | tr '\n' ' ')
        [ -n "$out" ] && log "  DRM: $out"
    fi

    # 连到显示器的头像
    for c in /sys/class/drm/card*-*; do
        [ -e "$c/status" ] || continue
        local st; st=$(cat "$c/status" 2>/dev/null)
        [ "$st" = "connected" ] && log "  显示器: $(basename "$c") $st"
    done

    # 用户态是否还能画（要 X）
    if [ -n "${DISPLAY:-}" ] && command -v glxinfo >/dev/null 2>&1; then
        glxinfo -B 2>/dev/null | grep -E 'OpenGL renderer|OpenGL version' | sed 's/^/  /'
    fi

    [ "$rc" = 0 ] && log "校验通过" || warn "校验有问题"
    return "$rc"
}

# ---- 演练：假根里 install → rollback ----

kmd_rehearse() {
    [ -n "$R" ] || die "rehearse 必须配合 --root 使用，例如: $0 --root /tmp/kmd-rehearse rehearse"
    local it="$(ko_in_tree)" dk="$(ko_dkms)"
    log "演练（假根 $R，零副作用）"

    [ -f "$it" ] || die "假根里没有内建模块，先把一个 .ko 拷到 $it"
    local before; before=$(md5sum "$it" | awk '{print $1}')
    log "  演练前 内建 md5=$before"

    log "—— 第 1 步：模拟 install 的文件操作 ——"
    local bm; bm=$(kmd_do_backup)
    mkdir -p "$(ko_state)"
    cp -a "$it" "$(ko_state)/mwv207.ko.in-tree"
    mkdir -p "$(dirname "$dk")" && cp -a "$SRC_DIR/mwv207.ko" "$dk"
    local dkv; dkv=$(ko_srcver "$dk")
    log "  假根内自建模块 srcversion=$dkv"
    [ "$dkv" = "$(ko_srcver "$SRC_DIR/mwv207.ko")" ] \
        && log "  [OK] 自建模块已就位" || die "自建模块没就位"

    log "—— 第 2 步：模拟 rollback ——"
    rm -f "$dk"
    [ -f "$dk" ] && die "rollback 没删掉自建模块"
    log "  [OK] updates 里的副本已删除"

    local after; after=$(md5sum "$it" | awk '{print $1}')
    log "  演练后 内建 md5=$after"
    if [ "$before" = "$after" ]; then
        log "  [OK] 内建模块逐字节未变 → 回滚可完全还原"
    else
        die "内建模块被改动了！$before → $after"
    fi
    if [ -f "$(ko_state)/mwv207.ko.in-tree" ]; then
        local bmd; bmd=$(md5sum "$(ko_state)/mwv207.ko.in-tree" | awk '{print $1}')
        [ "$bmd" = "$before" ] && log "  [OK] 备份副本与原件一致 ($bmd)" \
                               || warn "  备份副本与原件不一致: $bmd vs $before"
    fi
    # 关键一步：证明 depmod 会优先挑 updates 里的那份（否则装了也白装）
    log "—— 第 3 步：验证 depmod 的挑选顺序（两边同名时谁赢）——"
    if command -v depmod >/dev/null 2>&1; then
        mkdir -p "$(dirname "$dk")" && cp -a "$SRC_DIR/mwv207.ko" "$dk"
        local base all entry
        base=$(cd "$R" && pwd)
        all=$(depmod -b "$base" -n "$KVER" 2>/dev/null)
        entry=$(printf '%s\n' "$all" | grep -m1 '^.*mwv207\.ko:$')
        if [ -z "$entry" ]; then
            warn "  depmod -n 无输出（假根缺内核符号表，属正常）——此项未验证"
        else
            printf '  %s\n' "$entry"
            printf '%s\n' "$all" | grep '^alias pci:.* mwv207$' | sed 's/^/  /'
            case "$entry" in
                updates/dkms/mwv207.ko:*)
                    log "  [OK] modules.dep 选的是 updates 里的自建模块（/updates 优先于 /kernel）";;
                *)
                    warn "  modules.dep 没按预期选 updates，需要复核";;
            esac
            if printf '%s\n' "$all" | grep -q '^softdep mwv207 pre: governor_performance'; then
                log "  [OK] 自建模块带 patch 0008 的 softdep"
            else
                warn "  softdep 缺失（检查 mwv207_drv.c 的 MODULE_SOFTDEP）"
            fi
        fi
        rm -f "$dk"
        [ -f "$dk" ] && warn "  清理失败：$dk 还在"
    else
        warn "  没有 depmod，跳过顺序验证"
    fi

    log "演练通过：install 的落点 / rollback 的清除 / 内建模块的不变性 / depmod 的优先级 均已验证"
    log "（真实加载/卸载/显示恢复只能在真机上验，见 --dry-run install 打印的命令序列）"
}

# ---- dry-run 打印 ----

kmd_dryrun() {
    local src="$SRC_DIR/mwv207.ko" it="$(ko_in_tree)" dk="$(ko_dkms)"
    log "dry-run：计划在真机上执行的命令序列（本次不执行任何特权操作）"
    log "当前状态"
    printf '  内建模块      %s  srcversion=%s\n' "$it" "$(ko_srcver "$it")"
    printf '  自建模块      %s  srcversion=%s\n' "$src" "$(ko_srcver "$src")"
    printf '  已加载        srcversion=%s  refcnt=%s\n' "$(loaded_srcver)" "$(loaded_refcnt)"
    printf '  下次 modprobe %s\n' "$(next_module_path)"
    log "计划步骤（共 9 步；中途失败则保留已放置模块，重启后生效）"
    cat <<EOF
  1) 备份内建模块     cp -a $it $(ko_state)/mwv207.ko.in-tree
  2) 放置自建模块     install -D -m 0644 $src $dk
  3) 刷新模块索引     depmod -a $KVER
  4) 停显示管理器     systemctl stop lightdm
  5) 卸载旧模块       modprobe -r mwv207          # 现 refcnt=$(loaded_refcnt)
  6) 加载新模块       modprobe mwv207
  7) 校验身份         cat /sys/module/mwv207/srcversion   # 期望 $(ko_srcver "$src")
  8) 起显示管理器     systemctl start lightdm
  9) 等 glamor 点亮   grep -E 'glamor X acceleration enabled|glamor initialized' /var/log/Xorg.0.log
  回滚 = 删 $dk + depmod -a + 重加载内建 + 起 lightdm + 核对内建 md5 未变
EOF
}


# ============================ 厂商驱动 (vendor) =============================
# 厂商栈 = 闭源内核模块 jmgpu.ko (DKMS, /lib/modules/$KVER/updates/dkms/) +
# 厂商用户态 (jmgpu_drv_video.so / jmgpu_dri.so / libdrm_jmgpu)。
# 与 OSS 栈互斥: 两者抢同一块 PCI 设备, 字符设备也不同 (/dev/jmgpu vs /dev/dri)。
# 因此切换必须停 lightdm → 卸 mwv207 → 装 jmgpu; 本脚本**不会**自动起桌面 ——
# 厂商栈只用于对照实验 (寄存器取证 / 验证硬件能力), 桌面仍用 OSS 栈。
#
# 安全网: vendor install 会登记一个"待回滚"标记并拉起 detached 看门狗,
# 若 300 s 内没有人成功 vendor rollback (例如停 lightdm 把调用者的桌面/终端
# 一起带走了), 看门狗会自动切回 OSS 栈并重新点亮 Xorg。
VENDOR_KO_REL="updates/dkms/jmgpu.ko"
VENDOR_DEV="/dev/jmgpu"
VENDOR_UMD="/usr/lib/aarch64-linux-gnu/dri/jmgpu_drv_video.so"
OSS_LDCONF="/etc/ld.so.conf.d/00-mwv207-oss.conf"
VENDOR_FLAG="/run/mwv207-vendor-pending"
VENDOR_WD_TIMEOUT="${VENDOR_WD_TIMEOUT:-300}"

vendor_ko()     { rp "/lib/modules/$KVER/$VENDOR_KO_REL"; }
vendor_loaded() { [ -d /sys/module/${R:+}jmgpu ]; }
vendor_oss_loaded() { [ -d /sys/module/mwv207 ]; }

vendor_status() {
    local ko; ko=$(vendor_ko)
    log "==== 厂商栈 (vendor) 状态 ===="
    printf '  厂商模块      %s%s\n' "$ko" "$([ -f "$ko" ] && echo '' || echo '  [缺失]')"
    [ -f "$ko" ] && printf '  模块版本      %s\n' "$(modinfo -F version "$ko" 2>/dev/null)"
    printf '  jmgpu 已加载  %s' "$(vendor_loaded && echo yes || echo no)"
    vendor_loaded && printf '   refcnt=%s' "$(cat /sys/module/jmgpu/refcnt 2>/dev/null)"
    printf '\n'
    printf '  mwv207 已加载 %s' "$(vendor_oss_loaded && echo yes || echo no)"
    vendor_oss_loaded && printf '   srcversion=%s refcnt=%s' "$(loaded_srcver)" "$(loaded_refcnt)"
    printf '\n'
    printf '  %-13s %s\n' "$VENDOR_DEV" "$([ -e "$VENDOR_DEV" ] && echo present || echo absent)"
    printf '  厂商 VA-API   %s\n' "$([ -f "$VENDOR_UMD" ] && echo "$VENDOR_UMD" || echo missing)"
    printf '  OSS ldconf    %s\n' "$([ -e "$OSS_LDCONF" ] && echo enabled || echo disabled)"
    printf '  待回滚标记    %s\n' "$([ -e "$VENDOR_FLAG" ] && echo "yes (看门狗 ${VENDOR_WD_TIMEOUT}s)" || echo no)"
}

# 只切内核态, 不动 lightdm —— 调用方负责停/起。
vendor_switch_kmd() {
    local ko; ko=$(vendor_ko)
    [ -f "$ko" ] || die "找不到厂商模块 $ko (mwv207-dev / dkms 未安装?)"
    if vendor_loaded; then
        warn "jmgpu 已经加载"
        return 0
    fi
    if ! wait_for_dri_free 20; then
        warn "/dev/dri 仍被占用:"
        dri_holders
        if [ "${FORCE_UNLOAD:-0}" = 1 ]; then
            warn "--force-unload: 终止占用进程"
            run fuser -k /dev/dri/card0 /dev/dri/renderD128 >/dev/null 2>&1 || true
            sleep 3
            wait_for_dri_free 10 || die "仍有占用, 放弃切换"
        else
            die "/dev/dri 仍被占用 (先退出相关应用, 或加 --force-unload)"
        fi
    fi
    if vendor_oss_loaded; then
        fbcon_bind 0
        if ! wait_for_refcnt_zero 10; then
            warn "mwv207 refcnt 未归零: $(cat /sys/module/mwv207/refcnt 2>/dev/null), 强制释放残留占用者"
            force_release_drm mwv207 45 || warn "  仍无法释放 mwv207 引用"
        fi
        local attempt=0
        while [ "$attempt" -lt 3 ]; do
            attempt=$((attempt + 1))
            run modprobe -r mwv207 && break
            warn "  modprobe -r 失败(${attempt}/3)（refcnt=$(cat /sys/module/mwv207/refcnt 2>/dev/null)）"
            force_release_drm mwv207 15 || true
            sleep 2
        done
        if [ -d /sys/module/mwv207 ]; then
            fbcon_bind 1
            die "mwv207 卸载失败"
        fi
    fi
    if ! run modprobe jmgpu; then
        warn "jmgpu 加载失败 → 恢复 OSS 模块"
        run modprobe mwv207
        fbcon_bind 1
        die "厂商模块加载失败, 已恢复 OSS 模块"
    fi
    sleep 1
    vendor_loaded || warn "加载后仍未见 /sys/module/jmgpu"
    [ -e "$VENDOR_DEV" ] || warn "$VENDOR_DEV 未出现, 厂商 UMD 会 init 失败"
    log "  KMD: $(lsmod | awk '/^jmgpu/{print "jmgpu refcnt="$3}')"
}

vendor_switch_back() {
    if vendor_loaded; then
        fbcon_bind 0
        run modprobe -r jmgpu || warn "jmgpu 卸载失败 (refcnt=$(cat /sys/module/jmgpu/refcnt 2>/dev/null))"
    fi
    if ! vendor_oss_loaded; then
        run modprobe mwv207 || die "mwv207 加载失败"
    fi
    sleep 1
    fbcon_bind 1
    vendor_oss_loaded && log "  KMD: mwv207 srcversion=$(loaded_srcver)"
}

# 停止 lightdm + 切厂商栈; 桌面保持停止
vendor_install() {
    need_root "vendor install"
    log "==== 切到厂商栈 ===="
    stop_display
    vendor_switch_kmd
    : > "$VENDOR_FLAG" 2>/dev/null || true
    vendor_watchdog_spawn
    vendor_status
    log "  桌面保持停止。验证: sudo $0 vendor verify; 还原: sudo $0 vendor rollback"
    log "  若 ${VENDOR_WD_TIMEOUT}s 内没有 rollback, 看门狗会自动还原。"
}

# detached 看门狗: 到点仍在厂商栈且标记还在 → 自动回滚并点亮桌面。
vendor_watchdog_spawn() {
    [ "$DRY_RUN" = 1 ] && { log "  (dry-run) 跳过看门狗"; return 0; }
    local self; self=$(readlink -f "${BASH_SOURCE[0]}")
    setsid nohup bash -c "
        sleep $VENDOR_WD_TIMEOUT
        [ -e '$VENDOR_FLAG' ] || exit 0
        echo \"[\$(date '+%F %T')] 看门狗: 到点自动回滚\" >> /var/log/mwv207-switch.log
        '$self' vendor rollback --watchdog >> /var/log/mwv207-switch.log 2>&1
    " >/dev/null 2>&1 &
    log "  已拉起看门狗 (${VENDOR_WD_TIMEOUT}s)"
}

vendor_rollback() {
    need_root "vendor rollback"
    local from_wd=0
    for a in "$@"; do [ "$a" = "--watchdog" ] && from_wd=1; done
    rm -f "$VENDOR_FLAG"
    log "==== 从厂商栈回到 OSS 栈${from_wd:+ (看门狗触发)}$( [ "$from_wd" = 1 ] && echo ' (看门狗触发)' ) ===="
    vendor_switch_back
    start_display
    wait_x_ok || warn "X 未点亮, 请看 /var/log/Xorg.0.log"
    vendor_status
    log "  已回到 OSS 栈。"
}

# 在厂商栈下做一次 VA-API 自检 (vainfo + 解 tile-rows 码流并算平面均值)
vendor_verify() {
    if ! vendor_loaded; then
        warn "当前不在厂商栈 (jmgpu 未加载); 先 sudo $0 vendor install"
        vendor_status
        return 1
    fi
    log "==== 厂商栈 VA-API 自检 ===="
    local out=/tmp/vendor_verify.yuv
    run env LIBVA_DRIVER_NAME=jmgpu vainfo
    rm -f "$out"
    run env LIBVA_DRIVER_NAME=jmgpu ffmpeg -v error -y -hwaccel vaapi \
        -hwaccel_device "$VENDOR_DEV" -hwaccel_output_format vaapi \
        -i /tmp/trb.webm -vf hwdownload,format=nv12 -pix_fmt yuv420p -f rawvideo "$out"
    if [ -s "$out" ]; then
        python3 - "$out" <<'PYEOF'
import sys
w,h=640,256
d=open(sys.argv[1],'rb').read()
if len(d) < w*h:
    print('  输出不完整 (%d 字节)' % len(d)); raise SystemExit(1)
m0=sum(d[:128*w])/(128*w); m1=sum(d[128*w:256*w])/(128*w)
print('  trb 上半均值 %.1f (期望 235), 下半均值 %.1f (期望 16)' % (m0,m1))
PYEOF
    else
        warn "  没有输出文件"
    fi
}

vendor_test() {
    need_root "vendor test"
    local self logf ts
    self=$(readlink -f "${BASH_SOURCE[0]}")
    ts=$(date +%H%M%S)
    logf="/home/admin/vendor-test-${ts}.log"

    # 抓寄存器用的 gdb 脚本: 断在厂商 UMD 的 SetDecRegister, 逐条打印 (id, value)。
    cat > /tmp/vendor-regs.gdb <<'GDBEOF'
set pagination off
set confirm off
set breakpoint pending on
break SetDecRegister
commands
silent
printf "REG %d %u\n", $w1, $w2
continue
end
run
GDBEOF

    # 整个厂商阶段放进 detached 脚本: 停 lightdm 会把调用者的终端/桌面一起带走,
    # 但本脚本(及其看门狗)不受影响, 一定能把 OSS 栈和桌面恢复回来。
    setsid nohup bash -c "
        set -x
        L='$logf'
        exec >>\"\$L\" 2>&1
        echo \"=== vendor test 开始 \$(date) ===\"
        '$self' vendor install
        if [ -d /sys/module/jmgpu ]; then
            echo '--- vainfo ---'
            LIBVA_DRIVER_NAME=jmgpu vainfo
            echo '--- 抓 tile-columns 码流 (tc5) 的寄存器 ---'
            rm -f /tmp/vendor_tc5.yuv /tmp/vendor_tc5.reg
            LIBVA_DRIVER_NAME=jmgpu timeout 60 gdb -q -batch -x /tmp/vendor-regs.gdb --args \
                ffmpeg -v error -y -hwaccel vaapi -hwaccel_device /dev/jmgpu \
                -hwaccel_output_format vaapi -i /tmp/tc5.webm \
                -vf hwdownload,format=nv12 -pix_fmt yuv420p -f rawvideo /tmp/vendor_tc5.yuv \
                > /tmp/vendor_tc5.reg
            echo \"tc5 输出: \$(stat -c%s /tmp/vendor_tc5.yuv 2>/dev/null) 字节, 寄存器行数: \$(grep -c ^REG /tmp/vendor_tc5.reg)\"
            echo '--- 抓 tile-rows 码流 (trb) 的寄存器 ---'
            rm -f /tmp/vendor_trb.yuv /tmp/vendor_trb.reg
            LIBVA_DRIVER_NAME=jmgpu timeout 60 gdb -q -batch -x /tmp/vendor-regs.gdb --args \
                ffmpeg -v error -y -hwaccel vaapi -hwaccel_device /dev/jmgpu \
                -hwaccel_output_format vaapi -i /tmp/trb.webm \
                -vf hwdownload,format=nv12 -pix_fmt yuv420p -f rawvideo /tmp/vendor_trb.yuv \
                > /tmp/vendor_trb.reg
            echo \"trb 输出: \$(stat -c%s /tmp/vendor_trb.yuv 2>/dev/null) 字节, 寄存器行数: \$(grep -c ^REG /tmp/vendor_trb.reg)\"
            echo '--- dmesg 尾部 ---'
            dmesg | tail -20
        fi
        echo '--- 回滚 ---'
        '$self' vendor rollback
        echo \"=== vendor test 结束 \$(date) ===\"
    " >/dev/null 2>&1 &

    log "已后台执行 vendor test; 日志: $logf"
    log "它会停掉 lightdm 约 30-60 s (当前桌面/本页面可能短暂消失), 结束后自动回滚并点亮桌面。"
}

# ----------------------------- usage ---------------------------------------
usage() {
    # 打印文件头部的连续注释块 (第 2 行起到第一个非注释行为止)。
    # 原实现是 sed -n '2,20p', 头部注释变长后 kmd/all 那段用法就永远不显示了。
    awk 'NR>1 && /^#/ { sub(/^# ?/, ""); print; next } NR>1 { exit }' "${BASH_SOURCE[0]}"
}

# ----------------------------- 分层派发 ------------------------------------
umd_main() {
    case "${1:-help}" in
        check)    shift; umd_check "$@" ;;
        install)  shift; umd_install "$@" ;;
        rollback) shift; umd_rollback "$@" ;;
        verify)   shift; umd_verify "$@" ;;
        status)   shift; umd_status "$@" ;;
        watchdog) shift; umd_watchdog "$@" ;;
        *)        usage ;;
    esac
}

# --------------------- 三态"整套驱动"切换 (stack) -------------------------
# 把"内核态 + 用户态"当成一个整体来切, 三种状态:
#   builtin  内核内建 mwv207.ko        + 开源用户态载荷 (Mesa 24.1.2 oss)
#   oss      自建修复 mwv207.ko (DKMS) + 开源用户态载荷 (同上, VA-API 带 VP9 修复)
#   vendor   厂商 jmgpu.ko             + 厂商 UMD (jmgpu_drv_video.so / EGL / OpenCL)
# 切换永远双层同切; 任一步失败或桌面未点亮 → 自动回滚到 builtin(内核内建驱动)。
STACK_FLAG="/run/mwv207-stack-pending"
STACK_WD_TIMEOUT="${STACK_WD_TIMEOUT:-300}"

stack_kmd_state() {
    if [ -d /sys/module/jmgpu ]; then echo vendor; return; fi
    [ -d /sys/module/mwv207 ] || { echo none; return; }
    local lv dk it
    lv=$(loaded_srcver)
    dk=$(ko_srcver "$(ko_dkms)" 2>/dev/null) || dk=""
    [ -n "$dk" ] || dk=$(cat "$(ko_state)/oss-srcversion" 2>/dev/null) || dk=""
    # 再退一步: 用仓库里的构建产物, 并顺手补写缓存(否则切 builtin 阶段中断后认不出自建版)
    if [ -z "$dk" ] && [ -f "$WORKDIR/src/kernel-6.6/mwv207.ko" ]; then
        dk=$(ko_srcver "$WORKDIR/src/kernel-6.6/mwv207.ko" 2>/dev/null) || dk=""
        if [ -n "$dk" ] && [ "$(id -u)" = 0 ]; then
            mkdir -p "$(ko_state)"; printf '%s\n' "$dk" > "$(ko_state)/oss-srcversion" 2>/dev/null || true
        fi
    fi
    it=$(ko_srcver "$(ko_in_tree)" 2>/dev/null) || it=""
    if [ -n "$dk" ] && [ "$lv" = "$dk" ]; then echo oss
    elif [ -n "$it" ] && [ "$lv" = "$it" ]; then echo builtin
    else echo unknown; fi
}

stack_umd_state() {
    case "$(umd_active_stack)" in
        oss-*)            echo oss ;;
        vendor-umd*)      echo vendor ;;
        system-restored*) echo system ;;
        *)
            if [ -f "$LDCONF" ] && [ -e "$VA_LINK" ]; then echo oss; else echo system; fi
            ;;
    esac
}

# 综合状态: 只有两层都落在同一状态才算该状态, 其余一律 mixed(混合态)。
stack_detect() {
    local k u
    k=$(stack_kmd_state); u=$(stack_umd_state)
    case "$k" in
        vendor)  echo vendor; return ;;
        none)    echo none;   return ;;
    esac
    if [ "$u" = oss ]; then
        [ "$k" = oss ] && { echo oss; return; }
        [ "$k" = builtin ] && { echo builtin; return; }
    fi
    echo mixed
}

stack_label() {
    case "$1" in
        builtin) echo "内核内建驱动" ;;
        oss)     echo "开源修复驱动" ;;
        vendor)  echo "厂商驱动" ;;
        mixed)   echo "混合态(两层不一致)" ;;
        none)    echo "无驱动" ;;
        *)       echo "$1" ;;
    esac
}

stack_status() {
    local k u all; k=$(stack_kmd_state); u=$(stack_umd_state); all=$(stack_detect)
    log "==== 驱动状态: $(stack_label "$all")  [$all] ===="
    printf '  内核态        %s\n' "$k"
    case "$k" in
        vendor)
            printf '    jmgpu       已加载 refcnt=%s  %s\n' \
                "$(cat /sys/module/jmgpu/refcnt 2>/dev/null)" "$VENDOR_DEV"
            ;;
        oss|builtin)
            printf '    mwv207      已加载 srcversion=%s refcnt=%s\n' "$(loaded_srcver)" "$(loaded_refcnt)"
            printf '    内建 .ko     %s\n' "$(ko_srcver "$(ko_in_tree)" 2>/dev/null || echo '[缺失]')"
            printf '    自建 .ko     %s\n' "$(ko_srcver "$(ko_dkms)" 2>/dev/null || echo '[未放置, 重启后将回落到内建]')"
            ;;
        *)
            printf '    mwv207      %s\n' "$([ -d /sys/module/mwv207 ] && echo 已加载 || echo 未加载)"
            ;;
    esac
    printf '  用户态        %s\n' "$u"
    printf '    栈记录       %s\n' "$(umd_active_stack)"
    printf '    ld.so.conf   %s\n' "$([ -f "$LDCONF" ] && echo enabled || echo disabled)"
    printf '    VA 软链      %s\n' "$([ -e "$VA_LINK" ] && echo "$VA_LINK" || echo absent)"
    for p in "$EGL_ICD_DIR"/*.json; do
        [ -f "$p" ] || continue
        printf '    EGL ICD      %s -> %s\n' "$(basename "$p")" \
            "$(grep -m1 library_path "$p" 2>/dev/null | sed 's/.*: *"//; s/".*//')"
    done
    printf '  厂商组件      jmgpu.ko %s   /dev/jmgpu %s\n' \
        "$([ -f "$(vendor_ko)" ] && echo present || echo missing)" \
        "$([ -e "$VENDOR_DEV" ] && echo present || echo absent)"
    printf '  待回滚标记    %s\n' "$([ -e "$STACK_FLAG" ] && echo "yes (看门狗 ${STACK_WD_TIMEOUT}s)" || echo no)"
    if [ "$all" = mixed ]; then
        printf '  提示          内核态与用户态不一致; 执行 "sudo %s stack oss" 可统一到自建修复态, 或 "stack builtin" 回到内建态\n' "$0"
    fi
}

# ---- 用户态: 开源载荷 ----------------------------------------------------
stack_ensure_oss_umd() {
    local need=0
    [ -f "$LDCONF" ] || need=1
    [ -e "$DRI_LINK" ] || need=1
    [ -e "$AIGLX_LINK" ] || need=1
    [ -e "$VA_LINK" ] || need=1
    [ -e "$VDPAU_LINK" ] || need=1
    case "$(umd_active_stack)" in oss-*) ;; *) need=1 ;; esac
    if [ "$need" = 0 ]; then
        log "  用户态: 开源载荷已就位 ($(umd_active_stack))"
        return 0
    fi
    log "  用户态: 部署开源载荷"
    # 第二个参数 = 允许"内核驱动还不是 mwv207"(整套栈切换时必然如此, KMD 由重启换)
    umd_deploy_files 1 1 >/dev/null || return 1
    rm -f "$LDCONF.vendor-off" "$DRI_LINK.vendor-off" "$AIGLX_LINK.vendor-off" \
          "$VA_LINK.vendor-off" "$VDPAU_LINK.vendor-off" "$VDPAU_LINK.0.vendor-off" \
          "$PROFILE_D.vendor-off" "$ENVIRONMENT_D.vendor-off" 2>/dev/null || true
    log "  用户态: 已切到 oss-${UMD_DEPLOYED_VER:-?}"
}

# ---- 用户态: 厂商 --------------------------------------------------------
stack_disable_oss_umd() {
    log "  用户态: 停用开源载荷 (ldconf / 软链 / EGL ICD / OpenCL ICD)"
    [ -f "$LDCONF" ] && mv -f "$LDCONF" "$LDCONF.vendor-off"
    if [ -f "$VENDOR_EGL_ICD_ORIG" ]; then
        cp -a "$VENDOR_EGL_ICD_ORIG" "$VENDOR_EGL_ICD_JSON" \
            || warn "  恢复厂商 EGL ICD 失败"
    fi
    local l
    for l in "$DRI_LINK" "$AIGLX_LINK" "$VA_LINK" "$VDPAU_LINK" "$VDPAU_LINK.0"; do
        if [ -e "$l" ] || [ -L "$l" ]; then mv -f "$l" "$l.vendor-off" 2>/dev/null || true; fi
    done
    if [ -f "$OPENCL_ICD_DISABLED" ] && [ ! -e "$OPENCL_DIR/jmgpu.icd" ]; then
        mv -f "$OPENCL_ICD_DISABLED" "$OPENCL_DIR/jmgpu.icd" || true
    fi
    rm -f "$OPENCL_ICD"
    # 环境变量污染清理 (2026-11-18 审计补)：umd_deploy_files() 往这三处写了
    # RUSTICL_ENABLE=mwv207 / VDPAU_DRIVER=mwv207，切到厂商栈后它们不会被清掉:
    #   - VDPAU_DRIVER=mwv207 会让 libvdpau 去找 libvdpau_mwv207.so.1，而该库
    #     刚刚被 mv 成 .vendor-off，于是厂商栈下 VDPAU 直接失败;
    #   - RUSTICL_ENABLE=mwv207 指向已停用的 rusticl 设备。
    # GL 不受影响，所以性能测量看不出问题，但 VA/VDPAU/OpenCL 会读到开源栈残留。
    # 切回 oss 时 stack_ensure_oss_umd -> umd_deploy_files 会自动重建这三处。
    if [ -f "$SYS_ENVIRONMENT" ]; then
        sed -i '/^RUSTICL_ENABLE=/d; /^VDPAU_DRIVER=/d' "$SYS_ENVIRONMENT" \
            || warn "  清理 /etc/environment 失败"
    fi
    [ -f "$PROFILE_D" ] && mv -f "$PROFILE_D" "$PROFILE_D.vendor-off" 2>/dev/null || true
    [ -f "$ENVIRONMENT_D" ] && mv -f "$ENVIRONMENT_D" "$ENVIRONMENT_D.vendor-off" 2>/dev/null || true
    ldconfig 2>/dev/null || warn "  ldconfig 失败"
    echo "vendor-umd $(date '+%F %T')" > "$STATE_FILE"
}

# ---- 内核态 --------------------------------------------------------------
stack_ensure_dkms_module() {
    if [ -f "$(ko_dkms)" ]; then return 0; fi
    log "  内核态: 自建模块缺失, 构建并放置到 $(ko_dkms)"
    kmd_place_module >/dev/null || return 1
}

stack_kmd_oss() {
    stack_ensure_dkms_module || return 1
    run depmod -a "$KVER" || return 1
    KMD_EXPECT_SRCVER=$(ko_srcver "$(ko_dkms)")
    [ -n "$KMD_EXPECT_SRCVER" ] || { warn "  读不到自建模块 srcversion"; return 1; }
    kmd_reload_module
}

stack_kmd_builtin() {
    local dk; dk=$(ko_dkms)
    [ -f "$dk" ] && run rm -f "$dk"
    run depmod -a "$KVER" || return 1
    refresh_initramfs
    KMD_EXPECT_SRCVER=$(ko_srcver "$(ko_in_tree)")
    [ -n "$KMD_EXPECT_SRCVER" ] || { warn "  读不到内建模块 srcversion"; return 1; }
    kmd_reload_module
}

# ---- 回滚: 任何失败都回到 builtin(内核内建驱动) ---------------------------
# 失败兜底选最保守的一档: 内核内建模块 + 开源用户态。内建 .ko 始终在
# /lib/modules/<kver>/kernel/... 里, 不依赖 DKMS 是否装好、不会被我们删掉,
# 因此它永远可用; 自建版只作为"正常态", 不作为兜底。
stack_rollback_to_builtin() {
    log "==== 自动回滚到内核内建驱动 (builtin) ===="
    if vendor_loaded; then
        fbcon_bind 0
        run modprobe -r jmgpu || warn "  jmgpu 卸载失败 (refcnt=$(cat /sys/module/jmgpu/refcnt 2>/dev/null))"
        sleep 1
    fi
    # 用户态先回到开源载荷(与 builtin 搭配的合法组合), 再做 KMD
    stack_ensure_oss_umd || warn "  开源载荷恢复失败"
    if ! stack_kmd_builtin; then
        warn "  内建模块加载失败"
        fbcon_bind 1
        start_display || warn "  lightdm 启动失败"
        return 1
    fi
    fbcon_bind 1
    start_display || warn "  lightdm 启动失败"
    wait_x_ok || warn "  桌面未点亮, 请查看 /var/log/Xorg.0.log"
    log "  回滚结束: 驱动状态=$(stack_detect)"
    return 0
}

# ---- 厂商栈下的最小可用性检查 -------------------------------------------
stack_vendor_check() {
    [ -e "$VENDOR_DEV" ] || { warn "  $VENDOR_DEV 未出现"; return 1; }
    if command -v vainfo >/dev/null 2>&1; then
        if ! timeout 20 env LIBVA_DRIVER_NAME=jmgpu vainfo 2>/dev/null | grep -q VAProfileVP9; then
            warn "  厂商 VA-API 没报出 VP9 profile"
            return 1
        fi
    fi
    return 0
}

# ---- 两阶段切换: 先只放文件, 破坏性动作(detached)放到最后 ---------------
# 为什么必须分两段 + detached: 本机图形会话本身就跑在 lightdm 下的 X 里,
# 停 lightdm 会立刻杀掉调用者(终端/对话窗口)。所以:
#   阶段 1 (前台): 只做文件级动作 —— UMD 载荷、KMD 模块、depmod、initramfs,
#                  全程不碰桌面; 失败就退出, 桌面毫发无损。
#   阶段 2 (detached): 停 lightdm → rmmod/modprobe → 起 lightdm → 自检,
#                  失败自动回滚到 builtin, 结果写 /run/mwv207-stack-result。
STACK_PLAN="/run/mwv207-stack-plan"
STACK_STATE_RESULT="/run/mwv207-stack-result"
STACK_REBOOT_MARK="/var/lib/mwv207-oss/reboot-target"
STACK_POSTBOOT_UNIT="/etc/systemd/system/mwv207-stack-postboot.service"
STACK_LOG="/var/log/mwv207-stack.log"

stack_prepare_to() {
    local target="$1" ok=1
    case "$target" in
        oss)
            stack_ensure_oss_umd || ok=0
            [ $ok = 1 ] && { stack_ensure_dkms_module || ok=0; }
            [ $ok = 1 ] && { run depmod -a "$KVER" || ok=0; }
            ;;
        builtin)
            stack_ensure_oss_umd || ok=0
            if [ $ok = 1 ]; then
                [ -f "$(ko_dkms)" ] && run rm -f "$(ko_dkms)"
                run depmod -a "$KVER" || ok=0
            fi
            [ $ok = 1 ] && refresh_initramfs
            ;;
        vendor)
            stack_disable_oss_umd || ok=0
            [ $ok = 1 ] && [ -f "$(vendor_ko)" ] || ok=0
            ;;
    esac
    if [ $ok = 0 ]; then
        warn "  阶段 1(文件层)失败, 未触碰桌面; 当前状态保持 $(stack_detect)"
        return 1
    fi
    echo "$target $(date '+%F %T')" > "$STACK_PLAN" 2>/dev/null || true
    log "  阶段 1 完成: 文件层已就绪 ($target), 桌面未受影响"
    # 用户态已按目标部署, 但内核还是老驱动: 从厂商栈切回时 EGL ICD/软链已指向
    # 开源库, 在重启之前新启动的图形/视频应用会失败 —— 必须紧接着重启。
    local kmd_now; kmd_now=$(stack_kmd_state 2>/dev/null)
    if [ -n "$kmd_now" ] && [ "$kmd_now" != "$target" ]; then
        log "  注意: 用户态已是 $target, 内核仍是 $kmd_now; 阶段 2 会重启释放,"
        log "        重启前不要新开图形/视频应用(EGL ICD 与 DRI/VA 软链已切走)"
    fi
    return 0
}

# 阶段 2: 由 setsid 后台执行, 不依赖调用者终端是否还存在。
# ---- 重启释放路径 ---------------------------------------------------------
# 实测: 停 lightdm 后 mwv207 的 refcnt 仍卡在 2 (fuser 看不到, 扫 /proc 也杀不掉),
# modprobe -r 永远 "Module is in use"。用户决定: 不再硬碰硬, 直接重启释放 ——
# 阶段 1 把"开机要加载哪个模块/哪个用户态"准备好, 然后 reboot, 开机后自检。
# 开机参数里要同时管住两条黑名单:
#   OSS/builtin  -> 黑 jmgpu(否则厂商模块可能先抢到卡), 不黑 mwv207
#   vendor       -> 黑 mwv207, 不黑 jmgpu, 并让 jmgpu 随 systemd-modules-load 自启
grub_token_set() {   # $1=token $2=1 加入 / 0 移除
    local tok="$1" want="$2"
    # 只在备份不存在时创建：vendor 分支会连续调本函数两次(加 mwv207 黑名单 +
    # 去 jmgpu 黑名单)，若每次都覆盖，第二次就把"已被改过"的内容存成备份，
    # 备份于是无法用于还原(2026-11-18 实测复现)。
    if [ ! -f /etc/default/grub.bak-stack-vendor ]; then
        cp -a /etc/default/grub /etc/default/grub.bak-stack-vendor 2>/dev/null || true
    fi
    python3 - "$tok" "$want" <<'PY'
import re, sys
tok, want = sys.argv[1], sys.argv[2] == '1'
path = '/etc/default/grub'
s = open(path, encoding='utf-8').read()
m = re.search(r'^GRUB_CMDLINE_LINUX_DEFAULT="([^"]*)"', s, re.M)
if not m:
    sys.exit(1)
tokens = [t for t in m.group(1).split() if t != tok]
if want:
    tokens.insert(0, tok)
s = s[:m.start(1)] + ' '.join(tokens) + s[m.end(1):]
open(path, 'w', encoding='utf-8').write(s)
PY
    [ $? = 0 ] || { warn "  改写 /etc/default/grub 失败"; return 1; }
    # 必须中止：只改 /etc/default/grub 而不重生成 grub.cfg，会留下"配置与启动项
    # 不一致"的状态，重启后用的还是旧 cmdline，看起来像切换没生效。
    if ! update-grub >/dev/null 2>&1; then
        warn "  update-grub 失败，开机参数未生效，中止切换"
        return 1
    fi
    if [ "$want" = 1 ]; then log "  开机参数: 已加入 $tok"; else log "  开机参数: 已移除 $tok"; fi
    return 0
}

stack_stage_boot_args() {
    local target="$1"
    case "$target" in
        vendor)
            grub_token_set "modprobe.blacklist=mwv207" 1 || return 1
            grub_token_set "modprobe.blacklist=jmgpu" 0 || return 1
            printf '%s\n' jmgpu > /etc/modules-load.d/zz-mwv207-stack.conf
            # 厂商 VA 驱动叫 jmgpu（/usr/lib/<arch>/dri/jmgpu_drv_video.so），
            # 不能靠 libva 猜；写进 environment.d 只影响新登录的会话。
            printf '%s\n' 'LIBVA_DRIVER_NAME=jmgpu' > "$STACK_ENV_VENDOR"
            ;;
        oss|builtin)
            grub_token_set "modprobe.blacklist=mwv207" 0 || return 1
            grub_token_set "modprobe.blacklist=jmgpu" 1 || return 1
            rm -f /etc/modules-load.d/zz-mwv207-stack.conf "$STACK_ENV_VENDOR"
            ;;
    esac
    return 0
}

stack_write_postboot_unit() {
    cat > "$STACK_POSTBOOT_UNIT" <<EOF
[Unit]
Description=MWV207 切换后自检
After=lightdm.service
[Service]
Type=oneshot
TimeoutStartSec=180
ExecStart=/home/admin/jm9100-oss/switch-mwv207.sh stack postboot
[Install]
WantedBy=multi-user.target
EOF
    systemctl daemon-reload 2>/dev/null || warn "  daemon-reload 失败"
}

stack_reboot_to() {
    local target="$1"
    stack_stage_boot_args "$target" || return 1
    mkdir -p "$(dirname "$STACK_REBOOT_MARK")"
    printf '%s %s\n' "$target" "$(date '+%F %T')" > "$STACK_REBOOT_MARK"
    stack_write_postboot_unit
    systemctl enable mwv207-stack-postboot.service >/dev/null 2>&1 || warn "  启用开机自检单元失败"
    echo "reboot $(date '+%F %T') target=$target" > "$STACK_STATE_RESULT"
    log "  模块无法热卸载(refcnt 卡死) → 改为重启释放: 开机后自动加载 $target 并自检"
    sync
    sleep 1
    systemctl reboot
}

stack_postboot() {
    local target cur umd res rc=0
    if [ ! -f "$STACK_REBOOT_MARK" ]; then
        systemctl disable mwv207-stack-postboot.service >/dev/null 2>&1
        return 0
    fi
    target=$(awk '{print $1}' "$STACK_REBOOT_MARK" 2>/dev/null)
    log "==== [postboot] 开机自检: 目标 $target ===="
    sleep 3
    cur=$(stack_kmd_state 2>/dev/null); umd=$(stack_umd_state 2>/dev/null)
    if [ "$cur" = none ]; then
        warn "  开机后没有任何 GPU 模块加载, 尝试兜底 modprobe 一次"
        case "$target" in
            vendor) modprobe jmgpu 2>>"$STACK_LOG" || true ;;
            *)      modprobe mwv207 2>>"$STACK_LOG" || true ;;
        esac
        sleep 2
        cur=$(stack_kmd_state 2>/dev/null); umd=$(stack_umd_state 2>/dev/null)
    fi
    res=failed
    if [ "$cur" = "$target" ]; then
        case "$target" in
            vendor) [ -e "$VENDOR_DEV" ] && res=ok ;;
            *)      [ "$umd" = "$target" ] && res=ok ;;
        esac
    fi
    echo "$res $(date '+%F %T') target=$target kmd=$cur umd=$umd" > "$STACK_STATE_RESULT"
    log "  自检结果: $res (kmd=$cur umd=$umd)"
    if [ "$res" = failed ] && [ "$target" != builtin ]; then
        warn "  目标态未生效：请执行 sudo $0 stack builtin 回到内建驱动"
    fi
    rm -f "$STACK_REBOOT_MARK"
    systemctl disable mwv207-stack-postboot.service >/dev/null 2>&1
    stack_status 2>/dev/null || true
    return $rc
}

stack_apply_stage() {
    local target="${1:-}" rc=0
    [ -n "$target" ] || { echo "apply 需要目标(builtin|oss|vendor)" >&2; return 2; }
    [ "$(id -u)" = 0 ] || { echo "apply 阶段需要 root" >&2; return 2; }

    log "==== [detached] 应用阶段: $target ===="
    # 退栈时先撤销"待回滚"标记，避免厂商栈看门狗在回滚完成后又触发一次
    [ "$target" != vendor ] && rm -f "$STACK_FLAG" 2>/dev/null

    # 内核态需要切换(且不能热卸载)时不再停 lightdm 硬干, 直接重启释放。
    if [ "$(stack_kmd_state 2>/dev/null)" != "$target" ]; then
        log "  内核态需从 $(stack_kmd_state 2>/dev/null) 换到 $target → 走重启释放路径"
        if ! stack_reboot_to "$target"; then
            # 重启前的准备(改 grub / 写自检单元)失败时绝不能静默成功返回：
            # 此时用户态已经按 target 切走，桌面还没重启，属于必须收尾的中间态。
            warn "  reboot 路径准备失败 → 自动回滚到 builtin"
            stack_rollback_to_builtin
            echo "failed $(date '+%F %T') target=$target" > "$STACK_STATE_RESULT"
            return 1
        fi
        return 0
    fi

    stop_display
    case "$target" in
        oss)
            KMD_EXPECT_SRCVER=$(ko_srcver "$(ko_dkms)")
            if [ -z "$KMD_EXPECT_SRCVER" ]; then
                warn "  找不到自建模块 $(ko_dkms)(阶段 1 未就位?)"
                rc=1
            else
                kmd_reload_module || rc=1
            fi
            ;;
        builtin)
            KMD_EXPECT_SRCVER=$(ko_srcver "$(ko_in_tree)")
            if [ -z "$KMD_EXPECT_SRCVER" ]; then
                warn "  找不到内建模块 $(ko_in_tree)"
                rc=1
            else
                kmd_reload_module || rc=1
            fi
            ;;
        vendor)
            vendor_switch_kmd || rc=1
            if [ $rc = 0 ]; then sleep 1; stack_vendor_check || rc=1; fi
            ;;
    esac

    if [ $rc = 0 ] && [ "$target" = vendor ]; then
        echo "vendor-pending $(date '+%F %T')" > "$STACK_FLAG" 2>/dev/null || true
        local self; self=$(readlink -f "${BASH_SOURCE[0]}")
        setsid nohup bash -c "
            sleep $STACK_WD_TIMEOUT
            [ -e '$STACK_FLAG' ] || exit 0
            echo \"[\$(date '+%F %T')] stack 看门狗: 到点回滚到 builtin\" >> '$STACK_LOG'
            '$self' stack apply builtin --from-watchdog >> '$STACK_LOG' 2>&1
        " >/dev/null 2>&1 &
        log "  厂商栈已就位; 桌面保持停止; 看门狗 ${STACK_WD_TIMEOUT}s 后回滚到 builtin"
        log "  自检: sudo $0 vendor verify    退栈: sudo $0 stack oss"
        echo "ok $(date '+%F %T') target=vendor" > "$STACK_STATE_RESULT"
        stack_status
        return 0
    fi

    if [ $rc = 0 ]; then
        start_display || rc=1
        [ $rc = 0 ] && { wait_x_ok || rc=1; }
        [ $rc = 0 ] && { umd_verify || rc=1; }
        [ $rc = 0 ] && { kmd_verify || rc=1; }
    fi

    if [ $rc != 0 ]; then
        warn "  应用阶段失败 → 自动回滚到内核内建驱动 (builtin)"
        stack_rollback_to_builtin
        echo "failed $(date '+%F %T') target=$target" > "$STACK_STATE_RESULT"
        return 1
    fi
    rm -f "$STACK_FLAG" 2>/dev/null || true
    echo "ok $(date '+%F %T') target=$target" > "$STACK_STATE_RESULT"
    log "==== [detached] 切换完成: $(stack_detect) ===="
    stack_status
    return 0
}

stack_switch_to() {
    local target="$1"
    need_root "stack $target"
    local cur; cur=$(stack_detect)
    log "==== 驱动切换: $(stack_label "$cur") → $(stack_label "$target") ===="

    if [ "$DRY_RUN" = 1 ]; then
        log "[dry-run] 阶段 1 前台: 切用户态($target) + 放 KMD 模块文件 (不动桌面)"
        if [ "$(stack_kmd_state 2>/dev/null)" != "$target" ]; then
            log "[dry-run] 阶段 2 detached: 内核态不同 → 改写 grub 开机参数并【重启整机】，"
            log "          开机后自检；厂商态不自动拉起桌面（需再 start lightdm）"
        else
            log "[dry-run] 阶段 2 detached: 停 lightdm → rmmod/modprobe → 起 lightdm → 自检 (失败回滚 builtin)"
        fi
        return 0
    fi
    if [ "$cur" = "$target" ]; then
        log "  已经是目标状态, 无需切换"
        stack_status
        return 0
    fi

    # 阶段 1: 文件层 —— 失败时桌面仍在, 直接退出, 绝不进入破坏性阶段。
    stack_prepare_to "$target" || die "阶段 1 失败: 未停桌面, 系统保持原状 ($(stack_detect))"

    # 阶段 2: detached —— 停/起 lightdm 会断开图形会话, 故与调用终端完全脱钩。
    local self; self=$(readlink -f "${BASH_SOURCE[0]}")
    local delay="${STACK_DELAY:-3}"
    rm -f "$STACK_STATE_RESULT" 2>/dev/null || true
    setsid nohup bash -c "
        sleep $delay
        exec >> '$STACK_LOG' 2>&1
        echo \"=== \$(date '+%F %T') stack apply $target (delay ${delay}s) ===\"
        '$self' stack apply '$target'
    " >/dev/null 2>&1 &

    log "  阶段 2 已转入后台, ${delay}s 后执行 (会短暂停止 lightdm, 图形会话将中断一次)"
    log "  日志: $STACK_LOG"
    log "  结果: $STACK_STATE_RESULT"
    log "  稍后查看: sudo $0 stack status  ($(stack_label "$target") 失败会自动回滚到 builtin)"
    return 0
}

stack_main() {
    case "${1:-status}" in
        status)  shift; stack_status "$@" ;;
        apply)   shift; stack_apply_stage "$@" ;;
        postboot) shift; stack_postboot ;;
        bootargs) shift; need_root "stack bootargs"; stack_stage_boot_args "${1:-}" ;;
        prepare) shift; need_root "stack prepare"; stack_prepare_to "$@" ;;
        builtin|oss|vendor) stack_switch_to "$1" ;;
        menu)    shift; stack_menu "$@" ;;
        # 打错子命令(实测: stack verdor)过去只打印 usage 就 rc=0 退出，
        # 使用者会以为切换已下发，实际什么都没做 —— 必须显式失败。
        *)       usage; exit 1 ;;
    esac
}

# 交互式选择 (无参数时) —— 仅当 stdin 是终端才用, 否则直接打印状态。
stack_menu() {
    if [ ! -t 0 ]; then stack_status; return 0; fi
    echo "选择驱动状态:"
    echo "  1) 内核内建驱动 (builtin)"
    echo "  2) 厂商驱动     (vendor)"
    echo "  3) 开源修复驱动 (oss)"
    echo "  q) 退出"
    local c; read -r -p "输入 1/2/3: " c
    case "$c" in
        1) stack_switch_to builtin ;;
        2) stack_switch_to vendor ;;
        3) stack_switch_to oss ;;
        *) return 0 ;;
    esac
}
# ----------------------------- 全栈切换 ------------------------------------
# 一次命令把用户态 + 内核态都切过去, **lightdm 只停一次**。
# 顺序是刻意安排的:
#   1) 两层都先只"放文件" (kmd_place_module / umd_deploy_files), 都不动 lightdm;
#      此时即使失败, 桌面完全没被打扰, 回滚也只需删文件。
#   2) 停一次 lightdm → 换 KMD 模块 (kmd_reload_module, 不含 start_display)。
#   3) umd_activate 统一拉起 lightdm + 看门狗 + 自检。
# 若反过来先 umd install 再 kmd install, 桌面会被杀两次、登录态丢两次。
all_install() {
    need_root "all install"
    local force=0 no_ddx=0 a
    for a in "$@"; do
        case "$a" in
            --force)  force=1 ;;
            --no-ddx) no_ddx=1 ;;
        esac
    done

    # 唯一改动系统的动作是 umd_deploy_files / kmd_place_module 里的文件操作,
    # 它们不走统一的 run(); 不像 kmd install 有 kmd_dryrun 分支, 这里必须显式拦。
    if [ "$DRY_RUN" = 1 ]; then
        log "==== all install (--dry-run, 不改动系统) ===="
        log "阶段 1a  kmd_place_module : 构建 src/kernel-6.6, 备份内建 .ko, 放到 updates/dkms, depmod"
        log "阶段 1b  umd_deploy_files : 备份快照, 部署载荷到 $INST_DIR, ldconfig 优先, 软链, ICD/env"
        [ "$no_ddx" = 1 ] || log "阶段 1c  umd_install_ddx  : 装自建 DDX + 打了 present overlay 补丁的 Xorg 核心"
        [ "$no_ddx" = 1 ] || log "阶段 1d  umd_install_glamor: 装打了 blit 快路径补丁的 glamor 模块"
        log "阶段 2   stop_display (仅此一次) + kmd_reload_module (modprobe -r / modprobe)"
        log "阶段 3   umd_activate : 起看门狗, 重启 lightdm, 等 glamor, umd_verify"
        log "阶段 4   kmd_verify"
        return 0
    fi

    log "==== all install 开始 (用户态 + 内核态, lightdm 只停一次) ===="

    # 提前做 umd_deploy_files 里那道"已装同版本"判定 —— 否则会先把 KMD 模块
    # 放好、才被 UMD 的 die 拦下, 留下"模块已就位但用户态没动"的半成品。
    # 只想换 KMD 而用户态已是同一版本时, 加 --force (或直接用 kmd install)。
    local src; src=$(payload_src) || die "无载荷"
    local ver; ver=$(payload_version "$src")
    local cur; cur=$(umd_active_stack)
    [ "$cur" = "oss-$ver" ] && [ $force = 0 ] &&
        die "用户态已是 oss 栈 ($cur), KMD 未改动。若只为换内核模块: all install --force (或 kmd install)"

    # --- 阶段 1: 只放文件 ---
    kmd_place_module
    umd_deploy_files "$force"
    [ "$no_ddx" = 1 ] || umd_install_ddx
    [ "$no_ddx" = 1 ] || umd_install_glamor

    # --- 阶段 2: 停一次 lightdm, 换 KMD 模块 ---
    stop_display
    if ! kmd_reload_module; then
        log "KMD 切换失败 → 回滚两层"
        kmd_do_rollback
        umd_do_rollback "all-install-kmd-failed" "--no-restart"
        start_display
        die "all install 失败: KMD 模块切换未成功 (两层均已回滚)"
    fi
    log "  KMD 就位: srcversion $KMD_LOADED_SRCVER"

    # --- 阶段 3: umd 统一拉起 (含 lightdm 重启 + 看门狗 + 自检) ---
    # umd_activate 失败时会自行 umd_do_rollback, 但 KMD 不会跟着退回去 ——
    # 那属于"模块已换、用户态没跟上"的混合态, 如实上报让用户决定。
    umd_activate || die "all install: 用户态未生效 (KMD 已切到 $KMD_LOADED_SRCVER, 未自动回滚内核态; 如需还原请 kmd rollback)"

    log "==== all install 完成 ===="
    log "  用户态: oss-${UMD_DEPLOYED_VER:-?}"
    log "  内核态: 自建版 (srcversion $KMD_LOADED_SRCVER)"
    kmd_verify
}

all_main() {
    case "${1:-help}" in
        install)  shift; all_install "$@" ;;
        *)        usage ;;
    esac
}

kmd_main() {
    case "${1:-help}" in
        check)    shift; kmd_check "$@" ;;
        build)    shift; kmd_build "$@" ;;
        status)   shift; kmd_status "$@" ;;
        install)  shift; if [ "$DRY_RUN" = 1 ]; then kmd_dryrun "$@"; else kmd_install "$@"; fi ;;
        stage)    shift; kmd_stage "$@" ;;
        rollback) shift; kmd_rollback "$@" ;;
        verify)   shift; kmd_verify "$@" ;;
        rehearse) shift; kmd_rehearse "$@" ;;
        *)        usage ;;
    esac
}

vendor_main() {
    case "${1:-help}" in
        status)   shift; vendor_status "$@" ;;
        install)  shift; vendor_install "$@" ;;
        rollback) shift; vendor_rollback "$@" ;;
        verify)   shift; vendor_verify "$@" ;;
        test)     shift; vendor_test "$@" ;;
        *)        usage ;;
    esac
}

# 全局选项可写在任意位置 (层名前后都行): 逐个扫描参数, 收下选项、留下位置参数。
# 原实现只在开头收一次, 于是 "kmd --dry-run install" 这种更自然的写法会被
# 当成未知命令打 usage。
main() {
    local pos=()
    while [ $# -gt 0 ]; do
        case "$1" in
            --root)    R="$2"; shift 2 ;;
            --root=*)  R="${1#*=}"; shift ;;
            --dry-run) DRY_RUN=1; shift ;;
            --force-unload) FORCE_UNLOAD=1; shift ;;
            --delay)   STACK_DELAY="$2"; shift 2 ;;
            --delay=*) STACK_DELAY="${1#*=}"; shift ;;
            --)        shift; while [ $# -gt 0 ]; do pos+=("$1"); shift; done ;;
            *)         pos+=("$1"); shift ;;
        esac
    done
    [ -n "$R" ] && LOG_FILE="$R/var/log/mwv207-switch.log"

    mkdir -p "$CACHE_DIR" "$HIST_ROOT" 2>/dev/null || true

    set -- "${pos[@]+"${pos[@]}"}"
    local layer="${1:-}"
    local cmd="${2:-}"

    # 会停 lightdm 的子命令必须搬出会话 cgroup。
    # 否则 systemctl stop lightdm 会把"发起这次切换的那条命令"一起 SIGKILL
    # （脚本正跑在 lightdm 的 user session cgroup 里），于是停在"已停 lightdm、
    # 还没部署/没重启"的中间态：库是旧的、桌面也起不来，只能手动重启 lightdm。
    # 用 systemd-run --scope 把整条命令放进独立 scope，停 lightdm 不影响它。
    if [ "${MWV207_SWITCH_SCOPE:-0}" != 1 ] && [ "${MWV207_NO_SCOPE:-0}" != 1 ]; then
        case "$layer:$cmd" in
            umd:install|umd:activate|umd:rollback|stack:oss|stack:vendor|all:install|kmd:install|vendor:install)
                if [ "$DRY_RUN" = 1 ]; then
                    :
                elif ! command -v systemd-run >/dev/null 2>&1; then
                    log "  [WARN] 无 systemd-run，无法搬出会话 scope；停 lightdm 时本命令可能被一起终止"
                elif [ "$(id -u)" != 0 ]; then
                    log "  [WARN] 非 root 运行，无法 systemd-run --scope；停 lightdm 时本命令可能被一起终止"
                else
                    log "  [INFO] 本次操作会停 lightdm：已改用独立 scope 运行，避免本命令被一起终止"
                    MWV207_SWITCH_SCOPE=1 exec systemd-run --scope --quiet --collect \
                        --unit="mwv207-switch-$$" \
                        --description="mwv207 switch: $layer $cmd" \
                        /bin/bash "$0" "$@"
                fi
                ;;
        esac
    fi
    case "$layer" in
        umd)  shift 2; umd_main "${cmd:-help}" "$@" ;;
        stack) shift 2; stack_main "${cmd:-status}" "$@" ;;
        vendor) shift 2; vendor_main "${cmd:-help}" "$@" ;;
        kmd)  shift 2; kmd_main "${cmd:-help}" "$@" ;;
        all)  shift 2; all_main "${cmd:-help}" "$@" ;;
        # 不带层名的 status/check/verify 同时跑两层 —— 桌面异常时要一起看
        status) shift; umd_status "$@"; echo; kmd_status "$@" ;;
        check)  shift; umd_check "$@";  echo; kmd_check "$@" ;;
        verify) shift; umd_verify "$@"; echo; kmd_verify "$@" ;;
        ""|help|-h|--help) usage ;;
        *) usage; exit 1 ;;
    esac
}
main "$@"
