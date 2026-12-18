// livescript: ESPLiveScript 2 on SolarOS.
//
//   livescript run FILE.sc             compile the script and run its main()
//   livescript run FILE.bin            load a compiled script and run its main()
//   livescript check FILE.sc           compile it only, and report its errors
//   livescript compile FILE.sc [-o OUT.bin]
//                                      compile it and save the result (FILE.bin)
//   livescript FILE.sc|FILE.bin        the same as run (what opening a file does)
//
// A command (lifecycle ABI 1), like SolarOS's asm in a shell: it runs in the
// shell that started it, display or serial, and what it prints stays in that
// shell's terminal. A script that calls enableGraphicMode() borrows the screen
// (display.lease) until it ends; the terminal comes back then. The compiler
// and the script run on a worker of the thread service, for their stack
// (never on the shell's own task when there is one: a display shell has 8 KB).
#include "script_tasks.h"
#include "script_net.h"
#include "livescript.h"
#include "font5x7.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <strings.h>
#include <stddef.h>

#include "asm_execute.h"
#include "binding.h"
#include "compile_progress.h"
#include "script_executable.h"

#define LIVESCRIPT_VERSION "0.11.0"
// The worker's stack, from the thread service (internal RAM, one block):
// 16 KB, its largest, or less when internal RAM is short (Wi-Fi on a board
// with a large panel). The compiler needs about 9 KB for ballshader.sc;
// below 12 KB the command refuses rather than risk an overflow.
static const uint32_t workerStacks[] = {16384, 14336, 12288};

// ---- the screen ----
//
// enableGraphicMode() borrows the screen (display.lease, display0) and
// gives the script a frame of width x height RGB565 pixels, `display`;
// updateDisplay() shows it (gfx.blit_raster, gfx.present). Released when the
// script ends.
//
// With the proposed framebuffer service (a panel with its own frame buffers,
// the MaTouch), `display` is the panel's back buffer itself and
// updateDisplay() swaps the two at the next vertical blank (keepFrame(1): the
// new back buffer starts as a copy of the screen): no conversion, all 65536
// colours, and setPixelSize() as on solarOSmatouch.
// The lease is still taken, for its BLOCK_TERMINAL policy.
// enableDirectGraphicMode() instead borrows RGB565 buffers from the lease's
// frame presenter. updateDisplay() queues the buffer and returns the next one.

static solar_os_native_handle_t lease = 0;
static bool consoleGraphics = false;
static solar_os_gfx_t *surface = NULL;
static uint16_t *frame = NULL;
static uint16_t *display = NULL; // what the script sees as `uint16_t *display`
static uint32_t width = 0, height = 0, stride = 0;
// the whole screen, whatever setPixelSize() does: touchWidth(), touchHeight()
static uint16_t screenWidth = 0, screenHeight = 0;
// updateDisplay() draws the frame into the session's own surface with
// gfx.blit_raster (as RGB888), which SolarOS converts for its display:
// the 256 colours of a colour surface, or black and white with gray
// patterns. Then gfx.present shows that surface, the one the terminal also
// uses, so nothing else repaints over the picture. Scripts see monochrome = 1
// on a black-and-white display.
static uint32_t monochrome = 0;
static uint8_t *rgb888 = NULL;
static bool direct = false; // drawing into the panel's frame buffer (ls.fb)
static bool maTouchFramebuffer = false;
static uint8_t *leasedPixels = NULL; // writable buffer from the RGB565 presenter
static bool wireOrder = false; // RGB565 byte order requested by enableDirectGraphicMode()
static uint32_t leasedSubmissions = 0;
static bool swappedColors = false; // swapColorBytes() setting for scripts and the optional panel buffer
// With the panel's frame buffer, updateDisplay() swaps the two buffers, as
// the MaTouch sketches and solarOSmatouch did: the next back buffer holds the
// frame before last. keepFrame(1): it starts as a copy of the screen instead,
// for a script that only redraws what changed (a 768 KB copy, 50 to 77 ms a
// frame on the MaTouch; a plain swap takes none).
static bool keepFrame = false;
// where pixel (0, 0) is in the back buffer: 0, or the middle of the panel
// (setResolution(W400x240))
static uint32_t frameOrigin = 0;

static void releaseScreen();
static void scriptSwapColorBytes(int on);

static bool canSetFramebufferByteOrder()
{
    const auto *fb = ls.fb;
    return fb != NULL && fb->struct_size >= offsetof(solar_os_native_framebuffer_api_v1_t, set_swapped)
                                            + sizeof(fb->set_swapped) && fb->set_swapped;
}

static bool canPresentLeasedFrames(uint16_t width)
{
    const auto *api = ls.lease;
    const auto *gfx = ls.gfx;
    return width <= UINT16_MAX / sizeof(uint16_t) &&
        api->struct_size >= offsetof(solar_os_native_display_lease_api_v1_t, frames_take_stats)
                                + sizeof(api->frames_take_stats) &&
        api->frames_open && api->frames_acquire && api->frames_exchange &&
        api->frames_release && api->frames_take_stats &&
        gfx->struct_size >= offsetof(solar_os_native_gfx_api_v1_t, supports_frame_format)
                                + sizeof(gfx->supports_frame_format) &&
        gfx->supports_frame_format &&
        (gfx->supports_frame_format(surface, SOLAR_OS_DISPLAY_FORMAT_RGB565) ||
         gfx->supports_frame_format(surface, SOLAR_OS_DISPLAY_FORMAT_MONO1));
}

static int openLeasedFrames(uint16_t w, uint16_t h)
{
    const auto *api = ls.lease;
    int result = api->gfx_release(lease);
    if (result != 0)
        return result;
    surface = NULL;

    solar_os_frame_presenter_options_v1_t options = {};
    options.format = SOLAR_OS_DISPLAY_FORMAT_RGB565;
    options.width = w;
    options.height = h;
    options.stride = w * sizeof(uint16_t);
    options.allow_mono_fallback = true;
    result = api->frames_open(lease, &options);
    if (result != 0)
        return result;

    size_t bytes = 0;
    result = api->frames_acquire(lease, &leasedPixels, &bytes);
    if (result == 0 && bytes != (size_t)options.stride * h)
        return SOLAR_OS_NATIVE_ERROR_INVALID_SIZE;
    return result;
}

static bool foregroundTarget(char *name, size_t capacity)
{
    solar_os_gfx_t *sessionSurface = NULL;
    consoleGraphics = ls.foreground->console_gfx_acquire(&sessionSurface) == 0;
    return consoleGraphics && sessionSurface != NULL &&
        ls.gfx->display_target_name(sessionSurface, name, capacity);
}

static void enableGraphics(bool leasedFrames)
{
    if (surface != NULL || leasedPixels != NULL)
        return;
    const char *why = NULL;
    char busy[32] = "";
    char target[32] = "display0";
    uint16_t w = 0, h = 0;
    uint32_t fbWidth = 0, fbHeight = 0, fbStride = 0;
    const uint32_t policy = SOLAR_OS_NATIVE_DISPLAY_LEASE_BLOCK_TERMINAL |
        (leasedFrames ? SOLAR_OS_NATIVE_DISPLAY_LEASE_LOCK_ORIENTATION : 0U);
    if (ls.lease == NULL || ls.gfx == NULL)
        why = "this firmware has no screen for commands (display.lease, gfx)";
    else if (ls.foreground != NULL && !foregroundTarget(target, sizeof(target)))
        why = "the session display is unavailable";
    else if (ls.lease->open(target, "livescript", true, &lease, busy, sizeof(busy)) != 0)
    {
        lease = 0;
        why = busy[0] ? "the screen is busy" : "this board has no screen";
    }
    else if (ls.lease->set_policy(lease, policy, policy),
             // the terminal stays off the picture, and is redrawn whole once
             // the lease closes
             ls.lease->gfx_acquire(lease, &surface) != 0 || surface == NULL)
    {
        surface = NULL;
        why = "the screen cannot be drawn on";
    }
    else if (!ls.gfx->dimensions(surface, &w, &h) || w == 0 || h == 0)
        why = "the screen's size is unknown";
    else
    {
        screenWidth = w;
        screenHeight = h;
        const solar_os_display_format_t format = ls.gfx->format(surface);
        monochrome = format == SOLAR_OS_DISPLAY_FORMAT_MONO1 || format == SOLAR_OS_DISPLAY_FORMAT_INDEX2;
        if (leasedFrames && canPresentLeasedFrames(w))
        {
            if (openLeasedFrames(w, h) != 0)
                why = "could not open the RGB565 frame presenter";
        }
        else if (!leasedFrames && ls.fb != NULL && (!swappedColors || canSetFramebufferByteOrder()) &&
                 ls.fb->acquire(&fbWidth, &fbHeight, &fbStride) == 0)
            direct = true;
        else if ((frame = (uint16_t *)calloc((size_t)w * h, sizeof(uint16_t))) == NULL ||
                 (rgb888 = (uint8_t *)malloc((size_t)w * h * 3)) == NULL)
            why = "no memory for the frame";
    }
    if (why != NULL)
    {
        livescriptPrint("livescript: %s(): %s%s%s\n",
                        leasedFrames ? "enableDirectGraphicMode" : "enableGraphicMode",
                        why, busy[0] ? ", by " : "", busy);
        releaseScreen();
        livescriptAbort();
        return;
    }
    wireOrder = leasedFrames;
    if (direct)
    {
        width = fbWidth;
        height = fbHeight;
        stride = fbStride;
        maTouchFramebuffer = width == 800 && height == 480 && stride == 800;
        display = ls.fb->back();
        monochrome = 0;
        if (swappedColors) // swapColorBytes(1) came first
            scriptSwapColorBytes(1);
        return;
    }
    width = w;
    height = h;
    stride = w;
    display = leasedPixels != NULL ? reinterpret_cast<uint16_t *>(leasedPixels) : frame;
}

