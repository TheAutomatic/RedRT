#include "test_framework.h"

#include "common/process_guard.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace rdna4;

namespace {

ProfileMatchRule MakeRemixRule() {
    ProfileMatchRule rule;
    rule.profile_id = "mc-rtx-remix-a00da12a";
    rule.match_processes = {"javaw.exe"};
    rule.match_module = "d3d9.dll";
    rule.match_module_fingerprints = {"DXVK_Remix", "remix-main+a00da12a"};
    rule.require_all_fingerprints = false;
    rule.require_no_anticheat = true;
    return rule;
}

}  // namespace

RDNA4_TEST(ProcessGuard_MatchesVerifiedRemixBuild) {
    ProcessSnapshot snap;
    snap.process_name = "JAVAW.EXE";
    snap.process_path = "C:\\Program Files\\Java\\bin\\JAVAW.EXE";
    snap.loaded_modules = {
        {"kernel32.dll", "C:\\Windows\\System32\\kernel32.dll", "Microsoft Windows"},
        {"D3D9.DLL", "C:\\mc\\.trex\\d3d9.dll", "NVIDIA RTX Remix DXVK_Remix remix-main+a00da12a"},
    };

    const auto decision = EvaluateProcessGuard(snap, {MakeRemixRule()});
    EXPECT_EQ(decision.status, GuardStatus::kProfileMatched);
    EXPECT_EQ(decision.matched_profile_id, std::string("mc-rtx-remix-a00da12a"));
}

RDNA4_TEST(ProcessGuard_RejectsGenericD3D9WithoutRemixFingerprint) {
    ProcessSnapshot snap;
    snap.process_name = "javaw.exe";
    snap.loaded_modules = {
        {"d3d9.dll", "C:\\Windows\\System32\\d3d9.dll", "Microsoft Direct3D 9 Runtime"},
    };

    const auto decision = EvaluateProcessGuard(snap, {MakeRemixRule()});
    EXPECT_EQ(decision.status, GuardStatus::kAllowedPassthrough);
    EXPECT_TRUE(decision.matched_profile_id.empty());
}

RDNA4_TEST(ProcessGuard_RejectsUnmatchedProcess) {
    ProcessSnapshot snap;
    snap.process_name = "notepad.exe";
    snap.loaded_modules = {
        {"d3d9.dll", "C:\\fake\\d3d9.dll", "DXVK_Remix"},
    };

    const auto decision = EvaluateProcessGuard(snap, {MakeRemixRule()});
    EXPECT_EQ(decision.status, GuardStatus::kAllowedPassthrough);
}

RDNA4_TEST(ProcessGuard_MatchesMultiSignalVkEngineAndBridgeModule) {
    ProfileMatchRule universal;
    universal.profile_id = "rtx-remix-universal-wave32-sparse";
    universal.match_processes = {"*"};
    universal.match_vk_engines = {"DXVK_Remix", "dxvk-remix"};
    universal.match_any_modules = {"remixbridge.dll", "NvRemixBridge.exe"};
    universal.match_module = "d3d9.dll";
    universal.match_module_fingerprints = {"DXVK_Remix", "dxvk-remix"};

    // 1. Custom Remix build with stripped d3d9.dll PE version info matches via VkApplicationInfo.pEngineName.
    {
        ProcessSnapshot snap;
        snap.process_name = "hl2_mod.exe";
        snap.vk_engine_name = "DXVK_Remix";
        snap.loaded_modules = {{"d3d9.dll", "C:\\game\\d3d9.dll", ""}};
        const auto d = EvaluateProcessGuard(snap, {universal});
        EXPECT_EQ(d.status, GuardStatus::kProfileMatched);
        EXPECT_EQ(d.matched_profile_id, universal.profile_id);
    }

    // 2. Remix bridge host / DLL matches without PE VersionInfo.
    {
        ProcessSnapshot snap;
        snap.process_name = "javaw.exe";
        snap.loaded_modules = {{"remixbridge.dll", "C:\\mc\\remix-sdk\\remixbridge.dll", ""}};
        const auto d = EvaluateProcessGuard(snap, {universal});
        EXPECT_EQ(d.status, GuardStatus::kProfileMatched);
    }
    {
        ProcessSnapshot snap;
        snap.process_name = "NvRemixBridge.exe";
        const auto d = EvaluateProcessGuard(snap, {universal});
        EXPECT_EQ(d.status, GuardStatus::kProfileMatched);
    }

    // 3. Regular DXVK and native Vulkan engines remain safe passthrough.
    {
        ProcessSnapshot snap;
        snap.process_name = "game.exe";
        snap.vk_engine_name = "DXVK";
        snap.loaded_modules = {{"d3d9.dll", "C:\\game\\d3d9.dll", "DXVK 2.4"}};
        const auto d = EvaluateProcessGuard(snap, {universal});
        EXPECT_EQ(d.status, GuardStatus::kAllowedPassthrough);
    }
    {
        ProcessSnapshot snap;
        snap.process_name = "DOOMTheDarkAges.exe";
        snap.vk_engine_name = "idTech";
        const auto d = EvaluateProcessGuard(snap, {universal});
        EXPECT_EQ(d.status, GuardStatus::kAllowedPassthrough);
    }
}

