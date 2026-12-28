//-----------------------------------------------------------------------------
/*!
   \file
   \brief Wallbox (ABL eMH1): cyclic polling and cache (see app_wallbox.h).
*/
//-----------------------------------------------------------------------------

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs.h"
#include "e82_nvs.h"
#include "app_modbus.h"
#include "app_wallbox.h"


/* -- Types --------------------------------------------------------------- */
enum { JOB_STATUS, JOB_LIMITS, JOB_INFO, JOB_SERIAL, JOB_CORRECT, JOB_COUNT };

#define NVS_KEY_MAX_AMPS    "max_amps"  //u8


/* -- (Module) Global Variables ------------------------------------------- */
static const char * const TAG = "WALLBOX";
static app_modbus_job_t jobs[JOB_COUNT];
static volatile unsigned pending;       //jobs of the current round, not yet done
static bool roundStatusOk;              //0x002E of the current round was read
static uint16_t roundStatus[5];
static uint32_t lastRoundMs;
static bool started;
static volatile bool soon;
static unsigned failRounds;             //rounds without valid status in a row
static bool everOk;
static app_wallbox_t cache;
static volatile unsigned maxAmps = APP_WALLBOX_AMPS_DEFAULT;
static volatile unsigned setpointAmps = APP_WALLBOX_AMPS_MIN;
static volatile int targetAmps = -1;    //last written current (0: off); -1: nothing written since the start
static volatile bool correcting;        //JOB_CORRECT submitted, not done yet


/* -- Implementation ------------------------------------------------------ */
static void correct(uint16_t icmax);


uint32_t app_wallbox_time_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_RATE_MS);
}


//called in the Modbus task
static void job_done(app_modbus_job_t * job)
{
    const bool ok = (job->status == APP_MODBUS_OK);
    const unsigned which = (unsigned)job->argId;
    switch (which)
    {
    case JOB_STATUS:
        roundStatusOk = ok;
        if (ok) memcpy(roundStatus, job->regs, sizeof(roundStatus));
        break;

    case JOB_LIMITS: //last job of the status round (submitted after JOB_STATUS): update cache
    {
        const bool roundOk = roundStatusOk && ok;
        portENTER_CRITICAL();
        if (roundOk)
        {
            memcpy(cache.status, roundStatus, sizeof(cache.status));
            memcpy(cache.limits, job->regs, sizeof(cache.limits));
            cache.statusValid = true;
            cache.statusMs = app_wallbox_time_ms();
        }
        portEXIT_CRITICAL();
        if (roundOk) correct(job->regs[3]); //(Icmax as set, 4th register of 0x000F)
        if (roundOk)
        {
            if (!everOk || (failRounds >= APP_WALLBOX_FAIL_ROUNDS))
            {
                ESP_LOGI(TAG, "wallbox answers (state %02X)", (unsigned)(roundStatus[0] & 0xFFu));
            }
            everOk = true;
            failRounds = 0;
        }
        else
        {
            ++failRounds;
            if (everOk && (failRounds == APP_WALLBOX_FAIL_ROUNDS))
            {
                ESP_LOGW(TAG, "wallbox doesn't answer (%u rounds)", failRounds);
            }
        }
        break;
    }

    case JOB_INFO:
        if (ok)
        {
            portENTER_CRITICAL();
            memcpy(cache.info, job->regs, sizeof(cache.info));
            cache.infoValid = true;
            portEXIT_CRITICAL();
            char firmware[8];
            app_wallbox_firmware(&cache, firmware, sizeof(firmware));
            ESP_LOGI(TAG, "firmware %s, hardware %s, device-id %u", firmware, app_wallbox_hardware(&cache),
                app_wallbox_device_id(&cache));
        }
        break;

    case JOB_SERIAL:
        if (ok)
        {
            //ASCII: low byte of the 1st register (high byte is the register number), then 2 per register
            char serial[sizeof(cache.serial)];
            unsigned n = 0;
            for (unsigned i = 1; i < 2u * 8u; ++i)
            {
                const char c = (char)((i & 1u) ? job->regs[i / 2u] : (job->regs[i / 2u] >> 8));
                if ((c > ' ') && (c < 0x7F) && (n + 1u < sizeof(serial))) serial[n++] = c;
            }
            serial[n] = 0;
            portENTER_CRITICAL();
            memcpy(cache.serial, serial, sizeof(cache.serial));
            cache.serialValid = true;
            portEXIT_CRITICAL();
            ESP_LOGI(TAG, "serial number %s", serial);
        }
        break;

    case JOB_CORRECT:
        correcting = false;
        if (ok)
        {
            app_wallbox_poll_soon(); //check the result
        }
        else
        {
            ESP_LOGW(TAG, "correction of Icmax failed (%s)", app_modbus_status_str(job->status));
        }
        return; //(not part of a polling round, not counted in pending)
    }

    portENTER_CRITICAL();
    if (pending) --pending;
    portEXIT_CRITICAL();
}


