// What the compiler (an ESP-IDF/Arduino library) needs of its platform, on
// SolarOS's public services: the C library's stateful parts, the heap, C++
// object lifetimes, and the few ESP-IDF and FreeRTOS calls of idf/.
//
// The module links newlib for the pure parts of the C library (strings,
// sscanf, qsort...). Everything that would reach newlib's state -- its heap
// (sbrk), stdio, errno, locale -- is defined here instead, as SolarOS's Lua
// module does, so the ELF imports nothing but solar_os_native_host_v1() and
// the few C functions the host exports (memcpy, strlen, setjmp...).
#include "solar_os_native_synth_abi.h"
#include "solar_os_native_audio_abi.h"
#include "script_tasks.h"
#include "livescript.h"
#include "solar_os_native_shell_io_abi.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <reent.h>
#include <new>

#include "asm_types.h" // executable::runtimeUnwind
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/soc.h"
#include "xtensa/hal.h"

LiveScriptHost ls;
static const solar_os_native_shell_io_api_v1_t *shellIO;
// the module's lock (livescriptLock()): the thread service's mutex
static void *moduleMutex = NULL;
static solar_os_shell_io_t *shellChannel;
static int progressColumns = LIVESCRIPT_MAX_PROGRESS_COLUMNS;

#define HAS(table, field) \
    ((table) != NULL && (table)->struct_size >= offsetof(__typeof__(*(table)), field) + sizeof((table)->field) && (table)->field != NULL)

template <typename T>
static const T *service(const char *name, uint32_t abi, size_t through)
{
    if (ls.host->struct_size < offsetof(solar_os_native_host_api_v1_t, get_service) + sizeof(void *) ||
        ls.host->get_service == NULL)
        return NULL;
    return (const T *)ls.host->get_service(name, abi, (uint32_t)through);
}

#define THROUGH(type, field) (offsetof(type, field) + sizeof(((type *)0)->field))

