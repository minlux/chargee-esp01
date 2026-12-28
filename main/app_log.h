//-----------------------------------------------------------------------------
/*!
   \file
   \brief Log into a ring buffer (instead of UART0, which is the RS-485 bus).

   app_log_init() redirects the ESP log (esp_log_set_putchar) into a ring buffer of complete lines.
   Readers (e.g. the /log-stream SSE connection) keep their own read position and fetch line by line
   with app_log_read(). A new reader starts with app_log_oldest() and gets the buffered lines first
   (start-up messages), then the new ones. On overflow the oldest lines are overwritten; a reader that
   falls behind continues with the oldest complete line that is still in the buffer.

   Thread safety: the ESP log calls the putchar function under its own lock (one message at a time).
   The ring buffer itself is protected by a critical section, so readers may run in another task.
*/
//-----------------------------------------------------------------------------
#ifndef _APP_LOG_H_
#define _APP_LOG_H_

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -- Defines ------------------------------------------------------------- */
#define APP_LOG_RING_SIZE       (2048u)  //bytes in the ring buffer (lines incl. '\n')
#define APP_LOG_LINE_MAX        (160u)   //max. length of one line (longer lines are split)

/* -- Types --------------------------------------------------------------- */

/* -- Global Variables ---------------------------------------------------- */

/* -- Function Prototypes ------------------------------------------------- */
void app_log_init(void); //redirect the ESP log into the ring buffer; call as early as possible

//read position of the oldest complete line in the buffer (start position for a new reader)
uint32_t app_log_oldest(void);

//copy the next line from position *pos into buffer (zero terminated, without '\n') and advance *pos.
//returns the length of the line, or -1 if there is no new line. size should be >= APP_LOG_LINE_MAX
int app_log_read(uint32_t * pos, char * buffer, size_t size);


/* -- Implementation ------------------------------------------------------ */



#ifdef __cplusplus
} /* end of extern "C" */
#endif

#endif
