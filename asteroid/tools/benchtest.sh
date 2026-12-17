#!/bin/sh
# benchtest.sh <name> <seconds> [extra sleeplogd args]  -- run on the watch as root
N=$1; S=$2; shift 2
mkdir -p /home/ceres/sleeplog
susp0=$(dmesg | grep -c -E "PM: suspend entry|suspend entry")
cap0=$(cat /sys/class/power_supply/battery/capacity)
echo "[$N] start $(date +%T) cap=$cap0 status=$(cat /sys/class/power_supply/battery/status) suspends_in_dmesg=$susp0"
/usr/bin/sleeplogd -o /home/ceres/sleeplog/bench-$N.slg -d $S "$@" > /home/ceres/sleeplog/bench-$N.log 2>&1 &
sleep 3
dbus-send --system --type=method_call --dest=com.nokia.mce /com/nokia/mce/request com.nokia.mce.request.req_display_state_off
sleep $((S - 1))
wait
susp1=$(dmesg | grep -c -E "PM: suspend entry|suspend entry")
echo "[$N] end $(date +%T) cap=$(cat /sys/class/power_supply/battery/capacity) suspends_in_dmesg=$susp1 size=$(stat -c %s /home/ceres/sleeplog/bench-$N.slg)"
cat /home/ceres/sleeplog/bench-$N.log
