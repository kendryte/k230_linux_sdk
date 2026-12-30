// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/platform_device.h>
#include "canaan_k230_audio.h"
//#include <asm/io.h>
#include <linux/io.h>
#include <linux/of.h>

struct canaan_audio_data {
	struct platform_device *pdev;
	void __iomem *base;
	phys_addr_t phys;
};

static struct canaan_audio_data sai = { 0 };

/*
 * Set once the PDM card has claimed pdm_conf_0's input mode. Both cards want
 * that field and only one of them can have it, and they probe in an order
 * nothing here controls, so the I2S side defers to this whichever runs first.
 * See audio_pdm_input_select().
 */
static bool pdm_owns_input_mode;

/*
 * The register layouts below are __packed bitfield structs, which lets the
 * compiler pick whatever access width covers the fields being touched: a
 * single-bit update in the low byte becomes an lbu/sb pair and a two-field
 * update becomes an sh. This block only answers to 32-bit accesses, so the
 * narrow ones are dropped on the floor - the write appears to succeed and the
 * register keeps its old value.
 *
 * Qualifying the pointers volatile is what keeps that from happening:
 * -fstrict-volatile-bitfields makes the compiler access a volatile bitfield
 * using its declared type, so every access below is a full 32-bit lw/sw. Drop
 * the qualifier and writes to pdm_enable, pdm_chl_num and pdm_dma_fifo_th stop
 * arriving, which leaves the receiver idle and the DMA channel reporting a
 * device timeout with nothing to point at.
 */

void audio_i2s_in_init(void)
{
	if (sai.base) {
		volatile struct audio_in_reg_s *audio_in_reg = sai.base;

		/*
		 * Point IO35 and IO37 at the I2S transmitter, unless a PDM
		 * board has claimed them for its first two data lines - that
		 * board has nowhere else to take them from, while I2S output on
		 * those two pins is something only some boards use.
		 */
		if (!pdm_owns_input_mode)
			audio_in_reg->audio_in_pdm_conf_0.audio_in_mode =
				AUDIO_IO_OUT_MODE_I2S;
		audio_in_reg->audio_in_agc_para_4.agc_bypass = AUDIO_ENABLE;
	}
}
EXPORT_SYMBOL_GPL(audio_i2s_in_init);

void audio_i2s_out_init(bool enable, uint32_t word_len)
{
	enum audio_out_data_width_e out_word_len = AUDIO_OUT_TYPE_32BIT;

	if (word_len == 32)
		out_word_len = AUDIO_OUT_TYPE_32BIT;
	else if (word_len == 24)
		out_word_len = AUDIO_OUT_TYPE_24BIT;
	else if (word_len == 16)
		out_word_len = AUDIO_OUT_TYPE_16BIT;

	if (sai.base) {
		volatile struct audio_out_reg_s *audio_out_reg =
			sai.base + 0x800;

		audio_out_reg->audio_out_ctl.data_type = out_word_len;
		audio_out_reg->audio_out_ctl.mode = AUDIO_OUT_MODE_I2S; /* i2s/pdm/tdm mode */
		audio_out_reg->audio_out_ctl.enable =
		enable ? AUDIO_ENABLE : AUDIO_DISABLE; /* enable audio out */
	}
}
EXPORT_SYMBOL_GPL(audio_i2s_out_init);

void audio_i2s_enable_audio_codec(bool use_audio_codec)
{
	if (sai.base) {
		volatile struct audio_in_reg_s *audio_in_reg = sai.base;

		//是否启用内置codec
		audio_in_reg->audio_in_pdm_conf_0.audio_codec_bypass = !use_audio_codec;

	}
}
EXPORT_SYMBOL_GPL(audio_i2s_enable_audio_codec);

/*
 * The PDM receiver lives in the same register block as the I2S glue above, and
 * that block is already claimed by this driver, so the PDM driver cannot map it
 * a second time. It calls in here instead, the same way canaan_k230_inno.c does
 * for the I2S side.
 */
bool audio_pdm_available(void)
{
	return sai.base != NULL;
}
EXPORT_SYMBOL_GPL(audio_pdm_available);

/*
 * Where the PDM receiver drops finished samples. One 32-bit read pops one
 * sample: 4 bits of channel tag plus 24 bits of PCM, placed either in the high
 * or the low 28 bits depending on pdm_in_endian.
 */
phys_addr_t audio_pdm_fifo_phys_addr(void)
{
	return sai.phys + offsetof(struct audio_in_reg_s, audio_in_pdm2pcm_data);
}
EXPORT_SYMBOL_GPL(audio_pdm_fifo_phys_addr);

/*
 * Says where the PDM receiver's first two inputs come from. This is pdm_conf_0
 * bits 7:6, a second mux behind the pin controller: IO37 and IO35 have the two
 * I2S output data lines and PDM inputs 0 and 1 on the same alt function, and
 * this field is what separates them.
 *
 * Selecting I2S hands IO37 and IO35 to the transmitter and leaves inputs 0 and
 * 1 on their other pins, IO27 and IO28. Selecting PDM does the reverse: inputs
 * 0 and 1 are then fed from IO37 and IO35, and IO27 and IO28 no longer reach
 * the receiver however the pin controller has muxed them. Inputs 2 and 3, on
 * IO36 and IO34, are outside this and work either way.
 *
 * A board with its data lines on IO27 and IO28 therefore wants the I2S setting,
 * which is what the I2S card programs anyway, so PDM capture costs it nothing.
 * Only a board on IO35 and IO37 has to take the field, and it gives up I2S
 * output data on those two pins to do so.
 */
