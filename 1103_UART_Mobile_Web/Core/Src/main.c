/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : 实验七 串口上报 + 手机网页监测（设备端固件）
 

  */
/* USER CODE END Header */

#include "main.h"
#include "gpio.h"
#include "usart.h"
#include "tim.h"
#include "fsmc.h"
#include "lcd.h"
#include "dsg.h"
#include "dht11.h"

#include <stdio.h>
#include <string.h>

/* ========================================================================== */
/*                                  常量                                      */
/* ========================================================================== */

#define UART_RING_LEN     128U          /* 环形缓冲，留一格空位区分满/空 */
#define DATE_FIELD_CNT      7U          /* 下行日期包字节数 */
#define TXBUF_LEN          96U
#define KEY_COOLDOWN_MS   200U          /* 连按最小间隔 */
#define PAKET_TIMEOUT_MS  100U          /* 半包超时丢弃 */

#define CLK_ALIVE_MS      500U          /* 心跳 LED 翻转周期 */

/* ========================================================================== */
/*                                  类型                                      */
/* ========================================================================== */

/* 星期名称，索引 0..6 对应 1..7（周一..周日）。 */
static const char *const kWeekName[7] =
{
  "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"
};

/* 当前时间。y 只存后两位，实际年份 = 2000 + y。 */
typedef struct
{
  uint8_t year;
  uint8_t month;
  uint8_t day;
  uint8_t weekday;
  uint8_t hour;
  uint8_t minute;
  uint8_t second;
} ClockValue_t;

/* 设备全局状态：★标星成员会被中断改写。 */
typedef struct
{
  /* --- 串口接收（USART1 RX ISR 写入，主循环读取）--- */
  volatile uint8_t  ring[UART_RING_LEN];
  volatile uint16_t ring_head;          /* ISR 写 */
  volatile uint16_t ring_tail;          /* 主循环写 */
  volatile uint16_t ring_dropped;       /* 溢出计数，仅统计不处理 */
  uint8_t           rx_scratch;         /* HAL 单字节接收用 */

  /* --- 下行组包 --- */
  uint8_t           frame[DATE_FIELD_CNT];
  uint8_t           frame_len;
  uint32_t          frame_stamp;        /* 最后一个字节到达的 tick */

  /* --- 时钟 --- */
  volatile ClockValue_t clock;
  volatile uint8_t  tick_1s;            /* ★ TIM6 置 1 */

  /* --- 按键（★ EXTI 置 1，主循环清零）--- */
  volatile uint8_t  key_hour;
  volatile uint8_t  key_minute;
  volatile uint8_t  key_second;

  /* --- 上报计数 --- */
  uint8_t           ack_seq;            /* ACK 序号，自然回绕 0..255 */
  uint16_t          env_seq;            /* ENV 序号 */

  /* --- 显示缓存（只用于避免重复重绘）--- */
  uint8_t           shown_second;
  uint8_t           need_date_redraw;
  char              shown_temp[24];
  char              shown_humi[24];
  char              shown_status[32];
} DeviceState_t;

static DeviceState_t g_dev;

/* ========================================================================== */
/*                                对外句柄                                    */
/* ========================================================================== */
/* huart1 / htim6 / htim7 由 usart.c / tim.c 定义，声明在 usart.h / tim.h 里。 */

/* 各外设的 MX_*_Init 都实现在自己那一份文件里（gpio.c / usart.c / tim.c），
 * 头文件已给出声明，本文件直接调用，不再重复定义。 */
void SystemClock_Config(void);
void Error_Handler(void);

/* ========================================================================== */
/*                             串口：发送与接收                                */
/* ========================================================================== */

/**
  * @brief  发送一行文本（自动补 LF）。阻塞发送，单行不超过 96 字节，
  *         @115200 大约 8 ms，只在上报时调用，不会影响数码管扫描。
  */
static void Line_Send(const char *s)
{
  HAL_UART_Transmit(&huart1, (uint8_t *)s, (uint16_t)strlen(s), 0xFFFFU);
  HAL_UART_Transmit(&huart1, (uint8_t *)"\n", 1U, 0xFFFFU);
}

