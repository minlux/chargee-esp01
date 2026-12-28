//-----------------------------------------------------------------------------
/*!
   \file
   \brief Modbus-ASCII master on UART0 for the ABL eMH1 (see app_modbus.h).

   No UART driver of the SDK (no interrupt, no ring buffer): the FIFOs of UART0 are accessed directly.
   - Only uart_param_config() of the SDK is used (sets baud rate and frame format in the registers,
     works without an installed driver). The UART interrupts stay disabled.
   - Receive by polling the RX FIFO (128 bytes) once per tick (10 ms). At 38400 8E1, at most
     35 characters arrive per tick; the longest answer has 45 characters. Nothing gets lost, even if
     the task is delayed by several ticks.

   Direction control (DE and /RE of the transceiver on GPIO0, HIGH = transmit):
   - The request (at most 23 characters) is written into the TX FIFO (128 bytes) at once.
   - The task waits (busy, but preemptible) until only the last character is left in the FIFO. Then,
     with interrupts disabled, until the FIFO is empty and one character time (11 bit at 8E1) more,
     so the stop bit of the last character is out. Then DE goes LOW. The ESP8266 has no "TX done"
     flag (and uart_wait_tx_done() of the SDK would wait only 10 bit times, too short for 8E1).
   - While DE is HIGH, the receiver is disabled (/RE), RX may float: the RX FIFO is reset
     after the switch. Characters before the start character of the answer ('>') are ignored.
*/
//-----------------------------------------------------------------------------

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "rom/ets_sys.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp8266/uart_struct.h"
#include "esp8266/pin_mux_register.h"
#include "app_led.h"
#include "app_modbus.h"


/* -- Defines ------------------------------------------------------------- */
#define DE_GPIO                 (GPIO_NUM_0)
#define UART_PORT               (UART_NUM_0)
#define UART_DEV                (uart0)
#define FIFO_SIZE               (128u)
#define CHAR_TIME_US            ((11u * 1000000u + APP_MODBUS_BAUDRATE - 1u) / APP_MODBUS_BAUDRATE) //8E1: 11 bit -> 287 us
#define TASK_STACK_SIZE         (3u * 1024u)
#define TASK_PRIO               (5)     //above the mongoose task (4): the switch of DE must be in time


/* -- (Module) Global Variables ------------------------------------------- */
static const char * const TAG = "MODBUS";
static QueueHandle_t queue;
static bool running;
static app_modbus_stats_t stats;


/* -- Implementation ------------------------------------------------------ */

static uint32_t time_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_RATE_MS);
}


static void rx_fifo_reset(void)
{
    UART_DEV.conf0.rxfifo_rst = 1;
    UART_DEV.conf0.rxfifo_rst = 0;
}


//send a frame (incl. CR LF, at most FIFO_SIZE) and switch back to receive after the last stop bit
static void send_frame(const char * frame, size_t len)
{
    rx_fifo_reset();
    gpio_set_level(DE_GPIO, 1); //transmit
    for (size_t i = 0; (i < len) && (i < FIFO_SIZE); ++i)
    {
        UART_DEV.fifo.rw_byte = (uint8_t)frame[i];
    }

    while (UART_DEV.status.txfifo_cnt > 1u) { } //busy wait, about (len - 1) * 287 us (preemptible)
    portENTER_CRITICAL();
    while (UART_DEV.status.txfifo_cnt > 0u) { }
    ets_delay_us(CHAR_TIME_US + 10u); //last character leaves the shift register (incl. stop bit)
    gpio_set_level(DE_GPIO, 0); //receive
    portEXIT_CRITICAL();

    rx_fifo_reset(); //drop what was "received" while the receiver was disabled
}


//receive a line, starting with '>' (or ':'), up to '\n'. stored without CR LF, zero terminated.
//returns the length, or -1 on timeout (then the buffer holds what was received)
static int recv_line(char * buffer, size_t size, uint32_t timeoutMs)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout = timeoutMs / portTICK_RATE_MS;
    size_t n = 0;
    bool started = false;
    buffer[0] = 0;
    while (true)
    {
        if ((xTaskGetTickCount() - start) >= timeout) return -1; //(also with a stream of garbage)
        if (UART_DEV.status.rxfifo_cnt == 0u)
        {
            vTaskDelay(1); //poll the RX FIFO once per tick
            continue;
        }

        const uint8_t c = UART_DEV.fifo.rw_byte;
        if (!started)
        {
            if ((c != '>') && (c != ':')) continue; //garbage before the answer
            started = true;
        }
        if (c == '\n')
        {
            if ((n > 0) && (buffer[n - 1] == '\r')) --n;
            buffer[n] = 0;
            return (int)n;
        }
        if ((n + 1u) < size) //(a too long line is truncated; it fails the check then)
        {
            buffer[n++] = (char)c;
            buffer[n] = 0;
        }
    }
}


