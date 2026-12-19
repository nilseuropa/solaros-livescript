# LiveScript on SolarOS

[ESPLiveScript 2](https://github.com/hpwit/new-parser) is a C-like language
that compiles to Xtensa machine code on the device. LiveScript is an optional
[SolarOS](https://github.com/nilseuropa/solar_os) package for ESP32-S3 devices
with PSRAM. Running scripts requires SolarOS 4.19.3 or later with native
module support.

## Install and run

Install the runtime from the package catalog for your firmware version.

```text
pkg install livescript
```

Open `edit hello.sc`, save the following script, then run
`livescript run hello.sc` from the shell.

```c
int main()
{
    printfln("Hello from LiveScript");
    return 0;
}
```

On firmware with LiveScript support in Playground, use the same commands as
for other Playground scripts. Install the runtime first.

```text
playground refresh
playground install hello-livescript
playground run hello-livescript
```

| Command | What it does |
|---|---|
| `livescript run FILE.sc [ARGS]` | Compile the source in memory and call its `main()`. ARGS reach the script through `argc` and `arg(i)`. |
| `livescript check FILE.sc` | Compile for diagnostics without running the script. |
| `livescript compile FILE.sc` | Save the compiled script as `FILE.bin` next to the source. |
| `livescript compile FILE.sc -o OUT.bin` | Save the compiled script to another path. |
| `livescript run FILE.bin [ARGS]` | Load a compiled script and call its `main()` with the same argument bindings as for source. |
| `livescript FILE.sc` or `livescript FILE.bin` | Run the given file. |

The shell displays live compile progress for `run FILE.sc`, `check`, and
`compile`. The progress line clears when compilation ends.

Share `.sc` sources. Compiled `.bin` files contain Xtensa machine code and
depend on the LiveScript runtime version that produced them. Playground
entries use `.sc` files. Arguments after the script name reach it through
`argc` and `arg(i)`.

Ctrl+C stops a script the next time it calls a cancellation-aware function
such as `delay()`, `millis()`, `micros()`, `printf()` or `updateDisplay()`.
Include one of these calls in long-running loops. Graphical scripts draw on
their display session. A direct run from a port shell borrows the primary
display. SolarOS redraws the terminal when the script exits.

With firmware that supports resumable LiveScript sessions, `Alt+Tab` or
`Alt+Right` pauses a running display script at one of these calls. Switch back
to continue with its script state and frame buffers intact. The optional
hardware `framebuffer` service still requires an uninterrupted display session.

## What a script can call

Scripts can call the compiler's built-ins (`printf`, `printfln`, `alloc`,
`free`, `readInt`, `writeInt`, and the vector helpers) and the LiveScript
bindings below. LiveScript 0.7.0 adds keyboard input, file reads, and
RGB565 byte-order control. LiveScript 0.8.0 adds script arguments, WAD files,
resolutions, Game Boy cartridges and maths functions for solarOSmatouch's games.
LiveScript 0.9.0 uses ESPLiveScript 2.5.0: the compiler is 18% faster on
the board for the same machine code, takes C escapes in strings, and stops
with an error where it used to give wrong code. LiveScript 0.10.0 adds the
touch screen, the script's own tasks and the network (below). LiveScript
0.11.0 adds sound on SolarOS's synthesizer, with music played in the
background.

| | |
|---|---|
| `uint32_t millis()`, `uint32_t micros()` | time on the device |
| `void delay(uint32_t ms)` | wait |
| `uint32_t rand(uint32_t n)` | 0..n-1 |
| `void enableGraphicMode()` | borrow the screen: a frame of `width` x `height` pixels |
| `void enableDirectGraphicMode()` | borrow a full RGB565 frame in display byte order |
| `uint16_t *display`, `uint32_t width, height, stride` | the frame, RGB565, `display[y * stride + x]` |
| `uint16_t color565(int r, int g, int b)` | a pixel's colour |
| `uint16_t hsv2(int h, int s, int v)` | a pixel's colour from hue, saturation, value (FastLED's rainbow) |
| `void updateDisplay()` | show the frame |
| `void presentCanvas(uint16_t *pixels, int w, int h, int fit)` | since 0.8.1, show a separate packed RGB565 canvas in display byte order after `enableDirectGraphicMode()`. Centers it with black margins and preserves its aspect ratio. Use `fit = 1` to fill the available area or `fit = 0` for native size when it fits |
| `void clear()` | the frame to black |
| `void keepFrame(int on)` | with the optional framebuffer service: 1, the next frame starts as a copy of the screen (for a script that only redraws what moved); 0, the default, a plain swap |
| `void setPixelSize(int n)` | with the optional framebuffer service: each pixel shown as n x n (1..5), `width` and `height` divided by n, `stride` unchanged |
| `void drawText(int x, int y, char *text)`, `void drawNumber(int x, int y, int n)` | text over the frame at the next `updateDisplay()` (y: the baseline) |
| `void textColor(int r, int g, int b)` | their colour |
| `void textSize(int n)` | their size: each dot of the 5x7 font n x n (1..8); 1, the default, is SolarOS's own font with gfx |
| `uint32_t monochrome` | 1 on a black-and-white display |
| `int readKey()` | next key press or repeat, 0 when none is queued. Returns a character or key code, including 128–131 for Up, Down, Left, and Right, 27 for Escape, and 10 for Enter |
| `int keyHeld(int c)` | 1 while a key that produced `c` is held |
| `void usePhysicalKeys()` | since 0.8.2, call before reading input to use unshifted US QWERTY key positions for printable game controls. Sources without a keyboard usage code fall back to their usual key code, with ASCII letters folded to lowercase |
| `int pause()` | discard queued keys and wait for an ASCII key. Returns 0 if keyboard capture is unavailable |
| `int touched()`, `int touchX()`, `int touchY()` | the touch screen: 1 while a finger is on it, and where it is (or was last), in the pixels of the script's display, rotated with it. They read the foreground session's pointer queue, routed to the script's display and rotated with it: SolarOS whose LiveScript launcher has pointer events (`SOLAR_OS_NATIVE_APP_POINTER_EVENTS`, from 4.19.8). Before, the runtime captures the touch panel itself (`input.pointer_open`) until the script ends or leaves the foreground, in panel pixels. A tap that comes and goes between two calls still makes the next `touched()` 1 once. SolarOS reports one finger |
| `int touchIn(int x0, int y0, int x1, int y1)` | 1 while the finger is in that rectangle (x0 <= x < x1, y0 <= y < y1): a key of a game pad drawn on the screen |
| `int touchWidth()`, `int touchHeight()` | the size of the touch coordinates (the screen's, once `enableGraphicMode()` has run; 800 x 480 before), to place zones whatever the display |
| `void swapColorBytes(int on)` | 1 makes `color565()` and `hsv2()` return high-byte-first pixels. It also selects high-byte-first pixels for `enableGraphicMode()`. Set 0 to restore the defaults |
| `int loadFile(char *name, uint8_t *buffer, int max)` | read up to `max` bytes into `buffer`. A bare filename resolves next to the running `.sc` or `.bin`. Returns the number of bytes read or -1 on error |
| `int argc`, `int arg(int i)`, `float argf(int i)`, `char *argstr(int i)` | the script's arguments, as in `livescript run game.sc 1` |
| `uint8_t *wad`, `int wadLoaded`, `int wadFind(char *name)`, `int wadSprite(char *prefix, int frame, int angle)` | load the PWAD or IWAD next to the script before `main()`. `game.sc`, `game.bin`, and, since 0.8.1, Playground's cached `game.sc.playground.bin` load `game.wad`. `wadFind()` returns where a lump starts in `wad[]`, or -1 |
| `void setResolution(r)` with `M800x480`, `M400x240`, `M266x160`, `M200x120`, `M160x96` or `W400x240` | solarOSmatouch's resolutions: a pixel size, or 400x240 centred on the panel at one panel pixel each |
| `int romCount()`, `int romNameChar(int i, int j)`, `int romLoad(int i)`, `uint8_t *rom` | the `.gb` files in the script's directory, `/flash` and `/sdcard`, for the Game Boy emulator |
| `float sin(float)`, `atan2(float, float)`, `hypot(float, float)`, `log(float)`, `uint8_t sin8(uint8_t)` | maths |

`setPixelsize()` and `setResolution()` require the optional MaTouch 800×480
framebuffer with an 800-pixel stride. The runtime stops the script with a
message if that framebuffer is unavailable.

Call `swapColorBytes(1)` before `enableGraphicMode()` to let LiveScript
select a compatible display path.

In a SolarOS display session with foreground LiveScript support, keyboard,
navigation, and other key sources share the session's input queue. The app-exit
key and Ctrl+C stop the script. When run directly from a port shell or on older
firmware, the first keyboard call tries to capture a ready input source and
releases it when the script ends.

With `usePhysicalKeys()`, the W/A/S/D positions give the same codes on
QWERTY and AZERTY keyboards. Arrow keys keep their usual codes. This mode
applies only to the running script.

With `enableGraphicMode()`, the frame goes through the lease's drawing surface
(`gfx.blit_raster`, `gfx.text`, `gfx.present`), which SolarOS converts for
every display it supports: 256 colours on a colour panel, black and white with
gray patterns on e-paper and reflective LCDs. E-paper shows a frame in about a
second.

`enableDirectGraphicMode()` uses the frame presenter in `display.lease`.
Write a full frame in high-byte-first RGB565 using `rgb565swap()` in shaders
or `swapColorBytes(1)` with `color565()` and `hsv2()`.
SolarOS presents RGB565 directly or dithers it on monochrome targets. Displays
without a frame presenter use the lease's drawing surface with the same script
pixel format. Always read `width`, `height`, and `stride` after opening the lease.
`updateDisplay()` can queue the frame and replace `display` with the next
writable buffer. Use the current pointer and redraw the whole frame each time.
When using the presenter, LiveScript reports submitted, presented and replaced
frames on exit. Use `enableGraphicMode()` if the script retains pixels between
updates.

With `enableGraphicMode()` and the optional `framebuffer` service,
`display` can be the panel's back buffer. `updateDisplay()` then swaps the
buffers at the next vertical blank. `keepFrame(1)` copies the displayed
pixels to the next buffer. See [host hooks](docs/host-hooks.md).

The examples run from any shell. Graphical examples need a display.
Tetris and GT 32 use a 400×240 logical canvas that fits the current display.
Both games use a keyboard for controls.

| | |
|---|---|
| [gameoflife.sc](examples/gameoflife.sc) | Conway's Game of Life on the whole screen, cells coloured by age (black on white on a black-and-white display), the generation drawn in a corner |
| [bouncingballs.sc](examples/bouncingballs.sc) | 20 balls bouncing off the edges, colours from `hsv2()` |
| [ballshader.sc](examples/ballshader.sc) | a chrome ball over a checkerboard, ray traced eight pixels at a time and scaled to fit the display |
| [mandelbrot_direct.sc](examples/mandelbrot_direct.sc) | a 500-frame Mandelbrot zoom using the RGB565 frame presenter. Reports shader time, buffer exchange time and the presenter frame counts |
| [tetris.sc](examples/tetris.sc) | falling blocks. Use the arrows or Q/D to move, Z or Up to turn, S or Down to descend, and Space to drop |
| [gt32.sc](examples/gt32.sc) | the compiler's CitySandbox port. Keep [gt32.wad](examples/gt32.wad) next to the script. Use the arrows or Q/D/Z/S to move, Enter or E to select, Space to brake, and Escape for the title screen |
| [driftwing.sc](examples/driftwing.sc), [gameboy.sc](examples/gameboy.sc), [ironforge.sc](examples/ironforge.sc), [lumenfall.sc](examples/lumenfall.sc), [mazechase.sc](examples/mazechase.sc), [neonracer.sc](examples/neonracer.sc), [prismbreak.sc](examples/prismbreak.sc), [valmora.sc](examples/valmora.sc), [valmoralow.sc](examples/valmoralow.sc), [vault13h.sc](examples/vault13h.sc), [wickwire.sc](examples/wickwire.sc), [wickwirelow.sc](examples/wickwirelow.sc) | solarOSmatouch's games, copied by `tools/make_games.py`. Keep each WAD next to its script. They draw for an 800x480 panel with the framebuffer service |
| [hello.sc](examples/hello.sc), [blink.sc](examples/blink.sc) | text only, from any shell |
| [terminal.sc](examples/terminal.sc) | writing on the terminal: `printf()`, `printfln()`, a table of numbers, a timing |
| [textcolors.sc](examples/textcolors.sc) | text on the screen in colours and four sizes (`textColor()`, `textSize()`) over a moving rainbow. Any key ends it |
| [keyboard.sc](examples/keyboard.sc) | the keyboard: `keyHeld()` moves a square with the arrows or Z/Q/S/D, `readKey()` writes what you type. Escape ends it |

The three simple examples in QEMU's colour board (480x320): the terminal, text in colours and sizes, the keyboard's start screen.

<img src="docs/images/terminal.png" width="300"> <img src="docs/images/textcolors.png" width="300"> <img src="docs/images/keyboard.png" width="300">

### Tasks

A script can run its own functions on tasks of their own (the compiler's
`startTask()`), on SolarOS's thread service. A task function is `void f(int)`.

| | |
|---|---|
| `int startTask(f, arg)`, `int startTaskOn(f, arg, core, priority, stack)` | runs `f(arg)` on a task: the task's number, or -1. `core` 0 or 1 (another value: 1); `stack` 2048 to 16384 bytes (the service's range), from internal RAM; `priority` is not used |
| `waitTask(t)`, `int taskRunning(t)`, `stopTask(t)` | waits for task `t`; 1 while it runs; asks it to stop |
| `lock(n)`, `unlock(n)` | 8 locks, `n` from 0 to 7, for the globals the tasks share |

