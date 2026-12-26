
#include <Arduino.h>
#include <Bluepad32.h>
#include "driver/gpio.h"

// =====================================================================
// UART BRIDGE (build 25 dec 2026)
// USE_UART_BRIDGE = 1: ESP32 = punte USB<->UART pe GPIO 18/19.
//   TX2 = GPIO18 -> M2 GP1 (RX-ul tablei)
//   RX2 = GPIO19 <- M2 GP0 (TX-ul tablei, consola debug pico-speccy)
//   Baud: 115200 8N1. Fallback-ul PS/2 mouse (proprietarul 18/19) este
//   dezactivat in acest build; tastatura PS/2 (16/17) ramane neatinsa.
// USE_UART_BRIDGE = 0: comportamentul vechi (mouse fallback PS/2 pe 18/19).
// =====================================================================
#define USE_UART_BRIDGE 1

// ESP32 DevKit V1 <-> Murmulator / Pico
static constexpr int PIN_LATCH = 25;
static constexpr int PIN_CLOCK = 26;

// NES 0 -> Pico GP16 -> Sinclair Left
static constexpr int PIN_DATA0 = 27;

// NES 1 -> Pico GP17 -> Sinclair Right
static constexpr int PIN_DATA1 = 33;

static constexpr int PIN_LED = 2;

// LED-uri de status separate (build 12 dec 2026, versiunea 2)
// GPIO 2  = "orice" dispozitiv BT conectat (gamepad/tastatura/mouse)
// GPIO 4  = gamepad conectat (ex. PS4)
// GPIO 13 = tastatura conectata
static constexpr int LED_CTRL_PIN = 4;
static constexpr int LED_KBD_PIN = 13;

// Controllers conectate (partajat: gamepad-uri pentru Sinclair + KB/mouse BT)
static ControllerPtr controllers[BP32_MAX_GAMEPADS] = {};

// =====================================================================
// PS/2 DEVICE EMULATION (ESP32 = periferic, masina tint = host)
// =====================================================================
// KB: CLK = GPIO16, DATA = GPIO17
// MS: CLK = GPIO18, DATA = GPIO19
// Toate pinile sunt open-drain: OUTPUT_OPEN_DRAIN, HIGH = linie eliberata
// (trasa la sus de pull-up extern 4.7k la 3.3V; internal pull-up ~45k
// activat ca rezerva). Pinii se "ataca" doar scriind LOW.
static constexpr int PIN_KB_CLK = 16;
static constexpr int PIN_KB_DATA = 17;
static constexpr int PIN_MS_CLK = 18;
static constexpr int PIN_MS_DATA = 19;

// ---------------------------------------------------------------------
// Buffer circular pentru octeti de transmis
// ---------------------------------------------------------------------
struct Ps2Ring {
    uint8_t buf[128];
    uint8_t head;  // pozitie de citit (pop)
    uint8_t tail;  // pozitie de scris (push)
};

static inline void ringClear(Ps2Ring* r) { r->head = 0; r->tail = 0; }

static inline bool ringPush(Ps2Ring* r, uint8_t v) {
    uint8_t next = (uint8_t)((r->tail + 1) % sizeof(r->buf));
    if (next == r->head) return false;  // plin -> se pierde cel mai nou
    r->buf[r->tail] = v;
    r->tail = next;
    return true;
}

static inline bool ringPeek(Ps2Ring* r, uint8_t* v) {
    if (r->head == r->tail) return false;
    *v = r->buf[r->head];
    return true;
}

static inline void ringPop(Ps2Ring* r) {
    r->head = (uint8_t)((r->head + 1) % sizeof(r->buf));
}

// ---------------------------------------------------------------------
// Stare dispozitiv PS/2 (una pentru tastatura, una pentru mouse)
// ---------------------------------------------------------------------
struct Ps2Device {
    int clkPin;
    int dataPin;
    Ps2Ring tx;
    bool scanning;    // KB: trimitere taste activa (implicit DA, ca la tastaturile reale)
    bool enabled;     // MS: streaming pachete activ (implicit NU, asteapta 0xF4)
    uint8_t expectArg; // 0 = asteapta comanda; altfel = comanda care asteapta byte-ul 2 (0xED/0xF3)
};

static Ps2Device ps2Kb;
static Ps2Device ps2Ms;

// Modificatori / starea mouse-ului
static uint8_t kbPrev[32];      // bitmap 256 biti: taste apasate la poll-ul anterior
static bool prevPrtSc = false;
static bool prevPause = false;
static ControllerPtr msCtl = nullptr;
static int32_t msSumX = 0;      // sumare delta X (spatiu Bluepad32: + = dreapta)
static int32_t msSumY = 0;      // sumare delta Y (spatiu Bluepad32: + = jos)
static uint16_t msLastButtons = 0;
static uint32_t msLastTick = 0;

