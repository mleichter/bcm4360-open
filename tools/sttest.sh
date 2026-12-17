#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Station test: swap wl for bcm4360.ko (stage 16, tx=1, power control),
# let NetworkManager connect the new interface to a known network, ping the
# gateway, swap back. Prints only states, counts, signal and rates: no
# addresses, network names or IP addresses.
# Usage (as root): [STARGS="txpwr=40"] [RTS=500] [ROAM=4] tools/sttest.sh LOGDIR [PINGS]
#   BAND=2|5 after connecting: if the link is in the other band, roam to the
#           strongest access point of the same network in this band (exit
#           if there is none), so that runs are comparable
#   FREQ=MHz with BAND: roam to the strongest access point on exactly this
#           frequency (control channel), also when already in the band
#   BSSID=ap with BAND: only this access point (never printed)
#   DL=url  afterwards: download url over the interface for up to 30 s and
#           print the size and speed (receive throughput)
#   IPERF=host afterwards: iperf3 15 s down (-R) and 15 s up against host
#   HOLD=s  with IPERF, afterwards: keep a download running for s seconds
#           (to watch the link from the access point's side)
#   RTS=n   afterwards: RTS threshold n bytes and 100 pings of 1200 bytes
#   ROAM=n  afterwards: n roams (wpa_supplicant reassociation) to another
#           access point of the same network, 20 pings after each; roam k
#           takes the k-th strongest other one (cycling), so that weaker
#           access points are visited too; ROAMPINGS=n pings per roam (20)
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
  grep -E 'bcm4360.*(registered|transmit|associated|beacon|tx power|tx status words|tx:|error|warn|MAC did|dropping)' "$LOG" | cut -d' ' -f4- | head -60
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

# BSSID / SSID stay in variables only
freq() { iw dev "$IF" link | awk '/freq:/{print int($2); exit}'; }
inband() {	# $1 MHz
  case $BAND in
    2) (( $1 >= 2412 && $1 <= 2484 ));;
    5) (( $1 >= 5180 && $1 <= 5885 ));;
  esac
}
want() { inband "$1" && [[ -z ${FREQ:-} || $1 == "$FREQ" ]]; }
cur() { iw dev "$IF" link | awk '/^Connected to/{print tolower($3)}'; }
if [[ $st == connected && -n ${BAND:-} ]] &&
   { ! want "$(freq)" || [[ -n ${BSSID:-} && $(cur) != "${BSSID,,}" ]]; }; then
  SSID=$(iw dev "$IF" link | sed -n 's/^\s*SSID: //p')
  iw dev "$IF" scan >/dev/null 2>&1
  tgt=$(iw dev "$IF" scan dump | awk -v ssid="$SSID" '
    /^BSS /{b=substr($2,1,17); f=0; s=-100}
    /freq:/{f=int($2)}
    /signal:/{s=$2}
    /^\s*SSID: /{if (substr($0, index($0,"SSID: ")+6)==ssid) print s, b, f}' |
    while read -r ts tb tf; do
      want "$tf" && [[ -z ${BSSID:-} || ${tb,,} == "${BSSID,,}" ]] && echo "$ts $tb $tf"
    done | sort -rn | head -1)
  if [[ -z $tgt ]]; then
    echo "band $BAND GHz: no access point of the network in this band"
    exit 1
  fi
  read -r tsig tb tf <<<"$tgt"
  wpa_cli -i "$IF" roam "$tb" >/dev/null
  for i in $(seq 1 100); do
    [[ $(iw dev "$IF" link | awk '/^Connected to/{print $3}') == "$tb" ]] && break
    sleep 0.1
  done
  want "$(freq)" && [[ -z ${BSSID:-} || $(cur) == "${BSSID,,}" ]] && r=yes || r=no
  echo "band $BAND GHz: moved to $tf MHz ($tsig dBm): $r"
  [[ $r == yes ]] || exit 1
  sleep 3	# addresses and routes settle
fi
echo "link: freq: $(freq) MHz"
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

