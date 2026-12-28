#include <stdint.h>
// #include "esp_system.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "driver/gpio.h"
#include "app_log.h"
#include "e82_nvs.h"
#include "e82_sys.h"
#include "e82_wifi.h"
#include "app_btn.h"
#include "app_led.h"

extern void app_task(void *);


unsigned int app_main_get_device_name(char buffer[24])
{
    uint8_t mac[6] = { 0 };
    esp_wifi_get_mac(ESP_IF_WIFI_STA, mac);
    return sprintf(buffer, "CHARGEE-%02x%02x%02x", mac[3], mac[4], mac[5]);
}



//UART0 TX (GPIO1) drives the RS-485 bus. Until the Modbus driver takes over the pin (after the button
//window), it is a plain GPIO at HIGH (UART idle level). So nothing written to UART0 by mistake (e.g. printf
//via stdout) gets onto the bus, while DE (GPIO0, pull-up) enables the driver.
static void bus_tx_idle(void)
{
    gpio_set_level(GPIO_NUM_1, 1); //level first, so there is no low pulse when the output is enabled
    gpio_config_t config = { 0 };
    config.mode = GPIO_MODE_OUTPUT;
    config.pin_bit_mask = (1uL << 1);
    gpio_config(&config);
}


void app_main(void)
{
    // Log into the ring buffer (never to UART0, which is the RS-485 bus); as early as possible
    app_log_init();
    bus_tx_idle();

#if 1 // Enforce linkage of unwind.c
    extern void _Unwind_Dummy(void);
    _Unwind_Dummy();
#endif
    // Print some system information
    e82_sys_get_version();

    // Print info of active image partition
    {
        const esp_partition_t * const p = esp_ota_get_running_partition();
        ESP_LOGI("APP", "Executing form partition %s at 0x%x (%u kB)", p->label, p->address, p->size / 1024);
    }

    // Initialize networking stack
    esp_netif_init();

    // Initialize NVS
    e82_nvs_init();

    // Initialize WiFi
    e82_wifi_init();

    // Init input button
    app_btn_init();

    // Init LED driver
    app_led_init();
    app_led_set_pattern(APP_LED_START);

    // Note: no serial CLI (e82_cli of the SGW firmware). UART0 is the RS-485 bus.

    //install RTOS task
    xTaskCreate(app_task, "app_task", 4*1024, NULL, 1, NULL);
}

