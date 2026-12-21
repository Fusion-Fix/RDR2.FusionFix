-- The folder a project is deployed to, and the game it is started from when debugging,
-- is the path of one machine and does not belong in the repository. It is read from a
-- `.env` file next to this script, which is not tracked by git and holds one
-- `<KEY>=<folder>` line per game (quotes and a trailing slash are optional). A project
-- whose key is missing is not deployed at all.
local envkeys = nil
function envdir(key)
   if not envkeys then
      envkeys = {}
      local text = io.readfile(path.join(_SCRIPT_DIR, ".env")) or ""
      for line in text:gmatch("[^\r\n]+") do
         local k, v = line:match("^%s*([%w_]+)%s*=%s*(.-)%s*$")
         if k and v ~= "" then
            v = v:gsub('^"', ""):gsub('"$', ""):gsub("^'", ""):gsub("'$", "")
            envkeys[k] = v
         end
      end
   end

   local value = envkeys[key]
   if not value then return nil end

   value = value:gsub("[%s\\/]+$", "")
   if value == "" then return nil end

   return path.translate(value)
end

-- Deploys the built .asi into the script folder of the game that `key` names in the .env
-- file, and starts the game from there when debugging. Only a plugin that is already
-- installed in the game folder is replaced, a folder without one is left alone.
function setpaths(key, exepath, scriptspath)
   scriptspath = scriptspath or "scripts/"
   local gamepath = envdir(key)
   if gamepath then
      local target = path.translate(path.join(gamepath, scriptspath)) .. "\\"
      postbuildcommands {
         "if exist \"" .. target .. "$(TargetFileName)\" copy /y \"$(TargetPath)\" \"" .. target .. "\"",
      }
      debugdir (gamepath)
      if exepath and exepath ~= "" then
         debugcommand (path.join(gamepath, exepath))
         debugdir (path.join(gamepath, path.getdirectory(exepath)))
      end
   end
end

-- Checks the settings description and every text file in `textdir` with the validator that the
-- AsiSettingsValidator project builds; errors fail the build, warnings don't.
function settings_check(description, textdir)
   local command = '"' .. path.translate(path.join(_MAIN_SCRIPT_DIR, "build/tools/asi-settings-validate.exe")) .. '" "' ..
      path.translate(path.join(_MAIN_SCRIPT_DIR, description)) .. '"'
   for _, text in ipairs(os.matchfiles(path.join(_MAIN_SCRIPT_DIR, textdir, "*.json"))) do
      command = command .. ' "' .. path.translate(text) .. '"'
   end
   return command
end

newoption {
    trigger     = "with-version",
    value       = "STRING",
    description = "Current version",
}

