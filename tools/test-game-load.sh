#!/bin/bash
# 游戏负载采样: tools/test-game-load.sh [秒数] [--trace]
DUR=${1:-40}; TRACE=""
[ "$2" = "--trace" ] && TRACE="MWV207_BO_TRACE=1"
M=/sys/class/drm/card0/device
export DISPLAY=:0 XAUTHORITY=/home/admin/.Xauthority
pkill -9 -x xash3d 2>/dev/null; sleep 2
LOG=/tmp/game-load.log; : > $LOG
env $TRACE setsid /opt/apps/com.github.xash3d-cs/files/run.sh -game cstrike > $LOG 2>&1 &
sleep 3
for i in $(seq 1 $DUR); do
  echo "$i vram=$(( $(cat $M/mem_info_vram_used)/1048576 ))MB gtt=$(( $(cat $M/mem_info_gtt_used)/1048576 ))MB n=$(pgrep -c -x xash3d)"
  sleep 1
done
echo "fails=$(grep -ac "failed to create bo" $LOG) crash=$(grep -ac "Crash: signal" $LOG)"
pkill -9 -x xash3d
