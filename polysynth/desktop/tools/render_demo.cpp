// Offline renderer: plays a short scripted phrase through the engine and writes
// a 16-bit mono WAV. Cross-platform; needs no audio device.
//
//   render_demo [output.wav]

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

#include "synth_engine.h"

using namespace polysynth;

static void writeLE16(FILE* f, uint16_t v) { fputc(v & 0xFF, f); fputc(v >> 8, f); }
static void writeLE32(FILE* f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((v >> (8 * i)) & 0xFF, f); }

static bool writeWav(const char* path, const std::vector<float>& samples) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;

    uint32_t dataBytes = (uint32_t)samples.size() * 2;
    fwrite("RIFF", 1, 4, f); writeLE32(f, 36 + dataBytes);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); writeLE32(f, 16);
    writeLE16(f, 1);                     // PCM
    writeLE16(f, 1);                     // mono
    writeLE32(f, SAMPLE_RATE);
    writeLE32(f, SAMPLE_RATE * 2);       // byte rate
    writeLE16(f, 2);                     // block align
    writeLE16(f, 16);                    // bits per sample
    fwrite("data", 1, 4, f); writeLE32(f, dataBytes);

    for (size_t i = 0; i < samples.size(); i++) {
        float s = samples[i];
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        writeLE16(f, (uint16_t)(int16_t)lrintf(s * 32767.0f));
    }
    fclose(f);
    return true;
}

static SynthEngine engine;   // static: holds a 1 s delay buffer

static void renderSeconds(std::vector<float>& out, float seconds) {
    const int BLOCK = 128;
    float block[BLOCK];
    long total = (long)(seconds * SAMPLE_RATE);
    for (long done = 0; done < total; done += BLOCK) {
        engine.render(block, BLOCK);
        out.insert(out.end(), block, block + BLOCK);
    }
}

int main(int argc, char** argv) {
    const char* path = (argc > 1) ? argv[1] : "demo.wav";

    WaveShape shapes[3] = {SAWTOOTH, TRIANGLE, SQUARE};
    int arpeggio[4] = {0, 4, 7, 12};          // A major: A, C#, E, A
    std::vector<float> out;

    for (int s = 0; s < 3; s++) {
        engine.setWaveShape(shapes[s]);

        // Arpeggio, one note at a time
        for (int n = 0; n < 4; n++) {
            engine.noteOn(n, noteToFrequency(220.0f, arpeggio[n]));
            renderSeconds(out, 0.25f);
            engine.noteOff(n);
            renderSeconds(out, 0.05f);
        }

        // Held chord
        for (int n = 0; n < 3; n++)
            engine.noteOn(10 + n, noteToFrequency(220.0f, arpeggio[n]));
        renderSeconds(out, 1.0f);
        for (int n = 0; n < 3; n++) engine.noteOff(10 + n);
        renderSeconds(out, 0.6f);   // release + echo tail
    }

    float peak = 0.0f;
    for (size_t i = 0; i < out.size(); i++)
        if (std::fabs(out[i]) > peak) peak = std::fabs(out[i]);

    if (!writeWav(path, out)) {
        fprintf(stderr, "Could not write %s\n", path);
        return 1;
    }
    printf("Wrote %s (%.1f s, peak %.3f)\n", path, out.size() / (float)SAMPLE_RATE, peak);
    return 0;
}
