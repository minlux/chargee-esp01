//-----------------------------------------------------------------------------
/*!
   \file
   \brief REST API of the wallbox (/evcc/..., as chargee).
*/
//-----------------------------------------------------------------------------
#ifndef _APP_REST_EVCC_H_
#define _APP_REST_EVCC_H_

/* -- Includes ------------------------------------------------------------ */
#include "mongoose_ooi.h"

/* -- Function Prototypes ------------------------------------------------- */
void app_rest_evcc_register(Mongoose::HttpServer * server);

#endif
