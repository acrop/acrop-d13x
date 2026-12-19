/*
 * Copyright (c) 2025, ArtInChip Technology Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef _SFUD_PRIVATE_H_
#define _SFUD_PRIVATE_H_

#include "sfud_def.h"

#ifdef __cplusplus
extern "C" {
#endif

/* This source is also built into the bare-metal bootloader. */
#if defined(AIC_CHIP_D13X) && defined(KERNEL_RTTHREAD) && defined(RT_USING_SFUD) && \
    !defined(KERNEL_BAREMETAL) && !defined(AIC_BOOTLOADER) && !defined(SFUD_DISABLE_ERASE_SLEEP)
#define SFUD_RT_ERASE_SLEEP
#include <csi_core.h>
#ifdef RT_USING_PM
#include <drivers/pm.h>
#endif

static sfud_err wait_sector_erase(const sfud_flash *flash, size_t sector_size);
#else
#define wait_sector_erase(flash, sector_size) wait_busy((flash), SFUD_SECTOR_ERASE_TIMEOUT)
#endif

int spi_nor_get_unique_id(sfud_flash *flash, uint8_t *data);

#ifdef __cplusplus
}
#endif

#endif /* _SFUD_PRIVATE_H_ */
