// SPDX-License-Identifier: GPL-2.0-only
/*
 * Google Security Chip (Titan M2) character device over GSA mailbox (/dev/gsc0)
 *
 * Ported from Google's kernel/google-modules/soc/gs
 * (branch android-gs-caimito-6.1-android16, drivers/soc/google/gsa/gsa_gsc.c)
 * to mainline Linux 7.3 on top of the google-gsa mailbox driver.
 *
 * Copyright (C) 2020 Google LLC
 */

#include <linux/atomic.h>
#include <linux/build_bug.h>
#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/idr.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/soc/google/gsa.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <uapi/linux/gsc.h>

#define MAX_DEVICES			1
#define GSC_TPM_READ			0x80000000U
#define MAX_TPM_DATA_SIZE		2048U

/* GSA mailbox commands for GSC (gsa_mbox.h) */
#define GSA_MB_CMD_GSC_HARD_RESET	60
#define GSA_MB_CMD_GSC_TPM_DATAGRAM	61
#define GSA_MB_CMD_GSC_NOS_CALL		65

static bool allow_reset;
module_param(allow_reset, bool, 0444);
MODULE_PARM_DESC(allow_reset,
		 "Allow GSC_IOC_RESET ioctl to hard-reset Titan M2 (default: false)");

static struct class *gsc_class;
static dev_t gsc_devt;
static DEFINE_IDR(gsc_devices);

struct gsc_cdn {
	dev_t devt;
	struct cdev cdev;
	struct device *chr_dev;
};

struct gsc_state {
	struct device *dev;
	struct gsc_cdn cdn;
	void *bbuf;
	dma_addr_t bbuf_da;
	size_t bbuf_sz;
	struct mutex bbuf_lock;		/* protects DMA bounce buffer */
	struct gpio_desc *ctdl_ap_irq;
	int irq;
	wait_queue_head_t waitq;
	atomic_t users;
};

enum gsc_tpm_datagram_args {
	GSC_TPM_CMD_IDX = 0,
	GSC_TPM_LEN_IDX,
	GSC_TPM_ADDR_LO_IDX,
	GSC_TPM_ADDR_HI_IDX,
	GSC_TPM_ARGC,
};

enum gsc_nos_call_args {
	GSC_NOS_CALL_APP_IDX = 0,
	GSC_NOS_CALL_PARAM_IDX,
	GSC_NOS_CALL_ARGS_ADDR_LO_IDX,
	GSC_NOS_CALL_ARGS_ADDR_HI_IDX,
	GSC_NOS_CALL_ARGS_LEN_IDX,
	GSC_NOS_CALL_REPLY_ADDR_LO_IDX,
	GSC_NOS_CALL_REPLY_ADDR_HI_IDX,
	GSC_NOS_CALL_REPLY_SIZE_IDX,
	GSC_NOS_CALL_ARGC,
};

enum gsc_nos_call_rsp {
	GSC_NOS_CALL_RSP_STATUS_IDX = 0,
	GSC_NOS_CALL_RSP_REPLY_LEN_IDX,
	GSC_NOS_CALL_RSP_ARGC,
};

static int gsc_tpm_datagram(struct gsc_state *s, unsigned int cmd,
			    unsigned long arg)
{
	struct gsc_ioc_tpm_datagram dg;
	u32 req[GSC_TPM_ARGC];
	int ret;

	if (_IOC_SIZE(cmd) != sizeof(dg))
		return -EINVAL;

	if (copy_from_user(&dg, (const void __user *)arg, sizeof(dg)))
		return -EFAULT;

	dev_dbg(s->dev, "TPM: cmd=0x%08x len=%u\n", dg.command, dg.len);

	if (dg.len > MAX_TPM_DATA_SIZE || dg.len > s->bbuf_sz)
		return -E2BIG;

	mutex_lock(&s->bbuf_lock);
	if (!(dg.command & GSC_TPM_READ) && dg.len) {
		if (copy_from_user(s->bbuf, u64_to_user_ptr(dg.buf), dg.len)) {
			ret = -EFAULT;
			goto out;
		}
	}

	req[GSC_TPM_CMD_IDX] = dg.command;
	req[GSC_TPM_LEN_IDX] = dg.len;
	req[GSC_TPM_ADDR_LO_IDX] = lower_32_bits(s->bbuf_da);
	req[GSC_TPM_ADDR_HI_IDX] = upper_32_bits(s->bbuf_da);

	ret = gsa_send_dma_cmd(s->dev->parent, GSA_MB_CMD_GSC_TPM_DATAGRAM,
			       req, ARRAY_SIZE(req), NULL, 0);
	if (ret < 0)
		goto out;

	if ((dg.command & GSC_TPM_READ) && dg.len) {
		if (copy_to_user(u64_to_user_ptr(dg.buf), s->bbuf, dg.len)) {
			ret = -EFAULT;
			goto out;
		}
	}

	ret = 0;
out:
	if (dg.len)
		memzero_explicit(s->bbuf, dg.len);
	mutex_unlock(&s->bbuf_lock);
	return ret;
}