/**
  * @brief  HAL 接收完成回调：把字节塞进环形缓冲，然后立刻重新挂接收。
  *         缓冲满时丢弃新字节并计数（下位机不做流控，丢一两个字节由
  *         半包超时自愈）。
  */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance == USART1)
  {
    uint16_t head = g_dev.ring_head;
    uint16_t next = (uint16_t)((head + 1U) % UART_RING_LEN);

    if (next != g_dev.ring_tail)
    {
      g_dev.ring[head] = g_dev.rx_scratch;
      g_dev.ring_head = next;
    }
    else
    {
      g_dev.ring_dropped++;
    }

    (void)HAL_UART_Receive_IT(&huart1, &g_dev.rx_scratch, 1U);
  }
}

/**
  * @brief  溢出/帧错误也要重新挂接收，否则一次错误就再收不到任何字节。
  */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance == USART1)
  {
    __HAL_UART_CLEAR_OREFLAG(&huart1);
    (void)HAL_UART_Receive_IT(&huart1, &g_dev.rx_scratch, 1U);
  }
}

/* ========================================================================== */
/*                              日期包校验                                     */
/* ========================================================================== */

static uint8_t IsLeap(uint16_t year)
{
  if ((year % 4U) != 0U) return 0U;
  if ((year % 100U) != 0U) return 1U;
  return ((year % 400U) == 0U) ? 1U : 0U;
}

static uint8_t MonthLength(uint16_t year, uint8_t month)
{
  static const uint8_t kLen[13] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

  if ((month == 0U) || (month > 12U)) return 0U;
  if ((month == 2U) && IsLeap(year)) return 29U;
  return kLen[month];
}

/**
  * @brief  整套字段一次性判断，任何一项越界就整包作废。
  *         这样 0xFF 探测包不会把半个日期写进时钟。
  */
static uint8_t Frame_Validate(const uint8_t *f)
{
  uint16_t year = (uint16_t)(2000U + f[0]);

  if ((f[1] < 1U)  || (f[1] > 12U))                   return 0U;
  if ((f[2] < 1U)  || (f[2] > MonthLength(year, f[1]))) return 0U;
  if ((f[3] < 1U)  || (f[3] > 7U))                    return 0U;
  if (f[4] > 23U)                                     return 0U;
  if ((f[5] > 59U) || (f[6] > 59U))                   return 0U;
  return 1U;
}

/**
  * @brief  提交校验通过的日期包：先停 TIM6，写完再从头起计时，
  *         保证校时后第一秒是完整的一秒。
  */
static void Frame_Commit(const uint8_t *f)
{
  (void)HAL_TIM_Base_Stop_IT(&htim6);

  g_dev.clock.year    = f[0];
  g_dev.clock.month   = f[1];
  g_dev.clock.day     = f[2];
  g_dev.clock.weekday = f[3];
  g_dev.clock.hour    = f[4];
  g_dev.clock.minute  = f[5];
  g_dev.clock.second  = f[6];

  __HAL_TIM_SET_COUNTER(&htim6, 0U);
  (void)HAL_TIM_Base_Start_IT(&htim6);

  /* 强制刷新：秒值没变的场合（比如校准到同一秒）LCD 也得跟着改。 */
  g_dev.shown_second     = 0xFFU;
  g_dev.need_date_redraw = 1U;
  g_dev.shown_status[0]  = '\0';
}

/* ========================================================================== */
/*                            串口任务：收一个字节                             */
/* ========================================================================== */

/**
  * @brief  处理一个下行字节。
  *
  *   每收到一个字节立刻回 ACK,<n>，让上位机能用"第几个 ACK 之后出现
  *   TIME,INVALID"来推算接收边界被切在哪里。满 7 个字节时统一校验，
  *   通过就提交并回 TIME,OK，否则回 TIME,INVALID。
  */
static void ProtoByte(uint8_t b)
{
  char line[TXBUF_LEN];

  g_dev.frame_stamp = HAL_GetTick();
  g_dev.frame[g_dev.frame_len++] = b;

  (void)snprintf(line, sizeof(line), "ACK,%u", (unsigned)g_dev.ack_seq);
  g_dev.ack_seq++;
  Line_Send(line);

  if (g_dev.frame_len < DATE_FIELD_CNT)
  {
    return;
  }

  if (Frame_Validate(g_dev.frame))
  {
    Frame_Commit(g_dev.frame);
    Line_Send("TIME,OK");
  }
  else
  {
    Line_Send("TIME,INVALID");
  }

  g_dev.frame_len = 0U;
}

