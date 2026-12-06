// PolySynth - ESP32 sound engine
//
// Receives note / waveform / envelope packets from the Arduino controller over
// UART, synthesizes up to 15 voices at 8 kHz and drives the two on-chip DACs
// as a differential output (GPIO25 = positive half, GPIO26 = negative half).
//
// Architecture:
//   loop()     : parses incoming packets and renders samples into a ring buffer.
//                It is the only code that touches voice state.
//   onTimer()  : 8 kHz timer ISR. Only pops one precomputed sample and writes
//                the DACs - no floating point or shared synth state in the ISR.
//
// Target: Arduino-ESP32 core 3.x (timerBegin(frequency) API).

#include <math.h>

// ---------------------------------------------------------------------------
// Pins and constants
// ---------------------------------------------------------------------------
#define LINK_RX     19      // from Arduino controller TX (3.3 V level!)
#define LINK_TX     21
#define LINK_BAUD   9600
#define DAC_POS     25
#define DAC_NEG     26
#define LED_PIN     2

#define SAMPLE_RATE 8000
const int   MAX_VOICES   = 15;
const int   MAX_HARMONIC = 3;          // CPU budget per voice
const float TWO_PI_F     = 6.2831853f;

// ---------------------------------------------------------------------------
// Link protocol (must match controller_arduino.ino)
// 4-byte packets: [status][d1][d2][d3]. Status bytes have the top bit set,
// data bytes never do, so the receiver resynchronises on the next status
// byte if anything is lost.
// ---------------------------------------------------------------------------
const uint8_t MSG_NOTE_ON  = 0x81;     // d1 = MIDI note, d2 = velocity
const uint8_t MSG_NOTE_OFF = 0x82;     // d1 = MIDI note
const uint8_t MSG_WAVE     = 0x83;     // d1 = 0 saw, 1 square, 2 triangle
const uint8_t MSG_PARAM    = 0x84;     // d1 = param id, d2/d3 = 10-bit value (low 7 / high 3)

const uint8_t PARAM_ATTACK  = 0;
const uint8_t PARAM_DECAY   = 1;
const uint8_t PARAM_SUSTAIN = 2;
const uint8_t PARAM_RELEASE = 3;

enum WaveShape { SAWTOOTH, SQUARE, TRIANGLE };
enum EnvStage  { ENV_OFF, ENV_ATTACK, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE };

struct Voice {
  float phase = 0;
  float frequency = 0;
  int noteIndex = -1;
  WaveShape waveShape = SQUARE;

  EnvStage envStage = ENV_OFF;
  float envTime = 0;
  float mod = 0;
  float curve = 5.0f;
  float amp = 1.0f;                    // from note velocity

  float filter = 0.2f;
  float depth = 0.5f;
  float prev = 0;
};

Voice voices[MAX_VOICES];

// Envelope settings shared by all voices (set by the pots), in samples
float attackSamples  = 0.2f * SAMPLE_RATE;
float decaySamples   = 0.1f * SAMPLE_RATE;
float sustainLevel   = 0.7f;
float releaseSamples = 0.2f * SAMPLE_RATE;
WaveShape currentShape = SQUARE;

HardwareSerial link(1);
hw_timer_t* timer = NULL;

// ---------------------------------------------------------------------------
// Audio ring buffer: loop() produces, timer ISR consumes (single core).
// ---------------------------------------------------------------------------
const uint32_t RING_SIZE = 256;        // power of two, 32 ms at 8 kHz
volatile uint8_t ringPos[RING_SIZE];
volatile uint8_t ringNeg[RING_SIZE];
volatile uint32_t ringHead = 0;        // written only by loop()
volatile uint32_t ringTail = 0;        // written only by the ISR

void IRAM_ATTR onTimer() {
  uint32_t t = ringTail;
  if (t == ringHead) {                 // underrun: output silence
    dacWrite(DAC_POS, 0);
    dacWrite(DAC_NEG, 0);
    return;
  }
  dacWrite(DAC_POS, ringPos[t]);
  dacWrite(DAC_NEG, ringNeg[t]);
  ringTail = (t + 1) & (RING_SIZE - 1);
}

// ---------------------------------------------------------------------------
// Synthesis
// ---------------------------------------------------------------------------
float noteToFrequency(int note) {
  return 440.0f * powf(2.0f, (note - 69) / 12.0f);
}

void noteOn(int note, int velocity) {
  for (int v = 0; v < MAX_VOICES; v++) {
    Voice& voice = voices[v];
    if (voice.envStage == ENV_OFF) {
      voice.frequency = noteToFrequency(note);
      voice.noteIndex = note;
      voice.waveShape = currentShape;
      voice.envStage = ENV_ATTACK;
      voice.envTime = 0;
      voice.mod = 0;
      voice.phase = 0;
      voice.prev = 0;
      voice.amp = velocity / 127.0f;
      return;
    }
  }
  // All voices busy: note is dropped.
}

void noteOff(int note) {
  for (int v = 0; v < MAX_VOICES; v++) {
    Voice& voice = voices[v];
    if (voice.noteIndex == note && voice.envStage != ENV_OFF &&
        voice.envStage != ENV_RELEASE) {
      voice.envStage = ENV_RELEASE;
      voice.envTime = 0;
    }
  }
}