static int gsc_nos_call(struct gsc_state *s, unsigned int cmd,
			unsigned long arg)
{
	struct gsc_ioc_nos_call_req nos_req;
	u32 req[GSC_NOS_CALL_ARGC];
	u32 rsp[GSC_NOS_CALL_RSP_ARGC];
	u32 max_reply_len;
	size_t wipe_len;
	int ret;

	BUILD_BUG_ON(sizeof(struct gsc_ioc_nos_call_req) != 24);

	if (_IOC_SIZE(cmd) != sizeof(nos_req))
		return -EINVAL;

	if (copy_from_user(&nos_req, (const void __user *)arg, sizeof(nos_req)))
		return -EFAULT;

	dev_dbg(s->dev,
		"nos_call: app_id=%u params=%u arg_len=%u reply_len=%u\n",
		nos_req.app_id, nos_req.params,
		nos_req.arg_len, nos_req.reply_len);

	if (nos_req.reserved != 0)
		return -EINVAL;

	if (nos_req.arg_len > s->bbuf_sz || nos_req.reply_len > s->bbuf_sz)
		return -E2BIG;

	max_reply_len = nos_req.reply_len;
	wipe_len = max_t(size_t, nos_req.arg_len, max_reply_len);

	mutex_lock(&s->bbuf_lock);
	if (nos_req.arg_len) {
		if (copy_from_user(s->bbuf, u64_to_user_ptr(nos_req.buf),
				   nos_req.arg_len)) {
			ret = -EFAULT;
			goto out;
		}
	}

	req[GSC_NOS_CALL_APP_IDX] = nos_req.app_id;
	req[GSC_NOS_CALL_PARAM_IDX] = nos_req.params;
	req[GSC_NOS_CALL_ARGS_ADDR_LO_IDX] = lower_32_bits(s->bbuf_da);
	req[GSC_NOS_CALL_ARGS_ADDR_HI_IDX] = upper_32_bits(s->bbuf_da);
	req[GSC_NOS_CALL_ARGS_LEN_IDX] = nos_req.arg_len;
	req[GSC_NOS_CALL_REPLY_ADDR_LO_IDX] = lower_32_bits(s->bbuf_da);
	req[GSC_NOS_CALL_REPLY_ADDR_HI_IDX] = upper_32_bits(s->bbuf_da);
	req[GSC_NOS_CALL_REPLY_SIZE_IDX] = max_reply_len;

	ret = gsa_send_dma_cmd(s->dev->parent, GSA_MB_CMD_GSC_NOS_CALL,
			       req, ARRAY_SIZE(req), rsp, ARRAY_SIZE(rsp));
	if (ret < 0)
		goto out;

	if (ret != GSC_NOS_CALL_RSP_ARGC) {
		ret = -EIO;
		goto out;
	}

	nos_req.call_status = rsp[GSC_NOS_CALL_RSP_STATUS_IDX];
	nos_req.reply_len = rsp[GSC_NOS_CALL_RSP_REPLY_LEN_IDX];

	if (nos_req.reply_len > max_reply_len || nos_req.reply_len > s->bbuf_sz) {
		dev_err(s->dev, "nos_call reply_len %u exceeds cap %u\n",
			nos_req.reply_len, max_reply_len);
		ret = -EIO;
		goto out;
	}

	if (copy_to_user((void __user *)arg, &nos_req, sizeof(nos_req))) {
		ret = -EFAULT;
		goto out;
	}

	if (nos_req.reply_len) {
		if (copy_to_user(u64_to_user_ptr(nos_req.buf), s->bbuf,
				 nos_req.reply_len)) {
			ret = -EFAULT;
			goto out;
		}
	}

	ret = 0;
out:
	if (wipe_len)
		memzero_explicit(s->bbuf, wipe_len);
	mutex_unlock(&s->bbuf_lock);
	return ret;
}

