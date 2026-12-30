obj-m := helykopter.o

KDIR := /lib/modules/$(shell uname -r)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean

# The targets below need sudo. Run "make" first, without sudo.

# load the driver by itself whenever the board is plugged in
install:
	$(MAKE) -C $(KDIR) M=$(CURDIR) CONFIG_MODULE_SIG_ALL= modules_install
	depmod -a
	install -m 644 99-helykopter.rules /etc/udev/rules.d/
	install -m 644 helykopter.conf /etc/modprobe.d/
	udevadm control --reload

uninstall:
	rm -f /lib/modules/$(shell uname -r)/updates/helykopter.ko*
	rm -f /etc/udev/rules.d/99-helykopter.rules /etc/modprobe.d/helykopter.conf
	depmod -a
	udevadm control --reload

# give the board to cp210x, to upload firmware through /dev/ttyUSB0
serial:
	-rmmod helykopter
	modprobe cp210x

# give the board back to our driver
driver:
	-rmmod cp210x
	modprobe helykopter

.PHONY: all clean install uninstall serial driver
