-- PhoneTest SFSE plugin (P0 spike for the hand-held phone mod), built on CommonLibSF (libxse)
includes("lib/commonlibsf")

set_project("PhoneTest")
set_version("0.1.0")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")

add_rules("mode.debug", "mode.releasedbg")

add_requires("stb")  -- stb_truetype for the home screen text
add_requires("nlohmann_json")  -- SolNet site files
add_requires("zlib")  -- SSNN text from the game's localization archive

target("PhoneTest")
    add_rules("commonlibsf.plugin", {
        name = "PhoneTest",
        author = "Stevenzsc",
        description = "Phone mod P0: perform 1st-person hand-held actions from hotkeys"
    })
    add_files("src/**.cpp")
    add_includedirs("src", "include")
    -- no precompiled header: screen.cpp includes <windows.h>/<d3d12.h> without CommonLibSF
    add_syslinks("d3d12", "winmm", "imm32", "user32")
    add_packages("stb", "nlohmann_json", "zlib")
    add_cxflags("/utf-8")  -- UTF-8 source (Chinese UI strings)

-- StarPhoneHello: example external app (include/StarPhoneAPI.h) for other authors; not in the release package
target("StarPhoneHello")
    add_rules("commonlibsf.plugin", {
        name = "StarPhoneHello",
        author = "Stevenzsc",
        description = "Example app for StarPhone Pro Max"
    })
    add_files("examples/hello/main.cpp")
    add_includedirs("include")
    add_cxflags("/utf-8")

-- UiPreview: renders the phone UI (src/ui.cpp) to PNG contact sheets of the page transitions; run by CI
target("UiPreview")
    set_kind("binary")
    add_files("src/ui.cpp", "src/music.cpp", "src/lang.cpp", "src/gamepad.cpp", "src/web.cpp", "src/reviews.cpp", "src/dial.cpp", "src/os/**.cpp", "src/apps/**.cpp", "preview/main.cpp")
    add_includedirs("src", "include")
    add_packages("stb", "nlohmann_json", "zlib")
    add_cxflags("/utf-8")

-- CallTest: the phone call table (defaults/web/calls.tsv, src/call.cpp); run by CI. With a dump of the game's audio
-- codebooks it also decodes voice files, and it can read a voice or a portrait out of an installed game (test/call_test.cpp)
target("CallTest")
    set_kind("binary")
    add_files("src/call.cpp", "src/wem.cpp", "src/gamefiles.cpp", "src/ssnn.cpp", "src/lang.cpp", "src/os/mosaic.cpp", "test/call_test.cpp")
    add_includedirs("src")
    add_syslinks("winmm")
    add_packages("stb", "zlib")
    add_cxflags("/utf-8")

-- DialTest: the dial pad's stories and recordings (defaults/dial, src/dial.cpp) and a story in the call engine; run by CI
target("DialTest")
    set_kind("binary")
    add_files("src/dial.cpp", "src/courier.cpp", "src/call.cpp", "src/wem.cpp", "src/gamefiles.cpp", "src/ssnn.cpp", "src/lang.cpp", "src/os/mosaic.cpp", "test/dial_test.cpp")
    add_includedirs("src")
    add_syslinks("winmm")
    add_packages("stb", "zlib")
    add_cxflags("/utf-8")

-- LedgerTest: the bank ledger's branch and segment logic (src/ledger.cpp) on scripted save loads; run by CI
target("LedgerTest")
    set_kind("binary")
    add_files("src/ledger.cpp", "test/ledger_test.cpp")
    add_includedirs("src")
    add_cxflags("/utf-8")

-- SaveStateTest: per-save snapshots of a character folder (src/savestate.cpp); run by CI
target("SaveStateTest")
    set_kind("binary")
    add_files("src/savestate.cpp", "test/savestate_test.cpp")
    add_includedirs("src")
    add_cxflags("/utf-8")

-- BatteryTest: phone battery drain, standby and files (src/battery.cpp); run by CI
target("BatteryTest")
    set_kind("binary")
    add_files("src/battery.cpp", "test/battery_test.cpp")
    add_includedirs("src")
    add_cxflags("/utf-8")

-- FeedTest: Crewline posts, small talk and replies (src/feed.cpp, src/chatter.cpp); run by CI
target("FeedTest")
    set_kind("binary")
    add_files("src/feed.cpp", "src/chatter.cpp", "test/feed_test.cpp")
    add_includedirs("src")
    add_cxflags("/utf-8")

-- ReviewsTest: StarSpot review data (src/reviews.cpp): the built-in files in defaults/reviews and the format; run by CI
target("ReviewsTest")
    set_kind("binary")
    add_files("src/reviews.cpp", "src/lang.cpp", "src/web.cpp", "src/ssnn.cpp", "test/reviews_test.cpp")
    add_includedirs("src")
    add_packages("nlohmann_json", "zlib")
    add_cxflags("/utf-8")
