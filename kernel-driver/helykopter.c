#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/kstrtox.h>
#include <linux/string.h>

#define HELI_MAX 127 // message max length we send

// take the next word and turn it into a number 0-127 - for sending it later
static int heli_parse_value(char **rest, u8 *out){
    char *word = strsep(rest, " ");
    int err;

    if (!word)
        return -EINVAL;  // a number is missing
    err = kstrtou8(word, 10, out);
    if (err)
        return err;      // not a number, or above 255
    if (*out > HELI_MAX)
        return -ERANGE;
    return 0;
}

// understand one command, 0 means it was fine
static int heli_command(char *cmd){
    char *rest = cmd;
    char *verb = strsep(&rest, " ");
    u8 throttle, yaw, pitch;
    int err;

    if (!strcmp(verb, "STOP") && !rest) {
        pr_info("helykopter: STOP\n");
        return 0;
    }

    if (!strcmp(verb, "SET")) {
        err = heli_parse_value(&rest, &throttle);
        if (!err)
            err = heli_parse_value(&rest, &yaw);
        if (!err)
            err = heli_parse_value(&rest, &pitch);
        if (err)
            return err;
        if (rest)
            return -EINVAL;  // too many values
        pr_info("helykopter: SET throttle=%u yaw=%u pitch=%u\n",
                throttle, yaw, pitch);
        return 0;
    }

    return -EINVAL;  // unknown command
}

// heli_write called when a program writes to /dev/helykopter 
static ssize_t heli_write(struct file *file, const char __user *ubuf, size_t len, loff_t *off){
    char cmd[64];
    int err;

    if (len >= sizeof(cmd))
        return -EINVAL;

    // use copy_from_user for a safe indirect copy :]
    if (copy_from_user(cmd, ubuf, len))
        return -EFAULT;
    cmd[len] = '\0'; // end this string 

    err = heli_command(strim(cmd));  // strim removes echo's newline
    if (err)
        return err;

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