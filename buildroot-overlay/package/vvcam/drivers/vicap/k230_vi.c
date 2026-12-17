/* Copyright (c) 2023, Canaan Bright Sight Co., Ltd
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 * 1. Redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
 * CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
 * INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "k230_vi.h"
#include <asm/mmio.h>
#include <asm/io.h>
#include <linux/bug.h>
#include <linux/delay.h>
#include <linux/kernel.h>

static u8 *g_vi_addr = NULL;

/* Last lane count from set_config. 4-lane FIFO recovery must not run on 2-lane. */
static u32 g_vi_last_mipi_lanes = MIPI_2LANE;

/* VI_CSI_IPI_HALT_CFG bit9 is lane_num: 1 = 2-lane, 0 = 4-lane.
 * bit10 selects the PHY test port. 4-lane keeps PHY1 selected. */
#define VI_CSI_CFG_4LANE  0x400u
#define VI_CSI_CFG_2LANE  0x200u

void kd_vi_restore_csi_cfg(void)
{
    if (!g_vi_addr || g_vi_last_mipi_lanes != MIPI_4LANE)
        return;

    k230_phy_clk_4lane(g_vi_addr);
    writel(VI_CSI_CFG_4LANE, g_vi_addr + VI_CSI_IPI_HALT_CFG);
}

static void dwc_rst_csi(enum csi_num csi_num)
{
    writel(0x01, (g_vi_addr + (csi_num * 0x800))  + DWC_CSI2_RESETN);
}

static void dwc_set_lan_num(enum csi_num csi_num, u32 lan_num, u32 freq)
{
    /* Indexed by enum mipi_phy_freq. 4-lane matches dwc_csi_phy_init().
     * 2-lane differs only at 800M, which stays on the legacy 0x14. */
    static const u32 code_4lane[] = {
        0, DWC_HSFREQRANGE_800M, DWC_HSFREQRANGE_800M, DWC_HSFREQRANGE_1200M,
        DWC_HSFREQRANGE_1500M, DWC_HSFREQRANGE_1600M, DWC_HSFREQRANGE_1800M
    };
    static const u32 code_2lane[] = {
        0, DWC_HSFREQRANGE_2LANE_800M, DWC_HSFREQRANGE_800M, DWC_HSFREQRANGE_1200M,
        DWC_HSFREQRANGE_1500M, DWC_HSFREQRANGE_1600M, DWC_HSFREQRANGE_1800M
    };
    u32 idx;
    u32 code;

    BUILD_BUG_ON(MIPI_PHY_800M != 1);
    BUILD_BUG_ON(MIPI_PHY_891M != 2);
    BUILD_BUG_ON(MIPI_PHY_1200M != 3);
    BUILD_BUG_ON(MIPI_PHY_1500M != 4);
    BUILD_BUG_ON(MIPI_PHY_1600M != 5);
    BUILD_BUG_ON(MIPI_PHY_1800M != 6);
    BUILD_BUG_ON(ARRAY_SIZE(code_4lane) != MIPI_PHY_1800M + 1);
    BUILD_BUG_ON(ARRAY_SIZE(code_2lane) != MIPI_PHY_1800M + 1);

    if (freq >= MIPI_PHY_800M && freq <= MIPI_PHY_1800M)
        idx = freq;
    else
        idx = MIPI_PHY_1200M;
    code = code_4lane[idx];

    if (lan_num == MIPI_4LANE) {
        u8 *csi = g_vi_addr + (csi_num * 0x800);

        writel(0x0, csi + DWC_CSI2_RESETN);
        k230_phy_clk_4lane(g_vi_addr);
        writel(0x00000051 | (code << 25), g_vi_addr + ((csi_num - 1) * 0x8));
        writel(0x00000051 | (code << 25), g_vi_addr + (csi_num * 0x8));
        writel(lan_num, csi + DWC_LANES_NUM);
        writel(0x1, csi + DWC_CSI2_RESETN);
    } else {
        dwc_rst_csi(csi_num);
        writel(0x00000051 | (code_2lane[idx] << 25),
               g_vi_addr + ((csi_num - 1) * 0x8));
        writel(lan_num, (g_vi_addr + (csi_num * 0x800)) + DWC_LANES_NUM);
    }
}

