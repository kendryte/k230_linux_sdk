# tts_src/CMakeLists.txt 硬链 alure2/libopenal.so，模板默认依赖里没有，
# 不声明的话 per-package 隔离下这两个库进不了本包 staging，链接必挂
TTS_ZH_DEPENDENCIES = openal alure

$(AI_DEMO_MKF_COMMON)
