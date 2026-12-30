local commonlib_dir = os.getenv("COMMONLIBF4RD_DIR") or "../TimeScaleGuard/lib/commonlibf4rd"
local dmui_api_dir = os.getenv("DMUI_API_DIR") or "../_refs/DearModdingUI-API/include"

includes(commonlib_dir)

add_requires("glaze")

set_project("AllieWays_EngineSaveManager")
set_version("1.2.0")
set_license("MIT")

add_rules("mode.debug", "mode.releasedbg", "mode.release")
add_rules("plugin.vsxmake.autoupdate")

target("AllieWays_EngineSaveManager")
    add_rules("commonlibf4rd.plugin")
    add_packages("glaze")
    add_includedirs(dmui_api_dir)
