set_version("1.5.2")
set_encodings("utf-8")
set_languages("c++20")

add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "build"})

local has_local_stb = os.isfile("build/stb_truetype.h")
if not has_local_stb then
    add_requires("stb")
end

target("VirtualDesktopSwitcher")
    set_arch("x86")
    set_kind("binary")
    set_optimize("smallest")
    set_exceptions("no-cxx")

    add_includedirs("src", "build")
    add_files("src/**.cpp", "res/*.manifest", "res/*.rc")
    add_configfiles("src/config.h.in")

    add_defines("NOMINMAX", "_WIN32_WINNT=0x0A00", "WINVER=0x0A00")
    if get_config("toolchain") == "mingw" then
        add_cxflags("-fno-rtti", "-fno-exceptions")
        add_ldflags("-mwindows", "-static", "-s", "-static-libgcc", "-static-libstdc++")
    else
        add_cxflags("/GR-")
        add_ldflags("/SUBSYSTEM:WINDOWS")
    end
    add_syslinks("shell32", "user32", "gdi32", "advapi32", "comctl32", "ole32", "uuid", "dwmapi", "shcore", "gdiplus")

    if not has_local_stb then
        add_packages("stb")
    end