/**
  * @brief  把环形缓冲里积压的字节全部交给 ProtoByte()。
  *         另外处理"半包卡住"：上位机中途丢字节时 frame_len 会停在 1..6，
  *         后面每一包都错位，所以空闲超过 100 ms 就丢掉重组。
  */
static void Uart_Task(void)
{
  while (g_dev.ring_tail != g_dev.ring_head)
  {
    uint8_t b = g_dev.ring[g_dev.ring_tail];
    g_dev.ring_tail = (uint16_t)((g_dev.ring_tail + 1U) % UART_RING_LEN);
    ProtoByte(b);
  }

  if ((g_dev.frame_len != 0U) &&
      ((HAL_GetTick() - g_dev.frame_stamp) > PAKET_TIMEOUT_MS))
  {
    g_dev.frame_len = 0U;
  }
}

/* ========================================================================== */
/*                               DHT11 上报                                    */
/* ========================================================================== */

/**
  * @brief  每次采集结束上报一行。整型拼装，不依赖浮点 printf；
  *         温度符号位在 raw[3] 的 bit7，负温要单独处理。
  */
static void Env_Report(void)
{
  char line[TXBUF_LEN];

  if (dht11.new_sample == 0U)
  {
    return;
  }
  dht11.new_sample = 0U;

  if ((dht11.status == 0U) && (dht11.valid != 0U))
  {
    const uint8_t neg = (uint8_t)((dht11.raw[3] & 0x80U) != 0U);
    const unsigned t_i = (unsigned)dht11.raw[2];
    const unsigned t_d = (unsigned)(dht11.raw[3] & 0x0FU);
    const unsigned h_i = (unsigned)dht11.raw[0];
    const unsigned h_d = (unsigned)dht11.raw[1];

    g_dev.env_seq++;
    (void)snprintf(line, sizeof(line), "ENV,%u,%s%u.%u,%u.%u,OK",
                   (unsigned)g_dev.env_seq,
                   neg ? "-" : "", t_i, t_d, h_i, h_d);
  }
  else
  {
    /* 失败只上报状态码，上次的有效值由上位机自己保留。 */
    (void)snprintf(line, sizeof(line), "ERR,DHT11,%u", (unsigned)dht11.status);
  }

  Line_Send(line);
}

/* ========================================================================== */
/*                                定时器回调                                   */
/* ========================================================================== */

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM6)
  {
    g_dev.tick_1s = 1U;
  }
  else if (htim->Instance == TIM7)
  {
    Dsg_ScanStep();                     /* 1 ms 点亮一位，主循环不阻塞 */
  }
}

/**
  * @brief  走一秒。跨日只把时分秒归零，日期不动（与实验六一致的基础版）。
  */
static void Clock_Step(void)
{
  HAL_GPIO_TogglePin(GPIOF, GPIO_PIN_0);  /* 心跳：肉眼确认程序在跑 */

  if (++g_dev.clock.second < 60U) return;
  g_dev.clock.second = 0U;

  if (++g_dev.clock.minute < 60U) return;
  g_dev.clock.minute = 0U;

  if (++g_dev.clock.hour < 24U) return;
  g_dev.clock.hour = 0U;
}

/* ========================================================================== */
/*                                  LCD 界面                                   */
/* ========================================================================== */

static void Ui_Layout(void)
{
  LCD_Clear(LCD_BLUE);
  LCD_FillRect(0, 0, LCD_WIDTH, 26, LCD_WHITE);
  LCD_ShowString(48, 5, "Serial To Web - Lab7", LCD_BLACK, LCD_WHITE, 1);
  LCD_FillRect(24, 32, 272, 36, LCD_GREEN);
}

static void Ui_Time(void)
{
  char buf[16];

  (void)snprintf(buf, sizeof(buf), "%02u:%02u:%02u",
                 (unsigned)g_dev.clock.hour,
                 (unsigned)g_dev.clock.minute,
                 (unsigned)g_dev.clock.second);
  LCD_ShowString(96, 38, buf, LCD_WHITE, LCD_GREEN, 2);
}

