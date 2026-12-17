#!/bin/sh
# run on watch as root: exercises --auto state machine with fast settings (ignores charger)
O=/home/ceres/sleeplog/autotest.out
rm -rf /home/ceres/sleeplog/test
echo "suspend_before=$(dmesg | grep -c 'suspend entry')" > $O
/usr/bin/sleeplogd --auto -c /home/ceres/sleeplog/autotest.conf >> $O 2>&1 &
P=$!
sleep ${1:-150}
kill $P
sleep 4
echo "suspend_after=$(dmesg | grep -c 'suspend entry')" >> $O
echo DONE >> $O