static void submit(unsigned which, uint16_t reg, uint16_t cnt)
{
    app_modbus_job_t * const job = &jobs[which];
    memset(job, 0, sizeof(*job));
    job->fc = ABL_ASCII_FC_READ;
    job->reg = reg;
    job->cnt = cnt;
    job->done = &job_done;
    job->argId = which;
    portENTER_CRITICAL();
    ++pending;
    portEXIT_CRITICAL();
    if (!app_modbus_submit(job))
    {
        portENTER_CRITICAL();
        --pending;
        portEXIT_CRITICAL();
        if (which == JOB_STATUS) roundStatusOk = false;
        if (which == JOB_LIMITS) ++failRounds; //(queue full: counts as a failed round)
    }
}


void app_wallbox_poll(void)
{
    if (!app_modbus_is_running()) return;
    if (pending) return; //previous round not done yet

    const uint32_t now = app_wallbox_time_ms();
    if (started && !soon && ((now - lastRoundMs) < APP_WALLBOX_POLL_MS)) return;
    started = true;
    soon = false;
    lastRoundMs = now;

    //(order matters: JOB_LIMITS completes the round, after JOB_STATUS)
    if (!cache.infoValid) submit(JOB_INFO, 0x0001u, 2u);
    if (!cache.serialValid) submit(JOB_SERIAL, 0x0050u, 8u);
    roundStatusOk = false;
    submit(JOB_STATUS, 0x002Eu, 5u);
    submit(JOB_LIMITS, 0x000Fu, 5u);
}


//the wallbox allows more than the target (e.g. after its power cycle, or a lowered limit): write the target again
static void correct(uint16_t icmax)
{
    const unsigned reported = app_wallbox_duty_to_amps(icmax); //(0: off)
    const int target = targetAmps;
    const unsigned want = (target < 0) ? maxAmps : app_wallbox_clamp((unsigned)target);
    if ((reported <= want) || correcting) return;

    ESP_LOGW(TAG, "wallbox allows %u A, more than %u A%s: write %u A", reported, want,
        (target < 0) ? " (limit)" : "", want);
    app_modbus_job_t * const job = &jobs[JOB_CORRECT];
    memset(job, 0, sizeof(*job));
    job->fc = ABL_ASCII_FC_WRITE;
    job->reg = APP_WALLBOX_REG_ICMAX;
    job->value = app_wallbox_amps_to_duty(want);
    job->done = &job_done;
    job->argId = JOB_CORRECT;
    correcting = true;
    if (!app_modbus_submit(job)) correcting = false; //(next round tries again)
}


void app_wallbox_init(void)
{
    uint8_t amps = 0;
    if ((nvs_get_u8(e82nvs, NVS_KEY_MAX_AMPS, &amps) == ESP_OK) &&
        (amps >= APP_WALLBOX_AMPS_MIN) && (amps <= APP_WALLBOX_AMPS_MAX))
    {
        maxAmps = amps;
    }
    ESP_LOGI(TAG, "limit %u A (%u W)", maxAmps, maxAmps * 3u * APP_WALLBOX_VOLTAGE);
}


