#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Station test: swap wl for bcm4360.ko (stage 16, tx=1, power control),
# let NetworkManager connect the new interface to a known network, ping the
# gateway, swap back. Prints only states, counts, signal and rates: no
# addresses, network names or IP addresses.
# Usage (as root): [STARGS="txpwr=40"] tools/sttest.sh LOGDIR [PINGS]
set -u
LOGDIR=${1:?log dir}
PINGS=${2:-20}
HERE=$(cd "$(dirname "$0")/.." && pwd)
KO=$HERE/driver/bcm4360.ko
LOG=$LOGDIR/sttest-$(date +%Y%m%d-%H%M%S).log

[[ $EUID -eq 0 ]] || { echo "run as root"; exit 1; }
[[ -f $KO ]] || { echo "build first: make -C driver"; exit 1; }
[[ -d $LOGDIR ]] || { echo "no such log directory: $LOGDIR"; exit 1; }

wl_if() {
  local d
  for d in /sys/class/net/*; do
    [[ -d $d/wireless || -d $d/phy80211 ]] && { basename "$d"; return; }
  done
}

restore() {
  rmmod bcm4360 2>/dev/null
  lsmod | grep -q '^wl ' || modprobe wl
  for i in $(seq 1 30); do
    [[ $(nmcli -t -f STATE g 2>/dev/null) == connected* ]] && break
    sleep 1
  done
  journalctl -k --since "@$START" --no-pager -o short-monotonic > "$LOG"
  [[ -n ${SUDO_USER:-} ]] && chown "$SUDO_USER" "$LOG"
  echo "network after restore: $(nmcli -t -f STATE g)"
  echo "log: $LOG"
  grep -E 'bcm4360.*(registered|transmit|associated|tx power|tx status words|tx:|error|warn|MAC did|dropping)' "$LOG" | cut -d' ' -f4- | head -30
}

OLD=$(wl_if)
OLDADDR=$([[ -n $OLD ]] && cat /sys/class/net/$OLD/address)
START=$(date +%s)
trap restore EXIT

rmmod wl || exit 1
modprobe mac80211 || exit 1
insmod "$KO" stage=16 tx=1 txpc=1 ${STARGS:-} || exit 1
IF=
for i in $(seq 1 20); do
  IF=$(ls /sys/bus/pci/drivers/bcm4360/*/net/ 2>/dev/null | head -1)
  [[ -n $IF ]] && break
  sleep 0.5
done
[[ -n $IF ]] || { echo "no network interface"; exit 1; }
if [[ -n $OLDADDR ]]; then
  PHY=$(ls /sys/bus/pci/drivers/bcm4360/*/ieee80211/ | head -1)
  [[ $(cat /sys/class/ieee80211/$PHY/macaddress) == "$OLDADDR" ]] && s=yes || s=no
  echo "interface up; permanent address same as with wl: $s"
fi

# the interface may still be renamed by udev: resolve it again each time
ifname() { ls /sys/bus/pci/drivers/bcm4360/*/net/ 2>/dev/null | head -1; }
last=
for i in $(seq 1 90); do
  IF=$(ifname)
  st=$(nmcli -t -f DEVICE,STATE d | awk -F: -v d="$IF" '$1==d{print $2}')
  [[ $st != "$last" ]] && { echo "t=${i}s: $st"; last=$st; }
  [[ $st == connected ]] && break
  sleep 1
done
IF=$(ifname)
echo "networks seen in scan: $(iw dev "$IF" scan dump 2>/dev/null | grep -c '^BSS')"
iw dev "$IF" link | grep -E 'signal|tx bitrate|rx bitrate' | sed 's/^\s*/link: /'
if [[ $st == connected ]]; then
  GW=$(ip -4 route show default dev "$IF" | awk '{print $3; exit}')
  if [[ -n $GW ]]; then
    ping -c "$PINGS" -i 0.3 -I "$IF" "$GW" | grep -E 'packets|rtt' | sed 's/^/ping gateway: /'
  else
    echo "no IPv4 default route on the interface"
  fi
  iw dev "$IF" station dump | grep -E 'tx packets|tx retries|tx failed|rx packets|signal avg' | sed 's/^\s*/station: /'
fi