static int gsc_reset(struct gsc_state *s)
{
	int rc;

	if (!allow_reset) {
		dev_warn(s->dev, "GSC reset blocked (allow_reset=0)\n");
		return -EPERM;
	}

	dev_info(s->dev, "GSC hard reset\n");

	rc = gsa_send_cmd(s->dev->parent, GSA_MB_CMD_GSC_HARD_RESET,
			  NULL, 0, NULL, 0);
	if (rc < 0) {
		dev_err(s->dev, "failed (%d) to hard reset GSC\n", rc);
		return rc;
	}

	msleep(100);
	return 0;
}

static long gsc_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct gsc_state *s = filp->private_data;

	if (_IOC_TYPE(cmd) != GSC_IOC_MAGIC)
		return -ENOTTY;

	switch (cmd) {
	case GSC_IOC_TPM_DATAGRAM:
		return gsc_tpm_datagram(s, cmd, arg);

	case GSC_IOC_GSA_NOS_CALL:
		return gsc_nos_call(s, cmd, arg);

	case GSC_IOC_RESET:
		return gsc_reset(s);

	default:
		dev_err(s->dev, "unhandled ioctl cmd: 0x%x\n", cmd);
		return -ENOTTY;
	}
}

static __poll_t gsc_poll(struct file *filp, poll_table *wait)
{
	struct gsc_state *s = filp->private_data;

	if (!s->ctdl_ap_irq)
		return 0;

	poll_wait(filp, &s->waitq, wait);

	return gpiod_get_value(s->ctdl_ap_irq) > 0 ? EPOLLIN : 0;
}

static int gsc_open(struct inode *inode, struct file *filp)
{
	struct gsc_cdn *cdn = container_of(inode->i_cdev, struct gsc_cdn, cdev);
	struct gsc_state *s = container_of(cdn, struct gsc_state, cdn);

	/* Only one concurrent caller is supported */
	if (!atomic_add_unless(&s->users, 1, 1))
		return -EBUSY;

	filp->private_data = s;
	return nonseekable_open(inode, filp);
}

static int gsc_release(struct inode *inode, struct file *filp)
{
	struct gsc_state *s = filp->private_data;

	atomic_dec(&s->users);
	return 0;
}

static const struct file_operations gsc_fops = {
	.owner		= THIS_MODULE,
	.open		= gsc_open,
	.poll		= gsc_poll,
	.release	= gsc_release,
	.unlocked_ioctl	= gsc_ioctl,
};

static irqreturn_t gsc_irq_handler(int irq, void *handle)
{
	struct gsc_state *s = handle;

	wake_up_interruptible(&s->waitq);
	return IRQ_HANDLED;
}

static int create_cdev_node(struct device *parent, struct gsc_cdn *cdn,
			    const char *name)
{
	int ret;

	ret = idr_alloc(&gsc_devices, cdn, 0, MAX_DEVICES, GFP_KERNEL);
	if (ret < 0) {
		dev_err(parent, "failed (%d) to allocate minor\n", ret);
		return ret;
	}
	cdn->devt = MKDEV(MAJOR(gsc_devt), ret);

	cdn->chr_dev = device_create(gsc_class, parent, cdn->devt, NULL,
				     "%s%d", name, MINOR(cdn->devt));
	if (IS_ERR(cdn->chr_dev)) {
		ret = PTR_ERR(cdn->chr_dev);
		dev_err(parent, "device_create failed: %d\n", ret);
		goto err_idr;
	}

	cdev_init(&cdn->cdev, &gsc_fops);
	cdn->cdev.owner = THIS_MODULE;
	ret = cdev_add(&cdn->cdev, cdn->devt, 1);
	if (ret) {
		dev_err(parent, "cdev_add failed: %d\n", ret);
		goto err_device;
	}

	return 0;

err_device:
	device_destroy(gsc_class, cdn->devt);
err_idr:
	idr_remove(&gsc_devices, MINOR(cdn->devt));
	return ret;
}

