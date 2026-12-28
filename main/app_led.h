//-----------------------------------------------------------------------------
/*!
   \file
   \brief LED initialization.
*/
//-----------------------------------------------------------------------------
#ifndef _APP_LED_H_
#define _APP_LED_H_

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -- Defines ------------------------------------------------------------- */
//app_led_task() must be called with this interval. A pattern has 32 bits, one per tick: 32 * 50 ms = 1.6 s
#define APP_LED_TICK_MS             (50u)

//LED patterns (bit set: LED on, bit 0 first)
#define APP_LED_OFF                 (0x00000000u)
#define APP_LED_ON                  (0xFFFFFFFFu) //button held
#define APP_LED_START               (0x33333333u) //100 ms on, 100 ms off: start, button window open
#define APP_LED_ONBOARDING          (0x03030303u) //100 ms on, 300 ms off: access point active
#define APP_LED_WIFI_CONNECTING     (0x00000003u) //1 flash every 1.6 s
#define APP_LED_WIFI_CONNECTED      (0x00000033u) //2 flashes every 1.6 s: WLAN ok, wallbox doesn't answer (yet)
#define APP_LED_WALLBOX_ERROR       (0x00000333u) //3 flashes every 1.6 s: wallbox reports an error (state F)
//wallbox answers: APP_LED_OFF (not charging) or APP_LED_ON (charging), each answer toggles the LED for one tick

/* -- Types --------------------------------------------------------------- */

/* -- Global Variables ---------------------------------------------------- */

/* -- Function Prototypes ------------------------------------------------- */
void app_led_init(void);
void app_led_task(void); //must be called cyclically
void app_led_set_pattern(uint32_t pattern);
void app_led_flash(void); //short flash (one tick), e.g. for each valid answer of the wallbox

void app_led_register_cli(void);

/* -- Implementation ------------------------------------------------------ */



#ifdef __cplusplus
} /* end of extern "C" */
#endif

#endif