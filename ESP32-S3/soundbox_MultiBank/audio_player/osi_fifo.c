/* # Copyright (C) 2018 ChinaiInfoSafe Technologies Limited and/or its affiliates("CIS").
# All rights reserved.
#
# This software is supplied "AS IS" without any warranties.
# CIS assumes no responsibility or liability for the use of the software,
# conveys no license or title under any patent, copyright, or mask work
# right to the product. CIS reserves the right to make changes in the
# software without notification.  CIS also make no representation or
# warranty that such application will be suitable for the specified use
# without further testing or modification.
 */

#include "osi_fifo.h"
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

bool osiFifoInit(osiFifo_t *fifo, void *data, size_t size)
{
    if (fifo == NULL || data == NULL || size == 0)
        return false;

    fifo->data = data;
    fifo->size = size;
    fifo->rd = 0;
    fifo->wr = 0;
    fifo->lock = xSemaphoreCreateRecursiveMutex();
    return true;
}

int osiFifoPut(osiFifo_t *fifo, const void *data, size_t size)
{
    if (fifo == NULL || data == NULL || size == 0)
        return 0;

    xSemaphoreTakeRecursive(fifo->lock, portMAX_DELAY);
    size_t len = osiFifoSpace(fifo);
    if (len > size)
        len = size;

    size_t offset = fifo->wr % fifo->size;
    size_t tail = fifo->size - offset;
    if (tail >= len)
    {
        memcpy((char *)fifo->data + offset, data, len);
    }
    else
    {
        memcpy((char *)fifo->data + offset, data, tail);
        memcpy(fifo->data, (char *)data + tail, len - tail);
    }

    fifo->wr += len;
    xSemaphoreGiveRecursive(fifo->lock);
    return len;
}

static int _peekInternal(osiFifo_t *fifo, void *data, size_t size)
{
    size_t len = osiFifoBytes(fifo);
    if (len > size)
        len = size;

    size_t offset = fifo->rd % fifo->size;
    size_t tail = fifo->size - offset;
    if (tail >= len)
    {
        memcpy(data, (char *)fifo->data + offset, len);
    }
    else
    {
        memcpy(data, (char *)fifo->data + offset, tail);
        memcpy((char *)data + tail, fifo->data, len - tail);
    }
    return len;
}

void osiFifoSkipBytes(osiFifo_t *fifo, size_t size)
{
    if (fifo == NULL || size == 0)
        return;

    xSemaphoreTakeRecursive(fifo->lock, portMAX_DELAY);
    size_t len = osiFifoBytes(fifo);
    if (len > size)
        len = size;
    fifo->rd += len;
    xSemaphoreGiveRecursive(fifo->lock);
}

int osiFifoGet(osiFifo_t *fifo, void *data, size_t size)
{
    if (fifo == NULL || data == NULL || size == 0)
        return 0;

    xSemaphoreTakeRecursive(fifo->lock, portMAX_DELAY);
    int len = _peekInternal(fifo, data, size);
    fifo->rd += len;
    xSemaphoreGiveRecursive(fifo->lock);
    return len;
}

int osiFifoPeek(osiFifo_t *fifo, void *data, size_t size)
{
    if (fifo == NULL || data == NULL || size == 0)
        return 0;

    xSemaphoreTakeRecursive(fifo->lock, portMAX_DELAY);
    int len = _peekInternal(fifo, data, size);
    xSemaphoreGiveRecursive(fifo->lock);
    return len;
}

void osiFifoReset(osiFifo_t *fifo)
{
    if (fifo != NULL)
    {
        xSemaphoreTakeRecursive(fifo->lock, portMAX_DELAY);
        fifo->wr = fifo->rd = 0;
        xSemaphoreGiveRecursive(fifo->lock);
    }
}

bool osiFifoSearch(osiFifo_t *fifo, uint8_t byte, bool keep)
{
    if (fifo == NULL)
        return false;

    int n = 0;
    uint8_t *p = (uint8_t *)fifo->data + (fifo->rd % fifo->size);
    uint8_t *pstart = (uint8_t *)fifo->data;
    uint8_t *pend = (uint8_t *)fifo->data + fifo->size;
    size_t wr = fifo->wr;
    for (n = fifo->rd; n < wr; n++)
    {
        uint8_t ch = *p++;
        if (ch == byte)
        {
            fifo->rd = keep ? n : n + 1;
            return true;
        }
        if (p == pend)
            p = pstart;
    }
    fifo->rd = wr;
    return false;
}

bool osiFifoDelete(osiFifo_t *fifo){
    if (fifo == NULL)
        return false;
    vSemaphoreDelete(fifo->lock);
    return true;
}