- A task stops when asked (`stopTask()`, the end of `main()`, Ctrl+C) at a cancellation point such as `delay()`, `printf()` or a wait in `lock()`. Include one in each long-running task loop. `main()` releases its locks before joining the tasks.
- A task's loop gives its core back for a millisecond every 50 ms of work, at those calls, as `main()` does.
- **The screen, the keys and the touch screen are `main()`'s**: SolarOS's foreground calls belong to its thread. From a task, `updateDisplay()`, `readKey()`, `touched()`... do nothing (and say so once). A task may write into `display`, which `main()` then shows: a frame drawn by several tasks.
- At most 8 tasks; each stack comes from internal RAM, which some boards are short of: keep them small.

[tasks.sc](examples/tasks.sc) has two tasks adding under a lock, then one stopped.

### The network

Through SolarOS's net service: one context for the run, closed with it. Turn
Wi-Fi on first (`wifi on`). TCP, TLS and UDP require the firmware's
`service.script-network` package. On builds with only `network.base`,
`netPing()` is available and socket calls return `-1`.

| | |
|---|---|
| `int netConnect(char *host, int port)`, `int netConnectTLS(char *host, int port)` | a TCP connection, or TLS checked against the firmware's trust bundle: the socket, or -1 |
| `int netUdp(int localPort)`, `int netSendTo(int u, char *host, int port, char *data, int len)` | UDP |
| `int netSend(int s, char *data, int len)`, `int netPrint(int s, char *text)` | bytes sent (all), -1 on an error |
| `int netRecv(int s, char *buf, int max, int timeoutMs)` | bytes received, 0 if none came in time, -1 when closed; on UDP, the sender is then `netRemoteIP()`, `netRemotePort()` |
| `netClose(int s)`, `char *netRemoteIP(int s)`, `int netRemotePort(int s)` | |
| `int netPing(char *host, int timeoutMs)` | the round trip in ms, -1 if no reply |
| `int netReady()`, `char *netLocalIP()` | 1 once Wi-Fi has an address, and which |