// Fallback mouse: cand NU exista mouse BT conectat, stick-ul stang al
// primului gamepad alimenteaza ACELASI acumulator (msSumX/msSumY) si
// aceeasi transmisie PS/2. Mouse-ul real are prioritate (fara mixing).
// axisX()/axisY() din Bluepad32: [-511, +512], +X = dreapta, +Y = JOS
// (aceeasi conventie ca deltaY-ul mouse-ului; negarea PS/2 o face
// ps2MouseBuildPacket prin py = -msSumY).
static ControllerPtr msFbCtl = nullptr;  // gamepad-ul folosit ca fallback
static bool msFbPrev = false;            // starea precedenta (mesaj o singura data)

// Divizor stick -> count-uri PS/2, aplicat la tick-ul de 50 Hz al pachetului:
// 512 / 20 ≈ 25 count-uri per tick de 20 ms (~1250 counts/s la deviere
// completa) -> senzatie de mouse real, fara overflow (campul PS/2 e +/-127).
static constexpr int MS_FALLBACK_DIV = 20;
static constexpr int MS_FALLBACK_DEADZONE = 48;  // ~9% din cursa stick-ului

static inline int32_t clampi32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

// ---------------------------------------------------------------------
// Initializare pini open-drain
// ---------------------------------------------------------------------
static void ps2PinInit(int pin) {
    pinMode(pin, OUTPUT_OPEN_DRAIN);
    digitalWrite(pin, HIGH);  // eliberat; trasa la sus de pull-up extern/intern
    gpio_pullup_en((gpio_num_t)pin);  // pull-up intern ~45k ca rezerva
}

static void ps2Idle(Ps2Device* d) {
    digitalWrite(d->clkPin, HIGH);   // eliberat (transmisie posibila)
    digitalWrite(d->dataPin, HIGH);  // eliberat
}

static void ps2Init(Ps2Device* d, int clkPin, int dataPin, bool scanningDefault) {
    d->clkPin = clkPin;
    d->dataPin = dataPin;
    ringClear(&d->tx);
    d->scanning = scanningDefault;
    d->enabled = false;
    d->expectArg = 0;
    ps2PinInit(clkPin);
    ps2PinInit(dataPin);
    ps2Idle(d);
}

// ---------------------------------------------------------------------
// Transmisie device->host: start(0) + 8 biti LSB-first + paritate impara
// + stop(1). Dispozitivul genereaza ceasul: DATA se stabileste cu ceasul
// sus, apoi CLK se trage jos (host-ul esantioneaza pe frontul de coborare).
// Ritm: ~20+35+15 us/bit ≈ 14 kHz.
// Returneaza true doar daca byte-ul a plecat complet.
// ---------------------------------------------------------------------
static bool ps2SendByte(Ps2Device* d, uint8_t b) {
    const uint8_t ones = (uint8_t)__builtin_popcount(b);
    const uint8_t parity = (ones & 1) ? 0 : 1;  // paritate impara

    // biti: 0=start, 1..8=data LSB->MSB, 9=paritate, 10=stop(1)
    uint8_t bits[11];
    bits[0] = 0;
    for (int i = 0; i < 8; i++) bits[1 + i] = (b >> i) & 1;
    bits[9] = parity;
    bits[10] = 1;

    // eliberam DATA ca sa putem detecta corect RTS la inceput
    digitalWrite(d->dataPin, HIGH);
    delayMicroseconds(5);

    const uint32_t t0 = millis();

    for (int i = 0; i < 11; i++) {
        // Host inhiba (CLK jos)? nu transmitem
        if (digitalRead(d->clkPin) == LOW) {
            digitalWrite(d->dataPin, HIGH);
            return false;
        }
        // RTS (DATA jos cu CLK sus) doar inainte de primul bit;
        // in mijlocul byte-ului DATA jos poate fi bitul nostru 0
        if (i == 0 && digitalRead(d->dataPin) == LOW) {
            return false;  // host cere sa trimitem -> abandonam
        }

        digitalWrite(d->dataPin, bits[i] ? HIGH : LOW);
        delayMicroseconds(20);       // DATA stabilizata cu ceas sus
        digitalWrite(d->clkPin, LOW);   // front de coborare: host esantioneaza
        delayMicroseconds(35);
        digitalWrite(d->clkPin, HIGH);  // eliberam ceasul
        delayMicroseconds(15);

        if (millis() - t0 > 20) {
            digitalWrite(d->dataPin, HIGH);
            return false;
        }
    }

    digitalWrite(d->dataPin, HIGH);  // eliberam DATA intre byte-i
    delayMicroseconds(60);           // pauza inter-byte
    return true;
}

