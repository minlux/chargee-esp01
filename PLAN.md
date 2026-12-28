# Plan: Wallbox-Steuerung (ABL eMH1) mit ESP-01 (ESP8266)

Stand: 2026-12-28 · Status: **Meilenstein 1 bis 3 umgesetzt** (am ESP-01 gegen den Simulator getestet; Test an der Box offen)

## 1. Ziel

Ein ESP-01 (1 MB) auf einer modifizierten SGW2-Platine steuert eine **ABL eMH1** über
RS-485 mit **Modbus-ASCII** und stellt die **REST-API von chargee** (CC3200-Projekt
`/home/manuel/Projekte/chargee`) über WLAN bereit, erweitert um:

- Phasenströme (die neue eMH1 misst sie)
- eine einstellbare **Leistungsbegrenzung** (Box kann 22 kW, Hausanschluss erlaubt 11 kW)
- Felder, die evcc direkt verwenden kann (Lader-Typ `custom` mit HTTP-Plugin, siehe Abschnitt 9)

Dazu wie beim smartmeter: Einrichtung über einen eigenen Access Point, OTA per REST,
Status-LED, Onboarding-Taster.

## 2. Hardware: SGW2, Variante mit RS-485

Grundlage: `pvmonitor/sgw/hardware/sgw2/sgw_sch.pdf`. Statt des Pegelwandlers zum SMA-Stecker
sitzt ein RS-485-Transceiver (3,3 V, z. B. SP3485) an UART0.

| Signal | Pin | Beschaltung | Verwendung |
|---|---|---|---|
| TXD | GPIO1 | → DI des Transceivers | UART0 TX, 38400 8E1 |
| RXD | GPIO3 | ← RO des Transceivers | UART0 RX |
| GPIO0 | GPIO0 | → DE und /RE (verbunden), R6 10k Pull-up, Taster PROG **mit 1k in Reihe** nach GND | Richtung (HIGH = Senden), in den ersten 20 s Taster-Eingang |
| GPIO2 | GPIO2 | LED1 + R5 1k nach 3V3 (aktiv LOW) | Status-LED |
| RST | – | DS1233A-Reset, Taster RST | – |

Hinweise:

- **1k in Reihe zum Taster:** GPIO0 ist im Betrieb ein Ausgang. Ohne den Widerstand würde ein
  Tastendruck beim Senden (GPIO0 = HIGH) den Ausgang kurzschließen. Mit 1k liest der Eingang
  gedrückt etwa 0,3 V (LOW), der Ausgang treibt höchstens 3,3 mA.
- **Boot:** GPIO0 muss beim Start HIGH sein (R6). Damit ist der Treiber während des Starts
  aktiv, und die Ausgabe des ROM-Bootloaders (74880 Baud) landet auf dem Bus. Die Wallbox
  verwirft sie als ungültige Frames. Die Firmware setzt DE sofort beim Start auf LOW. Im Test
  prüfen, ob die Box davon unbeeindruckt bleibt.
- **Serielles Flashen:** Im Flash-Modus ist GPIO0 LOW, damit ist der Empfänger aktiv und RO
  treibt RXD gegen den USB-TTL-Adapter. Den ESP-01 deshalb in einem separaten USB-Programmer
  flashen. Danach geht alles per OTA.
- **Kein serielles Log:** UART0 gehört dem Bus. `APP_REDIRECT_LOG` ist fest auf `"/dev/null"`
  gesetzt (nur SSE, kein UDP). Das Log geht in einen Ringpuffer und über `/log-stream` (SSE)
  heraus (siehe 7.1).
- **Frühe Ausgaben nicht auf den Bus:** Alles vor `esp_log_set_putchar` ginge sonst über UART0
  auf den Bus, denn in den ersten 20 s steht DE (GPIO0, Pull-up) auf HIGH. Deshalb in
  `sdkconfig`: Konsole auf UART0 aus (`CONFIG_ESP_CONSOLE_UART_NONE`) und Log-Level des
  Bootloaders „None“ (`CONFIG_LOG_BOOTLOADER_LEVEL_NONE`). Übrig bleibt nur die
  ROM-Ausgabe mit 74880 Baud, die nicht abschaltbar ist.
  - Umgesetzt (M1): `ets_printf` gibt damit nichts mehr aus (`esp8266/source/ets_printf.c`).
    **`printf` über stdout geht aber weiter auf UART0** (VFS `/dev/uart/0`). Deshalb ist
    **GPIO1 (TX) bis zur Übernahme durch den Modbus-Treiber ein GPIO auf HIGH**
    (`bus_tx_idle()` in `app_main.c`): Was auch immer in UART0 geschrieben wird, erreicht den
    Bus nicht. Die serielle CLI (`e82_cli`) ist entfernt. Im eigenen Code gibt es `printf` nur
    noch in den (nicht registrierten) CLI-Funktionen.
  - Der Bootloader des SDK baute mit „Konsole: None“ nicht (Baudrate nicht definiert). Behoben
    in `dep_ESP8266_RTOS_SDK.patch` (`bootloader_init.c`).
  - Log-Farben sind aus (`CONFIG_LOG_COLORS`), damit keine Escape-Sequenzen im SSE-Stream stehen.