bool livescriptConnect()
{
    ls.host = solar_os_native_host_v1();
    if (ls.host == NULL || ls.host->abi_version != SOLAR_OS_NATIVE_ABI_VERSION || ls.host->write_utf8 == NULL)
        return false;
    ls.memory = service<solar_os_native_memory_api_v1_t>(SOLAR_OS_NATIVE_MEMORY_SERVICE, SOLAR_OS_NATIVE_MEMORY_ABI,
                                                        THROUGH(solar_os_native_memory_api_v1_t, free));
    ls.libc = service<solar_os_native_libc_api_v1_t>(SOLAR_OS_NATIVE_LIBC_SERVICE, SOLAR_OS_NATIVE_LIBC_ABI,
                                                    THROUGH(solar_os_native_libc_api_v1_t, parse_double));
    ls.time = service<solar_os_native_time_api_v1_t>(SOLAR_OS_NATIVE_TIME_SERVICE, SOLAR_OS_NATIVE_TIME_ABI,
                                                    THROUGH(solar_os_native_time_api_v1_t, sleep_ms));
    ls.storage = service<solar_os_native_storage_api_v1_t>(SOLAR_OS_NATIVE_STORAGE_SERVICE, SOLAR_OS_NATIVE_STORAGE_ABI,
                                                          THROUGH(solar_os_native_storage_api_v1_t, stop_requested));
    ls.foreground = service<solar_os_native_foreground_api_v1_t>(SOLAR_OS_NATIVE_FOREGROUND_SERVICE,
        SOLAR_OS_NATIVE_FOREGROUND_ABI, THROUGH(solar_os_native_foreground_api_v1_t, console_gfx_release));
    ls.thread = service<solar_os_native_thread_api_v1_t>(SOLAR_OS_NATIVE_THREAD_SERVICE, SOLAR_OS_NATIVE_THREAD_ABI,
                                                        THROUGH(solar_os_native_thread_api_v1_t, worker_join));
    ls.net = service<solar_os_native_net_api_v1_t>(SOLAR_OS_NATIVE_NET_SERVICE, SOLAR_OS_NATIVE_NET_ABI,
                                                  THROUGH(solar_os_native_net_api_v1_t, close));
    ls.wifi = service<solar_os_native_wifi_api_v1_t>(SOLAR_OS_NATIVE_WIFI_SERVICE, SOLAR_OS_NATIVE_WIFI_ABI,
                                                    THROUGH(solar_os_native_wifi_api_v1_t, status));
    ls.voice = service<solar_os_native_voice_api_v1_t>(SOLAR_OS_NATIVE_VOICE_SERVICE, SOLAR_OS_NATIVE_VOICE_ABI,
                                                      THROUGH(solar_os_native_voice_api_v1_t, all_notes_off));
    ls.audio = service<solar_os_native_audio_api_v1_t>(SOLAR_OS_NATIVE_AUDIO_SERVICE, SOLAR_OS_NATIVE_AUDIO_ABI,
                                                      THROUGH(solar_os_native_audio_api_v1_t, play));
    ls.lease = service<solar_os_native_display_lease_api_v1_t>(SOLAR_OS_NATIVE_DISPLAY_LEASE_SERVICE,
                                                              SOLAR_OS_NATIVE_DISPLAY_LEASE_ABI,
                                                              THROUGH(solar_os_native_display_lease_api_v1_t, close));
    ls.gfx = service<solar_os_native_gfx_api_v1_t>(SOLAR_OS_NATIVE_GFX_SERVICE, SOLAR_OS_NATIVE_GFX_ABI,
                                                  THROUGH(solar_os_native_gfx_api_v1_t, present));
    ls.input = service<solar_os_native_input_api_v1_t>(SOLAR_OS_NATIVE_INPUT_SERVICE, SOLAR_OS_NATIVE_INPUT_ABI,
                                                      THROUGH(solar_os_native_input_api_v1_t, keyboard_close));
    ls.code = service<solar_os_native_code_api_v1_t>(SOLAR_OS_NATIVE_CODE_SERVICE, SOLAR_OS_NATIVE_CODE_ABI,
                                                    THROUGH(solar_os_native_code_api_v1_t, publish));
    ls.fb = service<solar_os_native_framebuffer_api_v1_t>(SOLAR_OS_NATIVE_FRAMEBUFFER_SERVICE,
                                                         SOLAR_OS_NATIVE_FRAMEBUFFER_ABI,
                                                         THROUGH(solar_os_native_framebuffer_api_v1_t, set_pixel_size));
    shellIO = service<solar_os_native_shell_io_api_v1_t>(SOLAR_OS_NATIVE_SHELL_IO_SERVICE,
                                                         SOLAR_OS_NATIVE_SHELL_IO_ABI,
                                                         THROUGH(solar_os_native_shell_io_api_v1_t, flush));
    shellChannel = HAS(shellIO, current) ? shellIO->current() : NULL;
    if (shellChannel != NULL && HAS(shellIO, cols))
    {
        const int cols = shellIO->cols(shellChannel);
        if (cols > 1 && cols <= LIVESCRIPT_MAX_PROGRESS_COLUMNS)
            progressColumns = cols - 1;
    }
    const char *missing = ls.memory == NULL    ? "memory"
                          : ls.libc == NULL    ? "libc"
                          : ls.time == NULL    ? "time"
                          : ls.storage == NULL ? "storage"
                                               : NULL;
    if (missing != NULL)
    {
        livescriptPrint("livescript: this firmware has no '%s' service\n", missing);
        return false;
    }
    return true;
}

// The host writes to the shell of the task that calls it: text from the
// worker would go nowhere. While the worker runs, its text goes into this
// ring, which the command's own task empties into the shell
// (livescriptDrain()). One writer and one reader: the indexes are enough.
static char ring[8192];
static volatile uint32_t ringHead = 0, ringTail = 0; // written, read
static volatile bool ringOn = false;
static uint32_t progressFlushPending = 0;

