#include <stdio.h>
#include "main.h"
#include "gpio.h"
#include "fsmc.h"
#include "lcd.h"

TIM_HandleTypeDef htim6;
TIM_HandleTypeDef htim10;

#define APP_TIM_PSC        83U
#define APP_TIM_ARR        999U
#define PWM_TIM_PSC        20U
#define PWM_TIM_ARR        799U
#define PWM_FULL           800U

#define KEY_TICKS          20U
#define BLINK_HALF_MS      500U
#define BREATH_STEP        4
#define BREATH_4S_VERSION  0

#define DISP_PERIOD_MS     200U

#if (BREATH_MS == 10U)
#define TBREATH_STR        "4.0 s"
#else
#define TBREATH_STR        "2.0 s"
#endif

/* LED 有效电平：实验板 L7 为低电平点亮，默认 0；若现象相反改成 1 */
#define LED_ACTIVE_HIGH    0

#if (BREATH_4S_VERSION != 0)
#define BREATH_MS          10U
#else
#define BREATH_MS          5U
#endif

typedef enum
{
  KEY_IDLE = 0,
  KEY_CHECK,
  KEY_HOLD
} key_state_t;

volatile uint32_t g_tick = 0U;
volatile uint8_t  g_key_flag = 0U;

static key_state_t s_key_state = KEY_IDLE;
static uint8_t     s_key_cnt = 0U;
static uint8_t     s_mode = 0U;
static int8_t      s_dir = 1;
static uint16_t    s_ccr = PWM_FULL;
static uint32_t    s_mode_tick = 0U;
static uint32_t    s_breath_tick = 0U;
static uint32_t    s_last_tick = 0U;
static uint32_t    s_disp_tick = 0U;

void SystemClock_Config(void);
static void MX_TIM6_Init(void);
static void MX_TIM10_Init(void);
static uint8_t Key_Take(void);
static void Key_Scan(uint32_t now);
static void Led_Set(uint16_t ccr);
static void Mode_Enter(uint8_t mode, uint32_t now);
static void Mode_Run(uint32_t now);
static void Disp_Static(void);
static void Disp_Update(void);

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();
  MX_TIM6_Init();
  MX_TIM10_Init();

  FSMC_Init();
  LCD_Init();
  LCD_Clear(LCD_BLACK);
  Disp_Static();

  Mode_Enter(0U, g_tick);
  s_last_tick = g_tick;

  while (1)
  {
    uint32_t now = g_tick;

    if (now != s_last_tick)
    {
      s_last_tick = now;
      Key_Scan(now);
    }

    Mode_Run(now);

    if ((now - s_disp_tick) >= DISP_PERIOD_MS)
    {
      s_disp_tick = now;
      Disp_Update();
    }
  }
}