void audio_pdm_input_select(bool io35_37)
{
	pdm_owns_input_mode = io35_37;

	if (sai.base) {
		volatile struct audio_in_reg_s *audio_in_reg = sai.base;

		audio_in_reg->audio_in_pdm_conf_0.audio_in_mode =
			io35_37 ? AUDIO_IO_IN_MODE_PDM : AUDIO_IO_OUT_MODE_I2S;
	}
}
EXPORT_SYMBOL_GPL(audio_pdm_input_select);

/*
 * Set up the PDM receive path. Passing chl_num == 0 shuts the receiver down and
 * clears its FIFO; any other value starts it. Everything else is programmed the
 * same way either time, so a stop/start pair does not need a full reconfigure.
 */
void audio_pdm_in_init(unsigned int oversample, unsigned int chl_num,
		       unsigned int edge, unsigned int align,
		       unsigned int fifo_th)
{
	volatile struct audio_in_reg_s *audio_in_reg = sai.base;

	if (!audio_in_reg)
		return;

	audio_in_reg->audio_in_agc_para_4.agc_bypass = AUDIO_ENABLE;

	audio_in_reg->audio_in_pdm_ch_conf.pdm_chl_num = chl_num;
	audio_in_reg->audio_in_pdm_ch_conf.pdm_pn_sel = edge;

	/* Spike suppression off: no board has needed it so far. */
	audio_in_reg->audio_in_pdm_clk_spike.pdmin_clk_spike_cnt = 0;
	audio_in_reg->audio_in_pdm_clk_spike.pdmin_clk_spike_th = 0;
	audio_in_reg->audio_in_pdm_ch_spike.pdmin_ch0_spike_cnt = 0;
	audio_in_reg->audio_in_pdm_ch_spike.pdmin_ch0_spike_th = 0;

	/*
	 * The decimation chain depends on how many PDM clocks make up one
	 * sample: 32x runs the CIC alone, 64x adds the half-band filter, and
	 * 128x additionally switches the CIC from 16th to 32nd order.
	 */
	switch (oversample) {
	case AUDIO_PDM_OVERSAMPLE_32:
		audio_in_reg->audio_in_pdm_conf_1.ord_select = AUDIO_IN_PDM_CIC16;
		audio_in_reg->audio_in_pdm_bypass.hbf_dsmpl_fir_bypass = 1;
		break;
	case AUDIO_PDM_OVERSAMPLE_128:
		audio_in_reg->audio_in_pdm_conf_1.ord_select = AUDIO_IN_PDM_CIC32;
		audio_in_reg->audio_in_pdm_conf_0.hbf_enable = 1;
		break;
	case AUDIO_PDM_OVERSAMPLE_64:
	default:
		audio_in_reg->audio_in_pdm_conf_1.ord_select = AUDIO_IN_PDM_CIC16;
		audio_in_reg->audio_in_pdm_conf_0.hbf_enable = 1;
		break;
	}

	audio_in_reg->audio_in_pdm_conf_0.pdm_in_endian = align;
	audio_in_reg->audio_in_pdm_conf_0.pdm_dma_fifo_th = fifo_th;

	if (chl_num == 0) {
		audio_in_reg->audio_in_pdm_conf_0.mpf_enable = 0;
		audio_in_reg->audio_in_pdm_conf_0.pdm_enable = 0;
		audio_in_reg->audio_in_pdm_conf_0.pdm_fifo_clear = 1;
	} else {
		audio_in_reg->audio_in_pdm_conf_0.mpf_enable = 1;
		audio_in_reg->audio_in_pdm_conf_0.pdm_enable = 1;
		audio_in_reg->audio_in_pdm_conf_0.pdm_fifo_clear = 0;
	}
}
EXPORT_SYMBOL_GPL(audio_pdm_in_init);

/* The overrun latch is write-0-to-clear and has no other valid bits. */
void audio_pdm_irq_clear(void)
{
	if (sai.base) {
		volatile struct audio_in_reg_s *audio_in_reg = sai.base;

		audio_in_reg->audio_in_pdm_interrupt = 0;
	}
}
EXPORT_SYMBOL_GPL(audio_pdm_irq_clear);

static int canaan_audio_probe(struct platform_device *pdev)
{
	struct resource *res;
	void __iomem *base;
	int ret = 0;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);

	base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(base))
		return PTR_ERR(base);

	sai.base = base;
	sai.phys = res->start;

	platform_set_drvdata(pdev, &sai);

	return ret;
}

static int canaan_audio_remove(struct platform_device *pdev)
{
	//struct canaan_audio_data *priv = platform_get_drvdata(pdev);

	return 0;
}

static const struct of_device_id canaan_audio_ids[] = {
	{
		.compatible = "canaan,k230-audio",
	},
	{ /* sentinel */ },
};

static struct platform_driver canaan_audio_driver = {
	.driver = {
		.name = "k230-audio",
		.of_match_table = of_match_ptr(canaan_audio_ids),
	},
	.probe = canaan_audio_probe,
	.remove = canaan_audio_remove,
};

module_platform_driver(canaan_audio_driver);

MODULE_DESCRIPTION("k230 audio interface");
MODULE_LICENSE("GPL");
