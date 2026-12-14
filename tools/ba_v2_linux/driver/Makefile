# Explicit build only. No install/load target.
obj-m += ba_v2_platform.o
KDIR ?= /lib/modules/$(shell uname -r)/build
all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
