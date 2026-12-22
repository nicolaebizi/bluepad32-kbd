# BLUEPAD+KBD — pentru Murmulator: tastatura, mouse si controller PS4 | [English below](#english)

Acest proiect este o COPIE EXTINSA a proiectului original
`Murmulator_Bluepad32_ESP32` (aflat in `proiecte_soft/blupad/`).
Proiectul original NU a fost modificat in niciun fel.

## Ce e nou fata de original

Originalul face doar: Bluetooth gamepad (Bluepad32) -> doua joystick-uri
Sinclair/NES pe LATCH(25)/CLOCK(26)/DATA0(27)/DATA1(33), open-drain.

Varianta aceasta pastreaza TOT ce avea originalul (comportament si pini
neschimbati) si adauga in plus iesiri de DISPOZITIV PS/2 (ESP32 se
comporta ca periferic, masina tint este host-ul):

1. **Tastatura PS/2** - orice tastatura Bluetooth conectata la ESP32
   (BLE HID) este emulata ca tastatura PS/2 cu scan code set 2:
   - make/break cu diff fata de poll-ul anterior (0xF0 = break,
     prefix 0xE0 pentru taste extinse: sageti, Home/End/PgUp/PgDn,
     keypad Enter si /, Ctrl/Alt drepte, GUI, PrintScreen, Pause).
   - tabel complet Set 2: litere, cifre, punctuatie, Enter=0x5A,
     Esc=0x76, Backspace=0x66, Tab=0x0D, Space=0x29, F1..F12,
     tastatura numerica, modificatori (Shift 0x12/0x59, Ctrl 0x14 /
     0xE0+0x14, Alt 0x11 / 0xE0+0x11 etc.).
   - buffer circular 128 octeti ca sa nu se piarda evenimente la
     apasari multiple; trimite continuu cat timp linia e libera.
   - taste apasate sub 10 simultan (limita structurii Bluepad32).
   - la deconectarea tastaturii BT se trimit break-uri pentru toate
     tastele ramase "apasate".

2. **Mouse PS/2** - orice mouse Bluetooth conectat (BLE HID):
   - dupa ce host-ul trimite 0xF4 (enable), trimite pachete de
     3 octeti la ~50 Hz doar cand exista miscare/schimbare butoane:
     byte0 = [ovY][ovX][signY][signX][1][M][R][L],
     byte1 = delta X (complement fata de 2),
     byte2 = delta Y (complement fata de 2; semnul este INVERSAT
     fata de Bluepad32, acolo +Y = jos, in PS/2 +Y = sus).
   - deltele se aduna intre pachete, clamp la ±127/pachet; daca suma
     depaseste ±127 se seteaza bitul de overflow (nu se pierde miscarea
     din pachetele urmatoare).
   - butoane: stanga/dreapta/mijloc (scroll wheel ignorat, pachet
     standard 3 octeti).

## Comenzi host->device suportate (ambele dispozitive)

- 0xFF (reset): ACK 0xFA, apoi 0xAA (self-test OK); reseteaza bufferul
  si starea (tastatura ramane cu scanning activ).
- 0xF4 (enable): ACK; tastatura: porneste trimiterea tastei;
  mouse: porneste streaming-ul pachetelor.
- 0xF5 (disable): ACK; opreste trimiterea (starea se pastreaza).
- 0xED (set LEDs): ACK, apoi ACK pentru byte-ul de LED-uri (ignorat).
- 0xF3 (typematic): ACK, apoi ACK pentru byte-ul de rata (ignorat).
- orice alta comanda (0xF6, 0xFE, 0xE6..0xE9 etc.): ACK.

Protectii de linie: daca host-ul tine CLK jos (inhibit) - se bufferizeaza
si nu se transmite; daca host-ul trage DATA jos cu CLK sus (request-to-
send) - transmisia in curs se abandoneaza si se trece la receptie
(comanda e ACK-uita, byte-ul ramane in buffer pentru retransmitere).

## Harta pini (NEW)

