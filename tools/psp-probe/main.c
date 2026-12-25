/*
 * AnyPSP Probe Plugin (Clean-Room Runtime Metadata & Event Logger)
 *
 * Safely runs in USER mode (PSP_MODULE_USER) to log non-copyrighted runtime
 * metadata and state transitions while navigating XMB (VSH) or playing games:
 *   - ms0:/seplugins/anypsp_probe.json          (latest snapshot, every 5s)
 *   - ms0:/seplugins/anypsp_probe_events.jsonl  (append-only event timeline, capped at 512 KB)
 *
 * Safety design:
 *   - User-mode only: never modifies flash, kernel drivers, or syscalls.
 *   - Read-only queries: uses sceCtrlPeekBufferPositive without altering sampling mode.
 *   - Low overhead: 100 ms polling at low thread priority (0x38), RAM-buffered flushes.
 *   - Bounded disk usage: stops appending once the event log reaches 512 KB.
 *
 * Strictly clean-room: does NOT dump firmware, BIOS, keys, raw code, or assets.
 * License: GPL-2.0-only
 */

#include <pspkernel.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <pspmodulemgr.h>
#include <psppower.h>
#include <psprtc.h>
#include <stdio.h>
#include <string.h>

PSP_MODULE_INFO("AnyPSPProbe", PSP_MODULE_USER, 0, 2);

#define SNAPSHOT_PATH         "ms0:/seplugins/anypsp_probe.json"
#define EVENT_LOG_PATH        "ms0:/seplugins/anypsp_probe_events.jsonl"

#define MAX_MODULES           64
#define MAX_EVENT_LOG_BYTES   (512 * 1024)       /* hard cap: 512 KB */
#define EVENT_BUF_SIZE        (8 * 1024)         /* 8 KB RAM batch buffer */
#define EVENT_FLUSH_THRESHOLD ((EVENT_BUF_SIZE * 3) / 4)

#define POLL_INTERVAL_USEC    (100 * 1000)       /* 100 ms */
#define MODULE_DIFF_POLLS     10                 /* every 1.0 s */
#define SNAPSHOT_POLLS        50                 /* every 5.0 s */
#define MEM_DELTA_THRESHOLD   (64 * 1024)        /* ignore < 64 KB allocator noise */

/* Fallback button bit definitions (standard PSP hardware bits) */
#ifndef PSP_CTRL_SELECT
#define PSP_CTRL_SELECT   0x000001
#endif
#ifndef PSP_CTRL_START
#define PSP_CTRL_START    0x000008
#endif
#ifndef PSP_CTRL_UP
#define PSP_CTRL_UP       0x000010
#endif
#ifndef PSP_CTRL_RIGHT
#define PSP_CTRL_RIGHT    0x000020
#endif
#ifndef PSP_CTRL_DOWN
#define PSP_CTRL_DOWN     0x000040
#endif
#ifndef PSP_CTRL_LEFT
#define PSP_CTRL_LEFT     0x000080
#endif
#ifndef PSP_CTRL_LTRIGGER
#define PSP_CTRL_LTRIGGER 0x000100
#endif
#ifndef PSP_CTRL_RTRIGGER
#define PSP_CTRL_RTRIGGER 0x000200
#endif
#ifndef PSP_CTRL_TRIANGLE
#define PSP_CTRL_TRIANGLE 0x001000
#endif
#ifndef PSP_CTRL_CIRCLE
#define PSP_CTRL_CIRCLE   0x002000
#endif
#ifndef PSP_CTRL_CROSS
#define PSP_CTRL_CROSS    0x004000
#endif
#ifndef PSP_CTRL_SQUARE
#define PSP_CTRL_SQUARE   0x008000
#endif
#ifndef PSP_CTRL_HOME
#define PSP_CTRL_HOME     0x010000
#endif
#ifndef PSP_CTRL_HOLD
#define PSP_CTRL_HOLD     0x020000
#endif
#ifndef PSP_CTRL_NOTE
#define PSP_CTRL_NOTE     0x800000
#endif
#ifndef PSP_CTRL_SCREEN
#define PSP_CTRL_SCREEN   0x400000
#endif
#ifndef PSP_CTRL_VOLUP
#define PSP_CTRL_VOLUP    0x100000
#endif
#ifndef PSP_CTRL_VOLDOWN
#define PSP_CTRL_VOLDOWN  0x200000
#endif

