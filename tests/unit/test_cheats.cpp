#include "runtime/cheats.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <memory>
#include <string>
#include <vector>

namespace {

using anypsp::Cheats;

constexpr uint32_t kBase = 0x08800000u;

struct Memory {
    std::unique_ptr<anypsp::GuestMemory> guest = std::make_unique<anypsp::GuestMemory>();
    size_t changes = 0;
    void run(const std::string& lines, uint32_t buttons = 0) {
        std::string text = "_C1 test\n";
        for (size_t at = 0; at < lines.size();) {
            const size_t end = std::min(lines.find('|', at), lines.size());
            text += "_L " + lines.substr(at, end - at) + "\n";
            at = end + 1;
        }
        const Cheats cheats(text);
        EXPECT_TRUE(cheats.all().size() == 1 && cheats.all()[0].problem.empty());
        changes = 0;
        cheats.run(*guest, buttons, [&](uint32_t, uint32_t) { ++changes; });
    }
    uint32_t word(uint32_t at) const { return guest->read_u32(kBase + at); }
    void set(uint32_t at, uint32_t value) { guest->write_u32(kBase + at, value); }
};

void check_codes() {
    Memory m;
    m.run("0x20001000 0x11223344|0x00001000 0x000000AA|0x10001002 0x0000BBCC");
    EXPECT_EQ(m.word(0x1000), 0xBBCC33AAu);
    EXPECT_EQ(m.changes, size_t{3});
    m.run("0x20001000 0xBBCC33AA");
    EXPECT_EQ(m.changes, size_t{0});

    m.set(0x1000, 0x00FF00FFu);
    m.run("0x30100002 0x00001000"); // the sum stays in its byte
    EXPECT_EQ(m.word(0x1000), 0x00FF0001u);
    m.run("0x30200002 0x00001000|0x30300001 0x00001002|0x30500000 0x00001004|0x00010000 0x00000000|0x30600000 0x00001008|1 0");
    EXPECT_EQ(m.word(0x1000), 0x010000FFu);
    EXPECT_EQ(m.word(0x1004), 0x00010000u);
    EXPECT_EQ(m.word(0x1008), 0xFFFFFFFFu);

    m.run("0x40002000 0x00030002|0x00000005 0x00000001"); // three words, one apart
    EXPECT_TRUE(m.word(0x2000) == 5 && m.word(0x2004) == 0 && m.word(0x2008) == 6 && m.word(0x2010) == 7 && m.word(0x2018) == 0);
    m.run("0x80002100 0x00030002|0x00000005 0x00000001|0x80002200 0x00020001|0x10001234 0x00000001");
    EXPECT_EQ(m.word(0x2100), 0x00060005u);
    EXPECT_EQ(m.word(0x2200), 0x12351234u);
    m.run("0x50002200 0x00000003|0x00002300 0x00000000");
    EXPECT_EQ(m.word(0x2300), 0x00351234u);
    m.run("0x70002300 0x00000003|0x70002302 0x0003000F|0x70002300 0x00050001");
    EXPECT_EQ(m.word(0x2300), 0x00051236u);
}

void check_pointers() {
    Memory m;
    m.set(0x3000, kBase + 0x3100);
    m.run("0x60003000 0x00000063|0x00020001 0x00000010");
    EXPECT_EQ(m.word(0x3110), 0x63u);
    m.run("0x60003000 0x00000064|0x00040001 0x00000002"); // half a word before it
    EXPECT_EQ(m.word(0x30FC), 0x00640000u);
    m.set(0x3140, kBase + 0x3200);
    m.set(0x31FC, kBase + 0x3300);
    m.run("0x60003000 0x000003E7|0x00020002 0x00000010|0x20000040 0x00000000"); // the example of the description
    EXPECT_EQ(m.word(0x3210), 999u);
    m.run("0x60003000 0x000003E7|0x00020002 0x00000010|0x20000040 0x30000004");
    EXPECT_EQ(m.word(0x3310), 999u);
    m.set(0x3000, 0); // before the game has set it
    m.run("0x60003000 0x000003E7|0x00020002 0x00000010|0x20000040 0x00000000");
    EXPECT_EQ(m.changes, size_t{0});
}

void check_conditions() {
    Memory m;
    m.set(0x4000, 0x00050010u);
    const auto runs = [&](const std::string& condition, uint32_t buttons = 0) {
        m.set(0x4100, 0);
        m.set(0x4104, 0);
        m.run(condition + "|0x20004100 0x1|0x20004104 0x1", buttons);
        return m.word(0x4100) * 10 + m.word(0x4104);
    };
    EXPECT_EQ(runs("0xD0004000 0x00000010"), 11u);
    EXPECT_EQ(runs("0xD0004000 0x00000011"), 1u);
    EXPECT_EQ(runs("0xD0004000 0x00100011"), 11u);
    EXPECT_EQ(runs("0xD0004002 0x00200005"), 1u);
    EXPECT_EQ(runs("0xD0004002 0x00300004"), 11u);
    EXPECT_EQ(runs("0xD0004002 0x20200006"), 11u);
    EXPECT_EQ(runs("0xD0000000 0x10000300", 0x300), 11u);
    EXPECT_EQ(runs("0xD0000000 0x10000300", 0x100), 1u);
    EXPECT_EQ(runs("0xD0000001 0x10000300", 0x100), 0u);
    EXPECT_EQ(runs("0xD0000000 0x30000300", 0x100), 11u);
    EXPECT_EQ(runs("0xD0004000 0x70004002|0x00000002 0x00000001"), 11u); // 16 is more than 5
    EXPECT_EQ(runs("0xD0004000 0x60004002|0x00000002 0x00000001"), 0u);
    EXPECT_EQ(runs("0xE0010011 0x00004000"), 1u);
    EXPECT_EQ(runs("0xE1020010 0x00004000"), 11u);
    EXPECT_EQ(runs("0xE1020011 0x00004000"), 0u);
    EXPECT_EQ(runs("0xC0004000 0x00050010"), 11u);
    EXPECT_EQ(runs("0xC0004000 0x00050011"), 0u);
}

void check_text() {
    const std::string text = "\xEF\xBB\xBF_S ULES-00151\r\n_G A game\r\n# a remark\r\n_C0 Much money\r\n_L 0x20000010 0x000F423F\r\n"
                             "_C1 New kind\n_L 0xF0000000 0x0\n_C1 Half\n_L 0x40000000 0x00010001\n_C1 Words\n_L money\n_C1 Empty\n"
                             "_S ULES-00152\n_C1 Other game\n_L 0x20000020 0x1\n";
    const Cheats cheats(text);
    EXPECT_EQ(cheats.all().size(), size_t{5});
    if (cheats.all().size() != 5) return;
    EXPECT_EQ(cheats.all()[0].name, std::string("Much money"));
    EXPECT_TRUE(!cheats.all()[0].on && cheats.all()[0].problem.empty() && !cheats.any_on());
    for (size_t i = 1; i < 5; ++i) EXPECT_TRUE(cheats.all()[i].on && !cheats.all()[i].problem.empty());

    const std::string changed = anypsp::with_cheat(text, cheats.all()[0], true);
    EXPECT_TRUE(Cheats(changed).any_on() && changed.size() == text.size());
    EXPECT_EQ(anypsp::with_cheat(changed, cheats.all()[0], false), text);

    const std::string other = anypsp::cheats_for_game(text, "ULES00152");
    EXPECT_TRUE(Cheats(other).all().size() == 1 && Cheats(other).all()[0].name == "Other game");
    EXPECT_EQ(Cheats(anypsp::cheats_for_game(text, "ules-00151")).all().size(), size_t{5});
    EXPECT_TRUE(anypsp::cheats_for_game(text, "ULES00153").empty() && anypsp::cheats_for_game(text, "").empty());

    // Nothing outside of the program's memory
    Memory m;
    m.run("0x2FFFFFF0 0x1|0x4FFFFFF0 0xFFFFFFFF|1 1|0x50000000 0xFFFFFFFF|0x0FFFFFFF 0");
    EXPECT_EQ(m.changes, size_t{0});
}

} // namespace

void run_cheat_tests() {
    check_codes();
    check_pointers();
    check_conditions();
    check_text();
}