pinggw() {	# $1 count, $2 size, $3 label
  local gw
  gw=$(ip -4 route show default dev "$IF" | awk '{print $3; exit}')
  [[ -n $gw ]] || { echo "$3: no IPv4 default route"; return; }
  ping -c "$1" -s "$2" -i 0.3 -I "$IF" "$gw" | grep -E 'packets|rtt' | sed "s/^/$3: /"
}

if [[ $st == connected && -n ${DL:-} ]]; then
  rxb=/sys/class/net/$IF/statistics/rx_bytes
  ( prev=$(<"$rxb"); line=""
    for i in $(seq 1 31); do sleep 1; cur=$(<"$rxb"); line+=" $(( (cur - prev) * 8 / 1000000 ))"; prev=$cur; done
    echo "download per second (Mbit/s):$line" ) > "$LOG.persec" &
  sampler=$!
  nstat -n >/dev/null 2>&1
  drop0=$(<"/sys/class/net/$IF/statistics/rx_dropped")
  curl -s --interface "$IF" --max-time 30 -o /dev/null -w '%{size_download} %{speed_download} %{time_starttransfer}\n' "$DL" |
    awk '{printf "download: %.1f MB, %.1f Mbit/s (first byte after %.2f s)\n", $1/1e6, $2*8/1e6, $3}'
  wait "$sampler"; cat "$LOG.persec"; rm -f "$LOG.persec"
  echo "download rx_dropped: $(( $(<"/sys/class/net/$IF/statistics/rx_dropped") - drop0 ))"
  nstat 2>/dev/null | grep -E 'TcpRetransSegs|TcpInSegs|TcpOutSegs|TCPOFOQueue|TCPOFODrop|TCPDSACKOldSent|TCPDSACKOfoSent|TCPRcvQDrop|TCPSACKReneging|TCPTimeouts|TCPAbortOn|InCsumErrors|TCPZeroWindowDrop|TCPBacklogDrop|IpInDiscards|IpInHdrErrors' |
    awk '{printf "download tcp: %s %s\n", $1, $2}'
  iw dev "$IF" station dump | grep -E 'rx drop misc|rx duplicates|rx packets|tx failed|tx retries' | sed 's/^\s*/download station: /'
fi

cpustat() { awk '/^cpu /{print $2+$3+$4+$5+$6+$7+$8, $5+$6, $8}' /proc/stat; }	# total, idle, softirq
irqsum() { grep -E 'bcm4360|wl' /proc/interrupts | head -1 | awk '{s=0; for(i=2;i<=NF;i++) if($i~/^[0-9]+$/) s+=$i; print s+0}'; }
iperfrun() {	# $1 label, $2... extra iperf3 args; prints rate, retransmits, per second, load
  local c0 c1 i0 i1 d0
  read -r -a c0 < <(cpustat); i0=$(irqsum); d0=$(<"/sys/class/net/$IF/statistics/rx_dropped")
  iperf_json "$@"
  read -r -a c1 < <(cpustat); i1=$(irqsum)
  awk -v t=$((c1[0]-c0[0])) -v idle=$((c1[1]-c0[1])) -v si=$((c1[2]-c0[2])) -v n="$(nproc)" \
      -v irq=$(( ${i1:-0} - ${i0:-0} )) -v drop=$(( $(<"/sys/class/net/$IF/statistics/rx_dropped") - d0 )) -v l="$1" \
      'BEGIN{if (t>0) printf "%s load: busy %.1f%% softirq %.1f%% of %d cpus, %d irqs/s, rx_dropped %d\n", l, 100*(t-idle)/t, 100*si/t, n, irq/15, drop}'
}
iperf_json() {
  iperf3 -c "$IPERF" --bind-dev "$IF" -t 15 -J "${@:2}" 2>/dev/null | python3 -c '
import json, sys
try:
    d = json.load(sys.stdin)
except ValueError:
    print(sys.argv[1] + ": no result"); sys.exit()
if "error" in d:
    print(sys.argv[1] + ": failed"); sys.exit()
e = d["end"]
print("%s: %.1f Mbit/s, sender retransmits %s" % (sys.argv[1],
      e["sum_received"]["bits_per_second"] / 1e6, e["sum_sent"].get("retransmits", "?")))
print("%s per second (Mbit/s): %s" % (sys.argv[1],
      " ".join("%d" % (i["sum"]["bits_per_second"] / 1e6) for i in d["intervals"])))
' "$1"
}