- Optional zur Entwicklung: UART1 TX liegt auf GPIO2 (LED), damit lässt sich ein Log mit einem
  USB-TTL-Adapter an GPIO2 mitlesen (die LED flackert dann).
- **Bus:** 120 Ω Abschluss an beiden Enden, Fail-Safe-Bias am Master (siehe
  `chargee/doc/abl_emh1_modbus_knowhow.txt`). RJ45 an der Box: Pin 1 = A, Pin 2 = B, Pin 3 = GND.

## 3. Basis

**smartmeter-esp01** wird in dieses Repo kopiert (kein Submodul): ESP8266_RTOS_SDK, Mongoose
(`mgooi`), `e82_wifi`, `e82_nvs`, `e82_sys`, `app_btn`, `app_led`, signiertes OTA, Start-Ablauf
mit 20-s-Taster-Fenster, Onboarding-AP. **Entfernt:** `app_sml`, `sml/`, Host-Tests für SML,
MQTT (`app_mqtt`, `MqttClient` bleibt in `mgooi` für später).

**Aus chargee übernommen:** Modbus-ASCII mit LRC (`rs485_transceiver.cpp`:
`calc_lrc_ascii`, `verify_response`, Aufbau von Lese- und Schreib-Anfragen), die Auswertung der
Register in `HTTP_GET_evcc_status`/`_info`, die Umrechnung A ↔ Duty-Cycle und die REST-Pfade.

## 4. Betriebsablauf

Wie beim smartmeter (dort Abschnitt 4), mit einem Unterschied: Während der ersten 20 s ist
GPIO0 Eingang (Taster), und die Firmware fragt den Bus **nicht** ab. Danach wird GPIO0 zum
DE-Ausgang (LOW), und das Polling startet. REST-Anfragen an die Wallbox in diesen 20 s werden
mit `503` beantwortet.

```
Power-on → DE (GPIO0) als Eingang, Pull-up → Treiber aktiv, TX idle
   ├─ keine WLAN-Zugangsdaten ─────────────────────────────► ONBOARDING (AP "CHARGEE-xxxxxx")
   ▼
NORMAL: WLAN, REST-API sofort; Taster-Fenster 20 s (5 s halten → Onboarding)
   ▼ nach 20 s
GPIO0 → Ausgang LOW (Empfang), Modbus-Polling startet
```

Im Onboarding gibt es keinen Bus-Zugriff, GPIO0 bleibt Eingang.

## 5. Modbus-ASCII

- UART0, **38400 Baud, 8E1**. Anfrage `:` + Hex + LRC + CRLF, Antwort beginnt mit `>`.
- **Richtung:** DE auf HIGH, Bytes in den TX-FIFO, warten bis FIFO leer **und** das letzte Bit
  aus dem Schieberegister ist (`UART_STATUS.txfifo_cnt == 0`, danach eine Zeichenzeit
  ≈ 290 µs warten, weil der ESP8266 kein „TX done“-Bit hat), dann DE auf LOW. RX-FIFO vorher
  leeren.
- **Timeout** 1 s pro Antwort; **2 Versuche** pro Anfrage. Die Box beantwortet im Schlaf die
  erste Anfrage oft nicht (siehe Know-how-Datei).
- **Ablauf ohne Blockieren:** ein eigener Task (`app_modbus`) mit Warteschlange. Die
  Mongoose-Schleife stellt Aufträge ein und bekommt das Ergebnis per Callback zurück. So
  blockiert kein HTTP-Handler die Schleife.
- **Polling** alle 5 s: `0x2E` (5 Register: Zustand, Flags, Duty-Cycle, I1..I3) und `0x0F`
  (5 Register: Strombegrenzungen). Einmal nach dem Start: `0x01` (Firmware, Hardware),
  `0x50` (8 Register: Seriennummer). Die Ergebnisse liegen in einem Zwischenspeicher mit
  Zeitstempel.
- **Register** (aus der ABL-Doku `Schnittstellenbeschreibung_Modbus-ASCII.pdf` und chargee):

