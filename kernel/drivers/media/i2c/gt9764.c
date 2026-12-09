// SPDX-License-Identifier: GPL-2.0
// GT9764 VCM driver for Xiaomi Pad 8 Pro (sm8750) — minimal, written from protocol probe
// Registers (from GT9764 datasheet / Linux upstream gt9764.c conventions):
//   0x03 MODE_REG: bit0 = HW standby, bit2 = software reset (SW_RST)
//   0x02 POS_REG:  position (0x00..0x7F), bit7 = direction
//   0x04 VER_REG:  version
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/v4l2-mediabus.h>
#include <media/v4l2-subdev.h>
#include <media/v4l2-ctrls.h>

#define GT9764_MODE_REG   0x03
#define GT9764_POS_REG    0x02
#define GT9764_VER_REG    0x04
#define GT9764_MODE_SLEEP (1 << 0)
#define GT9764_MODE_RST   (1 << 2)

struct gt9764_dev {
	struct v4l2_subdev sd;
	struct i2c_client *client;
	struct mutex lock;
	int position;
};

static int gt9764_read(struct i2c_client *c, u8 reg, u8 *val)
{
	struct i2c_msg msg[2] = {
		{ .addr = c->addr, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = c->addr, .flags = I2C_M_RD, .len = 1, .buf = val },
	};
	return i2c_transfer(c->adapter, msg, 2) == 2 ? 0 : -EIO;
}

static int gt9764_write(struct i2c_client *c, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	return i2c_master_send(c, buf, 2) == 2 ? 0 : -EIO;
}

static int gt9764_set_position(struct gt9764_dev *gt, int pos)
{
	u8 val = (u8)pos;
	int ret = gt9764_write(gt->client, GT9764_POS_REG, val);
	if (ret < 0)
		return ret;
	gt->position = pos;
	return 0;
}

static int gt9764_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct gt9764_dev *gt = container_of(ctrl->handler, struct gt9764_dev, sd.ctrl_handler);
	int ret = 0;

	switch (ctrl->id) {
	case V4L2_CID_FOCUS_ABSOLUTE:
		mutex_lock(&gt->lock);
		ret = gt9764_set_position(gt, ctrl->val);
		mutex_unlock(&gt->lock);
		break;
	}
	return ret;
}

static const struct v4l2_ctrl_ops gt9764_ctrl_ops = {
	.s_ctrl = gt9764_s_ctrl,
};

static int gt9764_init_ctrl(struct gt9764_dev *gt)
{
	struct v4l2_ctrl_handler *hdl = &gt->sd.ctrl_handler;
	v4l2_ctrl_handler_init(hdl, 1);
	v4l2_ctrl_new_std(hdl, &gt9764_ctrl_ops,
			  V4L2_CID_FOCUS_ABSOLUTE, 0, 127, 1, 0);
	if (hdl->error)
		return hdl->error;
	return 0;
}

static int gt9764_power(struct gt9764_dev *gt, bool on)
{
	struct i2c_client *c = gt->client;
	int ret;

	if (on) {
		/* HW standby off */
		ret = gt9764_write(c, GT9764_MODE_REG, 0x00);
		if (ret < 0)
			return ret;
		usleep_range(2000, 3000);
	} else {
		ret = gt9764_write(c, GT9764_MODE_REG, GT9764_MODE_SLEEP);
	}
	return ret;
}

static int gt9764_s_power(struct v4l2_subdev *sd, int on)
{
	struct gt9764_dev *gt = container_of(sd, struct gt9764_dev, sd);
	return gt9764_power(gt, on);
}

static const struct v4l2_subdev_core_ops gt9764_core_ops = {
	.s_power = gt9764_s_power,
};

static const struct v4l2_subdev_ops gt9764_subdev_ops = {
	.core = &gt9764_core_ops,
};

static int gt9764_probe(struct i2c_client *client,
			const struct i2c_device_id *id)
{
	struct gt9764_dev *gt;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;

	gt = devm_kzalloc(&client->dev, sizeof(*gt), GFP_KERNEL);
	if (!gt)
		return -ENOMEM;

	mutex_init(&gt->lock);
	gt->client = client;
	v4l2_i2c_subdev_init(&gt->sd, client, &gt9764_subdev_ops);
	i2c_set_clientdata(client, gt);

	/* SW reset */
	gt9764_write(client, GT9764_MODE_REG, GT9764_MODE_RST);
	usleep_range(2000, 3000);

	ret = gt9764_init_ctrl(gt);
	if (ret)
		return ret;

	/* park at center */
	return gt9764_set_position(gt, 64);
}

static int gt9764_remove(struct i2c_client *client)
{
	struct gt9764_dev *gt = i2c_get_clientdata(client);
	v4l2_ctrl_handler_free(&gt->sd.ctrl_handler);
	return 0;
}

static const struct i2c_device_id gt9764_id[] = {
	{ "gt9764", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, gt9764_id);

static const struct of_device_id gt9764_of_match[] = {
	{ .compatible = "giantec,gt9764" },
	{ }
};
MODULE_DEVICE_TABLE(of, gt9764_of_match);

static struct i2c_driver gt9764_driver = {
	.driver = {
		.name = "gt9764",
		.of_match_table = gt9764_of_match,
	},
	.probe = gt9764_probe,
	.remove = gt9764_remove,
	.id_table = gt9764_id,
};
module_i2c_driver(gt9764_driver);

MODULE_AUTHOR("piano-port");
MODULE_DESCRIPTION("Giantec GT9764 VCM driver");
MODULE_LICENSE("GPL v2");
