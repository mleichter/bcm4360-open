#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Transmit test: swap wl for bcm4360.ko (stage 16, tx=1), inject probe
# requests on each channel at each TX gain index with txprobe.py, swap back.
# CORES="1 2 4" repeats each step for these transmit core masks.
# Usage (as root): [TXARGS="txrate=12"] [CORES="1 2 4"] tools/txtest.sh LOGDIR "CHANNELS" "INDICES" [COUNT]
#   e.g. tools/txtest.sh ~/logs "1 44" "127 112 96 80" 20
# Higher index = lower power; the driver accepts 20-127. Give indices from
# weak to strong: the test stops after the first step that gets responses. Transmits only on
# channels the regulatory domain allows without radar detection (the driver
# refuses injection elsewhere). Only counts are printed.
set -u
LOGDIR=${1:?log dir}
CHANNELS=${2:-1}
INDICES=${3:-127}
COUNT=${4:-20}
HERE=$(cd "$(dirname "$0")/.." && pwd)
KO=$HERE/driver/bcm4360.ko
LOG=$LOGDIR/txtest-$(date +%Y%m%d-%H%M%S).log
MON=bcmmon0

[[ $EUID -eq 0 ]] || { echo "run as root"; exit 1; }
[[ -f $KO ]] || { echo "build first: make -C driver"; exit 1; }
[[ -d $LOGDIR ]] || { echo "no such log directory: $LOGDIR"; exit 1; }

restore() {
  ip link del $MON 2>/dev/null
  rmmod bcm4360 2>/dev/null
  lsmod | grep -q '^wl ' || modprobe wl
  for i in $(seq 1 30); do
    [[ $(nmcli -t -f STATE g 2>/dev/null) == connected* ]] && break
    sleep 1
  done
  journalctl -k --since "@$START" --no-pager -o short-monotonic > "$LOG"
  [[ -n ${SUDO_USER:-} ]] && chown "$SUDO_USER" "$LOG"
  echo "network: $(nmcli -t -f STATE g)"
  echo "log: $LOG"
  grep -E 'bcm4360.*(registered|transmit|tx status|tx:|error|warn|MAC did|dropping)' "$LOG" | head -40
}
START=$(date +%s)
trap restore EXIT

rmmod wl || exit 1
modprobe mac80211 || exit 1
insmod "$KO" stage=16 tx=1 txpc=0 txidx=127 ${TXARGS:-} || exit 1
PHY=
for i in $(seq 1 20); do
  PHY=$(ls /sys/bus/pci/drivers/bcm4360/*/ieee80211/ 2>/dev/null | head -1)
  [[ -n $PHY ]] && break
  sleep 0.5
done
[[ -n $PHY ]] || { echo "no wiphy registered"; exit 1; }
iw phy "$PHY" interface add $MON type monitor || exit 1
for ch in $CHANNELS; do
  for idx in $INDICES; do
    ip link set $MON down
    echo "$idx" > /sys/module/bcm4360/parameters/txidx
    ip link set $MON up || exit 1
    if iw dev $MON set channel "$ch"; then
      for c in ${CORES:-1}; do
        echo "$c" > /sys/module/bcm4360/parameters/txcore
        out=$(python3 -I "$HERE/tools/txprobe.py" $MON "$ch" "$COUNT")
        echo "channel $ch, index $idx, cores $c: $out"
        [[ $out == *": 0 probe responses"* ]] || continue 3
      done
    else
      echo "channel $ch: set channel failed"
    fi
  done
done