// The screen, the keys and the touch screen are main()'s: SolarOS's
// foreground calls belong to the thread that runs it. From one of the
// script's tasks (startTask()) they do nothing, and say so once. A task may
// still write into `display` (a frame drawn by several tasks), which main()
// then shows.
static bool fromTask(const char *what)
{
    executable *ex = livescriptRunning();
    if (ex == NULL || !scriptInTask(ex))
        return false;
    // still a place where the task stops (and gives its core back)
    livescriptStopIfRequested();
    static bool said = false;
    if (!said)
    {
        said = true;
        livescriptPrint("livescript: %s() in a task does nothing: the screen, keys and touch are main()'s\n", what);
    }
    return true;
}

static void scriptEnableGraphicMode() { if (!fromTask("enableGraphicMode")) enableGraphics(false); }
static void scriptEnableDirectGraphicMode() { if (!fromTask("enableDirectGraphicMode")) enableGraphics(true); }

// ---- text on the screen ----
//
// drawText()/drawNumber() queue text for the next updateDisplay(), which
// writes it with SolarOS's gfx.text over the frame, before presenting.

struct QueuedText
{
    int x, y; // y: the baseline
    int size; // textSize(): 1, the normal size
    uint32_t color;
    char text[48];
};
static QueuedText texts[24];
static int textCount = 0;
static QueuedText lastSoftwareTexts[24];
static int lastSoftwareTextCount = 0;
static bool softwareFrameReady = false;
static solar_os_gfx_color_t textColor = 0;
static uint16_t textColor565 = 0xFFFF; // the same, for the frame buffer
static bool textColorSet = false;
static int textSize = 1; // textSize(): each dot of the font n x n

static void queueText(int x, int y, const char *text)
{
    if ((surface == NULL && leasedPixels == NULL) || textCount == (int)(sizeof(texts) / sizeof(texts[0])))
        return;
    QueuedText *q = &texts[textCount++];
    q->x = x;
    q->y = y;
    q->size = textSize;
    if (!textColorSet)
    {
        textColor = monochrome ? ls.gfx->gray(0) : ls.gfx->rgb(255, 255, 255);
        textColor565 = monochrome ? 0 : 0xFFFF;
        textColorSet = true;
    }
    q->color = (direct || leasedPixels != NULL) ? textColor565 : textColor;
    strncpy(q->text, text != NULL ? text : "", sizeof(q->text) - 1);
    q->text[sizeof(q->text) - 1] = 0;
}

static void scriptDrawText(int x, int y, const char *text) { if (!fromTask("drawText")) queueText(x, y, text); }

static void scriptDrawNumber(int x, int y, int n)
{
    if (fromTask("drawNumber"))
        return;
    char text[16];
    snprintf(text, sizeof(text), "%d", n);
    queueText(x, y, text);
}

static void scriptTextColor(int r, int g, int b)
{
    if (ls.gfx == NULL)
        return;
    textColor = monochrome ? ls.gfx->gray((uint8_t)((r * 77 + g * 150 + b * 29) >> 8)) : ls.gfx->rgb(r, g, b);
    textColor565 = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3));
    textColorSet = true;
}

static void scriptTextSize(int n) { textSize = n < 1 ? 1 : n > 8 ? 8 : n; }

// The 5x7 font's dot size: twice textSize() on the frame buffer (whose
// screens are big), textSize() on a leased frame or with gfx.
static int textScale(const QueuedText *t) { return (direct ? 2 : 1) * t->size; }

// Text straight into the frame buffer: the 5x7 font, each dot scale x scale,
// 6 dots a character, the baseline at y as with gfx.text.
static void drawTextDirect(uint16_t *buffer, const QueuedText *t, bool swap)
{
    const int scale = textScale(t);
    int x = t->x;
    const int top = t->y - 7 * scale;
    const uint16_t color = swap ? __builtin_bswap16(t->color) : (uint16_t)t->color;
    for (const char *c = t->text; *c != 0; c++, x += 6 * scale)
        for (int col = 0; col < 5; col++)
        {
            const uint8_t bits = font5x7[(uint8_t)*c * 5 + col];
            for (int row = 0; row < 7; row++)
            {
                if ((bits & (1 << row)) == 0)
                    continue;
                for (int dy = 0; dy < scale; dy++)
                    for (int dx = 0; dx < scale; dx++)
                    {
                        const int px = x + col * scale + dx, py = top + row * scale + dy;
                        if (px >= 0 && py >= 0 && px < (int)width && py < (int)height)
                            buffer[(size_t)py * stride + px] = color;
                    }
            }
        }
}

static void drawQueuedText()
{
    const bool swap = leasedPixels != NULL || swappedColors;
    for (int i = 0; i < textCount; i++)
        drawTextDirect(display, &texts[i], swap);
    textCount = 0;
}

static void presentSoftwareFrame()
{
    if (!softwareFrameReady)
        return;
    solar_os_gfx_raster_t raster = {};
    raster.pixels = rgb888;
    raster.pixels_size = (size_t)width * height * 3;
    raster.width = width;
    raster.height = height;
    raster.stride = (size_t)width * 3;
    raster.format = SOLAR_OS_GFX_RASTER_RGB888;
    (void)ls.gfx->blit_raster(surface, &raster, 0, 0, (int)width, (int)height, NULL);
    for (int i = 0; i < lastSoftwareTextCount; i++)
    {
        const QueuedText &text = lastSoftwareTexts[i];
        ls.gfx->set_color(surface, text.color);
        if (text.size == 1)
        {
            ls.gfx->text(surface, text.x, text.y, text.text);
            continue;
        }
        // bigger: the 5x7 font, a rectangle a dot
        const int scale = text.size, top = text.y - 7 * scale;
        int x = text.x;
        for (const char *c = text.text; *c != 0; c++, x += 6 * scale)
            for (int col = 0; col < 5; col++)
            {
                const uint8_t bits = font5x7[(uint8_t)*c * 5 + col];
                for (int row = 0; row < 7; row++)
                    if (bits & (1 << row))
                        ls.gfx->fill_rect(surface, x + col * scale, top + row * scale, scale, scale);
            }
    }
    ls.gfx->present(surface);
}

// The frame buffer path: the text is drawn on the frame shown, but the
// script's own frame must not keep it, as with gfx.text on a surface: what is
// under each text is saved first and put back once that buffer is the one to
// draw into again (right after the swap with keepFrame(1), whose copy carries
// the text; two frames later otherwise, when the buffer comes back).

struct UnderText
{
    uint16_t *buffer = NULL; // the frame buffer the text was drawn on
    uint16_t *pixels = NULL; // what was under it
    QueuedText where[sizeof(texts) / sizeof(texts[0])];
    int count = 0;
};
static UnderText underText[2];

static void saveUnderText(UnderText *u, uint16_t *buffer)
{
    size_t saved = 0;
    for (int i = 0; i < textCount; i++)
        saved += strlen(texts[i].text) * 6 * textScale(&texts[i]) * 7 * textScale(&texts[i]);
    u->pixels = saved != 0 ? (uint16_t *)malloc(saved * sizeof(uint16_t)) : NULL;
    if (u->pixels == NULL)
        return;
    u->buffer = buffer;
    u->count = textCount;
    uint16_t *p = u->pixels;
    for (int i = 0; i < textCount; i++)
    {
        u->where[i] = texts[i];
        const int k = textScale(&texts[i]);
        const int w = (int)strlen(texts[i].text) * 6 * k, top = texts[i].y - 7 * k;
        for (int y = top; y < top + 7 * k; y++)
            for (int x = texts[i].x; x < texts[i].x + w; x++)
                *p++ = x >= 0 && y >= 0 && x < (int)width && y < (int)height ? buffer[(size_t)y * stride + x] : 0;
    }
}

static void restoreUnderText(UnderText *u, uint16_t *into)
{
    if (u->pixels == NULL)
        return;
    const uint16_t *p = u->pixels;
    for (int i = 0; i < u->count; i++)
    {
        const int k = textScale(&u->where[i]);
        const int w = (int)strlen(u->where[i].text) * 6 * k, top = u->where[i].y - 7 * k;
        for (int y = top; y < top + 7 * k; y++)
            for (int x = u->where[i].x; x < u->where[i].x + w; x++, p++)
                if (x >= 0 && y >= 0 && x < (int)width && y < (int)height)
                    into[(size_t)y * stride + x] = *p;
    }
    free(u->pixels);
    u->pixels = NULL;
    u->buffer = NULL;
    u->count = 0;
}

static void forgetUnderText()
{
    for (int i = 0; i < 2; i++)
    {
        free(underText[i].pixels);
        underText[i].pixels = NULL;
        underText[i].buffer = NULL;
        underText[i].count = 0;
    }
}

static void showDirect()
{
    uint16_t *drawn = display;
    UnderText *slot = underText[0].pixels == NULL ? &underText[0] : &underText[1];
    if (textCount != 0)
        saveUnderText(slot, drawn);
    drawQueuedText();
    ls.fb->show(keepFrame ? 1 : 0);
    display = ls.fb->back() + frameOrigin;
    if (keepFrame)
    {
        // the copy of the screen has the text: what was under it, back
        restoreUnderText(slot, display);
        return;
    }
    // the buffer coming back may hold the text drawn on it two frames ago
    for (int i = 0; i < 2; i++)
        if (underText[i].buffer == display)
            restoreUnderText(&underText[i], display);
}

