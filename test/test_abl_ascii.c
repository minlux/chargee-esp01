//-----------------------------------------------------------------------------
/*!
   \file
   \brief Host tests for abl_ascii (Modbus-ASCII frames of the ABL eMH1).

   Frames from chargee/doc/abl_emh1_modbus_knowhow.txt, chargee/doc/abm_modbus.txt and the ABL
   interface description (Schnittstellenbeschreibung_Modbus-ASCII.pdf, 05 0015 20 Rev. B).
*/
//-----------------------------------------------------------------------------
#include <stdio.h>
#include <string.h>
#include "abl_ascii.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { ++failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define ID ABL_ASCII_ID_DEFAULT


static void check_read_request(uint16_t reg, uint16_t cnt, const char * expected)
{
    char buffer[ABL_ASCII_REQUEST_MAX + 1];
    const size_t len = abl_ascii_build_read(buffer, sizeof(buffer), ID, reg, cnt);
    CHECK(len == strlen(expected));
    CHECK(strcmp(buffer, expected) == 0);
    if (strcmp(buffer, expected) != 0) printf("  got %s  expected %s\n", buffer, expected);
}

static void check_write_request(uint16_t reg, uint16_t value, const char * expected)
{
    char buffer[ABL_ASCII_REQUEST_MAX + 1];
    const size_t len = abl_ascii_build_write(buffer, sizeof(buffer), ID, reg, value);
    CHECK(len == strlen(expected));
    CHECK(strcmp(buffer, expected) == 0);
    if (strcmp(buffer, expected) != 0) printf("  got %s  expected %s\n", buffer, expected);
}

static abl_ascii_result_t read_response(const char * line, uint16_t reg, uint16_t cnt, uint16_t * regs)
{
    uint8_t exception = 0;
    return abl_ascii_parse_read(line, strlen(line), ID, reg, cnt, regs, &exception);
}


static void test_lrc(void)
{
    //from the knowhow file: ":010300010002" + F9
    CHECK(abl_ascii_lrc("010300010002", 12) == 0xF9);
    CHECK(abl_ascii_lrc(":010300010002F9", 15) == 0x00); //complete frame sums up to 0
    CHECK(abl_ascii_lrc("0103002E0005", 12) == 0xC9);
    CHECK(abl_ascii_lrc("0103000f0005", 12) == 0xE8); //lower case
}


static void test_requests(void)
{
    check_read_request(0x0001, 2, ":010300010002F9\r\n"); //firmware
    check_read_request(0x0003, 1, ":010300030001F8\r\n"); //modbus settings
    check_read_request(0x0004, 1, ":010300040001F7\r\n"); //status
    check_read_request(0x0006, 2, ":010300060002F4\r\n"); //system flags
    check_read_request(0x000F, 5, ":0103000F0005E8\r\n"); //current limits
    check_read_request(0x002E, 5, ":0103002E0005C9\r\n"); //current (full)
    check_read_request(0x0033, 3, ":010300330003C6\r\n"); //current amps
    check_read_request(0x0050, 8, ":010300500008A4\r\n"); //serial number

    check_write_request(0x0014, 0x0064, ":01100014000102006474\r\n"); //6 A
    check_write_request(0x0014, 0x0075, ":01100014000102007563\r\n"); //7 A
    check_write_request(0x0014, 0x00A7, ":0110001400010200A731\r\n"); //10 A
    check_write_request(0x0014, 0x010B, ":01100014000102010BCC\r\n"); //16 A
    check_write_request(0x0013, 0x010B, ":01100013000102010BCD\r\n"); //example from the ABL interface description

    //buffer too small
    char small[10];
    CHECK(abl_ascii_build_read(small, sizeof(small), ID, 0x002E, 5) == 0);
}


