# chargee-esp01: Wallbox-Steuerung (ABL eMH1) mit ESP-01

Firmware für einen ESP-01 (ESP8266, 1 MB Flash) auf einer modifizierten SGW2-Platine mit
RS-485-Transceiver. Sie steuert eine ABL eMH1 per Modbus-ASCII und stellt dafür eine REST-API
bereit (Wallbox-Teil wie im CC3200-Projekt *chargee*). Plan und Entscheidungen:
[PLAN.md](PLAN.md).

Basis ist die Firmware von *smartmeter-esp01* (ESP8266_RTOS_SDK, Mongoose, Onboarding per
Taster, signiertes OTA).

**Stand: Meilenstein 4** (ohne die Teile, die vom Test an der Box abhängen). WLAN, Onboarding,
OTA, Log über `/log-stream`, der Modbus-Treiber, die Wallbox-API von chargee, die
Leistungsbegrenzung (`/evcc/limit`), Pause/Fortsetzen und die evcc-Anbindung sind da und am
ESP-01 gegen den Simulator (`tools/abl_sim.py`) getestet, aber noch nicht an der echten Wallbox
und nicht mit evcc. Timer folgt in M5.

## Hardware

SGW2 (`pvmonitor/sgw/hardware/sgw2`), mit RS-485-Transceiver statt Pegelwandler:

| Pin | Beschaltung | Verwendung |
|---|---|---|
| GPIO1 (TXD) | → DI | UART0 TX, 38400 8E1 |
| GPIO3 (RXD) | ← RO | UART0 RX |
| GPIO0 | → DE und /RE, 10k Pull-up, Taster PROG **mit 1k in Reihe** nach GND | erste 20 s Taster, danach Richtung (HIGH = Senden) |
| GPIO2 | LED + 1k nach 3V3 (aktiv LOW) | Status-LED |

- **Kein serielles Log:** UART0 ist der Bus. Die Konsole auf UART0 und das Log des Bootloaders
  sind abgeschaltet, das Log geht in einen Ringpuffer und ist über `/log-stream` lesbar. Bis der
  Modbus-Treiber TX übernimmt (nach dem Taster-Fenster), ist GPIO1 ein GPIO auf HIGH. Nur die
  ROM-Ausgabe beim Start (74880 Baud) lässt sich nicht abschalten; die Wallbox verwirft sie
  (kein `:`, keine gültige LRC).
- **Modbus:** startet nach dem Taster-Fenster (20 s). Bis dahin und im Onboarding antworten die
  `/evcc/*`-Endpunkte mit `503`. Jede Anfrage wird bis zu 2-mal versucht (1 s Timeout), weil die
  Box im Ruhezustand die erste Anfrage oft nicht beantwortet.
- **Flashen:** Im Flash-Modus (GPIO0 LOW) ist der Empfänger des Transceivers aktiv und treibt RX.
  Den ESP-01 daher in einem separaten USB-Programmer flashen, danach per OTA.

## Setup

Die Toolchain wird einmal pro Rechner installiert (wie bei der SGW bzw. smartmeter-esp01).

```
git clone --recurse-submodules https://github.com/minlux/chargee-esp01.git
cd chargee-esp01

# Patches ins SDK einspielen (einmalig nach dem Klonen)
cd dep/ESP8266_RTOS_SDK && git apply ../../dep_ESP8266_RTOS_SDK.patch
cd components/json/cJSON && git apply ../../../../../dep_ESP8266_RTOS_SDK_components_json_cJSON.patch
cd ../../../../..

# Toolchain einmal installieren (falls noch nicht vorhanden)
./dep/ESP8266_RTOS_SDK/install.sh
```

Der SDK-Patch enthält gegenüber smartmeter-esp01 eine Korrektur im Bootloader: Mit
„Konsole: None“ (`CONFIG_ESP_CONSOLE_UART_NONE`) baute er nicht, weil er die Baudrate der
Konsole einstellen wollte.

## Build

```
. envset.sh
mkdir -p build && cd build
cmake .. -G Ninja
ninja
```

Das ergibt `build/chargee.bin` (zum seriellen Flashen) und `build/chargee.signed.bin` (für OTA).
Version in `CMakeLists.txt` (`APP_VERSION_*`), Konfiguration mit `ninja menuconfig` (`sdkconfig`).

### Signierschlüssel

OTA nimmt nur Images an, die mit dem eigenen RSA-2048-Schlüssel dieses Projekts signiert sind
(nicht dem der SGW oder des smartmeter).

- Der private Schlüssel ist `signing/private.key` (oder `$CHARGEE_SIGNING_KEY`). Er ist
  **nicht in git**, also an einem sicheren Ort sichern! Ohne ihn lassen sich keine OTA-Updates
  mehr für Geräte im Feld bauen.
