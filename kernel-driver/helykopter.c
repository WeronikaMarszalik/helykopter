// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/kstrtox.h>
#include <linux/string.h>
#include <linux/usb.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/sched/signal.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/random.h>

#define HELI_MAX 127 // message max val we send

// which USB devices are ours
static const struct usb_device_id heli_ids[] = {
    { USB_DEVICE(0x10c4, 0xea60) }, //found with lsusb :]
    { }  // empty entry = end of the list
};
MODULE_DEVICE_TABLE(usb, heli_ids);

static struct usb_device *heli_udev;  // the connected board, NULL if there is none
static DEFINE_MUTEX(heli_lock);       // take this before using heli_udev, so we don't clash on I/O
static DEFINE_MUTEX(heli_read_lock);  // same, but for reading, so a waiting read never blocks a STOP
static int heli_users;  // how many programs have the device open, protected by heli_lock

// the current session with the ESP32, all protected by heli_lock
static u32 heli_session;         // its number, 0 if there is none
static u32 heli_sequence;        // number of the last SET
static u8 heli_channel;          // its channel, can't change until the next session
static unsigned long heli_last;  // when we sent the last SET
static unsigned long heli_ready; // when a new session may start

#define HELI_SILENCE_MS 400   // the ESP32 gives up after 500 ms without a SET
#define HELI_REST_MS    1000  // how long the ESP32 may need to finish stopping
#define HELI_TEST_MS    2500  // the IR test takes 2 seconds
#define HELI_TRIM       81    // used when a program doesn't send them, same as in the firmware
#define HELI_CHANNEL    1

#define HELI_PACKET 64  // the most the USB chip sends at once

// settings the USB chip understands (ctrl+c; ctr+v from cp210x.c)
#define CP210X_ENABLE    0x00
#define CP210X_LINE      0x03
#define CP210X_PINS      0x07
#define CP210X_BAUDRATE  0x1e
#define CP210X_PURGE     0x12

// change one setting of the USB chip -
static int heli_chip_set(struct usb_device *udev, u8 setting, u16 value, const void *data, u16 size) {
    return usb_control_msg_send(udev, 0, setting, USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_INTERFACE, value, 0, data, size, 1000, GFP_KERNEL);
}

// turn on the serial port: 115200 baud, 8 data bits, no parity, 1 stop bit
static int heli_chip_setup(struct usb_device *udev) { //oof
    __le32 baud = cpu_to_le32(115200);
    int err;

    err = heli_chip_set(udev, CP210X_ENABLE, 1, NULL, 0);
    if (!err) { err = heli_chip_set(udev, CP210X_LINE, 0x0800, NULL, 0); }
    if (!err) { err = heli_chip_set(udev, CP210X_BAUDRATE, 0, &baud, sizeof(baud)); }
    if (!err) { err = heli_chip_set(udev, CP210X_PINS, 0x0300, NULL, 0); } // DTR and RTS off, they can reset the ESP32 
    return err;
}

// turn the serial port off, so messages don't stack up
static int heli_chip_off(struct usb_device *udev) {
    heli_chip_set(udev, CP210X_PURGE, 0x000f, NULL, 0);  // empty the chip's own buffers
    return heli_chip_set(udev, CP210X_ENABLE, 0, NULL, 0);
}

// throw away old messages 
static int heli_drain(struct usb_device *udev) {
    unsigned long end = jiffies + 2 * HZ;  // don't do this for longer than 2 seconds
    int got, err;
    char *buf = kmalloc(HELI_PACKET, GFP_KERNEL);

    if (!buf)
        return -ENOMEM;
    do {
        err = usb_bulk_msg(udev, usb_rcvbulkpipe(udev, 1), buf, HELI_PACKET, &got, 50);
    } while (!err && time_before(jiffies, end));
    kfree(buf);
    return err == -ETIMEDOUT ? 0 : err;  // a timeout means nothing is left, which is what we wantttt
}

// better check connection to the esp32
static int heli_probe(struct usb_interface *intf, const struct usb_device_id *id) {
    struct usb_device *udev = interface_to_usbdev(intf);
    int err;

    mutex_lock(&heli_read_lock);
    mutex_lock(&heli_lock);
    if (heli_udev)
        err = -EBUSY;  // we only support one board, so mark it
    else if (heli_users)
        err = heli_chip_setup(udev);  // plugged back in while a program still has it open
    else
        err = heli_chip_off(udev); // heli_open will turn it on
    if (!err) {
        heli_udev = udev;  // remember it for heli_send
        heli_session = 0;  // a new board knows nothing about old sessions
        heli_ready = jiffies + msecs_to_jiffies(HELI_REST_MS);  // the ESP32 may still be starting
    }
    mutex_unlock(&heli_lock);
    mutex_unlock(&heli_read_lock);

    if (err)
        pr_err("helykopter: could not set up the board: %d\n", err);
    else
        pr_info("helykopter: ESP32 connected\n");
    return err;  // 0 means we take it!
}

