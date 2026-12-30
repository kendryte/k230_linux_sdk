#!/bin/sh

modprobe snd-soc-canaan-k230-audio
modprobe snd-soc-canaan-k230-inno
modprobe snd-soc-canaan-k230-pdm
modprobe canaan-designware_i2s
modprobe snd-soc-inno-k230_codec

# panel-canaan-universal must load before canaan-drm: canaan-drm's first
# component_bind_all() fails if the panel isn't registered yet, and the
# retry path once the panel shows up has a bug that corrupts the kernel
# heap (reproducible oops later in unrelated code - dmesg, netlink, sshd).
# See rootfs_overlay/etc/init.d/S30k230_drivers for the in-tree-Makefile
# link-order explanation.
modprobe k230-gdma
modprobe panel-canaan-universal
modprobe canaan-drm

modprobe k230_dw200
modprobe k230_gnne
modprobe k230_ai2d
modprobe amvx
modprobe noc