| Semnal ESP32   | GPIO | Nota                              |
|----------------|------|-----------------------------------|
| LATCH (NES)    | 25   | ne schimbat                       |
| CLOCK (NES)    | 26   | ne schimbat                       |
| DATA0 (NES 0)  | 27   | ne schimbat (Sinclair Left)       |
| DATA1 (NES 1)  | 33   | ne schimbat (Sinclair Right)      |
| KB_CLK         | 16   | tastatura PS/2, ceas (RX2)        |
| KB_DATA        | 17   | tastatura PS/2, date (TX2)        |
| MS_CLK         | 18   | mouse PS/2, ceas (nou)            |
| MS_DATA        | 19   | mouse PS/2, date (nou)            |
| LED            | 2    | ne schimbat (orice dispozitiv BT) |
| LED gamepad    | 4    | gamepad conectat (nou)            |
| LED tastatura  | 13   | tastatura conectata (nou)         |

Toate pinile PS/2 (16/17/18/19) sunt configurate OUTPUT_OPEN_DRAIN:
HIGH = pin eliberat, LOW = pinul este tras activ la masa. La idle liniile
sunt eliberate. La starea HIGH pinul plutesc, deci E OBLIGATORIU
pull-up extern la 3.3V (internal ~45k este activat doar ca rezerva).

## Cablaj

- 4 rezistente pull-up 4.7k de la 3.3V: cate una pe fiecare din
  cele 4 linii (KB_CLK, KB_DATA, MS_CLK, MS_DATA).
- Conectori PS/2 mini-DIN 6 pini (fata conectorului):
  - pin 1 = DATA, pin 3 = GND, pin 4 = VCC (+5V sau 3.3V conform
    host-ului), pin 5 = CLK.
  - conector PS/2 verde = tastatura -> GPIO16/17.
  - conector PS/2 mov = mouse -> GPIO18/19.
- ATENTIE: pull-up-urile trebuie la 3.3V (nivelurile logice ESP32),
  nu la 5V.
- GND comun intre ESP32 si masina tint (host).

## Build

    pio run

Firmware compilat: `.pio/build/esp32dev/firmware.bin`.

## Statut hardware

Hardware verificat: controller PS4 -> Murmulator (cale Dendy) si tastatura BT -> PS/2 (GP16/17 -> GP0/GP1 Murmulator 1.x). Mouse-ul PS/2 (GP18/19) e implementat si conform specificatiei — testul final pe hardware cu o masina cu port mouse PS/2.

Partea hardware este FINIZATA SI FUNCTIONALA: drumul gamepad -> Sinclair/NES (25/26/27/33) functioneaza la fel ca in firmware-ul original, iar tastatura BT -> PS/2 a fost testata pe Dendy/Murmulator. Timing-ul bit-bang (CLK ~14 kHz la transmitere, ACK la receptie) si semnul axei Y a mouse-ului sunt conform specificatiei PS/2.

Actualizare v1.1: intreruperea de CEAS a pad-ului a trecut de pe marginea descendenta pe marginea ASCENDENTA — corecteaza citirile cu un bit intarziate la host-uri rapide, de exemplu driverul PIO al pico-speccy (vezi release-ul v1.1).

## Legatura Murmulator 2.0 (pico-speccy)

Pe Murmulator 2.0 (m2p2) conectorul pad Dendy se leaga la ESP32 astfel: CLK -> GP20, LATCH -> GP21, DATA -> GP26/GP27 (schema: `12 DEC/CONEXIUNI-ESP32-MURMULATOR2.pdf`).

## Flash (esptool)

Imagine FULL (bootloader + partitii + firmware intr-un singur fisier),
o singura scriere de la offset 0x0:

    esptool.py --chip esp32 --port /dev/cu.usbserial-XXXX write_flash 0x0 BLUEPAD-KBD-FULL-rising.bin

- versiunea curenta v1.1: asset-ul release-ului v1.1, `BLUEPAD-KBD-FULL-rising.bin` (ceas pe marginea ascendenta);
- versiunea v1.0: folderul `12 DEC` din repo (`BLUEPAD-KBD-FULL-12dec.bin`, ceas pe marginea descendenta).

Alternativ, cele 3 componente separate: bootloader la 0x1000,
partitii la 0x8000, firmware la 0x10000.

## Licenta si credite

