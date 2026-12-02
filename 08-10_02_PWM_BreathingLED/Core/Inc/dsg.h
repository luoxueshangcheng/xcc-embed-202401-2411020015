/**
  ******************************************************************************
  * @file    dsg.h
  * @brief   6-digit common-anode LED display driver (FSMC Bank1 NE3)
  ******************************************************************************
  */
#ifndef __DSG_H
#define __DSG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void DsgShowTime(uint8_t hour, uint8_t minute, uint8_t second);

#ifdef __cplusplus
}
#endif

#endif /* __DSG_H */
