/* Read-only module interface capture. Does not hook calls or copy code/data. */
#include <pspkernel.h>
#include <psploadcore.h>
#include <pspintrman_kernel.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

PSP_MODULE_INFO("AnyPSPMusicCapture", 0x1000, 1, 0);
PSP_NO_CREATE_MAIN_THREAD();

#define LOG_PATH "ms0:/seplugins/music_browser_capture.log"
#define MAX_MODULES 512
#define MAX_ACTIVE 16
#define MAX_LIBS 96
#define MAX_NIDS 2048
#define NO_OFFSET 0xFFFFFFFFu

typedef struct { char name[48]; int is_export; unsigned first, count, variables; } Library;
typedef struct { u32 nid, offset; } Entry;
typedef struct {
    char name[28];
    SceUID uid;
    u32 text, size, version, attr;
    unsigned lib_count, nid_count;
    int truncated;
    Library libs[MAX_LIBS];
    Entry nids[MAX_NIDS];
} Snapshot;
typedef struct { SceUID uid; u32 text; } Active;

static Snapshot g_snapshot;
static SceUID g_ids[MAX_MODULES];
static Active g_active[MAX_ACTIVE];
static int g_active_count, g_thread = -1;
static volatile int g_running;
static char g_output[8192];
static unsigned g_output_len;
static SceUID g_file = -1;

/* Only read tables and strings contained in the module's mapped segments. */
static int in_module(const SceModule *mod, const void *ptr, u32 bytes) {
    u32 addr = (u32)(uintptr_t)ptr;
    unsigned count = mod->nsegment > 4 ? 4 : mod->nsegment;
    for (unsigned i = 0; i < count; ++i) {
        u32 base = mod->segmentaddr[i], size = mod->segmentsize[i];
        if (addr >= base && addr - base <= size && bytes <= size - (addr - base)) return 1;
    }
    return 0;
}

static void copy_name(const SceModule *mod, char *out, unsigned cap, const char *src) {
    unsigned n = 0;
    if (src) {
        while (n + 1 < cap && in_module(mod, src + n, 1) && src[n]) {
            out[n] = src[n];
            ++n;
        }
    }
    out[n] = 0;
    if (!n) snprintf(out, cap, "%s", src ? "(invalid)" : "(syslib)");
}

static int wanted(const char *name) {
    return !strcmp(name, "music_browser_module") || !strcmp(name, "music_browser") ||
           !strcmp(name, "music_common_module") || !strcmp(name, "music_player_module") ||
           !strcmp(name, "music_parser_module");
}

static void collect_tables(const SceModule *mod, int is_export) {
    u32 size = is_export ? mod->ent_size : mod->stub_size;
    const u8 *base = is_export ? mod->ent_top : mod->stub_top;
    u32 offset = 0;
    while (base && offset < size) {
        u32 min_size = is_export ? 16 : 20;
        if (size - offset < min_size || !in_module(mod, base + offset, min_size)) {
            g_snapshot.truncated = 1; break;
        }
        const u8 *header = base + offset;
        u32 length = header[8] * 4u;
        if (length < min_size || length > size - offset || !in_module(mod, header, length)) {
            g_snapshot.truncated = 1; break;
        }
        if (g_snapshot.lib_count >= MAX_LIBS) { g_snapshot.truncated = 1; break; }
        const char *name = *(const char * const *)header;
        unsigned vars = header[9], funcs = *(const u16 *)(header + 10);
        const u32 *table = *(const u32 * const *)(header + 12);
        unsigned words = is_export ? (funcs + vars) * 2u : funcs;
        if (funcs + vars > MAX_NIDS || !table || !in_module(mod, table, words * 4u)) {
            g_snapshot.truncated = 1; offset += length; continue;
        }
        Library *lib = &g_snapshot.libs[g_snapshot.lib_count++];
        copy_name(mod, lib->name, sizeof(lib->name), name);
        lib->is_export = is_export;
        lib->variables = vars;
        lib->first = g_snapshot.nid_count;
        lib->count = 0;
        for (unsigned i = 0; i < funcs; ++i) {
            if (g_snapshot.nid_count == MAX_NIDS) { g_snapshot.truncated = 1; break; }
            Entry *e = &g_snapshot.nids[g_snapshot.nid_count++];
            e->nid = table[i];
            e->offset = NO_OFFSET;
            if (is_export) {
                u32 target = table[funcs + vars + i];
                if (target >= mod->text_addr && target - mod->text_addr < mod->text_size)
                    e->offset = target - mod->text_addr;
            }
            ++lib->count;
        }
        offset += length;
    }
}

static void flush_output(void) {
    unsigned sent = 0;
    while (sent < g_output_len && g_file >= 0) {
        int n = sceIoWrite(g_file, g_output + sent, g_output_len - sent);
        if (n <= 0) { sceIoClose(g_file); g_file = -1; break; }
        sent += (unsigned)n;
    }
    g_output_len = 0;
}

