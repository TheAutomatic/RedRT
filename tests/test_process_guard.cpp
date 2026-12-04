#include "test_framework.h"

#include "common/process_guard.h"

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