static void Ui_Date(void)
{
  char buf[48];
  uint8_t w = g_dev.clock.weekday;

  if ((w < 1U) || (w > 7U)) w = 1U;     /* 夹紧，防止 WeekName 越界 */

  (void)snprintf(buf, sizeof(buf), "%04u-%02u-%02u  %s",
                 (unsigned)(2000U + g_dev.clock.year),
                 (unsigned)g_dev.clock.month,
                 (unsigned)g_dev.clock.day,
                 kWeekName[w - 1U]);

  LCD_FillRect(16, 170, LCD_WIDTH - 32, 20, LCD_BLUE);
  LCD_ShowString(16, 170, buf, LCD_WHITE, LCD_BLUE, 1);
  g_dev.need_date_redraw = 0U;
}

static void Ui_Sensor(void)
{
  char buf[40];

  /* 温度：始终画出来，没数据就画 --.-，方便判断采集有没有在跑。 */
  if (dht11.valid != 0U)
  {
    unsigned t_i = (unsigned)dht11.raw[2];
    unsigned t_d = (unsigned)(dht11.raw[3] & 0x0FU);

    if ((dht11.raw[3] & 0x80U) != 0U)
      (void)snprintf(buf, sizeof(buf), "Temp: -%u.%u C", t_i, t_d);
    else
      (void)snprintf(buf, sizeof(buf), "Temp: %u.%u C", t_i, t_d);
  }
  else
  {
    (void)snprintf(buf, sizeof(buf), "Temp: --.- C");
  }
  if (strcmp(buf, g_dev.shown_temp) != 0)
  {
    LCD_FillRect(16, 80, 288, 32, LCD_BLUE);
    LCD_ShowString(16, 80, buf, LCD_WHITE, LCD_BLUE, 2);
    (void)strcpy(g_dev.shown_temp, buf);
  }

  /* 湿度 */
  if (dht11.valid != 0U)
    (void)snprintf(buf, sizeof(buf), "Humi: %u.%u %%RH",
                   (unsigned)dht11.raw[0], (unsigned)dht11.raw[1]);
  else
    (void)snprintf(buf, sizeof(buf), "Humi: --.- %%RH");
  if (strcmp(buf, g_dev.shown_humi) != 0)
  {
    LCD_FillRect(16, 120, 288, 32, LCD_BLUE);
    LCD_ShowString(16, 120, buf, LCD_WHITE, LCD_BLUE, 2);
    (void)strcpy(g_dev.shown_humi, buf);
  }

  /* 状态行：OK 时带成功后次数，ERR 时带错误码。 */
  if ((dht11.valid == 0U) && (dht11.status == 0U))
    (void)snprintf(buf, sizeof(buf), "DHT11: WAIT...");
  else if (dht11.status == 0U)
    (void)snprintf(buf, sizeof(buf), "DHT11: OK   try=%u ok=%u",
                   (unsigned)dht11.attempts, (unsigned)dht11.successes);
  else if (dht11.status == 4U)
    (void)snprintf(buf, sizeof(buf), "DHT11: DEBUG TIMEOUT");
  else
    (void)snprintf(buf, sizeof(buf), "DHT11: ERROR(%u) a=%u",
                   (unsigned)dht11.status, (unsigned)dht11.attempts);

  if (strcmp(buf, g_dev.shown_status) != 0)
  {
    LCD_FillRect(16, 208, 304, 16, LCD_BLUE);
    LCD_ShowString(16, 208, buf, LCD_WHITE, LCD_BLUE, 1);
    (void)strcpy(g_dev.shown_status, buf);
  }
}

/* ========================================================================== */
/*                                 按键调时                                    */
/* ========================================================================== */

/**
  * @brief  EXTI 回调只置标志。
  *         EXTI0/1/2 的抢占优先级是 2，比 SysTick 的 15 高；在这里调用
  *         HAL_Delay() 会等一个永远不会到来的节拍，整个程序卡死在中断里。
  */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  switch (GPIO_Pin)
  {
    case GPIO_PIN_0: g_dev.key_hour   = 1U; break;
    case GPIO_PIN_1: g_dev.key_minute = 1U; break;
    case GPIO_PIN_2: g_dev.key_second = 1U; break;
    default: break;
  }
}