- `netListen()` and `netAccept()` give -1: SolarOS's net service has no TCP server.
- 8 sockets per script, closed when `main()` ends. The calls work from tasks too; a `netRecv()` that waits does so in slices of 20 ms, so that Ctrl+C stops it and the other tasks' calls go through.

[net.sc](examples/net.sc) prints the board's address, a ping, and a page over HTTP and HTTPS.
[ntpclock.sc](examples/ntpclock.sc) sets a clock from `pool.ntp.org` over UDP and keeps it with `millis()`, asking again every 15 minutes: a dial, the time and the date, sized to the screen. Its argument is the time zone in hours (`livescript run ntpclock.sc 1`, `5.5`).

### Sound

On SolarOS's synthesizer (the `audio.voice` service): 8 voices sharing one
sound, on the board's default audio output.

| | |
|---|---|
| `synthWave(int w)` | the waveform: 0 square, 1 triangle, 2 saw, 3 sine, 4 noise |
| `synthEnvelope(int attackMs, int decayMs, int sustainPercent, int releaseMs)` | how each note starts and fades |
| `synthFilter(int cutoffHz, int resonancePercent)` | a low-pass filter |
| `noteOn(int note, int velocity)`, `noteOff(int note)`, `allNotesOff()` | a MIDI note (60: middle C), velocity 1 to 127 |
| `int playMusic(char *tune, int loop)` | starts an MML tune in the background. Returns 0 on start or -1 if the tune has no notes or rests, the player cannot start, or the synthesizer rejects an opening note. |
| `stopMusic()`, `int musicPlaying()` | stops it; 1 while it plays |

