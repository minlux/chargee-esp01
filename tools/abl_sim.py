#!/usr/bin/env python3
"""Simulator of an ABL eMH1 (Modbus-ASCII, 38400 8E1) on a serial port, for testing without a wallbox.

Connect the UART of the ESP-01 directly to a USB serial adapter (e.g. ESP-Prog), no RS-485
transceiver needed. The simulator prints each request and answers like the wallbox:

    tools/abl_sim.py /dev/ttyUSB1                 # answer everything
    tools/abl_sim.py /dev/ttyUSB1 --sleepy 10     # like the real box: no answer to the first
                                                  # request after 10 s without traffic
    tools/abl_sim.py /dev/ttyUSB1 --bad-lrc 5     # every 5th answer with a wrong LRC

Registers (see chargee/doc/abl_emh1_modbus_knowhow.txt): 0x0001 firmware, 0x0003 modbus settings,
0x0006 system flags, 0x000F current limits, 0x002E state/currents, 0x0033 currents, 0x0050 serial,
write 0x0005 (enable/disable/reset) and 0x0014 (Icmax). Other registers: exception 02.

DTR and RTS are kept inactive, so the auto-reset circuit of the ESP-Prog doesn't touch EN and GPIO0.
"""
import argparse
import sys
import time

import serial


def lrc(data: bytes) -> int:
    return (-sum(data)) & 0xFF


def frame(start: str, data: bytes, bad_lrc: bool = False) -> bytes:
    check = lrc(data) ^ (0x01 if bad_lrc else 0x00)
    return (start + data.hex().upper() + "%02X" % check + "\r\n").encode()


class Wallbox:
    """State model (simplified): vehicle connected and willing to charge (--ev), outlet enabled (0x0005),
    Icmax (0x0014). Idefault is 16 A (0x010B): the duty cycle Ic is limited to it."""
    IDEFAULT = 0x010B

    def __init__(self, ev: bool = False, icmax: int = 1000):
        self.ev = ev
        self.enabled = True
        self.icmax = icmax         # duty * 10 as set by 0x0014; 1000 = no current allowed

    def ic(self) -> int:
        """duty cycle Ic (0.1 %), as reported in 0x002E"""
        return 1000 if self.icmax >= 1000 else min(self.icmax, self.IDEFAULT)

    def state(self) -> int:
        if not self.enabled:
            return 0xE0
        if not self.ev:
            return 0xA1
        return 0xB2 if self.icmax >= 1000 else 0xC2

    def currents(self):
        """phase currents (0.1 A); 03E8 = not available / state A"""
        if self.state() == 0xC2:
            amps10 = round(self.ic() * 0.6)  # the EV takes what it may take
            return [amps10 - 2, amps10, amps10 - 1]
        if self.state() in (0xB2, 0xE0) and self.ev:
            return [0, 0, 0]
        return [0x03E8] * 3

    def read(self, reg: int, cnt: int):
        """returns the register values (list) or None for an exception"""
        ucp = 0x8000 if self.ev else 0  # UCP <= 10 V: EV connected
        en1 = 0x1000 if self.enabled else 0
        icmax = self.icmax if self.icmax >= 1000 else min(self.icmax, self.IDEFAULT)
        tables = {
            (0x0001, 2): [0x0141, 0x4116],
            (0x0003, 1): [0x0327],
            (0x0006, 2): [0x0000, 0x0000],
            # 0x000F: (as chargee) 4th register = Icmax as set
            (0x000F, 5): [0x0F3F, self.IDEFAULT, min(icmax, self.IDEFAULT), icmax, min(icmax, self.IDEFAULT)],
            (0x002E, 5): [self.state(), ucp | en1 | (self.ic() & 0x0FFF)] + self.currents(),
            (0x0033, 3): [ucp >> 8, (self.state() << 8) | 0x64, 0x6464],
            (0x0050, 8): [0x5000, 0x3130, 0x3130, 0x3930, 0x3435, 0x2020, 0x2020, 0x2020],
        }
        values = tables.get((reg, cnt))
        if values is not None:
            values = list(values)
            values[0] = ((reg & 0xFF) << 8) | (values[0] & 0xFF)  # ABL: start register in the high byte
        return values

    def write(self, reg: int, value: int) -> bool:
        if reg == 0x0005:
            if value == 0xE0E0:
                self.enabled = False
            elif value == 0xA1A1:
                self.enabled = True
            elif value == 0x5A5A:
                self.__init__(self.ev)
            else:
                return False
            return True
        if reg == 0x0014:
            if not (80 <= value <= 1000):
                return False
            self.icmax = value
            return True
        return False


