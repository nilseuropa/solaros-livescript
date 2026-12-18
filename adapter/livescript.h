// The SolarOS side of livescript: the service tables the compiler and the
// running script go through (platform.cpp), and what main.cpp needs of it.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "solar_os_native_abi.h"
#include "solar_os_native_app_abi.h"
#include "solar_os_native_display_lease_abi.h"
#include "solar_os_native_gfx_abi.h"
#include "solar_os_native_input_abi.h"
#include "solar_os_key_codes.h"
#include "solar_os_native_libc_abi.h"
#include "solar_os_native_service_abi.h"
#include "solar_os_native_storage_abi.h"
#include "solar_os_native_thread_abi.h"
#include "solar_os_native_net_abi.h"
#include "solar_os_native_wifi_abi.h"
#include "solar_os_native_time_abi.h"
#include "solar_os_native_code_abi.h"
#include "solar_os_native_framebuffer_abi.h"

struct LiveScriptHost
{
    const solar_os_native_host_api_v1_t *host;
    const solar_os_native_memory_api_v1_t *memory;
    const solar_os_native_libc_api_v1_t *libc;
    const solar_os_native_time_api_v1_t *time;
    const solar_os_native_storage_api_v1_t *storage;    // files, the shell's directory, Ctrl+C
    const solar_os_native_foreground_api_v1_t *foreground; // display-session input and cancellation
    const solar_os_native_thread_api_v1_t *thread;      // optional: a worker with its own stack, the script's tasks
    const solar_os_native_net_api_v1_t *net;            // optional: the script's sockets (netConnect()...)
    const solar_os_native_wifi_api_v1_t *wifi;          // optional: the board's address (netLocalIP())
    const void *voice;                                  // optional: the synthesizer (audio.voice), sound.cpp
    const void *audio;                                  // optional: sound files (media.audio), clips.cpp
    const solar_os_native_display_lease_api_v1_t *lease; // optional: borrowing the screen
    const solar_os_native_gfx_api_v1_t *gfx;            // optional: drawing on it
    const solar_os_native_input_api_v1_t *input;        // optional: the keyboard
    const solar_os_native_code_api_v1_t *code;          // optional (proposed): running compiled code
    const solar_os_native_framebuffer_api_v1_t *fb;     // optional (proposed): the panel's frame buffer
};

extern LiveScriptHost ls;

// Looks the services up; false (with a message written) when a required one
// is missing.
bool livescriptConnect();

struct executable;

// The module's own lock, for what the script's tasks share with main():
// the heap's list of blocks, the output buffer. Held only briefly.
void livescriptLock();
void livescriptUnlock();
bool livescriptHasLock();

// The script's tasks and network on SolarOS's thread and net services
// (ports.cpp): installed once; begin/end around each run.
void livescriptPortsInstall();
void livescriptPortsBegin();
void livescriptPortsEnd();
// Sound on the synthesizer (sound.cpp): its functions bound with the others;
// begin/end around each run (the end stops the music and every note).
void livescriptSoundBind();
void livescriptSoundBegin(const void *voiceApi);
void livescriptSoundEnd();
int livescriptPauseSound();
void livescriptResumeSound();
// Sound files (clips.cpp): playSound(), one at a time, on a worker; the
// same begin/end around each run and pause/resume around a foreground switch.
void livescriptClipsBind();
void livescriptClipsBegin(const void *audioApi);
void livescriptClipsEnd();
void livescriptPauseClips();
void livescriptResumeClips();
// a file named by the script: a bare name next to the script, as loadFile()
bool livescriptScriptFile(const char *name, char *out, size_t size);

// the script running (NULL: none), for its tasks' checks
executable *livescriptRunning();
// from one of the script's tasks: a 1 ms sleep every 50 ms of its work
void livescriptTaskCooperate();

// Text to the terminal of the shell that started the command. From the
// worker, it waits in a buffer the command's own task empties with
// livescriptDrain().
void livescriptWrite(const char *text, size_t length);
void livescriptCapture(bool on);
bool livescriptDrain();
void livescriptPrint(const char *format, ...) __attribute__((format(printf, 1, 2)));
constexpr int LIVESCRIPT_MAX_PROGRESS_COLUMNS = 79;
// Transient progress written in place and cleared before regular output.
int livescriptProgressColumns();
void livescriptProgressLine(const char *text);
void livescriptProgressEnd();
// Drain input and report an exit request to the script's cancellation check.
bool livescriptPollKeyboard();

// True when the host asks the command to stop.
bool livescriptStopRequested();
void livescriptEnableSuspend();
int livescriptPauseDisplay();
int livescriptResumeDisplay();
void livescriptRedrawDisplay();

// The compiler's global objects: constructed before it is used, destroyed
// and every block it still holds given back before the command returns
// (a synchronous command's code and data are unloaded then).
void livescriptConstruct();
void livescriptRelease();

// The running script, for the bindings that end it when a stop is asked
// (the compiler's own unwind, as a failed safe_mode check does).
struct executable;
void livescriptSetRunning(executable *ex);
bool livescriptInterrupted();
void livescriptStopIfRequested();
// Ends the running script now (after a message saying why).
void livescriptAbort();

// False when the code service's publish() refused code the compiler or the
// loader wrote since the last reset (true): that code must not be run.
bool livescriptCodePublished(bool reset);