workspace "RDR2.FusionFix"
   configurations { "Release", "Debug" }
   architecture "x64"
   location "build"
   objdir "build/obj/%{prj.name}/%{cfg.buildcfg}"
   cppdialect "C++latest"
   targetdir "bin/%{cfg.buildcfg}"
   buildoptions { "/dxifcInlineFunctions- /Zc:__cplusplus /utf-8" }
   staticruntime "On"
   multiprocessorcompile ("On")
   startproject "RDR2.FusionFix"

   local major = os.date("%d")
   local minor = os.date("%m")
   local build = os.date("%Y")
   local revision = os.date("%H") .. os.date("%M")

   if _OPTIONS["with-version"] then
      local t = {}
      for i in _OPTIONS["with-version"]:gmatch("([^.]+)") do
         t[#t + 1], _ = i:gsub("%D+", "")
      end
      while #t < 4 do t[#t + 1] = 0 end
      major    = math.min(tonumber(t[1]), 255)
      minor    = math.min(tonumber(t[2]), 255)
      build    = math.min(tonumber(t[3]), 65535)
      revision = math.min(tonumber(t[4]), 65535)
   end

   local githash = ""
   local f = io.popen("git rev-parse --short HEAD")
   if f then
      githash = f:read("*a"):gsub("%s+", "")
      f:close()
   end

   local productVersion = major .. "." .. minor .. "." .. build .. "." .. revision
   if githash ~= "" then
      productVersion = productVersion .. "-" .. githash
   end

   filter "configurations:Debug"
      defines { "DEBUG" }
      symbols "On"

   filter "configurations:Release"
      defines { "NDEBUG" }
      optimize "On"

   filter {}

-- The settings validator, run before every build of the plugin
project "AsiSettingsValidator"
   kind "ConsoleApp"
   language "C++"
   characterset ("Unicode")
   targetname "asi-settings-validate"
   targetdir "build/tools"
   files { "external/FusionFixUtils/asi_settings/tools/validator.cpp" }

project "RDR2.FusionFix"
   kind "SharedLib"
   language "C++"
   targetdir "bin/%{cfg.buildcfg}"
   targetextension ".asi"
   characterset ("Unicode")

   defines { "rsc_CompanyName=\"RDR2.FusionFix\"" }
   defines { "rsc_LegalCopyright=\"GPL-3.0-only\""}
   defines { "rsc_InternalName=\"%{prj.name}\"", "rsc_ProductName=\"%{prj.name}\"", "rsc_OriginalFilename=\"%{cfg.buildtarget.name}\"" }
   defines { "rsc_FileDescription=\"RDR2.FusionFix\"" }
   defines { "rsc_UpdateUrl=\"https://github.com/Fusion-Fix/RDR2.FusionFix\"" }
   defines { "rsc_FileVersion_MAJOR=" .. major }
   defines { "rsc_FileVersion_MINOR=" .. minor }
   defines { "rsc_FileVersion_BUILD=" .. build }
   defines { "rsc_FileVersion_REVISION=" .. revision }
   defines { "rsc_FileVersion=\"" .. major .. "." .. minor .. "." .. build .. "\"" }
   defines { "rsc_ProductVersion=\"" .. productVersion .. "\"" }
   defines { "rsc_GitSHA1=\"" .. githash .. "\"" }
   defines { "rsc_GitSHA1W=L\"" .. githash .. "\"" }
   defines { "_CRT_SECURE_NO_WARNINGS" }

   -- BuildTimeUtc (Versioninfo.rc): the build's own time in UTC, written before every build
   includedirs { "build/generated" }
   resincludedirs { "build/generated" }
   prebuildcommands { 'powershell -NoProfile -ExecutionPolicy Bypass -File "../tools/buildtime.ps1" -Out "../build/generated/BuildTime.h"' }

   includedirs { "source" }
   files { "source/*.h", "source/*.hpp", "source/*.cpp", "source/*.hxx", "source/*.ixx" }
   files { "source/resources/Versioninfo.rc" }

   -- The settings description and its texts, embedded by Settings.rc; a broken description fails the build
   files { "source/settings.json", "text/*.json", "source/resources/Settings.rc" }
   dependson { "AsiSettingsValidator" }
   prebuildcommands { settings_check("source/settings.json", "text") }

   includedirs { "external/FusionFixUtils/include", "external/FusionFixUtils" }
   files { "external/FusionFixUtils/include/gameref.hpp", "external/FusionFixUtils/include/callbacks.h" }
   includedirs { "external/FusionFixUtils/imgui" }
   filter "configurations:Debug"
      defines { "ASI_OVERLAY", "IMGUI_IMPL_VULKAN_NO_PROTOTYPES", "VK_USE_PLATFORM_WIN32_KHR" }
      includedirs { "external/FusionFixUtils/overlay/vulkan-headers" }
      files { "external/FusionFixUtils/imgui/backends/imgui_impl_vulkan.cpp" }
      files { "external/FusionFixUtils/imgui/imgui.cpp", "external/FusionFixUtils/imgui/imgui_draw.cpp", "external/FusionFixUtils/imgui/imgui_tables.cpp", "external/FusionFixUtils/imgui/imgui_widgets.cpp" }
      files { "external/FusionFixUtils/imgui/backends/imgui_impl_win32.cpp", "external/FusionFixUtils/imgui/backends/imgui_impl_dx12.cpp" }
   filter { "configurations:Release", "files:external/FusionFixUtils/imgui/**" }
      excludefrombuild "On"
   filter {}
   includedirs { "external/hooking" }
   includedirs { "external/injector/include" }
   includedirs { "external/injector/safetyhook/include" }
   includedirs { "external/injector/zydis" }
   files { "external/hooking/Hooking.Patterns.h", "external/hooking/Hooking.Patterns.cpp" }
   files { "external/injector/safetyhook/include/**.hpp", "external/injector/safetyhook/src/**.cpp" }
   files { "external/injector/zydis/**.h", "external/injector/zydis/**.c" }

   -- Set GAME_DIR in .env for local deployment and debugging
   setpaths("GAME_DIR", "RDR2.exe", "plugins/")
