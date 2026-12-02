/**
  ******************************************************************************
  * @file    dsg.c
  * @brief   六位数码管驱动（共阳，FSMC Bank1 NE3，0x68000000）
  *
  *          数据线 D[7:0]  -> 段选 dp,g,f,e,d,c,b,a（共阳，写 0 点亮）
  *          数据线 D[13:8] -> 位选 DS6..DS1（写 0 选中）
  *
  *          显示内容由主循环通过 Dsg_SetTime() 写进缓存，实际点亮由 TIM7
  *          的 1 ms 中断调用 Dsg_ScanStep() 逐位完成；六位轮流点亮，
  *          刷新率约 166 Hz，主循环不会被任何延时拖住。
  ******************************************************************************
  */

#include "dsg.h"
#include "main.h"

/* FSMC Bank1 Sector 3（NE3）基地址 */
#define DSG_BASE  ((volatile uint16_t *)0x68000000UL)

/* 段码表：共阳，小数点不亮，对应 0..9 */
static const uint8_t kSegCode[10] =
{
  0xC0, 0xF9, 0xA4, 0xB0, 0x99, 0x92, 0x82, 0xF8, 0x80, 0x90
};

/* 位选码 DS6..DS1，低有效 */
static const uint8_t kDigitSel[6] =
{
  0xFE, 0xFD, 0xFB, 0xF7, 0xEF, 0xDF
};

/* 板子接线顺序不一样时把这里改成 1，最左一位就由 DS6 驱动 */
#define DSG_MIRROR   0

#if (DSG_MIRROR == 1)
static const uint8_t kSlot[6] = { 5, 4, 3, 2, 1, 0 };
#else
static const uint8_t kSlot[6] = { 0, 1, 2, 3, 4, 5 };
#endif

/* 小数点：第 2 位和第 4 位后面各补一个点，读作 hh.mm.ss */
static const uint8_t kDotMask[6] = { 0x00, 0x80, 0x00, 0x80, 0x00, 0x00 };

/* 扫描缓存：主循环写、中断读 */
static volatile uint8_t s_digits[6] = { 0, 0, 0, 0, 0, 0 };
static volatile uint8_t s_pos;

/**
  * @brief  只更新缓存，不碰硬件、不延时，可在主循环每轮调用。
  *         关中断写入，避免中断里读到半新半旧的时分秒。
  */
void Dsg_SetTime(uint8_t hour, uint8_t minute, uint8_t second)
{
  __disable_irq();
  s_digits[0] = (uint8_t)(hour   / 10U);
  s_digits[1] = (uint8_t)(hour   % 10U);
  s_digits[2] = (uint8_t)(minute / 10U);
  s_digits[3] = (uint8_t)(minute % 10U);
  s_digits[4] = (uint8_t)(second / 10U);
  s_digits[5] = (uint8_t)(second % 10U);
  __enable_irq();
}

/**
  * @brief  点亮当前这一位，然后指针后移。由 TIM7 的 1 ms 中断调用。
  *         先关掉全部位选再写段码，换位时不会出现鬼影。
  */
void Dsg_ScanStep(void)
{
  uint8_t slot;
  uint8_t code;

  slot = s_pos;
  if (slot > 5U) slot = 0U;

  *DSG_BASE = (uint16_t)(0xFF00U);                      /* 位选全灭 */
  code = kSegCode[s_digits[kSlot[slot]] % 10U] | kDotMask[kSlot[slot]];
  *DSG_BASE = (uint16_t)(((uint16_t)kDigitSel[slot] << 8) | (uint16_t)code);

  s_pos = (uint8_t)((slot + 1U) % 6U);
}

/**
  * @brief  兼容旧接口：把六位整体刷一遍。
  *         内部仍是逐位点亮并短暂保持，只在调试时使用；
  *         正式流程走 Dsg_SetTime() + TIM7 扫描。
  */
void DsgShowTime(uint8_t hour, uint8_t minute, uint8_t second)
{
  uint8_t i;

  Dsg_SetTime(hour, minute, second);

  for (i = 0U; i < 6U; i++)
  {
    Dsg_ScanStep();
    HAL_Delay(1U);
  }
}