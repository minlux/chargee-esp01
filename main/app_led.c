// Copyright 2018-2025 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gpio.h"
#include "app_led.h"



static volatile uint32_t pattern;
static volatile uint32_t flash; //one-shot flash, number of ticks the pattern is inverted
static uint32_t cnt;


void app_led_init(void)
{
    //configure GPIO 2 as output (LED is active low)
    gpio_config_t config = { 0 };
    config.mode = GPIO_MODE_OUTPUT;
    config.pin_bit_mask = (1uL << 2);
    gpio_config(&config);
    gpio_set_level(GPIO_NUM_2, 1); //off
}

//called every APP_LED_TICK_MS: one bit of the pattern per tick, bit 0 first
void app_led_task(void)
{
    uint32_t on = (pattern >> (cnt++ & 31u)) & 1u;
    if (flash)
    {
        --flash;
        on ^= 1u; //inverts the pattern for one tick: a flash when off, a short "off" when on (charging)
    }
    gpio_set_level(GPIO_NUM_2, !on); //active low
}

void app_led_set_pattern(uint32_t p)
{
    if (p != pattern) cnt = 0; //start new pattern from its beginning
    pattern = p;
}

void app_led_flash(void)
{
    flash = 1u; //one tick
}
