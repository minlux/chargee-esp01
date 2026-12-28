//-----------------------------------------------------------------------------
/*!
   \file
   \brief REST API of the wallbox (/evcc/..., as chargee).

   Requests to the wallbox are answered deferred: the handler submits a Modbus job and returns without
   reply. The job remembers the id of the mongoose connection. When the job is done (in the Modbus
   task), the connection is looked up by its id under the lock of the mongoose manager, and the reply
   is sent, if the client is still connected.

   /evcc/status and /evcc/info are answered from the cache of the polling (app_wallbox.c), without
   Modbus access.
*/
//-----------------------------------------------------------------------------

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "mongoose_ooi.h"
#include "cjson_ptr.h"
#include "app_modbus.h"
#include "app_wallbox.h"
#include "app_rest_evcc.h"


/* -- (Module) Global Variables ------------------------------------------- */
extern Mongoose::Manager mgooiManager; //app_task.cpp


/* -- Implementation ------------------------------------------------------ */

//reply with status and a text
static void reply_text(Mongoose::HttpServer::Response * response, unsigned int status, const char * text)
{
    char header[128];
    snprintf(header, sizeof(header),
        MONGOOSE_OOI_HEADER_ACCESS_CONTROL_CORS
        "Content-Type: text/plain\r\n"
        "Content-Length: %u\r\n", (unsigned)strlen(text));
    response->reply(status, header, text, strlen(text));
}


//find the (still open) connection of a deferred request. call with the mongoose manager locked!
static Mongoose::HttpServer::Response * find_response(uint32_t id)
{
    for (struct mg_connection * c = mgooiManager.mgr()->conns; c != nullptr; c = c->next)
    {
        if (c->id == id) return c->is_closing ? nullptr : (Mongoose::HttpServer::Response *)c;
    }
    return nullptr;
}


//submit a job for a deferred reply; replies 503 itself, if the job can't be submitted (job is deleted then)
static bool submit_deferred(app_modbus_job_t * job, Mongoose::HttpServer::Response * response)
{
    job->argId = (uint32_t)response->id;
    if (app_modbus_submit(job)) return true;
    delete job;
    reply_text(response, 503, app_modbus_is_running()
        ? "Modbus busy, try again"
        : "Modbus not active (button window after start-up, or onboarding)");
    return false;
}


//request and response of a job for debugging (as chargee "dbg")
static CjsonObject job_dbg(const app_modbus_job_t * job)
{
    CjsonObject dbg;
    dbg.add("req", job->req);
    dbg.add("res", job->res);
    dbg.add("tries", (int)job->tries);
    return dbg;
}


//reply for a failed job: 500 with the reason as JSON
static void reply_job_error(Mongoose::HttpServer::Response * response, const app_modbus_job_t * job)
{
    CjsonObject json;
    json.add("error", app_modbus_status_str(job->status));
    if (job->status == ABL_ASCII_ERR_EXCEPTION) json.add("exception", (int)job->exception);
    json.add("dbg", job_dbg(job));
    response->reply(500, nullptr, (CjsonPtr&&)json);
}


// --- GET /evcc/rdreg?reg=<register>&cnt=<count> (debug) ---
//reg and cnt decimal (as chargee) or hex with 0x; cnt 1..8 (default 1)
//curl -i "http://<ip>/evcc/rdreg?reg=46&cnt=5"
static void rdreg_done(app_modbus_job_t * job)
{
    mgooiManager.lock();
    Mongoose::HttpServer::Response * const response = find_response(job->argId);
    if (response)
    {
        if (job->status == APP_MODBUS_OK)
        {
            CjsonArray regs;
            char hex[8];
            for (uint16_t i = 0; i < job->cnt; ++i)
            {
                snprintf(hex, sizeof(hex), "%04X", job->regs[i]);
                cJSON_AddItemToArray(regs.ptr(), cJSON_CreateString(hex));
            }
            CjsonObject json;
            json.add("reg", (int)job->reg);
            json.add("cnt", (int)job->cnt);
            json.add("regs", (CjsonArray&&)regs);
            json.add("dbg", job_dbg(job));
            response->replyJson((CjsonPtr&&)json);
        }
        else
        {
            reply_job_error(response, job);
        }
    }
    mgooiManager.unlock();
    delete job;
}