| Register | Zugriff | Inhalt |
|---|---|---|
| 0x0001 (2) | R | Device-ID, Firmware, Hardware |
| 0x0003 (1) | R | Modbus-Einstellungen |
| 0x0005 (1) | W | Zustand: `5A5A` Reset, `E0E0` Ausgang sperren, `A1A1` entsperren |
| 0x0006 (2) | R | Systemflags (z. B. „B1→B2 gesperrt“, Standalone-Hinweis) |
| 0x000F (5) | R | Strombegrenzungen in 0,1 % Duty-Cycle (Box-Hardware, Einstellung, gesetzter Wert) |
| 0x0014 (1) | W | **Icmax** in 0,1 % Duty-Cycle: 100 = 6 A … 1000 = Laden aus |
| 0x002E (5) | R | Zustand (A1, B2, C2, E0, F…), Flags, Duty-Cycle, I1..I3 in 0,1 A (`03E8` = kein Messwert) |
| 0x0050 (8) | R | Seriennummer (ASCII) |

- **Phasenreihenfolge** von I1..I3 in 0x2E: Nach Forum und evcc steht dort L3, L2, L1. Das wird
  an der Box geprüft (eine Phase gezielt belasten oder einphasig laden).
- **Umrechnung:** `duty = round(A × 16,67)`; `A = duty × 0,06`.

## 6. Leistungsbegrenzung

### 6.1 Wie die Box Ströme begrenzt (ABL-Schnittstellenbeschreibung, Abschnitt 3.3)

| Größe | Bedeutung | Wer setzt sie |
|---|---|---|
| `Irated` | Nennstrom des Ladepunkts (22-kW-Box: 32 A) | Hardware |
| `Idefault` | Höchststrom wegen Installation (Zuleitung, Sicherung); intern ≤ `Irated` | Konfiguration (EEPROM), **nur mit der ABL-Software CONFCAB**, per Modbus nicht dokumentiert |
| `Icmax` | Höchststrom durch externe Steuerung; intern ≤ `Idefault`; ohne Vorgabe = `Idefault` | **Modbus 0x0014** |
| `Ic` | Strom, den das Fahrzeug ziehen darf: Minimum aus `Icmax`, Kabel, Fehlerreaktionen | Box |

Über **0x0014 (`Icmax`)** begrenzt die Box also **selbst**: Was das Fahrzeug darf, kann nie
über `Icmax` liegen, egal was danach passiert. Das ist das Register, das chargee schon für den
Ladestrom benutzt (`/evcc/charge`).

**Nicht bekannt:** ob `Icmax` einen Neustart der Box überlebt. Die Doku sagt nichts dazu, auch
die Projekte acpiccolo/ABL-EVCC-Wallbox und legospieler/ABL nicht. Vermutlich gilt nach dem
Einschalten wieder `Idefault`. Das wird an der Wallbox ausprobiert (6.3).

Ein **dauerhafter** Grenzwert, der auch ohne dieses Modul gilt, ist nur `Idefault`. Der wird
in der ABL-Software CONFCAB eingestellt (über die RS-485-Schnittstelle, in Setup-Mode E2). Die
Befehle dafür sind nicht dokumentiert, acpiccolo setzt sie deshalb bewusst nicht um. Möglich
wäre es, die Befehle von CONFCAB am Bus mitzuschneiden und nachzubauen (eigener, späterer
Schritt, siehe F13).

### 6.2 Umsetzung in der Firmware

- Gespeichert wird ein **Höchststrom pro Phase** `max_amps` (6 … 32 A) im NVS.
  **Standard: 16 A** (= 11 kW bei 3 × 230 V).
- Über REST kann man ihn als Strom oder als Leistung setzen. Leistung wird mit 3 × 230 V
  umgerechnet und auf ganze Ampere gerundet: 11000 W → 16 A (11,04 kW, die übliche
  11-kW-Klasse).
- **Jeder** Schreibbefehl auf 0x14 wird auf `max_amps` begrenzt (`/evcc/charge`, Timer,
  `resume`). Die Antwort meldet den tatsächlich gesetzten Strom.
- Wird die Grenze gesenkt, während mehr eingestellt ist, setzt die Firmware sofort den neuen
  Wert.
- **Nach einem Neustart der Box** (erkannt am Wert in 0x0F: `Icmax` > `max_amps`, oder an
  `Icmax` = `Idefault`, ohne dass das Modul ihn gesetzt hat) schreibt die Firmware sofort
  wieder `max_amps` bzw. den zuletzt gesetzten kleineren Strom. Dazu wird 0x0F bei jedem
  Polling ausgewertet.