typedef struct {
    SceUID id;
    char name[28];
    unsigned int attr;
    unsigned int text_size;
    unsigned int data_size;
    unsigned int bss_size;
} ModuleMeta;

static volatile int g_running = 1;
static volatile int g_power_flags = 0;
static volatile int g_power_event_count = 0;

static SceUID g_thread_id = -1;
static SceUID g_power_cb_id = -1;
static int g_power_cb_slot = -1;

/* RAM buffer for event JSONL lines (static so it never sits on the thread stack) */
static char g_event_buf[EVENT_BUF_SIZE];
static size_t g_event_buf_len = 0;
static unsigned int g_log_bytes_written = 0;
static unsigned int g_events_logged = 0;
static int g_log_capped = 0;

static ModuleMeta g_modules[MAX_MODULES];
static int g_module_count = 0;

static int abs_diff_u32(unsigned int a, unsigned int b) {
    unsigned int d = (a > b) ? (a - b) : (b - a);
    return (d >= MEM_DELTA_THRESHOLD);
}

static void format_buttons(unsigned int mask, char *out, size_t out_size) {
    static const struct {
        unsigned int bit;
        const char *name;
    } kButtons[] = {
        { PSP_CTRL_HOME,     "HOME" },
        { PSP_CTRL_HOLD,     "HOLD" },
        { PSP_CTRL_VOLUP,    "VOLUP" },
        { PSP_CTRL_VOLDOWN,  "VOLDOWN" },
        { PSP_CTRL_SCREEN,   "SCREEN" },
        { PSP_CTRL_NOTE,     "NOTE" },
        { PSP_CTRL_START,    "START" },
        { PSP_CTRL_SELECT,   "SELECT" },
        { PSP_CTRL_UP,       "UP" },
        { PSP_CTRL_DOWN,     "DOWN" },
        { PSP_CTRL_LEFT,     "LEFT" },
        { PSP_CTRL_RIGHT,    "RIGHT" },
        { PSP_CTRL_LTRIGGER, "L" },
        { PSP_CTRL_RTRIGGER, "R" },
        { PSP_CTRL_TRIANGLE, "TRI" },
        { PSP_CTRL_CIRCLE,   "CIR" },
        { PSP_CTRL_CROSS,    "X" },
        { PSP_CTRL_SQUARE,   "SQ" },
    };

    if (out_size == 0) return;
    out[0] = '\0';
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); ++i) {
        if ((mask & kButtons[i].bit) == 0) continue;
        int n = snprintf(out + pos, out_size - pos, "%s%s", (pos > 0) ? "," : "", kButtons[i].name);
        if (n < 0 || (size_t)n >= out_size - pos) break;
        pos += (size_t)n;
    }
}

static void flush_events(void) {
    if (g_event_buf_len == 0 || g_log_capped) {
        g_event_buf_len = 0;
        return;
    }

    SceUID fd = sceIoOpen(EVENT_LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0) {
        return;
    }

    SceOff cur_size = sceIoLseek(fd, 0, PSP_SEEK_END);
    if (cur_size < 0) cur_size = 0;

    if (cur_size >= MAX_EVENT_LOG_BYTES) {
        g_log_capped = 1;
        g_log_bytes_written = (unsigned int)cur_size;
        g_event_buf_len = 0;
        sceIoClose(fd);
        return;
    }

    size_t allowed = (size_t)(MAX_EVENT_LOG_BYTES - cur_size);
    size_t to_write = (g_event_buf_len <= allowed) ? g_event_buf_len : allowed;
    if (to_write < g_event_buf_len) {
        g_log_capped = 1;
    }

    int written = sceIoWrite(fd, g_event_buf, (SceSize)to_write);
    if (written > 0) {
        g_log_bytes_written = (unsigned int)cur_size + (unsigned int)written;
    }
    sceIoClose(fd);
    g_event_buf_len = 0;
}

static void append_event_line(const char *line, int len) {
    if (len <= 0 || g_log_capped) return;
    if ((size_t)len >= EVENT_BUF_SIZE) return;

    if (g_event_buf_len + (size_t)len >= EVENT_BUF_SIZE) {
        flush_events();
        if (g_log_capped || g_event_buf_len + (size_t)len >= EVENT_BUF_SIZE) {
            return;
        }
    }

    memcpy(g_event_buf + g_event_buf_len, line, (size_t)len);
    g_event_buf_len += (size_t)len;
    ++g_events_logged;

    if (g_event_buf_len >= EVENT_FLUSH_THRESHOLD) {
        flush_events();
    }
}