static void _get_evcc_rdreg(void * arg, Mongoose::HttpServer::Request * request,
                            Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    char value[12];
    long reg = -1;
    long cnt = 1;
    if (mg_http_get_var(&request->query, "reg", value, sizeof(value)) > 0) reg = strtol(value, nullptr, 0);
    if (mg_http_get_var(&request->query, "cnt", value, sizeof(value)) > 0) cnt = strtol(value, nullptr, 0);
    if ((reg < 0) || (reg > 0xFFFF) || (cnt < 1) || (cnt > (long)ABL_ASCII_READ_MAX))
    {
        reply_text(response, 400, "reg (0..65535) and cnt (1..8) expected, e.g. ?reg=46&cnt=5");
        return;
    }

    app_modbus_job_t * const job = new app_modbus_job_t();
    job->fc = ABL_ASCII_FC_READ;
    job->reg = (uint16_t)reg;
    job->cnt = (uint16_t)cnt;
    job->done = &rdreg_done;
    submit_deferred(job, response);
}


//reply 503, if there is no Modbus driver (yet); returns true then
static bool reply_if_inactive(Mongoose::HttpServer::Response * response)
{
    if (app_modbus_is_running()) return false;
    reply_text(response, 503, "Modbus not active (button window after start-up, or onboarding)");
    return true;
}


// --- GET /evcc/info ---
//curl -i http://<ip>/evcc/info
static void _get_evcc_info(void * arg, Mongoose::HttpServer::Request * request,
                           Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    if (reply_if_inactive(response)) return;
    app_wallbox_t wallbox;
    app_wallbox_get(&wallbox);
    if (!wallbox.infoValid)
    {
        reply_text(response, 503, "wallbox info not read yet");
        return;
    }
    char firmware[8];
    app_wallbox_firmware(&wallbox, firmware, sizeof(firmware));
    CjsonObject json;
    json.add("wallbox", "ABL eMH1");
    json.add("firmware", firmware);
    json.add("hardware", app_wallbox_hardware(&wallbox));
    if (wallbox.serialValid) json.add("serial", wallbox.serial);
    json.add("device_id", (int)app_wallbox_device_id(&wallbox));
    response->replyJson((CjsonPtr&&)json);
}


// --- GET /evcc/status ---
//from the cache (polling every 5 s); 503 if the values are older than 30 s
//curl -i http://<ip>/evcc/status
static void _get_evcc_status(void * arg, Mongoose::HttpServer::Request * request,
                             Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    if (reply_if_inactive(response)) return;
    app_wallbox_t wallbox;
    app_wallbox_get(&wallbox);
    const uint32_t age = app_wallbox_time_ms() - wallbox.statusMs;
    if (!wallbox.statusValid || (age > APP_WALLBOX_STATUS_MAX_AGE_MS))
    {
        reply_text(response, 503, wallbox.statusValid ? "wallbox doesn't answer" : "wallbox status not read yet");
        return;
    }

    CjsonObject json;
    char state[4];
    snprintf(state, sizeof(state), "%02X", (unsigned)app_wallbox_state(&wallbox));
    json.add("evse_state", state);
    json.add("ev_connected", app_wallbox_ev_connected(&wallbox));
    //duty cycle as set (Icmax, 0x000F): 100 % = charging off. (Ic of 0x002E is limited to Idefault and
    //doesn't show 100 %, see chargee)
    const uint16_t duty = app_wallbox_duty_icmax(&wallbox);
    json.add("duty_cylce", 0.1 * duty); //(sic, as chargee)
    json.add("duty_cycle", 0.1 * duty);
    json.add("amps", app_wallbox_duty_to_amps(duty));
    static const char * const keys[] = { "i1", "i2", "i3" };
    for (unsigned i = 0; i < 3u; ++i)
    {
        const uint16_t current = app_wallbox_current(&wallbox, i);
        if (current >= APP_WALLBOX_CURRENT_NA) json.add(keys[i], nullptr); //phase current meter not available (or state A)
        else json.add(keys[i], 0.1 * current);
    }
    json.add("en1", app_wallbox_en1(&wallbox));
    json.add("en2", app_wallbox_en2(&wallbox));
    json.add("timer", (CjsonObject&&)CjsonObject() //(timer follows in M5)
        .add("state", 0)
        .add("amps", 0)
        .add("start", 0)
        .add("stop", 0)
    );
    json.add("age_ms", (unsigned int)age);

    //for evcc (type: custom)
    const uint8_t evse = app_wallbox_state(&wallbox);
    char status[2] = { 0, 0 };
    switch (evse >> 4)
    {
    case 0xA: status[0] = 'A'; break;
    case 0xB: status[0] = 'B'; break;
    case 0xC: status[0] = 'C'; break;
    case 0xD: status[0] = 'D'; break;
    case 0xE: status[0] = app_wallbox_ev_connected(&wallbox) ? 'B' : 'A'; break; //outlet disabled: not an error
    default:  status[0] = 'F'; break;
    }
    json.add("status", status);
    json.add("enabled", (duty < APP_WALLBOX_DUTY_OFF) && ((evse >> 4) != 0xE));
    json.add("setpoint_amps", app_wallbox_get_setpoint());
    json.add("max_amps", app_wallbox_get_max_amps());
    unsigned power = 0; //estimate: sum of the phase currents x 230 V
    for (unsigned i = 0; i < 3u; ++i)
    {
        const uint16_t current = app_wallbox_current(&wallbox, i);
        if (current < APP_WALLBOX_CURRENT_NA) power += current * APP_WALLBOX_VOLTAGE;
    }
    json.add("power_w", (power + 5u) / 10u);
    response->replyJson((CjsonPtr&&)json);
}


