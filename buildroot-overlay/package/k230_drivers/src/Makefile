# Each subdirectory gates its own module build on the Kconfig symbol it
# always used (CONFIG_DRM_CANAAN, CONFIG_SOC_K230_GDMA, etc. - unchanged
# from when each of these was its own buildroot package), so recursing
# into all of them unconditionally is safe: a subdirectory whose symbol
# is off just builds nothing. noc/ and nonai2d/ never had such a symbol
# of their own (they built unconditionally as standalone packages), so
# they get a real gate here instead.
obj-y += audio/
obj-y += drm/
obj-y += dw200/
obj-y += gdma/
obj-y += gnne/
obj-$(CONFIG_K230_DRIVERS_NOC) += noc/
obj-y += panel_canaan/
obj-y += vpu/
obj-$(CONFIG_K230_DRIVERS_NONAI2D) += nonai2d/
