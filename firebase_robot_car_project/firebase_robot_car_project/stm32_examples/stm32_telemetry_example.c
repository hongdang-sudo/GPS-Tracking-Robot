/*
  STM32 telemetry example: send current GPS from STM32 to ESP32.

  Connect the UART used here to ESP32 UART2:
    STM32 TX -> ESP32 GPIO16 RX2
    STM32 RX <- ESP32 GPIO17 TX2
    GND      <-> GND

  ESP32 expects line format:
    TEL,lat,lng,fix,sats,heading,speed\n
  Example:
    TEL,18.7592110,105.6936400,1,10,82.5,0.40
*/

#include "main.h"
#include <stdio.h>
#include <stdint.h>

extern UART_HandleTypeDef huart2; // Change to the UART connected to ESP32

void Robot_SendTelemetryToESP32(double lat,
                                double lng,
                                uint8_t fix,
                                uint8_t sats,
                                float heading_deg,
                                float speed_mps)
{
    static uint32_t last_send = 0;

    if (HAL_GetTick() - last_send < 1000U)
    {
        return;
    }
    last_send = HAL_GetTick();

    char msg[160];
    int len = snprintf(msg, sizeof(msg),
                       "TEL,%.7f,%.7f,%u,%u,%.1f,%.2f\n",
                       lat,
                       lng,
                       (unsigned int)fix,
                       (unsigned int)sats,
                       heading_deg,
                       speed_mps);

    if (len > 0 && len < (int)sizeof(msg))
    {
        HAL_UART_Transmit(&huart2, (uint8_t *)msg, (uint16_t)len, 100);
    }
}

/* Example usage in main loop:

while (1)
{
    GPS_AppUpdate();

    if (GPS_GetData(&gps))
    {
        Robot_SendTelemetryToESP32(gps.latitude,
                                   gps.longitude,
                                   gps.fixed,
                                   gps.satellites,
                                   heading_deg,
                                   speed_mps);
    }
}
*/
