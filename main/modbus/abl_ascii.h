//-----------------------------------------------------------------------------
/*!
   \file
   \brief Modbus-ASCII frames of the ABL eMH1 (EVCC2/3): build requests, check and decode responses.

   No SDK dependency (also built and tested on the host, see test/).

   Request:  ':' <id> <fc> <data...> <lrc> CR LF, all bytes as two hex digits
   Response: '>' <id> <fc> <data...> <lrc> CR LF ('>' instead of ':', as the ABL does; ':' is accepted too)
   LRC: two's complement of the sum of all bytes; the sum over all bytes incl. LRC is 0.

   Supported (ABL "API subset for external applications", 05 0015 20 Rev. B):
   - 0x03 read holding registers: the ABL puts the (low byte of the) start register into the high byte
     of the first register value, e.g. read 0x002E -> 0x2EA1 ... This is checked.
   - 0x10 write multiple registers (always one register here)
   - exception response: fc | 0x80, one byte exception code
   Device-ID: 1 (default of the wallbox).
*/
//-----------------------------------------------------------------------------
#ifndef _ABL_ASCII_H_
#define _ABL_ASCII_H_

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -- Defines ------------------------------------------------------------- */
#define ABL_ASCII_ID_DEFAULT        (1u)
#define ABL_ASCII_FC_READ           (0x03u)
#define ABL_ASCII_FC_WRITE          (0x10u)
#define ABL_ASCII_READ_MAX          (8u)    //max. number of registers per read (0x0050: 8 registers)
#define ABL_ASCII_REQUEST_MAX       (24u)   //max. length of a request incl. CR LF (write: 21 + 2)
#define ABL_ASCII_RESPONSE_MAX      (48u)   //max. length of a response incl. CR LF (read 8: 1 + 6 + 32 + 2 + 2 = 43)

/* -- Types --------------------------------------------------------------- */
typedef enum
{
   ABL_ASCII_OK = 0,
   ABL_ASCII_ERR_FORMAT = -1,     //no valid frame (start character, hex digits, length)
   ABL_ASCII_ERR_LRC = -2,        //checksum wrong
   ABL_ASCII_ERR_MISMATCH = -3,   //valid frame, but not the answer to the request (id, function, register, count)
   ABL_ASCII_ERR_EXCEPTION = -4,  //exception response of the wallbox (see exception code)
} abl_ascii_result_t;

/* -- Global Variables ---------------------------------------------------- */

/* -- Function Prototypes ------------------------------------------------- */

//LRC of a hex string: pairs of hex digits are bytes, other characters are skipped; at most len characters.
//returns the LRC, i.e. the value that makes the sum 0 (so the LRC of a complete frame incl. LRC is 0)
uint8_t abl_ascii_lrc(const char * hex, size_t len);

//build a request (zero terminated, with CR LF). returns the length (without zero termination), 0 if the buffer is too small
size_t abl_ascii_build_read(char * buffer, size_t size, uint8_t id, uint16_t reg, uint16_t cnt);
size_t abl_ascii_build_write(char * buffer, size_t size, uint8_t id, uint16_t reg, uint16_t value);

//check the response to a read request (line without CR LF) and decode the register values into regs[cnt].
//on ABL_ASCII_ERR_EXCEPTION, *exception (if given) is the exception code
abl_ascii_result_t abl_ascii_parse_read(const char * line, size_t len, uint8_t id, uint16_t reg, uint16_t cnt,
                                        uint16_t * regs, uint8_t * exception);

//check the response to a write request (line without CR LF)
abl_ascii_result_t abl_ascii_parse_write(const char * line, size_t len, uint8_t id, uint16_t reg,
                                         uint8_t * exception);

const char * abl_ascii_result_str(abl_ascii_result_t result);


/* -- Implementation ------------------------------------------------------ */



#ifdef __cplusplus
} /* end of extern "C" */
#endif

#endif