- **MML**: up to 4 parts separated by `;`, played together. In a part: notes `c d e f g a b` (`+` or `#` sharp, `-` flat), each with an optional length (`4` a quarter, `8` an eighth...) and dots; `r` a rest; `o4` the octave, `<` and `>` one down and up; `l8` the length of the notes that give none; `t120` the tempo (quarters a minute); `v100` the velocity; `n60` a note by its number.
- If a later note cannot play, for example when the audio output is busy after an opening rest, the player reports the error in the shell and `musicPlaying()` returns 0.
- The tune is copied and played on a worker of the thread service, pinned to core 0. On firmware with LiveScript foreground suspend, switching away pauses the tune and releases the audio output. Returning resumes the tune and any held notes. The music and every note stop when the script ends.
- The language does not join string literals: a tune is one literal (or a `char *` global).

[music3d.sc](examples/music3d.sc) turns a shaded torus over a starfield while three parts (melody, bass, arpeggio) play in the background. The demo draws into one half-resolution buffer and enlarges each frame with `presentCanvas()`.

### Sound files

On SolarOS's audio file player (the `media.audio` service).

| | |
|---|---|
| `int playSound(char *file, int volume)` | starts a WAV or MP3 file (MP3 when the firmware has the codecs) in the background. A bare name is next to the script, as with `loadFile()`. Volume 0 to 100, or -1 for the board's own volume. Returns 0 on start, -1 if the file is missing or unplayable or the output is busy |
| `stopSound()`, `int soundPlaying()` | stops it; 1 while it plays |