static void heli_disconnect(struct usb_interface *intf) { 
    mutex_lock(&heli_read_lock);
    mutex_lock(&heli_lock);
    heli_udev = NULL;
    mutex_unlock(&heli_lock);
    mutex_unlock(&heli_read_lock); 
    pr_info("helykopter: ESP32 disconnected\n"); 
}

static struct usb_driver heli_usb = {
    .name = "helykopter",
    .id_table = heli_ids,
    .probe = heli_probe,
    .disconnect = heli_disconnect,
};

// send text to the ESP32 (yupiiii!!!)
static int heli_send(const char *text) {
    int len = strlen(text);
    int sent, err;
    char *buf = kmemdup(text, len, GFP_KERNEL);  // USB needs memory from kmalloc

    if (!buf)
        return -ENOMEM;

    if (heli_udev)
        err = usb_bulk_msg(heli_udev, usb_sndbulkpipe(heli_udev, 1), buf, len, &sent, 1000);
    else
        err = -ENODEV;  // not plugged in

    kfree(buf);  // the kernel won't free it for us
    return err;
}

// stop the helicopter and end the session, take heli_lock first
static int heli_stop(void) {
    if (heli_session)
        heli_ready = jiffies + msecs_to_jiffies(HELI_REST_MS);
    heli_session = 0;
    return heli_send("STOP\n");
}

// run the firmware's IR test, 2 seconds with throttle 0, take heli_lock first
static int heli_test(void) {
    if (heli_session || time_before(jiffies, heli_ready))
        return -EBUSY;  // only when nothing else is going on
    heli_ready = jiffies + msecs_to_jiffies(HELI_TEST_MS);
    return heli_send("TEST\n");
}

// everything one SET controls
struct heli_controls {
    u8 throttle, yaw, pitch, trim, channel;
};

// send new controls, and start a session if there is none, take heli_lock first
static int heli_set(const struct heli_controls *c) {
    char text[80];
    int len = 0;
    int err;

    if (!heli_udev)
        return -ENODEV;  // not plugged in

    // the program was silent for too long, so it has to start again
    if (heli_session && time_after(jiffies, heli_last + msecs_to_jiffies(HELI_SILENCE_MS)))
        heli_stop();

    if (heli_session && c->channel != heli_channel)
        return -EPERM;  // the ESP32 doesn't allow this in the middle of a session, STOP first

    if (!heli_session) {
        if (c->throttle)
            return -EPERM;  // always start with throttle 0
        if (time_before(jiffies, heli_ready))
            return -EBUSY;  // still stopping, try again in a moment
        heli_session = get_random_u32_inclusive(1, 2147483647);
        heli_sequence = 0;
        heli_channel = c->channel;
        len = scnprintf(text, sizeof(text), "ARM %u\n", heli_session);
        pr_info("helykopter: new session\n");
    }

    heli_sequence++;
    heli_last = jiffies;
    scnprintf(text + len, sizeof(text) - len, "SET %u %u %u %u %u %u %u\n",
              heli_session, heli_sequence, c->throttle, c->yaw, c->pitch, c->trim, c->channel);

    err = heli_send(text);
    if (err)
        heli_stop();
    return err;
}

// take the next word and turn it into a number from 0 to max
static int heli_parse_value(char **rest, u8 max, u8 *out){
    char *word = strsep(rest, " ");
    int err;

    if (!word)
        return -EINVAL;  // a number is missing
    err = kstrtou8(word, 10, out);
    if (err)
        return err;      // not a number, or above 255
    if (*out > max)
        return -ERANGE;
    return 0;
}

