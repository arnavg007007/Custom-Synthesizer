// PolySynth - polyphonic additive synthesizer engine.
//
// The engine is platform-independent: it knows nothing about audio devices or
// keyboards. A front end (src/main.cpp) feeds it note events and pulls samples.
//
// Threading model:
//   - The UI/input thread only calls the post*() functions, which push events
//     into a lock-free single-producer/single-consumer queue.
//   - The audio thread only calls render(), which drains that queue and is the
//     sole owner of all voice and effect state.
//   - The direct noteOn()/noteOff()/setWaveShape() calls are for single-threaded
//     use (offline rendering, tests).
#pragma once

#include <atomic>

namespace polysynth {

const int SAMPLE_RATE = 44100;
const int MAX_VOICES = 15;
const float TWO_PI = 6.283185307179586f;

enum EnvStage { ENV_OFF, ENV_ATTACK, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE };
enum WaveShape { SAWTOOTH, SQUARE, TRIANGLE };

struct Voice {
    // Two detuned oscillators per voice
    float phase = 0.0f;
    float phase2 = 0.0f;
    float frequency = 0.0f;
    int noteIndex = -1;
    WaveShape waveShape = TRIANGLE;
    float detune = 1.01f;

    // ADSR envelope (times in samples)
    EnvStage envStage = ENV_OFF;
    float envTime = 0.0f;
    float mod = 0.0f;           // current envelope level
    float curve = 5.0f;         // exponential curvature
    float attack = 0.2f * SAMPLE_RATE;
    float decay = 0.1f * SAMPLE_RATE;
    float sustain = 0.7f;
    float release = 0.2f * SAMPLE_RATE;

    // Envelope-tracking one-pole low-pass filter
    float filter = 0.2f;        // base coefficient
    float depth = 0.5f;         // how much the envelope opens the filter
    float prev = 0.0f;

    // Vibrato LFO
    float lfoPhase = 0.0f;
    float lfoFreq = 5.0f;
    float lfoDepth = 0.01f;
};

// Feedback echo with a fixed 1-second circular buffer.
struct Delay {
    static const int BUFFER_SIZE = SAMPLE_RATE;
    float feedback = 0.3f;
    float wetLevel = 0.3f;
    float buffer[BUFFER_SIZE] = {0};
    int writeIndex = 0;
    int readIndex = 0;

    void init(int delaySamples, float fb, float wet);
};

enum EventType { EVENT_NOTE_ON, EVENT_NOTE_OFF, EVENT_SET_WAVE };

struct Event {
    EventType type;
    int note;
    float frequency;
    WaveShape shape;
};

// Lock-free single-producer / single-consumer ring buffer.
// One slot is always left empty to tell "full" apart from "empty".
class EventQueue {
public:
    static const unsigned CAPACITY = 256;   // must be a power of two

    bool push(const Event& e);              // producer thread only
    bool pop(Event& e);                     // consumer thread only

private:
    Event events[CAPACITY];
    std::atomic<unsigned> head{0};          // next slot to write
    std::atomic<unsigned> tail{0};          // next slot to read
};

class SynthEngine {
public:
    SynthEngine();

    // Thread-safe (UI thread). Return false if the event queue is full.
    bool postNoteOn(int note, float frequency);
    bool postNoteOff(int note);
    bool postWaveShape(WaveShape shape);

    // Audio thread: fills `frames` mono float samples.
    void render(float* out, unsigned long frames);

    // Single-threaded direct control (offline rendering / tests).
    void noteOn(int note, float frequency);
    void noteOff(int note);
    void setWaveShape(WaveShape shape);

    int activeVoices() const;
    const Voice& voice(int i) const { return voices[i]; }

private:
    void drainEvents();
    float processVoice(Voice& v);
    float processMaster(float sample);

    Voice voices[MAX_VOICES];
    WaveShape currentShape = TRIANGLE;
    EventQueue queue;
    Delay delay;

    // Cabinet simulation (one-pole low-pass)
    float cabPrev = 0.0f;

    // 3-band EQ gains
    float eqLowGain = 1.2f;
    float eqMidGain = 1.0f;
    float eqHighGain = 2.8f;

    // 3-band EQ filter states: y[n-1] and x[n-1]
    float eqBassPrev = 0.0f;
    float eqTreblePrev = 0.0f;
    float eqTrebleSamplePrev = 0.0f;
    float eqMidLpfPrev = 0.0f;
    float eqMidHpfPrev = 0.0f;
    float eqMidSamplePrev = 0.0f;
};

// Equal-temperament frequency `semitones` above `base`.
float noteToFrequency(float base, int semitones);

} // namespace polysynth