- **Lücke:** Zwischen dem Neustart der Box und der Korrektur (höchstens ein Polling, 5 s) und
  wenn das Modul ausgefallen ist, gilt `Idefault`. Wer das ausschließen will, stellt
  `Idefault` mit CONFCAB auf 16 A. Dann ist `max_amps` nur noch für weitere Reduzierung da.
  Den Wert `Idefault` zeigt die Firmware als `box_max_amps` an (erstes Wort aus 0x0F,
  legospieler: `round(raw / 244)`; im Test gegen die bekannte Einstellung prüfen).
- **Watchdog der Box (prüfen):** Die Box kennt einen Upstream-Timeout (0x002C Bit 15..14,
  Fehler F4/F14, Flag in 0x0006 Bit 9). Damit würde sie das Laden beenden, wenn das Modul
  verstummt. Einstellen geht nur im Setup-Mode E2, Dauer und genaues Verhalten sind nicht
  dokumentiert. Nicht in M1–M5, siehe F13.

### 6.3 Test an der Wallbox (Ende M3, vor M4)

Bevor die Begrenzung (6.2) gebaut wird, wird das Verhalten von `Icmax` an der echten Box
ausprobiert. Werkzeug: `/evcc/charge?amps=N` (schreibt 0x14) und `/evcc/rdreg` (liest roh).
Das Ergebnis kommt mit Datum in diesen Abschnitt und entscheidet über die Details von M4.

1. **Ausgangslage:** `rdreg?reg=15&cnt=5` (0x0F) und `rdreg?reg=46&cnt=5` (0x2E) lesen.
   Welches Wort ist `Idefault` (bzw. Hardware-Grenze), welches `Icmax`, welches `Ic`? Stimmt
   die Umrechnung von legospieler (`round(raw / 244)`) mit der bekannten Einstellung der Box?
2. **Grenze wirkt:** Fahrzeug laden, `charge?amps=16`. Duty-Cycle in 0x2E muss 26,7 %
   (≈ 0x10B) zeigen, die Phasenströme I1..I3 dürfen 16 A nicht überschreiten.
3. **Höher als `Idefault`:** `charge?amps=40` schreiben. Erwartung laut Doku: die Box begrenzt
   intern auf `Idefault`. Was steht danach in 0x0F und 0x2E?
4. **Neustart der Box:** `charge?amps=16`, Box stromlos machen (Sicherung), wieder einschalten,
   **ohne** dass das Modul schreibt: 0x0F lesen. Gilt noch 16 A oder wieder `Idefault`? Lädt
   ein angeschlossenes Fahrzeug sofort mit `Idefault` los?
5. **Neustart des Moduls:** `charge?amps=16`, nur das Modul neu starten: bleibt der Wert in der
   Box stehen (erwartet: ja)?
6. **Ausfall des Moduls:** Modul vom Bus trennen, während geladen wird. Was passiert nach
   einigen Minuten (Zustand, Duty-Cycle, Fehler F4)?

Je nach Ergebnis von 4: Überlebt `Icmax` den Neustart, reicht in M4 das Setzen bei Änderung.
Sonst bleibt die Korrektur im Polling aus 6.2, und die Empfehlung `Idefault` per CONFCAB auf
16 A wird wichtiger.

## 7. REST-API

Port **80**, CORS wie beim smartmeter.

### 7.1 System (wie smartmeter-esp01)

Die System-Endpunkte kommen unverändert aus dem smartmeter, nicht aus chargee (`/cm/*`,
`/net/*` entfallen).

| Methode | Pfad | Funktion | Änderung gegenüber smartmeter |
|---|---|---|---|
| GET | `/` | Einrichtungs- und Statusseite | Inhalt siehe 8 |
| GET | `/sysinfo` | Version, Name, Chip, Heap, WLAN | `modbus` statt `sml` (siehe unten) |
| GET | `/reset` | Neustart | – |
| PUT/DELETE | `/credentials` | WLAN-Zugangsdaten | – |
| PUT | `/firmware` | OTA, signiertes Image (RSA) | eigener Schlüssel |
| GET | `/log-stream` | Log als SSE (mit `APP_REDIRECT_LOG`) | immer an, weil UART0 dem Bus gehört; **neu: Ringpuffer** |

**Ringpuffer für `/log-stream`:** 2 KB im RAM, nimmt jede Log-Zeile auf, auch wenn kein
Client verbunden ist. Ein neuer Client bekommt zuerst den Inhalt des Puffers (älteste
Zeile zuerst, eine angeschnittene erste Zeile wird verworfen), danach die neuen Zeilen live.
So sieht man auch den Start und die Zeit vor dem Verbinden. Beim Überlauf werden die ältesten
Zeilen überschrieben. Der Puffer ist nicht `RTC_NOINIT`, er überlebt keinen Neustart.

`/sysinfo` → `modbus`: `{"requests":…,"ok":…,"timeout":…,"lrc_error":…,"exception":…,
"last_ok_age_ms":…}`. Im Onboarding ohne `modbus`.