void livescriptCapture(bool on) { ringOn = on; }

static void flushShell()
{
    if (shellChannel != NULL && HAS(shellIO, flush))
        (void)shellIO->flush(shellChannel);
}

bool livescriptDrain()
{
    // The display shell defers drawing while the command is running. Flush
    // from its owning task after the worker's progress bytes reach it.
    const bool flush = __atomic_exchange_n(&progressFlushPending, 0, __ATOMIC_ACQ_REL) != 0;
    bool any = false;
    while (ringTail != ringHead)
    {
        uint32_t head = ringHead, tail = ringTail;
        uint32_t end = head > tail ? head : (uint32_t)sizeof(ring);
        (void)ls.host->write_utf8(ring + tail, end - tail);
        __sync_synchronize();
        ringTail = end % sizeof(ring);
        any = true;
    }
    if (flush)
        flushShell();
    return any || flush;
}

static size_t progressLength = 0;

static void writeOut(const char *text, size_t length);

static void flushProgress()
{
    if (ringOn)
        __atomic_store_n(&progressFlushPending, 1, __ATOMIC_RELEASE);
    else
        flushShell();
}

void livescriptWrite(const char *text, size_t length)
{
    // the script's tasks print too: one writer at a time in the buffer
    livescriptLock();
    if (length > 0)
        livescriptProgressEnd();
    writeOut(text, length);
    livescriptUnlock();
}

int livescriptProgressColumns() { return progressColumns; }

void livescriptProgressLine(const char *text)
{
    const size_t length = strlen(text);
    writeOut(text, length);
    progressLength = length - 1; // the leading carriage return occupies no column
    flushProgress();
}

void livescriptProgressEnd()
{
    if (progressLength == 0)
        return;
    char clear[LIVESCRIPT_MAX_PROGRESS_COLUMNS + 2];
    clear[0] = '\r';
    memset(clear + 1, ' ', progressLength);
    clear[progressLength + 1] = '\r';
    writeOut(clear, progressLength + 2);
    progressLength = 0;
    flushProgress();
}

static void writeOut(const char *text, size_t length)
{
    if (!ringOn)
    {
        if (length > 0)
            (void)ls.host->write_utf8(text, length);
        return;
    }
    while (length > 0)
    {
        uint32_t head = ringHead;
        uint32_t next = (head + 1) % sizeof(ring);
        if (next == ringTail)
        {
            ls.time->sleep_ms(2); // full: the command's task is emptying it
            continue;
        }
        ring[head] = *text++;
        length--;
        __sync_synchronize();
        ringHead = next;
    }
}

bool livescriptStopRequested()
{
    if (ls.foreground != NULL)
        return ls.foreground->stop_requested();
    return ls.storage != NULL && ls.storage->stop_requested(ls.storage->context);
}

// ---- the module's lock ----
//
// The script's tasks (ports.cpp) run alongside main(): the heap's list and
// the output buffer are taken under this lock, held for a few instructions.
// The thread service's recursive mutex (made when the module connects): its
// memory is the service's; an atomic word in the module's PSRAM would not
// do on the ESP32-S3. No thread service: no tasks, nothing to lock.

void livescriptLock()
{
    if (moduleMutex != NULL)
        (void)ls.thread->mutex_lock(moduleMutex);
}

void livescriptUnlock()
{
    if (moduleMutex != NULL)
        (void)ls.thread->mutex_unlock(moduleMutex);
}

bool livescriptHasLock() { return moduleMutex != NULL; }

// ---- the heap ----
//
// Every block carries a header linking it into a list, so that whatever the
// compiler or a script still holds when the command ends is given back: the
// module is unloaded then, and nothing of it may stay in the host's heap.

struct Block
{
    Block *prev, *next;
    size_t size;
    uint32_t magic;
};
#define BLOCK_MAGIC 0x4C53424BU // "LSBK"
static Block blocks = {&blocks, &blocks, 0, 0};

