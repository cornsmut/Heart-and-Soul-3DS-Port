#ifndef CTR_AUDIO_H
#define CTR_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

/*
 * One mixer frame is 701 stereo samples produced 60 times a second: m4a's
 * portable path fixes pcmSamplesPerVBlank at 701 and derives pcmFreq as
 * 60.0f * that. The bridge checks the game agrees before the first frame is
 * queued rather than trusting this constant.
 */
#define CTR_AUDIO_SAMPLE_RATE 42060
/* hns743 (Fable 12-03 21:50 (L), the user 21:48 "build it"): an Old 3DS
 * mixes HnS's own GBA rate, 304 samples a frame (18,240 Hz), about half the
 * work; a New 3DS keeps 701 (CTR_AUDIO_SAMPLE_RATE). */
#define CTR_AUDIO_SAMPLES_OLD3DS 304
unsigned CtrAudio_FrameSamples(void);
unsigned CtrAudio_SampleRate(void);

/* Mixer frames we try to keep queued ahead of the DSP: 50 ms of slack. */
#define CTR_AUDIO_TARGET_DEPTH 3

typedef struct
{
    uint32_t queued;     /* wave buffers the DSP has still to play */
    uint32_t frames;     /* mixer frames handed to NDSP */
    uint32_t underruns;  /* frames that arrived after the DSP had run dry */
    uint32_t drops;      /* frames discarded because every buffer was busy */
    uint32_t peak;       /* loudest sample of the last frame, 0..32767 */
    uint32_t clipped;    /* samples past full scale, cut to it (heard as distortion) */
    uint32_t voices;     /* sample channels the mixer had active */
    uint32_t song;       /* song number the map music player last asked for */
    float rateHz;        /* playback rate after drift correction */
    uint32_t queuedMin;  /* fewest buffers queued since the log took it (hns667) */
    float rateMin;       /* lowest playback rate since the log took it (hns667) */
    float submitMs;      /* backend cost of the last frame */
    float mixMs;         /* mixer cost of the last frame */
    float overMax;       /* hns719t1 test: largest |value| before the clamp since the log took it (1.0 = full scale) */
    uint32_t clipRuns;   /* hns719t1 test: runs of clipped samples (a side each), not samples */
} CtrAudioStats;

bool CtrAudio_Init(void);
void CtrAudio_Shutdown(void);
void CtrAudio_Queue(const int32_t *interleaved, int frames);
CtrAudioStats *CtrAudio_Stats(void);
bool CtrAudio_Available(void);
/* Test aid (the map tour's songs=): the next `frames` mixer frames as played,
 * 16-bit stereo at CTR_AUDIO_SAMPLE_RATE, raw into the file at `path`. */
void CtrAudio_Record(const char *path, unsigned frames);
bool CtrAudio_Recording(void);

/*
 * The game's sound engine on a core of its own (3ds_sound.c). mix runs one
 * frame of it; CtrAudio_Kick hands the worker the next frame, after the one
 * before it is done, and returns at once. CtrAudio_LockSound keeps the worker
 * out while the game thread calls into the engine; it nests.
 * StartWorker is false where there is no core to spare: the caller then mixes
 * on its own thread as before.
 */
bool CtrAudio_StartWorker(void (*mix)(void));
/* False once the worker is given up (see 3ds_audio.c): mix inline from then. */
bool CtrAudio_Kick(void);
/* hns734: after the engine went back to the game thread for waiting on the
 * system core, true once it may go back to the worker (the caller then hands
 * it the next frame by CtrAudio_Kick, the engine's VSync included). */
bool CtrAudio_RetryWorker(void);
/* The worker on the DSP's clock (true) rather than once per shown frame:
 * OPTIONS' REAL-TIME PACING, set each frame by CtrPlatform_EndFrame. */
void CtrAudio_SetClock(bool on);
void CtrAudio_LockSound(void);
void CtrAudio_UnlockSound(void);

#endif
