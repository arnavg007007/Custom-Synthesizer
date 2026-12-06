#include "synth_engine.h"

#include <cmath>

namespace polysynth {

// ---------------------------------------------------------------------------
// EQ filter coefficients (first-order RC approximations)
// ---------------------------------------------------------------------------
static const float FC_BASS = 400.0f;     // bass band: below ~400 Hz
static const float FC_TREBLE = 4000.0f;  // treble band: above ~4 kHz

// Low-pass:  y[n] = a*x[n] + (1-a)*y[n-1],          a = wc*dt
// High-pass: y[n] = a*(y[n-1] + x[n] - x[n-1]),      a = 1 / (1 + wc*dt)
static const float ALPHA_LPF = TWO_PI * FC_BASS / SAMPLE_RATE;
static const float ALPHA_HPF = 1.0f / (1.0f + (TWO_PI * FC_TREBLE / SAMPLE_RATE));

// Mid band = LPF at 4 kHz followed by HPF at 400 Hz
static const float ALPHA_BPF_LPF = TWO_PI * FC_TREBLE / SAMPLE_RATE;
static const float ALPHA_BPF_HPF = 1.0f / (1.0f + (TWO_PI * FC_BASS / SAMPLE_RATE));

float noteToFrequency(float base, int semitones) {
    return base * std::pow(2.0f, semitones / 12.0f);
}

// ---------------------------------------------------------------------------
// Delay
// ---------------------------------------------------------------------------
void Delay::init(int delaySamples, float fb, float wet) {
    feedback = fb;
    wetLevel = wet;
    for (int i = 0; i < BUFFER_SIZE; i++) buffer[i] = 0.0f;
    writeIndex = 0;
    readIndex = (writeIndex - delaySamples + BUFFER_SIZE) % BUFFER_SIZE;
}

// ---------------------------------------------------------------------------
// EventQueue (SPSC). Producer owns `head`, consumer owns `tail`.
// ---------------------------------------------------------------------------
bool EventQueue::push(const Event& e) {
    unsigned h = head.load(std::memory_order_relaxed);
    unsigned next = (h + 1) & (CAPACITY - 1);
    if (next == tail.load(std::memory_order_acquire)) return false;   // full
    events[h] = e;
    head.store(next, std::memory_order_release);   // publish the event
    return true;
}

bool EventQueue::pop(Event& e) {
    unsigned t = tail.load(std::memory_order_relaxed);
    if (t == head.load(std::memory_order_acquire)) return false;      // empty
    e = events[t];
    tail.store((t + 1) & (CAPACITY - 1), std::memory_order_release);
    return true;
}

// ---------------------------------------------------------------------------
// SynthEngine
// ---------------------------------------------------------------------------
SynthEngine::SynthEngine() {
    delay.init((int)(0.5f * SAMPLE_RATE), 0.3f, 0.3f);
}

bool SynthEngine::postNoteOn(int note, float frequency) {
    Event e = { EVENT_NOTE_ON, note, frequency, currentShape };
    return queue.push(e);
}

bool SynthEngine::postNoteOff(int note) {
    Event e = { EVENT_NOTE_OFF, note, 0.0f, currentShape };
    return queue.push(e);
}

bool SynthEngine::postWaveShape(WaveShape shape) {
    Event e = { EVENT_SET_WAVE, -1, 0.0f, shape };
    return queue.push(e);
}

void SynthEngine::drainEvents() {
    Event e;
    while (queue.pop(e)) {
        switch (e.type) {
            case EVENT_NOTE_ON:  noteOn(e.note, e.frequency); break;
            case EVENT_NOTE_OFF: noteOff(e.note); break;
            case EVENT_SET_WAVE: setWaveShape(e.shape); break;
        }
    }
}

void SynthEngine::noteOn(int note, float frequency) {
    // Take the first free voice. If all voices are busy, the note is dropped.
    for (int v = 0; v < MAX_VOICES; v++) {
        Voice& voice = voices[v];
        if (voice.envStage == ENV_OFF) {
            voice.frequency = frequency;
            voice.noteIndex = note;
            voice.waveShape = currentShape;
            voice.envStage = ENV_ATTACK;
            voice.envTime = 0;
            voice.mod = 0;
            voice.phase = 0;
            voice.phase2 = 0;
            return;
        }
    }
}

void SynthEngine::noteOff(int note) {
    for (int v = 0; v < MAX_VOICES; v++) {
        Voice& voice = voices[v];
        if (voice.noteIndex == note && voice.envStage != ENV_OFF &&
            voice.envStage != ENV_RELEASE) {
            voice.envStage = ENV_RELEASE;
            voice.envTime = 0;
        }
    }
}

void SynthEngine::setWaveShape(WaveShape shape) {
    currentShape = shape;
    for (int v = 0; v < MAX_VOICES; v++) voices[v].waveShape = shape;
}

int SynthEngine::activeVoices() const {
    int n = 0;
    for (int v = 0; v < MAX_VOICES; v++)
        if (voices[v].envStage != ENV_OFF) n++;
    return n;
}

float SynthEngine::processVoice(Voice& synth) {
    synth.envTime += 1.0f;

    // --- ADSR envelope (exponential segments) ---
    if (synth.envStage == ENV_ATTACK) {
        float t = synth.envTime / synth.attack;
        synth.mod = (1.0f - std::exp(-synth.curve * t)) / (1.0f - std::exp(-synth.curve));
        if (t >= 1.0f) {
            synth.envStage = ENV_DECAY;
            synth.envTime = 0;
        }
    }
    else if (synth.envStage == ENV_DECAY) {
        float t = synth.envTime / synth.decay;
        synth.mod = synth.sustain + (1.0f - synth.sustain) * std::exp(-synth.curve * t);
        if (t >= 1.0f) {
            synth.envStage = ENV_SUSTAIN;
            synth.envTime = 0;
        }
    }
    else if (synth.envStage == ENV_SUSTAIN) {
        synth.mod = synth.sustain;
    }
    else if (synth.envStage == ENV_RELEASE) {
        float t = synth.envTime / synth.release;
        synth.mod = synth.mod * std::exp(-synth.curve / synth.release);
        if (t >= 1.0f) {
            synth.envStage = ENV_OFF;
            synth.mod = 0;
            return 0.0f;
        }
    }

    // --- Vibrato LFO ---
    synth.lfoPhase += TWO_PI * synth.lfoFreq / SAMPLE_RATE;
    if (synth.lfoPhase > TWO_PI) synth.lfoPhase -= TWO_PI;
    float vibrato = 1.0f + synth.lfoDepth * std::sin(synth.lfoPhase);

    // --- Oscillators: band-limited additive synthesis ---
    float currentFreq = synth.frequency * vibrato;
    float currentFreq2 = currentFreq * synth.detune;

    float phaseIncrement = TWO_PI * currentFreq / SAMPLE_RATE;
    float phaseIncrement2 = TWO_PI * currentFreq2 / SAMPLE_RATE;

    // Only sum harmonics below Nyquist (prevents aliasing)
    int maxHarmonic = (int)((SAMPLE_RATE / 2.0f) / currentFreq2);

    float osc1 = 0.0f;
    float osc2 = 0.0f;

    switch (synth.waveShape) {
        case SAWTOOTH:   // all harmonics, 1/k
            for (int k = 1; k <= maxHarmonic; k++) {
                osc1 += (1.0f / k) * std::sin(synth.phase * k);
                osc2 += (1.0f / k) * std::sin(synth.phase2 * k);
            }
            break;
        case SQUARE:     // odd harmonics, 1/k
            for (int k = 1; k <= maxHarmonic; k += 2) {
                osc1 += (1.0f / k) * std::sin(synth.phase * k);
                osc2 += (1.0f / k) * std::sin(synth.phase2 * k);
            }
            break;
        case TRIANGLE:   // odd harmonics, 1/k^2
            for (int k = 1; k <= maxHarmonic; k += 2) {
                osc1 += (1.0f / (k * k)) * std::sin(synth.phase * k);
                osc2 += (1.0f / (k * k)) * std::sin(synth.phase2 * k);
            }
            break;
    }

    float currentSample = (osc1 + osc2) * 0.15f * synth.mod;

    // --- Envelope-tracking low-pass: filter opens as the note gets louder ---
    float alpha = synth.filter + (synth.mod * synth.depth);
    if (alpha > 0.99f) alpha = 0.99f;

    float fsample = alpha * currentSample + (1.0f - alpha) * synth.prev;
    synth.prev = fsample;

    // --- Advance phases ---
    synth.phase += phaseIncrement;
    if (synth.phase > TWO_PI) synth.phase -= TWO_PI;

    synth.phase2 += phaseIncrement2;
    if (synth.phase2 > TWO_PI) synth.phase2 -= TWO_PI;

    return fsample;
}

float SynthEngine::processMaster(float sample) {
    // --- Soft-clip drive ---
    float drive = 1.0f;
    float odsample = std::tanh(sample * drive) / std::tanh(drive);

    // --- Cabinet simulation (one-pole low-pass) ---
    float cabalpha = 0.2f;
    float cabsample = cabalpha * odsample + (1.0f - cabalpha) * cabPrev;
    cabPrev = cabsample;
    sample = cabsample;

    // --- 3-band EQ ---
    float bassOut = ALPHA_LPF * sample + (1.0f - ALPHA_LPF) * eqBassPrev;
    eqBassPrev = bassOut;

    float trebleOut = ALPHA_HPF * (eqTreblePrev + sample - eqTrebleSamplePrev);
    eqTreblePrev = trebleOut;
    eqTrebleSamplePrev = sample;

    float midLpfOut = ALPHA_BPF_LPF * sample + (1.0f - ALPHA_BPF_LPF) * eqMidLpfPrev;
    eqMidLpfPrev = midLpfOut;

    float midOut = ALPHA_BPF_HPF * (eqMidHpfPrev + midLpfOut - eqMidSamplePrev);
    eqMidHpfPrev = midOut;
    eqMidSamplePrev = midLpfOut;

    sample = (bassOut * eqLowGain) + (midOut * eqMidGain) + (trebleOut * eqHighGain);

    // --- Master volume + feedback delay ---
    float dry = 0.3f * sample;
    float out = dry + delay.wetLevel * delay.buffer[delay.readIndex];

    delay.buffer[delay.writeIndex] = dry + delay.feedback * delay.buffer[delay.readIndex];
    delay.writeIndex = (delay.writeIndex + 1) % Delay::BUFFER_SIZE;
    delay.readIndex = (delay.readIndex + 1) % Delay::BUFFER_SIZE;

    return out;
}

void SynthEngine::render(float* out, unsigned long frames) {
    drainEvents();

    for (unsigned long i = 0; i < frames; i++) {
        float sample = 0.0f;
        for (int v = 0; v < MAX_VOICES; v++) {
            if (voices[v].envStage == ENV_OFF) continue;
            sample += processVoice(voices[v]);
        }
        out[i] = processMaster(sample);
    }
}

} // namespace polysynth
