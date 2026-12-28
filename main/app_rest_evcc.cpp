//-----------------------------------------------------------------------------
/*!
   \file
   \brief REST API of the wallbox (/evcc/..., as chargee).

   Requests to the wallbox are answered deferred: the handler submits a Modbus job and returns without
   reply. The job remembers the id of the mongoose connection. When the job is done (in the Modbus
   task), the connection is looked up by its id under the lock of the mongoose manager, and the reply
   is sent, if the client is still connected.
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


void app_rest_evcc_register(Mongoose::HttpServer * server)
{
    server->addHandler(Mongoose::HttpConnection::_GET_, "/evcc/rdreg", 0u, &_get_evcc_rdreg, nullptr);
}