- Der öffentliche Schlüssel ist in `main/ota_key.h` einkompiliert.
- Fehlt der private Schlüssel, wird nur `chargee.bin` gebaut.

## Flashen (seriell, erstes Mal)

```
. envset.sh
cd build
ninja flash
```

Port und Baudrate stehen in `envset.sh` (`ESPPORT`, `ESPBAUD`).

## OTA-Update (REST)

```
curl -i -X PUT --data-binary @build/chargee.signed.bin http://<ip>/firmware
curl -i http://<ip>/reset
```

Bei ungültiger Signatur (gültiges Image, aber nicht oder mit anderem Schlüssel signiert) antwortet
das Gerät mit `403`, bei beschädigtem oder abgeschnittenem Image mit `502` (Prüfsumme des Images).
In beiden Fällen bleibt die laufende Firmware aktiv.

## Bedienung

### Start und Onboarding

- **Ohne gespeicherte WLAN-Zugangsdaten** startet das Gerät direkt im Onboarding.
- **Sonst** verbindet es sich sofort mit dem WLAN. Gleichzeitig ist der Taster **20 s** lang
  aktiv: Wird er **5 s ununterbrochen** gehalten, leuchtet die LED dauerhaft. Nach dem Loslassen
  startet das Gerät neu ins Onboarding.
- Den Taster **nicht schon beim Einschalten** drücken (GPIO0 ist ein Boot-Pin, der ESP startet
  sonst im Flash-Modus). Erst drücken, wenn die LED flackert.

Im Onboarding gibt es den offenen Access Point `CHARGEE-xxxxxx`, ohne Passwort und für 15 min.
Die WLAN-Daten werden per REST gesetzt (die Seite unter http://192.168.4.1/ zeigt nur diese
Befehle an):

```
curl -i -X PUT -d '{"ssid":"MeinWLAN","password":"MeinPasswort"}' http://192.168.4.1/credentials
curl -i http://192.168.4.1/reset
```

Rückfallebene: Hat das Gerät 30 min lang keine IP-Adresse, startet es neu.

### Log

```
curl -N http://<ip>/log-stream
```

Ein neuer Client bekommt zuerst die gepufferten Zeilen (2 KB, z. B. die Startmeldungen),
danach die neuen. Nur ein Client gleichzeitig.

### LED

| Zustand | Muster |
|---|---|
| Start, Taster-Fenster offen (20 s) | schnelles Flackern (100 ms an/aus) |
| Taster gehalten | dauerhaft an |
| Onboarding (Access Point) | 100 ms an, 300 ms aus |
| WLAN wird verbunden | 1 Blitz alle 1,6 s |
| WLAN verbunden, Wallbox antwortet nicht | 2 Blitze alle 1,6 s |
| Wallbox antwortet, Fahrzeug lädt nicht | aus, kurzer Blitz pro Antwort |
| Wallbox antwortet, Fahrzeug lädt | an, kurz aus pro Antwort |
| Wallbox meldet Fehler (Zustand F) | 3 Blitze alle 1,6 s |

## REST-API

Siehe [doc/openapi.yaml](doc/openapi.yaml). Ansehen mit `doc/serve.sh` und dann
`swagger-ui.html` im Browser.

| Methode | Pfad | Funktion |
|---|---|---|
| GET | `/` | Webseite (Status, Ladestrom, Timer, Gerät) |
| GET | `/sysinfo` | Version, Name, Chip, Heap, WLAN |
| GET | `/reset` | Neustart |
| PUT/DELETE | `/credentials` | WLAN-Zugangsdaten |
| PUT | `/firmware` | OTA (signiertes Image) |
| GET | `/log-stream` | Log als Server-Sent Events |
| GET | `/evcc/info` | Modell, Firmware, Hardware, Seriennummer |
| GET | `/evcc/status` | Zustand, Ladestrom, Phasenströme (Zwischenspeicher, alle 5 s gelesen) |
| GET | `/evcc/charge?amps=N` | Ladestrom setzen (6 … 51 A, 0 = Laden aus) |
| GET | `/evcc/enable` / `/evcc/disable` | Ausgang entsperren / sperren |
| GET | `/evcc/reset` | Wallbox zurücksetzen |
| GET | `/evcc/wakeup` | Fahrzeug wecken (sperren, 3 s, entsperren) |
| GET | `/evcc/pause` / `/evcc/resume` | Laden unterbrechen / mit gemerktem Strom fortsetzen |
| GET | `/evcc/maxcurrent?amps=N` | für evcc: Strom setzen, in der Pause nur merken |
| GET/PUT | `/evcc/limit` | Leistungsbegrenzung: `{"max_amps":16}` oder `{"max_power_w":11000}` |
| GET | `/evcc/rdreg?reg=&cnt=` | Register der Wallbox roh lesen (Debug) |

