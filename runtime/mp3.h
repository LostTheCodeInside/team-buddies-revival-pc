// mp3.h - an MP3 song read over and over: a custom level's own battle music (tbmap.h music.mp3, cdrom.cpp).
// The decoder is dr_mp3 (third_party/dr_libs, public domain). Only what the speakers play comes from it: the
// emulated drive reads the same sectors at the same pace with or without a song, so online play is not touched.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class Mp3 {
public:
    Mp3();
    ~Mp3();
    // the song in bytes (copied): false when it is not an MP3 dr_mp3 reads
    bool open(const std::vector<uint8_t>& bytes);
    void close();
    bool is_open() const;
    int rate() const;   // its sample rate (Hz), 0 none
    // frames stereo frames (L, R) into l and r, from where it is; at its end it starts again
    void read(int16_t* l, int16_t* r, size_t frames);
    void rewind();

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};
