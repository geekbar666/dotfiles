#!/bin/sh
# Run with: sudo sh ~/ramtune/step2.sh   (huge pages -> madvise)
set -e
d=$(dirname "$0")
install -m 644 "$d/thp-madvise.conf" /etc/tmpfiles.d/thp-madvise.conf
install -m 644 "$d/99-zram.conf" /etc/sysctl.d/99-zram.conf
echo madvise > /sys/kernel/mm/transparent_hugepage/enabled
/usr/sbin/sysctl -q -p /etc/sysctl.d/99-zram.conf
echo "done"