### 7.2 Wallbox (von chargee übernommen)

| Methode | Pfad | Funktion | Änderung |
|---|---|---|---|
| GET | `/evcc/info` | Modell, Firmware, Hardware | + `serial` (0x50) |
| GET | `/evcc/status` | Zustand, Duty-Cycle, Strom, I1..I3, Timer | **aus dem Zwischenspeicher**, Felder siehe 7.4 |
| GET | `/evcc/reset` | Wallbox zurücksetzen (`5A5A`) | – |
| GET | `/evcc/enable` | Ausgang entsperren (`A1A1`) | – |
| GET | `/evcc/disable` | Ausgang sperren (`E0E0`) | – |
| GET | `/evcc/charge?amps=N` | Ladestrom setzen, 0 = Laden aus | **begrenzt auf `max_amps`**, merkt sich N > 0 |
| GET | `/evcc/wakeup` | `E0E0`, 3 s, `A1A1` | ohne blockierendes Warten |
| PUT | `/evcc/timer` | Ladefenster `{amps,start,stop}` | mit SNTP-Uhrzeit (siehe 10) |
| GET | `/evcc/rdreg?reg=&cnt=` | Register roh lesen (Debug) | – |

Entfällt außerdem: `/home/{path}` und `/home/app/...` (Dateisystem des CC3200). Die
Weboberfläche ist unter `/` eingebaut (siehe 8).

### 7.3 Wallbox, neu

| Methode | Pfad | Funktion |
|---|---|---|
| GET | `/evcc/limit` | `{"max_amps":16,"max_power_w":11040,"box_max_amps":32}` |
| PUT | `/evcc/limit` | `{"max_amps":16}` **oder** `{"max_power_w":11000}`, gespeichert im NVS |
| GET | `/evcc/pause` | Laden unterbrechen (0x14 = 1000), gemerkter Strom bleibt |
| GET | `/evcc/resume` | Laden mit gemerktem Strom fortsetzen (Standard 6 A, begrenzt) |
| GET | `/evcc/maxcurrent?amps=N` | für evcc: wie `/charge`, aber in der Pause nur den Strom merken (siehe 9) |

### 7.4 `/evcc/status` (erweitert)

Alle chargee-Felder bleiben, auch `duty_cylce` (sic). Neu ist das korrekt geschriebene
`duty_cycle`.

```json
{
  "evse_state": "C2", "ev_connected": true,
  "duty_cylce": 26.7, "duty_cycle": 26.7, "amps": 16,
  "i1": 15.9, "i2": 16.0, "i3": 15.8,
  "en1": true, "en2": false,
  "timer": {"state":0,"amps":0,"start":0,"stop":0},

  "status": "C",
  "enabled": true,
  "setpoint_amps": 16,
  "max_amps": 16,
  "power_w": 10971,
  "age_ms": 1200
}
```

- `status`: Zustand nach IEC 61851 für evcc (`A`…`F`). `E0` (Ausgang gesperrt) wird als `B`
  gemeldet, wenn ein Fahrzeug angeschlossen ist, sonst als `A`. Die übrigen Zustände nehmen den
  ersten Buchstaben.
- `enabled`: Laden freigegeben, also 0x14 ≠ 1000 und Ausgang nicht gesperrt.
- `setpoint_amps`: der gemerkte Strom für `resume`.
- `power_w`: **Schätzung** aus I1..I3 × 230 V (die ABL-Schnittstellenbeschreibung kennt kein Register für Spannung, Leistung oder Zählerstand; 0x0015 enthält laut Forum nur die CP-Spannungen, nicht die Netzspannung).
  Undokumentierte Register sind damit nicht ausgeschlossen, `/evcc/rdreg` hilft beim Suchen.
- `age_ms`: Alter des letzten erfolgreichen Pollings. Ist es älter als 30 s, antwortet der
  Endpunkt mit `503` statt mit alten Werten.

## 8. Weboberfläche

`html/index.html` → `main/index_htmlz.c` (wie smartmeter, deflate-komprimiert, ≈ 4 KB).
**Basis ist die Seite von chargee** (`chargee/app/index.html`, englisch, dunkles Design):
Status (Fahrzeug, Ladestrom, Timer), Tasten 0/8/16 A, Ladetimer mit 16 A. Seit M1 kommen
dazu eine Karte „Device“ (Name, Version, WLAN aus `/sysinfo`).

Erweiterungen in M4 (umgesetzt): Zustand, Phasenströme und geschätzte Leistung, Karte „Power
Limit“ (nur Anzeige: `max_amps`, `max_power_w`, Idefault der Box). Im Onboarding (`/sysinfo`
ohne `modbus`) blendet die Seite die Wallbox-Karten aus und zeigt die `curl`-Befehle für
`PUT /credentials` und `/reset`.

