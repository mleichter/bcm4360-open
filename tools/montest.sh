#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Monitor-mode test: swap wl for bcm4360.ko (stage 16), count received
# frames on each channel with moncount.py, swap back.
# Usage (as root): tools/montest.sh [logdir] [channels]   e.g. tools/montest.sh . "1 44"
# WLAN is offline for the duration. Only counts are printed.
set -u
LOGDIR=${1:-.}
CHANNELS=${2:-"1 44"}
SECS=${SECS:-5}
HERE=$(cd "$(dirname "$0")/.." && pwd)
KO=$HERE/driver/bcm4360.ko
LOG=$LOGDIR/montest-$(date +%Y%m%d-%H%M%S).log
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
  [[ -n ${SUDO_USER:-${PKEXEC_UID:-}} ]] && chown "${SUDO_USER:-$(id -nu "$PKEXEC_UID")}" "$LOG"
  echo "network: $(nmcli -t -f STATE g)"
  echo "log: $LOG"
  grep -E 'bcm4360.*(registered|pci int|error|warn|MAC did)' "$LOG"
}
START=$(date +%s)
trap restore EXIT

rmmod wl || exit 1
modprobe mac80211 || exit 1
insmod "$KO" stage=16 tx=0 || exit 1
PHY=
for i in $(seq 1 20); do
  PHY=$(ls /sys/bus/pci/drivers/bcm4360/*/ieee80211/ 2>/dev/null | head -1)
  [[ -n $PHY ]] && break
  sleep 0.5
done
[[ -n $PHY ]] || { echo "no wiphy registered"; exit 1; }
iw phy "$PHY" interface add $MON type monitor || exit 1
ip link set $MON up || exit 1
for ch in $CHANNELS; do
  if iw dev $MON set channel "$ch"; then
    python3 -I "$HERE/tools/moncount.py" $MON "$SECS" | sed "s/^/channel $ch: /"
  else
    echo "channel $ch: set channel failed"
  fi
done