//one try: request and answer
static int transact(app_modbus_job_t * job)
{
    char request[ABL_ASCII_REQUEST_MAX + 1];
    size_t len;
    if (job->fc == ABL_ASCII_FC_WRITE)
    {
        len = abl_ascii_build_write(request, sizeof(request), ABL_ASCII_ID_DEFAULT, job->reg, job->value);
    }
    else
    {
        len = abl_ascii_build_read(request, sizeof(request), ABL_ASCII_ID_DEFAULT, job->reg, job->cnt);
    }
    if (len < 2u) return ABL_ASCII_ERR_FORMAT; //(invalid job)
    memcpy(job->req, request, len - 2u); //without CR LF
    job->req[len - 2u] = 0;

    ++stats.requests;
    send_frame(request, len);
    const int n = recv_line(job->res, sizeof(job->res), APP_MODBUS_TIMEOUT_MS);
    if (n < 0) return APP_MODBUS_ERR_TIMEOUT;

    if (job->fc == ABL_ASCII_FC_WRITE)
    {
        return abl_ascii_parse_write(job->res, (size_t)n, ABL_ASCII_ID_DEFAULT, job->reg, &job->exception);
    }
    return abl_ascii_parse_read(job->res, (size_t)n, ABL_ASCII_ID_DEFAULT, job->reg, job->cnt, job->regs, &job->exception);
}


static void count(int status)
{
    switch (status)
    {
    case APP_MODBUS_OK:
        ++stats.ok;
        stats.lastOkMs = time_ms() | 1u; //(0 means "none yet")
        app_led_flash(); //heartbeat: one flash per valid answer
        break;
    case APP_MODBUS_ERR_TIMEOUT:   ++stats.timeout; break;
    case ABL_ASCII_ERR_LRC:        ++stats.lrcError; break;
    case ABL_ASCII_ERR_EXCEPTION:  ++stats.exception; break;
    default:                       ++stats.formatError; break;
    }
}


static void task(void * arg)
{
    while (true)
    {
        app_modbus_job_t * job;
        if (xQueueReceive(queue, &job, portMAX_DELAY) != pdTRUE) continue;

        job->status = APP_MODBUS_ERR_TIMEOUT;
        job->tries = 0;
        job->req[0] = 0;
        job->res[0] = 0;
        while ((job->tries < APP_MODBUS_TRIES) && (job->status != APP_MODBUS_OK))
        {
            ++job->tries;
            job->res[0] = 0;
            job->status = transact(job);
            count(job->status);
            ESP_LOGD(TAG, "%s -> %s (%s)", job->req, job->res, app_modbus_status_str(job->status));
            if (job->status == ABL_ASCII_ERR_EXCEPTION) break; //a real answer of the wallbox: no retry
        }
        if (job->status != APP_MODBUS_OK)
        {
            ESP_LOGW(TAG, "%s failed: %s (%u tries, \"%s\")", job->req, app_modbus_status_str(job->status),
                (unsigned)job->tries, job->res);
        }
        job->done(job);
    }
}


bool app_modbus_start(void)
{
    if (running) return true;

    //GPIO0: DE output, LOW = receive (was the button input during the button window)
    gpio_set_level(DE_GPIO, 0);
    gpio_config_t config = { 0 };
    config.mode = GPIO_MODE_OUTPUT;
    config.pin_bit_mask = (1uL << DE_GPIO);
    gpio_config(&config);

    //UART0: 38400 8E1
    uart_config_t uartConfig = { 0 };
    uartConfig.baud_rate = APP_MODBUS_BAUDRATE;
    uartConfig.data_bits = UART_DATA_8_BITS;
    uartConfig.parity = UART_PARITY_EVEN;
    uartConfig.stop_bits = UART_STOP_BITS_1;
    uartConfig.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    if (uart_param_config(UART_PORT, &uartConfig) != ESP_OK) //(registers only, no driver needed)
    {
        ESP_LOGE(TAG, "UART init failed");
        return false;
    }
    UART_DEV.int_ena.val = 0;           //no interrupts (no driver installed; polling)
    UART_DEV.int_clr.val = 0x1FFu;
    UART_DEV.conf0.txfifo_rst = 1;      //drop what may be left from the boot loader
    UART_DEV.conf0.txfifo_rst = 0;
    rx_fifo_reset();
    PIN_FUNC_SELECT(PERIPHS_IO_MUX_U0TXD_U, FUNC_U0TXD); //GPIO1 back to UART0 TX (was a GPIO at HIGH, see app_main.c)

    queue = xQueueCreate(APP_MODBUS_QUEUE_LEN, sizeof(app_modbus_job_t *));
    if (!queue || (xTaskCreate(&task, "modbus", TASK_STACK_SIZE, NULL, TASK_PRIO, NULL) != pdPASS))
    {
        ESP_LOGE(TAG, "task init failed");
        return false;
    }
    running = true;
    ESP_LOGI(TAG, "started (%u 8E1, DE on GPIO%d)", (unsigned)APP_MODBUS_BAUDRATE, (int)DE_GPIO);
    return true;
}


bool app_modbus_is_running(void)
{
    return running;
}


bool app_modbus_submit(app_modbus_job_t * job)
{
    if (!running || !job || !job->done) return false;
    if (xQueueSend(queue, &job, 0) != pdTRUE) return false;
    ++stats.jobs;
    return true;
}


const app_modbus_stats_t * app_modbus_get_stats(void)
{
    return &stats;
}


const char * app_modbus_status_str(int status)
{
    if (status == APP_MODBUS_ERR_TIMEOUT) return "timeout";
    return abl_ascii_result_str((abl_ascii_result_t)status);
}
