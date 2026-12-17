// SPDX-License-Identifier: GPL-2.0
/*
 * DW9714P voice-coil focus, from the RTOS driver af_dw9714p.c.
 *
 * The part has no chip id. Probe writes the power-down command and treats
 * an ACK as present, the same test RTOS runs at the end of every sensor
 * probe. A NACK leaves the camera port without a lens subdev.
 *
 * Position is a 10-bit code, 0..1023. Large moves step by 20 codes with a
 * 1 ms pause so the lens does not jump. The lens is a separate subdev,
 * MEDIA_ENT_F_LENS, linked to the sensor as an ancillary entity.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <media/media-entity.h>
#include <media/v4l2-common.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-subdev.h>

#include "k230_sensor.h"

#define DW9714_ADDR		0x0c
#define DW9714_POS_MAX		1023
#define DW9714_STEP		20
#define DW9714_STEP_LIMIT	(DW9714_STEP * 4)

#define DW9714_PROT_OFF_REG	0xec
#define DW9714_PROT_OFF_VAL	0xa3
#define DW9714_DLC_MCLK_REG	0xa1
#define DW9714_DLC_MCLK_VAL	0x0d
#define DW9714_T_SRC_REG	0xf2
#define DW9714_T_SRC_VAL	0x00
#define DW9714_PROT_ON_REG	0xdc
#define DW9714_PROT_ON_VAL	0x51

struct k230_vcm {
	struct v4l2_subdev sd;
	struct v4l2_ctrl_handler hdl;
	struct i2c_client *client;
	struct k230_cam_port *port;
	bool bound;
	bool on;
	bool pos_valid;
	u16 pos;
};

static void dw9714_pack(u16 code, u8 s, u8 pd, u8 buf[2])
{
	code &= DW9714_POS_MAX;
	buf[0] = ((pd & 1) << 7) | ((code >> 4) & 0x3f);
	buf[1] = ((code & 0x0f) << 4) | (s & 0x0f);
}

static int dw9714_send(struct i2c_client *client, const u8 buf[2])
{
	int ret = i2c_master_send(client, buf, 2);

	if (ret == 2)
		return 0;
	return ret < 0 ? ret : -EIO;
}

static int dw9714_write_reg(struct i2c_client *client, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };

	return dw9714_send(client, buf);
}

static int dw9714_set_code(struct i2c_client *client, u16 code)
{
	u8 buf[2];

	dw9714_pack(code, 0x03, 0, buf);
	return dw9714_send(client, buf);
}

static int dw9714_move(struct k230_vcm *vcm, u16 target)
{
	u16 cur = vcm->pos_valid ? vcm->pos : 0;
	int diff = (int)target - (int)cur;
	int ret = 0;

	target &= DW9714_POS_MAX;
	if (abs(diff) > DW9714_STEP_LIMIT) {
		int steps = abs(diff) / DW9714_STEP;
		int sign = diff > 0 ? 1 : -1;
		int i;

		for (i = 0; i < steps; i++) {
			cur += sign * DW9714_STEP;
			ret = dw9714_set_code(vcm->client, cur);
			if (ret)
				return ret;
			msleep(1);
		}
	}
	ret = dw9714_set_code(vcm->client, target);
	if (!ret) {
		vcm->pos = target;
		vcm->pos_valid = true;
	}
	return ret;
}

static int dw9714_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct k230_vcm *vcm = container_of(ctrl->handler, struct k230_vcm, hdl);

	if (ctrl->id != V4L2_CID_FOCUS_ABSOLUTE)
		return -EINVAL;
	if (!vcm->on)
		return 0;
	return dw9714_move(vcm, ctrl->val);
}

static const struct v4l2_ctrl_ops dw9714_ctrl_ops = {
	.s_ctrl = dw9714_s_ctrl,
};

static const struct v4l2_subdev_ops dw9714_subdev_ops = {
};

int k230_vcm_detect(struct k230_cam_port *port)
{
	struct i2c_adapter *adap;
	u8 buf[2];
	struct i2c_msg msg = {
		.addr = DW9714_ADDR,
		.flags = 0,
		.len = 2,
		.buf = buf,
	};
	int ret;

	port->vcm_found = false;
	adap = i2c_get_adapter(port->i2c_bus);
	if (!adap)
		return -ENODEV;

	/* Power-down command. ACK means a DW9714P is on this bus. */
	dw9714_pack(0, 0, 1, buf);
	ret = i2c_transfer(adap, &msg, 1);
	i2c_put_adapter(adap);
	if (ret != 1)
		return -ENODEV;

	port->vcm_found = true;
	dev_info(port->dev, "csi%u: vcm dw9714p @ i2c-%d 0x%02x\n",
		 port->csi_id, port->i2c_bus, DW9714_ADDR);
	return 0;
}

