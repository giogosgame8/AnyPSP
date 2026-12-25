/*
 * AnyPSP Probe Plugin (Clean-Room Metadata Logger)
 *
 * Logs non-copyrighted runtime metadata (loaded module names/attrs/sizes,
 * display mode, framebuffer format, CPU/bus clocks) to
 * ms0:/seplugins/anypsp_probe.json while running in VSH (XMB) or GAME mode.
 *
 * Strictly clean-room: does NOT dump firmware, BIOS, keys, raw code, or assets.
 * License: GPL-2.0-only
 */

#include <pspkernel.h>
#include <pspdisplay.h>
#include <psppower.h>
#include <pspiofilemgr.h>
#include <pspmodulemgr.h>
#include <psprtc.h>
#include <stdio.h>
#include <string.h>

PSP_MODULE_INFO("AnyPSPProbe", PSP_MODULE_USER, 0, 1);

#define LOG_PATH "ms0:/seplugins/anypsp_probe.json"
#define MAX_MODULES 64
#define SAMPLE_INTERVAL_USEC (5 * 1000 * 1000) /* every 5 seconds */

static volatile int g_running = 1;
static SceUID g_thread_id = -1;

static void write_snapshot(int sample_index) {
    SceUID fd = sceIoOpen(LOG_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) {
        return;
    }

    int mode = 0, width = 0, height = 0;
    sceDisplayGetMode(&mode, &width, &height);

    void *fb = NULL;
    int buf_width = 0, psm = 0;
    sceDisplayGetFrameBuf(&fb, &buf_width, &psm, PSP_DISPLAY_SETBUF_NEXTFRAME);

    int cpu = scePowerGetCpuClockFrequency();
    int bus = scePowerGetBusClockFrequency();

    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);

    SceUID mod_ids[MAX_MODULES];
    int mod_count = 0;
    memset(mod_ids, 0, sizeof(mod_ids));
    sceKernelGetModuleIdList(mod_ids, sizeof(mod_ids), &mod_count);

    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"sample\": %d,\n"
        "  \"tick\": %llu,\n"
        "  \"display\": { \"mode\": %d, \"width\": %d, \"height\": %d, \"buffer_width\": %d, \"pixel_format\": %d },\n"
        "  \"power\": { \"cpu_mhz\": %d, \"bus_mhz\": %d },\n"
        "  \"modules\": [\n",
        sample_index, (unsigned long long)tick,
        mode, width, height, buf_width, psm,
        cpu, bus);
    if (n > 0) sceIoWrite(fd, buf, (SceSize)n);

    int written = 0;
    for (int i = 0; i < mod_count && i < MAX_MODULES; ++i) {
        SceKernelModuleInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelQueryModuleInfo(mod_ids[i], &info) < 0) {
            continue;
        }
        /* Metadata only: name, attribute, text/data sizes. No code bytes dumped. */
        n = snprintf(buf, sizeof(buf),
            "%s    { \"name\": \"%.27s\", \"attr\": \"0x%04X\", \"text_size\": %u, \"data_size\": %u, \"bss_size\": %u }",
            (written > 0) ? ",\n" : "",
            info.name, (unsigned)info.attribute,
            (unsigned)info.text_size, (unsigned)info.data_size, (unsigned)info.bss_size);
        if (n > 0) {
            sceIoWrite(fd, buf, (SceSize)n);
            ++written;
        }
    }

    const char *tail = "\n  ]\n}\n";
    sceIoWrite(fd, tail, (SceSize)strlen(tail));
    sceIoClose(fd);
}

static int probe_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    int sample = 0;
    /* Wait briefly for XMB/game startup to settle */
    sceKernelDelayThread(2 * 1000 * 1000);
    while (g_running) {
        write_snapshot(++sample);
        sceKernelDelayThread(SAMPLE_INTERVAL_USEC);
    }
    return 0;
}

int module_start(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    g_running = 1;
    g_thread_id = sceKernelCreateThread("anypsp_probe", probe_thread, 0x30, 0x2000, 0, NULL);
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
