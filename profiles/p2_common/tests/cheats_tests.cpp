#include "p2_cheats.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
using p2_psp::CheatEngine;
using p2_psp::CheatProfile;

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

void test_p2is_builtins() {
    psprecomp::GuestMemory mem(64u * 1024u * 1024u);
    CheatEngine engine;
    engine.configure({}, {}, "ULUS-10584", 0x08BD5BC0u);
    require(engine.profile() == CheatProfile::InnocentSin, "detect Innocent Sin profile");

    // Seed character slots 0 & 1 (0x08E3CA6C, stride 84): slot 0 active, slot 1 inactive.
    mem.store32(0x08E3CA6Cu, 17u);
    mem.store16(0x08E3CA6Cu + 16u, 120u);
    mem.store16(0x08E3CA6Cu + 18u, 450u);
    mem.store16(0x08E3CA6Cu + 20u, 15u);
    mem.store16(0x08E3CA6Cu + 22u, 220u);
    mem.store32(0x08E3CA6Cu + 84u, 0u);
    mem.store16(0x08E3CA6Cu + 84u + 16u, 50u);
    mem.store16(0x08E3CA6Cu + 84u + 18u, 300u);

    mem.store32(0x08E36BF4u, 0x00001234u); // encounter gauge
    mem.store32(0x08E3AC2Cu, 500u);        // money
    mem.store8(0x08E3AC35u, 3u);           // owned item
    mem.store8(0x08E3AC36u, 0u);           // unowned item
    mem.store32(0x08E69810u, 1000u);       // battle EXP batch

    engine.builtins().inf_hp = true;
    engine.builtins().inf_sp = true;
    engine.builtins().no_encounters = true;
    engine.builtins().quick_exp = true;
    engine.builtins().max_money = true;
    engine.builtins().inf_held_items = true;
    engine.builtins().max_consumables = true;

    engine.apply(mem);
    require(mem.load16(0x08E3CA6Cu + 16u) == 450u, "IS Inf HP refills active slot to MaxHP");
    require(mem.load16(0x08E3CA6Cu + 20u) == 220u, "IS Inf SP refills active slot to MaxSP");
    require(mem.load16(0x08E3CA6Cu + 84u + 16u) == 50u, "IS Inf HP skips inactive slot");
    require(mem.load32(0x08E36BF4u) == 0u, "IS No Encounters resets encounter gauge");
    require(mem.load32(0x08E3AC2Cu) == 99999999u, "IS Max Money sets 99,999,999 Yen");
    require(mem.load8(0x08E3AC35u) == 99u, "IS Inf Held Items tops up owned slot");
    require(mem.load8(0x08E3AC36u) == 0u, "IS Inf Held Items leaves unowned slot untouched");
    require(mem.load8(0x08E3ACA8u) == 99u, "IS Max Consumables fills consumable range");
    require(mem.load32(0x08E69810u) == 8000u, "IS Quick EXP applies 8x multiplier once");

    // Subsequent frames on the same non-zero EXP pool must not re-multiply endlessly.
    engine.apply(mem);
    require(mem.load32(0x08E69810u) == 8000u, "IS Quick EXP stays idempotent within same battle reward");
}

void test_p2ep_builtins() {
    psprecomp::GuestMemory mem(64u * 1024u * 1024u);
    CheatEngine engine;
    engine.configure({}, {}, "NPJH-50581", 0x08C76800u);
    require(engine.profile() == CheatProfile::EternalPunishment, "detect Eternal Punishment profile");

    mem.store32(0x08EE9368u, 17u);
    mem.store16(0x08EE9368u + 16u, 80u);
    mem.store16(0x08EE9368u + 18u, 520u);
    mem.store16(0x08EE9368u + 20u, 12u);
    mem.store16(0x08EE9368u + 22u, 240u);

    mem.store16(0x08F1BA78u + 16u, 50u);
    mem.store16(0x08F1BA78u + 18u, 520u);
    mem.store16(0x08F1BA78u + 20u, 10u);
    mem.store16(0x08F1BA78u + 22u, 240u);

    mem.store32(0x08EE22A4u, 0x00008000u);
    mem.store32(0x08EE7448u, 42u);
    mem.store32(0x08F1CD8Cu, 2500u);

    engine.builtins().inf_hp = true;
    engine.builtins().inf_sp = true;
    engine.builtins().no_encounters = true;
    engine.builtins().quick_exp = true;
    engine.builtins().max_money = true;
    engine.builtins().max_consumables = true;

    engine.apply(mem);
    require(mem.load16(0x08EE9368u + 16u) == 520u, "EP menu Inf HP restores HP");
    require(mem.load16(0x08EE9368u + 20u) == 240u, "EP menu Inf SP restores SP");
    require(mem.load16(0x08F1BA78u + 16u) == 520u, "EP battle Inf HP restores HP");
    require(mem.load16(0x08F1BA78u + 20u) == 240u, "EP battle Inf SP restores SP");
    require(mem.load32(0x08EE22A4u) == 0u, "EP No Encounters zeroes encounter gauge");
    require(mem.load32(0x08EE7448u) == 99999999u, "EP Max Money sets Yen");
    require(mem.load32(0x08F1CD8Cu) == 20000u, "EP Quick EXP multiplies reward by 8");
    require(mem.load16(0x08EE77D6u) == 999u, "EP Max Cards sets Tarot cards to 999");
    require(mem.load8(0x08EE7844u) == 99u, "EP Max Cards sets Skill cards to 99");
}