static void k230_vcm_free(struct k230_vcm *vcm)
{
	if (!vcm)
		return;
	if (vcm->bound)
		v4l2_device_unregister_subdev(&vcm->sd);
	v4l2_ctrl_handler_free(&vcm->hdl);
	if (vcm->client)
		i2c_unregister_device(vcm->client);
	kfree(vcm);
}

int k230_vcm_attach(struct k230_cam_port *port, struct v4l2_subdev *sensor)
{
	struct k230_vcm *vcm;
	struct i2c_adapter *adap;
	struct v4l2_subdev *sd;
	struct media_link *link;
	int ret;

	if (!port->vcm_found || port->lens)
		return 0;
	if (!sensor->v4l2_dev)
		return -ENODEV;

	vcm = kzalloc(sizeof(*vcm), GFP_KERNEL);
	if (!vcm)
		return -ENOMEM;
	vcm->port = port;

	adap = i2c_get_adapter(port->i2c_bus);
	if (!adap) {
		kfree(vcm);
		return -ENODEV;
	}
	vcm->client = i2c_new_dummy_device(adap, DW9714_ADDR);
	i2c_put_adapter(adap);
	if (IS_ERR(vcm->client)) {
		ret = PTR_ERR(vcm->client);
		vcm->client = NULL;
		kfree(vcm);
		return ret;
	}

	v4l2_ctrl_handler_init(&vcm->hdl, 1);
	v4l2_ctrl_new_std(&vcm->hdl, &dw9714_ctrl_ops, V4L2_CID_FOCUS_ABSOLUTE,
			  0, DW9714_POS_MAX, 1, 0);
	if (vcm->hdl.error) {
		ret = vcm->hdl.error;
		goto err;
	}

	sd = &vcm->sd;
	v4l2_i2c_subdev_init(sd, vcm->client, &dw9714_subdev_ops);
	sd->owner = THIS_MODULE;
	sd->flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sd->entity.function = MEDIA_ENT_F_LENS;
	sd->ctrl_handler = &vcm->hdl;
	snprintf(sd->name, sizeof(sd->name), "dw9714p %d-%04x",
		 port->i2c_bus, DW9714_ADDR);
	ret = media_entity_pads_init(&sd->entity, 0, NULL);
	if (ret)
		goto err;

	ret = v4l2_device_register_subdev(sensor->v4l2_dev, sd);
	if (ret)
		goto err;
	vcm->bound = true;

	link = media_create_ancillary_link(&sensor->entity, &sd->entity);
	if (IS_ERR(link)) {
		ret = PTR_ERR(link);
		goto err;
	}

	/*
	 * The video notifier's complete callback creates the devnode.
	 * Doing it here runs inside that notifier's register and walks
	 * every subdev while the async list is still being updated.
	 */
	port->lens = vcm;
	dev_info(port->dev, "csi%u: lens %s\n", port->csi_id, sd->name);
	return 0;

err:
	k230_vcm_free(vcm);
	dev_err(port->dev, "csi%u: lens attach failed (%d)\n", port->csi_id, ret);
	return ret;
}

void k230_vcm_detach(struct k230_cam_port *port)
{
	k230_vcm_free(port->lens);
	port->lens = NULL;
}

int k230_vcm_power(struct k230_cam_port *port, bool on)
{
	struct k230_vcm *vcm = port->lens;
	u8 buf[2];
	int ret;

	if (!vcm)
		return 0;
	if (on) {
		if (vcm->on)
			return 0;
		ret = dw9714_write_reg(vcm->client, DW9714_PROT_OFF_REG,
				       DW9714_PROT_OFF_VAL);
		if (ret)
			goto fail;
		ret = dw9714_write_reg(vcm->client, DW9714_DLC_MCLK_REG,
				       DW9714_DLC_MCLK_VAL);
		if (ret)
			goto fail;
		ret = dw9714_write_reg(vcm->client, DW9714_T_SRC_REG,
				       DW9714_T_SRC_VAL);
		if (ret)
			goto fail;
		ret = dw9714_write_reg(vcm->client, DW9714_PROT_ON_REG,
				       DW9714_PROT_ON_VAL);
		if (ret)
			goto fail;
		vcm->on = true;
		ret = v4l2_ctrl_handler_setup(&vcm->hdl);
		if (ret)
			goto fail;
		return 0;
	}

	if (!vcm->on)
		return 0;
	dw9714_pack(vcm->pos_valid ? vcm->pos : 0, 0, 1, buf);
	ret = dw9714_send(vcm->client, buf);
	vcm->on = false;
	return ret;

fail:
	vcm->on = false;
	dev_err(port->dev, "csi%u: vcm power on failed (%d)\n", port->csi_id, ret);
	return ret;
}