// ---------------------------------------------------------------------
// Receptie host->device. Conditie: RTS deja detectat (CLK sus, DATA jos).
// Dispozitivul genereaza ceasul: host-ul pune bitii cat timp CLK e jos,
// dispozitivul esantioneaza pe frontul de urcare. 11 biti (start + 8
// data LSB-first + paritate + stop), apoi ACK: DATA jos + un puls de
// ceas in plus. Timeout-uri scurte ca sa nu blochezi bucla la infinit.
// ---------------------------------------------------------------------
static bool ps2ReceiveByte(Ps2Device* d, uint8_t* out) {
    // asteptam host-ul sa termine faza de inhibit (CLK jos), max 10 ms
    uint32_t t0 = millis();
    while (digitalRead(d->clkPin) == LOW) {
        if (millis() - t0 > 10) return false;
    }

    uint8_t b = 0;
    for (int i = 0; i < 11; i++) {
        digitalWrite(d->clkPin, LOW);
        delayMicroseconds(40);
        const uint8_t bit = digitalRead(d->dataPin) ? 1 : 0;  // host-ul a fixat bitul
        digitalWrite(d->clkPin, HIGH);                        // front de urcare: esantionare
        delayMicroseconds(40);
        if (i >= 1 && i <= 8) b |= (uint8_t)(bit << (i - 1));
        if (millis() - t0 > 30) return false;
    }

    // ACK: tragem DATA jos si generam un puls de ceas suplimentar
    digitalWrite(d->dataPin, LOW);
    delayMicroseconds(20);
    digitalWrite(d->clkPin, LOW);
    delayMicroseconds(40);
    digitalWrite(d->clkPin, HIGH);
    delayMicroseconds(40);
    digitalWrite(d->dataPin, HIGH);  // eliberam
    delayMicroseconds(20);

    *out = b;
    return true;
}

// ---------------------------------------------------------------------
// Procesare comenzi host->device
// ---------------------------------------------------------------------
static void ps2ProcessCommand(Ps2Device* d, uint8_t cmd, bool isKb) {
    // al doilea byte al unei comenzi cu argument (0xED / 0xF3)
    if (d->expectArg != 0) {
        d->expectArg = 0;
        // (byte-ul primit - LED-uri / rata tipematica - este ignorat)
        ps2SendByte(d, 0xFA);
        return;
    }

    switch (cmd) {
        case 0xFF:  // reset
            ringClear(&d->tx);
            d->expectArg = 0;
            if (isKb) {
                d->scanning = true;
                memset(kbPrev, 0, sizeof(kbPrev));
                prevPrtSc = false;
                prevPause = false;
            } else {
                d->enabled = false;
                msLastButtons = 0;
                msSumX = 0;
                msSumY = 0;
            }
            ps2SendByte(d, 0xFA);  // ACK
            delayMicroseconds(200);
            ps2SendByte(d, 0xAA);  // self-test OK
            break;

        case 0xF4:  // enable scanning / enable data reporting
            ps2SendByte(d, 0xFA);
            if (isKb) d->scanning = true;
            else d->enabled = true;
            break;

        case 0xF5:  // disable scanning / disable data reporting
            ps2SendByte(d, 0xFA);
            if (isKb) d->scanning = false;
            else d->enabled = false;
            break;

        case 0xED:  // set LEDs -> urmeaza inca un byte
        case 0xF3:  // set typematic rate -> urmeaza inca un byte
            ps2SendByte(d, 0xFA);
            d->expectArg = cmd;
            break;

        default:
            // 0xF6 (defaults), 0xFE (resend), 0xE6..0xE9 etc. -> doar ACK
            ps2SendByte(d, 0xFA);
            break;
    }
}

// ---------------------------------------------------------------------
// Service un dispozitiv: intai comenzi host->device, apoi transmitere
// din buffer (max 3 byte-i per apel ca sa nu monopolizam bucla).
// ---------------------------------------------------------------------
static void ps2Service(Ps2Device* d, bool isKb) {
    // RTS: host-ul vrea sa trimita o comanda (CLK sus + DATA jos)
    if (digitalRead(d->clkPin) == HIGH && digitalRead(d->dataPin) == LOW) {
        uint8_t cmd;
        if (ps2ReceiveByte(d, &cmd)) {
            ps2ProcessCommand(d, cmd, isKb);
        } else {
            ps2Idle(d);  // fail-safe: eliberam liniile
        }
        return;
    }

    // Host inhiba: bufferizam, nu transmitem
    if (digitalRead(d->clkPin) == LOW) return;

    for (int n = 0; n < 3; n++) {
        if (digitalRead(d->clkPin) == LOW) return;  // inhibit intre byte-i
        uint8_t b;
        if (!ringPeek(&d->tx, &b)) return;
        if (!ps2SendByte(d, b)) return;  // abandonat -> se retrimite mai tarziu
        ringPop(&d->tx);
    }
}