static u64 now_tick(void) {
    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    return tick;
}

static int power_callback(int unknown, int power_info, void *common) {
    (void)unknown;
    (void)common;
    /* Keep callback tiny and lock-free: just record flags for the probe thread. */
    g_power_flags |= power_info;
    ++g_power_event_count;
    return 0;
}

static int capture_modules(ModuleMeta *out_mods, int max_mods) {
    SceUID mod_ids[MAX_MODULES];
    int mod_count = 0;
    memset(mod_ids, 0, sizeof(mod_ids));
    if (sceKernelGetModuleIdList(mod_ids, sizeof(mod_ids), &mod_count) < 0) {
        return 0;
    }

    int count = 0;
    for (int i = 0; i < mod_count && count < max_mods; ++i) {
        SceKernelModuleInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelQueryModuleInfo(mod_ids[i], &info) < 0) {
            continue;
        }
        ModuleMeta *m = &out_mods[count++];
        m->id = mod_ids[i];
        memset(m->name, 0, sizeof(m->name));
        strncpy(m->name, info.name, sizeof(m->name) - 1);
        m->attr = (unsigned int)info.attribute;
        m->text_size = (unsigned int)info.text_size;
        m->data_size = (unsigned int)info.data_size;
        m->bss_size = (unsigned int)info.bss_size;
    }
    return count;
}

static int find_module_id(const ModuleMeta *mods, int count, SceUID id) {
    for (int i = 0; i < count; ++i) {
        if (mods[i].id == id) return i;
    }
    return -1;
}

static void diff_and_log_modules(u64 tick) {
    ModuleMeta next[MAX_MODULES];
    int next_count = capture_modules(next, MAX_MODULES);
    char line[256];

    for (int i = 0; i < next_count; ++i) {
        if (find_module_id(g_modules, g_module_count, next[i].id) < 0) {
            int n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"module_loaded\",\"name\":\"%.27s\",\"attr\":\"0x%04X\",\"text_size\":%u,\"data_size\":%u,\"bss_size\":%u}\n",
                (unsigned long long)tick, next[i].name, next[i].attr,
                next[i].text_size, next[i].data_size, next[i].bss_size);
            append_event_line(line, n);
        }
    }

    for (int i = 0; i < g_module_count; ++i) {
        if (find_module_id(next, next_count, g_modules[i].id) < 0) {
            int n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"module_unloaded\",\"name\":\"%.27s\"}\n",
                (unsigned long long)tick, g_modules[i].name);
            append_event_line(line, n);
        }
    }

    memcpy(g_modules, next, (size_t)next_count * sizeof(ModuleMeta));
    g_module_count = next_count;
}

static void write_snapshot(int sample_index, u64 tick,
                           int mode, int width, int height, int buf_width, int psm,
                           int cpu, int bus,
                           int bat_pct, int bat_charging,
                           unsigned int free_mem, unsigned int max_free_mem,
                           unsigned int buttons) {
    SceUID fd = sceIoOpen(SNAPSHOT_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) {
        return;
    }

    char btn_names[160];
    format_buttons(buttons, btn_names, sizeof(btn_names));

    char buf[768];
    int n = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"schema_version\": 2,\n"
        "  \"mode\": \"user\",\n"
        "  \"sample\": %d,\n"
        "  \"tick\": %llu,\n"
        "  \"display\": { \"mode\": %d, \"width\": %d, \"height\": %d, \"buffer_width\": %d, \"pixel_format\": %d },\n"
        "  \"power\": { \"cpu_mhz\": %d, \"bus_mhz\": %d, \"battery_percent\": %d, \"charging\": %d },\n"
        "  \"memory\": { \"free_bytes\": %u, \"max_block_bytes\": %u },\n"
        "  \"input\": { \"buttons_hex\": \"0x%08X\", \"buttons\": \"%s\" },\n"
        "  \"event_log\": { \"path\": \"%s\", \"events_logged\": %u, \"bytes_written\": %u, \"capped\": %s },\n"
        "  \"modules\": [\n",
        sample_index, (unsigned long long)tick,
        mode, width, height, buf_width, psm,
        cpu, bus, bat_pct, bat_charging,
        free_mem, max_free_mem,
        buttons, btn_names,
        EVENT_LOG_PATH, g_events_logged, g_log_bytes_written,
        g_log_capped ? "true" : "false");
    if (n > 0) sceIoWrite(fd, buf, (SceSize)n);

    for (int i = 0; i < g_module_count; ++i) {
        const ModuleMeta *m = &g_modules[i];
        /* Metadata only: name, attribute, text/data/bss sizes. No code bytes dumped. */
        n = snprintf(buf, sizeof(buf),
            "%s    { \"name\": \"%.27s\", \"attr\": \"0x%04X\", \"text_size\": %u, \"data_size\": %u, \"bss_size\": %u }",
            (i > 0) ? ",\n" : "",
            m->name, m->attr, m->text_size, m->data_size, m->bss_size);
        if (n > 0) sceIoWrite(fd, buf, (SceSize)n);
    }

    const char *tail = "\n  ]\n}\n";
    sceIoWrite(fd, tail, (SceSize)strlen(tail));
    sceIoClose(fd);
}