// --- write commands: /evcc/reset, /evcc/enable, /evcc/disable, /evcc/charge, /evcc/wakeup ---
static void write_done(app_modbus_job_t * job)
{
    if (job->status == APP_MODBUS_OK)
    {
        if (job->reg == APP_WALLBOX_REG_ICMAX) app_wallbox_written(app_wallbox_duty_to_amps(job->value));
        app_wallbox_poll_soon(); //show the effect soon in /evcc/status
    }
    mgooiManager.lock();
    Mongoose::HttpServer::Response * const response = find_response(job->argId);
    if (response)
    {
        if (job->status == APP_MODBUS_OK)
        {
            CjsonObject json;
            if (job->reg == APP_WALLBOX_REG_ICMAX)
            {
                json.add("amps", app_wallbox_duty_to_amps(job->value));
                json.add("duty_cycle", 0.1 * job->value);
                json.add("max_amps", app_wallbox_get_max_amps());
            }
            json.add("dbg", job_dbg(job));
            response->replyJson((CjsonPtr&&)json);
        }
        else
        {
            reply_job_error(response, job);
        }
    }
    mgooiManager.unlock();
    delete job;
}

static void submit_write(Mongoose::HttpServer::Response * response, uint16_t reg, uint16_t value, app_modbus_done_t done)
{
    if (reply_if_inactive(response)) return;
    app_modbus_job_t * const job = new app_modbus_job_t();
    job->fc = ABL_ASCII_FC_WRITE;
    job->reg = reg;
    job->value = value;
    job->done = done;
    submit_deferred(job, response);
}

//curl -i http://<ip>/evcc/reset
static void _get_evcc_reset(void * arg, Mongoose::HttpServer::Request * request,
                            Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    ESP_LOGI("EVCC", "reset");
    submit_write(response, APP_WALLBOX_REG_STATE, APP_WALLBOX_STATE_RESET, &write_done);
}

//curl -i http://<ip>/evcc/enable
static void _get_evcc_enable(void * arg, Mongoose::HttpServer::Request * request,
                             Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    ESP_LOGI("EVCC", "enable");
    submit_write(response, APP_WALLBOX_REG_STATE, APP_WALLBOX_STATE_ENABLE, &write_done);
}

//curl -i http://<ip>/evcc/disable
static void _get_evcc_disable(void * arg, Mongoose::HttpServer::Request * request,
                              Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    ESP_LOGI("EVCC", "disable");
    submit_write(response, APP_WALLBOX_REG_STATE, APP_WALLBOX_STATE_DISABLE, &write_done);
}

//amps: 0 = charging off (duty cycle 100 %), 1..5 -> 6 A (minimum of IEC 61851), limited to max_amps.
//(the box itself limits it to Idefault). The reply contains the current written.
//curl -i "http://<ip>/evcc/charge?amps=6"
static void _get_evcc_charge(void * arg, Mongoose::HttpServer::Request * request,
                             Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    char value[12];
    char * end = nullptr;
    long amps = -1;
    if (mg_http_get_var(&request->query, "amps", value, sizeof(value)) > 0)
    {
        amps = strtol(value, &end, 10);
        if ((end == value) || (*end != 0)) amps = -1;
    }
    if (amps < 0)
    {
        reply_text(response, 400, "amps expected, e.g. ?amps=16 (0: charging off)");
        return;
    }
    const unsigned requested = (amps > 1000) ? 1000u : (unsigned)amps;
    app_wallbox_set_setpoint(requested); //(for resume, without the limit: a raised limit applies then)
    const unsigned clamped = app_wallbox_clamp(requested);
    ESP_LOGI("EVCC", "charge %ld A -> %u A", amps, clamped);
    submit_write(response, APP_WALLBOX_REG_ICMAX, app_wallbox_amps_to_duty(clamped), &write_done);
}


