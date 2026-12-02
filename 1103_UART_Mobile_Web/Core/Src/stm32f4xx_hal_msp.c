/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file    stm32f4xx_hal_msp.c
  * @brief   统一的外设底层初始化（MSP）入口。
  *
  *          HAL 在每个外设 Init 时回调 xxx_MspInit()，把 GPIO / 时钟 / NVIC
  *          这些"板级"配置放进来，与功能初始化（usart.c / tim.c）分开。
  *          本工程的板级接线集中在下面两个函数里：USART1 与 TIM6/TIM7。
  ******************************************************************************
  */
/* USER CODE END Header */

#include "main.h"

/* USER CODE BEGIN 0 */

/**
  * @brief  USART1 的引脚与中断：PA9 = TX，PA10 = RX，115200-8-N-1。
  */
void HAL_UART_MspInit(UART_HandleTypeDef *uartHandle)
{
  GPIO_InitTypeDef gpio = {0};

  if (uartHandle->Instance != USART1)
  {
    return;
  }

  __HAL_RCC_USART1_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();

  gpio.Pin       = GPIO_PIN_9 | GPIO_PIN_10;
  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Pull      = GPIO_NOPULL;
  gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
  gpio.Alternate = GPIO_AF7_USART1;
  HAL_GPIO_Init(GPIOA, &gpio);

  HAL_NVIC_SetPriority(USART1_IRQn, 1, 1);
  HAL_NVIC_EnableIRQ(USART1_IRQn);
}

void HAL_UART_MspDeInit(UART_HandleTypeDef *uartHandle)
{
  if (uartHandle->Instance != USART1)
  {
    return;
  }

  __HAL_RCC_USART1_CLK_DISABLE();
  HAL_GPIO_DeInit(GPIOA, GPIO_PIN_9 | GPIO_PIN_10);
  HAL_NVIC_DisableIRQ(USART1_IRQn);
}

/**
  * @brief  TIM6（1 s 软件时钟）与 TIM7（1 ms 数码管扫描）的时钟与中断。
  *         两者都只用内部时钟，不需要引脚，所以只开时钟、配 NVIC。
  */
void HAL_TIM_Base_MspInit(TIM_HandleTypeDef *timBase)
{
  switch ((uint32_t)timBase->Instance)
  {
    case TIM6_BASE:
      __HAL_RCC_TIM6_CLK_ENABLE();
      HAL_NVIC_SetPriority(TIM6_DAC_IRQn, 3U, 0U);
      HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
      break;

    case TIM7_BASE:
      __HAL_RCC_TIM7_CLK_ENABLE();
      HAL_NVIC_SetPriority(TIM7_IRQn, 3U, 0U);
      HAL_NVIC_EnableIRQ(TIM7_IRQn);
      break;

    default:
      break;
  }
}

void HAL_TIM_Base_MspDeInit(TIM_HandleTypeDef *timBase)
{
  switch ((uint32_t)timBase->Instance)
  {
    case TIM6_BASE:
      __HAL_RCC_TIM6_CLK_DISABLE();
      HAL_NVIC_DisableIRQ(TIM6_DAC_IRQn);
      break;

    case TIM7_BASE:
      __HAL_RCC_TIM7_CLK_DISABLE();
      HAL_NVIC_DisableIRQ(TIM7_IRQn);
      break;

    default:
      break;
  }
}

void HAL_MspInit(void)
{
  /* 系统级 MSP：优先级分组 4 位抢占、0 位子优先级，与 HAL_Init 保持一致。 */
  HAL_NVIC_SetPriorityGrouping(NVIC_PRIORITYGROUP_4);
}
