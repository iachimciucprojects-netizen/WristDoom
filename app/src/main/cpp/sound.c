// WristDoom: sound effects through the watch speaker with AAudio.
//
// Doom's effects are 8-bit unsigned DMX lumps (mostly 11025 Hz). They are
// mixed here, in mono since the watch has one speaker, into an AAudio stream
// whose callback pulls samples on its own thread.

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <pthread.h>
#include <string.h>

#include "doomtype.h"
#include "i_sound.h"
#include "m_misc.h"
#include "w_wad.h"
#include "z_zone.h"

#define TAG "WristDoom"
#define NUM_CHANNELS 16

typedef struct
{
    const byte *samples;
    uint32_t length;
    uint32_t rate;
} sfxdata_t;

typedef struct
{
    const sfxdata_t *sfx;
    uint32_t pos;    // 16.16 fixed point
    uint32_t step;   // 16.16 fixed point
    int vol;         // 0..127
} channel_t;

static channel_t channels[NUM_CHANNELS];
static pthread_mutex_t mix_lock = PTHREAD_MUTEX_INITIALIZER;
static AAudioStream *stream;
static int out_rate = 48000;
static boolean use_prefix;

static aaudio_data_callback_result_t mix_callback(AAudioStream *s, void *user,
                                                  void *data, int32_t frames)
{
    (void) s; (void) user;
    int16_t *out = (int16_t *) data;
    pthread_mutex_lock(&mix_lock);
    for (int32_t f = 0; f < frames; f++)
    {
        int sum = 0;
        for (int c = 0; c < NUM_CHANNELS; c++)
        {
            channel_t *ch = &channels[c];
            if (!ch->sfx) continue;
            uint32_t idx = ch->pos >> 16;
            if (idx >= ch->sfx->length) { ch->sfx = NULL; continue; }
            sum += ((int) ch->sfx->samples[idx] - 128) * ch->vol;
            ch->pos += ch->step;
        }
        // 8-bit sample * 127 volume: a full-scale voice is about half the range,
        // loud enough for the small watch speaker; rare pile-ups just clip.
        if (sum > 32767) sum = 32767;
        if (sum < -32768) sum = -32768;
        out[f] = (int16_t) sum;
    }
    pthread_mutex_unlock(&mix_lock);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void error_callback(AAudioStream *s, void *user, aaudio_result_t err);

static void open_stream(void)
{
    AAudioStreamBuilder *b;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_SONIFICATION);
    AAudioStreamBuilder_setDataCallback(b, mix_callback, NULL);
    AAudioStreamBuilder_setErrorCallback(b, error_callback, NULL);
    if (AAudioStreamBuilder_openStream(b, &stream) == AAUDIO_OK)
    {
        out_rate = AAudioStream_getSampleRate(stream);
        AAudioStream_requestStart(stream);
        __android_log_print(ANDROID_LOG_INFO, TAG, "audio: %d Hz", out_rate);
    }
    else
    {
        stream = NULL;
        __android_log_print(ANDROID_LOG_WARN, TAG, "audio: could not open stream");
    }
    AAudioStreamBuilder_delete(b);
}

static void *reopen_thread(void *arg)
{
    (void) arg;
    if (stream) { AAudioStream_close(stream); stream = NULL; }
    open_stream();
    return NULL;
}

// The stream dies when the output device changes; reopen it off the callback thread.
static void error_callback(AAudioStream *s, void *user, aaudio_result_t err)
{
    (void) s; (void) user;
    if (err == AAUDIO_ERROR_DISCONNECTED)
    {
        pthread_t t;
        pthread_create(&t, NULL, reopen_thread, NULL);
        pthread_detach(t);
    }
}

void DG_AudioPause(int pause)
{
    if (!stream) return;
    if (pause) AAudioStream_requestPause(stream);
    else AAudioStream_requestStart(stream);
}

// ---------------------------------------------------------------- sound module

static boolean Snd_Init(boolean use_sfx_prefix)
{
    use_prefix = use_sfx_prefix;
    memset(channels, 0, sizeof(channels));
    open_stream();
    return true;
}

static void Snd_Shutdown(void)
{
    if (stream) { AAudioStream_close(stream); stream = NULL; }
}

static int Snd_GetSfxLumpNum(sfxinfo_t *sfx)
{
    char name[9];
    if (sfx->link) sfx = sfx->link;
    if (use_prefix) M_snprintf(name, sizeof(name), "ds%s", sfx->name);
    else M_snprintf(name, sizeof(name), "%s", sfx->name);
    return W_CheckNumForName(name);
}