static int kd_vi_set_ipi_attr(enum csi_num csi, enum vi_ipi ipi, struct vi_ipi_attr *attr)
{
    u32 reg = 0;

    if ((csi > CSI2) || (!attr) || (ipi > IPI3)) {
        printk("%s, invalid param, csi(%d), ipi(%d)\n", __func__, csi, ipi);
        return -1;
    }

    switch(ipi)
    {
        case IPI1 :
            /* Soft-reset and MEM_FLUSH are 4-lane only. On 2-lane they black the frame. */
            if (g_vi_last_mipi_lanes == MIPI_4LANE) {
                writel(0x0, (g_vi_addr + (csi * 0x800)) + DWC_IPI_SOFTRSTN);
                writel(0x1111, (g_vi_addr + (csi * 0x800)) + DWC_IPI_SOFTRSTN);
            }

            writel(0x0, (g_vi_addr + (csi * 0x800)) + DWC_IPI_VCID);

            writel(attr->hsa, (g_vi_addr + (csi * 0x800)) + DWC_IPI_HSA_TIME);
            //set hbp
            writel(attr->hbp, (g_vi_addr + (csi * 0x800)) + DWC_IPI_HBP_TIME);
            //set csi sync
            if(attr->is_csi_sync_event == 1)
                writel(0x1030000, (g_vi_addr + (csi * 0x800)) + 0xac);
            // set work mode
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            reg = (reg & ~(BIT_MASK(0))) | (0 << 0);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            // set data type
            writel(attr->data_type, (g_vi_addr + (csi * 0x800)) + DWC_IPI_DATA_TYPE);
            // set cut through
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            reg = (reg & ~(BIT_MASK(16))) | (0x1 << 16);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            // set interface = 16
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            reg = (reg & ~(BIT_MASK(8))) | (0x1 << 8);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            if (g_vi_last_mipi_lanes == MIPI_4LANE) {
                /* bit8: flush the IPI FIFO on frame start. */
                writel(0x100, (g_vi_addr + (csi * 0x800)) + DWC_IPI_MEM_FLUSH);
            } else {
                /* A previous 4-lane config leaves this bit set. On 2-lane it blacks the frame. */
                writel(0x0, (g_vi_addr + (csi * 0x800)) + DWC_IPI_MEM_FLUSH);
            }
            //enable ipi
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            reg = (reg & ~(BIT_MASK(24))) | (0x1 << 24);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI_MODE);
            break;

        case IPI2 :
            writel(0x1, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_VCID);

            //set hsa
            writel(attr->hsa, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_HSA_TIME);
            //set hbp
            writel(attr->hbp, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_HBP_TIME);
            //set csi sync
            if(attr->is_csi_sync_event == 1)
                writel(0x1030000, (g_vi_addr + (csi * 0x800)) + 0x21c);
            // set work mode
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            reg = (reg & ~(BIT_MASK(0))) | (0 << 0);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            // set data type
            writel(attr->data_type, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_DATA_TYPE);
            // set cut through
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            reg = (reg & ~(BIT_MASK(16))) | (0x1 << 16);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            // set interface = 16
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            reg = (reg & ~(BIT_MASK(8))) | (0x1 << 8);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            //enable ipi
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);
            reg = (reg & ~(BIT_MASK(24))) | (0x1 << 24);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI2_MODE);

            break;

        case IPI3 :
            writel(0x2, (g_vi_addr + (csi * 0x800))  + DWC_IPI3_VCID);

            //set hsa
            writel(attr->hsa, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_HSA_TIME);
            //set hbp
            writel(attr->hbp, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_HBP_TIME);
            //set csi sync
            if(attr->is_csi_sync_event == 1)
                writel(0x1030000, (g_vi_addr + (csi * 0x800)) + 0x23c);
            // set work mode
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            reg = (reg & ~(BIT_MASK(0))) | (0 << 0);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            // set data type
            writel(attr->data_type, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_DATA_TYPE);
            // set cut through
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            reg = (reg & ~(BIT_MASK(16))) | (0x1 << 16);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            // set interface = 16
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            reg = (reg & ~(BIT_MASK(8))) | (0x1 << 8);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            //enable ipi
            reg = readl((g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            reg = (reg & ~(BIT_MASK(24))) | (0x1 << 24);
            writel(reg, (g_vi_addr + (csi * 0x800)) + DWC_IPI3_MODE);
            break;

        default :
            break;
    }

    return 0;
}

int kd_vi_bind_source(k_vicap_data_source source, enum vi_dvp_port port)
{
    u32 reg = 0;

    if ((source > SOURCE_CSI2) || (port > VI_DVP_PORT2)) {
        printk("%s invalid param.\n", __func__);
        return -1;
    }
    printk("%s source(%d), port(%d)\n", __func__, source, port);
    switch (port)
    {
        case VI_DVP_PORT0:
            reg = readl(g_vi_addr + VI_IMG_DVP_SELECT_CTL);
            reg = (reg & ~(GENMASK(2, 0))) | (source << 0);
            writel(reg, g_vi_addr + VI_IMG_DVP_SELECT_CTL);
            break;

        case VI_DVP_PORT1:
            reg = readl(g_vi_addr + VI_IMG_DVP_SELECT_CTL);
            reg = (reg & ~(GENMASK(5, 3))) | (source << 3);
            writel(reg, g_vi_addr + VI_IMG_DVP_SELECT_CTL);
            break;

        case VI_DVP_PORT2:
            reg = readl(g_vi_addr + VI_IMG_DVP_SELECT_CTL);
            reg = (reg & ~(GENMASK(8, 6))) | (source << 6);
            writel(reg, g_vi_addr + VI_IMG_DVP_SELECT_CTL);
            break;

        default:
            break;
    }
    return 0;
}

