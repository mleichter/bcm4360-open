#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Hardware test: swap wl for bcm4360.ko, capture the kernel log, swap back.
# Usage (as root): tools/hwtest.sh "<module parameters>" [logdir]
#   e.g. tools/hwtest.sh "" ; tools/hwtest.sh "stage=7" ; tools/hwtest.sh "stage=9"
# WLAN is offline for a few seconds. Reconnects with NetworkManager.
set -u
PARAMS=${1:-}
[[ " $PARAMS" == *" stage="* ]] || PARAMS="stage=0 $PARAMS"	# the module defaults to stage 16
PARAMS=${PARAMS% }
LOGDIR=${2:-.}
HERE=$(cd "$(dirname "$0")/.." && pwd)
KO=$HERE/driver/bcm4360.ko
LOG=$LOGDIR/hwtest-$(date +%Y%m%d-%H%M%S)-${PARAMS// /_}.log

[[ $EUID -eq 0 ]] || { echo "run as root"; exit 1; }
[[ -f $KO ]] || { echo "build first: make -C driver"; exit 1; }
[[ -d $LOGDIR ]] || { echo "no such log directory: $LOGDIR"; exit 1; }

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
# shellcheck disable=SC2086
insmod "$KO" $PARAMS
sleep 2