// ---------------------------------------------------------------------
// Mapare HID usage (Bluepad32 KeyboardKey) -> PS/2 Set 2 make code.
// ext=1 -> codul e extins (prefix 0xE0 la make, 0xE0 0xF0 la break).
// ---------------------------------------------------------------------
struct KeyMap {
    uint8_t usage;
    uint8_t ext;
    uint8_t make;
};

static const KeyMap keyMap[] = {
    // litere
    {0x04, 0, 0x1C}, {0x05, 0, 0x32}, {0x06, 0, 0x21}, {0x07, 0, 0x23},
    {0x08, 0, 0x24}, {0x09, 0, 0x2B}, {0x0A, 0, 0x34}, {0x0B, 0, 0x33},
    {0x0C, 0, 0x43}, {0x0D, 0, 0x3B}, {0x0E, 0, 0x42}, {0x0F, 0, 0x4B},
    {0x10, 0, 0x3A}, {0x11, 0, 0x31}, {0x12, 0, 0x44}, {0x13, 0, 0x4D},
    {0x14, 0, 0x15}, {0x15, 0, 0x2D}, {0x16, 0, 0x1B}, {0x17, 0, 0x2C},
    {0x18, 0, 0x3C}, {0x19, 0, 0x2A}, {0x1A, 0, 0x1D}, {0x1B, 0, 0x22},
    {0x1C, 0, 0x35}, {0x1D, 0, 0x1A},
    // cifre 1..9,0
    {0x1E, 0, 0x16}, {0x1F, 0, 0x1E}, {0x20, 0, 0x26}, {0x21, 0, 0x25},
    {0x22, 0, 0x2E}, {0x23, 0, 0x36}, {0x24, 0, 0x3D}, {0x25, 0, 0x3E},
    {0x26, 0, 0x46}, {0x27, 0, 0x45},
    // control + punctuatie
    {0x28, 0, 0x5A},  // Enter
    {0x29, 0, 0x76},  // Esc
    {0x2A, 0, 0x66},  // Backspace
    {0x2B, 0, 0x0D},  // Tab
    {0x2C, 0, 0x29},  // Space
    {0x2D, 0, 0x4E},  // - _
    {0x2E, 0, 0x55},  // = +
    {0x2F, 0, 0x54},  // [ {
    {0x30, 0, 0x5B},  // ] }
    {0x31, 0, 0x5D},  // \ |
    {0x33, 0, 0x4C},  // ; :
    {0x34, 0, 0x52},  // ' "
    {0x35, 0, 0x0E},  // ` ~
    {0x36, 0, 0x41},  // , <
    {0x37, 0, 0x49},  // . >
    {0x38, 0, 0x4A},  // / ?
    {0x39, 0, 0x58},  // CapsLock
    // F1..F12
    {0x3A, 0, 0x05}, {0x3B, 0, 0x06}, {0x3C, 0, 0x04}, {0x3D, 0, 0x0C},
    {0x3E, 0, 0x03}, {0x3F, 0, 0x0B}, {0x40, 0, 0x83}, {0x41, 0, 0x0A},
    {0x42, 0, 0x01}, {0x43, 0, 0x09}, {0x44, 0, 0x78}, {0x45, 0, 0x07},
    // Insert/Home/PgUp/Del/End/PgDn + sageti (extinse)
    {0x49, 1, 0x70},  // Insert
    {0x4A, 1, 0x6C},  // Home
    {0x4B, 1, 0x7D},  // PgUp
    {0x4C, 1, 0x71},  // Delete
    {0x4D, 1, 0x69},  // End
    {0x4E, 1, 0x7A},  // PgDn
    {0x4F, 1, 0x74},  // Right
    {0x50, 1, 0x6B},  // Left
    {0x51, 1, 0x72},  // Down
    {0x52, 1, 0x75},  // Up
    // keypad
    {0x53, 0, 0x77},  // NumLock
    {0x54, 1, 0x4A},  // KP /
    {0x55, 0, 0x7C},  // KP *
    {0x56, 0, 0x7B},  // KP -
    {0x57, 0, 0x79},  // KP +
    {0x58, 1, 0x5A},  // KP Enter
    {0x59, 0, 0x6F},  // KP 1
    {0x5A, 0, 0x72},  // KP 2
    {0x5B, 0, 0x7A},  // KP 3
    {0x5C, 0, 0x6B},  // KP 4
    {0x5D, 0, 0x73},  // KP 5
    {0x5E, 0, 0x74},  // KP 6
    {0x5F, 0, 0x6C},  // KP 7
    {0x60, 0, 0x75},  // KP 8
    {0x61, 0, 0x7D},  // KP 9
    {0x62, 0, 0x70},  // KP 0
    {0x63, 0, 0x71},  // KP .
    {0x64, 0, 0x61},  // \ (non-US)
    {0x65, 1, 0x2F},  // Application
    // modificatori
    {0xE0, 0, 0x14},  // Left Ctrl
    {0xE1, 0, 0x12},  // Left Shift
    {0xE2, 0, 0x11},  // Left Alt
    {0xE3, 1, 0x1F},  // Left GUI
    {0xE4, 1, 0x14},  // Right Ctrl
    {0xE5, 0, 0x59},  // Right Shift
    {0xE6, 1, 0x11},  // Right Alt (AltGr)
    {0xE7, 1, 0x27},  // Right GUI
};
static const size_t keyMapCount = sizeof(keyMap) / sizeof(keyMap[0]);