unsigned app_wallbox_get_max_amps(void)
{
    return maxAmps;
}


bool app_wallbox_set_max_amps(unsigned amps)
{
    if ((amps < APP_WALLBOX_AMPS_MIN) || (amps > APP_WALLBOX_AMPS_MAX)) return false;
    if (amps != maxAmps)
    {
        if ((nvs_set_u8(e82nvs, NVS_KEY_MAX_AMPS, (uint8_t)amps) != ESP_OK) || (nvs_commit(e82nvs) != ESP_OK))
        {
            ESP_LOGE(TAG, "storing the limit failed");
            return false;
        }
        ESP_LOGI(TAG, "limit %u A -> %u A", maxAmps, amps);
        maxAmps = amps;
    }
    app_wallbox_poll_soon(); //a lower limit is written by the correction in the polling
    return true;
}


unsigned app_wallbox_clamp(unsigned amps)
{
    if (amps == 0) return 0;
    if (amps < APP_WALLBOX_AMPS_MIN) amps = APP_WALLBOX_AMPS_MIN;
    if (amps > maxAmps) amps = maxAmps;
    return amps;
}


void app_wallbox_written(unsigned amps)
{
    targetAmps = (int)amps;
}


void app_wallbox_set_setpoint(unsigned amps)
{
    if (amps == 0) return;
    if (amps < APP_WALLBOX_AMPS_MIN) amps = APP_WALLBOX_AMPS_MIN;
    if (amps > APP_WALLBOX_AMPS_MAX) amps = APP_WALLBOX_AMPS_MAX;
    setpointAmps = amps;
}


unsigned app_wallbox_get_setpoint(void)
{
    return setpointAmps;
}


bool app_wallbox_is_paused(void)
{
    const int target = targetAmps;
    if (target >= 0) return (target == 0);
    portENTER_CRITICAL();
    const bool off = cache.statusValid && (cache.limits[3] >= APP_WALLBOX_DUTY_OFF);
    portEXIT_CRITICAL();
    return off;
}


void app_wallbox_poll_soon(void)
{
    soon = true;
}


void app_wallbox_get(app_wallbox_t * wallbox)
{
    portENTER_CRITICAL();
    memcpy(wallbox, &cache, sizeof(*wallbox));
    portEXIT_CRITICAL();
}


app_wallbox_summary_t app_wallbox_summary(void)
{
    if (!everOk || (failRounds >= APP_WALLBOX_FAIL_ROUNDS)) return APP_WALLBOX_NOT_RESPONDING;
    portENTER_CRITICAL();
    const uint8_t state = (uint8_t)cache.status[0];
    portEXIT_CRITICAL();
    switch (state >> 4)
    {
    case 0xC: return APP_WALLBOX_CHARGING;
    case 0xF: return APP_WALLBOX_ERROR;
    default:  return APP_WALLBOX_IDLE;
    }
}


uint16_t app_wallbox_amps_to_duty(unsigned amps)
{
    if (amps == 0) return APP_WALLBOX_DUTY_OFF;
    const unsigned duty = (amps * 1000u + 30u) / 60u; //round(amps / 0.06)
    return (uint16_t)((duty > APP_WALLBOX_DUTY_OFF) ? APP_WALLBOX_DUTY_OFF : duty);
}


unsigned app_wallbox_duty_to_amps(uint16_t duty)
{
    if (duty >= APP_WALLBOX_DUTY_OFF) return 0;
    return (duty * 6u + 50u) / 100u; //round(duty * 0.06)
}


void app_wallbox_firmware(const app_wallbox_t * w, char * buffer, unsigned size)
{
    snprintf(buffer, size, "%u.%u", (unsigned)(w->info[1] >> 12), (unsigned)((w->info[1] >> 8) & 0x0Fu));
}


const char * app_wallbox_hardware(const app_wallbox_t * w)
{
    static const char * const hardware[] = { "141215", "160307", "170725", "undef" };
    return hardware[(w->info[0] >> 6) & 3u];
}
