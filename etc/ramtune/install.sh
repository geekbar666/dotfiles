#!/bin/sh
# Run with: sudo sh ~/ramtune/install.sh
set -e
d=$(dirname "$0")
install -m 755 "$d/reclaim-idle" /usr/local/sbin/reclaim-idle
install -m 644 "$d/reclaim-idle.service" "$d/reclaim-idle.timer" /etc/systemd/system/
install -m 644 "$d/99-zram.conf" /etc/sysctl.d/99-zram.conf
install -m 644 "$d/zram-generator.conf" /etc/systemd/zram-generator.conf
mkdir -p /etc/systemd/journald.conf.d
install -m 644 "$d/journald-size.conf" /etc/systemd/journald.conf.d/50-size.conf
sysctl -q -p /etc/sysctl.d/99-zram.conf
systemctl daemon-reload
systemctl restart systemd-journald
journalctl --vacuum-size=100M >/dev/null
systemctl enable --now reclaim-idle.timer
systemctl start reclaim-idle.service
echo "done"
