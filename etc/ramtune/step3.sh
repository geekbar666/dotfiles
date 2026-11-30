#!/bin/sh
# Run with: sudo sh ~/ramtune/step3.sh
# Masks unused services, blacklists unused drivers, makes the reclaim timer stronger (15%).
d=$(dirname "$0")
# accounts-daemon NOT masked any more (2026-11-30): Flatpak 1.16 needs it, every `flatpak run` failed without it
systemctl mask --now switcheroo-control.service low-memory-monitor.service
systemctl mask --now avahi-daemon.service avahi-daemon.socket
install -m 644 "$d/blacklist-unused.conf" /etc/modprobe.d/blacklist-unused.conf
modprobe -r kvm_intel kvm e1000e uvcvideo 2>/dev/null
install -m 755 "$d/reclaim-idle" /usr/local/sbin/reclaim-idle
update-initramfs -u >/dev/null 2>&1
echo "done"
