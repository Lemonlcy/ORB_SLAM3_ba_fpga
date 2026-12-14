#ifndef SCHUR_FPGA_CONFIG_H
#define SCHUR_FPGA_CONFIG_H

#include "SchurHwProtocol.h"

// Vivado Address Editor — PS physical addresses via /dev/mem
#define SCHUR_BRAM_BASE 0x0080000000u
#define SCHUR_BRAM_SIZE (2048u * 4u)

#define SCHUR_CTRL_BASE 0x0080010000u
#define SCHUR_CTRL_SIZE 0x00010000u

#define SCHUR_POLL_TIMEOUT_US 5000000u

#endif
