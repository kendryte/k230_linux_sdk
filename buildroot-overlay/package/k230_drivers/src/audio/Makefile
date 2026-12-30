# canaan-local.h picks between the real canaan_dw_pcm_*() functions and
# no-op stubs via #if IS_ENABLED(CONFIG_CANAAN_SND_DESIGNWARE_PCM), which
# needs the macro itself defined - CONFIG_CANAAN_SND_DESIGNWARE_PCM=y on
# the module-build command line only drives the obj-$/*-$ selection below,
# it doesn't reach the kernel's own generated autoconf.h used by #if.
ccflags-y += -DCONFIG_CANAAN_SND_DESIGNWARE_PCM=1

snd-soc-canaan-k230-audio-objs := canaan_k230_audio.o
obj-$(CONFIG_SND_SOC_CANAAN_K230_AUDIO) += snd-soc-canaan-k230-audio.o

snd-soc-canaan-k230-inno-objs := canaan_k230_inno.o
obj-$(CONFIG_SND_SOC_CANAAN_K230_INNO) += snd-soc-canaan-k230-inno.o

snd-soc-canaan-k230-pdm-objs := canaan_k230_pdm.o
obj-$(CONFIG_SND_SOC_CANAAN_K230_PDM) += snd-soc-canaan-k230-pdm.o

obj-$(CONFIG_CANAAN_SND_DESIGNWARE_I2S) += canaan-designware_i2s.o
canaan-designware_i2s-y := canaan-dwc-i2s.o
canaan-designware_i2s-$(CONFIG_CANAAN_SND_DESIGNWARE_PCM) += canaan-dwc-pcm.o

snd-soc-inno-k230_codec-objs := inno_k230_reg.o inno_k230.o
obj-$(CONFIG_SND_SOC_K230_INNO) += snd-soc-inno-k230_codec.o