RDNA4_TEST(ProcessGuard_ResolvesLinuxWineProtonProcessName) {
    // 1. Native Linux binary stays unchanged even if cmdline arguments reference a .exe.
    {
        static constexpr char kCmd[] = "/usr/bin/vkcube\0--dump\0foo.exe\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("/usr/bin/vkcube", cmdline), std::string("vkcube"));
    }

    // 2. wine64-preloader with standard NUL-delimited argv entries extracts the launched .exe.
    {
        static constexpr char kCmd[] =
            "wine64-preloader\0wine64\0Z:\\mnt\\games\\PortalRTX\\hl2.exe\0-game\0portal\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("/opt/proton/bin/wine64-preloader", cmdline),
                  std::string("hl2.exe"));
    }

    // 3. wine-preloader where Wine overwrites argv[0] with full Windows exe path + flags.
    {
        static constexpr char kCmd[] =
            "C:\\Program Files (x86)\\Steam\\steamapps\\common\\PortalRTX\\hl2.exe -game portal -novid\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("/opt/wine/bin/wine-preloader", cmdline),
                  std::string("hl2.exe"));
    }

    // 4. Quoted path with spaces and trailing flags on wine64.
    {
        static constexpr char kCmd[] =
            "\"C:\\Program Files\\Cyberpunk 2077\\bin\\x64\\Cyberpunk2077.exe\" --launcher-skip\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("/opt/proton/bin/wine64", cmdline),
                  std::string("cyberpunk2077.exe"));
    }

    // 5. Directory component containing ".exe" is ignored in favor of the actual executable basename.
    {
        static constexpr char kCmd[] = "C:\\mods\\test.exe.dir\\Game.exe\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("wine64-preloader", cmdline),
                  std::string("game.exe"));
    }

    // 6. Leading flags and KEY=VALUE args with .exe are skipped before the target executable.
    {
        static constexpr char kCmd[] = "wine64\0--flag=skip.exe\0FOO=bar.exe\0/games/DOOM.exe\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("/usr/bin/wine64", cmdline), std::string("doom.exe"));
    }

    // 7. No .exe present in cmdline falls back safely to the runner basename.
    {
        static constexpr char kCmd[] = "wine64-preloader\0wineboot\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        EXPECT_EQ(ResolveLinuxProcessName("/usr/bin/wine64-preloader", cmdline),
                  std::string("wine64-preloader"));
    }

    // 8. Resolved Wine/Proton process name matches NvRemixBridge.exe universal Remix profile rules.
    {
        static constexpr char kCmd[] =
            "wine64-preloader\0C:\\users\\steamuser\\PortalRTX\\.trex\\NvRemixBridge.exe\0";
        const std::string cmdline(kCmd, sizeof(kCmd) - 1);
        ProcessSnapshot snap;
        snap.process_path = "/home/user/.steam/proton/bin/wine64-preloader";
        snap.process_name = ResolveLinuxProcessName(snap.process_path, cmdline);
        EXPECT_EQ(snap.process_name, std::string("nvremixbridge.exe"));

        ProfileMatchRule universal;
        universal.profile_id = "rtx-remix-universal-wave32-sparse";
        universal.match_processes = {"*"};
        universal.match_any_modules = {"NvRemixBridge.exe"};
        const auto d = EvaluateProcessGuard(snap, {universal});
        EXPECT_EQ(d.status, GuardStatus::kProfileMatched);
        EXPECT_EQ(d.matched_profile_id, universal.profile_id);
    }
}

