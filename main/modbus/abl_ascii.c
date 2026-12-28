//-----------------------------------------------------------------------------
/*!
   \file
   \brief Modbus-ASCII frames of the ABL eMH1 (see abl_ascii.h).
*/
//-----------------------------------------------------------------------------

/* -- Includes ------------------------------------------------------------ */
#include <stdint.h>
#include <stddef.h>
#include "abl_ascii.h"


/* -- Defines ------------------------------------------------------------- */
#define FRAME_BYTES_MAX     (24u) //max. number of bytes in a response (id, fc, count, 8 registers, lrc = 20)


/* -- Implementation ------------------------------------------------------ */

static int hex_nibble(char c)
{
   if ((c >= '0') && (c <= '9')) return c - '0';
   if ((c >= 'A') && (c <= 'F')) return c - ('A' - 10);
   if ((c >= 'a') && (c <= 'f')) return c - ('a' - 10);
   return -1;
}


uint8_t abl_ascii_lrc(const char * hex, size_t len)
{
   uint8_t sum = 0;
   int high = -1;
   for (size_t i = 0; (i < len) && hex[i]; ++i)
   {
      const int n = hex_nibble(hex[i]);
      if (n < 0) continue; //skip non-hex characters (e.g. ':' or '>')
      if (high < 0)
      {
         high = n;
      }
      else
      {
         sum += (uint8_t)((high << 4) | n);
         high = -1;
      }
   }
   return (uint8_t)(0u - sum);
}


//append a byte as two hex digits (upper case)
static char * put_hex8(char * p, uint8_t b)
{
   static const char digits[] = "0123456789ABCDEF";
   *p++ = digits[b >> 4];
   *p++ = digits[b & 0x0F];
   return p;
}


//build ':' + bytes + lrc + CR LF + zero termination
static size_t build(char * buffer, size_t size, const uint8_t * bytes, size_t n)
{
   const size_t len = 1u + 2u * (n + 1u) + 2u;
   if (size < (len + 1u)) return 0;
   uint8_t sum = 0;
   char * p = buffer;
   *p++ = ':';
   for (size_t i = 0; i < n; ++i)
   {
      p = put_hex8(p, bytes[i]);
      sum += bytes[i];
   }
   p = put_hex8(p, (uint8_t)(0u - sum));
   *p++ = '\r';
   *p++ = '\n';
   *p = 0;
   return len;
}


size_t abl_ascii_build_read(char * buffer, size_t size, uint8_t id, uint16_t reg, uint16_t cnt)
{
   const uint8_t bytes[] =
   {
      id, ABL_ASCII_FC_READ,
      (uint8_t)(reg >> 8), (uint8_t)reg,
      (uint8_t)(cnt >> 8), (uint8_t)cnt
   };
   return build(buffer, size, bytes, sizeof(bytes));
}


size_t abl_ascii_build_write(char * buffer, size_t size, uint8_t id, uint16_t reg, uint16_t value)
{
   const uint8_t bytes[] =
   {
      id, ABL_ASCII_FC_WRITE,
      (uint8_t)(reg >> 8), (uint8_t)reg,
      0x00, 0x01,   //quantity of registers
      0x02,         //byte count
      (uint8_t)(value >> 8), (uint8_t)value
   };
   return build(buffer, size, bytes, sizeof(bytes));
}


//decode a response line ('>' or ':' and hex digits) into bytes and check the LRC.
//returns the number of bytes incl. LRC, or an error
static int decode(const char * line, size_t len, uint8_t * bytes, size_t size)
{
   if ((len < 1u) || ((line[0] != '>') && (line[0] != ':'))) return ABL_ASCII_ERR_FORMAT;
   const size_t digits = len - 1u;
   if ((digits & 1u) || ((digits / 2u) > size) || (digits < 2u * 3u)) return ABL_ASCII_ERR_FORMAT; //at least id, fc, lrc
   uint8_t sum = 0;
   for (size_t i = 0; i < digits / 2u; ++i)
   {
      const int h = hex_nibble(line[1u + 2u * i]);
      const int l = hex_nibble(line[2u + 2u * i]);
      if ((h < 0) || (l < 0)) return ABL_ASCII_ERR_FORMAT;
      bytes[i] = (uint8_t)((h << 4) | l);
      sum += bytes[i];
   }
   if (sum != 0) return ABL_ASCII_ERR_LRC;
   return (int)(digits / 2u);
}