/* Point every DVP port other than @keep that still selects @source back at
 * its own CSI, so @source reaches the ISP through @keep only. */
void kd_vi_unbind_source_except(k_vicap_data_source source, enum vi_dvp_port keep)
{
    static const k_vicap_data_source own[VI_DVP_PORT_MAX] = {
        SOURCE_CSI0, SOURCE_CSI1, SOURCE_CSI2
    };
    u32 reg = readl(g_vi_addr + VI_IMG_DVP_SELECT_CTL);
    int port;

    for (port = VI_DVP_PORT0; port < VI_DVP_PORT_MAX; port++) {
        u32 shift = port * 3;
        k_vicap_data_source alt;

        if (port == keep || ((reg >> shift) & 0x7) != source)
            continue;
        alt = (own[port] != source) ? own[port] : own[keep];
        reg = (reg & ~(0x7 << shift)) | (alt << shift);
    }
    writel(reg, g_vi_addr + VI_IMG_DVP_SELECT_CTL);
}

int kd_vi_set_config(struct vi_attr *attr)
{
    struct vi_ipi_attr ipi;

    if(!attr) {
        printk("%s attr is null\n", __func__);
        return -1;
    }

    g_vi_last_mipi_lanes = attr->mipi_lanes;

    // set lan num
    dwc_set_lan_num(attr->csi_num, attr->mipi_lanes, attr->phy_freq);
    // set csi
    switch(attr->hdr_mode)
    {
        case LINERA_MODE:
            //set ipi csi
            ipi.work_mode = CSI_CAMERA_MODE;
            ipi.data_type = attr->data_type;
            ipi.is_csi_sync_event = 1;
            ipi.hsa = 10;
            ipi.hbp = 10;
            kd_vi_set_ipi_attr(attr->csi_num, IPI1, &ipi);
            break;

        case VCID_HDR_2FRAME:
            //set ipi csi
            ipi.work_mode = CSI_CAMERA_MODE;
            ipi.data_type = attr->data_type;
            ipi.is_csi_sync_event = 1;
            ipi.hsa = 10;
            ipi.hbp = 10;

            kd_vi_set_ipi_attr(attr->csi_num, IPI1, &ipi);
            kd_vi_set_ipi_attr(attr->csi_num, IPI2, &ipi);
            break;

        case VCID_HDR_3FRAME:
            //set ipi csi
            ipi.work_mode = CSI_CAMERA_MODE;
            ipi.data_type = attr->data_type;
            ipi.is_csi_sync_event = 1;
            ipi.hsa = 10;
            ipi.hbp = 10;

            kd_vi_set_ipi_attr(attr->csi_num, IPI1, &ipi);
            kd_vi_set_ipi_attr(attr->csi_num, IPI2, &ipi);
            kd_vi_set_ipi_attr(attr->csi_num, IPI3, &ipi);
            break;

        case SONY_HDR_3FRAME:
            break;

        case SONY_HDR_2FRAME:
            break;
    }

    writel(attr->mipi_lanes == MIPI_4LANE ? VI_CSI_CFG_4LANE : VI_CSI_CFG_2LANE,
           g_vi_addr + VI_CSI_IPI_HALT_CFG);

    /*
     * Each CSI owns one bit pair of VI_CAP_STC_VI_HDR: CSI0 [1:0],
     * CSI1 [3:2], CSI2 [5:4]. 1 is two frames, 2 is three frames, 0 is
     * linear. The other CSIs keep the bits they already have.
     */
    if (attr->csi_num >= CSI0 && attr->csi_num <= CSI2) {
        u32 shift = ((u32)attr->csi_num - (u32)CSI0) * 2;
        u32 val = 0;
        u32 reg;

        if (attr->hdr_mode == VCID_HDR_2FRAME)
            val = 1;
        else if (attr->hdr_mode == VCID_HDR_3FRAME)
            val = 2;
        reg = readl(g_vi_addr + VI_CAP_STC_VI_HDR);
        reg &= ~(0x3u << shift);
        reg |= val << shift;
        writel(reg, g_vi_addr + VI_CAP_STC_VI_HDR);
    }

    return 0;
}

void kd_vi_3d_mode_crtl(bool enable)
{
    u32 reg = 0;
    reg = readl(g_vi_addr + VI_3D_MODE_LIGHT_CTL);
    reg = (reg & ~(BIT_MASK(31))) | (enable << 31);
    writel(reg, g_vi_addr + VI_3D_MODE_LIGHT_CTL);
    
}

int vi_device_init(void)
{
    g_vi_addr = ioremap(VI_REG_BASE_ADDR, VI_REG_MEM_SIZE);
    if (!g_vi_addr) {
        printk("vi_init g_vi_addr ioremap err.\n");
        return -1;
    }
    return 0;
}