static inline bool bitGet(const uint8_t* map, uint8_t usage) {
    return map[usage >> 3] & (1 << (usage & 7));
}

static inline void kbBitSet(uint8_t* map, uint8_t usage, bool v) {
    if (v) map[usage >> 3] |= (uint8_t)(1 << (usage & 7));
    else map[usage >> 3] &= (uint8_t)~(1 << (usage & 7));
}

// taste speciale cu secvente multiple
static void enqueuePrtScMake(void) {
    ringPush(&ps2Kb.tx, 0xE0); ringPush(&ps2Kb.tx, 0x12);
    ringPush(&ps2Kb.tx, 0xE0); ringPush(&ps2Kb.tx, 0x7C);
}
static void enqueuePrtScBreak(void) {
    ringPush(&ps2Kb.tx, 0xE0); ringPush(&ps2Kb.tx, 0xF0); ringPush(&ps2Kb.tx, 0x7C);
    ringPush(&ps2Kb.tx, 0xE0); ringPush(&ps2Kb.tx, 0xF0); ringPush(&ps2Kb.tx, 0x12);
}
static void enqueuePauseMake(void) {
    ringPush(&ps2Kb.tx, 0xE1); ringPush(&ps2Kb.tx, 0x14); ringPush(&ps2Kb.tx, 0x77);
    ringPush(&ps2Kb.tx, 0xE1); ringPush(&ps2Kb.tx, 0xF0); ringPush(&ps2Kb.tx, 0x14);
    ringPush(&ps2Kb.tx, 0xF0); ringPush(&ps2Kb.tx, 0x77);
}

// ---------------------------------------------------------------------
// Diferenta de taste fata de poll-ul anterior -> make/break Set 2
// ---------------------------------------------------------------------
static void ps2KeyboardDiff(ControllerPtr kb) {
    const bool have = (kb != nullptr);

    for (size_t i = 0; i < keyMapCount; i++) {
        const KeyMap* e = &keyMap[i];
        const bool cur = have && kb->isKeyPressed((KeyboardKey)e->usage);
        const bool prev = bitGet(kbPrev, e->usage);
        if (cur == prev) continue;
        kbBitSet(kbPrev, e->usage, cur);

        if (!ps2Kb.scanning) continue;  // starea se tine la zi, dar nu se trimite

        if (e->ext) {
            if (!ringPush(&ps2Kb.tx, 0xE0)) continue;
        }
        if (!cur) {
            if (!ringPush(&ps2Kb.tx, 0xF0)) continue;  // break prefix
        }
        ringPush(&ps2Kb.tx, e->make);
    }

    // PrintScreen (0x46) si Pause (0x48): secvente speciale
    const bool curPrt = have && kb->isKeyPressed((KeyboardKey)0x46);
    if (curPrt != prevPrtSc) {
        prevPrtSc = curPrt;
        if (ps2Kb.scanning) {
            if (curPrt) enqueuePrtScMake();
            else enqueuePrtScBreak();
        }
    }
    const bool curPause = have && kb->isKeyPressed((KeyboardKey)0x48);
    if (curPause && !prevPause) {
        prevPause = true;
        if (ps2Kb.scanning) enqueuePauseMake();  // nu are break separat
    } else if (!curPause && prevPause) {
        prevPause = false;
    }
}

// ---------------------------------------------------------------------
// Mouse: acumulare delta intre pachete + construire pachet la ~50 Hz
// ---------------------------------------------------------------------
static void ps2MouseAccum(ControllerPtr ms) {
    if (!ms->hasData()) return;  // fara date noi, delta e depasit (stale)
    msSumX = clampi32(msSumX + ms->deltaX(), -2048, 2048);
    msSumY = clampi32(msSumY + ms->deltaY(), -2048, 2048);
}

