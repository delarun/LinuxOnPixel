// SPDX-License-Identifier: GPL-2.0-only
/*
 * Standalone out-of-band WL_HOST_WAKE (gpa5-3, GIC SPI 63) monitor and wakeup
 * helper for the Pixel 10a (stallion / zumapro) BCM4383 Wi-Fi chip.
 *
 * Purpose:
 *   - Stage C diagnostics without modifying brcmfmac: counts rising edges on
 *     WL_HOST_WAKE while awake or across s2idle (arm_wake=0 by default),
 *     proving whether BCM4383 firmware asserts gpa5-3 on incoming packets in D3.
 *   - Stage C wakeup without reflashing brcmfmac: when arm_wake=1, arms
 *     enable_irq_wake() in suspend_noirq and calls pm_wakeup_event() on edge.
 *
 * Bindings: matches DT node compatible = "linuxonpixel,wlan-host-wake"
 *   (provided by overlays/stallion-wifi-wake-probe.dtso).
 */

#include <linux/atomic.h>
#include <linux/debugfs.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/seq_file.h>

static bool arm_wake;
module_param(arm_wake, bool, 0644);
MODULE_PARM_DESC(arm_wake,
		 "Arm enable_irq_wake() on WL_HOST_WAKE during suspend (default: 0, count-only)");

static bool count_awake;
module_param(count_awake, bool, 0644);
MODULE_PARM_DESC(count_awake,
		 "Keep WL_HOST_WAKE IRQ enabled while awake to count edges (default: 0)");

struct wlan_host_wake_priv {
	struct device *dev;
	struct gpio_desc *gpiod;
	int irq;
	bool irq_enabled;
	bool wake_armed;
	atomic_t total_edges;
	atomic_t sleep_edges;
	bool in_sleep;
	struct dentry *dbg_dir;
};

static irqreturn_t wlan_host_wake_isr(int irq, void *data)
{
	struct wlan_host_wake_priv *priv = data;

	atomic_inc(&priv->total_edges);
	if (READ_ONCE(priv->in_sleep)) {
		atomic_inc(&priv->sleep_edges);
		if (arm_wake)
			pm_wakeup_event(priv->dev, 0);
	}
	return IRQ_HANDLED;
}

static int wlan_host_wake_stats_show(struct seq_file *s, void *unused)
{
	struct wlan_host_wake_priv *priv = s->private;
	int val = priv->gpiod ? gpiod_get_value_cansleep(priv->gpiod) : -1;

	seq_printf(s, "irq=%d\n", priv->irq);
	seq_printf(s, "gpio_level=%d\n", val);
	seq_printf(s, "arm_wake=%d\n", arm_wake ? 1 : 0);
	seq_printf(s, "count_awake=%d\n", count_awake ? 1 : 0);
	seq_printf(s, "total_edges=%d\n", atomic_read(&priv->total_edges));
	seq_printf(s, "sleep_edges=%d\n", atomic_read(&priv->sleep_edges));
	return 0;
}

DEFINE_SHOW_ATTRIBUTE(wlan_host_wake_stats);

static int wlan_host_wake_suspend_noirq(struct device *dev)
{
	struct wlan_host_wake_priv *priv = dev_get_drvdata(dev);
	int ret;

	WRITE_ONCE(priv->in_sleep, true);

	if (!priv->irq_enabled) {
		enable_irq(priv->irq);
		priv->irq_enabled = true;
	}

	if (arm_wake && !priv->wake_armed) {
		ret = enable_irq_wake(priv->irq);
		if (ret) {
			dev_warn(dev, "enable_irq_wake(%d) failed: %d\n",
				 priv->irq, ret);
		} else {
			priv->wake_armed = true;
		}
	}

	return 0;
}

static int wlan_host_wake_resume_noirq(struct device *dev)
{
	struct wlan_host_wake_priv *priv = dev_get_drvdata(dev);

	if (priv->wake_armed) {
		disable_irq_wake(priv->irq);
		priv->wake_armed = false;
	}

	if (!count_awake && priv->irq_enabled) {
		disable_irq_nosync(priv->irq);
		priv->irq_enabled = false;
	}

	WRITE_ONCE(priv->in_sleep, false);
	dev_info(dev, "resume: total_edges=%d sleep_edges=%d arm_wake=%d\n",
		 atomic_read(&priv->total_edges),
		 atomic_read(&priv->sleep_edges),
		 arm_wake ? 1 : 0);
	return 0;
}

static const struct dev_pm_ops wlan_host_wake_pm_ops = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(wlan_host_wake_suspend_noirq,
				  wlan_host_wake_resume_noirq)
};

static int wlan_host_wake_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct wlan_host_wake_priv *priv;
	unsigned long flags;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	priv->gpiod = devm_gpiod_get_optional(dev, "host-wake", GPIOD_ASIS);
	if (IS_ERR(priv->gpiod))
		return dev_err_probe(dev, PTR_ERR(priv->gpiod),
				     "failed to get host-wake GPIO\n");

	priv->irq = platform_get_irq(pdev, 0);
	if (priv->irq < 0)
		return priv->irq;

	flags = IRQF_TRIGGER_RISING;
	if (!count_awake)
		flags |= IRQF_NO_AUTOEN;

	ret = devm_request_irq(dev, priv->irq, wlan_host_wake_isr, flags,
			       "wlan-host-wake", priv);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to request host-wake IRQ %d\n",
				     priv->irq);

	priv->irq_enabled = count_awake;
	device_init_wakeup(dev, true);
	platform_set_drvdata(pdev, priv);

	priv->dbg_dir = debugfs_create_dir("wlan-host-wake", NULL);
	debugfs_create_file("stats", 0444, priv->dbg_dir, priv,
			    &wlan_host_wake_stats_fops);

	dev_info(dev, "bound WL_HOST_WAKE irq=%d arm_wake=%d count_awake=%d\n",
		 priv->irq, arm_wake ? 1 : 0, count_awake ? 1 : 0);
	return 0;
}

static void wlan_host_wake_remove(struct platform_device *pdev)
{
	struct wlan_host_wake_priv *priv = platform_get_drvdata(pdev);

	debugfs_remove_recursive(priv->dbg_dir);
	if (priv->wake_armed)
		disable_irq_wake(priv->irq);
	device_init_wakeup(&pdev->dev, false);
}

static const struct of_device_id wlan_host_wake_of_match[] = {
	{ .compatible = "linuxonpixel,wlan-host-wake" },
	{ }
};
MODULE_DEVICE_TABLE(of, wlan_host_wake_of_match);

static struct platform_driver wlan_host_wake_driver = {
	.probe = wlan_host_wake_probe,
	.remove = wlan_host_wake_remove,
	.driver = {
		.name = "wlan-host-wake",
		.of_match_table = wlan_host_wake_of_match,
		.pm = &wlan_host_wake_pm_ops,
	},
};
module_platform_driver(wlan_host_wake_driver);

MODULE_DESCRIPTION("Pixel 10a (stallion) BCM4383 WL_HOST_WAKE OOB wakeup/diagnostic driver");
MODULE_LICENSE("GPL");