RDNA4_TEST(ProcessGuard_ParsesLinuxProcMapsModulesForRemix) {
    const std::string maps =
        "55a0-55a1 r-xp 00000000 08:01 1234 /opt/game/PortalRTX/hl2.exe\n"
        "7f00-7f01 r-xp 00000000 08:01 1235 /opt/game/My Games/Portal RTX/bin/d3d9.dll\n"
        "7f01-7f02 rw-p 00001000 08:01 1235 /opt/game/My Games/Portal RTX/bin/d3d9.dll\n"
        "7f02-7f03 r-xp 00000000 08:01 1236 /home/user/game/remix-sdk/remixbridge.dll (deleted)\n"
        "7f03-7f04 rw-p 00000000 00:00 0 [heap]\n"
        "7f04-7f05 r-xp 00000000 00:00 0 /memfd:test (deleted)\n";
    std::vector<ModuleInfo> mods;
    PopulateModulesFromLinuxProcMaps(maps, mods);

    size_t d3d9_count = 0;
    bool saw_bridge = false;
    for (const auto& m : mods) {
        if (m.name == "d3d9.dll") {
            ++d3d9_count;
            EXPECT_EQ(m.path, std::string("/opt/game/My Games/Portal RTX/bin/d3d9.dll"));
        }
        if (m.name == "remixbridge.dll") {
            saw_bridge = true;
            EXPECT_EQ(m.path, std::string("/home/user/game/remix-sdk/remixbridge.dll"));
        }
    }
    EXPECT_EQ(d3d9_count, size_t{1});
    EXPECT_TRUE(saw_bridge);

    ProfileMatchRule universal;
    universal.profile_id = "rtx-remix-universal-wave32-sparse";
    universal.match_processes = {"*"};
    universal.match_any_modules = {"remixbridge.dll", "NvRemixBridge.exe"};
    universal.match_module = "d3d9.dll";
    universal.match_module_fingerprints = {"DXVK_Remix", "dxvk-remix"};

    ProcessSnapshot snap;
    snap.process_name = "custom_remix_game.exe";
    snap.loaded_modules = mods;
    const auto decision = EvaluateProcessGuard(snap, {universal});
    EXPECT_EQ(decision.status, GuardStatus::kProfileMatched);
    EXPECT_EQ(decision.matched_profile_id, universal.profile_id);
}