static int probe_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;

    /* Register safe, lock-free power callback for suspend/resume/battery events */
    g_power_cb_id = sceKernelCreateCallback("anypsp_power_cb", power_callback, NULL);
    if (g_power_cb_id >= 0) {
        g_power_cb_slot = scePowerRegisterCallback(-1, g_power_cb_id);
    }

    /* Wait briefly for XMB/game startup to settle */
    sceKernelDelayThreadCB(2 * 1000 * 1000);

    int prev_mode = -1, prev_width = -1, prev_height = -1, prev_buf_width = -1, prev_psm = -1;
    int prev_cpu = -1, prev_bus = -1;
    int prev_bat_pct = -1, prev_bat_charging = -1;
    unsigned int prev_free_mem = 0, prev_max_mem = 0;
    unsigned int prev_buttons = 0;
    int prev_power_events = 0;
    int have_baseline = 0;

    g_module_count = capture_modules(g_modules, MAX_MODULES);

    char line[320];
    int n = snprintf(line, sizeof(line),
        "{\"tick\":%llu,\"event\":\"session_start\",\"mode\":\"user\",\"poll_ms\":100,\"snapshot_ms\":5000,\"max_log_bytes\":%u}\n",
        (unsigned long long)now_tick(), (unsigned int)MAX_EVENT_LOG_BYTES);
    append_event_line(line, n);

    int poll_index = 0;
    int sample_index = 0;

    while (g_running) {
        u64 tick = now_tick();

        /* 1. Power callback events (suspend / resume / AC / low battery) */
        if (g_power_event_count != prev_power_events) {
            int flags = g_power_flags;
            g_power_flags = 0;
            prev_power_events = g_power_event_count;
            n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"power_event\",\"flags\":\"0x%08X\"}\n",
                (unsigned long long)tick, (unsigned int)flags);
            append_event_line(line, n);
        }

        /* 2. Read-only button peek (never changes game's sampling mode) */
        SceCtrlData pad;
        memset(&pad, 0, sizeof(pad));
        unsigned int buttons = prev_buttons;
        if (sceCtrlPeekBufferPositive(&pad, 1) >= 0) {
            buttons = pad.Buttons;
            if (have_baseline && buttons != prev_buttons) {
                unsigned int pressed = buttons & ~prev_buttons;
                unsigned int released = prev_buttons & ~buttons;
                char p_names[160];
                char r_names[160];
                format_buttons(pressed, p_names, sizeof(p_names));
                format_buttons(released, r_names, sizeof(r_names));
                n = snprintf(line, sizeof(line),
                    "{\"tick\":%llu,\"event\":\"buttons\",\"mask\":\"0x%08X\",\"pressed\":\"%s\",\"released\":\"%s\"}\n",
                    (unsigned long long)tick, buttons, p_names, r_names);
                append_event_line(line, n);
            }
            prev_buttons = buttons;
        }

        /* 3. Display mode / framebuffer format */
        int mode = 0, width = 0, height = 0;
        sceDisplayGetMode(&mode, &width, &height);
        void *fb = NULL;
        int buf_width = 0, psm = 0;
        sceDisplayGetFrameBuf(&fb, &buf_width, &psm, PSP_DISPLAY_SETBUF_NEXTFRAME);

        if (have_baseline &&
            (mode != prev_mode || width != prev_width || height != prev_height ||
             buf_width != prev_buf_width || psm != prev_psm)) {
            n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"display_change\",\"mode\":%d,\"width\":%d,\"height\":%d,\"buffer_width\":%d,\"pixel_format\":%d}\n",
                (unsigned long long)tick, mode, width, height, buf_width, psm);
            append_event_line(line, n);
        }
        prev_mode = mode;
        prev_width = width;
        prev_height = height;
        prev_buf_width = buf_width;
        prev_psm = psm;

        /* 4. CPU / Bus clock */
        int cpu = scePowerGetCpuClockFrequency();
        int bus = scePowerGetBusClockFrequency();
        if (have_baseline && (cpu != prev_cpu || bus != prev_bus)) {
            n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"clock_change\",\"cpu_mhz\":%d,\"bus_mhz\":%d}\n",
                (unsigned long long)tick, cpu, bus);
            append_event_line(line, n);
        }
        prev_cpu = cpu;
        prev_bus = bus;

        /* 5. Battery status */
        int bat_pct = scePowerGetBatteryLifePercent();
        int bat_charging = scePowerIsBatteryCharging();
        if (have_baseline && (bat_pct != prev_bat_pct || bat_charging != prev_bat_charging)) {
            n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"battery_change\",\"percent\":%d,\"charging\":%d}\n",
                (unsigned long long)tick, bat_pct, bat_charging);
            append_event_line(line, n);
        }
        prev_bat_pct = bat_pct;
        prev_bat_charging = bat_charging;

        /* 6. Free memory (only when shifted by >= 64 KB) */
        unsigned int free_mem = (unsigned int)sceKernelTotalFreeMemSize();
        unsigned int max_mem = (unsigned int)sceKernelMaxFreeMemSize();
        if (have_baseline &&
            (abs_diff_u32(free_mem, prev_free_mem) || abs_diff_u32(max_mem, prev_max_mem))) {
            n = snprintf(line, sizeof(line),
                "{\"tick\":%llu,\"event\":\"memory_change\",\"free_bytes\":%u,\"max_block_bytes\":%u}\n",
                (unsigned long long)tick, free_mem, max_mem);
            append_event_line(line, n);
            prev_free_mem = free_mem;
            prev_max_mem = max_mem;
        } else if (!have_baseline) {
            prev_free_mem = free_mem;
            prev_max_mem = max_mem;
        }

        /* 7. Periodic module load/unload diff (every 1.0s) */
        if ((poll_index % MODULE_DIFF_POLLS) == 0 && have_baseline) {
            diff_and_log_modules(tick);
        }

        /* 8. Periodic snapshot + flush event buffer (every 5.0s) */
        if ((poll_index % SNAPSHOT_POLLS) == 0) {
            flush_events();
            write_snapshot(++sample_index, tick,
                           mode, width, height, buf_width, psm,
                           cpu, bus, bat_pct, bat_charging,
                           free_mem, max_mem, buttons);
        }

        have_baseline = 1;
        ++poll_index;
        sceKernelDelayThreadCB(POLL_INTERVAL_USEC);
    }

    n = snprintf(line, sizeof(line),
        "{\"tick\":%llu,\"event\":\"session_stop\",\"events_logged\":%u}\n",
        (unsigned long long)now_tick(), g_events_logged);
    append_event_line(line, n);
    flush_events();

    if (g_power_cb_slot >= 0) {
        scePowerUnregisterCallback(g_power_cb_slot);
        g_power_cb_slot = -1;
    }
    if (g_power_cb_id >= 0) {
        sceKernelDeleteCallback(g_power_cb_id);
        g_power_cb_id = -1;
    }

    return 0;
}

int module_start(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    g_running = 1;
    /* Low priority (0x38) so game/XMB threads always win CPU scheduling */
    g_thread_id = sceKernelCreateThread("anypsp_probe", probe_thread, 0x38, 0x3000, 0, NULL);
    if (g_thread_id >= 0) {
        sceKernelStartThread(g_thread_id, 0, NULL);
    }
    return 0;
}

int module_stop(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    g_running = 0;
    if (g_thread_id >= 0) {
        sceKernelWaitThreadEnd(g_thread_id, NULL);
        sceKernelDeleteThread(g_thread_id);
        g_thread_id = -1;
    }
    return 0;
}

/* Satisfy newlib abort() reference in PRX builds */
void _exit(int status) {
    (void)status;
    sceKernelSelfStopUnloadModule(1, 0, NULL);
    for (;;) {
        sceKernelDelayThread(1000000);
    }
}
