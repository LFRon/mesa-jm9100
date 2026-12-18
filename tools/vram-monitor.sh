#!/bin/sh
# vram-monitor.sh —— 采样 mwv207 的 VRAM/GTT 占用，用来判断"显存是不是在漏"。
#
# 用法:
#   tools/vram-monitor.sh            # 前台，10s 一次，Ctrl-C 结束
#   tools/vram-monitor.sh 5 720      # 5s 一次，共 720 次（1 小时）
#   nohup tools/vram-monitor.sh 10 8640 >/dev/null 2>&1 &   # 后台跑一天
#
# 输出: 每行 "时间 vram_used_kb gtt_used_kb"，同时追加到 /tmp/mwv207-vram.log。
# 判读: 只看到 ±几十 MB 的来回抖动（pb_cache / retired_staging 回收）属正常；
#       持续单调上升且不回落才是泄漏。把 log 拿给开发者时请附上当时在跑什么。
DEV=${MWV207_DRM_CARD:-card0}
D=/sys/class/drm/$DEV/device
LOG=${MWV207_VRAM_LOG:-/tmp/mwv207-vram.log}
INTERVAL=${1:-10}
COUNT=${2:-0}

[ -r "$D/mem_info_vram_used" ] || { echo "找不到 $D/mem_info_vram_used" >&2; exit 1; }

total=$(cat "$D/mem_info_vram_total" 2>/dev/null || echo 0)
echo "# vram_total=$((total/1024)) KiB, interval=${INTERVAL}s, log=$LOG" | tee -a "$LOG"
i=0
while :; do
    v=$(cat "$D/mem_info_vram_used" 2>/dev/null || echo 0)
    g=$(cat "$D/mem_info_gtt_used"  2>/dev/null || echo 0)
    echo "$(date "+%Y-%m-%d %H:%M:%S") $((v/1024)) $((g/1024))" | tee -a "$LOG"
    if [ "$total" -gt 0 ] && [ $((v * 100 / total)) -ge 90 ]; then
        echo "!! VRAM 已用 ${v}/${total} 字节 (>=90%)，下次分配很可能失败" >&2
    fi
    i=$((i + 1))
    [ "$COUNT" -gt 0 ] && [ "$i" -ge "$COUNT" ] && break
    sleep "$INTERVAL"
done
