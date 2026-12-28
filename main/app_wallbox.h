//-----------------------------------------------------------------------------
/*!
   \file
   \brief Wallbox (ABL eMH1): cyclic polling and cache of the wallbox values.

   Every APP_WALLBOX_POLL_MS: 0x002E (state, flags, duty cycle Ic, phase currents) and 0x000F
   (current limits). Once after the start (repeated until it succeeded): 0x0001 (firmware,
   hardware) and 0x0050 (serial number).

   The cache is written by the Modbus task and read by others (copy under a critical section).

   Limit (max_amps, NVS, default 16 A = 11 kW): every write of Icmax (0x0014) is limited to it
   (app_wallbox_clamp()). The target is the current last written (or max_amps, as long as nothing
   was written since the start). If the wallbox reports a higher Icmax than the target (e.g. after
   a power cycle of the box, or after the limit was lowered), the polling writes the target again.
   A box that limits Icmax itself (below the target) causes no rewrite.
*/
//-----------------------------------------------------------------------------
#ifndef _APP_WALLBOX_H_
#define _APP_WALLBOX_H_

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -- Defines ------------------------------------------------------------- */
#define APP_WALLBOX_POLL_MS         (5000u)
#define APP_WALLBOX_FAIL_ROUNDS     (3u)        //rounds without valid answer until "not responding"
#define APP_WALLBOX_STATUS_MAX_AGE_MS (30000u)  //older status values are not reported (503)
#define APP_WALLBOX_CURRENT_NA      (0x03E8u)   //phase current not available (0.1 A units)
#define APP_WALLBOX_DUTY_OFF        (1000u)     //duty cycle 100.0 %: no current allowed

//write values of register 0x0005
#define APP_WALLBOX_STATE_RESET     (0x5A5Au)
#define APP_WALLBOX_STATE_DISABLE   (0xE0E0u)   //jump to state E0 (outlet disabled)
#define APP_WALLBOX_STATE_ENABLE    (0xA1A1u)   //jump to state A1

#define APP_WALLBOX_AMPS_MIN        (6u)        //IEC 61851
#define APP_WALLBOX_AMPS_MAX        (32u)       //max. limit (22 kW box)
#define APP_WALLBOX_AMPS_DEFAULT    (16u)       //default limit: 11 kW
#define APP_WALLBOX_VOLTAGE         (230u)      //for the conversion power <-> current, 3 phases

#define APP_WALLBOX_REG_STATE       (0x0005u)
#define APP_WALLBOX_REG_ICMAX       (0x0014u)

/* -- Types --------------------------------------------------------------- */
typedef enum
{
    APP_WALLBOX_NOT_RESPONDING = 0, //(yet) no valid answer, or APP_WALLBOX_FAIL_ROUNDS rounds without
    APP_WALLBOX_IDLE,               //answers, not charging (incl. E0 = outlet disabled)
    APP_WALLBOX_CHARGING,           //state C
    APP_WALLBOX_ERROR,              //state F
} app_wallbox_summary_t;

typedef struct
{
    //0x0001: firmware, hardware (valid once read)
    bool infoValid;
    uint16_t info[2];

    //0x0050: serial number (ASCII, trimmed)
    bool serialValid;
    char serial[17];

    //0x002E and 0x000F (both read in the same round; statusMs: time of the last valid round)
    bool statusValid;
    uint32_t statusMs;
    uint16_t status[5];             //raw 0x002E .. 0x0032
    uint16_t limits[5];             //raw 0x000F .. 0x0013
} app_wallbox_t;

/* -- Global Variables ---------------------------------------------------- */

/* -- Function Prototypes ------------------------------------------------- */
void app_wallbox_init(void);        //load the limit from the NVS
void app_wallbox_poll(void);        //call cyclically (e.g. every 100 ms), polls when the Modbus driver runs
void app_wallbox_poll_soon(void);   //next polling round as soon as possible (e.g. after a write)
void app_wallbox_get(app_wallbox_t * wallbox); //copy of the cache
app_wallbox_summary_t app_wallbox_summary(void);
uint32_t app_wallbox_time_ms(void);

//limit and setpoint
unsigned app_wallbox_get_max_amps(void);
bool app_wallbox_set_max_amps(unsigned amps); //APP_WALLBOX_AMPS_MIN..APP_WALLBOX_AMPS_MAX, stored in the NVS
unsigned app_wallbox_clamp(unsigned amps);    //0 stays 0 (off), else APP_WALLBOX_AMPS_MIN..max_amps
void app_wallbox_written(unsigned amps);      //Icmax was written (0: off): the new target of the correction
void app_wallbox_set_setpoint(unsigned amps); //requested current > 0 (/evcc/charge), not limited (6..32 A)
unsigned app_wallbox_get_setpoint(void);      //for resume (limited when written), default APP_WALLBOX_AMPS_MIN
bool app_wallbox_is_paused(void);             //charging off: last written 0 (pause), or nothing written and the box reports off

//decoding of the raw values
static inline uint8_t app_wallbox_state(const app_wallbox_t * w) { return (uint8_t)w->status[0]; } //e.g. 0xA1, 0xC2
static inline bool app_wallbox_ev_connected(const app_wallbox_t * w) { return (w->status[1] >> 15) & 1u; } //UCP <= 10 V (not valid in Ex, Fx)
static inline bool app_wallbox_duty_reduced(const app_wallbox_t * w) { return (w->status[1] >> 14) & 1u; } //due to BC3..BC6
static inline bool app_wallbox_en2(const app_wallbox_t * w) { return (w->status[1] >> 13) & 1u; }
static inline bool app_wallbox_en1(const app_wallbox_t * w) { return (w->status[1] >> 12) & 1u; }
static inline uint16_t app_wallbox_duty_ic(const app_wallbox_t * w) { return w->status[1] & 0x0FFFu; } //[0.1 %], Ic (max. 26.7 % with 16 A Idefault)
static inline uint16_t app_wallbox_current(const app_wallbox_t * w, unsigned phase) { return w->status[2u + phase]; } //[0.1 A] of Ict1..3, APP_WALLBOX_CURRENT_NA
static inline uint16_t app_wallbox_duty_icmax(const app_wallbox_t * w) { return w->limits[3]; } //[0.1 %], Icmax as set (as chargee: 4th register of 0x000F)

//conversion duty cycle [0.1 %] <-> current [A] (IEC 61851, 6..51 A: I = duty * 0.6)
uint16_t app_wallbox_amps_to_duty(unsigned amps); //0: APP_WALLBOX_DUTY_OFF
unsigned app_wallbox_duty_to_amps(uint16_t duty); //APP_WALLBOX_DUTY_OFF (or more): 0

//firmware "M.m", hardware (pcba) and serial number from the info registers
void app_wallbox_firmware(const app_wallbox_t * w, char * buffer, unsigned size);
const char * app_wallbox_hardware(const app_wallbox_t * w);
static inline unsigned app_wallbox_device_id(const app_wallbox_t * w) { return w->info[0] & 0x3Fu; }


/* -- Implementation ------------------------------------------------------ */



#ifdef __cplusplus
} /* end of extern "C" */
#endif

#endif
