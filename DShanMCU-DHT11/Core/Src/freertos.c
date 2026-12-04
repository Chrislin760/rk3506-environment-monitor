/* USER CODE BEGIN Header */
#include "driver_led.h"
#include "driver_lcd.h"
#include "driver_mpu6050.h"
#include "driver_timer.h"
#include "driver_ds18b20.h"
#include "driver_dht11.h"
#include "driver_active_buzzer.h"
#include "driver_passive_buzzer.h"
#include "driver_color_led.h"
#include "driver_ir_receiver.h"
#include "driver_ir_sender.h"
#include "driver_light_sensor.h"
#include "driver_ir_obstacle.h"
#include "driver_ultrasonic_sr04.h"
#include "driver_spiflash_w25q64.h"
#include "driver_rotary_encoder.h"
#include "driver_motor.h"
#include "driver_key.h"
#include "driver_uart.h"
#include "usart.h"
#include <stdio.h>

/**
  ******************************************************************************
  * File Name          : freertos.c
  * Description        : Code for freertos applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2023 STMicroelectronics.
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
#include "FreeRTOS.h"
#include "task.h"
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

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
/* USER CODE BEGIN Variables */

/* USER CODE END Variables */
/* Definitions for defaultTask */
osThreadId_t defaultTaskHandle;
const osThreadAttr_t defaultTask_attributes = {
  .name = "defaultTask",
  .stack_size = 128 * 4,
  .priority = (osPriority_t) osPriorityNormal,
};

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN FunctionPrototypes */

/* USER CODE END FunctionPrototypes */

void StartDefaultTask(void *argument);

void MX_FREERTOS_Init(void); /* (MISRA C 2004 rule 8.1) */

/**
  * @brief  FreeRTOS initialization
  * @param  None
  * @retval None
  */
void MX_FREERTOS_Init(void) {
  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of defaultTask */
  defaultTaskHandle = osThreadNew(StartDefaultTask, NULL, &defaultTask_attributes);

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */

}

/* USER CODE BEGIN Header_StartDefaultTask */

/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void *argument)
{
  /* USER CODE BEGIN StartDefaultTask */
  const uint32_t dht_interval = pdMS_TO_TICKS(2000);
  uint32_t last_dht_read;
  uint8_t remote_address, key_code;
  char message[32];
  int humidity, temperature, length;

  (void)argument;

  LCD_Init();
  LCD_Clear();
  LCD_PrintString(0, 0, "DHT11 UART");
  DHT11_Init();
  IRReceiver_Init();
  last_dht_read = osKernelGetTickCount() - dht_interval;

  for (;;)
  {
    while (IRReceiver_Read(&remote_address, &key_code) == 0)
    {
      /* The decoder reports a held key as an all-zero repeat frame. */
      if (remote_address == 0 && key_code == 0)
        continue;

      length = snprintf(message, sizeof(message), "IR,%02X\r\n",
                        (unsigned int)key_code);
      if (length > 0 && (size_t)length < sizeof(message))
        HAL_UART_Transmit(&huart1, (uint8_t *)message, (uint16_t)length, 100);
    }

    if (osKernelGetTickCount() - last_dht_read >= dht_interval)
    {
      if (DHT11_Read(&humidity, &temperature) == 0 &&
          temperature >= 0 && temperature <= 50 &&
          humidity >= 0 && humidity <= 100)
      {
        length = snprintf(message, sizeof(message), "DHT11,%d,%d\r\n",
                          temperature, humidity);
        if (length > 0 && (size_t)length < sizeof(message))
          HAL_UART_Transmit(&huart1, (uint8_t *)message, (uint16_t)length, 100);

        LCD_PrintString(0, 2, "TEMP    HUMID");
        LCD_PrintString(0, 4, "                ");
        LCD_PrintSignedVal(0, 4, temperature);
        LCD_PrintSignedVal(8, 4, humidity);
      }
      else
      {
        LCD_PrintString(0, 4, "DHT11 READ ERROR");
        DHT11_Init();
      }
      last_dht_read = osKernelGetTickCount();
    }

    osDelay(pdMS_TO_TICKS(10));
  }
  /* USER CODE END StartDefaultTask */
}

/* Private application code --------------------------------------------------*/
/* USER CODE BEGIN Application */

/* USER CODE END Application */