RDNA4_TEST(ProcessGuard_LinuxPeFingerprintExtractionForD3d9) {
    auto put_le32 = [](std::vector<uint8_t>& buf, size_t off, uint32_t v) {
        buf[off] = static_cast<uint8_t>(v & 0xFF);
        buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    const std::string marker = "DXVK_Remix remix-main+a00da12a";
    std::vector<uint8_t> rsrc;
    for (char ch : marker) {
        rsrc.push_back(static_cast<uint8_t>(ch));
        rsrc.push_back(0);
    }
    rsrc.push_back(0);
    rsrc.push_back(0);

    const size_t raw_ptr = 0xB0;
    const size_t rsrc_size = rsrc.size();
    std::vector<uint8_t> pe(raw_ptr + rsrc_size, 0);
    pe[0] = 'M';
    pe[1] = 'Z';
    put_le32(pe, 0x3C, 0x40);
    std::memcpy(pe.data() + 0x40, "PE\0\0", 4);
    pe[0x46] = 1;  // NumberOfSections
    std::memcpy(pe.data() + 0x58, ".rsrc", 5);
    put_le32(pe, 0x58 + 16, static_cast<uint32_t>(rsrc_size));
    put_le32(pe, 0x58 + 20, static_cast<uint32_t>(raw_ptr));
    std::memcpy(pe.data() + raw_ptr, rsrc.data(), rsrc.size());

    const std::string path = "/tmp/rdna4_test_fingerprint_d3d9.dll";
    {
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        EXPECT_TRUE(static_cast<bool>(ofs));
        ofs.write(reinterpret_cast<const char*>(pe.data()), static_cast<std::streamsize>(pe.size()));
    }

    const std::string strings = QueryPeFingerprintStringsPortable(path);
    EXPECT_TRUE(strings.find("DXVK_Remix") != std::string::npos);
    EXPECT_TRUE(strings.find("remix-main+a00da12a") != std::string::npos);

    std::vector<ModuleInfo> mods;
    PopulateModulesFromLinuxProcMaps(
        "7f00-7f01 r-xp 00000000 08:01 1235 " + path + "\n", mods);
    EXPECT_EQ(mods.size(), size_t{1});
    EXPECT_EQ(mods[0].name, std::string("rdna4_test_fingerprint_d3d9.dll"));

    std::filesystem::create_directories("/tmp/rdna4_test_pe");
    const std::string d3d9_path = "/tmp/rdna4_test_pe/d3d9.dll";
    {
        std::ofstream ofs(d3d9_path, std::ios::binary | std::ios::trunc);
        EXPECT_TRUE(static_cast<bool>(ofs));
        ofs.write(reinterpret_cast<const char*>(pe.data()), static_cast<std::streamsize>(pe.size()));
    }
    mods.clear();
    PopulateModulesFromLinuxProcMaps(
        "7f00-7f01 r-xp 00000000 08:01 1235 " + d3d9_path + "\n", mods);
    EXPECT_EQ(mods.size(), size_t{1});
    EXPECT_EQ(mods[0].name, std::string("d3d9.dll"));
    EXPECT_TRUE(mods[0].version_info.find("DXVK_Remix") != std::string::npos);

    ProfileMatchRule remix;
    remix.profile_id = "rtx-remix-universal-wave32-sparse";
    remix.match_processes = {"*"};
    remix.match_any_modules = {"remixbridge.dll"};
    remix.match_module = "d3d9.dll";
    remix.match_module_fingerprints = {"dxvk-remix", "DXVK_Remix"};
    ProcessSnapshot snap;
    snap.process_name = "hl2.exe";
    snap.loaded_modules = mods;
    const auto decision = EvaluateProcessGuard(snap, {remix});
    EXPECT_EQ(decision.status, GuardStatus::kProfileMatched);
    EXPECT_EQ(decision.matched_profile_id, remix.profile_id);

    std::remove(path.c_str());
    std::remove(d3d9_path.c_str());
    std::filesystem::remove_all("/tmp/rdna4_test_pe");
}

RDNA4_TEST(ProcessGuard_LinuxPeMalformedOffsetsRejectedSafely) {
    auto put_le16 = [](std::vector<uint8_t>& buf, size_t off, uint16_t v) {
        buf[off] = static_cast<uint8_t>(v & 0xFF);
        buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    auto put_le32 = [](std::vector<uint8_t>& buf, size_t off, uint32_t v) {
        buf[off] = static_cast<uint8_t>(v & 0xFF);
        buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };

    const std::string path = "/tmp/rdna4_test_malformed_pe.dll";

    // Case 1: oversized .rsrc raw_ptr (0xFFFFFFFFu) with no marker strings in file head.
    {
        std::vector<uint8_t> pe(0x200, 0);
        pe[0] = 'M';
        pe[1] = 'Z';
        put_le32(pe, 0x3C, 0x40);
        std::memcpy(pe.data() + 0x40, "PE\0\0", 4);
        put_le16(pe, 0x46, 1);  // NumberOfSections
        put_le16(pe, 0x54, 0);  // SizeOfOptionalHeader
        std::memcpy(pe.data() + 0x58, ".rsrc", 5);
        put_le32(pe, 0x58 + 16, 0x40u);        // raw_size
        put_le32(pe, 0x58 + 20, 0xFFFFFFFFu);  // raw_ptr beyond file/INT32_MAX
        {
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            EXPECT_TRUE(static_cast<bool>(ofs));
            ofs.write(reinterpret_cast<const char*>(pe.data()), static_cast<std::streamsize>(pe.size()));
        }
        const std::string strings = QueryPeFingerprintStringsPortable(path);
        EXPECT_TRUE(strings.find("DXVK_Remix") == std::string::npos);
    }

    // Case 2: huge SizeOfOptionalHeader pushing section_table past EOF.
    {
        std::vector<uint8_t> pe(0x100, 0);
        pe[0] = 'M';
        pe[1] = 'Z';
        put_le32(pe, 0x3C, 0x40);
        std::memcpy(pe.data() + 0x40, "PE\0\0", 4);
        put_le16(pe, 0x46, 1);       // NumberOfSections
        put_le16(pe, 0x54, 0xFFFF);  // SizeOfOptionalHeader
        {
            std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
            EXPECT_TRUE(static_cast<bool>(ofs));
            ofs.write(reinterpret_cast<const char*>(pe.data()), static_cast<std::streamsize>(pe.size()));
        }
        const std::string strings = QueryPeFingerprintStringsPortable(path);
        EXPECT_TRUE(strings.find("DXVK_Remix") == std::string::npos);
    }

    std::remove(path.c_str());
}
