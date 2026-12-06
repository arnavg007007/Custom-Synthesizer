// PolySynth - Arduino Uno controller
//
// Reads a MIDI keyboard, three waveform buttons and four ADSR pots, shows
// status on a 16x2 LCD, and forwards everything to the ESP32 sound engine
// over a SoftwareSerial link.
//
// Libraries: MIDI Library (FortySevenEffects), LiquidCrystal, SoftwareSerial.

#include <MIDI.h>
#include <SoftwareSerial.h>
#include <LiquidCrystal.h>

// ---------------------------------------------------------------------------
// Pins
// ---------------------------------------------------------------------------
const int NUM_BUTTONS = 3;
const int NUM_POTS = 4;
int buttonPins[NUM_BUTTONS] = { 8, 7, 6 };          // Sawtooth, Square, Triangle
int potPins[NUM_POTS] = { A3, A2, A1, A0 };         // Attack, Decay, Sustain, Release

const int rs = 12, en = 11, d4 = 5, d5 = 4, d6 = 3, d7 = 2;
LiquidCrystal lcd(rs, en, d4, d5, d6, d7);

MIDI_CREATE_DEFAULT_INSTANCE();                     // MIDI IN on hardware serial (D0)

SoftwareSerial link(9, 10);                         // RX = D9, TX = D10 -> ESP32 GPIO19
const long LINK_BAUD = 9600;

// ---------------------------------------------------------------------------
// Link protocol (must match synth_esp32.ino)
// 4-byte packets: [status][d1][d2][d3]. Status bytes have the top bit set,
// data bytes are 7-bit, so the receiver can always resynchronise.
// ---------------------------------------------------------------------------
const byte MSG_NOTE_ON  = 0x81;     // d1 = MIDI note, d2 = velocity
const byte MSG_NOTE_OFF = 0x82;     // d1 = MIDI note
const byte MSG_WAVE     = 0x83;     // d1 = 0 saw, 1 square, 2 triangle
const byte MSG_PARAM    = 0x84;     // d1 = param id, d2/d3 = 10-bit value (low 7 / high 3)

const int POT_THRESHOLD = 64;       // ignore pot jitter smaller than this

String potNames[NUM_POTS] = { "Attack", "Decay", "Sustain", "Release" };
String waveNames[NUM_BUTTONS] = { "Sawtooth", "Square", "Triangle" };

int potValues[NUM_POTS] = { 0, 0, 0, 0 };
bool buttonWasDown[NUM_BUTTONS] = { false, false, false };
int ledState = LOW;

void sendPacket(byte status, byte d1, byte d2, byte d3) {
  link.write(status);
  link.write(d1 & 0x7F);
  link.write(d2 & 0x7F);
  link.write(d3 & 0x7F);
}

void showNote(byte note, byte velocity) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(String(note) + " " + String(velocity));
}

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  for (int i = 0; i < NUM_BUTTONS; i++) pinMode(buttonPins[i], INPUT_PULLUP);
  for (int i = 0; i < NUM_POTS; i++) pinMode(potPins[i], INPUT);

  MIDI.begin(MIDI_CHANNEL_OMNI);
  link.begin(LINK_BAUD);
  lcd.begin(16, 2);
  lcd.print("PolySynth");
}

void loop() {
  // --- MIDI keyboard ---
  if (MIDI.read()) {
    byte note = MIDI.getData1();
    byte velocity = MIDI.getData2();
    switch (MIDI.getType()) {
      case midi::NoteOn:
        sendPacket(MSG_NOTE_ON, note, velocity, 0);
        ledState = HIGH;
        showNote(note, velocity);
        break;
      case midi::NoteOff:
        sendPacket(MSG_NOTE_OFF, note, 0, 0);
        ledState = LOW;
        showNote(note, velocity);
        break;
      default:
        break;
    }
  }
  digitalWrite(LED_BUILTIN, ledState);

  // --- Waveform buttons (active low, send once per press) ---
  for (int i = 0; i < NUM_BUTTONS; i++) {
    bool down = (digitalRead(buttonPins[i]) == LOW);
    if (down && !buttonWasDown[i]) {
      sendPacket(MSG_WAVE, i, 0, 0);
      lcd.clear();
      lcd.print(waveNames[i]);
    }
    buttonWasDown[i] = down;
  }

  // --- ADSR pots ---
  for (int i = 0; i < NUM_POTS; i++) {
    int v = analogRead(potPins[i]);                  // 0..1023
    if (abs(v - potValues[i]) > POT_THRESHOLD) {
      potValues[i] = v;
      sendPacket(MSG_PARAM, i, v & 0x7F, v >> 7);

      lcd.clear();
      lcd.setCursor(0, 0);
      lcd.print(potNames[i]);
      lcd.setCursor(0, 1);
      String bar = "";
      for (int j = 0; j < v / 64; j++) bar += (char)255;   // full-block glyph
      lcd.print(bar);
    }
  }
}
