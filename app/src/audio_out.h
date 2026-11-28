// PCM output (audio_out.cc): 48 kHz interleaved S16 stereo through SDL audio.
#pragma once
#include <stdint.h>

constexpr int kAudioOutRate = 48000;

bool AudioOutOpen();
void AudioOutClose();
// Queues up to |n| frames whose first frame has media time |pts| (us).
// Returns how many were accepted (the ring holds 2 s).
int AudioOutWrite(const int16_t* frames, int n, int64_t pts);
int AudioOutQueuedFrames();
int AudioOutFreeFrames();
void AudioOutFlush();
void AudioOutPause(bool paused);
void AudioOutSetVolume(float volume);
// Media time now reaching the speaker; false until audio has started.
bool AudioOutClock(int64_t* media_us);
int64_t AudioOutUnderruns();
