#pragma once
#include "FreeRTOS.h"
typedef void *QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned count, unsigned size);
int xQueueSend(QueueHandle_t queue, const void *data, unsigned wait);
int xQueueReceive(QueueHandle_t queue, void *data, unsigned wait);
void xQueueReset(QueueHandle_t queue);
void vQueueDelete(QueueHandle_t queue);