// ---------------------------------------------------------------------
// Fallback: stick-ul stang al gamepad-ului -> count-uri mouse.
// Apelat la tick-ul de 50 Hz (acelasi tick la care se construieste
// pachetul), ca sa nu depindem de jitter-ul buclei principale.
// Semnul Y NU se inverseaza aici: axisY(+ = jos) coincide cu conventia
// deltaY a mouse-ului; py = -msSumY din buildPacket face conversia.
// ---------------------------------------------------------------------
static void ps2MouseFallbackAccum(ControllerPtr gp) {
    int32_t ax = gp->axisX();
    int32_t ay = gp->axisY();
    if (ax > -MS_FALLBACK_DEADZONE && ax < MS_FALLBACK_DEADZONE) ax = 0;
    if (ay > -MS_FALLBACK_DEADZONE && ay < MS_FALLBACK_DEADZONE) ay = 0;
    msSumX = clampi32(msSumX + ax / MS_FALLBACK_DIV, -2048, 2048);
    msSumY = clampi32(msSumY + ay / MS_FALLBACK_DIV, -2048, 2048);
}

static void ps2MouseBuildPacket(void) {
    if (!ps2Ms.enabled) return;

    uint16_t btns;
    if (msCtl != nullptr) {
        // mouse real conectat: prioritate, fallback ignorat
        if (!msCtl->isConnected()) return;
        btns = (uint16_t)(msCtl->buttons() &
            (UNI_MOUSE_BUTTON_LEFT | UNI_MOUSE_BUTTON_RIGHT | UNI_MOUSE_BUTTON_MIDDLE));
    } else if (msFbCtl != nullptr) {
        // fallback: butoanele gamepad-ului pe ACELASI biti ca la mouse real
        if (!msFbCtl->isConnected()) return;
        btns = (uint16_t)((msFbCtl->a() ? UNI_MOUSE_BUTTON_LEFT   : 0) |
                          (msFbCtl->b() ? UNI_MOUSE_BUTTON_RIGHT  : 0) |
                          (msFbCtl->x() ? UNI_MOUSE_BUTTON_MIDDLE : 0));
    } else {
        return;
    }

    const int32_t x = msSumX;          // Bluepad32: + = dreapta (ca in PS/2)
    const int32_t py = -msSumY;        // Bluepad32: + = jos; PS/2: + = sus
    msSumX = 0;
    msSumY = 0;

    const bool ovX = (x > 127 || x < -127);
    const bool ovY = (py > 127 || py < -127);
    const int32_t xc = clampi32(x, -127, 127);
    const int32_t yc = clampi32(py, -127, 127);

    const bool changed = (xc != 0) || (yc != 0) || (btns != msLastButtons);
    if (!changed) return;  // nimic de raportat

    // byte0: [ovY][ovX][signY][signX][1][M][R][L]
    const uint8_t b0 = (uint8_t)(0x08 |
        ((ovY ? 1u : 0u) << 7) |
        ((ovX ? 1u : 0u) << 6) |
        ((yc < 0 ? 1u : 0u) << 5) |
        ((xc < 0 ? 1u : 0u) << 4) |
        ((btns & UNI_MOUSE_BUTTON_MIDDLE) ? 0x04u : 0u) |
        ((btns & UNI_MOUSE_BUTTON_RIGHT) ? 0x02u : 0u) |
        ((btns & UNI_MOUSE_BUTTON_LEFT) ? 0x01u : 0u));

    ringPush(&ps2Ms.tx, b0);
    ringPush(&ps2Ms.tx, (uint8_t)(xc & 0xFF));
    ringPush(&ps2Ms.tx, (uint8_t)(yc & 0xFF));
    msLastButtons = btns;
}

// ---------------------------------------------------------------------
// Ciclu PS/2 complet, apelat din loop()
// ---------------------------------------------------------------------
static void ps2Update() {
    // gasim tastatura, mouse si (pentru fallback) gamepad conectate prin BT
    ControllerPtr kb = nullptr;
    msCtl = nullptr;
    msFbCtl = nullptr;
    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        ControllerPtr ctl = controllers[i];
        if (!ctl || !ctl->isConnected()) continue;
        if (kb == nullptr && ctl->isKeyboard()) kb = ctl;
        else if (msCtl == nullptr && ctl->isMouse()) msCtl = ctl;
        if (msFbCtl == nullptr && ctl->isGamepad()) msFbCtl = ctl;
    }

    // mesaj o singura data la schimbarea starii fallback-ului
    const bool fbActive = (msCtl == nullptr && msFbCtl != nullptr);
    if (fbActive != msFbPrev) {
        msFbPrev = fbActive;
        if (fbActive) {
            Serial.println("[KICK] mouse fallback: PS4 stick -> PS/2 mouse");
        } else if (msCtl != nullptr) {
            Serial.println("[KICK] mouse fallback: off (real mouse connected)");
        } else {
            Serial.println("[KICK] mouse fallback: off");
        }
    }

    // daca tastatura s-a deconectat, tastele ratacesc in starea "apasat"
    // -> kb==nullptr face diff-ul sa emita break-uri pentru toate
    ps2KeyboardDiff(kb);

    if (msCtl != nullptr) ps2MouseAccum(msCtl);

    const uint32_t now = millis();
    if (now - msLastTick >= 20) {  // ~50 Hz
        msLastTick = now;
        // fallback doar daca NU e mouse real conectat (mouse-ul real castiga)
        if (msCtl == nullptr && msFbCtl != nullptr) ps2MouseFallbackAccum(msFbCtl);
        ps2MouseBuildPacket();
    }

    ps2Service(&ps2Kb, true);
