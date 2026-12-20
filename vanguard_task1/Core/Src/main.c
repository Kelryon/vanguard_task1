/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "dma.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "queue.h"
#include <stdio.h>
#include <string.h>
#include "CRC8_CRC16.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
SemaphoreHandle_t xMutex1 = NULL;

volatile uint32_t g_motor_rx_ok = 0; // 解析成功的帧数
volatile uint32_t g_motor_rx_bad = 0; // 校验失败（帧头/帧尾/CRC 不对）的帧数
volatile uint32_t g_motor_rx_drop = 0; // 队列满被丢掉的帧

static uint8_t rx_buf[20];
static QueueHandle_t xQueue;
SemaphoreHandle_t xMutex1;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */
typedef struct
{
    float speed;      // 转速
    float position;   // 位置
    float current;    // 电流
} MotorData_t;

typedef struct
{ uint8_t data[20];
} RxPacket;
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
MotorData_t g_motor; // 最新解析结果

static void Print(char *Str)
{
	HAL_UART_Transmit(&huart2, (uint8_t *)Str, strlen(Str), HAL_MAX_DELAY);
}

// 把解析出的 speed / position / current 发回串口
static void send_values(const MotorData_t *m)
{
    char line[96];

    sprintf(line, "speed=%.1f rpm\r\n position=%.1f °\r\n current=%.1f A\r\n", m->speed, m->position, m->current);

    xSemaphoreTake(xMutex1, portMAX_DELAY);
    Print(line);
    xSemaphoreGive(xMutex1);

}

// 校验并解析 20 字节帧
static int parse_frame(const uint8_t *frame, MotorData_t *m)
{
    uint16_t crc, got;

    if (frame[0] != 0xAA
    	|| frame[1] != 0x55
		|| frame[2] != 0x01
		|| frame[3] != 0x0C) return 0;

    if (frame[18] != 0x0D
    	|| frame[19] != 0x0A) return 0;

    crc = get_CRC16_check_sum((uint8_t *)frame, 16, CRC16_INIT); // CRC 只算前16字节
    got = (uint16_t)(frame[16] | ((uint16_t)frame[17] << 8));        // 低字节在前
    if (crc != got) return 0;

    memcpy(&m->speed,    frame + 4,  4);   // 偏移 4~7
    memcpy(&m->position, frame + 8,  4);   // 偏移 8~11
    memcpy(&m->current,  frame + 12, 4);   // 偏移 12~15
    return 1;
}

// 建队列 + 启动第一次 DMA 接收
static void MotorData_Init(void)
{
    xQueue = xQueueCreate(6, sizeof(RxPacket));
    configASSERT(xQueue != NULL);
    HAL_UART_Receive_DMA(&huart2, rx_buf, 20);
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    RxPacket pkt;
    BaseType_t woken = pdFALSE;

    if (huart != &huart2) return;

    memcpy(pkt.data, rx_buf, 20);
    if (xQueueSendFromISR(xQueue, &pkt, &woken) != pdPASS)
    {
        g_motor_rx_drop++;
    }
    HAL_UART_Receive_DMA(&huart2, rx_buf, 20);
    portYIELD_FROM_ISR(woken);
}

void vLEDTask(void *pvParameters)
{
    TickType_t last_tick;
    TickType_t now;
    uint32_t delta_ticks;
    char line[48];

    // 先翻转一次并建立基准，避免第一轮算出从上电到现在的 tick 数
    HAL_GPIO_TogglePin(LED_GREEN_GPIO_Port, LED_GREEN_Pin);
    last_tick = xTaskGetTickCount();

	for(;;)
	{
		vTaskDelay(pdMS_TO_TICKS(500));

		HAL_GPIO_TogglePin(LED_GREEN_GPIO_Port, LED_GREEN_Pin);

		now = xTaskGetTickCount();
		delta_ticks = (uint32_t)(now - last_tick);
		last_tick = now;

		sprintf(line, "delta_t = %lu ms\r\n", (unsigned long)pdMS_TO_TICKS(delta_ticks));

		xSemaphoreTake(xMutex1, portMAX_DELAY);
		Print(line);
		xSemaphoreGive(xMutex1);

	}
}

void vMotorEventTask(void *pvParameters)
{
    RxPacket pkt;
    MotorData_t m;

    for (;;)
    {
        if (xQueueReceive(xQueue, &pkt, portMAX_DELAY) != pdPASS) continue;

        if (parse_frame(pkt.data, &m) == 0)
        {
            g_motor_rx_bad++;
            continue;
        }

        taskENTER_CRITICAL();
        g_motor = m;
        taskEXIT_CRITICAL();

        g_motor_rx_ok++;
        send_values(&m);
    }
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_DMA_Init();
  MX_USART2_UART_Init();
  /* USER CODE BEGIN 2 */
  xMutex1 = xSemaphoreCreateMutex();

  xTaskCreate(vLEDTask, "LED", 128, NULL, 1, NULL);

  MotorData_Init(); // 建队列 + 挂上第一次 DMA 接收

  xTaskCreate(vMotorEventTask, "MOTOR", 256, NULL, 2, NULL);

  vTaskStartScheduler();

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL9;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  Period elapsed callback in non blocking mode
  * @note   This function is called  when TIM4 interrupt took place, inside
  * HAL_TIM_IRQHandler(). It makes a direct call to HAL_IncTick() to increment
  * a global variable "uwTick" used as application time base.
  * @param  htim : TIM handle
  * @retval None
  */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  /* USER CODE BEGIN Callback 0 */

  /* USER CODE END Callback 0 */
  if (htim->Instance == TIM4)
  {
    HAL_IncTick();
  }
  /* USER CODE BEGIN Callback 1 */

  /* USER CODE END Callback 1 */
}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