void test_cwcheat_parser_opcodes_and_discovery() {
    psprecomp::GuestMemory mem(64u * 1024u * 1024u);
    const std::string ini =
        "\xEF\xBB\xBF"
        "_S ULUS-10584\n"
        "_G Persona 2: Innocent Sin\n"
        "_C1 Serial And Conditional\n"
        "_L 0xD063B000 0x00000001\n"
        "_L 0x2063B004 0x11223344\n"
        "_L 0x8063B010 0x00030001\n"
        "_L 0x00000010 0x00000005\n"
        "_L 0x6063B020 0x0000BEEF\n"
        "_L 0x00010001 0x00000004\n"
        "_C0 Mixed Asm And Data\n"
        "_L 0x20060658 0x24420000\n"
        "_L 0x0063B030 0x0000007F\n"
        "_S NPJH-50581\n"
        "_C1 Wrong Disc Cheat\n"
        "_L 0x2063B040 0xDEADBEEF\n";

    const auto root = fs::temp_directory_path() /
        ("p2-cheat-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "cheats");
    {
        std::ofstream out(root / "cheats" / "ULUS-10584.ini", std::ios::binary);
        out.write(ini.data(), static_cast<std::streamsize>(ini.size()));
    }

    CheatEngine engine;
    engine.configure(root, {}, "ULUS-10584", 0x08BD5BC0u);
    const auto &cws = engine.cwcheats();
    require(cws.size() == 2u, "only load entries matching ULUS-10584");
    require(cws[0].enabled && !cws[0].has_code_patch, "first CWCheat enabled without code-patch flag");
    require(!cws[1].enabled && cws[1].has_code_patch, "second CWCheat flags read-only .text patch");

    // Set pointer target and false conditional first:
    mem.store32(0x08E3B020u, 0x08E3B100u);
    mem.store16(0x08E3B000u, 0u);
    engine.apply(mem);
    require(mem.load32(0x08E3B004u) == 0u, "conditional 0xD skips write when condition false");
    require(mem.load8(0x08E3B010u) == 0x10u && mem.load8(0x08E3B011u) == 0x15u && mem.load8(0x08E3B012u) == 0x1Au,
        "0x8 compressed 8-bit serial write fills with increment");
    require(mem.load16(0x08E3B104u) == 0xBEEFu, "0x6 pointer write dereferences and applies offset");
    require(mem.load32(0x08E3B040u) == 0u, "other-disc cheat does not execute");

    // Satisfy conditional and enable the mixed ASM+Data cheat; .text must stay untouched while RAM updates.
    mem.store16(0x08E3B000u, 1u);
    require(engine.set_cwcheat_enabled("Mixed Asm And Data", true), "toggle imported CWCheat by name");
    engine.apply(mem);
    require(mem.load32(0x08E3B004u) == 0x11223344u, "conditional 0xD executes write when condition true");
    require(mem.load32(0x08860658u) == 0u, "AOT host skips CWCheat writes targeting .text below data_segment_start");
    require(mem.load8(0x08E3B030u) == 0x7Fu, "data write in mixed CWCheat still executes");

    fs::remove_all(root);
}

} // namespace

int main() {
    try {
        test_p2is_builtins();
        test_p2ep_builtins();
        test_cwcheat_parser_opcodes_and_discovery();
    } catch (const std::exception &e) {
        std::cerr << "cheats_tests failed: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