void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 168;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK
                              | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;
  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_TIM6_Init(void)
{
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  htim6.Instance = TIM6;
  htim6.Init.Prescaler = APP_TIM_PSC;
  htim6.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim6.Init.Period = APP_TIM_ARR;
  htim6.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim6.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim6) != HAL_OK)
  {
    Error_Handler();
  }

  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim6, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }

  if (HAL_TIM_Base_Start_IT(&htim6) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_TIM10_Init(void)
{
  TIM_OC_InitTypeDef sConfigOC = {0};

  htim10.Instance = TIM10;
  htim10.Init.Prescaler = PWM_TIM_PSC;
  htim10.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim10.Init.Period = PWM_TIM_ARR;
  htim10.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim10.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
  if (HAL_TIM_PWM_Init(&htim10) != HAL_OK)
  {
    Error_Handler();
  }

  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = PWM_FULL;
#if (LED_ACTIVE_HIGH != 0)
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
#else
  sConfigOC.OCPolarity = TIM_OCPOLARITY_LOW;
#endif
  sConfigOC.OCNPolarity = TIM_OCNPOLARITY_HIGH;
  sConfigOC.OCIdleState = TIM_OCIDLESTATE_RESET;
  sConfigOC.OCNIdleState = TIM_OCNIDLESTATE_RESET;
  if (HAL_TIM_PWM_ConfigChannel(&htim10, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }

  if (HAL_TIM_PWM_Start(&htim10, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
}

void HAL_TIM_Base_MspInit(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM6)
  {
    __HAL_RCC_TIM6_CLK_ENABLE();
    HAL_NVIC_SetPriority(TIM6_DAC_IRQn, 2, 0);
    HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
  }
}

void HAL_TIM_PWM_MspInit(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM10)
  {
    __HAL_RCC_TIM10_CLK_ENABLE();
  }
}

static void Led_Set(uint16_t ccr)
{
  if (ccr > PWM_FULL)
  {
    ccr = PWM_FULL;
  }
  s_ccr = ccr;
#if (LED_ACTIVE_HIGH != 0)
  ccr = (uint16_t)(PWM_FULL - ccr);
#endif
  __HAL_TIM_SET_COMPARE(&htim10, TIM_CHANNEL_1, ccr);
}

static void Mode_Enter(uint8_t mode, uint32_t now)
{
  s_mode = mode % 3U;
  s_mode_tick = now;
  s_breath_tick = now;
  s_dir = 1;

  if (s_mode == 0U)
  {
    Led_Set(PWM_FULL);
  }
  else if (s_mode == 1U)
  {
    Led_Set(PWM_FULL);
  }
  else
  {
    Led_Set(0U);
  }
}

static void Mode_Run(uint32_t now)
{
  int32_t next;

  if (s_mode == 1U)
  {
    if ((now - s_mode_tick) >= BLINK_HALF_MS)
    {
      s_mode_tick = now;
      Led_Set((s_ccr == PWM_FULL) ? 0U : PWM_FULL);
    }
  }
  else if (s_mode == 2U)
  {
    if ((now - s_breath_tick) >= BREATH_MS)
    {
      s_breath_tick = now;
      next = (int32_t)s_ccr + (int32_t)s_dir * BREATH_STEP;
      if (next >= (int32_t)PWM_FULL)
      {
        next = (int32_t)PWM_FULL;
        s_dir = -1;
      }
      else if (next <= 0)
      {
        next = 0;
        s_dir = 1;
      }
      Led_Set((uint16_t)next);
    }
  }
}

static uint8_t Key_Take(void)
{
  uint32_t primask = __get_PRIMASK();
  uint8_t pending;

  __disable_irq();
  pending = g_key_flag;
  g_key_flag = 0U;
  __set_PRIMASK(primask);

  return pending;
}

static void Key_Scan(uint32_t now)
{
  GPIO_PinState level = HAL_GPIO_ReadPin(KEY_GPIO_Port, KEY_Pin);

  if (s_key_state == KEY_IDLE)
  {
    if (Key_Take() != 0U)
    {
      s_key_state = KEY_CHECK;
      s_key_cnt = (level == GPIO_PIN_RESET) ? 1U : 0U;
    }
  }
  else if (s_key_state == KEY_CHECK)
  {
    if (level == GPIO_PIN_RESET)
    {
      s_key_cnt++;
      if (s_key_cnt >= KEY_TICKS)
      {
        s_key_state = KEY_HOLD;
        s_key_cnt = 0U;
        Mode_Enter((uint8_t)((s_mode + 1U) % 3U), now);
      }
    }
    else
    {
      s_key_state = KEY_IDLE;
      s_key_cnt = 0U;
    }
  }
  else
  {
    if (level == GPIO_PIN_SET)
    {
      s_key_cnt++;
      if (s_key_cnt >= KEY_TICKS)
      {
        s_key_state = KEY_IDLE;
        s_key_cnt = 0U;
      }
    }
    else
    {
      s_key_cnt = 0U;
    }
  }
}

static void Disp_Static(void)
{
  LCD_ShowString(8,   8, "PWM BREATHING LED", LCD_CYAN,  LCD_BLACK, 2);
  LCD_ShowString(8,  44, "MODE:", LCD_WHITE, LCD_BLACK, 1);
  LCD_ShowString(8,  66, "CCR1:", LCD_WHITE, LCD_BLACK, 1);
  LCD_ShowString(8,  88, "DUTY:", LCD_WHITE, LCD_BLACK, 1);
  LCD_ShowString(8, 112, "T_BLINK : 1.0 s", LCD_YELLOW, LCD_BLACK, 1);
  LCD_ShowString(8, 134, "T_BREATH: " TBREATH_STR, LCD_YELLOW, LCD_BLACK, 1);
  LCD_ShowString(8, 168, "K1: ON -> BLINK -> BREATH", LCD_GRAY, LCD_BLACK, 1);
}

static void Disp_Update(void)
{
  char buf[16];
  uint16_t duty = (uint16_t)((uint32_t)s_ccr * 100U / PWM_FULL);
  const char *name = (s_mode == 0U) ? "ON    "
                   : (s_mode == 1U) ? "BLINK " : "BREATH";

  LCD_ShowString(64, 44, name, (s_mode == 0U) ? LCD_WHITE : LCD_GREEN, LCD_BLACK, 1);
  sprintf(buf, "%3u/800", s_ccr);
  LCD_ShowString(64, 66, buf, LCD_WHITE, LCD_BLACK, 1);
  sprintf(buf, "%3u%%   ", duty);
  LCD_ShowString(64, 88, buf, LCD_WHITE, LCD_BLACK, 1);
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM6)
  {
    g_tick++;
  }
}

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  if (GPIO_Pin == KEY_Pin)
  {
    g_key_flag = 1U;
  }
}

void Error_Handler(void)
{
  __disable_irq();
  while (1)
  {
  }
}

#ifdef  USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
}
#endif
