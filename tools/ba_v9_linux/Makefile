KDIR ?= /home/zjf/peta_prj/linuxPsBase/petalinux/build/tmp/work-shared/zynqmp-generic/kernel-build-artifacts
CROSS ?= aarch64-xilinx-linux-
USER_CC ?= $(CC)
HOSTCC ?= gcc
USER_CFLAGS ?= -O2 -Wall -Wextra -Werror -std=gnu11

obj-m += ba_v8.o

.PHONY: all module users host-contract host-review clean

all: module users

module:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm64 CROSS_COMPILE=$(CROSS) modules

users: ba_v8_test ba_v9_dual_test ba_v9_contract_test

ba_v8_test: ba_v8_test.c ba_v8.h
	$(USER_CC) $(USER_CFLAGS) $< -o $@ -lm

ba_v9_dual_test: ba_v9_dual_test.c ba_v8.h
	$(USER_CC) $(USER_CFLAGS) $< -o $@ -lm -pthread

ba_v9_contract_test: ba_v9_contract_test.c ba_v8.h
	$(USER_CC) $(USER_CFLAGS) $< -o $@

host-contract: ba_v9_contract_test.c ba_v8.h
	$(HOSTCC) $(USER_CFLAGS) $< -o ba_v9_contract_test.host
	./ba_v9_contract_test.host

host-review: ba_v9_review_test.c ba_v8.h ba_v9_fixture_io.h
	$(HOSTCC) $(USER_CFLAGS) $< -o ba_v9_review_test.host
	./ba_v9_review_test.host

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm64 clean
	$(RM) ba_v8_test ba_v9_dual_test ba_v9_contract_test \
		ba_v9_contract_test.host ba_v9_review_test.host