Bis der Modbus-Treiber läuft (Taster-Fenster) und im Onboarding antworten die `/evcc/*`-Endpunkte
mit `503`, ebenso `/evcc/status`, wenn die Werte älter als 30 s sind.

### Leistungsbegrenzung

Die Grenze gilt pro Phase und wird im NVS gespeichert (Standard 16 A = 11 kW bei 3 × 230 V).
Jeder Ladestrom, auch von evcc, wird darauf begrenzt. Meldet die Box beim Polling mehr als
gewollt (z. B. nach einem Stromausfall der Box), schreibt das Modul den Wert sofort neu.

```
curl -s http://<ip>/evcc/limit
curl -s -X PUT http://<ip>/evcc/limit -d '{"max_power_w":11000}'   # -> 16 A
curl -s -X PUT http://<ip>/evcc/limit -d '{"max_amps":10}'
```

Fällt das Modul aus, gilt die Grenze der Box selbst (Idefault, einstellbar nur mit der
ABL-Software CONFCAB). Wer ganz sicher gehen will, stellt Idefault dort auf denselben Wert.

## evcc

Lader-Typ `custom` mit dem HTTP-Plugin, Konfiguration: [`doc/evcc.yaml`](doc/evcc.yaml).
Die Adresse anpassen und im Ladepunkt `maxcurrent` auf die Grenze des Moduls setzen.

### Modbus prüfen

```
curl -s "http://<ip>/evcc/rdreg?reg=1&cnt=2"    # Firmware/Hardware: {"regs":["0141","4116"], ...}
curl -s "http://<ip>/evcc/rdreg?reg=46&cnt=5"   # Zustand und Phasenströme (0x2E)
curl -s http://<ip>/sysinfo                     # Abschnitt "modbus": Zähler ok/timeout/lrc_error ...
```

`/sysinfo` → `modbus.timeout` steigt, `ok` bleibt 0: Es kommt keine Antwort. Verkabelung (A/B
vertauscht?), Abschluss und Bias prüfen. `lrc_error` oder `format_error`: Störungen oder falsche
Baudrate/Parität.

## Test ohne Wallbox (Simulator)

`tools/abl_sim.py` antwortet auf einer seriellen Schnittstelle wie eine eMH1 (braucht `pyserial`).
Den UART des ESP-01 direkt an einen USB-Seriell-Adapter (z. B. ESP-Prog) hängen, ohne
RS-485-Transceiver (DE an GPIO0 bleibt dann ohne Wirkung):

```
tools/abl_sim.py /dev/ttyUSB1                          # antwortet auf alles, zeigt die Frames
tools/abl_sim.py /dev/ttyUSB1 --sleepy 3 --bad-lrc 3   # schlafende Box, jede 3. Antwort mit falscher LRC
tools/abl_sim.py /dev/ttyUSB1 --ev                     # Fahrzeug angesteckt: B2, lädt (C2) bei freigegebenem Strom
```

Achtung beim ESP-Prog: Linux setzt beim Öffnen des Ports kurz DTR/RTS, die Auto-Reset-Schaltung
startet den ESP-01 dann neu (danach wieder 20 s Taster-Fenster, `/evcc/*` antwortet so lange 503).

## Tests (Host)

Der Modbus-Code in `main/modbus/` (Frames bauen und prüfen) hat keine SDK-Abhängigkeit und wird
auf dem PC getestet:

```
cmake -S test -B build-test && cmake --build build-test && ctest --test-dir build-test --output-on-failure
```

## Webseite

Unter `http://<ip>/`: die Seite von chargee (Status mit Zustand, Phasenströmen und geschätzter
Leistung, Tasten 0/8/16 A, Timer), dazu die Grenze (nur Anzeige) und das Gerät. Einstellungen
(Grenze, Pause/Fortsetzen, WLAN, Neustart) gehen über die REST-API. Im Onboarding
(`http://192.168.4.1/`) zeigt die Seite nur die Befehle zum Setzen des WLANs.

Ändern: `html/index.html` bearbeiten, dann `html/convert.sh` ausführen. Das erzeugt
`main/index_htmlz.c` (deflate-komprimiert).

## Lizenz

GPL-2.0, siehe [LICENSE](LICENSE). Fremdkomponenten und deren Lizenzen stehen in
[THIRD_PARTY.md](THIRD_PARTY.md).
