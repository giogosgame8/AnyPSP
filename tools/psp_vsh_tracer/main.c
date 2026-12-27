/*
 * AnyPSP VSH & Media Tracer (Clean-Room PSPSDK Kernel Plugin)
 *
 * Non-destructive, read-only observer for user-owned PSP hardware.
 * Logs loaded module names, segment layouts, and imported/exported library/NID tables
 * (plus periodic display/audio/power/ctrl state snapshots) to ms0:/seplugins/vsh_trace.log.
 *
 * Uses a 4 KiB RAM buffer and delays startup by 4 seconds so it never stalls the
 * Memory Stick while VSH or the game browser is loading.
 *
 * Does NOT dump, copy, or redistribute Sony firmware binaries or code bytes.
 */

#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psploadcore.h>
#include <pspmodulemgr_kernel.h>
#include <stdio.h>
#include <string.h>

PSP_MODULE_INFO("AnyPSP_VshTracer", 0x1007, 1, 2);
PSP_NO_CREATE_MAIN_THREAD();

#define LOG_PATH "ms0:/seplugins/vsh_trace.log"
#define MAX_SEEN_MODULES 128
#define MAX_MOD_IDS 128
#define LOG_BUF_SIZE 4096

static volatile int g_running = 1;
static SceUID g_thread_id = -1;
static SceUID g_seen_mods[MAX_SEEN_MODULES];
static int g_seen_count = 0;

static char g_log_buf[LOG_BUF_SIZE];
static int g_log_pos = 0;

static void log_flush(void) {
    if (g_log_pos <= 0) return;
    SceUID fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) {
        sceIoWrite(fd, g_log_buf, g_log_pos);
        sceIoClose(fd);
    }
    g_log_pos = 0;
}

static void log_line(const char *msg) {
    int len = (int)strlen(msg);
    if (len <= 0) return;
    if (len >= LOG_BUF_SIZE) {
        log_flush();
        SceUID fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
        if (fd >= 0) {
            sceIoWrite(fd, msg, len);
            sceIoClose(fd);
        }
        return;
    }
    if (g_log_pos + len >= LOG_BUF_SIZE) {
        log_flush();
    }
    memcpy(g_log_buf + g_log_pos, msg, len);
    g_log_pos += len;
}

static int is_mod_seen(SceUID id) {
    for (int i = 0; i < g_seen_count; ++i) {
        if (g_seen_mods[i] == id) return 1;
    }
    return 0;
}

static void mark_mod_seen(SceUID id) {
    if (g_seen_count < MAX_SEEN_MODULES) {
        g_seen_mods[g_seen_count++] = id;
    }
}

/* Logs public SceLibraryStubTable entries (library name + imported NID hashes only). */
static void log_module_imports(SceUID modid, const SceKernelModuleInfo *info) {
    char buf[256];
    SceModule *mod = sceKernelFindModuleByUID(modid);
    if (!mod || !mod->stub_top || mod->stub_size <= 0) {
        snprintf(buf, sizeof(buf), "  [IMPORTS] %s: none\n", info->name);
        log_line(buf);
        return;
    }

    int offset = 0;
    while (offset + 20 <= mod->stub_size) {
        const SceLibraryStubTable *stub =
            (const SceLibraryStubTable *)((const u8 *)mod->stub_top + offset);
        if (stub->len <= 0) break;
        int entry_bytes = stub->len * 4;
        if (entry_bytes < 20) break;

        const char *libname = stub->libname ? stub->libname : "(unnamed)";
        snprintf(buf, sizeof(buf), "  [IMPORT_LIB] mod=%s lib=%s ver=0x%04X flags=0x%04X count=%u\n",
                 info->name, libname, (unsigned)stub->version, (unsigned)stub->attribute,
                 (unsigned)stub->stubcount);
        log_line(buf);

        if (stub->nidtable && stub->stubcount > 0 && stub->stubcount <= 4096) {
            for (u16 i = 0; i < stub->stubcount; ++i) {
                snprintf(buf, sizeof(buf), "    [NID] %s::0x%08X\n",
                         libname, (unsigned)stub->nidtable[i]);
                log_line(buf);
            }
        }

        offset += entry_bytes;
    }
}

