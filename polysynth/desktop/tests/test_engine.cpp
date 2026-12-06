// Minimal self-checking tests for the synth engine (no framework needed).
// Run with `ctest` or directly: ./test_engine

#include <cmath>
#include <cstdio>

#include "synth_engine.h"

using namespace polysynth;

static int failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                    \
        }                                                                  \
    } while (0)

static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

// Engines are static: each holds a 1 s delay buffer.
static SynthEngine eSilence, eEnvelope, eVoices, eQueue, eStress, eRetrigger;
static float buf[SAMPLE_RATE];

static void renderSamples(SynthEngine& e, int n) {
    while (n > 0) {
        int chunk = n > 512 ? 512 : n;
        e.render(buf, chunk);
        n -= chunk;
    }
}

static void testFrequency() {
    printf("noteToFrequency\n");
    CHECK(near(noteToFrequency(440.0f, 0), 440.0f, 1e-3f));
    CHECK(near(noteToFrequency(440.0f, 12), 880.0f, 1e-2f));
    CHECK(near(noteToFrequency(440.0f, 3), 523.25f, 1e-2f));
}

static void testSilenceWhenIdle() {
    printf("idle engine outputs silence\n");
    eSilence.render(buf, 1024);
    bool allZero = true;
    for (int i = 0; i < 1024; i++) if (buf[i] != 0.0f) allZero = false;
    CHECK(allZero);
}

static void testEnvelope() {
    printf("ADSR reaches sustain and returns to OFF after release\n");
    eEnvelope.noteOn(0, 440.0f);
    CHECK(eEnvelope.voice(0).envStage == ENV_ATTACK);

    // attack (0.2 s) + decay (0.1 s) + margin
    renderSamples(eEnvelope, (int)(0.35f * SAMPLE_RATE));
    CHECK(eEnvelope.voice(0).envStage == ENV_SUSTAIN);
    CHECK(near(eEnvelope.voice(0).mod, 0.7f, 1e-4f));

    eEnvelope.noteOff(0);
    CHECK(eEnvelope.voice(0).envStage == ENV_RELEASE);
    renderSamples(eEnvelope, (int)(0.2f * SAMPLE_RATE) + 2);
    CHECK(eEnvelope.voice(0).envStage == ENV_OFF);
    CHECK(eEnvelope.activeVoices() == 0);
}

static void testVoiceLimit() {
    printf("voice allocation caps at MAX_VOICES\n");
    for (int n = 0; n < MAX_VOICES + 3; n++) eVoices.noteOn(n, 220.0f + n);
    CHECK(eVoices.activeVoices() == MAX_VOICES);
    eVoices.noteOff(0);
    CHECK(eVoices.voice(0).envStage == ENV_RELEASE);
}

static void testRetriggerDuringRelease() {
    printf("noteOff on a releasing voice does not restart its release\n");
    eRetrigger.noteOn(5, 330.0f);
    renderSamples(eRetrigger, 1000);
    eRetrigger.noteOff(5);
    renderSamples(eRetrigger, 1000);
    float t = eRetrigger.voice(0).envTime;
    eRetrigger.noteOff(5);
    CHECK(eRetrigger.voice(0).envTime == t);
}

static void testEventQueue() {
    printf("thread-safe event path delivers events in order\n");
    CHECK(eQueue.postWaveShape(SQUARE));
    CHECK(eQueue.postNoteOn(1, 440.0f));
    CHECK(eQueue.voice(0).envStage == ENV_OFF);      // not applied until render
    eQueue.render(buf, 1);
    CHECK(eQueue.voice(0).envStage == ENV_ATTACK);
    CHECK(eQueue.voice(0).waveShape == SQUARE);
    CHECK(eQueue.voice(0).noteIndex == 1);

    // Queue holds CAPACITY - 1 events, then reports full
    int accepted = 0;
    for (unsigned i = 0; i < EventQueue::CAPACITY + 10; i++)
        if (eQueue.postNoteOff(99)) accepted++;
    CHECK(accepted == (int)EventQueue::CAPACITY - 1);
    eQueue.render(buf, 1);                            // drains everything
    CHECK(eQueue.postNoteOff(99));
}

static void testStressOutputIsFinite() {
    printf("15-voice chords on every waveform stay finite and bounded\n");
    WaveShape shapes[3] = {SAWTOOTH, SQUARE, TRIANGLE};
    float peak = 0.0f;
    bool finite = true;
    for (int s = 0; s < 3; s++) {
        eStress.setWaveShape(shapes[s]);
        for (int n = 0; n < MAX_VOICES; n++)
            eStress.noteOn(n, noteToFrequency(110.0f, n * 2));
        for (int b = 0; b < 40; b++) {
            eStress.render(buf, 1024);
            for (int i = 0; i < 1024; i++) {
                if (!std::isfinite(buf[i])) finite = false;
                if (std::fabs(buf[i]) > peak) peak = std::fabs(buf[i]);
            }
        }
        for (int n = 0; n < MAX_VOICES; n++) eStress.noteOff(n);
        renderSamples(eStress, SAMPLE_RATE / 2);
    }
    printf("  peak output = %.3f\n", peak);
    CHECK(finite);
    CHECK(peak < 2.0f);
}

int main() {
    testFrequency();
    testSilenceWhenIdle();
    testEnvelope();
    testVoiceLimit();
    testRetriggerDuringRelease();
    testEventQueue();
    testStressOutputIsFinite();

    if (failures == 0) printf("All tests passed.\n");
    else printf("%d check(s) failed.\n", failures);
    return failures == 0 ? 0 : 1;
}