**Entscheidung (2026-12-28):** Einstellungen gibt es nur über die REST-API, nicht auf der Seite:
kein Formular für Grenze und WLAN, keine Knöpfe für Pause/Fortsetzen und Neustart (vorher
vorhanden, wieder entfernt).

## 9. evcc

evcc-Lader-Typ `custom` mit HTTP-Plugin auf dieser API (kein Sponsor-Token nötig, kein
transparenter TCP-Port). Die fertige Konfiguration steht in [`doc/evcc.yaml`](doc/evcc.yaml).

Geprüft in der evcc-Doku (`docs.evcc.io/de/reference/plugins`, `/de/user-defined-devices`) und im
Quellcode (`charger/charger.go`, `plugin/http.go`), 2026-12-28:

- Pflicht sind `status` (A…F), `enabled`, `enable` und `maxcurrent`; dazu optional `power`,
  `currents` (Liste aus genau drei Gettern), `wakeup`.
- Setter: `uri` ist ein Go-Template, die Variable heißt wie der Schlüssel: `{{ .maxcurrent }}`,
  `{{ if .enable }}resume{{ else }}pause{{ end }}`.
- `cache: 1s` am HTTP-Getter: alle Getter eines Zyklus teilen sich eine Anfrage an `/evcc/status`.
- `null` bei `i1..i3` (kein Messwert) fängt `jq: .i1 // 0` ab.

**Abweichung vom Entwurf:** `maxcurrent` geht auf das neue `/evcc/maxcurrent` statt auf
`/evcc/charge`. evcc setzt den Strom auch, wenn das Laden gerade abgeschaltet ist; `/charge`
würde dabei Icmax schreiben und das Laden wieder starten. `/evcc/maxcurrent` merkt sich in der
Pause nur den Strom, `resume` schreibt ihn dann.

**Noch offen:** Test mit einer echten evcc-Instanz (z. B. evcc im Docker gegen den Simulator).
Nicht belegt ist, ob evcc HTTP-Codes außer 2xx als Fehler wertet; der Quellcode von
`util/request` wurde nicht gelesen.

## 10. Timer

Wie in chargee (`subsystem.cpp`, `HTTP_PUT_evcc_timer`): ein einzelnes Ladefenster
`PUT /evcc/timer {"amps":12,"start":<unix>,"stop":<unix>}`, UTC; `amps: 0` löscht den Timer.
Geprüft wird alle 2 s: nach `start` → Ladestrom `amps`, ab `stop` → 0, danach Timer aus. Der
Zustand steht in `/evcc/status` unter `timer`.

Uhrzeit per SNTP aus dem SDK (Server aus dem DHCP, sonst `pool.ntp.org`). Ohne gültige Uhrzeit
wird ein Timer nicht ausgeführt, `PUT /evcc/timer` antwortet dann trotzdem mit `200` und der
Timer wartet, bis die Uhrzeit da ist.

Gegenüber chargee geändert:

- **Ein neuer Ladebefehl löscht den Timer:** `/evcc/charge`, `/pause` und `/resume` (also auch
  evcc) beenden einen gesetzten oder laufenden Timer. Sonst würde der Timer evcc beim Start und
  beim Stopp dazwischenfunken.
- **Die Grenze `max_amps` gilt auch für den Timer.**

Nicht enthalten (wie chargee): Speichern im NVS (nach einem Neustart ist der Timer weg) und
wiederkehrende Fenster. Beides lässt sich später ergänzen.

## 11. LED-Blinkcodes (GPIO2, aktiv LOW)

Grundlage sind die Muster der SGW-Firmware (`pvmonitor/sgw/firmware_idf/doc/pvm-sgw-onboarding.txt`).
Im Betrieb kommt ein Herzschlag dazu: **ein Blitz pro gültiger Antwort der Wallbox** (Polling
alle 5 s). Man sieht also auf einen Blick, ob die Box antwortet.

| Zustand | Muster | Herkunft |
|---|---|---|
| Start, Taster-Fenster offen (20 s) | schnelles Flackern 100/100 ms | SGW |
| Taster gehalten | dauerhaft an | SGW |
| Onboarding (AP aktiv) | 100 ms an / 300 ms aus | SGW |
| WLAN wird verbunden | 1 Blitz alle 1,6 s | SGW |
| WLAN verbunden, **Wallbox antwortet nicht** | Doppelblitz alle 1,6 s | SGW („Betrieb“) |
| Wallbox antwortet, Fahrzeug lädt nicht | **aus, 50-ms-Blitz pro Antwort** | neu |
| Wallbox antwortet, **Fahrzeug lädt** (Zustand C) | **an, 50 ms aus pro Antwort** | neu |
| Wallbox meldet Fehler (Zustand F…) | 3 Blitze alle 1,6 s | neu |

