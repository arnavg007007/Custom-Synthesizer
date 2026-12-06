// PolySynth live front end (Windows): PC keyboard -> SynthEngine -> PortAudio.
//
// The main thread polls the keyboard and only posts events to the engine.
// The PortAudio callback (audio thread) owns all synthesis state.

#include <iostream>
#include <portaudio.h>
#include <windows.h>

#include "synth_engine.h"

using namespace std;
using namespace polysynth;

// Static storage: the engine holds a 1 s delay buffer, too big for the stack.
static SynthEngine engine;

static int audioCallback(
    const void* input,
    void* output,
    unsigned long frameCount,
    const PaStreamCallbackTimeInfo* timeInfo,
    PaStreamCallbackFlags statusFlags,
    void* userData)
{
    (void)input; (void)timeInfo; (void)statusFlags; (void)userData;
    engine.render((float*)output, frameCount);
    return paContinue;
}

static bool isDown(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static void fail(const char* what, PaError err) {
    cout << what << ": " << Pa_GetErrorText(err) << "\n";
}

int main() {
    const int NUM_KEYS = 15;
    const int NUM_SHAPE_KEYS = 3;
    const int FRAMES_PER_BUFFER = 128;

    // Chromatic layout starting at A4 (440 Hz), piano-style on the home row
    char keys[NUM_KEYS]       = {'A', 'W', 'S', 'E', 'D', 'F', 'T', 'G', 'Y', 'H', 'U', 'J', 'K', 'O', 'L'};
    int  semitones[NUM_KEYS]  = { 0,   1,   2,   3,   4,   5,   6,   7,   8,   9,   10,  11,  12,  13,  14};

    char shapeKeys[NUM_SHAPE_KEYS]        = {'1', '2', '3'};
    WaveShape shapes[NUM_SHAPE_KEYS]      = {SAWTOOTH, TRIANGLE, SQUARE};

    PaError err = Pa_Initialize();
    if (err != paNoError) {
        fail("PortAudio init failed", err);
        return 1;
    }

    PaStream* stream;
    err = Pa_OpenDefaultStream(&stream, 0, 1, paFloat32, SAMPLE_RATE,
                               FRAMES_PER_BUFFER, audioCallback, NULL);
    if (err != paNoError) {
        fail("Failed to open stream", err);
        Pa_Terminate();
        return 1;
    }

    err = Pa_StartStream(stream);
    if (err != paNoError) {
        fail("Failed to start stream", err);
        Pa_CloseStream(stream);
        Pa_Terminate();
        return 1;
    }

    cout << "PolySynth running.\n";
    cout << "  Notes : A W S E D F T G Y H U J K O L  (chromatic from A4)\n";
    cout << "  Wave  : 1 = Sawtooth, 2 = Triangle, 3 = Square\n";
    cout << "  Quit  : ESC\n";

    bool prevKey[NUM_KEYS] = {false};
    bool prevShape[NUM_SHAPE_KEYS] = {false};

    while (!isDown(VK_ESCAPE)) {
        Sleep(1);   // ~1 ms polling, keeps CPU usage low

        for (int s = 0; s < NUM_SHAPE_KEYS; s++) {
            bool down = isDown(shapeKeys[s]);
            if (down && !prevShape[s]) engine.postWaveShape(shapes[s]);
            prevShape[s] = down;
        }

        for (int k = 0; k < NUM_KEYS; k++) {
            bool down = isDown(keys[k]);
            if (down && !prevKey[k])
                engine.postNoteOn(k, noteToFrequency(440.0f, semitones[k]));
            if (!down && prevKey[k])
                engine.postNoteOff(k);
            prevKey[k] = down;
        }
    }

    Pa_StopStream(stream);
    Pa_CloseStream(stream);
    Pa_Terminate();
    return 0;
}
