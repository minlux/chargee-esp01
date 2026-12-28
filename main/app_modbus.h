//-----------------------------------------------------------------------------
/*!
   \file
   \brief Modbus-ASCII master on UART0 (RS-485, 38400 8E1, DE on GPIO0) for the ABL eMH1.

   Requests are jobs, processed one after the other by an own task (queue). The submitter keeps the
   job until its done callback was called. The callback runs in the Modbus task: to access mongoose
   (e.g. reply to a deferred HTTP request), it must lock the mongoose manager.

   Each job is tried up to APP_MODBUS_TRIES times (the wallbox often doesn't answer the first request
   after a pause), with a timeout of APP_MODBUS_TIMEOUT_MS per try.

   app_modbus_start() is called after the button window: GPIO0 becomes the DE output (LOW = receive),
   GPIO1 is switched back to UART0 TX.
*/
//-----------------------------------------------------------------------------
#ifndef _APP_MODBUS_H_
#define _APP_MODBUS_H_

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <stdbool.h>
#include "modbus/abl_ascii.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -- Defines ------------------------------------------------------------- */
#define APP_MODBUS_BAUDRATE         (38400u)
#define APP_MODBUS_TIMEOUT_MS       (1000u)   //per try (as chargee)
#define APP_MODBUS_TRIES            (2u)
#define APP_MODBUS_QUEUE_LEN        (8u)

//status of a job: APP_MODBUS_OK, one of abl_ascii_result_t (< 0) or:
#define APP_MODBUS_OK               (0)
#define APP_MODBUS_ERR_TIMEOUT      (-10)     //no (complete) answer within the timeout

/* -- Types --------------------------------------------------------------- */
typedef struct app_modbus_job app_modbus_job_t;
typedef void (*app_modbus_done_t)(app_modbus_job_t * job);

struct app_modbus_job
{
    //input
    uint8_t fc;                 //ABL_ASCII_FC_READ or ABL_ASCII_FC_WRITE
    uint16_t reg;
    uint16_t cnt;               //read: number of registers (1 .. ABL_ASCII_READ_MAX)
    uint16_t value;             //write: value
    app_modbus_done_t done;     //called in the Modbus task, when the job is finished (mandatory)
    void * arg;                 //for the submitter
    uint32_t argId;             //for the submitter (e.g. the id of a mongoose connection)

    //output
    int status;                 //APP_MODBUS_OK, abl_ascii_result_t or APP_MODBUS_ERR_TIMEOUT (of the last try)
    uint8_t exception;          //exception code, if status is ABL_ASCII_ERR_EXCEPTION
    uint8_t tries;              //number of tries made
    uint16_t regs[ABL_ASCII_READ_MAX]; //read: register values
    char req[ABL_ASCII_REQUEST_MAX + 1];   //last request, without CR LF (debug)
    char res[ABL_ASCII_RESPONSE_MAX + 1];  //last response (or what was received), without CR LF (debug)
};

typedef struct
{
    uint32_t jobs;              //submitted jobs
    uint32_t requests;          //sent requests (tries)
    uint32_t ok;                //valid answers
    uint32_t timeout;
    uint32_t lrcError;
    uint32_t formatError;       //invalid frame, or not the answer to the request (mismatch)
    uint32_t exception;
    uint32_t lastOkMs;          //time of the last valid answer (0: none yet)
} app_modbus_stats_t;

/* -- Global Variables ---------------------------------------------------- */

/* -- Function Prototypes ------------------------------------------------- */
bool app_modbus_start(void);    //take over GPIO0 (DE) and GPIO1 (TX), configure UART0, start the task
bool app_modbus_is_running(void);
bool app_modbus_submit(app_modbus_job_t * job); //false: not running or queue full (done is not called then)
const app_modbus_stats_t * app_modbus_get_stats(void);
const char * app_modbus_status_str(int status);


/* -- Implementation ------------------------------------------------------ */



#ifdef __cplusplus
} /* end of extern "C" */
#endif

#endif