- Codul propriu al acestui proiect: licenta MIT (vezi fisierul `LICENSE`).
- [Bluepad32](https://github.com/ricardoquesada/bluepad32) de Ricardo Quesada (ricardoquesada), licenta MIT — biblioteca de conectare Bluetooth HID (controller PS4, tastatura, mouse).
- [Murmulator](https://murmulator.ru/) de Alex Ekb ([AlexEkb4ever](https://github.com/AlexEkb4ever)) — masina tint (ZX Spectrum / Dendy pe RP2350) catre care se emuleaza dispozitivele.
- Varianta originala de baza: proiectul `Murmulator_Bluepad32_ESP32` (aflat in `proiecte_soft/blupad/`), nemodificat.
- fruit-bat (pico-nespad) — referinta de timing pentru esantionarea pad-ului NES.

## Contact

Intrebari, probleme sau sugestii: deschideti un issue aici pe GitHub sau scrieti la bizonul66@yahoo.com.

---

## English

This project is an EXTENDED COPY of the original `Murmulator_Bluepad32_ESP32` project (located in `proiecte_soft/blupad/`). The original project has NOT been modified in any way.

### What is new compared to the original

The original only does: Bluetooth gamepad (Bluepad32) -> two Sinclair/NES joysticks on LATCH(25)/CLOCK(26)/DATA0(27)/DATA1(33), open-drain.

This variant keeps EVERYTHING the original had (behaviour and pins unchanged) and additionally adds PS/2 DEVICE outputs (the ESP32 acts as the peripheral; the target machine is the host):

1. **PS/2 keyboard** - any Bluetooth keyboard connected to the ESP32 (BLE HID) is emulated as a PS/2 keyboard using scan code set 2:
   - make/break with diff against the previous poll (0xF0 = break, 0xE0 prefix for extended keys: arrows, Home/End/PgUp/PgDn, keypad Enter and /, right Ctrl/Alt, GUI, PrintScreen, Pause).
   - complete Set 2 table: letters, digits, punctuation, Enter=0x5A, Esc=0x76, Backspace=0x66, Tab=0x0D, Space=0x29, F1..F12, numeric keypad, modifiers (Shift 0x12/0x59, Ctrl 0x14 / 0xE0+0x14, Alt 0x11 / 0xE0+0x11 etc.).
   - 128-byte circular buffer so events are not lost on multiple key presses; sends continuously while the line is free.
   - up to 10 keys held simultaneously (limit of the Bluepad32 structure).
   - when the BT keyboard disconnects, break codes are sent for all keys still "held".

2. **PS/2 mouse** - any Bluetooth mouse connected (BLE HID):
   - after the host sends 0xF4 (enable), it sends 3-byte packets at ~50 Hz only when there is movement/button change:
     byte0 = [ovY][ovX][signY][signX][1][M][R][L],
     byte1 = delta X (two's complement),
     byte2 = delta Y (two's complement; the sign is INVERTED compared to Bluepad32, where +Y = down, while in PS/2 +Y = up).
   - deltas accumulate between packets, clamped to ±127/packet; if the sum exceeds ±127 the overflow bit is set (movement is not lost from the following packets).
   - buttons: left/right/middle (scroll wheel ignored, standard 3-byte packet).

### Supported host->device commands (both devices)

- 0xFF (reset): ACK 0xFA, then 0xAA (self-test OK); resets the buffer and state (the keyboard keeps scanning active).
- 0xF4 (enable): ACK; keyboard: starts sending keystrokes; mouse: starts packet streaming.
- 0xF5 (disable): ACK; stops sending (state is preserved).
- 0xED (set LEDs): ACK, then ACK for the LED byte (ignored).
- 0xF3 (typematic): ACK, then ACK for the rate byte (ignored).
- any other command (0xF6, 0xFE, 0xE6..0xE9 etc.): ACK.

Line protections: if the host holds CLK low (inhibit) - data is buffered and not transmitted; if the host pulls DATA low with CLK high (request-to-send) - the transmission in progress is abandoned and reception starts (the command is ACKed, the byte stays in the buffer for retransmission).

### Pin map (NEW)

| ESP32 signal   | GPIO | Note                              |
|----------------|------|-----------------------------------|
| LATCH (NES)    | 25   | unchanged                         |
| CLOCK (NES)    | 26   | unchanged                         |
| DATA0 (NES 0)  | 27   | unchanged (Sinclair Left)         |
| DATA1 (NES 1)  | 33   | unchanged (Sinclair Right)        |
| KB_CLK         | 16   | PS/2 keyboard, clock (RX2)        |
| KB_DATA        | 17   | PS/2 keyboard, data (TX2)         |
| MS_CLK         | 18   | PS/2 mouse, clock (new)           |
| MS_DATA        | 19   | PS/2 mouse, data (new)            |
| LED            | 2    | unchanged (any BT device)         |
| LED gamepad    | 4    | gamepad connected (new)           |
| LED keyboard   | 13   | keyboard connected (new)          |

All PS/2 pins (16/17/18/19) are configured OUTPUT_OPEN_DRAIN: HIGH = pin released, LOW = the pin is actively pulled to ground. At idle the lines are released. In the HIGH state the pin floats, so an EXTERNAL pull-up to 3.3V is MANDATORY (the internal ~45k is enabled only as a backup).

### Wiring

- 4 pull-up resistors 4.7k to 3.3V: one on each of the 4 lines (KB_CLK, KB_DATA, MS_CLK, MS_DATA).
- PS/2 mini-DIN 6-pin connectors (front of the connector):
  - pin 1 = DATA, pin 3 = GND, pin 4 = VCC (+5V or 3.3V according to the host), pin 5 = CLK.
  - green PS/2 connector = keyboard -> GPIO16/17.
  - purple PS/2 connector = mouse -> GPIO18/19.
- WARNING: the pull-ups must go to 3.3V (ESP32 logic levels), not to 5V.
- GND common between the ESP32 and the target machine (host).

### Build

    pio run

Compiled firmware: `.pio/build/esp32dev/firmware.bin`.

### Hardware status

Verified on hardware: PS4 controller -> Murmulator (Dendy path) and BT keyboard -> PS/2 (GP16/17 -> GP0/GP1 on Murmulator 1.x). The PS/2 mouse (GP18/19) is implemented and per specification — the final hardware test on a machine with a PS/2 mouse port is still pending.

The hardware part is FINISHED AND WORKING: the gamepad -> Sinclair/NES path (25/26/27/33) works the same as in the original firmware, and the BT keyboard -> PS/2 was tested on Dendy/Murmulator. The bit-bang timing (CLK ~14 kHz on transmissions, ACK on reception) and the mouse Y-axis sign follow the PS/2 specification.

v1.1 update: the pad CLOCK interrupt was moved from the FALLING to the RISING edge — this fixes readings that are one bit late on fast hosts, for example the PIO driver of pico-speccy (see release v1.1).

### Murmulator 2.0 wiring note

On Murmulator 2.0 (m2p2) the Dendy pad connector is wired to the ESP32 as: CLK -> GP20, LATCH -> GP21, DATA -> GP26/GP27 (diagram: `12 DEC/CONEXIUNI-ESP32-MURMULATOR2.pdf`).

### Flash (esptool)

Full image (bootloader + partitions + firmware in a single file), one write from offset 0x0:

    esptool.py --chip esp32 --port /dev/cu.usbserial-XXXX write_flash 0x0 BLUEPAD-KBD-FULL-rising.bin

- current version v1.1: the v1.1 release asset, `BLUEPAD-KBD-FULL-rising.bin` (CLOCK on the rising edge);
- version v1.0: the `12 DEC` folder in the repo (`BLUEPAD-KBD-FULL-12dec.bin`, CLOCK on the falling edge).

Alternatively, the 3 separate components: bootloader at 0x1000, partitions at 0x8000, firmware at 0x10000.

### License and credits

- The project's own code: MIT license (see the `LICENSE` file).
- [Bluepad32](https://github.com/ricardoquesada/bluepad32) by Ricardo Quesada (ricardoquesada), MIT license — the Bluetooth HID connection library (PS4 controller, keyboard, mouse).
- [Murmulator](https://murmulator.ru/) by Alex Ekb ([AlexEkb4ever](https://github.com/AlexEkb4ever)) — the target machine (ZX Spectrum / Dendy on RP2350) the devices are emulated towards.
- Original base variant: the `Murmulator_Bluepad32_ESP32` project (located in `proiecte_soft/blupad/`), unmodified.
- fruit-bat (pico-nespad) — timing reference for NES pad sampling.

### Contact

Questions, problems or suggestions: open an issue here on GitHub, or write to bizonul66@yahoo.com.
