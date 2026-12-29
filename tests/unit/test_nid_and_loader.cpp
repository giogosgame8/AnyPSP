#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "loader/elf_loader.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

void put_u16(std::vector<uint8_t>& buf, size_t off, uint16_t v) {
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void put_u32(std::vector<uint8_t>& buf, size_t off, uint32_t v) {
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

std::vector<uint8_t> build_synthetic_elf() {
    // Layout:
    //   0x000: Elf32_Ehdr (52 bytes)
    //   0x040: Elf32_Phdr (32 bytes) -> loads file [0x100..0x200] to vaddr 0x08900000
    //   0x080: 2 Elf32_Shdr (80 bytes): null, .rodata.sceModuleInfo (at file 0x100, size 52)
    //   0x0D0: shstrtab ("\0.rodata.sceModuleInfo\0")
    //   0x100 (vaddr 0x08900000): SceModuleInfo (52 bytes)
    //   0x140 (vaddr 0x08900040): stub entry (20 bytes)
    //   0x160 (vaddr 0x08900060): lib name "IoFileMgrForUser\0"
    //   0x180 (vaddr 0x08900080): NID table [compute_nid("sceIoWrite")]
    //   0x190 (vaddr 0x08900090): stub code (jr $ra; nop)
    std::vector<uint8_t> img(0x200, 0);
    // Magic + ELF32 LE
    img[0] = 0x7F; img[1] = 'E'; img[2] = 'L'; img[3] = 'F';
    img[4] = 1; img[5] = 1; img[6] = 1;
    put_u16(img, 16, 2);           // ET_EXEC
    put_u16(img, 18, 8);           // EM_MIPS
    put_u32(img, 20, 1);           // EV_CURRENT
    put_u32(img, 24, 0x08900090u); // entry
    put_u32(img, 28, 0x40);        // phoff
    put_u32(img, 32, 0x80);        // shoff
    put_u16(img, 40, 52);          // ehsize
    put_u16(img, 42, 32);          // phentsize
    put_u16(img, 44, 1);           // phnum
    put_u16(img, 46, 40);          // shentsize
    put_u16(img, 48, 3);           // shnum (null, sceModuleInfo, shstrtab)
    put_u16(img, 50, 2);           // shstrndx

    // Phdr
    put_u32(img, 0x40 + 0, 1);            // PT_LOAD
    put_u32(img, 0x40 + 4, 0x100);        // offset
    put_u32(img, 0x40 + 8, 0x08900000u);  // vaddr
    put_u32(img, 0x40 + 12, 0x08900000u); // paddr
    put_u32(img, 0x40 + 16, 0x100);       // filesz
    put_u32(img, 0x40 + 20, 0x100);       // memsz
    put_u32(img, 0x40 + 24, 5);           // PF_R | PF_X

    // Shdr[1]: .rodata.sceModuleInfo
    put_u32(img, 0x80 + 40 + 0, 1);     // sh_name -> ".rodata.sceModuleInfo"
    put_u32(img, 0x80 + 40 + 4, 1);     // SHT_PROGBITS
    put_u32(img, 0x80 + 40 + 12, 0x08900000u);
    put_u32(img, 0x80 + 40 + 16, 0x100);
    put_u32(img, 0x80 + 40 + 20, 52);

    // Shdr[2]: .shstrtab
    const char shstr[] = "\0.rodata.sceModuleInfo\0.shstrtab\0";
    std::memcpy(img.data() + 0xF8 - 0x00, shstr, 1); // ignore
    std::vector<uint8_t> final_img(0x280, 0);
    std::memcpy(final_img.data(), img.data(), img.size());
    std::memcpy(final_img.data() + 0x200, shstr, sizeof(shstr));

    put_u32(final_img, 0x80 + 80 + 0, 23);
    put_u32(final_img, 0x80 + 80 + 4, 3); // SHT_STRTAB
    put_u32(final_img, 0x80 + 80 + 16, 0x200);
    put_u32(final_img, 0x80 + 80 + 20, static_cast<uint32_t>(sizeof(shstr)));

    // sceModuleInfo at 0x100
    put_u16(final_img, 0x100 + 0, 0);
    put_u16(final_img, 0x100 + 2, 0x0101);
    std::memcpy(final_img.data() + 0x104, "AnyPSPTest", 10);
    put_u32(final_img, 0x100 + 44, 0x08900040u); // stub_top
    put_u32(final_img, 0x100 + 48, 0x08900054u); // stub_end

    // Import stub header at 0x140
    put_u32(final_img, 0x140 + 0, 0x08900060u); // name ptr
    final_img[0x140 + 8] = 5;                   // ent_len (5 words = 20 bytes)
    final_img[0x140 + 9] = 0;                   // var_count
    put_u16(final_img, 0x140 + 10, 1);          // func_count
    put_u32(final_img, 0x140 + 12, 0x08900080u); // nid table
    put_u32(final_img, 0x140 + 16, 0x08900090u); // stub table

    const char lib[] = "IoFileMgrForUser";
    std::memcpy(final_img.data() + 0x160, lib, sizeof(lib));

    const uint32_t write_nid = anypsp::nid::compute_nid("sceIoWrite");
    put_u32(final_img, 0x180, write_nid);
    put_u32(final_img, 0x190, 0x03E00008u); // jr $ra
    put_u32(final_img, 0x194, 0x00000000u); // nop

    return final_img;
}

} // namespace

void call_trace_tests() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("anypsp-calls-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    anypsp::GuestMemory mem;
    mem.write_block(0x08900000u, "host0:/a.txt", 13);
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    ctx.r[4] = 0x08900000u;
    ctx.r[5] = 0x1Au;
    ctx.r[31] = 0x08804010u;
    anypsp::nid::NidRegistry reg;
    reg.register_handler("Test", 1u, "first", [](anypsp::CpuContext* c) { c->r[2] = 0x80010002u; });
    reg.register_handler("Test", 2u, "second", [](anypsp::CpuContext* c) { c->r[2] = c->r[5]; });
    reg.register_handler("Test", 3u, "missing", nullptr, false);
    EXPECT_TRUE(reg.trace_calls(path.string().c_str()));
    EXPECT_TRUE(reg.lookup("Test", 3u)->handler == nullptr);
    reg.lookup("Test", 1u)->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x80010002u);
    reg.lookup("Test", 2u)->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x1Au);
    EXPECT_TRUE(!anypsp::nid::NidRegistry().trace_calls(nullptr)); // closes the file
    std::ifstream in(path);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    EXPECT_TRUE(text.find("08804010 first(8900000 \"host0:/a.txt\", 1A, ") != std::string::npos);
    EXPECT_TRUE(text.find(") = 80010002\n") != std::string::npos);
    EXPECT_TRUE(text.ends_with(") = 1A"));
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