#if !USE_UART_BRIDGE
    ps2Service(&ps2Ms, false);  // mouse: dezactivat in build-ul UART bridge
#endif
}

// =====================================================================
// Sectiunea originala: Sinclair/NES dual joystick (NEAMODIFICATA)
// =====================================================================
static volatile uint8_t nesState0 = 0xFF;
static volatile uint8_t nesState1 = 0xFF;
static volatile uint8_t bitIndex = 0;

// Actualizeaza iesirile DATA
static void IRAM_ATTR setDataBits(uint8_t index) {
    const uint8_t state0 = nesState0;
    const uint8_t state1 = nesState1;

    const int level0 =
        (index < 8 && !(state0 & (1U << index))) ? 0 : 1;

    const int level1 =
        (index < 8 && !(state1 & (1U << index))) ? 0 : 1;

    gpio_set_level((gpio_num_t)PIN_DATA0, level0);
    gpio_set_level((gpio_num_t)PIN_DATA1, level1);
}

// Inceput transfer
void IRAM_ATTR onLatch() {
    bitIndex = 0;
    setDataBits(0);
}

// Urmatorul bit
void IRAM_ATTR onClock() {
    if (bitIndex < 8) {
        bitIndex++;
    }

    setDataBits(bitIndex);
}

// Citire DualShock 4
static void updateNESState() {
    uint8_t state0 = 0xFF;
    uint8_t state1 = 0xFF;

    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        ControllerPtr ctl = controllers[i];

        if (!ctl || !ctl->isConnected() || !ctl->isGamepad()) {
            continue;
        }

        const uint8_t d = ctl->dpad();

        // NES 0 - Sinclair Left: D-pad, L1 = FIRE
        if (d & DPAD_UP)    state0 &= ~(1U << 4);
        if (d & DPAD_DOWN)  state0 &= ~(1U << 5);
        if (d & DPAD_LEFT)  state0 &= ~(1U << 6);
        if (d & DPAD_RIGHT) state0 &= ~(1U << 7);
        if (ctl->r1())      state0 &= ~(1U << 0);

        // NES 1 - Sinclair Right: butoane frontale, R1 = FIRE
        if (ctl->y()) state1 &= ~(1U << 4); // Triangle -> Up
        if (ctl->a()) state1 &= ~(1U << 5); // Cross -> Down
        if (ctl->x()) state1 &= ~(1U << 6); // Square -> Left
        if (ctl->b()) state1 &= ~(1U << 7); // Circle -> Right
        if (ctl->l1()) state1 &= ~(1U << 0);
    }

    nesState0 = state0;
    nesState1 = state1;
}

// Clasa dispozitivului (pentru debug serial)
static const char* deviceClassName(ControllerPtr ctl) {
    if (ctl->isGamepad())   return "gamepad";
    if (ctl->isKeyboard())  return "tastatura";
    if (ctl->isMouse())     return "mouse";
    return "necunoscut";
}

// Recalculeaza cele 3 LED-uri din starea controllers[]:
// GPIO 2 = orice dispozitiv conectat; GPIO 4 = gamepad; GPIO 13 = tastatura
static void updateLedStatus() {
    int nGamepads = 0;
    int nKeyboards = 0;
    int nAny = 0;

    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        ControllerPtr ctl = controllers[i];
        if (!ctl || !ctl->isConnected()) continue;
        nAny++;
        if (ctl->isGamepad()) nGamepads++;
        else if (ctl->isKeyboard()) nKeyboards++;
        // mouse-ul doar aprinde LED-ul "orice" (GPIO 2)
    }

    digitalWrite(LED_CTRL_PIN, nGamepads ? HIGH : LOW);
    digitalWrite(LED_KBD_PIN, nKeyboards ? HIGH : LOW);
    digitalWrite(PIN_LED, nAny ? HIGH : LOW);
}

// Controller conectat
static void onConnectedController(ControllerPtr ctl) {
    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        if (controllers[i] == nullptr) {
            controllers[i] = ctl;
            Serial.printf("[BT] conectat: %s\r\n", deviceClassName(ctl));
            updateLedStatus();
            return;
        }
    }
}

