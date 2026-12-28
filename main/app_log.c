//-----------------------------------------------------------------------------
/*!
   \file
   \brief Log into a ring buffer (see app_log.h).
*/
//-----------------------------------------------------------------------------

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "app_log.h"


/* -- Defines ------------------------------------------------------------- */
#define RING_MASK   (APP_LOG_RING_SIZE - 1u)

#if (APP_LOG_RING_SIZE & RING_MASK) != 0
#error "APP_LOG_RING_SIZE must be a power of 2"
#endif


/* -- (Module) Global Variables ------------------------------------------- */
static char ring[APP_LOG_RING_SIZE];
static uint32_t head; //total number of bytes written into the ring (position of the next byte)

static char line[APP_LOG_LINE_MAX]; //line being assembled (only used by putchar, under the lock of the ESP log)
static unsigned int lineLen;


/* -- Implementation ------------------------------------------------------ */

//append the assembled line and a '\n' to the ring
static void commit_line(void)
{
    portENTER_CRITICAL();
    for (unsigned int i = 0; i < lineLen; ++i)
    {
        ring[head++ & RING_MASK] = line[i];
    }
    ring[head++ & RING_MASK] = '\n';
    portEXIT_CRITICAL();
    lineLen = 0;
}


static int app_log_putchar(int c)
{
    if (c == '\r') return c; //lines end with '\n' only
    if (c == '\n')
    {
        commit_line();
        return c;
    }
    line[lineLen++] = (char)c;
    if (lineLen >= (APP_LOG_LINE_MAX - 1u)) //line too long: split it
    {
        commit_line();
    }
    return c;
}


//position of the oldest complete line (call within critical section)
static uint32_t oldest_line(void)
{
    if (head <= APP_LOG_RING_SIZE) return 0; //nothing overwritten yet
    //the oldest byte may be in the middle of a line: skip to the start of the next one
    uint32_t pos = head - APP_LOG_RING_SIZE;
    while ((pos != head) && (ring[pos & RING_MASK] != '\n')) ++pos;
    return (pos != head) ? (pos + 1u) : head;
}


void app_log_init(void)
{
    esp_log_set_putchar(&app_log_putchar);
}


uint32_t app_log_oldest(void)
{
    portENTER_CRITICAL();
    const uint32_t pos = oldest_line();
    portEXIT_CRITICAL();
    return pos;
}


int app_log_read(uint32_t * pos, char * buffer, size_t size)
{
    int len = -1;
    portENTER_CRITICAL();
    uint32_t p = *pos;
    if ((head - p) > APP_LOG_RING_SIZE) //reader fell behind: data was overwritten
    {
        p = oldest_line();
    }
    if (p != head) //(there are only complete lines in the ring, so a '\n' follows)
    {
        size_t n = 0;
        char c;
        while ((c = ring[p++ & RING_MASK]) != '\n')
        {
            if ((n + 1u) < size) buffer[n++] = c; //truncate, if the buffer is too small
        }
        if (size) buffer[n] = 0;
        len = (int)n;
    }
    *pos = p;
    portEXIT_CRITICAL();
    return len;
}
