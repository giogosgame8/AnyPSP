// scePaf's graphics and C library exports, sceCcc, the LCD/power/RTC driver
// state, and the wiring of functions under other firmwares' NIDs.
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <bit>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <string>

namespace {

struct Fixture {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    Fixture() {
        anypsp::prx::register_all_prx_modules(nids);
        ctx.mem = &mem;
        ctx.nids = &nids;
        ctx.r[29] = 0x08F00000u;
    }
    /// Finds an export by name, whatever NID it has.
    uint32_t call(const char* library, const std::string& name, std::initializer_list<uint32_t> args = {}) {
        const anypsp::nid::NidEntry* found = nullptr;
        for (const auto& e : nids.entries())
            if (e.implemented && e.library == library && e.name == name) { found = &e; break; }
        EXPECT_TRUE(found != nullptr);
        if (!found) { std::cerr << "  missing " << library << "::" << name << "\n"; return 0xDEADBEEFu; }
        uint32_t i = 0;
        for (const uint32_t arg : args) {
            if (i < 8) ctx.r[4 + i] = arg;
            else mem.write_u32(ctx.r[29] + (i - 8) * 4, arg);
            ++i;
        }
        found->handler(&ctx);
        return ctx.r[2];
    }
    uint32_t paf(const std::string& name, std::initializer_list<uint32_t> args = {}) { return call("scePaf", name, args); }
    void text(uint32_t addr, const std::string& s) { mem.write_block(addr, s.c_str(), s.size() + 1); }
    void wide(uint32_t addr, const std::u16string& s) { mem.write_block(addr, s.c_str(), (s.size() + 1) * 2); }
    std::u16string read_wide(uint32_t addr) {
        std::u16string s;
        for (uint16_t c; (c = mem.read_u16(addr)) != 0; addr += 2) s.push_back(static_cast<char16_t>(c));
        return s;
    }
};

constexpr uint32_t kList = 0x08900000u, kData = 0x08910000u, kText = 0x08920000u, kOut = 0x08930000u;
uint32_t bits(float f) { return std::bit_cast<uint32_t>(f); }

void test_gu(Fixture& f) {
    EXPECT_EQ(f.paf("sceGuInit"), 0u);
    f.paf("sceGuStart", {0, kList});
    f.paf("sceGuDrawBuffer", {3, 0, 512});
    f.paf("sceGuDispBuffer", {480, 272, 0x88000, 512});
    f.paf("sceGuDepthBuffer", {0x110000, 512});
    f.paf("sceGuOffset", {2048 - 240, 2048 - 136});
    f.paf("sceGuViewport", {2048, 2048, 480, 272});
    f.paf("sceGuScissor", {0, 0, 480, 272});
    f.paf("sceGuEnable", {2});
    f.paf("sceGuClearColor", {0x00336699});
    f.paf("sceGuClear", {1});
    EXPECT_TRUE(f.paf("sceGuFinish") > 0);
    EXPECT_EQ(f.paf("sceGuSync", {0, 0}), 0u);
    // The clear went through the GE into the draw buffer at the start of VRAM.
    EXPECT_EQ(f.mem.read_u32(0x04000000u) & 0xFFFFFFu, 0x336699u);
    EXPECT_EQ(f.mem.read_u32(0x04000000u + (100 * 512 + 479) * 4) & 0xFFFFFFu, 0x336699u);

    // Nested lists record without running and end in RET.
    EXPECT_EQ(f.paf("sceGuStart", {1, kList + 0x4000}), 0u);
    EXPECT_EQ(f.paf("sceGuStart", {1, kList + 0x8000}), 0xFFFFFFFFu);
    f.paf("sceGuAlphaFunc", {6, 0x10, 0xFF});
    f.paf("sceGuTexImage", {0, 256, 128, 256, 0x08A12340});
    f.paf("sceGuBlendFunc", {0, 2, 3, 0x111111, 0x222222});
    f.paf("sceGuCopyImage", {3, 1, 2, 64, 32, 512, 0x08A00000, 5, 6, 256, 0x04100000});
    f.ctx.f[12] = 0.5f;
    f.ctx.f[13] = 2.0f;
    f.paf("sceGuTexScale");
    EXPECT_EQ(f.paf("sceGuFinish"), 76u);
    const uint32_t expected[] = {0xDBFF1006u, 0xA0A12340u, 0xA8080100u, 0xB8000708u, 0xCB000000u, 0xDF000032u,
                                 0xE0111111u, 0xE1222222u, 0xB2A00000u, 0xB3080200u, 0xEB000801u, 0xB4100000u,
                                 0xB5040100u, 0xEC001805u, 0xEE007C3Fu, 0xEA000001u, 0x483F0000u, 0x49400000u, 0x0B000000u};
    uint32_t at = kList + 0x4000;
    for (const uint32_t word : expected) { EXPECT_EQ(f.mem.read_u32(at), word); at += 4; }

    // Swapping returns the new draw buffer.
    EXPECT_EQ(f.paf("sceGuSwapBuffers"), 0x88000u);
    EXPECT_EQ(f.paf("sceGuSwapBuffers"), 0u);
    f.paf("sceGuTerm");
}

void test_gum(Fixture& f) {
    f.paf("sceGuStart", {1, kList});
    f.paf("sceGumMatrixMode", {2});
    f.paf("sceGumLoadIdentity");
    f.mem.write_u32(kData, bits(10.0f));
    f.mem.write_u32(kData + 4, bits(20.0f));
    f.mem.write_u32(kData + 8, bits(30.0f));
    f.paf("sceGumTranslate", {kData});
    f.paf("sceGumPushMatrix");
    f.ctx.f[12] = 3.14159265f / 2;
    f.paf("sceGumRotateZ");
    f.paf("sceGumUpdateMatrix");
    // World matrix: x axis turned onto y, translation kept.
    const auto element = [&](uint32_t i) { return std::bit_cast<float>(f.mem.read_u32(kList + 4 + i * 4) << 8); };
    EXPECT_EQ(f.mem.read_u32(kList), 0x3A000000u);
    EXPECT_TRUE(std::fabs(element(0)) < 1e-4f && std::fabs(element(1) - 1.0f) < 1e-4f);
    EXPECT_TRUE(std::fabs(element(3) + 1.0f) < 1e-4f && element(9) == 10.0f && element(11) == 30.0f);
    f.paf("sceGumPopMatrix");
    f.paf("sceGumUpdateMatrix");
    EXPECT_EQ(f.mem.read_u32(kList + 13 * 4), 0x3A000000u);
    EXPECT_EQ(f.mem.read_u32(kList + 14 * 4), 0x3B3F8000u);
    f.paf("sceGuFinish");
}

void test_stdio(Fixture& f) {
    f.text(kText, "%s=%05d|%-4x|%lld");
    f.text(kData, "size");
    f.paf("sce_paf_private_snprintf", {kOut, 64, kText, kData, static_cast<uint32_t>(-42), 0xAB, 0xFFFFFFFFu, 0xFFFFFFFFu});
    EXPECT_EQ(f.mem.read_cstr(kOut), std::string("size=-0042|ab  |-1"));
    const uint64_t pi = std::bit_cast<uint64_t>(3.14159);
    f.text(kText, "%.2f %6.1f");
    f.paf("sce_paf_private_sprintf", {kOut, kText, static_cast<uint32_t>(pi), static_cast<uint32_t>(pi >> 32),
                                      static_cast<uint32_t>(pi), static_cast<uint32_t>(pi >> 32)});
    EXPECT_EQ(f.mem.read_cstr(kOut), std::string("3.14    3.1"));
    // A va_list is a pointer to the arguments, with doubles aligned to 8 bytes.
    f.mem.write_u32(kData, 7);
    f.mem.write_u32(kData + 8, static_cast<uint32_t>(pi));
    f.mem.write_u32(kData + 12, static_cast<uint32_t>(pi >> 32));
    f.text(kText, "%d:%.3f");
    EXPECT_EQ(f.paf("sce_paf_private_vsnprintf", {kOut, 6, kText, kData}), 7u);
    EXPECT_EQ(f.mem.read_cstr(kOut), std::string("7:3.1"));
    f.wide(kText, u"%ls/%s/%d");
    f.wide(kData, u"\u3042x");
    f.text(kData + 64, "abc");
    EXPECT_EQ(f.paf("sce_paf_private_swprintf", {kOut, 32, kText, kData, kData + 64, 9}), 8u);
    EXPECT_TRUE(f.read_wide(kOut) == u"\u3042x/abc/9");

    f.text(kText, ",a,,bc");
    f.text(kData, ",");
    EXPECT_EQ(f.paf("sce_paf_private_strtok", {kText, kData}), kText + 1);
    EXPECT_EQ(f.paf("sce_paf_private_strtok", {0, kData}), kText + 4);
    EXPECT_EQ(f.paf("sce_paf_private_strtok", {0, kData}), 0u);

    const uint32_t block = f.paf("_Znwj", {100});
    EXPECT_TRUE(block != 0);
    f.paf("_ZdlPv", {block});
    // A stream that was never opened.
    EXPECT_EQ(f.paf("sce_paf_private_fclose", {0x1234}), 0xFFFFFFFFu);
    EXPECT_EQ(f.paf("sce_paf_private_fread", {kOut, 1, 4, 0x1234}), 0u);
}

void test_ccc(Fixture& f) {
    constexpr uint32_t jis2ucs = 0x08A00000u, ucs2jis = 0x08A20000u;
    // HIRAGANA LETTER A is JIS 0x2422, Shift-JIS 82 A0, U+3042.
    f.mem.write_u16(jis2ucs + 0x2422 * 2, 0x3042);
    f.mem.write_u16(ucs2jis + 0x3042 * 2, 0x2422);
    f.mem.write_u16(jis2ucs + 'A' * 2, 'A');
    f.mem.write_u16(ucs2jis + 'A' * 2, 'A');
    f.call("sceCcc", "sceCccSetTable", {jis2ucs, ucs2jis});
    f.text(kText, "A\xE3\x81\x82");
    EXPECT_EQ(f.call("sceCcc", "sceCccUTF8toSJIS", {kOut, 16, kText}), 2u);
    EXPECT_EQ(f.mem.read_cstr(kOut), std::string("A\x82\xA0"));
    EXPECT_EQ(f.call("sceCcc", "sceCccStrlenSJIS", {kOut}), 2u);
    EXPECT_EQ(f.call("sceCcc", "sceCccSJIStoUTF16", {kData, 16, kOut}), 2u);
    EXPECT_TRUE(f.read_wide(kData) == u"A\u3042");
    EXPECT_EQ(f.call("sceCcc", "sceCccUTF16toUTF8", {kOut, 16, kData}), 2u);
    EXPECT_EQ(f.mem.read_cstr(kOut), f.mem.read_cstr(kText));
    // Outside the BMP: one character, two UTF-16 units. Too small a buffer cuts whole characters.
    f.text(kText, "\xF0\x9F\x98\x80z");
    EXPECT_EQ(f.call("sceCcc", "sceCccUTF8toUTF16", {kData, 16, kText}), 2u);
    EXPECT_EQ(f.mem.read_u16(kData), 0xD83Du);
    EXPECT_EQ(f.mem.read_u16(kData + 2), 0xDE00u);
    EXPECT_EQ(f.call("sceCcc", "sceCccUTF16toUTF8", {kOut, 5, kData}), 1u);
    EXPECT_EQ(f.call("sceCcc", "sceCccStrlenUTF16", {kData}), 2u);
    // Unmapped characters give the caller's alternative.
    EXPECT_EQ(f.call("sceCcc", "sceCccUCStoJIS", {0x1234, 0x3F}), 0x3Fu);
    f.mem.write_u32(kData, kText);
    EXPECT_EQ(f.call("sceCcc", "sceCccDecodeUTF8", {kData}), 0x1F600u);
    EXPECT_EQ(f.mem.read_u32(kData), kText + 4);
}

void test_driver_state(Fixture& f) {
    const char* lcdc = "sceLcdc_driver";
    f.call(lcdc, "sceLcdcInit");
    f.call(lcdc, "sceLcdcGetVsyncFreq");
    EXPECT_TRUE(std::fabs(f.ctx.f[0] - 59.94f) < 0.01f);
    EXPECT_EQ(f.call(lcdc, "sceLcdcSetMode", {1, 720, 480, 0}), 0u);
    EXPECT_EQ(f.call(lcdc, "sceLcdcCheckMode", {1, 724, 480, 0}), 0x80000104u);
    EXPECT_EQ(f.call(lcdc, "sceLcdcSetMode", {99, 480, 272, 0}), 0x80000107u);
    f.call(lcdc, "sceLcdcGetMode", {kOut, kOut + 4, kOut + 8, kOut + 12});
    EXPECT_EQ(f.mem.read_u32(kOut), 1u);
    EXPECT_EQ(f.mem.read_u32(kOut + 4), 720u);

    const char* power = "scePower_driver";
    f.call(power, "scePowerSetTachyonVoltage", {1500, 0xFFFFFFFFu});
    f.call(power, "scePowerSetTachyonVoltage", {0xFFFFFFFFu, 1200});
    f.call(power, "scePowerGetTachyonVoltage", {kOut, kOut + 2});
    EXPECT_EQ(f.mem.read_u16(kOut), 1500u);
    EXPECT_EQ(f.mem.read_u16(kOut + 2), 1200u);
    f.call(power, "scePowerSetExclusiveWlan", {1});
    EXPECT_EQ(f.call(power, "scePowerCheckWlanCondition", {222}), 0u);
    EXPECT_EQ(f.call(power, "scePowerCheckWlanCondition", {266}), 0x802B0300u);

    EXPECT_EQ(f.call("sceRtc_driver", "sceRtcRegisterCallback", {5}), 0u);
    EXPECT_EQ(f.call("sceRtc_driver", "sceRtcRegisterCallback", {6}), 0x80000020u);
    EXPECT_EQ(f.call("sceRtc_driver", "sceRtcUnregisterCallback", {6}), 0x80000025u);
    EXPECT_EQ(f.call("sceRtc_driver", "sceRtcUnregisterCallback", {5}), 0u);
}

void test_ge_queue(Fixture& f) {
    const char* ge = "sceGe_driver";
    f.mem.write_u32(kList, 0x3E000000u);
    for (uint32_t i = 0; i < 16; ++i) f.mem.write_u32(kList + 4 + i * 4, 0x3F000000u | (i + 1));
    f.mem.write_u32(kList + 68, 0x0F000000u);
    f.mem.write_u32(kList + 72, 0x0C000000u);
    EXPECT_EQ(f.call(ge, "sceGeBreak", {0, 0}), 0x80000020u); // nothing is queued
    const uint32_t id = f.call(ge, "sceGeListEnQueue", {kList, kList, 0xFFFFFFFFu, 0});
    EXPECT_EQ(f.call(ge, "sceGeGetListIdList", {kOut, 4, kOut + 16}), 1u);
    EXPECT_EQ(f.mem.read_u32(kOut), id);
    EXPECT_EQ(f.call(ge, "sceGeBreak", {0, 0}), id);
    f.call(ge, "sceGeListUpdateStallAddr", {id, 0});
    EXPECT_TRUE(f.call(ge, "sceGeListSync", {id, 1}) != 0u); // paused, so still pending
    EXPECT_EQ(f.call(ge, "sceGeContinue"), 0u);
    EXPECT_EQ(f.call(ge, "sceGeListSync", {id, 1}), 0u);
    EXPECT_EQ(f.call(ge, "sceGeGetMtx", {10, kOut}), 0u);
    EXPECT_EQ(f.mem.read_u32(kOut + 60), 16u);
    EXPECT_EQ(f.call(ge, "sceGeGetMtx", {12, kOut}), 0x80000102u);
}

void test_firmware_variants(Fixture& f) {
    // One function, the NID of the oldest firmware and one of a later one.
    const auto* first = f.nids.lookup("scePaf", 0xAB7592FFu);
    uint32_t same = 0;
    for (const auto& e : f.nids.entries())
        if (e.library == "scePaf" && e.name == "memcpy" && e.implemented && e.handler == first->handler) ++same;
    EXPECT_TRUE(same > 5);
    // psplibdoc corrected these names. Without a function of the new name they do nothing.
    const auto renamed = [&f](const char* library, uint32_t nid, const char* name) {
        const auto* entry = f.nids.lookup(library, nid);
        EXPECT_TRUE(entry && !entry->implemented);
        if (entry) EXPECT_EQ(entry->name, std::string(name));
    };
    renamed("sceVshBridge", 0x13299AA5u, "vshDveSetOutputMode");
    renamed("sceVshBridge", 0x81706DA7u, "vshChkregGetGmshrHash");
    renamed("sceVshBridge", 0xFCFCAF0Cu, "vshDveSetVBIMode");
    renamed("sceVshBridge", 0xBC766EA0u, "vshUmdManChangeStateMachineThreadPriority");
    for (uint32_t nid : {0x086E934Cu, 0x84B9A4BFu, 0xB6D58D98u})
        renamed("scePaf", nid, "_ZN3paf7PhMicon15ThreadIsRunningEv");
    renamed("sceUmd", 0x76D356F9u, "sceUmd_76D356F9"); // uOFW: not sceUmdRegisterReplaceCallBack
    // With one they share it.
    const auto same_function = [&f](const char* library, uint32_t nid, uint32_t as) {
        const auto *entry = f.nids.lookup(library, nid), *other = f.nids.lookup(library, as);
        EXPECT_TRUE(entry && other && entry->implemented && entry->handler == other->handler);
        if (entry && other) EXPECT_EQ(entry->name, other->name);
    };
    same_function("sceCtrl_driver", 0x1C35D4BEu, 0x3BD76EDEu); // sceCtrlReadBufferPositive2
    same_function("sceCtrl_driver", 0xE0DB61F5u, 0xD4692E77u); // sceCtrlPeekBufferPositive2
    same_function("KDebugForKernel", 0xCD8423A2u, 0xB7251823u); // sceKernelDeci2pReferOperations
    for (uint32_t nid : {0xADAE7610u, 0xCC77F137u, 0xDCD2E7D3u})
        same_function("ModuleMgrForKernel", nid, 0x853A6C16u); // sceKernelLoadModuleForLoadExecVSHDiscEmu
    // Without an implemented source nothing is registered.
    anypsp::nid::NidRegistry reg;
    reg.register_handler("lib", 1, "pending", first->handler, false);
    EXPECT_TRUE(!reg.register_firmware_variants("lib", "pending", "lib", 1, {2, 3}));
    EXPECT_TRUE(reg.lookup("lib", 2) == nullptr);
    reg.name_pending("lib", "found", {1, 9});
    EXPECT_EQ(reg.lookup("lib", 1)->name, std::string("found"));
    EXPECT_TRUE(!reg.lookup("lib", 1)->implemented && reg.lookup("lib", 9) == nullptr);
}

/// The microphone that connects over USB records silence.
void test_usb_microphone(Fixture& f) {
    constexpr uint32_t kBadSamples = 0x80243806u, kBadRate = 0x8024380Au, kSamples = 44032;
    for (const char* library : {"sceUsbMic", "sceUsbMic_driver"}) {
        EXPECT_EQ(f.call(library, "sceUsbMicInputInit", {0, 4, 0}), 0u);
        EXPECT_EQ(f.call(library, "sceUsbMicInput", {100, 44100, kOut}), kBadSamples);
        EXPECT_EQ(f.call(library, "sceUsbMicInput", {0, 44100, kOut}), kBadSamples);
        EXPECT_EQ(f.call(library, "sceUsbMicInputBlocking", {64, 48000, kOut}), kBadRate);
        f.mem.write_u32(kOut, 0x12345678);
        EXPECT_EQ(f.call(library, "sceUsbMicInput", {kSamples, 11025, kOut}), kSamples); // takes four seconds
        EXPECT_EQ(f.mem.read_u32(kOut), 0u);
        EXPECT_EQ(f.call(library, "sceUsbMicPollInputEnd"), 1u);
        EXPECT_TRUE(f.call(library, "sceUsbMicGetInputLength") < kSamples);
        EXPECT_EQ(f.call(library, "sceUsbMicWaitInputEnd"), 0u);
    }
}

void test_custom_firmware(Fixture& f) {
    const char* sctrl = "SystemCtrlForUser";
    f.text(kText, "ms0:/ISO/game.iso");
    f.call(sctrl, "sctrlSESetUmdFile", {kText});
    EXPECT_EQ(f.mem.read_cstr(f.call(sctrl, "sctrlSEGetUmdFile")), std::string("ms0:/ISO/game.iso"));
    f.call("KUBridge", "kuKernelGetUmdFile", {kOut, 5});
    EXPECT_EQ(f.mem.read_cstr(kOut), std::string("ms0:"));
    EXPECT_EQ(f.call(sctrl, "sctrlHENSetStartModuleHandler", {0x08804000}), 0u);
    EXPECT_EQ(f.call(sctrl, "sctrlHENSetStartModuleHandler", {0}), 0x08804000u);
    const uint32_t apitype = f.call("KUBridge", "kuKernelInitApitype");
    EXPECT_EQ(f.call(sctrl, "sctrlKernelSetInitApitype", {0x123}), apitype);
    EXPECT_EQ(f.call("KUBridge", "kuKernelBootFrom"), 0x20u);
    f.call(sctrl, "sctrlKernelSetInitApitype", {apitype});

    // Threads and modules by name.
    constexpr uint32_t kFailed = 0xFFFFFFFFu, kNotLoaded = 0xFFFFFFFEu, kEntry = 0x08804000u;
    f.text(kText, "helper");
    EXPECT_EQ(f.call(sctrl, "sctrlGetThreadUIDByName", {kText}), kFailed);
    const uint32_t thread = f.call("ThreadManForUser", "sceKernelCreateThread", {kText, kEntry, 32, 0x1000, 0, 0});
    EXPECT_EQ(f.call(sctrl, "sctrlGetThreadUIDByName", {kText}), thread);
    EXPECT_EQ(f.call("ThreadManForUser", "sceKernelDeleteThread", {thread}), 0u);
    EXPECT_EQ(f.call(sctrl, "sctrlGetThreadUIDByName", {0}), kFailed);
    EXPECT_EQ(f.call("ThreadManForKernel", "sceKernelIsUserModeThread"), 1u);
    anypsp::prx::ProgramInfo program;
    program.name = "helper";
    program.version = 0x0102;
    program.gp = 0x08812340;
    program.text_size = 0x500;
    program.segments = {{kEntry, 0x800}};
    anypsp::prx::reset_modules(&f.ctx, kEntry, program);
    EXPECT_EQ(f.call("KUBridge", "kuKernelFindModuleByName", {kText, kOut}), 0u);
    EXPECT_EQ(f.mem.read_u32(kOut + 0x04), 0x01020000u);
    EXPECT_EQ(f.mem.read_cstr(kOut + 0x08), std::string("helper"));
    EXPECT_EQ(f.mem.read_u32(kOut + 0x60), kEntry);
    EXPECT_EQ(f.mem.read_u32(kOut + 0x64), 0x08812340u);
    EXPECT_EQ(f.mem.read_u32(kOut + 0x6C), 0x500u);
    EXPECT_EQ(f.mem.read_u32(kOut + 0x78), 1u);
    EXPECT_EQ(f.mem.read_u32(kOut + 0x7C), kEntry);
    EXPECT_EQ(f.mem.read_u32(kOut + 0x8C), 0x800u);
    EXPECT_EQ(f.call("KUBridge", "kuKernelFindModuleByName", {kText, 0}), kFailed);
    f.text(kText, "other");
    EXPECT_EQ(f.call("KUBridge", "kuKernelFindModuleByName", {kText, kOut}), kNotLoaded);
    anypsp::prx::reset_modules(&f.ctx, 0, {});

    f.text(kText, " -0x1Fz");
    EXPECT_EQ(f.call("SysclibForUser", "ownstrtol", {kText, kOut, 16}), static_cast<uint32_t>(-0x1F));
    EXPECT_EQ(f.mem.read_u32(kOut), kText + 6);

    f.call("KUBridge", "kuKernelPokew", {kOut, 0x12345678});
    EXPECT_EQ(f.call("KUBridge", "kuKernelPeekw", {kOut}), 0x12345678u);
    EXPECT_EQ(f.call("KUBridge", "kuKernelPeekw", {0xBC100000u}), 0u); // hardware register

    // "abcabcabcabcX": 3 literals, a 9 byte overlapping match, 1 literal.
    const uint8_t lz4[] = {0x35, 'a', 'b', 'c', 3, 0, 0x10, 'X'};
    f.mem.write_block(kData, lz4, sizeof(lz4));
    EXPECT_EQ(f.call(sctrl, "LZ4_decompress_fast", {kData, kOut, 13}), 8u);
    f.mem.write_u8(kOut + 13, 0);
    EXPECT_EQ(f.mem.read_cstr(kOut), std::string("abcabcabcabcX"));
    EXPECT_EQ(f.call(sctrl, "LZ4_decompress_fast", {kData, kOut, 5}), 0xFFFFFFFFu);

    const char* libc = "SysclibForUser";
    const uint32_t block = f.call(libc, "user_memalign", {256, 1000});
    EXPECT_TRUE(block != 0 && (block & 255u) == 0);
    f.call(libc, "memset", {block, 0x5A, 1000});
    EXPECT_EQ(f.mem.read_u8(block + 999), 0x5Au);
    f.call(libc, "oe_free", {block});
    // Freed partition memory is merged and handed out again.
    const char* sysmem = "SysMemUserForUser";
    f.text(kText, "block");
    const uint32_t before = f.call(sysmem, "sceKernelTotalFreeMemSize");
    uint32_t ids[3];
    for (auto& id : ids) id = f.call(sysmem, "sceKernelAllocPartitionMemory", {2, kText, 0, 0x1000, 0});
    const uint32_t first = f.call(sysmem, "sceKernelGetBlockHeadAddr", {ids[0]});
    f.call(sysmem, "sceKernelFreePartitionMemory", {ids[0]});
    f.call(sysmem, "sceKernelFreePartitionMemory", {ids[1]});
    ids[0] = f.call(sysmem, "sceKernelAllocPartitionMemory", {2, kText, 0, 0x2000, 0});
    EXPECT_EQ(f.call(sysmem, "sceKernelGetBlockHeadAddr", {ids[0]}), first);
    f.call(sysmem, "sceKernelFreePartitionMemory", {ids[2]});
    f.call(sysmem, "sceKernelFreePartitionMemory", {ids[0]});
    EXPECT_EQ(f.call(sysmem, "sceKernelTotalFreeMemSize"), before);

    f.text(kText, " -17x");
    EXPECT_EQ(f.call(libc, "atob", {kText, kOut}), static_cast<uint32_t>(-17));
    EXPECT_EQ(f.mem.read_u32(kOut), static_cast<uint32_t>(-17));

    EXPECT_EQ(f.call("sceNet", "sceNetHtonl", {0x11223344}), 0x44332211u);
    EXPECT_EQ(f.call("sceNet", "sceNetHtons", {0xFFFF1122}), 0x2211u);
    const auto* missing = f.nids.lookup("sceBase64", 0x43543731u);
    EXPECT_TRUE(missing && !missing->implemented);
}

} // namespace

void run_paf_library_tests() {
    Fixture f;
    test_gu(f);
    test_gum(f);
    test_stdio(f);
    test_ccc(f);
    test_driver_state(f);
    test_ge_queue(f);
    test_firmware_variants(f);
    test_usb_microphone(f);
    test_custom_firmware(f);
}