- „Antwortet nicht“: noch keine gültige Antwort seit dem Ende des Taster-Fensters, oder 3
  Polling-Runden hintereinander (≈ 15 s, je 2 Versuche) ohne gültige Antwort.
- Der Doppelblitz bleibt damit „WLAN ok, aber mehr nicht“, wie bei der SGW. Der Unterschied ist
  nur, dass hier danach noch die Wallbox kommt.
- Beim Laden ist das Muster umgekehrt (an statt aus). So sieht man beides: dass geladen wird und
  dass die Box weiter antwortet. Verwechslung mit „Taster gehalten“ gibt es nicht, das kommt
  nur im Taster-Fenster vor.
- `E0` (Ausgang gesperrt) ist kein Fehler, es gilt das Muster „lädt nicht“.
- Fällt das WLAN aus, gilt wieder „WLAN wird verbunden“. Das Polling läuft dabei weiter.

## 12. Projektstruktur

```
CMakeLists.txt, partitions.csv, sdkconfig, envset.sh, sign_firmware.py
dep/ESP8266_RTOS_SDK      (Submodul + Patches wie beim smartmeter)
main/
  app_main.c              Start, Taster-Fenster, danach GPIO0 → DE
  app_btn.*, app_led.*    aus smartmeter
  e82_wifi.*, e82_nvs.*, e82_sys.*
  mgooi/                  Mongoose
  ota.*                   signiertes OTA
  app_task.cpp            Mongoose-Schleife, System-Routen (wie smartmeter)
  app_rest_evcc.cpp       Routen /evcc/*
  app_modbus.*            UART0 + DE, Task, Warteschlange, Polling, Zwischenspeicher
  modbus/abl_ascii.c      LRC, Anfragen bauen, Antworten prüfen und dekodieren (SDK-unabhängig)
  app_evcc.*              Zustandsabbildung, Begrenzung, Pause/Fortsetzen, Timer
  index_htmlz.c
test/                     Host-Tests für modbus/ (LRC, Beispiel-Frames aus der Know-how-Datei)
doc/openapi.yaml          aus chargee, angepasst
```

## 13. Meilensteine

1. ✅ **Gerüst:** smartmeter kopieren, SML und MQTT entfernen, Name `CHARGEE-xxxxxx`, eigenes
   Signierschlüsselpaar. Log: Konsole auf UART0 aus, Bootloader-Log aus, `APP_REDIRECT_LOG`
   fest an, Ringpuffer für `/log-stream`. Baut; LED, Taster, Onboarding, OTA und
   `/log-stream` (mit Startmeldungen aus dem Puffer) laufen. *Stand: baut (430 KB von 480 KB),
   Test auf der SGW2 offen.*
2. ✅ **Modbus-ASCII:** `modbus/abl_ascii.c` mit Host-Tests (Frames aus der Know-how-Datei),
   UART0 38400 8E1 mit DE an GPIO0, Task mit Warteschlange, `/evcc/rdreg`, Zähler in
   `/sysinfo`. Test an der Box. *Stand: baut (438 KB von 480 KB), Host-Tests grün, Test an der
   Box offen. Antworten auf HTTP-Anfragen an die Box gehen verzögert raus (Verbindungs-ID merken,
   im Modbus-Task unter dem Lock von Mongoose antworten), der HTTP-Server wartet nicht auf den
   Bus. Gefunden: Das Antwortbeispiel der ABL-Doku zum Schreiben (`>011000130001D8`) hat eine
   falsche LRC (richtig `DB`); echte Mitschnitte passen zur normalen LRC. Ohne UART-Treiber des
   SDK: Senden und Empfangen direkt über die FIFOs (Empfang per Polling einmal pro Tick, die
   FIFO mit 128 Byte fasst jede Antwort), keine Interrupts auf UART0.*
   *Getestet am ESP-01 über ESP-Prog mit `tools/abl_sim.py` (2026-12-28): Lesen 85–130 ms pro
   Anfrage, zweiter Versuch bei schlafender Box (ca. 1,2 s), LRC-Fehler, Exception, Timeout
   (2 × 1 s), 503 im Taster-Fenster, Zähler in `/sysinfo`, Log-Meldungen. HTTP bleibt unter Last
   ansprechbar; mehr als 8 gleichzeitige Verbindungen weist lwIP ab (`CONFIG_LWIP_MAX_SOCKETS=8`).
   Offen: Test an der echten Box mit RS-485-Transceiver (Umschaltzeit von DE).*