# IPERF=host: iperf3 server; the name is used here only, never printed
if [[ $st == connected && -n ${IPERF:-} ]]; then
  nstat -n >/dev/null 2>&1
  iperfrun "iperf down" -R
  nstat 2>/dev/null | grep -E 'TCPDSACKOldSent|TCPTimeouts|TCPOFOQueue' | awk '{printf "iperf down tcp: %s %s\n", $1, $2}'
  iperfrun "iperf up"
  iw dev "$IF" station dump | grep -E 'tx failed|tx retries' | sed 's/^\s*/iperf station: /'
  if [[ -n ${HOLD:-} ]]; then
    echo "hold: download for $HOLD s ($(date +%T))"
    iperf3 -c "$IPERF" --bind-dev "$IF" -R -t "$HOLD" -i 10 2>/dev/null |
      awk '/sec/ && !/sender|receiver/{print "hold:", $3, $(NF-1), $NF}'
    echo "hold: end ($(date +%T))"
  fi
fi

if [[ $st == connected && -n ${RTS:-} ]]; then
  PHY=$(ls /sys/bus/pci/drivers/bcm4360/*/ieee80211/ | head -1)
  iw phy "$PHY" set rts "$RTS" && echo "RTS threshold $RTS"
  pinggw 100 1200 "ping 1200 B with RTS"
  iw phy "$PHY" set rts off
fi

# current BSSID / SSID stay in variables only
bssid() { iw dev "$IF" link | awk '/^Connected to/{print $3}'; }
if [[ $st == connected && -n ${ROAM:-} ]]; then
  SSID=$(iw dev "$IF" link | sed -n 's/^\s*SSID: //p')
  for k in $(seq 1 "$ROAM"); do
    iw dev "$IF" scan >/dev/null 2>&1
    cur=$(bssid)
    # other BSS of the same network on 2.4 GHz ch 1-13 or 5 GHz ch 36-165,
    # sorted by signal; the k-th (cycling)
    tgt=$(iw dev "$IF" scan dump | awk -v ssid="$SSID" -v cur="$cur" '
      /^BSS /{b=substr($2,1,17); f=0; s=-100; n=""}
      /freq:/{f=int($2)}
      /signal:/{s=$2}
      /^\s*SSID: /{n=substr($0, index($0,"SSID: ")+6)
        if (n==ssid && b!=cur && ((f>=2412&&f<=2472)||(f>=5180&&f<=5825))) print s, b, f}' |
      sort -rn | awk -v k="$k" '{a[NR]=$0} END{if (NR) print a[(k-1)%NR+1]}')
    if [[ -z $tgt ]]; then echo "roam $k: no other access point usable"; break; fi
    read -r tsig tb tf <<<"$tgt"
    t0=$(date +%s.%N)
    wpa_cli -i "$IF" roam "$tb" >/dev/null
    ok=no
    for i in $(seq 1 100); do
      [[ $(bssid) == "$tb" ]] && { ok=yes; break; }
      sleep 0.1
    done
    t1=$(date +%s.%N)
    printf 'roam %d: to %s MHz (%s dBm): %s after %.1f s\n' "$k" "$tf" "$tsig" "$ok" \
      "$(awk -v a="$t0" -v b="$t1" 'BEGIN{print b-a}')"
    pinggw "${ROAMPINGS:-20}" 56 "ping after roam $k"
  done
  iw dev "$IF" station dump | grep -E 'tx packets|tx retries|tx failed|rx packets|signal avg' | sed 's/^\s*/station: /'
fi