static void Snd_Update(void) {}

static const sfxdata_t *load_sfx(sfxinfo_t *sfx)
{
    if (sfx->driver_data) return (const sfxdata_t *) sfx->driver_data;
    if (sfx->lumpnum < 0) return NULL;

    int len = W_LumpLength(sfx->lumpnum);
    const byte *d = W_CacheLumpNum(sfx->lumpnum, PU_STATIC);
    // DMX header: format 3, rate, sample count, then 16 pad bytes either side.
    if (len < 8 || d[0] != 3 || d[1] != 0) return NULL;
    uint32_t rate = d[2] | (d[3] << 8);
    uint32_t count = d[4] | (d[5] << 8) | (d[6] << 16) | ((uint32_t) d[7] << 24);
    if (count > (uint32_t) len - 8) count = len - 8;
    if (count > 32)
    {
        d += 16;
        count -= 32;
    }

    sfxdata_t *data = Z_Malloc(sizeof(sfxdata_t), PU_STATIC, NULL);
    data->samples = d + 8;
    data->length = count;
    data->rate = rate ? rate : 11025;
    sfx->driver_data = data;
    return data;
}

static void Snd_UpdateSoundParams(int channel, int vol, int sep)
{
    (void) sep;  // one speaker: no stereo separation
    if (channel < 0 || channel >= NUM_CHANNELS) return;
    pthread_mutex_lock(&mix_lock);
    channels[channel].vol = vol;
    pthread_mutex_unlock(&mix_lock);
}

static int Snd_StartSound(sfxinfo_t *sfx, int channel, int vol, int sep)
{
    (void) sep;
    if (channel < 0 || channel >= NUM_CHANNELS) return -1;
    const sfxdata_t *data = load_sfx(sfx);
    if (!data) return -1;
    pthread_mutex_lock(&mix_lock);
    channels[channel].sfx = data;
    channels[channel].pos = 0;
    channels[channel].step = (uint32_t) (((uint64_t) data->rate << 16) / out_rate);
    channels[channel].vol = vol;
    pthread_mutex_unlock(&mix_lock);
    return channel;
}

static void Snd_StopSound(int channel)
{
    if (channel < 0 || channel >= NUM_CHANNELS) return;
    pthread_mutex_lock(&mix_lock);
    channels[channel].sfx = NULL;
    pthread_mutex_unlock(&mix_lock);
}

static boolean Snd_SoundIsPlaying(int channel)
{
    if (channel < 0 || channel >= NUM_CHANNELS) return false;
    return channels[channel].sfx != NULL;
}

static void Snd_CacheSounds(sfxinfo_t *sounds, int num_sounds)
{
    (void) sounds; (void) num_sounds;  // loaded lazily on first play
}

static snddevice_t sound_devices[] = { SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS,
                                       SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS,
                                       SNDDEVICE_AWE32 };

sound_module_t DG_sound_module =
{
    sound_devices,
    sizeof(sound_devices) / sizeof(*sound_devices),
    Snd_Init,
    Snd_Shutdown,
    Snd_GetSfxLumpNum,
    Snd_Update,
    Snd_UpdateSoundParams,
    Snd_StartSound,
    Snd_StopSound,
    Snd_SoundIsPlaying,
    Snd_CacheSounds,
};

// ---------------------------------------------------------------- music (none)

static boolean Mus_Init(void) { return true; }
static void Mus_Shutdown(void) {}
static void Mus_SetVolume(int v) { (void) v; }
static void Mus_Pause(void) {}
static void Mus_Resume(void) {}
static void *Mus_Register(void *data, int len) { (void) data; (void) len; return (void *) 1; }
static void Mus_Unregister(void *h) { (void) h; }
static void Mus_Play(void *h, boolean loop) { (void) h; (void) loop; }
static void Mus_Stop(void) {}
static boolean Mus_IsPlaying(void) { return false; }

music_module_t DG_music_module =
{
    sound_devices,
    sizeof(sound_devices) / sizeof(*sound_devices),
    Mus_Init,
    Mus_Shutdown,
    Mus_SetVolume,
    Mus_Pause,
    Mus_Resume,
    Mus_Register,
    Mus_Unregister,
    Mus_Play,
    Mus_Stop,
    Mus_IsPlaying,
    NULL,
};

void I_InitTimidityConfig(void) {}

// Config variables normally owned by the SDL sound and joystick code.
int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;
void I_InitJoystick(void) {}
void I_BindJoystickVariables(void) {}
