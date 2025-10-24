// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/random.h>
#include <linux/poll.h>
#include <linux/wait.h>
#include <linux/of.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Luis Cardenas");
MODULE_DESCRIPTION("nxp_simtemp - Sensor virtual simple");

static int temp_mC       = 25000;
static int threshold_mC  = 45000;
static int sampling_ms   = 1000;
static int alert_flag    = 0;

static int data_ready    = 0;
static int alert_event   = 0;

static DEFINE_SPINLOCK(simtemp_lock);

static struct hrtimer timer;
static ktime_t interval;

static DECLARE_WAIT_QUEUE_HEAD(simtemp_wq);

static enum hrtimer_restart simtemp_timer_cb(struct hrtimer *t)
{
    unsigned long flags;
    int prev_alert;
    int new_temp;

    new_temp = temp_mC + ((int)(prandom_u32() % 2001) - 1000);
    if (new_temp < 15000) new_temp = 15000;
    if (new_temp > 55000) new_temp = 55000;

    spin_lock_irqsave(&simtemp_lock, flags);
    temp_mC = new_temp;
    prev_alert = alert_flag;
    alert_flag = (temp_mC >= threshold_mC);
    data_ready = 1;
    if (!prev_alert && alert_flag)
        alert_event = 1;
    spin_unlock_irqrestore(&simtemp_lock, flags);

    wake_up_interruptible(&simtemp_wq);

    hrtimer_forward_now(t, interval);
    return HRTIMER_RESTART;
}

static ssize_t simtemp_read(struct file *filp, char __user *buf,
                            size_t count, loff_t *ppos)
{
    char msg[64];
    int len;
    int t, a;
    unsigned long flags;

    if (*ppos > 0)
        return 0;

    spin_lock_irqsave(&simtemp_lock, flags);
    t = temp_mC;
    a = alert_flag;
    data_ready  = 0;
    alert_event = 0;
    spin_unlock_irqrestore(&simtemp_lock, flags);

    len = scnprintf(msg, sizeof(msg), "temp=%d mC alert=%d\n", t, a);

    if (len > count)
        len = count;

    if (copy_to_user(buf, msg, len))
        return -EFAULT;

    *ppos = len;
    return len;
}

static __poll_t simtemp_poll(struct file *file, poll_table *wait)
{
    __poll_t mask = 0;
    unsigned long flags;
    int have_data, have_alert;

    poll_wait(file, &simtemp_wq, wait);

    spin_lock_irqsave(&simtemp_lock, flags);
    have_data  = data_ready;
    have_alert = alert_event;
    spin_unlock_irqrestore(&simtemp_lock, flags);

    if (have_data)
        mask |= POLLIN;
    if (have_alert)
        mask |= POLLRDBAND;

    return mask;
}

static ssize_t threshold_show(struct device *dev,
                              struct device_attribute *attr, char *buf)
{
    return sysfs_emit(buf, "%d\n", threshold_mC);
}

static ssize_t threshold_store(struct device *dev,
                               struct device_attribute *attr,
                               const char *buf, size_t count)
{
    int value;
    if (kstrtoint(buf, 10, &value))
        return -EINVAL;

    threshold_mC = value;
    return count;
}
static DEVICE_ATTR_RW(threshold);

static ssize_t sampling_show(struct device *dev,
                             struct device_attribute *attr, char *buf)
{
    return sysfs_emit(buf, "%d\n", sampling_ms);
}

static ssize_t sampling_store(struct device *dev,
                              struct device_attribute *attr,
                              const char *buf, size_t count)
{
    int value;
    if (kstrtoint(buf, 10, &value))
        return -EINVAL;

    if (value < 10 || value > 5000)
        return -EINVAL;

    sampling_ms = value;
    interval = ktime_set(0, (u64)sampling_ms * 1000000ULL);
    return count;
}
static DEVICE_ATTR_RW(sampling);

static const struct file_operations simtemp_fops = {
    .owner = THIS_MODULE,
    .read  = simtemp_read,
    .poll  = simtemp_poll,
};

static struct miscdevice simtemp_misc = {
    .minor = MISC_DYNAMIC_MINOR,
    .name  = "simtemp",
    .fops  = &simtemp_fops,
    .mode  = 0666,
};

static const struct of_device_id simtemp_of_match[] = {
    { .compatible = "nxp,simtemp" },
    { }
};
MODULEDEVICE_TABLE(of, simtemp_of_match);

static int __init simtemp_init(void)
{
    int ret;
    struct device *dev;

    pr_info("simtemp: init\n");

    ret = misc_register(&simtemp_misc);
    if (ret)
        return ret;

    dev = simtemp_misc.this_device;

    ret = device_create_file(dev, &dev_attr_threshold);

    ret = device_create_file(dev, &dev_attr_sampling);

    if (dev->of_node) {
        of_property_read_u32(dev->of_node, "threshold-mC", &threshold_mC);
        of_property_read_u32(dev->of_node, "sampling-ms",  &sampling_ms);
    }

    interval = ktime_set(0, (u64)sampling_ms * 1000000ULL);
    hrtimer_init(&timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
    timer.function = simtemp_timer_cb;
    hrtimer_start(&timer, interval, HRTIMER_MODE_REL);

    return 0;
}

static void __exit simtemp_exit(void)
{
    struct device *dev = simtemp_misc.this_device;

    hrtimer_cancel(&timer);

    device_remove_file(dev, &dev_attr_sampling);
    device_remove_file(dev, &dev_attr_threshold);

    misc_deregister(&simtemp_misc);
}

module_init(simtemp_init);
module_exit(simtemp_exit);