static int gsa_gsc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct gsc_state *s;
	int ret;

	if (!dev->parent || !dev_get_drvdata(dev->parent))
		return -EPROBE_DEFER;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;

	s->dev = dev;
	s->irq = -ENXIO;
	mutex_init(&s->bbuf_lock);
	init_waitqueue_head(&s->waitq);
	atomic_set(&s->users, 0);
	platform_set_drvdata(pdev, s);

	/* Allocate bounce buffer using parent GSA's DMA mask */
	s->bbuf_sz = PAGE_SIZE;
	s->bbuf = dmam_alloc_coherent(dev->parent, s->bbuf_sz,
				      &s->bbuf_da, GFP_KERNEL);
	if (!s->bbuf)
		return -ENOMEM;

	/*
	 * Optional Titan M2 -> AP interrupt GPIO. GSC_IOC_GSA_NOS_CALL (used by
	 * Weaver) runs synchronously over the GSA mailbox and does not require
	 * this GPIO; poll() is disabled when the GPIO is not described in DT.
	 */
	s->ctdl_ap_irq = devm_gpiod_get_optional(dev, "ctdl-ap-irq", GPIOD_IN);
	if (IS_ERR(s->ctdl_ap_irq))
		return dev_err_probe(dev, PTR_ERR(s->ctdl_ap_irq),
				     "failed to get ctdl-ap-irq GPIO\n");

	if (s->ctdl_ap_irq) {
		ret = gpiod_to_irq(s->ctdl_ap_irq);
		if (ret < 0)
			return dev_err_probe(dev, ret,
					     "failed to map ctdl-ap-irq to IRQ\n");
		s->irq = ret;

		ret = devm_request_irq(dev, s->irq, gsc_irq_handler,
				       IRQF_TRIGGER_RISING | IRQF_ONESHOT,
				       dev_name(dev), s);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to request ctdl-ap-irq\n");
	} else {
		dev_info(dev, "no ctdl-ap-irq GPIO; poll() disabled, NOS_CALL active\n");
	}

	ret = create_cdev_node(dev, &s->cdn, "gsc");
	if (ret)
		return ret;

	dev_info(dev, "initialized /dev/gsc%d\n", MINOR(s->cdn.devt));
	return 0;
}

static void gsa_gsc_remove(struct platform_device *pdev)
{
	struct gsc_state *s = platform_get_drvdata(pdev);

	cdev_del(&s->cdn.cdev);
	device_destroy(gsc_class, s->cdn.devt);
	idr_remove(&gsc_devices, MINOR(s->cdn.devt));
}

static const struct of_device_id gsa_gsc_of_match[] = {
	{ .compatible = "google,zumapro-gsa-gsc" },
	{ .compatible = "google,gs101-gsa-gsc-v1" },
	{ }
};
MODULE_DEVICE_TABLE(of, gsa_gsc_of_match);

static struct platform_driver gsa_gsc_driver = {
	.probe = gsa_gsc_probe,
	.remove = gsa_gsc_remove,
	.driver = {
		.name = "gsa-gsc",
		.of_match_table = gsa_gsc_of_match,
	},
};

static int __init gsa_gsc_driver_init(void)
{
	int ret;

	ret = alloc_chrdev_region(&gsc_devt, 0, MAX_DEVICES, KBUILD_MODNAME);
	if (ret) {
		pr_err("%s: failed (%d) to alloc chrdev region\n", __func__, ret);
		return ret;
	}

	gsc_class = class_create(KBUILD_MODNAME);
	if (IS_ERR(gsc_class)) {
		ret = PTR_ERR(gsc_class);
		pr_err("%s: failed (%d) to create class\n", __func__, ret);
		goto err_chrdev;
	}

	ret = platform_driver_register(&gsa_gsc_driver);
	if (ret)
		goto err_class;

	return 0;

err_class:
	class_destroy(gsc_class);
err_chrdev:
	unregister_chrdev_region(gsc_devt, MAX_DEVICES);
	return ret;
}

static void __exit gsa_gsc_driver_exit(void)
{
	platform_driver_unregister(&gsa_gsc_driver);
	class_destroy(gsc_class);
	unregister_chrdev_region(gsc_devt, MAX_DEVICES);
}

module_init(gsa_gsc_driver_init);
module_exit(gsa_gsc_driver_exit);

MODULE_DESCRIPTION("Google GSA GSC (/dev/gsc0) Titan M2 mailbox driver");
MODULE_LICENSE("GPL");