void run_nid_and_loader_tests() {
    call_trace_tests();
    // Known PSP NID: sha1("sceIoWrite")[0..4] LE
    const uint32_t write_nid = anypsp::nid::compute_nid("sceIoWrite");
    EXPECT_EQ(write_nid, 0x42EC03ACu);

    const auto d = anypsp::nid::sha1("abc");
    EXPECT_EQ(d[0], 0xA9);
    EXPECT_EQ(d[1], 0x99);
    EXPECT_EQ(d[2], 0x3E);
    EXPECT_EQ(d[3], 0x36);

    anypsp::nid::NidRegistry reg;
    reg.register_by_name("IoFileMgrForUser", "sceIoWrite", nullptr, true);
    EXPECT_TRUE(reg.lookup("IoFileMgrForUser", write_nid) != nullptr);
    EXPECT_TRUE(reg.lookup("IoFileMgrForUser", 0xDEADBEEFu) == nullptr);

    const auto stub = anypsp::nid::generate_stub_source("sceDemo", 0x12345678u, "sceDemoFn");
    EXPECT_TRUE(stub.find("report_missing_nid") != std::string::npos);

    const auto elf_bytes = build_synthetic_elf();
    const auto elf = anypsp::loader::load_elf_from_memory(elf_bytes);
    EXPECT_EQ(elf.machine, anypsp::loader::EM_MIPS);
    EXPECT_EQ(elf.segments.size(), static_cast<size_t>(1));
    EXPECT_TRUE(elf.module_info.valid);
    EXPECT_EQ(elf.module_info.name, std::string("AnyPSPTest"));
    EXPECT_EQ(elf.imports.size(), static_cast<size_t>(1));
    EXPECT_EQ(elf.imports[0].library, std::string("IoFileMgrForUser"));
    EXPECT_EQ(elf.imports[0].nid, write_nid);
}