3. ✅ **chargee-API:** `/evcc/info`, `/status` (Polling, Zwischenspeicher), `/charge`, `/enable`,
   `/disable`, `/reset`, `/wakeup`. Phasenreihenfolge an der Box prüfen. **Limit-Test an der
   Wallbox** (6.3), Ergebnis in den Plan. *Stand (2026-12-28): umgesetzt und am ESP-01 gegen
   `tools/abl_sim.py` getestet (alle Endpunkte, Polling alle 5 s und sofort nach einem
   Schreibbefehl, `wakeup` ohne Blockieren, 503 nach 30 s ohne Antwort, Log-Meldungen). Offen an
   der Box: Phasenreihenfolge, 6.3, LED-Muster ansehen. Abweichend von chargee: Die Flags in
   0x2E (`ev_connected`, `en1`, `en2`) werden aus dem Registerwert dekodiert; chargee prüfte die
   Bits am ASCII-Zeichen, das ist für die Hex-Ziffern A–F falsch. `amps` wird gerundet
   (chargee: `duty >> 4`, ergibt bei 32 A 33). `/charge` begrenzt auf 6 … 51 A (bis 51 A ist
   die IEC-Formel linear), `max_amps` kommt in M4. Antworten der Schreibbefehle enthalten
   `dbg` (und bei `/charge` den geschriebenen Strom), statt leer zu sein.*
4. **Erweiterungen:** `/evcc/limit` (NVS, Begrenzung, Korrektur im Polling, angepasst an das
   Ergebnis von 6.3), `/pause`,
   `/resume`, Felder `status`/`enabled`/`power_w`; Weboberfläche; evcc-Konfiguration testen.
   *Stand (2026-12-28): umgesetzt, was nicht von 6.3 abhängt, und am ESP-01 gegen den Simulator
   getestet: `/evcc/limit` (A oder W, NVS, übersteht Neustart), Begrenzung aller Schreibbefehle,
   `/pause`, `/resume`, neu `/evcc/maxcurrent` (siehe 9), Felder in `/status`, Weboberfläche,
   `doc/evcc.yaml`. Die Korrektur im Polling schreibt neu, wenn die Box **mehr** erlaubt als
   gewollt (Ziel: zuletzt geschriebener Strom, ohne Schreiben seit dem Start `max_amps`); das
   gilt unabhängig davon, ob Icmax einen Neustart der Box überlebt, und erzeugt keine Schleife,
   wenn die Box selbst nach unten begrenzt. Getestet: Grenze senken beim Laden, Box-Neustart
   mit Icmax = Idefault (`abl_sim.py --icmax 267`). Der gemerkte Strom ist der angeforderte,
   nicht der begrenzte; eine wieder angehobene Grenze gilt beim nächsten `resume`. Offen:
   welches Wort von 0x0F Idefault ist (`box_max_amps` nimmt vorläufig das 2.), Test mit evcc,
   Ergebnis 6.3.*
5. **Timer** mit SNTP, OpenAPI, README, Anleitung.

## 14. Entscheidungen

| # | Thema | Entscheidung |
|---|---|---|
| F1 | Wallbox, Protokoll | ABL eMH1, Modbus-ASCII, 38400 8E1, ID 1 |
| F2 | DE-Pin | GPIO0, 1k in Reihe zum Taster PROG |
| F3 | Basis | smartmeter-esp01 (ESP8266_RTOS_SDK, Mongoose) |
| F4 | API | System-Endpunkte wie smartmeter, Wallbox-Endpunkte `/evcc/*` von chargee übernommen und erweitert; Port 80 |
| F5 | evcc | `type: custom` mit HTTP-Plugin, kein transparenter TCP-Port |
| F6 | Leistungsbegrenzung | `max_amps` im NVS, per REST als A oder W, Standard 16 A |
| F7 | MQTT | vorerst nicht |
| F8 | Port | nur 80 |
| F9 | LED | Muster der SGW-Firmware, dazu Herzschlag pro Wallbox-Antwort, Laden und Fehler (Abschnitt 11) |
| F10 | Timer | wie chargee, mit SNTP; neuer Ladebefehl löscht den Timer, Grenze gilt auch für ihn |
| F11 | Schutz REST-API | nur Signaturprüfung beim OTA |
| F12 | Log | nur über `/log-stream`, mit 2-KB-Ringpuffer; Konsole und Bootloader-Log auf UART0 aus |

## 15. Offene Fragen

- **F13 Später, nach M5:** CONFCAB am Bus mitschneiden, um `Idefault` dauerhaft per Modbus zu
  setzen und den Upstream-Timeout (F4) einzuschalten. Bis dahin `Idefault` direkt mit CONFCAB
  auf 16 A stellen.