static void test_read_responses(void)
{
    uint16_t regs[ABL_ASCII_READ_MAX];

    //0x002E: state A1, flags/duty 0x1085, no phase current meter values (03E8)
    memset(regs, 0, sizeof(regs));
    CHECK(read_response(">01030A2EA1108503E803E803E8CD", 0x002E, 5, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x2EA1);
    CHECK(regs[1] == 0x1085);
    CHECK(regs[2] == 0x03E8);
    CHECK(regs[4] == 0x03E8);

    //0x002E: charging (C2) with phase currents
    CHECK(read_response(">01030A2EC29100000100010096D9", 0x002E, 5, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x2EC2);
    CHECK(regs[4] == 0x0096);

    //0x000F: current limits
    CHECK(read_response(">01030A0F3F010B00850085008509", 0x000F, 5, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x0F3F);
    CHECK(regs[1] == 0x010B);
    CHECK(regs[4] == 0x0085);

    //0x0001: firmware V4.1, pcba 160307
    CHECK(read_response(">010304014141165F", 0x0001, 2, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x0141);
    CHECK(regs[1] == 0x4116);

    //0x0003: 38400 8E1
    CHECK(read_response(">0103020327D0", 0x0003, 1, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x0327);

    //0x0004: status A1
    CHECK(read_response(">01030204A155", 0x0004, 1, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x04A1);

    //0x0050: serial number "10109045" (ASCII after the register byte)
    CHECK(read_response(">0103105000313031303930343520202020202048", 0x0050, 8, regs) == ABL_ASCII_OK);
    CHECK(regs[0] == 0x5000);
    CHECK(regs[1] == 0x3130);

    //lower case hex digits and ':' as start character are accepted
    CHECK(read_response(":0103020327d0", 0x0003, 1, regs) == ABL_ASCII_OK);
}


static void test_read_errors(void)
{
    uint16_t regs[ABL_ASCII_READ_MAX];
    uint8_t exception = 0;

    //LRC wrong (last digit changed)
    CHECK(read_response(">01030A2EA1108503E803E803E8CE", 0x002E, 5, regs) == ABL_ASCII_ERR_LRC);
    //data changed (LRC no longer matches)
    CHECK(read_response(">01030A2EA1108503E803E803E9CD", 0x002E, 5, regs) == ABL_ASCII_ERR_LRC);
    //not the answer to the request: other register, other count
    CHECK(read_response(">01030A2EA1108503E803E803E8CD", 0x000F, 5, regs) == ABL_ASCII_ERR_MISMATCH);
    CHECK(read_response(">01030A2EA1108503E803E803E8CD", 0x002E, 3, regs) == ABL_ASCII_ERR_MISMATCH);
    //answer to a write request
    CHECK(read_response(">011000130001DB", 0x0013, 1, regs) == ABL_ASCII_ERR_MISMATCH);
    //format: empty, no start character, odd number of digits, non-hex, truncated
    CHECK(read_response("", 0x002E, 5, regs) == ABL_ASCII_ERR_FORMAT);
    CHECK(read_response("01030A2EA1108503E803E803E8CD", 0x002E, 5, regs) == ABL_ASCII_ERR_FORMAT);
    CHECK(read_response(">01030A2EA1108503E803E803E8C", 0x002E, 5, regs) == ABL_ASCII_ERR_FORMAT);
    CHECK(read_response(">01030A2EA1108503E803E803EXCD", 0x002E, 5, regs) == ABL_ASCII_ERR_FORMAT);
    CHECK(read_response(">0103", 0x002E, 5, regs) == ABL_ASCII_ERR_FORMAT);
    //byte count does not match the length (valid LRC): count 0x0A, but only 4 value bytes
    CHECK(read_response(">01030A2EA110858E", 0x002E, 5, regs) == ABL_ASCII_ERR_FORMAT);
    //exception (read): 01 83 02 + LRC 7A
    CHECK(abl_ascii_parse_read(">0183027A", 9, ID, 0x002E, 5, regs, &exception) == ABL_ASCII_ERR_EXCEPTION);
    CHECK(exception == 0x02);
}


static void test_write_responses(void)
{
    uint8_t exception = 0;
    //the ABL interface description shows ">011000130001D8" as answer, but D8 is a typo there: the LRC is DB
    //(the recorded answers in the knowhow file, e.g. ">011000050001E9", have the correct LRC)
    CHECK(abl_ascii_parse_write(">011000130001DB", 15, ID, 0x0013, &exception) == ABL_ASCII_OK);
    CHECK(abl_ascii_parse_write(">011000130001D8", 15, ID, 0x0013, &exception) == ABL_ASCII_ERR_LRC);
    CHECK(abl_ascii_parse_write(">011000050001E9", 15, ID, 0x0005, &exception) == ABL_ASCII_OK);
    CHECK(abl_ascii_parse_write(">011000050001E9", 15, ID, 0x0014, &exception) == ABL_ASCII_ERR_MISMATCH);
    CHECK(abl_ascii_parse_write(">011000050001E8", 15, ID, 0x0005, &exception) == ABL_ASCII_ERR_LRC);
    //exception from the ABL interface description: 01 90 04 6B ("writing registers failed")
    exception = 0;
    CHECK(abl_ascii_parse_write(">0190046B", 9, ID, 0x0014, &exception) == ABL_ASCII_ERR_EXCEPTION);
    CHECK(exception == 0x04);
    //other device id
    CHECK(abl_ascii_parse_write(">021000050001E8", 15, ID, 0x0005, &exception) == ABL_ASCII_ERR_MISMATCH);
}


int main(void)
{
    test_lrc();
    test_requests();
    test_read_responses();
    test_read_errors();
    test_write_responses();
    if (failures)
    {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