float processVoice(Voice& synth) {
  synth.envTime += 1.0f;

  if (synth.envStage == ENV_ATTACK) {
    float t = synth.envTime / attackSamples;
    synth.mod = (1.0f - expf(-synth.curve * t)) / (1.0f - expf(-synth.curve));
    if (t >= 1.0f) {
      synth.envStage = ENV_DECAY;
      synth.envTime = 0;
    }
  } else if (synth.envStage == ENV_DECAY) {
    float t = synth.envTime / decaySamples;
    synth.mod = sustainLevel + (1.0f - sustainLevel) * expf(-synth.curve * t);
    if (t >= 1.0f) {
      synth.envStage = ENV_SUSTAIN;
      synth.envTime = 0;
    }
  } else if (synth.envStage == ENV_SUSTAIN) {
    synth.mod = sustainLevel;
  } else if (synth.envStage == ENV_RELEASE) {
    float t = synth.envTime / releaseSamples;
    synth.mod = synth.mod * expf(-synth.curve / releaseSamples);
    if (t >= 1.0f) {
      synth.envStage = ENV_OFF;
      synth.mod = 0;
      return 0.0f;
    }
  }

  float phaseInc = TWO_PI_F * synth.frequency / SAMPLE_RATE;

  // Never sum harmonics above Nyquist (4 kHz) - they would alias.
  int maxHarmonic = (int)((SAMPLE_RATE / 2.0f) / synth.frequency);
  if (maxHarmonic > MAX_HARMONIC) maxHarmonic = MAX_HARMONIC;

  float osc = 0.0f;
  switch (synth.waveShape) {
    case SAWTOOTH:
      for (int k = 1; k <= maxHarmonic; k++)
        osc += (1.0f / k) * sinf(synth.phase * k);
      break;
    case SQUARE:
      for (int k = 1; k <= maxHarmonic; k += 2)
        osc += (1.0f / k) * sinf(synth.phase * k);
      break;
    case TRIANGLE:
      for (int k = 1; k <= maxHarmonic; k += 2)
        osc += (1.0f / (k * k)) * sinf(synth.phase * k);
      break;
  }

  float currentSample = osc * 0.15f * synth.mod * synth.amp;

  float alpha = synth.filter + (synth.mod * synth.depth);
  if (alpha > 0.99f) alpha = 0.99f;
  float fsample = alpha * currentSample + (1.0f - alpha) * synth.prev;
  synth.prev = fsample;

  synth.phase += phaseInc;
  if (synth.phase > TWO_PI_F) synth.phase -= TWO_PI_F;

  return fsample;
}

float renderSample() {
  float sample = 0.0f;
  for (int v = 0; v < MAX_VOICES; v++) {
    if (voices[v].envStage == ENV_OFF) continue;
    sample += processVoice(voices[v]);
  }
  sample *= 0.3f;
  if (sample > 1.0f) sample = 1.0f;
  if (sample < -1.0f) sample = -1.0f;
  return sample;
}

// Render until the ring buffer is full.
void fillAudio() {
  while (true) {
    uint32_t h = ringHead;
    uint32_t next = (h + 1) & (RING_SIZE - 1);
    if (next == ringTail) return;      // full

    float s = renderSample();
    uint8_t code = (uint8_t)(fabsf(s) * 255.0f);
    ringPos[h] = (s >= 0.0f) ? code : 0;
    ringNeg[h] = (s >= 0.0f) ? 0 : code;
    ringHead = next;                   // publish after the data is written
  }
}

// ---------------------------------------------------------------------------
// Link parser
// ---------------------------------------------------------------------------
uint8_t packet[4];
int packetLen = 0;

float potToSamples(int value, float maxSeconds) {
  float s = (value / 1023.0f) * maxSeconds * SAMPLE_RATE;
  return (s < 1.0f) ? 1.0f : s;        // never divide by zero in the envelope
}

void handlePacket() {
  uint8_t status = packet[0];
  int d1 = packet[1];

  if (status == MSG_NOTE_ON) {
    if (packet[2] == 0) {              // velocity 0 means note off in MIDI
      noteOff(d1);
    } else {
      noteOn(d1, packet[2]);
      digitalWrite(LED_PIN, HIGH);
    }
  } else if (status == MSG_NOTE_OFF) {
    noteOff(d1);
    digitalWrite(LED_PIN, LOW);
  } else if (status == MSG_WAVE) {
    if (d1 <= TRIANGLE) {
      currentShape = (WaveShape)d1;
      for (int v = 0; v < MAX_VOICES; v++) voices[v].waveShape = currentShape;
    }
  } else if (status == MSG_PARAM) {
    int value = packet[2] | (packet[3] << 7);          // 0..1023
    switch (d1) {
      case PARAM_ATTACK:  attackSamples  = potToSamples(value, 2.0f); break;
      case PARAM_DECAY:   decaySamples   = potToSamples(value, 1.0f); break;
      case PARAM_SUSTAIN: sustainLevel   = value / 1023.0f;           break;
      case PARAM_RELEASE: releaseSamples = potToSamples(value, 2.0f); break;
      default: break;
    }
  }
}

// Non-blocking: consumes whatever bytes have arrived.
void readLink() {
  while (link.available() > 0) {
    uint8_t b = (uint8_t)link.read();
    if (b & 0x80) {                    // status byte: start a new packet
      packet[0] = b;
      packetLen = 1;
    } else if (packetLen > 0) {        // data byte
      packet[packetLen++] = b;
      if (packetLen == 4) {
        handlePacket();
        packetLen = 0;
      }
    }                                  // stray data byte with no status: ignore
  }
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  link.begin(LINK_BAUD, SERIAL_8N1, LINK_RX, LINK_TX);
  pinMode(LED_PIN, OUTPUT);

  fillAudio();                         // pre-fill before audio starts

  timer = timerBegin(1000000);         // 1 MHz timer tick
  timerAttachInterrupt(timer, &onTimer);
  timerAlarm(timer, 1000000 / SAMPLE_RATE, true, 0);   // fire every 125 us
  timerStart(timer);
}

void loop() {
  readLink();
  fillAudio();
}