def handle(box: Wallbox, line: str):
    """returns (start, data bytes) of the answer, or None if the request is invalid"""
    if not line.startswith(":"):
        return None
    try:
        data = bytes.fromhex(line[1:])
    except ValueError:
        return None
    if len(data) < 3 or sum(data) & 0xFF:
        return None  # LRC wrong: the real box doesn't answer
    dev, fc, body = data[0], data[1], data[2:-1]
    if dev != 1:
        return None
    if fc == 0x03 and len(body) == 4:
        reg, cnt = int.from_bytes(body[0:2], "big"), int.from_bytes(body[2:4], "big")
        values = box.read(reg, cnt)
        if values is None:
            return bytes([dev, fc | 0x80, 0x02])
        payload = b"".join(v.to_bytes(2, "big") for v in values)
        return bytes([dev, fc, len(payload)]) + payload
    if fc == 0x10 and len(body) == 7 and body[2:5] == b"\x00\x01\x02":
        reg, value = int.from_bytes(body[0:2], "big"), int.from_bytes(body[5:7], "big")
        if not box.write(reg, value):
            return bytes([dev, fc | 0x80, 0x04])
        return bytes([dev, fc]) + body[0:4]
    return bytes([dev, fc | 0x80, 0x01])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("port")
    parser.add_argument("--sleepy", type=float, default=0, metavar="S",
                        help="no answer to the first request after S seconds without traffic")
    parser.add_argument("--bad-lrc", type=int, default=0, metavar="N", help="every N-th answer with a wrong LRC")
    parser.add_argument("--delay", type=float, default=0.005, help="answer delay in s (default 0.005)")
    parser.add_argument("--icmax", type=int, default=1000, metavar="DUTY",
                        help="Icmax at start in 0.1 %% (e.g. 267 = 16 A, like after a power cycle; default 1000 = off)")
    parser.add_argument("--ev", action="store_true",
                        help="vehicle connected: B2, charges (C2, phase currents) when Icmax allows it")
    args = parser.parse_args()

    box = Wallbox(args.ev, args.icmax)

    port = serial.Serial()
    port.port = args.port
    port.baudrate = 38400
    port.bytesize = serial.EIGHTBITS
    port.parity = serial.PARITY_EVEN
    port.stopbits = serial.STOPBITS_ONE
    port.timeout = 0.1
    port.dtr = False
    port.rts = False
    port.open()

    last = 0.0
    answers = 0
    buffer = b""
    print("listening on %s (38400 8E1)" % args.port, flush=True)
    while True:
        buffer += port.read(64)
        while b"\n" in buffer:
            raw, buffer = buffer.split(b"\n", 1)
            line = raw.rstrip(b"\r").decode("ascii", "replace")
            start = line.find(":")
            noise = line[:start] if start > 0 else (line if start < 0 else "")
            if noise:
                print("        noise %r" % noise, flush=True)
            if start < 0:
                continue
            line = line[start:]
            now = time.monotonic()
            asleep = args.sleepy and (now - last) > args.sleepy
            last = now
            answer = handle(box, line)
            stamp = time.strftime("%H:%M:%S")
            if answer is None:
                print("%s %-24s -> (invalid, no answer)" % (stamp, line), flush=True)
                continue
            if asleep:
                print("%s %-24s -> (asleep, no answer)" % (stamp, line), flush=True)
                continue
            answers += 1
            bad = bool(args.bad_lrc) and (answers % args.bad_lrc) == 0
            out = frame(">", answer, bad)
            time.sleep(args.delay)
            port.write(out)
            print("%s %-24s -> %s%s" % (stamp, line, out.decode().strip(), "  (bad LRC)" if bad else ""), flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(0)