static void *blockAlloc(size_t size)
{
    if (ls.memory == NULL)
        return NULL;
    Block *b = (Block *)ls.memory->alloc(sizeof(Block) + (size ? size : 1));
    if (b == NULL)
        return NULL;
    b->size = size;
    b->magic = BLOCK_MAGIC;
    livescriptLock();
    b->next = blocks.next;
    b->prev = &blocks;
    blocks.next->prev = b;
    blocks.next = b;
    livescriptUnlock();
    return b + 1;
}

static Block *blockOf(void *p)
{
    Block *b = (Block *)p - 1;
    if (b->magic != BLOCK_MAGIC)
        __builtin_trap(); // not one of ours, or freed twice
    return b;
}

static void blockFree(void *p)
{
    if (p == NULL)
        return;
    Block *b = blockOf(p);
    livescriptLock();
    b->prev->next = b->next;
    b->next->prev = b->prev;
    b->magic = 0;
    livescriptUnlock();
    ls.memory->free(b);
}

static void *blockRealloc(void *p, size_t size)
{
    if (p == NULL)
        return blockAlloc(size);
    if (size == 0)
    {
        blockFree(p);
        return NULL;
    }
    Block *b = blockOf(p);
    if (size <= b->size)
    {
        b->size = size;
        return p;
    }
    void *q = blockAlloc(size);
    if (q == NULL)
        return NULL; // the old block stays, as realloc() promises
    memcpy(q, p, b->size);
    blockFree(p);
    return q;
}

extern "C" {
void *malloc(size_t size) { return blockAlloc(size); }
void free(void *p) { blockFree(p); }
void *realloc(void *p, size_t size) { return blockRealloc(p, size); }
void *calloc(size_t count, size_t size)
{
    if (size != 0 && count > (size_t)-1 / size)
        return NULL;
    void *p = blockAlloc(count * size);
    if (p != NULL)
        memset(p, 0, count * size);
    return p;
}
// newlib's own strdup(), strtod()'s big numbers and sscanf() allocate
// through these
void *_malloc_r(struct _reent *, size_t size) { return blockAlloc(size); }
void _free_r(struct _reent *, void *p) { blockFree(p); }
void *_realloc_r(struct _reent *, void *p, size_t size) { return blockRealloc(p, size); }
void *_calloc_r(struct _reent *, size_t count, size_t size) { return calloc(count, size); }

void *heap_caps_malloc(size_t size, uint32_t) { return blockAlloc(size); }
void *heap_caps_realloc(void *p, size_t size, uint32_t) { return blockRealloc(p, size); }
void heap_caps_free(void *p) { blockFree(p); }
size_t heap_caps_get_free_size(uint32_t caps)
{
    return HAS(ls.memory, free_bytes) ? ls.memory->free_bytes((caps & MALLOC_CAP_INTERNAL) == 0) : 0;
}
size_t heap_caps_get_total_size(uint32_t caps)
{
    // the compiler only asks whether there is PSRAM: there is (module.toml)
    return (caps & MALLOC_CAP_SPIRAM) ? 1 : 0;
}
size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    return HAS(ls.memory, largest_free_bytes) ? ls.memory->largest_free_bytes((caps & MALLOC_CAP_INTERNAL) == 0) : 0;
}
}

void *operator new(size_t size)
{
    void *p = blockAlloc(size);
    if (p == NULL)
        __builtin_trap(); // no exceptions to throw
    return p;
}
void *operator new[](size_t size) { return operator new(size); }
void *operator new(size_t size, const std::nothrow_t &) noexcept { return blockAlloc(size); }
void *operator new[](size_t size, const std::nothrow_t &) noexcept { return blockAlloc(size); }
void operator delete(void *p) noexcept { blockFree(p); }
void operator delete[](void *p) noexcept { blockFree(p); }
void operator delete(void *p, size_t) noexcept { blockFree(p); }
void operator delete[](void *p, size_t) noexcept { blockFree(p); }

