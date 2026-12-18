// Sound files for scripts: playSound("boom.wav", volume) plays a WAV or MP3
// file (volume 0..100, -1: the board's setting) in the background through SolarOS's media.audio service, on a worker
// of the thread service (core 0) while the script goes on.
//
// The board's audio output is one stream at a time: while the synthesizer
// plays (playMusic(), noteOn()), a file cannot, and the other way round.
// playSound() then returns -1. One file at a time: a new playSound() stops
// the one playing. The file stops when the script ends.
#include "livescript.h"
#include "binding.h"
#include "solar_os_native_audio_abi.h"
#include <string.h>

void livescriptStopIfRequested();
bool livescriptScriptFile(const char *name, char *out, size_t size);

#define HAS(api, member) ((api) != NULL && (api)->member != NULL)

static const solar_os_native_audio_api_v1_t *audio = NULL;
static void *worker = NULL;
static char clipPath[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
static uint8_t clipVolume = 0;
static uint32_t clipFormat = 0;   // as probe() found it: play() takes no AUTO
static bool clipPlaying = false;
static bool clipCancel = false;
static bool clipPaused = false;
static int clipResult = 0;

static bool shouldCancel(void *user)
{
    (void)user;
    return __atomic_load_n(&clipCancel, __ATOMIC_ACQUIRE);
}

static bool shouldPause(void *user)
{
    (void)user;
    return __atomic_load_n(&clipPaused, __ATOMIC_ACQUIRE);
}

static void clipEntry(void *arg)
{
    (void)arg;
    solar_os_audio_file_options_v1_t options;
    memset(&options, 0, sizeof(options));
    options.owner = "livescript";
    options.should_cancel = shouldCancel;
    options.should_pause = shouldPause;
    solar_os_audio_file_info_v1_t info;
    memset(&info, 0, sizeof(info));
    const int result = audio->play(clipPath, clipFormat, clipVolume, &options, &info);
    __atomic_store_n(&clipResult, result, __ATOMIC_RELEASE);
    __atomic_store_n(&clipPlaying, false, __ATOMIC_RELEASE);
}

// the file playing, stopped, and its worker gone
static void stopClip()
{
    if (worker == NULL)
        return;
    __atomic_store_n(&clipCancel, true, __ATOMIC_RELEASE);
    (void)ls.thread->worker_join(worker);
    worker = NULL;
    __atomic_store_n(&clipPlaying, false, __ATOMIC_RELEASE);
}

// 0 when the file has started, -1 when it cannot play
static int scriptPlaySound(const char *name, int volume)
{
    livescriptStopIfRequested();
    if (!HAS(audio, play) || !HAS(audio, probe) || !HAS(ls.thread, worker_start) || !HAS(ls.thread, worker_join))
    {
        livescriptPrint("playSound: no sound files on this firmware\r\n");
        return -1;
    }
    stopClip();
    if (name == NULL || !livescriptScriptFile(name, clipPath, sizeof(clipPath)))
    {
        livescriptPrint("playSound: %s: no such file\r\n", name != NULL ? name : "");
        return -1;
    }
    // 0..100, or below 0 for the board's own volume setting
    if (volume > 100)
        volume = 100;
    clipVolume = volume < 0 ? (uint8_t)SOLAR_OS_AUDIO_FILE_VOLUME_GLOBAL : (uint8_t)volume;
    // the file's format: play() takes the one probe() finds
    solar_os_audio_file_info_v1_t info;
    clipFormat = 0;
    if (audio->probe(clipPath, SOLAR_OS_AUDIO_FORMAT_AUTO, &clipFormat, &info) != 0 ||
        clipFormat == SOLAR_OS_AUDIO_FORMAT_AUTO)
    {
        livescriptPrint("playSound: %s: not a WAV or MP3 file this firmware plays\r\n", name);
        return -1;
    }
    __atomic_store_n(&clipCancel, false, __ATOMIC_RELEASE);
    __atomic_store_n(&clipResult, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&clipPlaying, true, __ATOMIC_RELEASE);
    if (ls.thread->worker_start(&worker, clipEntry, NULL, 6144, 0) != 0)
    {
        worker = NULL;
        __atomic_store_n(&clipPlaying, false, __ATOMIC_RELEASE);
        livescriptPrint("playSound: no worker for the sound\r\n");
        return -1;
    }
    // a refusal (the output busy with the synthesizer) comes at once
    for (int i = 0; i < 5 && __atomic_load_n(&clipPlaying, __ATOMIC_ACQUIRE); i++)
        ls.time->sleep_ms(2);
    if (!__atomic_load_n(&clipPlaying, __ATOMIC_ACQUIRE))
    {
        const int result = __atomic_load_n(&clipResult, __ATOMIC_ACQUIRE);
        if (result != 0)
        {
            stopClip();
            livescriptPrint("playSound: %s: cannot play (%d): the synthesizer may have the output\r\n",
                            name, result);
            return -1;
        }
    }
    return 0;
}

static void scriptStopSound()
{
    livescriptStopIfRequested();
    stopClip();
}

static int scriptSoundPlaying()
{
    livescriptStopIfRequested();
    return __atomic_load_n(&clipPlaying, __ATOMIC_ACQUIRE) ? 1 : 0;
}

void livescriptClipsBind()
{
    bindFunction((char *)"int", (char *)"playSound", (char *)"char*,int", (void *)scriptPlaySound);
    bindFunction((char *)"void", (char *)"stopSound", NULL, (void *)scriptStopSound);
    bindFunction((char *)"int", (char *)"soundPlaying", NULL, (void *)scriptSoundPlaying);
}

void livescriptClipsBegin(const void *audioApi)
{
    audio = (const solar_os_native_audio_api_v1_t *)audioApi;
    worker = NULL;
    clipPlaying = false;
    clipCancel = false;
    clipPaused = false;
}

// the foreground switched away and back: the file waits meanwhile
void livescriptPauseClips() { __atomic_store_n(&clipPaused, true, __ATOMIC_RELEASE); }
void livescriptResumeClips() { __atomic_store_n(&clipPaused, false, __ATOMIC_RELEASE); }

void livescriptClipsEnd()
{
    stopClip();
    clipPaused = false;
}