- One file at a time: `playSound()` stops the one playing. It plays on a worker of the thread service, pinned to core 0, pauses while another app is in front, and stops when the script ends.
- The board has one audio output: while the synthesizer plays (`playMusic()`, a held `noteOn()`), a file cannot, and `playSound()` returns -1. Stop the music first.

[sounds.sc](examples/sounds.sc) plays [chime.wav](examples/chime.wav) at a tap or `s` while a ball bounces; `m` starts and stops the music.

See the [language reference](https://github.com/hpwit/new-parser#readme) and
[shader guide](https://github.com/hpwit/new-parser/blob/main/docs/shaders.md)
for ESPLiveScript 2 syntax and shader intrinsics.

## Layout

| | |
|---|---|
| `compiler/` | the compiler, a pinned git submodule of [hpwit/new-parser](https://github.com/hpwit/new-parser) |
| `patches/compiler/` | SolarOS changes applied to a staged copy of the compiler source during the build (none at the moment: the compiler has them) |
| `adapter/` | the SolarOS side: `main.cpp` (the command), `platform.cpp` (heap, stdio, C++ lifetimes on the services), `sscanf.cpp`, `idf/` (the ESP-IDF names the compiler uses) |
| `module.toml` | the package manifest |
| `build.py`, `CMakeLists.txt` | the build, after SolarOS's Lua module |

## Building

With Espressif's `xtensa-esp32s3-elf-gcc` and a SolarOS checkout:

```sh
git clone --recurse-submodules https://github.com/nilseuropa/solaros-livescript
cd solaros-livescript
python3 build.py --firmware ../solar_os --cc /path/to/xtensa-esp32s3-elf-gcc
```

The build also supports CMake.

```sh
cmake -S . -B /tmp/livescript -DSOLAROS_FIRMWARE_PROJECT_DIR=../solar_os
cmake --build /tmp/livescript --target elf
```

The build checks `build/livescript.app.elf` with SolarOS's own validator
(`modules/espdl/verify.py`, `scripts/native_component_check.c`): it imports
only `solar_os_native_host_v1`. The [host ABI notes](docs/host-hooks.md) describe the services the adapter
uses.

To follow the compiler: `git submodule update --remote compiler`.