static void append_line(const char *buf, int n) {
    if (n <= 0 || n >= 256) return;
    if (g_output_len + (unsigned)n > sizeof(g_output)) flush_output();
    memcpy(g_output + g_output_len, buf, (unsigned)n);
    g_output_len += (unsigned)n;
}
#define line(...) do { char buf[256]; int n = snprintf(buf, sizeof(buf), __VA_ARGS__); append_line(buf, n); } while (0)

static int write_snapshot(void) {
    g_file = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (g_file < 0) return 0;
    g_output_len = 0;
    line("[MOD_LOAD] tick=%u uid=0x%08X name=%s ver=%u.%u attr=0x%04X text=0x%08X size=0x%08X entry=0x00000000\n",
         (unsigned)sceKernelGetSystemTimeLow(), (unsigned)g_snapshot.uid, g_snapshot.name,
         (unsigned)(g_snapshot.version >> 8), (unsigned)(g_snapshot.version & 255), (unsigned)g_snapshot.attr,
         (unsigned)g_snapshot.text, (unsigned)g_snapshot.size);
    for (unsigned i = 0; i < g_snapshot.lib_count; ++i) {
        const Library *lib = &g_snapshot.libs[i];
        if (lib->is_export)
            line("  [EXPORT_LIB] mod=%s lib=%s funcs=%u vars=%u\n", g_snapshot.name, lib->name, lib->count, lib->variables);
        else
            line("  [IMPORT_LIB] mod=%s lib=%s ver=0x0000 flags=0x0000 count=%u\n", g_snapshot.name, lib->name, lib->count);
        for (unsigned j = 0; j < lib->count; ++j) {
            Entry e = g_snapshot.nids[lib->first + j];
            line("    [%s] %s::0x%08X\n", lib->is_export ? "EXP_NID" : "NID", lib->name, (unsigned)e.nid);
            if (lib->is_export && e.offset != NO_OFFSET)
                line("    [EXP_OFFSET] mod=%s lib=%s nid=0x%08X offset=0x%08X\n",
                     g_snapshot.name, lib->name, (unsigned)e.nid, (unsigned)e.offset);
        }
    }
    if (g_snapshot.truncated) line("[CAPTURE_TRUNCATED] mod=%s\n", g_snapshot.name);
    flush_output();
    /* A failed write leaves g_file negative; the next scan retries. */
    if (g_file < 0) return 0;
    sceIoClose(g_file);
    g_file = -1;
    return 1;
}

static int already_seen(SceUID uid, u32 text) {
    for (int i = 0; i < g_active_count; ++i)
        if (g_active[i].uid == uid && g_active[i].text == text) return 1;
    return 0;
}

static int capture_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    sceKernelDelayThread(2000000);
    while (g_running) {
        u32 count = 0;
        Active next[MAX_ACTIVE];
        int next_count = 0;
        memset(g_ids, 0, sizeof(g_ids));
        if (sceKernelGetModuleIdListForKernel(g_ids, MAX_MODULES, &count, 0) >= 0) {
            if (count > MAX_MODULES) count = MAX_MODULES;
            for (u32 i = 0; i < count && next_count < MAX_ACTIVE; ++i) {
                int fresh = 0, matched = 0;
                unsigned flags = sceKernelCpuSuspendIntr();
                SceModule *mod = sceKernelFindModuleByUID(g_ids[i]);
                if (mod && wanted(mod->modname)) {
                    matched = 1;
                    next[next_count].uid = mod->modid;
                    next[next_count].text = mod->text_addr;
                    fresh = !already_seen(mod->modid, mod->text_addr);
                    if (fresh) {
                        g_snapshot.lib_count = g_snapshot.nid_count = 0;
                        g_snapshot.truncated = 0;
                        memcpy(g_snapshot.name, mod->modname, sizeof(g_snapshot.name) - 1);
                        g_snapshot.uid = mod->modid;
                        g_snapshot.text = mod->text_addr;
                        g_snapshot.size = mod->text_size;
                        g_snapshot.version = ((u32)mod->version[0] << 8) | mod->version[1];
                        g_snapshot.attr = mod->attribute;
                        collect_tables(mod, 1);
                        collect_tables(mod, 0);
                    }
                }
                sceKernelCpuResumeIntr(flags);
                if (matched && (!fresh || write_snapshot())) ++next_count;
            }
        }
        memcpy(g_active, next, next_count * sizeof(Active));
        g_active_count = next_count;
        sceKernelDelayThread(250000);
    }
    return 0;
}

int module_start(SceSize args, void *argp) {
    (void)args; (void)argp;
    g_running = 1;
    g_thread = sceKernelCreateThread("music_capture", capture_thread, 0x38, 0x4000, 0, NULL);
    if (g_thread < 0) { g_running = 0; return g_thread; }
    int result = sceKernelStartThread(g_thread, 0, NULL);
    if (result < 0) {
        g_running = 0;
        sceKernelDeleteThread(g_thread);
        g_thread = -1;
    }
    return result;
}

int module_stop(SceSize args, void *argp) {
    (void)args; (void)argp;
    g_running = 0;
    if (g_thread >= 0) {
        sceKernelWaitThreadEnd(g_thread, NULL);
        sceKernelDeleteThread(g_thread);
        g_thread = -1;
    }
    return 0;
}
