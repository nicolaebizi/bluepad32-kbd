# Murmulator Bluepad32 ESP32 - varianta +KBD (tastatura + mouse PS/2)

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

| Semnal ESP32   | GPIO | Nota                          |
|----------------|------|-------------------------------|
| KB_CLK         | 16   | tastatura PS/2, ceas (nou)    |
| KB_DATA        | 17   | tastatura PS/2, date (nou)    |
| MS_CLK         | 18   | mouse PS/2, ceas (nou)        |
| MS_DATA        | 19   | mouse PS/2, date (nou)        |
| LATCH (NES)    | 25   | ne schimbat                   |
| CLOCK (NES)    | 26   | ne schimbat                   |
| DATA0 (NES 0)  | 27   | ne schimbat (Sinclair Left)   |
| DATA1 (NES 1)  | 33   | ne schimbat (Sinclair Right)  |
| LED            | 2    | ne schimbat                   |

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

## Build

    pio run

Firmware compilat: `.pio/build/esp32dev/firmware.bin`.

## Statut hardware

Hardware verificat: controller PS4 -> Murmulator (cale Dendy) si tastatura BT -> PS/2 (GP16/17 -> GP0/GP1 Murmulator). Mouse-ul PS/2 (GP18/19) e implementat si conform specificatiei — testul final pe hardware cu o masina cu port mouse PS/2.

Partea hardware este FINIZATA SI FUNCTIONALA: drumul gamepad -> Sinclair/NES (25/26/27/33) functioneaza la fel ca in firmware-ul original, iar tastatura BT -> PS/2 a fost testata pe Dendy/Murmulator. Timing-ul bit-bang (CLK ~14 kHz la transmitere, ACK la receptie) si semnul axei Y a mouse-ului sunt conform specificatiei PS/2.

## Licenta si credite

- Codul propriu al acestui proiect: licenta MIT (vezi fisierul `LICENSE`).
- [Bluepad32](https://github.com/ricardoquesada/bluepad32) de Ricardo Quesada (ricardoquesada), licenta MIT — biblioteca de conectare Bluetooth HID (controller PS4, tastatura, mouse).
- [Murmulator](https://murmulator.ru/) de Alex Ekb ([AlexEkb4ever](https://github.com/AlexEkb4ever)) — masina tint (ZX Spectrum / Dendy pe RP2350) catre care se emuleaza dispozitivele.
- Varianta originala de baza: proiectul `Murmulator_Bluepad32_ESP32` (aflat in `proiecte_soft/blupad/`), nemodificat.