//maxcurrent (for evcc): like /evcc/charge, but while paused (/evcc/pause, charge?amps=0) only the setpoint
//is changed, nothing is written: evcc sets the current also while charging is disabled.
//curl -i "http://<ip>/evcc/maxcurrent?amps=10"
static void _get_evcc_maxcurrent(void * arg, Mongoose::HttpServer::Request * request,
                                 Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    char value[12];
    char * end = nullptr;
    long amps = -1;
    if (mg_http_get_var(&request->query, "amps", value, sizeof(value)) > 0)
    {
        amps = strtol(value, &end, 10);
        if ((end == value) || (*end != 0)) amps = -1;
    }
    if (amps < 1)
    {
        reply_text(response, 400, "amps (> 0) expected, e.g. ?amps=16");
        return;
    }
    if (reply_if_inactive(response)) return;
    app_wallbox_set_setpoint((amps > 1000) ? 1000u : (unsigned)amps);
    if (app_wallbox_is_paused())
    {
        ESP_LOGI("EVCC", "maxcurrent %ld A (paused: setpoint only)", amps);
        CjsonObject json;
        json.add("amps", 0);
        json.add("setpoint_amps", app_wallbox_get_setpoint());
        json.add("paused", true);
        response->replyJson((CjsonPtr&&)json);
        return;
    }
    const unsigned clamped = app_wallbox_clamp(app_wallbox_get_setpoint());
    ESP_LOGI("EVCC", "maxcurrent %ld A -> %u A", amps, clamped);
    submit_write(response, APP_WALLBOX_REG_ICMAX, app_wallbox_amps_to_duty(clamped), &write_done);
}


//pause: charging off (Icmax 100 %), the setpoint stays for resume
//curl -i http://<ip>/evcc/pause
static void _get_evcc_pause(void * arg, Mongoose::HttpServer::Request * request,
                            Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    ESP_LOGI("EVCC", "pause");
    submit_write(response, APP_WALLBOX_REG_ICMAX, APP_WALLBOX_DUTY_OFF, &write_done);
}


//resume: charging with the setpoint (last requested current > 0 of /evcc/charge, default 6 A), limited to max_amps
//curl -i http://<ip>/evcc/resume
static void _get_evcc_resume(void * arg, Mongoose::HttpServer::Request * request,
                             Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    const unsigned amps = app_wallbox_clamp(app_wallbox_get_setpoint());
    ESP_LOGI("EVCC", "resume %u A", amps);
    submit_write(response, APP_WALLBOX_REG_ICMAX, app_wallbox_amps_to_duty(amps), &write_done);
}


// --- GET/PUT /evcc/limit ---
//curl -i http://<ip>/evcc/limit
//curl -i -X PUT http://<ip>/evcc/limit -d '{"max_amps":16}'
//curl -i -X PUT http://<ip>/evcc/limit -d '{"max_power_w":11000}'
static void reply_limit(Mongoose::HttpServer::Response * response)
{
    const unsigned amps = app_wallbox_get_max_amps();
    CjsonObject json;
    json.add("max_amps", amps);
    json.add("max_power_w", amps * 3u * APP_WALLBOX_VOLTAGE);
    app_wallbox_t wallbox;
    app_wallbox_get(&wallbox);
    if (wallbox.statusValid)
    {
        //(preliminary, see PLAN.md 6.3: which word of 0x000F is Idefault)
        json.add("box_max_amps", app_wallbox_duty_to_amps(wallbox.limits[1]));
        json.add("box_icmax_amps", app_wallbox_duty_to_amps(app_wallbox_duty_icmax(&wallbox)));
        CjsonArray raw;
        char hex[8];
        for (unsigned i = 0; i < 5u; ++i)
        {
            snprintf(hex, sizeof(hex), "%04X", wallbox.limits[i]);
            cJSON_AddItemToArray(raw.ptr(), cJSON_CreateString(hex));
        }
        json.add("box_limits_raw", (CjsonArray&&)raw);
    }
    response->replyJson((CjsonPtr&&)json);
}