static void scriptUpdateDisplay()
{
    if (fromTask("updateDisplay"))
        return;
    livescriptStopIfRequested();
    if (leasedPixels != NULL)
    {
        drawQueuedText();
        int result = ls.lease->frames_exchange(lease, &leasedPixels);
        if (result != 0)
        {
            livescriptPrint("livescript: direct frame exchange failed (%d)\n", result);
            livescriptAbort();
            return;
        }
        display = reinterpret_cast<uint16_t *>(leasedPixels);
        ++leasedSubmissions;
        return;
    }
    if (direct)
    {
        showDirect();
        return;
    }
    if (surface == NULL)
        return;
    // RGB565 to RGB888, for blit_raster
    uint32_t n = width * height;
    uint8_t *out = rgb888;
    const bool swap = wireOrder || swappedColors;
    for (uint32_t i = 0; i < n; i++)
    {
        uint16_t c = swap ? __builtin_bswap16(frame[i]) : frame[i];
        uint8_t r = (uint8_t)((c >> 11) & 31), g = (uint8_t)((c >> 5) & 63), b = (uint8_t)(c & 31);
        *out++ = (uint8_t)((r << 3) | (r >> 2));
        *out++ = (uint8_t)((g << 2) | (g >> 4));
        *out++ = (uint8_t)((b << 3) | (b >> 2));
    }
    memcpy(lastSoftwareTexts, texts, (size_t)textCount * sizeof(*texts));
    lastSoftwareTextCount = textCount;
    textCount = 0;
    softwareFrameReady = true;
    presentSoftwareFrame();
}

// Present a script's own packed RGB565 canvas, preserving its aspect ratio.
static void scriptPresentCanvas(const uint16_t *pixels, int canvasWidth, int canvasHeight, int fit)
{
    if (fromTask("presentCanvas"))
        return;
    livescriptStopIfRequested();
    if (display == NULL || pixels == NULL || canvasWidth <= 0 || canvasWidth > UINT16_MAX ||
        canvasHeight <= 0 || canvasHeight > UINT16_MAX)
        return;

    const uint32_t srcWidth = canvasWidth, srcHeight = canvasHeight;
    uint32_t viewWidth = srcWidth, viewHeight = srcHeight;
    if (fit || srcWidth > width || srcHeight > height)
    {
        viewWidth = width;
        viewHeight = width * srcHeight / srcWidth;
        if (viewHeight > height)
        {
            viewHeight = height;
            viewWidth = height * srcWidth / srcHeight;
        }
        if (viewWidth == 0)
            viewWidth = 1;
        if (viewHeight == 0)
            viewHeight = 1;
    }
    const uint32_t left = (width - viewWidth) / 2, top = (height - viewHeight) / 2;
    for (uint32_t y = 0; y < height; y++)
    {
        uint16_t *row = display + y * stride;
        if (y < top || y >= top + viewHeight)
        {
            memset(row, 0, width * sizeof(*row));
            continue;
        }
        const uint16_t *src = pixels + ((y - top) * srcHeight / viewHeight) * srcWidth;
        uint16_t *dst = row + left;
        memset(row, 0, left * sizeof(*row));
        if (viewWidth == srcWidth)
            memcpy(dst, src, viewWidth * sizeof(*dst));
        else
            for (uint32_t x = 0; x < viewWidth; x++)
                dst[x] = src[x * srcWidth / viewWidth];
        memset(dst + viewWidth, 0, (width - left - viewWidth) * sizeof(*dst));
    }
    scriptUpdateDisplay();
}

static void scriptKeepFrame(int on) { keepFrame = on != 0; }

// setPixelSize(n): each pixel shown as n x n pixels of the panel (1..5), the
// picture smaller by as much: width and height change, stride does not.
// Only with the panel's frame buffer; elsewhere nothing changes.
static bool setFramebufferPixelSize(int size)
{
    uint32_t w = 0, h = 0;
    if (!direct || size < 1 || ls.fb->set_pixel_size((uint32_t)size, &w, &h) != 0)
        return false;
    width = w;
    height = h;
    frameOrigin = 0;
    display = ls.fb->back();
    forgetUnderText(); // both buffers were cleared
    return true;
}

static void scriptSetPixelSize(int size) { if (!fromTask("setPixelSize")) (void)setFramebufferPixelSize(size); }

static char scriptPath[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];

static bool readContents(const char *path, void *buffer, uint32_t size)
{
    uint8_t *data = static_cast<uint8_t *>(buffer);
    uint32_t done = 0;
    while (done < size)
    {
        livescriptStopIfRequested();
        size_t want = size - done > SOLAR_OS_NATIVE_STORAGE_READ_MAX ? SOLAR_OS_NATIVE_STORAGE_READ_MAX : size - done;
        size_t got = 0;
        if (ls.storage->read_file(ls.storage->context, path, done, data + done, want, &got) != 0 || got == 0)
        {
            livescriptPrint("livescript: %s: read failed at byte %u\n", path, (unsigned)done);
            return false;
        }
        done += (uint32_t)got;
    }
    return true;
}

