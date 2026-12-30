#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>

// heli_write called when a program writes to /dev/helykopter 
static ssize_t heli_write(struct file *file, const char __user *ubuf, size_t len, loff_t *off){
    char cmd[64];
    if (len >= sizeof(cmd))
        return -EINVAL;
    // use copy_from_user for a safe indirect copy :]
    if (copy_from_user(cmd, ubuf, len))
        return -EFAULT;
    cmd[len] = '\0'; // end this string 

    // give some feedback
    pr_info("helykopter: got: %s\n", cmd);
    return len;
}

// define what operations we have
static const struct file_operations heli_fops = {
    .owner = THIS_MODULE,
    .write = heli_write, // for a write we call thisss
};

// device registration form
static struct miscdevice heli_dev = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "helykopter",
    .fops = &heli_fops,
};

// init means register the device and exit means register
static int __init heli_init(void)  { return misc_register(&heli_dev); }
static void __exit heli_exit(void) { misc_deregister(&heli_dev); }

module_init(heli_init);   // run init on insmod
module_exit(heli_exit);   // run exit on rmmod

//put a license, because why not 
MODULE_LICENSE("GPL");