static void _get_evcc_limit(void * arg, Mongoose::HttpServer::Request * request,
                            Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    reply_limit(response);
}

static void _put_evcc_limit(void * arg, Mongoose::HttpServer::Request * request,
                            Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    CjsonPtr body((const char *)request->payload());
    const cJSON * const amps = cJSON_GetObjectItemCaseSensitive(body.json(), "max_amps");
    const cJSON * const power = cJSON_GetObjectItemCaseSensitive(body.json(), "max_power_w");
    if (!cJSON_IsObject(body.json()) || ((amps != nullptr) == (power != nullptr)) ||
        !cJSON_IsNumber(amps ? amps : power))
    {
        reply_text(response, 400, "JSON with either max_amps or max_power_w expected, e.g. {\"max_amps\":16}");
        return;
    }
    double value = (amps ? amps : power)->valuedouble;
    if (power) value /= (3.0 * APP_WALLBOX_VOLTAGE); //11000 W -> 15.9 A -> 16 A
    const long rounded = (long)(value + 0.5);
    if ((value < 0) || !app_wallbox_set_max_amps((rounded < 0) ? 0u : (unsigned)rounded))
    {
        char text[80];
        snprintf(text, sizeof(text), "limit must be %u..%u A (%u..%u W)",
            APP_WALLBOX_AMPS_MIN, APP_WALLBOX_AMPS_MAX,
            APP_WALLBOX_AMPS_MIN * 3u * APP_WALLBOX_VOLTAGE, APP_WALLBOX_AMPS_MAX * 3u * APP_WALLBOX_VOLTAGE);
        reply_text(response, 400, text);
        return;
    }
    reply_limit(response);
}

//wakeup (as chargee): disable outlet (E0), 3 s later back to A1. The wait is a timer of mongoose,
//so neither the Modbus task nor the http server is blocked. Reply after the 2nd write.
//curl -i http://<ip>/evcc/wakeup
#define WAKEUP_DELAY_MS     (3000u)
static void wakeup_step2(void * arg) //in the mongoose task (manager locked)
{
    app_modbus_job_t * const job = (app_modbus_job_t *)arg;
    job->value = APP_WALLBOX_STATE_ENABLE;
    job->done = &write_done;
    if (!app_modbus_submit(job))
    {
        Mongoose::HttpServer::Response * const response = find_response(job->argId);
        if (response) reply_text(response, 503, "Modbus busy, try again");
        delete job;
    }
}

static void wakeup_done1(app_modbus_job_t * job) //in the Modbus task
{
    if (job->status != APP_MODBUS_OK)
    {
        write_done(job); //error reply, deletes the job
        return;
    }
    mgooiManager.lock();
    if (mgooiManager.setOneshotTimer(WAKEUP_DELAY_MS, &wakeup_step2, job) != 0)
    {
        Mongoose::HttpServer::Response * const response = find_response(job->argId);
        if (response) reply_text(response, 500, "out of memory");
        delete job;
    }
    mgooiManager.unlock();
}

static void _get_evcc_wakeup(void * arg, Mongoose::HttpServer::Request * request,
                             Mongoose::HttpServer::Response * response, const Mongoose::HttpServer::Route * route)
{
    ESP_LOGI("EVCC", "wakeup");
    submit_write(response, APP_WALLBOX_REG_STATE, APP_WALLBOX_STATE_DISABLE, &wakeup_done1);
}


void app_rest_evcc_register(Mongoose::HttpServer * server)
{
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/info", 0u, &_get_evcc_info, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/status", 0u, &_get_evcc_status, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/reset", 0u, &_get_evcc_reset, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/enable", 0u, &_get_evcc_enable, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/disable", 0u, &_get_evcc_disable, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/charge", 0u, &_get_evcc_charge, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/wakeup", 0u, &_get_evcc_wakeup, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/maxcurrent", 0u, &_get_evcc_maxcurrent, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/pause", 0u, &_get_evcc_pause, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/resume", 0u, &_get_evcc_resume, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/limit", 0u, &_get_evcc_limit, nullptr);
    server->addHandler(Mongoose::HttpConnection::_PUT_, "/evcc/limit", 0u, &_put_evcc_limit, nullptr);
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/rdreg", 0u, &_get_evcc_rdreg, nullptr);
}