// ---- C++ object lifetimes ----
//
// SolarOS runs no constructors for a module (layout.ld gathers them between
// __module_ctor_start and __module_ctor_end); the command runs them first,
// and the destructors __cxa_atexit() recorded last.

extern "C" {
extern void (*const __module_ctor_start[])(void);
extern void (*const __module_ctor_end[])(void);
extern void (*const __module_dtor_start[])(void);
extern void (*const __module_dtor_end[])(void);
void *__dso_handle = &__dso_handle;

struct Destructor
{
    void (*fn)(void *);
    void *arg;
};
static Destructor destructors[64];
static int destructorCount = 0;

int __cxa_atexit(void (*fn)(void *), void *arg, void *)
{
    if (destructorCount == (int)(sizeof(destructors) / sizeof(destructors[0])))
        return -1;
    destructors[destructorCount].fn = fn;
    destructors[destructorCount].arg = arg;
    destructorCount++;
    return 0;
}
int atexit(void (*fn)(void)) { return __cxa_atexit((void (*)(void *))fn, NULL, NULL); }
void __cxa_pure_virtual() { __builtin_trap(); }
}

static bool constructed = false;

void livescriptConstruct()
{
    if (constructed)
        return;
    if (HAS(ls.thread, mutex_create) && ls.thread->mutex_create(&moduleMutex, 1) != 0)
        moduleMutex = NULL;
    constructed = true;
    // last to first, as ESP-IDF runs them (GCC for Xtensa puts them in
    // .ctors), so the compiler's objects come up in the order they do on
    // an ESP32
    for (void (*const *f)(void) = __module_ctor_end; f > __module_ctor_start;)
    {
        f--;
        if (*f != NULL && (intptr_t)*f != -1)
            (*f)();
    }
}

void livescriptRelease()
{
    if (constructed)
    {
        while (destructorCount > 0)
        {
            destructorCount--;
            destructors[destructorCount].fn(destructors[destructorCount].arg);
        }
        for (void (*const *f)(void) = __module_dtor_start; f < __module_dtor_end; f++)
            if (*f != NULL && (intptr_t)*f != -1)
                (*f)();
        constructed = false;
    }
    // whatever is left: the module goes, its blocks with it
    while (blocks.next != &blocks)
        blockFree(blocks.next + 1);
    // the service asks: its mutexes destroyed before the module unloads
    if (moduleMutex != NULL)
    {
        (void)ls.thread->mutex_destroy(moduleMutex);
        moduleMutex = NULL;
    }
}

// ---- stdio and the rest of the C library ----

static void formatAndWrite(const char *format, va_list args)
{
    char small[256];
    va_list again;
    va_copy(again, args);
    int n = ls.libc->format(small, sizeof(small), format, args);
    if (n >= (int)sizeof(small))
    {
        char *big = (char *)blockAlloc((size_t)n + 1);
        if (big != NULL)
        {
            ls.libc->format(big, (size_t)n + 1, format, again);
            livescriptWrite(big, (size_t)n);
            blockFree(big);
        }
        else
            livescriptWrite(small, sizeof(small) - 1);
    }
    else if (n > 0)
        livescriptWrite(small, (size_t)n);
    va_end(again);
}

void livescriptPrint(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    formatAndWrite(format, args);
    va_end(args);
}