/**
  * @brief  在主循环里消抖并加一。三个键互斥，一次只处理一个。
  */
static void Key_Task(void)
{
  static uint32_t last_ms = 0U;
  uint32_t now = HAL_GetTick();

  if ((uint32_t)(now - last_ms) < KEY_COOLDOWN_MS) return;

  if (g_dev.key_hour)
  {
    g_dev.key_hour = 0U;
    if (++g_dev.clock.hour >= 24U) g_dev.clock.hour = 0U;
  }
  else if (g_dev.key_minute)
  {
    g_dev.key_minute = 0U;
    if (++g_dev.clock.minute >= 60U) g_dev.clock.minute = 0U;
  }
  else if (g_dev.key_second)
  {
    g_dev.key_second = 0U;
    if (++g_dev.clock.second >= 60U) g_dev.clock.second = 0U;
  }
  else
  {
    return;
  }

  last_ms = now;
  g_dev.shown_second = 0xFFU;           /* 让下一轮刷新时间行 */
}

/* ========================================================================== */
/*                                   主函数                                    */
/* ========================================================================== */

int main(void)
{
  HAL_Init();
  SystemClock_Config();

  MX_GPIO_Init();
  MX_USART1_UART_Init();
  MX_TIM6_Init();
  MX_TIM7_Init();
  FSMC_Init();

  /* 初值：2026-11-28 星期六 09:41:33（无 RTC，复位即回到这里）。 */
  g_dev.clock.year    = 26U;
  g_dev.clock.month   = 11U;
  g_dev.clock.day     = 28U;
  g_dev.clock.weekday = 6U;
  g_dev.clock.hour    = 9U;
  g_dev.clock.minute  = 41U;
  g_dev.clock.second  = 33U;
  g_dev.shown_second     = 0xFFU;
  g_dev.need_date_redraw = 1U;

  LCD_Init();
  Ui_Layout();
  Ui_Date();
  Ui_Time();

  DHT11_Init();
  Dsg_SetTime(g_dev.clock.hour, g_dev.clock.minute, g_dev.clock.second);

  (void)HAL_TIM_Base_Start_IT(&htim6);
  (void)HAL_TIM_Base_Start_IT(&htim7);
  (void)HAL_UART_Receive_IT(&huart1, &g_dev.rx_scratch, 1U);

  Line_Send("HELLO,STM32F407ZET6,LAB7");

  for (;;)
  {
    Uart_Task();                        /* 收字节 → ACK / 组包 */
    Env_Report();                       /* ENV 或 ERR */

    if (g_dev.tick_1s)
    {
      g_dev.tick_1s = 0U;
      Clock_Step();
    }

    Key_Task();
    DHT11_Task();
    Dsg_SetTime(g_dev.clock.hour, g_dev.clock.minute, g_dev.clock.second);

    if (g_dev.clock.second != g_dev.shown_second)
    {
      g_dev.shown_second = g_dev.clock.second;
      Ui_Time();
      g_dev.shown_status[0] = '\0';     /* 每秒刷一次计数行 */
    }

    if (g_dev.need_date_redraw)
    {
      Ui_Date();
    }

    Ui_Sensor();
  }
}

/* ========================================================================== */
/*                              外设初始化                                     */
/* ========================================================================== */

void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  osc.HSEState       = RCC_HSE_ON;
  osc.PLL.PLLState   = RCC_PLL_ON;
  osc.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
  osc.PLL.PLLM       = 4U;              /* 8 MHz / 4 = 2 MHz */
  osc.PLL.PLLN       = 168U;            /* 2 MHz × 168 = 336 MHz */
  osc.PLL.PLLP       = RCC_PLLP_DIV2;   /* 336 / 2 = 168 MHz */
  osc.PLL.PLLQ       = 4U;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) Error_Handler();

  clk.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                       RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
  clk.APB1CLKDivider = RCC_HCLK_DIV4;   /* APB1 = 42 MHz，TIM6/7 定时器时钟 84 MHz */
  clk.APB2CLKDivider = RCC_HCLK_DIV2;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) != HAL_OK) Error_Handler();
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;)
  {
  }
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
  (void)file;
  (void)line;
}
#endif