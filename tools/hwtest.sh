#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Hardware test: swap wl for bcm4360.ko, capture the kernel log, swap back.
# Usage (as root): tools/hwtest.sh [active=0|1] [logdir]
# WLAN is offline for a few seconds. Reconnects with NetworkManager.
set -u
ACTIVE=${1:-0}
LOGDIR=${2:-.}
HERE=$(cd "$(dirname "$0")/.." && pwd)
KO=$HERE/driver/bcm4360.ko
LOG=$LOGDIR/hwtest-$(date +%Y%m%d-%H%M%S)-active$ACTIVE.log

[[ $EUID -eq 0 ]] || { echo "run as root"; exit 1; }
[[ -f $KO ]] || { echo "build first: make -C driver"; exit 1; }

restore() {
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
  grep -E 'bcm4360' "$LOG"
}
START=$(date +%s)
trap restore EXIT

rmmod wl || exit 1
insmod "$KO" active="$ACTIVE"
sleep 2