extern "C" {
int vprintf(const char *format, va_list args)
{
    formatAndWrite(format, args);
    // a script printing in a loop is stopped here (Ctrl+C)
    livescriptStopIfRequested();
    return 0;
}
int printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    return 0;
}
int puts(const char *text)
{
    livescriptWrite(text, strlen(text));
    livescriptWrite("\n", 1);
    return 0;
}
int putchar(int c)
{
    char ch = (char)c;
    livescriptWrite(&ch, 1);
    return c;
}
int fputs(const char *text, FILE *)
{
    livescriptWrite(text, strlen(text));
    return 0;
}
int fputc(int c, FILE *) { return putchar(c); }
int vfprintf(FILE *, const char *format, va_list args) { return vprintf(format, args); }
int fprintf(FILE *, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    return 0;
}
int vsnprintf(char *buffer, size_t size, const char *format, va_list args)
{
    return ls.libc->format(buffer, size, format, args);
}
int snprintf(char *buffer, size_t size, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = ls.libc->format(buffer, size, format, args);
    va_end(args);
    return n;
}
int vsprintf(char *buffer, const char *format, va_list args) { return ls.libc->format(buffer, 0x7fffffff, format, args); }
int sprintf(char *buffer, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsprintf(buffer, format, args);
    va_end(args);
    return n;
}
char *getenv(const char *) { return NULL; }
void abort(void) { __builtin_trap(); }
void __assert_func(const char *file, int line, const char *, const char *expression)
{
    livescriptPrint("livescript: assertion failed: %s (%s:%d)\n", expression, file, line);
    __builtin_trap();
}
// sscanf() reads a string as a FILE whose read function is this one (end of
// the string). newlib's is in stdio.o, with the real file I/O (_read,
// _write...) a module cannot import.
int __seofread(struct _reent *, void *, char *, int) { return 0; }
int *__errno(void)
{
    static int error;
    return &error;
}
struct _reent *__getreent(void)
{
    static struct _reent state;
    return &state;
}
}

// ---- ESP-IDF ----

extern "C" {
int64_t esp_timer_get_time(void) { return ls.time->now_us(); }

// The compiler writes a script's code into a PSRAM block through its data
// address, then asks for it to be written back (C2M) and for the
// instruction cache over its alias to be invalidated (M2C, INST): both are
// the host's publish() (docs/host-hooks.md).
//
// The compiler does not look at what this returns: a publish() that fails is
// remembered here, and the command does not run the script (main.cpp, run()),
// whose code the instruction bus would not see (or see stale).
static bool codePublishFailed = false;

esp_err_t esp_cache_msync(void *addr, size_t size, int flags)
{
    if ((flags & ESP_CACHE_MSYNC_FLAG_DIR_C2M) == 0)
        return ESP_OK;
    void *run = ls.code != NULL ? ls.code->publish(addr, size) : NULL;
    if (run == NULL || run != (void *)((uintptr_t)addr + (SOC_IROM_LOW - SOC_DROM_LOW)))
    {
        codePublishFailed = true;
        return -1;
    }
    return ESP_OK;
}

// The internal-RAM path, never taken: livescript keeps scripts' code in PSRAM
void xthal_dcache_region_writeback(void *, unsigned) {}
void xthal_icache_region_invalidate(void *, unsigned) {}
}

// ---- FreeRTOS: one task, no others ----

static int dummySemaphore;

extern "C" {
BaseType_t xPortGetCoreID(void) { return 0; }
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t, const char *, uint32_t, void *, UBaseType_t, TaskHandle_t *handle,
                                   BaseType_t)
{
    if (handle != NULL)
        *handle = NULL;
    return pdFAIL; // the compiler then does the work on the calling task
}
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t priority,
                       TaskHandle_t *handle)
{
    return xTaskCreatePinnedToCore(fn, name, stack, arg, priority, handle, tskNO_AFFINITY);
}
void vTaskDelete(TaskHandle_t) {}
void vTaskSuspend(TaskHandle_t) {}
void vTaskResume(TaskHandle_t) {}
void vTaskDelay(TickType_t ticks) { ls.time->sleep_ms(ticks); }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return (TaskHandle_t)&dummySemaphore; }
TaskHandle_t xTaskGetIdleTaskHandleForCore(BaseType_t) { return NULL; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t) { return 1; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 0; }
void vTaskGetInfo(TaskHandle_t task, TaskStatus_t *status, BaseType_t, eTaskState)
{
    status->xHandle = task;
    status->ulRunTimeCounter = 0;
}
uint32_t ulTaskNotifyTake(BaseType_t, TickType_t) { return 0; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &dummySemaphore; }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return &dummySemaphore; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
void vSemaphoreDelete(SemaphoreHandle_t) {}
}