// Controller deconectat
static void onDisconnectedController(ControllerPtr ctl) {
    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        if (controllers[i] == ctl) {
            controllers[i] = nullptr;
            Serial.printf("[BT] deconectat: %s\r\n", deviceClassName(ctl));
        }
    }
    updateLedStatus();
}

void setup() {
    Serial.begin(115200);  // pentru mesajele de debug la connect/disconnect

    pinMode(PIN_LED, OUTPUT);
    digitalWrite(PIN_LED, LOW);

    // LED-uri de status separate: pornesc stinse
    pinMode(LED_CTRL_PIN, OUTPUT);
    digitalWrite(LED_CTRL_PIN, LOW);
    pinMode(LED_KBD_PIN, OUTPUT);
    digitalWrite(LED_KBD_PIN, LOW);

    pinMode(PIN_LATCH, INPUT);
    pinMode(PIN_CLOCK, INPUT);

    pinMode(PIN_DATA0, OUTPUT_OPEN_DRAIN);
    pinMode(PIN_DATA1, OUTPUT_OPEN_DRAIN);

    digitalWrite(PIN_DATA0, HIGH);
    digitalWrite(PIN_DATA1, HIGH);

    attachInterrupt(
        digitalPinToInterrupt(PIN_LATCH),
        onLatch,
        RISING
    );

    attachInterrupt(
        digitalPinToInterrupt(PIN_CLOCK),
        onClock,
        RISING  // RISING: DATA updates right after the CLK rising edge — pico-speccy samples ~8 us after the rise (6 us CLK high + 1-2 us after the fall), giving the 2-5 us ESP32 ISR latency enough margin; CLONE-ROMANESTI samples ~22 us after the falling edge — still compatible
    );

#if USE_UART_BRIDGE
    // UART bridge: UART2 = consola debug a M2-ului, 115200 8N1
    // RX2 = GPIO19 <- M2 GP0 (TX-ul tablei), TX2 = GPIO18 -> M2 GP1 (RX-ul tablei)
    Serial2.begin(115200, SERIAL_8N1, /*rx*/ 19, /*tx*/ 18);

    // PS/2: doar tastatura (16/17). Mouse-ul PS/2 este dezactivat:
    // pinii 18/19 apartin acum UART2, deci NU initializam ps2Ms.
    ps2Init(&ps2Kb, PIN_KB_CLK, PIN_KB_DATA, true);  // tastatura: scanning activ implicit
#else
    // PS/2 device emulation: tastatura + mouse
    ps2Init(&ps2Kb, PIN_KB_CLK, PIN_KB_DATA, true);   // tastatura: scanning activ implicit
    ps2Init(&ps2Ms, PIN_MS_CLK, PIN_MS_DATA, false);  // mouse: asteapta 0xF4
#endif

    // Bluepad32: API cu doua argumente
    BP32.setup(
        &onConnectedController,
        &onDisconnectedController
    );

    BP32.enableVirtualDevice(false);
    BP32.enableBLEService(false);
}

void loop() {
#if USE_UART_BRIDGE
    // ---- UART bridge: punte bidirectionala, non-blocking ----
    // M2 -> Mac: debug-ul pico-speccy (GP0 -> GPIO19) iese pe USB (CH340)
    while (Serial2.available()) {
        Serial.write((uint8_t)Serial2.read());
    }
    // Mac -> M2: byte-ii de la consola Mac merg spre GP1 (GPIO18).
    // Comanda 'f' (forget BT pairings) ramane functionala, ca inainte;
    // restul byte-ilor NU sunt consumati, ci forward-ati spre M2.
    // [KICK]/[BT] scriu DOAR pe Serial (TX catre Mac) si nu intra
    // niciodata pe Serial2, deci nu ajung la M2.
    while (Serial.available()) {
        int c = Serial.read();
        if (c == 'f' || c == 'F') {
            BP32.forgetBluetoothKeys();
            Serial.println("[KICK] BT pairings forgotten — re-pair all devices");
        } else if (c >= 0) {
            Serial2.write((uint8_t)c);
        }
    }
#else
    // serial commands: 'f' = forget all BT pairings (frees the 4 controller slots)
    if (Serial.available()) {
        int c = Serial.read();
        if (c == 'f' || c == 'F') {
            BP32.forgetBluetoothKeys();
            Serial.println("[KICK] BT pairings forgotten — re-pair all devices");
        }
    }
#endif

    BP32.update();
    updateNESState();

    // PS/2: taste + mouse
    ps2Update();

    // LED-uri de status (refresc si in loop, ca sa nu depindem doar de callback-uri)
    updateLedStatus();

    delay(2);
}