/* Logs public SceLibraryEntryTable entries (exported library name + NID hashes only). */
static void log_module_exports(SceUID modid, const SceKernelModuleInfo *info) {
    char buf[256];
    SceModule *mod = sceKernelFindModuleByUID(modid);
    if (!mod || !mod->ent_top || mod->ent_size <= 0) return;

    int offset = 0;
    while (offset + 16 <= mod->ent_size) {
        const SceLibraryEntryTable *ent =
            (const SceLibraryEntryTable *)((const u8 *)mod->ent_top + offset);
        if (ent->len <= 0) break;
        int entry_bytes = ent->len * 4;
        if (entry_bytes < 16) break;

        const char *libname = ent->libname ? ent->libname : "(syslib)";
        u32 total = (u32)ent->stubcount + (u32)ent->vstubcount;
        snprintf(buf, sizeof(buf), "  [EXPORT_LIB] mod=%s lib=%s funcs=%u vars=%u\n",
                 info->name, libname, (unsigned)ent->stubcount, (unsigned)ent->vstubcount);
        log_line(buf);

        if (ent->entrytable && total > 0 && total <= 4096) {
            const u32 *nids = (const u32 *)ent->entrytable;
            const u32 *targets = nids + total;
            for (u32 i = 0; i < ent->stubcount; ++i) {
                snprintf(buf, sizeof(buf), "    [EXP_NID] %s::0x%08X\n",
                         libname, (unsigned)nids[i]);
                log_line(buf);
                /* Text-relative locations help compare exports within one firmware build. */
                u32 target = targets[i];
                u32 base = (u32)info->text_addr;
                if (target >= base && target - base < (u32)info->text_size) {
                    snprintf(buf, sizeof(buf),
                             "    [EXP_OFFSET] mod=%s lib=%s nid=0x%08X offset=0x%08X\n",
                             info->name, libname, (unsigned)nids[i], (unsigned)(target - base));
                    log_line(buf);
                }
            }
        }

        offset += entry_bytes;
    }
}

static void scan_modules(u32 tick_idx) {
    SceUID mod_ids[MAX_MOD_IDS];
    int count = 0;
    char buf[256];

    if (sceKernelGetModuleIdList(mod_ids, sizeof(mod_ids), &count) < 0) return;
    if (count > MAX_MOD_IDS) count = MAX_MOD_IDS;

    int found_new = 0;
    for (int i = 0; i < count; ++i) {
        SceUID id = mod_ids[i];
        if (is_mod_seen(id)) continue;
        mark_mod_seen(id);
        found_new = 1;

        SceKernelModuleInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelQueryModuleInfo(id, &info) < 0) continue;

        snprintf(buf, sizeof(buf),
                 "[MOD_LOAD] tick=%u uid=0x%08X name=%s ver=%u.%u attr=0x%04X text=0x%08X size=0x%08X entry=0x%08X\n",
                 (unsigned)tick_idx, (unsigned)id, info.name,
                 (unsigned)info.version[0], (unsigned)info.version[1],
                 (unsigned)info.attribute, (unsigned)info.text_addr,
                 (unsigned)info.text_size, (unsigned)info.entry_addr);
        log_line(buf);

        log_module_imports(id, &info);
        log_module_exports(id, &info);
    }

    if (found_new) {
        log_flush();
    }
}

static void log_state_snapshot(u32 tick_idx) {
    char buf[256];
    void *fb = NULL;
    int buf_w = 0, pxl_fmt = 0;
    int mode = 0, w = 0, h = 0;
    sceDisplayGetFrameBuf(&fb, &buf_w, &pxl_fmt, PSP_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayGetMode(&mode, &w, &h);

    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(&pad, 1);

    int cpu = scePowerGetCpuClockFrequency();
    int bus = scePowerGetBusClockFrequency();
    int chg = scePowerIsBatteryCharging();
    int pct = scePowerGetBatteryLifePercent();

    snprintf(buf, sizeof(buf),
             "[SNAP] tick=%u disp=%dx%d fmt=%d bufW=%d fb=0x%08X btns=0x%08X cpu=%d bus=%d bat=%d%% chg=%d\n",
             (unsigned)tick_idx, w, h, pxl_fmt, buf_w, (unsigned)(u32)fb,
             (unsigned)pad.Buttons, cpu, bus, pct, chg);
    log_line(buf);
}

static int tracer_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;

    /* Let VSH, content_browser, and Memory Stick settle before touching ms0:/ */
    sceKernelDelayThread(4000 * 1000);

    log_line("\n=== AnyPSP VSH Tracer v1.1 started ===\n");
    log_flush();

    u32 tick = 0;
    u32 last_btns = 0xFFFFFFFFu;
    while (g_running) {
        scan_modules(tick);

        SceCtrlData pad;
        memset(&pad, 0, sizeof(pad));
        sceCtrlPeekBufferPositive(&pad, 1);

        if (tick == 0 || pad.Buttons != last_btns) {
            log_state_snapshot(tick);
            log_flush();
            last_btns = pad.Buttons;
        }

        ++tick;
        sceKernelDelayThread(3000 * 1000); /* 3 seconds — zero Memory Stick contention */
    }

    log_line("=== AnyPSP VSH Tracer v1.1 stopped ===\n");
    log_flush();
    return 0;
}

int module_start(SceSize args, void *argp) {
    (void)args;
    (void)argp;

    g_running = 1;
    /* Low priority (0x38) so VSH UI and game loading always win CPU/IO */
    g_thread_id = sceKernelCreateThread("anypsp_vsh_tracer", tracer_thread, 0x38, 0x4000, 0, NULL);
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
