newoption {
    trigger     = "with-research-tools",
    description = "Hotkeys and the on-demand image dump. Off for anything shipped.",
}

newoption {
    trigger     = "with-probes",
    description = "The diagnostic hooks. Separate from the tools because a hook rewrites the bytes of the function it watches, and an image dumped with one installed is unreadable exactly where it matters.",
}

newoption {
    trigger     = "with-version",
    value       = "STRING",
    description = "Current version",
}

workspace "RDR2.FusionFix"
   configurations { "Release", "Debug" }
   architecture "x64"
   location "build"
   cppdialect "C++latest"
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

   pbcommands = {
      "setlocal EnableDelayedExpansion",
      "set file=$(TargetPath)",
      "FOR %%i IN (\"%file%\") DO (",
      "set filename=%%~ni",
      "set fileextension=%%~xi",
      "set target=!path!!filename!!fileextension!",
      "if exist \"!target!\" copy /y \"!file!\" \"!target!\"",
      ")" }

   function setpaths (gamepath, exepath, scriptspath)
      scriptspath = scriptspath or "scripts/"
      if (gamepath) then
         cmdcopy = { "set \"path=" .. gamepath .. scriptspath .. "\"" }
         table.insert(cmdcopy, pbcommands)
         postbuildcommands (cmdcopy)
         debugdir (gamepath)
         if (exepath) then
            debugcommand (gamepath .. exepath)
            dir, file = exepath:match'(.*/)(.*)'
            debugdir (gamepath .. (dir or ""))
         end
      end
      targetdir ("bin")
   end

project "RDR2.FusionFix"
   kind "SharedLib"
   language "C++"
   targetdir "bin/%{cfg.buildcfg}"
   targetextension ".asi"
   characterset ("Unicode")

   defines { "rsc_CompanyName=\"RDR2.FusionFix\"" }
   defines { "rsc_LegalCopyright=\"GPL-3.0\""}
   defines { "rsc_InternalName=\"%{prj.name}\"", "rsc_ProductName=\"%{prj.name}\"", "rsc_OriginalFilename=\"%{cfg.buildtarget.name}\"" }
   defines { "rsc_FileDescription=\"RDR2.FusionFix\"" }
   defines { "rsc_UpdateUrl=\"https://github.com/Fusion-Fix/RDR2.FusionFix\"" }
   defines { "rsc_FileVersion_MAJOR=" .. major }
   defines { "rsc_FileVersion_MINOR=" .. minor }
   defines { "rsc_FileVersion_BUILD=" .. build }
   defines { "rsc_FileVersion_REVISION=" .. revision }
   defines { "rsc_FileVersion=\"" .. major .. "." .. minor .. "." .. build .. "\"" }
   defines { "rsc_ProductVersion=\"" .. productVersion .. "\"" }
   if _OPTIONS["with-research-tools"] then
      defines { "RDR2FF_RESEARCH_TOOLS" }
   end
   if _OPTIONS["with-probes"] then
      defines { "RDR2FF_PROBES" }
   end
   defines { "rsc_GitSHA1=\"" .. githash .. "\"" }
   defines { "rsc_GitSHA1W=L\"" .. githash .. "\"" }
   defines { "_CRT_SECURE_NO_WARNINGS" }
   defines { "WIN32_LEAN_AND_MEAN", "NOMINMAX" }
   defines { "PLUGIN_VERSION=\"" .. major .. "." .. minor .. "." .. build .. "\"" }

   includedirs { "source" }
   files { "source/**.h", "source/**.hpp", "source/**.cpp", "source/**.hxx", "source/**.ixx" }
   files { "source/resources/Versioninfo.rc" }

   -- ##BEGIN_EXTERNAL_SUBMODULES## (managed by setup.py - do not edit this line)
   -- ##END_EXTERNAL_SUBMODULES## (managed by setup.py - do not edit this line)

   -- MinHook, fetched rather than vendored or submoduled.
   --
   -- There are no submodules in this repo for now, and premake has no
   -- equivalent of CMake's FetchContent, so it is a clone pinned to a tag.
   -- Compiled from source rather than linked as a library: MinHook's own
   -- CMakeLists asks for cmake_minimum_required(3.0.2), which CMake 4.x
   -- rejects outright, and four .c files are not worth a build system.
   --
   -- hde32.c is deliberately absent -- this is x64 only.
   local kMinHookTag = "v1.3.4"

   if not os.isdir("external/minhook/src") then
      print("MinHook not found, cloning " .. kMinHookTag .. " into external/minhook")
      os.mkdir("external")
      -- advice.detachedHead off: cloning a tag always detaches, and six lines
      -- of git explaining that is not news to anyone reading build output.
      local ok = os.execute("git -c advice.detachedHead=false clone --depth 1" ..
                            " --branch " .. kMinHookTag ..
                            " --quiet https://github.com/TsudaKageyu/minhook.git" ..
                            " external/minhook")
      if not ok or not os.isdir("external/minhook/src") then
         error("could not clone MinHook -- clone it by hand into external/minhook")
      end
   end

   includedirs { "external/minhook/include" }
   files {
      "external/minhook/src/buffer.c",
      "external/minhook/src/hook.c",
      "external/minhook/src/trampoline.c",
      "external/minhook/src/hde/hde64.c",
   }

   links { "version" }

   -- Set game install path here for local debugging (not committed):
   -- setpaths("C:/Games/GameName/", "Game.exe", "plugins/")

-- The self-test: the pattern scanner, the framing maths and the image dumper,
-- checked against known values. No framework, no game required.
--
-- It is a build target rather than a script because of what happened when it
-- was not: it existed, it passed, and it was four days out of date, which is
-- worse than having no test at all because it still looks like evidence.
--
-- Only the translation units it actually pulls in -- linking all of source/
-- would drag in dllmain and MinHook for nothing.
project "scanner_test"
   kind "ConsoleApp"
   language "C++"
   targetdir "bin/%{cfg.buildcfg}"
   characterset ("Unicode")

   defines { "_CRT_SECURE_NO_WARNINGS", "WIN32_LEAN_AND_MEAN", "NOMINMAX" }

   includedirs { "source" }
   files {
      "tests/scanner_test.cpp",
      "source/mem.cpp",
      "source/log.cpp",
      "source/instance.cpp",
      "source/dump.cpp",
      "source/hunt.cpp",
   }

   links { "version", "psapi", "ole32" }