// a file the script names: a bare name next to the script; false when it
// is not there
bool livescriptScriptFile(const char *name, char *out, size_t size)
{
    if (name == NULL || *name == 0)
        return false;
    char joined[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    const char *slash = strrchr(scriptPath, '/');
    int length = strchr(name, '/') == NULL && slash != NULL
        ? snprintf(joined, sizeof(joined), "%.*s/%s", (int)(slash - scriptPath), scriptPath, name)
        : snprintf(joined, sizeof(joined), "%s", name);
    uint32_t bytes = 0;
    return length >= 0 && (size_t)length < sizeof(joined) &&
           ls.storage->resolve_path(ls.storage->context, joined, out, size) == 0 &&
           ls.storage->file_size(ls.storage->context, out, &bytes) == 0;
}

static int scriptLoadFile(const char *name, uint8_t *buffer, int max)
{
    livescriptStopIfRequested();
    if (name == NULL || *name == 0 || buffer == NULL || max <= 0)
        return -1;
    char joined[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    const char *slash = strrchr(scriptPath, '/');
    int length = strchr(name, '/') == NULL && slash != NULL
        ? snprintf(joined, sizeof(joined), "%.*s/%s", (int)(slash - scriptPath), scriptPath, name)
        : snprintf(joined, sizeof(joined), "%s", name);
    if (length < 0 || (size_t)length >= sizeof(joined))
    {
        livescriptPrint("livescript: loadFile(): path too long\n");
        return -1;
    }
    char path[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    void *ctx = ls.storage->context;
    uint32_t size = 0;
    if (ls.storage->resolve_path(ctx, joined, path, sizeof(path)) != 0 || ls.storage->file_size(ctx, path, &size) != 0)
    {
        livescriptPrint("livescript: loadFile(): %s: cannot open file\n", joined);
        return -1;
    }
    const uint32_t want = size < (uint32_t)max ? size : (uint32_t)max;
    return readContents(path, buffer, want) ? (int)want : -1;
}

// ---- solarOSmatouch's asm names ----
//
// What the games written for solarOSmatouch's `asm` command (its
// examples/asm) find there besides the names above, so that they run here
// as they are: the command's parameters, the WAD next to the script, the
// Game Boy cartridges, setResolution() and a few maths functions.

// livescript run game.sc 1 2: argc 2, arg(0) 1, argstr(1) "2"
#define ARGS_MAX 8
static int scriptArgc = 0;
static char scriptArgText[ARGS_MAX][64];

static void setScriptArgs(char **texts, int count)
{
    scriptArgc = 0;
    for (int i = 0; i < count && i < ARGS_MAX; i++)
    {
        snprintf(scriptArgText[i], sizeof(scriptArgText[i]), "%s", texts[i] != NULL ? texts[i] : "");
        scriptArgc = i + 1;
    }
}

static int scriptArg(int i) { return i >= 0 && i < scriptArgc ? (int)strtol(scriptArgText[i], NULL, 0) : 0; }
static float scriptArgf(int i) { return i >= 0 && i < scriptArgc ? strtof(scriptArgText[i], NULL) : 0.0f; }
static char *scriptArgstr(int i)
{
    static char empty[1] = "";
    return i >= 0 && i < scriptArgc ? scriptArgText[i] : empty;
}

// The whole of a file into a new block (at least `least` bytes), or NULL;
// `quiet`: nothing said when there is no such file.
static uint8_t *loadWhole(const char *path, uint32_t *size, uint32_t least, uint32_t limit, bool quiet)
{
    char resolved[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    void *ctx = ls.storage->context;
    uint32_t n = 0;
    if (ls.storage->resolve_path(ctx, path, resolved, sizeof(resolved)) != 0 ||
        ls.storage->file_size(ctx, resolved, &n) != 0)
    {
        if (!quiet)
            livescriptPrint("livescript: %s: no such file\n", path);
        return NULL;
    }
    if (n > limit)
        return NULL;
    uint8_t *data = (uint8_t *)malloc(n > least ? n : least);
    if (data == NULL)
    {
        livescriptPrint("livescript: %s: no memory for its %u bytes\n", path, (unsigned)n);
        return NULL;
    }
    if (!readContents(resolved, data, n))
    {
        free(data);
        return NULL;
    }
    if (n < least)
        memset(data + n, 0, least - n);
    *size = n;
    return data;
}

// The WAD next to the script (game.sc or game.bin -> game.wad), read before
// main(): wad[] its bytes, wadLoaded 1 when there is one, wadFind("TITLEPIC")
// and wadSprite("HUSK", frame, angle) where a lump starts in wad[], -1 if
// none. A WAD: "PWAD", the number of entries, where the directory is; the
// directory: offset, size, an 8-character name each.
static uint8_t *wad = NULL;
static int wadLoaded = 0;
static uint32_t wadEntries = 0, wadDirectory = 0;

static uint32_t wadValue(const uint8_t *field)
{
    uint32_t value;
    memcpy(&value, field, sizeof(value));
    return value;
}

static bool validWad(const uint8_t *data, uint32_t size)
{
    if (size < 12 || (memcmp(data, "PWAD", 4) != 0 && memcmp(data, "IWAD", 4) != 0))
        return false;
    const uint32_t entries = wadValue(data + 4), directory = wadValue(data + 8);
    if (directory < 12 || directory > size || entries > (size - directory) / 16)
        return false;
    for (uint32_t i = 0; i < entries; i++)
    {
        const uint8_t *entry = data + directory + 16 * i;
        const uint32_t offset = wadValue(entry), length = wadValue(entry + 4);
        if (offset > size || offset > INT32_MAX || length > size - offset)
            return false;
    }
    wadEntries = entries;
    wadDirectory = directory;
    return true;
}

static void loadWad(const char *script)
{
    char path[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    // Playground runs the cached game.sc.playground.bin beside game.sc.
    static const char cacheSuffix[] = ".sc.playground.bin";
    const size_t scriptLength = strlen(script);
    const char *dot = strrchr(script, '.');
    if (scriptLength >= sizeof(cacheSuffix) - 1 &&
        strcmp(script + scriptLength - (sizeof(cacheSuffix) - 1), cacheSuffix) == 0)
        dot = script + scriptLength - (sizeof(cacheSuffix) - 1);
    const int stem = dot != NULL && strchr(dot, '/') == NULL ? (int)(dot - script) : (int)scriptLength;
    if (snprintf(path, sizeof(path), "%.*s.wad", stem, script) >= (int)sizeof(path))
        return;
    uint32_t size = 0;
    wad = loadWhole(path, &size, 0, UINT32_MAX, true);
    if (wad != NULL && !validWad(wad, size))
    {
        // GT 32 reads its CitySandbox WAD via loadFile().
        if (size < 4 || memcmp(wad, "CWAD", 4) != 0)
            livescriptPrint("livescript: %s: invalid WAD, ignored\n", path);
        free(wad);
        wad = NULL;
    }
    wadLoaded = wad != NULL ? 1 : 0;
}

static int scriptWadFind(const char *name)
{
    if (wad == NULL || name == NULL)
        return -1;
    for (uint32_t i = 0; i < wadEntries; i++)
    {
        const uint8_t *entry = wad + wadDirectory + 16 * i;
        if (strncmp((const char *)entry + 8, name, 8) == 0)
            return (int)wadValue(entry);
    }
    return -1;
}

static int scriptWadSprite(const char *prefix, int frame, int angle)
{
    char name[9];
    snprintf(name, sizeof(name), "%s%c%d", prefix, 'A' + frame, angle);
    return scriptWadFind(name);
}

// The Game Boy emulator's cartridges (gameboy.sc): the .gb files of the
// script's folder, /flash and /sdcard. romCount() lists them again,
// romNameChar(i, j) gives the letters of a name, romLoad(i) reads one for
// rom[] and returns its size (0 when it can't).
#define ROMS_MAX 64
static char (*romPaths)[SOLAR_OS_NATIVE_STORAGE_PATH_MAX] = NULL;
static int romCount = 0;
static uint8_t *rom = NULL;

static void listRoms(const char *dir)
{
    char resolved[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    void *ctx = ls.storage->context;
    if (ls.storage->resolve_path(ctx, dir, resolved, sizeof(resolved)) != 0)
        return;
    const size_t len = strlen(resolved);
    for (int i = 0; i < romCount; i++) // listed already (the script's folder)
    {
        const char *slash = strrchr(romPaths[i], '/');
        if ((size_t)(slash - romPaths[i]) == len && strncmp(romPaths[i], resolved, len) == 0)
            return;
    }
    solar_os_native_storage_entry_v1_t e;
    bool more = true;
    for (uint32_t cursor = 0; more && romCount < ROMS_MAX; cursor++)
    {
        if (ls.storage->directory_entry(ctx, resolved, cursor, &e, &more) != 0)
            break;
        size_t n = strlen(e.name);
        if ((e.flags & SOLAR_OS_NATIVE_STORAGE_ENTRY_FILE) && n > 3 && strcasecmp(e.name + n - 3, ".gb") == 0 &&
            len + n + 2 <= SOLAR_OS_NATIVE_STORAGE_PATH_MAX)
        {
            char *out = romPaths[romCount++];
            memcpy(out, resolved, len);
            out[len] = '/';
            memcpy(out + len + 1, e.name, n + 1);
        }
    }
}

static int scriptRomCount()
{
    const solar_os_native_storage_api_v1_t *s = ls.storage;
    if (s->struct_size < offsetof(solar_os_native_storage_api_v1_t, directory_entry) + sizeof(void *) ||
        s->directory_entry == NULL)
        return 0;
    if (romPaths == NULL &&
        (romPaths = (char (*)[SOLAR_OS_NATIVE_STORAGE_PATH_MAX])malloc(ROMS_MAX * SOLAR_OS_NATIVE_STORAGE_PATH_MAX)) == NULL)
        return 0;
    romCount = 0;
    char folder[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    const char *slash = strrchr(scriptPath, '/');
    if (slash != NULL)
        snprintf(folder, sizeof(folder), "%.*s", slash == scriptPath ? 1 : (int)(slash - scriptPath), scriptPath);
    else
        snprintf(folder, sizeof(folder), ".");
    listRoms(folder);
    listRoms("/flash");
    listRoms("/sdcard");
    return romCount;
}

static int scriptRomNameChar(int i, int j)
{
    if (i < 0 || i >= romCount || j < 0)
        return 0;
    const char *name = strrchr(romPaths[i], '/') + 1;
    return j < (int)strlen(name) ? (uint8_t)name[j] : 0;
}

static int scriptRomLoad(int i)
{
    free(rom);
    rom = NULL;
    if (i < 0 || i >= romCount)
        return 0;
    uint32_t size = 0;
    // 32 KB at least: the emulator reads the first two banks
    rom = loadWhole(romPaths[i], &size, 32768, 4u * 1024u * 1024u, false);
    return rom != NULL ? (int)size : 0;
}

static void releaseAsmNames()
{
    free(wad);
    wad = NULL;
    wadLoaded = 0;
    wadEntries = wadDirectory = 0;
    free(rom);
    rom = NULL;
    free(romPaths);
    romPaths = NULL;
    romCount = 0;
    scriptArgc = 0;
}

// setResolution(): asm's resolutions are values here. Mwxh: each pixel
// 800 / w panel pixels square (setPixelSize()); W400x240: 400 x 240 pixels
// shown once, in the middle of the panel (pixel size 1, `display` starting
// there, rows still `stride` apart, black around).
static int resolutionValues[] = {1, 2, 3, 4, 5, 7};
static const char *const resolutionNames[] = {"M800x480", "M400x240", "M266x160", "M200x120", "M160x96", "W400x240"};

// Some MaTouch scripts use a fixed stride of 800 or address all 480 rows
// even at a reduced pixel size.
static bool requireMaTouchFramebuffer()
{
    if (maTouchFramebuffer)
        return true;
    livescriptPrint("livescript: this script needs the MaTouch 800 x 480 framebuffer\n");
    livescriptAbort();
    return false;
}

// setPixelsize(n), asm's spelling: setPixelSize(n), and the 800 / n x 480 / n
// picture asm gives there
static void scriptAsmSetPixelSize(int size)
{
    if (fromTask("setPixelsize"))
        return;
    if (requireMaTouchFramebuffer() && !setFramebufferPixelSize(size))
    {
        livescriptPrint("livescript: cannot set MaTouch pixel size %d\n", size);
        livescriptAbort();
    }
}

static void scriptSetResolution(int r)
{
    if (fromTask("setResolution"))
        return;
    if (r != 7)
    {
        scriptAsmSetPixelSize(r);
        return;
    }
    if (!requireMaTouchFramebuffer())
        return;
    if (!setFramebufferPixelSize(1) || width != 800 || height != 480)
    {
        livescriptPrint("livescript: cannot open the MaTouch 400 x 240 window\n");
        livescriptAbort();
        return;
    }
    frameOrigin = ((height - 240) / 2) * stride + (width - 400) / 2;
    width = 400;
    height = 240;
    display = ls.fb->back() + frameOrigin;
}

static float scriptSin(float x) { return sinf(x); }
static float scriptAtan2(float y, float x) { return atan2f(y, x); }
static float scriptHypot(float x, float y) { return hypotf(x, y); }
static float scriptLog(float x) { return logf(x); }
static uint8_t scriptSin8(uint8_t theta) { return (uint8_t)(128.0f + 127.0f * sinf(theta * (6.2831853f / 256.0f))); }

static void scriptClear()
{
    if (fromTask("clear"))
        return;
    if ((direct || leasedPixels != NULL) && display != NULL)
        for (uint32_t y = 0; y < height; y++)
            memset(display + (size_t)y * stride, 0, (size_t)width * 2);
    else if (frame != NULL)
        memset(frame, 0, (size_t)width * height * 2);
}

static uint16_t scriptColor565(int r, int g, int b)
{
    const uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3));
    return swappedColors ? __builtin_bswap16(c) : c;
}

static void scriptSwapColorBytes(int on)
{
    if (direct && (canSetFramebufferByteOrder() ? ls.fb->set_swapped(on != 0) != 0 : on != 0))
    {
        livescriptPrint("livescript: framebuffer cannot change RGB565 byte order\n");
        livescriptAbort();
        return;
    }
    swappedColors = on != 0;
}

// FastLED's hsv2rgb_rainbow(h, s, v), as an RGB565 pixel: what scripts
// written for ESPLiveScript's other hosts call hsv2().
static uint8_t scale8(uint8_t i, uint8_t scale) { return (uint8_t)(((uint16_t)i * (1 + scale)) >> 8); }
static uint8_t scale8Video(uint8_t i, uint8_t scale)
{
    return (uint8_t)((((uint16_t)i * scale) >> 8) + ((i && scale) ? 1 : 0));
}

static uint16_t scriptHsv2(int hue, int sat, int val)
{
    uint8_t h = (uint8_t)hue, s = (uint8_t)sat, v = (uint8_t)val;
    uint8_t offset8 = (uint8_t)((h & 31) << 3);
    uint8_t third = scale8(offset8, 85), twothirds = scale8(offset8, 170);
    uint8_t r = 0, g = 0, b = 0;
    switch (h >> 5)
    {
    case 0: r = 255 - third; g = third; break;
    case 1: r = 171; g = 85 + third; break;
    case 2: r = 171 - twothirds; g = 170 + third; break;
    case 3: g = 255 - third; b = third; break;
    case 4: g = 171 - twothirds; b = 85 + twothirds; break;
    case 5: r = third; b = 255 - third; break;
    case 6: r = 85 + third; b = 171 - third; break;
    default: r = 170 + third; b = 85 - third; break;
    }
    if (s != 255)
    {
        if (s == 0)
            r = g = b = 255;
        else
        {
            uint8_t desat = scale8(255 - s, 255 - s);
            uint8_t satscale = 255 - desat;
            r = scale8(r, satscale) + desat;
            g = scale8(g, satscale) + desat;
            b = scale8(b, satscale) + desat;
        }
    }
    if (v != 255)
    {
        v = scale8Video(v, v);
        if (v == 0)
            r = g = b = 0;
        else
        {
            r = scale8(r, v);
            g = scale8(g, v);
            b = scale8(b, v);
        }
    }
    return scriptColor565(r, g, b);
}

// ---- the keyboard ----
//
// readKey(), keyHeld() and pause(), as solarOSmatouch's asm has them: the
// Display sessions receive the normal SolarOS key queue. A standalone command
// can capture one keyboard on its first input call. Both paths use the active
// layout by default and pass SolarOS key codes for navigation and control keys.

static solar_os_native_handle_t keyboard = 0;
static bool keyboardTried = false;
static bool physicalKeys = false;
static uint8_t keyRing[64];
static uint8_t keyHead = 0, keyTail = 0;
struct HeldKey
{
    uint16_t physical;
    solar_os_input_source_t source;
    uint8_t key;
};
static HeldKey heldKeys[SOLAR_OS_INPUT_MAX_PRESSED_KEYS];

// Prefer a keyboard, then the source with the most key events. Leave the
// dedicated power key to SolarOS.
static void openKeyboard()
{
    if (ls.foreground != NULL || keyboardTried)
        return;
    keyboardTried = true;
    keyboard = 0;
    if (ls.input == NULL)
        return;
    char best[SOLAR_OS_INPUT_SOURCE_NAME_MAX] = "";
    uint32_t bestEvents = 0;
    bool bestIsKeyboard = false;
    for (size_t i = 0; i < ls.input->source_count(); i++)
    {
        solar_os_input_source_info_t info;
        if (!ls.input->source_get(i, &info) || !info.ready ||
            (info.capabilities & SOLAR_OS_INPUT_CAP_KEY_EVENTS) == 0 || strcmp(info.name, "system-key") == 0)
            continue;
        solar_os_input_source_diagnostics_t diagnostics;
        const uint32_t events = ls.input->source_get_diagnostics(info.source, &diagnostics) ? diagnostics.key_events : 0;
        const bool isKeyboard = info.source_class == SOLAR_OS_INPUT_SOURCE_KEYBOARD;
        if (best[0] == 0 || (isKeyboard && !bestIsKeyboard) || (isKeyboard == bestIsKeyboard && events > bestEvents))
        {
            strncpy(best, info.name, sizeof(best) - 1);
            best[sizeof(best) - 1] = 0;
            bestEvents = events;
            bestIsKeyboard = isKeyboard;
        }
    }
    if (best[0] == 0 || ls.input->keyboard_open(best, false, &keyboard) != 0)
        keyboard = 0;
}

static void closeKeyboard()
{
    if (keyboard != 0)
        (void)ls.input->keyboard_close(keyboard);
    keyboard = 0;
    keyboardTried = false;
    physicalKeys = false;
    keyHead = keyTail = 0;
    memset(heldKeys, 0, sizeof(heldKeys));
}

static void scriptUsePhysicalKeys()
{
    physicalKeys = true;
}

// The character or key code an event gives (0: none).
static uint8_t keyOf(solar_os_input_key_event_t event)
{
    if (physicalKeys && ls.input != NULL && event.usage != SOLAR_OS_INPUT_USAGE_NONE)
    {
        // Resolve the canonical HID position in the unshifted US layout.
        // Navigation keys and other non-printable keys use their original code.
        solar_os_input_key_event_t position = event;
        position.key = SOLAR_OS_KEY_LAYOUT_TEXT;
        position.layout_tag = SOLAR_OS_INPUT_KEYBOARD_LAYOUT_US + 1U;
        position.modifiers = 0;
        solar_os_input_text_t text = {};
        if (ls.input->resolve_layout_key(&position, &text) == 0 &&
            text.codepoint >= ' ' && text.codepoint <= '~')
            return (uint8_t)text.codepoint;
    }

    uint8_t key = event.key;
    if (key == SOLAR_OS_KEY_LAYOUT_TEXT || key == SOLAR_OS_KEY_LAYOUT_TEXT_CAPS)
    {
        solar_os_input_text_t text = {0, 0};
        if (ls.input == NULL || ls.input->resolve_layout_key(&event, &text) != 0 ||
            text.codepoint == 0 || text.codepoint > 255)
            return 0;
        key = (uint8_t)text.codepoint;
    }
    if (physicalKeys && key >= 'A' && key <= 'Z')
        return (uint8_t)(key - 'A' + 'a');
    return key;
}

static bool readKeyEvent(solar_os_input_key_event_t *event, bool *reset)
{
    if (ls.foreground != NULL)
    {
        solar_os_native_foreground_key_v1_t key = {};
        bool available = false;
        if (ls.foreground->read_key(&key, &available) != 0 || !available)
            return false;
        *event = {};
        event->source = key.source;
        event->physical_key = key.physical_key;
        event->usage = key.usage;
        event->key = key.key;
        event->modifiers = key.modifiers;
        event->action = (solar_os_input_key_action_t)key.action;
        *reset = key.reset;
        return true;
    }
    return keyboard != 0 && ls.input->keyboard_read(keyboard, event, reset) == 0;
}

bool livescriptPollKeyboard()
{
    for (size_t read = 0; read < sizeof(keyRing); ++read)
    {
        solar_os_input_key_event_t event;
        bool reset;
        if (!readKeyEvent(&event, &reset))
            break;
        if (reset)
        {
            memset(heldKeys, 0, sizeof(heldKeys));
            keyHead = keyTail = 0;
            continue;
        }
        const uint8_t key = keyOf(event);
        const bool released = event.action == SOLAR_OS_INPUT_KEY_RELEASE;
        if (!released && (event.key == SOLAR_OS_KEY_APP_EXIT || event.key == 0x1d || event.key == 3 ||
            ((event.modifiers & SOLAR_OS_INPUT_MOD_CTRL) != 0 &&
             (event.key == 'c' || event.key == 'C' || key == 'c' || key == 'C'))))
            return true;

        // Physical identities are local to each source. The foreground
        // service also gives character-only taps a timed press and release.
        if (event.physical_key != SOLAR_OS_INPUT_PHYSICAL_NONE || (ls.foreground != NULL && key != 0))
        {
            HeldKey *slot = NULL;
            for (auto &held : heldKeys)
            {
                if (held.key != 0 && held.source == event.source && held.physical == event.physical_key &&
                    (event.physical_key != SOLAR_OS_INPUT_PHYSICAL_NONE || held.key == key))
                {
                    slot = &held;
                    break;
                }
                if (slot == NULL && held.key == 0 && event.action == SOLAR_OS_INPUT_KEY_PRESS)
                    slot = &held;
            }
            if (slot != NULL && released)
                *slot = {};
            else if (slot != NULL && event.action == SOLAR_OS_INPUT_KEY_PRESS)
                *slot = {event.physical_key, event.source, key};
        }
        if (released || key == 0)
            continue;
        const uint8_t next = (uint8_t)((keyHead + 1) % sizeof(keyRing));
        if (next != keyTail)
        {
            keyRing[keyHead] = key;
            keyHead = next;
        }
    }
    return false;
}

// ---- the touch screen ----
//
// touched(), touchX(), touchY(), touchIn(x0, y0, x1, y1), touchWidth() and
// touchHeight(). The finger comes from the foreground session's pointer queue
// (read_pointer()), which SolarOS routes to the script's display and rotates
// with it: x and y are in that display's pixels, whatever setPixelSize()
// does. SolarOS reports one finger. touchX() and touchY() keep the last place
// after the finger is lifted. Without the queue (older firmware, or no
// display session), touched() stays 0.

static int touchDown = 0, touchLastX = 0, touchLastY = 0;
// A tap can come and go between two looks (a frame drawn in between):
// touched() still sees it down once, then its release applies.
static int touchUnseen = 0;          // pressed, not yet reported by touched()
static int touchReleasePending = 0;  // released while unseen

static bool canReadPointer()
{
    const auto *fg = ls.foreground;
    return fg != NULL && fg->struct_size >= offsetof(solar_os_native_foreground_api_v1_t, read_pointer)
                                            + sizeof(fg->read_pointer) && fg->read_pointer != NULL;
}

// One finger event, from either source below.
static void touchEvent(int x, int y, bool press, bool release)
{
    touchLastX = x;
    touchLastY = y;
    if (press)
    {
        touchDown = touchUnseen = 1;
        touchReleasePending = 0;
    }
    else if (release)
    {
        if (touchUnseen)
            touchReleasePending = 1;
        else
            touchDown = 0;
    }
}

static void touchLost() { touchDown = touchUnseen = touchReleasePending = 0; }

// Firmware whose LiveScript launcher has no pointer events (SolarOS 4.19.7
// and before): read_pointer() answers NOT_SUPPORTED, and the touch panel is
// captured directly (input.pointer_open), as LiveScript 0.9 did, until the
// script ends or leaves the foreground. Its places are in panel pixels: the
// screen's on the boards whose panel and display are turned alike.
static bool pointerQueueMissing = false;
static solar_os_native_handle_t touchPanel = 0;

static bool canCapturePanel()
{
    const auto *in = ls.input;
    return in != NULL && in->struct_size >= offsetof(solar_os_native_input_api_v1_t, pointer_close)
                                            + sizeof(in->pointer_close) && in->pointer_close != NULL;
}

static void pollTouchPanel()
{
    if (touchPanel == 0)
    {
        for (size_t i = 0; i < ls.input->source_count(); i++)
        {
            solar_os_input_source_info_t info;
            if (!ls.input->source_get(i, &info) || !info.ready ||
                (info.capabilities & SOLAR_OS_INPUT_CAP_POINTER_ABSOLUTE) == 0)
                continue;
            // INVALID_STATE while a finger is down: tried again next time
            if (ls.input->pointer_open(info.name, &touchPanel) == 0)
                break;
            touchPanel = 0;
        }
        if (touchPanel == 0)
            return;
    }
    solar_os_input_pointer_sample_t sample;
    bool reset = false;
    for (int i = 0; i < 64 && ls.input->pointer_read(touchPanel, &sample, &reset) == 0; i++)
    {
        if (reset)
        {
            touchLost();
            continue;
        }
        const solar_os_input_pointer_event_t &e = sample.event;
        if (e.mode == SOLAR_OS_INPUT_POINTER_ABSOLUTE)
            touchEvent(e.x, e.y, e.action == SOLAR_OS_INPUT_POINTER_PRESS,
                       e.action == SOLAR_OS_INPUT_POINTER_RELEASE);
    }
    if (reset)
        touchLost();
}

static void closeTouchPanel()
{
    if (touchPanel != 0)
        (void)ls.input->pointer_close(touchPanel);
    touchPanel = 0;
}

// Everything the queue holds, then a stop check: each touch function is a
// place where Ctrl+C ends the script, even in a loop that only reads them.
// settle: touched() or touchIn() is looking; a release kept for it applies.
static void pollTouch(bool settle = false)
{
    livescriptStopIfRequested();
    if (settle && touchReleasePending && !touchUnseen)
    {
        touchReleasePending = 0;
        touchDown = 0;
    }
    if (pointerQueueMissing)
    {
        pollTouchPanel();
        return;
    }
    if (!canReadPointer())
        return;
    for (int i = 0; i < 64; i++)
    {
        solar_os_native_foreground_pointer_v1_t pointer = {};
        bool available = false;
        const int result = ls.foreground->read_pointer(&pointer, &available);
        if (result == SOLAR_OS_NATIVE_ERROR_NOT_SUPPORTED && canCapturePanel())
        {
            pointerQueueMissing = true;
            pollTouchPanel();
            return;
        }
        if (result != 0 || !available)
            break;
        if (pointer.reset)
        {
            touchLost();
            continue;
        }
        if (pointer.mode == SOLAR_OS_NATIVE_POINTER_ABSOLUTE)
            touchEvent(pointer.x, pointer.y, pointer.action == SOLAR_OS_NATIVE_POINTER_PRESS,
                       pointer.action == SOLAR_OS_NATIVE_POINTER_RELEASE);
    }
}

// touched() or touchIn() has reported the press
static void touchSeen() { touchUnseen = 0; }

static void resetTouch()
{
    closeTouchPanel();
    pointerQueueMissing = false;
    touchDown = touchLastX = touchLastY = touchUnseen = touchReleasePending = 0;
}

int livescriptPauseDisplay()
{
    closeTouchPanel();   // the panel back to the app in front
    if (lease == 0)
        return 0;
    // Keep the frame buffers at their current addresses while the script
    // is parked. Stop presenting before the next session can draw.
    const int result = leasedPixels != NULL ? ls.lease->frames_suspend(lease) : 0;
    return result != 0 ? result :
        ls.lease->set_policy(lease, SOLAR_OS_NATIVE_DISPLAY_LEASE_BLOCK_TERMINAL, 0);
}

int livescriptResumeDisplay()
{
    keyHead = keyTail = 0;
    memset(heldKeys, 0, sizeof(heldKeys));
    resetTouch();
    if (lease == 0)
        return 0;
    const uint32_t policy = SOLAR_OS_NATIVE_DISPLAY_LEASE_BLOCK_TERMINAL;
    const int result = ls.lease->set_policy(lease, policy, policy);
    if (result != 0)
        return result;
    if (leasedPixels != NULL)
        return ls.lease->frames_resume(lease);
    presentSoftwareFrame();
    return 0;
}

void livescriptRedrawDisplay()
{
    if (leasedPixels != NULL)
        (void)ls.lease->frames_redraw(lease);
    else if (surface != NULL && !direct)
        presentSoftwareFrame();
}

// touched(): 1 while a finger is on the screen.
static int scriptTouched()
{
    if (fromTask("touched"))
        return 0;
    pollTouch(true);
    touchSeen();
    return touchDown;
}

static int scriptTouchX()
{
    if (fromTask("touchX"))
        return 0;
    pollTouch();
    return touchLastX;
}

static int scriptTouchY()
{
    if (fromTask("touchY"))
        return 0;
    pollTouch();
    return touchLastY;
}

static int scriptTouchWidth()
{
    livescriptStopIfRequested();
    return screenWidth ? screenWidth : 800;
}

static int scriptTouchHeight()
{
    livescriptStopIfRequested();
    return screenHeight ? screenHeight : 480;
}

// touchIn(x0, y0, x1, y1): 1 while the finger is in that rectangle
// (x0 <= x < x1, y0 <= y < y1): a key of a game pad drawn on the screen.
static int scriptTouchIn(int x0, int y0, int x1, int y1)
{
    if (fromTask("touchIn"))
        return 0;
    pollTouch(true);
    touchSeen();
    return touchDown && touchLastX >= x0 && touchLastX < x1 && touchLastY >= y0 && touchLastY < y1;
}

// readKey(): the next key pressed (repeats included), 0 when none is waiting.
static int scriptReadKey()
{
    if (fromTask("readKey"))
        return 0;
    openKeyboard();
    livescriptStopIfRequested();
    if (keyTail == keyHead)
        return 0;
    const uint8_t key = keyRing[keyTail];
    keyTail = (uint8_t)((keyTail + 1) % sizeof(keyRing));
    return key;
}

// keyHeld(c): 1 while the key giving c is down.
static int scriptKeyHeld(int c)
{
    if (fromTask("keyHeld"))
        return 0;
    openKeyboard();
    livescriptStopIfRequested();
    for (const auto &held : heldKeys)
        if (held.key != 0 && held.key == c)
            return 1;
    return 0;
}

// pause(): forgets the keys waiting, then waits for a character key and
// returns it.
static int scriptPause()
{
    if (fromTask("pause"))
        return 0;
    openKeyboard();
    livescriptStopIfRequested();
    if (ls.foreground == NULL && keyboard == 0)
        return 0;
    keyTail = keyHead;
    for (;;)
    {
        const int c = scriptReadKey();
        if (c != 0 && c < 128)
            return c;
        ls.time->sleep_ms(10);
    }
}

static void releaseScreen()
{
    if (leasedPixels != NULL)
    {
        solar_os_native_frame_presenter_stats_v1_t stats = {};
        if (leasedSubmissions && ls.lease->frames_take_stats(lease, &stats) == 0)
        {
            const unsigned mean = stats.presented_frames ?
                (unsigned)(stats.present_us / stats.presented_frames) : 0U;
            livescriptPrint("Direct presenter: %u submitted, %u presented, %u replaced, %u us/presented frame, error %d\n",
                            (unsigned)leasedSubmissions, (unsigned)stats.presented_frames,
                            (unsigned)stats.replaced_frames, mean, stats.last_error);
        }
        (void)ls.lease->frames_release(lease, leasedPixels);
        leasedPixels = NULL;
        leasedSubmissions = 0;
    }
    if (direct)
        ls.fb->release(); // before the lease: the terminal is redrawn after it
    direct = false;
    wireOrder = false;
    keepFrame = false;
    swappedColors = false;
    maTouchFramebuffer = false;
    frameOrigin = 0;
    forgetUnderText();
    if (surface != NULL)
        (void)ls.lease->gfx_release(lease);
    if (lease != 0)
        (void)ls.lease->close(lease); // the terminal comes back
    if (consoleGraphics)
    {
        (void)ls.foreground->console_gfx_release();
        consoleGraphics = false;
    }
    surface = NULL;
    lease = 0;
    free(frame);
    free(rgb888);
    frame = display = NULL;
    rgb888 = NULL;
    width = height = stride = monochrome = 0;
    textCount = 0;
    lastSoftwareTextCount = 0;
    softwareFrameReady = false;
    textColorSet = false;
    textSize = 1;
}

// ---- time, chance ----
// Each one that waits or is called often is a place where a stop ends the
// script.

static uint32_t scriptMillis()
{
    livescriptStopIfRequested();
    return (uint32_t)(ls.time->now_us() / 1000);
}

static uint32_t scriptMicros()
{
    livescriptStopIfRequested();
    return (uint32_t)ls.time->now_us();
}

static void scriptDelay(uint32_t ms)
{
    while (ms > 0)
    {
        livescriptStopIfRequested();
        uint32_t slice = ms > 50 ? 50 : ms;
        ls.time->sleep_ms(slice);
        ms -= slice;
    }
    livescriptStopIfRequested();
}

static uint32_t randomState = 1;

static uint32_t scriptRand(uint32_t n)
{
    randomState = randomState * 1103515245u + 12345u;
    uint32_t r = randomState >> 8;
    return n ? r % n : r;
}

static void bindAll()
{
    // the script's tasks and network on SolarOS's services (ports.cpp), and
    // the net... functions (the compiler's script_net.h)
    livescriptPortsInstall();
    registerNetworkBuiltins();
    livescriptSoundBind();
    livescriptClipsBind();
    bindFunction((char *)"uint32_t", (char *)"millis", NULL, (void *)scriptMillis);
    bindFunction((char *)"uint32_t", (char *)"micros", NULL, (void *)scriptMicros);
    bindFunction((char *)"void", (char *)"delay", (char *)"uint32_t", (void *)scriptDelay);
    bindFunction((char *)"uint32_t", (char *)"rand", (char *)"uint32_t", (void *)scriptRand);
    bindFunction((char *)"void", (char *)"enableGraphicMode", NULL, (void *)scriptEnableGraphicMode);
    bindFunction((char *)"void", (char *)"enableDirectGraphicMode", NULL, (void *)scriptEnableDirectGraphicMode);
    bindFunction((char *)"void", (char *)"updateDisplay", NULL, (void *)scriptUpdateDisplay);
    bindFunction((char *)"void", (char *)"presentCanvas", (char *)"uint16_t*,int,int,int", (void *)scriptPresentCanvas);
    bindFunction((char *)"void", (char *)"clear", NULL, (void *)scriptClear);
    bindFunction((char *)"int", (char *)"readKey", NULL, (void *)scriptReadKey);
    bindFunction((char *)"int", (char *)"keyHeld", (char *)"int", (void *)scriptKeyHeld);
    bindFunction((char *)"void", (char *)"usePhysicalKeys", NULL, (void *)scriptUsePhysicalKeys);
    bindFunction((char *)"int", (char *)"pause", NULL, (void *)scriptPause);
    bindFunction((char *)"int", (char *)"touched", NULL, (void *)scriptTouched);
    bindFunction((char *)"int", (char *)"touchX", NULL, (void *)scriptTouchX);
    bindFunction((char *)"int", (char *)"touchY", NULL, (void *)scriptTouchY);
    bindFunction((char *)"int", (char *)"touchWidth", NULL, (void *)scriptTouchWidth);
    bindFunction((char *)"int", (char *)"touchHeight", NULL, (void *)scriptTouchHeight);
    bindFunction((char *)"int", (char *)"touchIn", (char *)"int,int,int,int", (void *)scriptTouchIn);
    bindFunction((char *)"void", (char *)"keepFrame", (char *)"int", (void *)scriptKeepFrame);
    bindFunction((char *)"void", (char *)"swapColorBytes", (char *)"int", (void *)scriptSwapColorBytes);
    bindFunction((char *)"int", (char *)"loadFile", (char *)"char*,uint8_t*,int", (void *)scriptLoadFile);
    bindFunction((char *)"void", (char *)"setPixelSize", (char *)"int", (void *)scriptSetPixelSize);
    bindFunction((char *)"void", (char *)"setPixelsize", (char *)"int", (void *)scriptAsmSetPixelSize);
    bindFunction((char *)"uint16_t", (char *)"color565", (char *)"int,int,int", (void *)scriptColor565);
    bindFunction((char *)"uint16_t", (char *)"hsv2", (char *)"int,int,int", (void *)scriptHsv2);
    bindFunction((char *)"void", (char *)"drawText", (char *)"int,int,char*", (void *)scriptDrawText);
    bindFunction((char *)"void", (char *)"drawNumber", (char *)"int,int,int", (void *)scriptDrawNumber);
    bindFunction((char *)"void", (char *)"textColor", (char *)"int,int,int", (void *)scriptTextColor);
    bindFunction((char *)"void", (char *)"textSize", (char *)"int", (void *)scriptTextSize);
    // a pointer, read again at each use: enableGraphicMode() sets it
    bindVariable((char *)"uint16_t *", (char *)"display", NULL, (void *)&display);
    bindVariable((char *)"uint32_t", (char *)"width", NULL, (void *)&width);
    bindVariable((char *)"uint32_t", (char *)"height", NULL, (void *)&height);
    bindVariable((char *)"uint32_t", (char *)"stride", NULL, (void *)&stride);
    bindVariable((char *)"uint32_t", (char *)"monochrome", NULL, (void *)&monochrome);
    // solarOSmatouch's asm names
    bindVariable((char *)"int", (char *)"argc", NULL, (void *)&scriptArgc);
    bindFunction((char *)"int", (char *)"arg", (char *)"int", (void *)scriptArg);
    bindFunction((char *)"float", (char *)"argf", (char *)"int", (void *)scriptArgf);
    bindFunction((char *)"char *", (char *)"argstr", (char *)"int", (void *)scriptArgstr);
    bindVariable((char *)"uint8_t *", (char *)"wad", NULL, (void *)&wad);
    bindVariable((char *)"int", (char *)"wadLoaded", NULL, (void *)&wadLoaded);
    bindFunction((char *)"int", (char *)"wadFind", (char *)"char*", (void *)scriptWadFind);
    bindFunction((char *)"int", (char *)"wadSprite", (char *)"char*,int,int", (void *)scriptWadSprite);
    bindFunction((char *)"int", (char *)"romCount", NULL, (void *)scriptRomCount);
    bindFunction((char *)"int", (char *)"romNameChar", (char *)"int,int", (void *)scriptRomNameChar);
    bindFunction((char *)"int", (char *)"romLoad", (char *)"int", (void *)scriptRomLoad);
    bindVariable((char *)"uint8_t *", (char *)"rom", NULL, (void *)&rom);
    for (size_t i = 0; i < sizeof(resolutionValues) / sizeof(resolutionValues[0]); i++)
        bindVariable((char *)"int", (char *)resolutionNames[i], NULL, (void *)&resolutionValues[i]);
    bindFunction((char *)"void", (char *)"setResolution", (char *)"int", (void *)scriptSetResolution);
    bindFunction((char *)"float", (char *)"sin", (char *)"float", (void *)scriptSin);
    bindFunction((char *)"float", (char *)"atan2", (char *)"float,float", (void *)scriptAtan2);
    bindFunction((char *)"float", (char *)"hypot", (char *)"float,float", (void *)scriptHypot);
    bindFunction((char *)"float", (char *)"log", (char *)"float", (void *)scriptLog);
    bindFunction((char *)"uint8_t", (char *)"sin8", (char *)"uint8_t", (void *)scriptSin8);
}

// ---- files ----

// The whole of a file, with a 0 after it; *size gets its length.
static char *readFile(const char *name, uint32_t *size, char *path)
{
    void *ctx = ls.storage->context;
    if (ls.storage->resolve_path(ctx, name, path, SOLAR_OS_NATIVE_STORAGE_PATH_MAX) != 0)
    {
        livescriptPrint("livescript: %s: no such path\n", name);
        return NULL;
    }
    *size = 0;
    if (ls.storage->file_size(ctx, path, size) != 0)
    {
        livescriptPrint("livescript: %s: cannot read it\n", path);
        return NULL;
    }
    char *data = (char *)malloc((size_t)*size + 1);
    if (data == NULL)
    {
        livescriptPrint("livescript: %s: no memory for %u bytes\n", path, (unsigned)*size);
        return NULL;
    }
    if (!readContents(path, data, *size))
    {
        free(data);
        return NULL;
    }
    data[*size] = 0;
    return data;
}

static bool endsWith(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}


static unsigned msSince(uint64_t t0) { return (unsigned)((ls.time->now_us() - t0) / 1000); }

// ---- the commands ----

// ---- the compile's progress ----
//
// Reuse one terminal line for the compiler's progress and clear it before
// printing the result or running the script.

static const char *progressName = "";
static uint64_t nextProgressUs = 0;

static void showProgress(int percent, const char *stage, void *)
{
    const uint64_t now = ls.time->now_us();
    if (percent < 100 && now < nextProgressUs)
        return;
    nextProgressUs = now + 250000;
    const int columns = livescriptProgressColumns();
    if (columns < 4)
        return;
    char line[LIVESCRIPT_MAX_PROGRESS_COLUMNS + 2];
    if (columns > 29)
        snprintf(line, sizeof(line), "\rcompiling %.*s... %3d%% %-10.10s", columns - 29, progressName, percent, stage);
    else if (columns > 5)
        snprintf(line, sizeof(line), "\r%3d%% %-*.*s", percent, columns - 5, columns - 5, stage);
    else
        snprintf(line, sizeof(line), "\r%3d%%", percent);
    livescriptProgressLine(line);
}

static void progressBegin(const char *name)
{
    const char *slash = strrchr(name, '/');
    progressName = slash != NULL ? slash + 1 : name;
    nextProgressUs = 0;
    showProgress(0, "reading", NULL);
    setCompileProgress(showProgress, NULL);
}

static void progressEnd()
{
    setCompileProgress(NULL, NULL);
    livescriptProgressEnd();
}

static int check(const char *name)
{
    char path[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    uint32_t size;
    char *text = readFile(name, &size, path);
    if (text == NULL)
        return 1;
    uint64_t t0 = ls.time->now_us();
    progressBegin(name);
    bool ok = checkScript(text);
    progressEnd();
    free(text);
    if (ok)
        livescriptPrint("%s: no errors (%u ms)\n", name, msSince(t0));
    return ok ? 0 : 1;
}

// livescript compile FILE.sc [-o OUT.bin]: the script's machine code and
// what it needs to be loaded (parseScriptToBinary()), saved for run to load
// without compiling.
static int compile(const char *name, const char *out)
{
    char outName[160];
    if (out == NULL)
    {
        // FILE.sc -> FILE.bin, anything else -> FILE.bin after it
        size_t n = strlen(name);
        if (endsWith(name, ".sc"))
            n -= 3;
        if (n + 5 > sizeof(outName))
        {
            livescriptPrint("livescript: %s: name too long\n", name);
            return 1;
        }
        memcpy(outName, name, n);
        strcpy(outName + n, ".bin");
        out = outName;
    }
    char path[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    if (ls.storage->resolve_path(ls.storage->context, out, path, sizeof(path)) != 0)
    {
        livescriptPrint("livescript: %s: no such path\n", out);
        return 1;
    }
    uint32_t size;
    char sourcePath[SOLAR_OS_NATIVE_STORAGE_PATH_MAX];
    char *text = readFile(name, &size, sourcePath);
    if (text == NULL)
        return 1;
    uint64_t t0 = ls.time->now_us();
    uint32_t binSize = 0;
    progressBegin(name);
    uint8_t *bin = parseScriptToBinary(text, &binSize);
    progressEnd();
    free(text);
    if (bin == NULL)
        return 1; // the compiler has said why
    unsigned ms = msSince(t0);
    int err = ls.storage->replace_file(ls.storage->context, path, bin, binSize);
    free(bin);
    if (err != 0)
    {
        livescriptPrint("livescript: %s: cannot write it (%d)\n", path, err);
        return 1;
    }
    livescriptPrint("%s: compiled in %u ms, %u bytes saved to %s\n", name, ms, (unsigned)binSize, path);
    return 0;
}

// livescript run FILE.sc | FILE.bin: compiled now, or loaded as compile
// saved it, then main()
static int run(const char *name)
{
    bool binary = endsWith(name, ".bin");
    uint32_t size;
    char *data = readFile(name, &size, scriptPath);
    if (data == NULL)
        return 1;
    // scripts' code in PSRAM, run through its instruction alias (the code
    // service makes it visible to instruction fetch)
    setScriptCodeMemory(SCRIPT_CODE_PSRAM);
    uint64_t t0 = ls.time->now_us();
    (void)livescriptCodePublished(true);
    if (!binary)
        progressBegin(name);
    ScriptExecutable exec = binary ? createExecutableFromBuffer((const uint8_t *)data, size) : parseScript(data);
    if (!binary)
        progressEnd();
    free(data);
    if (!exec.isExeExists())
        return 1; // the compiler or the loader has said why
    if (!livescriptCodePublished(true))
    {
        // the firmware could not make the code visible to instruction fetch:
        // running it would execute stale or unmapped memory
        livescriptPrint("livescript: %s: the firmware cannot run this code (code.publish() failed); "
                        "not started\n", name);
        exec.free();
        return 1;
    }
    livescriptPrint("%s: %u bytes of code, %s in %u ms\n", name, (unsigned)exec.exe.binary_size,
                    binary ? "loaded" : "compiled", msSince(t0));
    loadWad(scriptPath);
    if (livescriptStopRequested())
    {
        releaseAsmNames();
        exec.free();
        return ls.foreground != NULL ? 0 : 1;
    }
    livescriptPortsBegin();
    livescriptSoundBegin(ls.voice);
    livescriptClipsBegin(ls.audio);
    livescriptSetRunning(&exec.exe);
    livescriptEnableSuspend();
    // main() returning (or stopped) stops its tasks and closes its sockets
    // first (the compiler's enterScript())
    bool completed = exec.execute("main");
    livescriptSetRunning(NULL);
    livescriptClipsEnd();
    livescriptSoundEnd();
    livescriptPortsEnd();
    closeKeyboard();
    resetTouch();
    releaseScreen();
    releaseAsmNames();
    exec.free();
    return completed || (ls.foreground != NULL && livescriptInterrupted()) ? 0 : 1;
}

static void usage()
{
    livescriptPrint("livescript " LIVESCRIPT_VERSION " (ESPLiveScript 2)\n"
                    "  livescript run FILE.sc [ARGS]      compile and run main() (argc, arg(i), argstr(i))\n"
                    "  livescript run FILE.bin            load a compiled script and run main()\n"
                    "  livescript check FILE.sc           compile only, report errors\n"
                    "  livescript compile FILE.sc [-o OUT.bin]\n"
                    "                                     compile and save (default FILE.bin)\n");
    if (ls.code == NULL)
        livescriptPrint("This firmware has no 'code' service: scripts can be checked and compiled, not run.\n");
}

struct Job
{
    const char *command, *name, *out;
    int status;
    volatile bool done;
};

static void work(Job *job)
{
    livescriptConstruct();
    bindAll(); // a saved binary finds its names when it is loaded
    job->status = strcmp(job->command, "check") == 0     ? check(job->name)
                  : strcmp(job->command, "compile") == 0 ? compile(job->name, job->out)
                                                         : run(job->name);
    releaseScreen();
}

static void workOnWorker(void *arg)
{
    Job *job = (Job *)arg;
    work(job);
    job->done = true;
}

extern "C" __attribute__((visibility("default"))) int main(int argc, char **argv)
{
    if (!livescriptConnect())
        return 1;
    Job job = {NULL, NULL, NULL, 1, false};
    bool bad = false;
    if (argc >= 2 && (endsWith(argv[1], ".sc") || endsWith(argv[1], ".bin")))
    {
        job.command = "run";
        job.name = argv[1];
        setScriptArgs(argv + 2, argc - 2); // the script's own parameters
    }
    else if (argc >= 3)
    {
        job.command = argv[1];
        job.name = argv[2];
        if (strcmp(job.command, "compile") == 0 && argc == 5 && strcmp(argv[3], "-o") == 0)
            job.out = argv[4];
        else if (strcmp(job.command, "run") == 0)
            setScriptArgs(argv + 3, argc - 3); // the script's own parameters
        else if (argc != 3 || (strcmp(job.command, "check") != 0 && strcmp(job.command, "compile") != 0))
            bad = true;
    }
    else
        bad = argc >= 2;
    if (job.command == NULL || bad)
    {
        usage();
        return bad ? 2 : 0;
    }
    if (strcmp(job.command, "run") == 0 && ls.code == NULL)
    {
        livescriptPrint("livescript: this firmware cannot run compiled code yet (no 'code' service); "
                        "'livescript check %s' compiles it\n",
                        job.name);
        return 1;
    }
    void *worker = NULL;
    bool started = false;
    if (ls.thread != NULL && ls.foreground == NULL)
    {
        livescriptCapture(true);
        // core 1, away from Wi-Fi and the USB host; but a panel with its own
        // frame buffers (the framebuffer service) copies its scan-out lines
        // in an interrupt there: core 0 then
        const uint32_t core = ls.fb != NULL ? 0 : 1;
        for (size_t i = 0; i < sizeof(workerStacks) / sizeof(workerStacks[0]) && !started; i++)
            started = ls.thread->worker_start(&worker, workOnWorker, &job, workerStacks[i], core) == 0;
        if (started)
        {
            // the worker's text reaches the shell from this task
            while (!job.done)
                if (!livescriptDrain())
                    ls.time->sleep_ms(10);
            ls.thread->worker_join(worker);
        }
        livescriptCapture(false);
        livescriptDrain();
        if (!started)
        {
            // a shell's own task may have far less stack than the compiler
            // needs (8 KB for the display shell): not run there
            livescriptPrint("livescript: not enough internal memory for the compiler's stack "
                            "(%u KB in one block); free some (wifi off, fewer apps) and retry\n",
                            (unsigned)(workerStacks[sizeof(workerStacks) / sizeof(workerStacks[0]) - 1] / 1024));
            job.status = 1;
        }
    }
    else
        work(&job); // no thread service: on the shell's own task
    livescriptRelease();
    if (ls.foreground != NULL)
        ls.foreground->set_exit_code(job.status);
    return job.status;
}