//common checks of a decoded response: id, exception, function code
static abl_ascii_result_t check_header(const uint8_t * bytes, int n, uint8_t id, uint8_t fc, uint8_t * exception)
{
   if (bytes[0] != id) return ABL_ASCII_ERR_MISMATCH;
   if (bytes[1] == (uint8_t)(fc | 0x80u)) //exception response: id, fc|0x80, code, lrc
   {
      if (n != 4) return ABL_ASCII_ERR_FORMAT;
      if (exception) *exception = bytes[2];
      return ABL_ASCII_ERR_EXCEPTION;
   }
   if (bytes[1] != fc) return ABL_ASCII_ERR_MISMATCH;
   return ABL_ASCII_OK;
}


abl_ascii_result_t abl_ascii_parse_read(const char * line, size_t len, uint8_t id, uint16_t reg, uint16_t cnt,
                                        uint16_t * regs, uint8_t * exception)
{
   uint8_t bytes[FRAME_BYTES_MAX];
   const int n = decode(line, len, bytes, sizeof(bytes));
   if (n < 0) return (abl_ascii_result_t)n;
   abl_ascii_result_t result = check_header(bytes, n, id, ABL_ASCII_FC_READ, exception);
   if (result != ABL_ASCII_OK) return result;

   //id, fc, byte count, values, lrc
   if (n != (int)(3u + bytes[2] + 1u)) return ABL_ASCII_ERR_FORMAT;
   if ((cnt == 0) || (cnt > ABL_ASCII_READ_MAX) || (bytes[2] != 2u * cnt)) return ABL_ASCII_ERR_MISMATCH;
   if (bytes[3] != (uint8_t)reg) return ABL_ASCII_ERR_MISMATCH; //ABL: first byte is the start register
   for (uint16_t i = 0; i < cnt; ++i)
   {
      regs[i] = (uint16_t)((bytes[3u + 2u * i] << 8) | bytes[4u + 2u * i]);
   }
   return ABL_ASCII_OK;
}


abl_ascii_result_t abl_ascii_parse_write(const char * line, size_t len, uint8_t id, uint16_t reg,
                                         uint8_t * exception)
{
   uint8_t bytes[FRAME_BYTES_MAX];
   const int n = decode(line, len, bytes, sizeof(bytes));
   if (n < 0) return (abl_ascii_result_t)n;
   abl_ascii_result_t result = check_header(bytes, n, id, ABL_ASCII_FC_WRITE, exception);
   if (result != ABL_ASCII_OK) return result;

   //id, fc, register (2), quantity (2), lrc
   if (n != 7) return ABL_ASCII_ERR_FORMAT;
   if ((bytes[2] != (uint8_t)(reg >> 8)) || (bytes[3] != (uint8_t)reg)) return ABL_ASCII_ERR_MISMATCH;
   if ((bytes[4] != 0x00) || (bytes[5] != 0x01)) return ABL_ASCII_ERR_MISMATCH;
   return ABL_ASCII_OK;
}


const char * abl_ascii_result_str(abl_ascii_result_t result)
{
   switch (result)
   {
   case ABL_ASCII_OK:            return "ok";
   case ABL_ASCII_ERR_FORMAT:    return "format";
   case ABL_ASCII_ERR_LRC:       return "lrc";
   case ABL_ASCII_ERR_MISMATCH:  return "mismatch";
   case ABL_ASCII_ERR_EXCEPTION: return "exception";
   }
   return "?";
}
