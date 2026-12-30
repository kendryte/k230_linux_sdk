# package/*/*.mk 的自动扫描只有一层深，wifi/<drv>/<drv>.mk 够不到，
# 仿 package/ai_demo/ai_demo.mk 的做法在这里再 include 一遍。
include $(sort $(wildcard package/wifi/*/*.mk))
