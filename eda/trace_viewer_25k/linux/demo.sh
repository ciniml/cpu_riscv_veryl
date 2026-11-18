#!/bin/sh
# CPU trace demo for the Tang Primer 20K Linux: workloads in turn (5..12 s each) with 3 s
# idle in between; `mark <id>` before each labels it for the 25K trace viewer
# (ids = TASK_NAME in ../sw/viewer.c: 0 idle 1 coremark 2 dhrystone 3 whetstone 4 mbw
# 5 md5sum urandom 6 gzip). Installed in /tmp by push20k.py, or built into the initramfs as
# /usr/bin/trace-demo + /etc/init.d/S99tracedemo (make overlay, BR2_ROOTFS_OVERLAY).
M=$(dirname "$0")/mark
idle() { $M 0; sleep 3; }
while true; do
  $M 1; coremark >/dev/null 2>&1; idle
  $M 2; dhrystone 50000 >/dev/null 2>&1; idle
  $M 3; whetstone 20 >/dev/null 2>&1; idle
  $M 4; mbw -q -n 3 1 >/dev/null 2>&1; idle
  $M 5; dd if=/dev/urandom bs=64k count=4 2>/dev/null | md5sum >/dev/null; idle
  $M 6; head -c 131072 /bin/busybox | gzip -c >/dev/null; idle
done