// understand one command, 0 means it was fine
static int heli_command(char *cmd){
    char *rest = cmd;
    char *verb = strsep(&rest, " ");
    struct heli_controls c = { .trim = HELI_TRIM, .channel = HELI_CHANNEL };
    int err;

    if (!strcmp(verb, "STOP") && !rest) {
        pr_info("helykopter: STOP\n");
        return heli_stop();
    }

    if (!strcmp(verb, "TEST") && !rest)
        return heli_test();

    if (!strcmp(verb, "SET")) {
        err = heli_parse_value(&rest, HELI_MAX, &c.throttle);
        if (!err)
            err = heli_parse_value(&rest, HELI_MAX, &c.yaw);
        if (!err)
            err = heli_parse_value(&rest, HELI_MAX, &c.pitch);
        if (!err && rest) {  // trim and channel are optional, but only together
            err = heli_parse_value(&rest, HELI_MAX, &c.trim);
            if (!err)
                err = heli_parse_value(&rest, 1, &c.channel);
        }
        if (err)
            return err;
        if (rest)
            return -EINVAL;  // too many values
        return heli_set(&c);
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

    mutex_lock(&heli_lock);
    err = heli_command(strim(cmd));  // strim removes echo's newline
    mutex_unlock(&heli_lock);
    if (err)
        return err;
    return len;
}

// heli_read called when a program reads from /dev/helykopter
static ssize_t heli_read(struct file *file, char __user *ubuf, size_t len, loff_t *off) {
    int got = 0;
    int err;
    char *buf;

    if (len < HELI_PACKET)
        return -EINVAL;  // the program must have room for a whole packet

    buf = kmalloc(HELI_PACKET, GFP_KERNEL);
    if (!buf)
        return -ENOMEM;

    if (mutex_lock_interruptible(&heli_read_lock)) {
        kfree(buf);
        return -ERESTARTSYS;
    }
    do {
        if (signal_pending(current))
            err = -ERESTARTSYS;  // ctrl+c, we stop
        else if (!heli_udev)
            err = -ENODEV;       // not plugged in
        else
            err = usb_bulk_msg(heli_udev, usb_rcvbulkpipe(heli_udev, 1), buf, HELI_PACKET, &got, 500);
    } while (err == -ETIMEDOUT || (!err && got == 0));  // nothing yet, lets keep waiting
    mutex_unlock(&heli_read_lock);

    if (!err && copy_to_user(ubuf, buf, got))
        err = -EFAULT;
    kfree(buf);
    return err ? err : got;
}


// heli_open called when a program opens /dev/helykopter
static int heli_open(struct inode *inode, struct file *file) {
    int err = 0;

    mutex_lock(&heli_lock);
    if (!heli_udev)
        err = -ENODEV;  // not plugged in
    else if (heli_users == 0) {
        err = heli_drain(heli_udev);
        if (!err)
            err = heli_chip_setup(heli_udev);
    }
    if (!err)
        heli_users++;
    mutex_unlock(&heli_lock);
    return err;
}

// heli_release called when a program closes /dev/helykopter (or crashes :>o)
static int heli_release(struct inode *inode, struct file *file) {
    mutex_lock(&heli_lock);
    if (file->f_mode & FMODE_WRITE) {  // it could send commands, so make it safe
        pr_info("helykopter: closed, sending STOP\n");
        heli_stop();
    }

    heli_users--;
    if (heli_users == 0 && heli_udev) {
        msleep(20);  // let the STOP leave the chip 1st
        heli_chip_off(heli_udev);
    }
    mutex_unlock(&heli_lock);
    return 0;
}

// define what operations we have
static const struct file_operations heli_fops = {
    .owner = THIS_MODULE,
    .write = heli_write,        // for a write we call thisss
    .read = heli_read,          // for a read we call thisss
    .open = heli_open,          // for an open we call thiss
    .release = heli_release,    // for a close we call thiss
};

// device registration form
static struct miscdevice heli_dev = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "helykopter",
    .fops = &heli_fops,
};

// init means register the device and exit means unregister
// we need to register both the misc driver we have and the usb driver
static int __init heli_init(void)  { 
    int err = misc_register(&heli_dev);
    if (err){
        return err;
    }
    err = usb_register( &heli_usb);
    if (err){ // undo first step if this one fails
        misc_deregister(&heli_dev);
    }
    return err;
}

static void __exit heli_exit(void) {
    usb_deregister(&heli_usb);
    misc_deregister(&heli_dev);
}

module_init(heli_init);   // run init on insmod
module_exit(heli_exit);   // run exit on rmmod

//put a license, because why not 
MODULE_LICENSE("GPL");
MODULE_AUTHOR("E. Lukasiuk & W. Marszalik");
MODULE_DESCRIPTION("Controls a S107 helicopter through an ESP32 IR transmitter");