// ---- stopping a running script ----

static executable *running = NULL;
static bool interrupted = false;
static bool foregroundPaused = false;

void livescriptSetRunning(executable *ex) { running = ex; }
executable *livescriptRunning() { return running; }
bool livescriptInterrupted() { return interrupted; }

void livescriptEnableSuspend()
{
    // The optional hardware framebuffer gives SolarOS its display back only
    // when its borrowed buffers are released. Scripts can retain pointers.
    const auto *fg = ls.foreground;
    if (ls.fb == NULL && HAS(fg, enable_suspend) && HAS(fg, suspend_requested) && HAS(fg, suspend))
        (void)fg->enable_suspend();
}

static void livescriptSuspendIfRequested()
{
    const auto *fg = ls.foreground;
    if (!HAS(fg, suspend) || !HAS(fg, suspend_requested) ||
        !fg->suspend_requested() || fg->stop_requested())
        return;
    int result = livescriptPauseDisplay();
    if (result == 0)
    {
        __atomic_store_n(&foregroundPaused, true, __ATOMIC_RELEASE);
        result = livescriptPauseSound();
        if (result == 0)
            livescriptPauseClips();
        if (result == 0)
            result = fg->suspend();
        if (result == 0 && !fg->stop_requested())
        {
            result = livescriptResumeDisplay();
            if (result == 0)
            {
                livescriptResumeSound();
                livescriptResumeClips();
            }
        }
        __atomic_store_n(&foregroundPaused, false, __ATOMIC_RELEASE);
    }
    if (result != 0)
    {
        livescriptPrint("\nlivescript: foreground switch failed (%d)\n", result);
        livescriptAbort();
    }
}

// `running` stays set until the run is over: the script's tasks, asked to
// stop when main() is, still find their own unwind point through it.
void livescriptStopIfRequested()
{
    executable *ex = running;
    if (ex == NULL)
        return;
    if (scriptInTask(ex))
    {
        // one of the script's tasks (startTask()): it ends when asked
        // (stopTask(), the end of main()) or once main() was stopped. The
        // foreground's calls are main()'s thread's only.
        void *unwind = scriptCurrentUnwind(ex);
        for (;;)
        {
            if (unwind != NULL && scriptTaskStopRequested(ex))
                longjmp(*(jmp_buf *)unwind, 1);
            if (!__atomic_load_n(&foregroundPaused, __ATOMIC_ACQUIRE))
                break;
            ls.time->sleep_ms(10);
        }
        // as the foreground's cooperate() does for main(): a task's loop
        // gives its core back now and then (the idle task, the watchdog)
        livescriptTaskCooperate();
        return;
    }
    if (ex->runtimeUnwind == NULL)
        return;
    if (ls.foreground != NULL)
    {
        solar_os_native_foreground_cooperate(ls.foreground);
        livescriptSuspendIfRequested();
    }
    if (livescriptStopRequested() || livescriptPollKeyboard())
    {
        interrupted = true;
        livescriptPrint("\nlivescript: stopped\n");
        // back to the execute() that started it, as a failed safe_mode
        // check; the script's tasks are stopped there
        longjmp(*(jmp_buf *)ex->runtimeUnwind, 1);
    }
    if (HAS(ls.foreground, console_gfx_take_redraw) && ls.foreground->console_gfx_take_redraw())
        livescriptRedrawDisplay();
}

// a fatal error in a host function: back out of what the current thread
// runs of the script (main(), or one of its tasks)
void livescriptAbort()
{
    void *unwind = running != NULL ? scriptCurrentUnwind(running) : NULL;
    if (unwind != NULL)
        longjmp(*(jmp_buf *)unwind, 1);
}

bool livescriptCodePublished(bool reset)
{
    const bool ok = !codePublishFailed;
    if (reset)
        codePublishFailed = false;
    return ok;
}
