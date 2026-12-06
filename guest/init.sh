#!/bin/sh
set -eu

trap 'echo THERMOMETER_GUEST_FAILED; poweroff -f' EXIT

mkdir -p /dev /proc /sys
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
modprobe virtio_pci
modprobe virtio_net
ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up

echo 'THERMOMETER_GUEST_PUBLISHING'
mosquitto_pub -h 10.0.2.100 -p 1883 -q 1 -t lab/thermometer/temperature -l < /samples.jsonl
echo 'THERMOMETER_GUEST_OK'
trap - EXIT
poweroff -f
