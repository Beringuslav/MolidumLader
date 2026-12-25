param(
    [string]$UpstreamPath = (Join-Path $PSScriptRoot ".."),
    [string]$OutputPath = (Join-Path $PSScriptRoot "..\build\vcs-x64")
)

$ErrorActionPreference = "Stop"
$expectedUpstream = "c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$UpstreamPath = (Resolve-Path $UpstreamPath).Path
$OutputPath = [System.IO.Path]::GetFullPath($OutputPath)

function Replace-Once([string]$Text, [string]$Old, [string]$New, [string]$Label) {
    $newline = [string][char]10
    $crlf = [string][char]13 + $newline
    $Text = $Text.Replace($crlf, $newline)
    $Old = $Old.Replace($crlf, $newline)
    $New = $New.Replace($crlf, $newline)
    $count = [regex]::Matches($Text, [regex]::Escape($Old)).Count
    if ($count -ne 1) {
        throw "Expected exactly one occurrence for '$Label'; found $count."
    }
    return $Text.Replace($Old, $New)
}

function Write-Utf8NoBom([string]$Path, [string]$Text) {
    [System.IO.File]::WriteAllText($Path, $Text, [System.Text.UTF8Encoding]::new($false))
}

$actualHead = (& git -C $UpstreamPath rev-parse HEAD).Trim()
& git -C $UpstreamPath merge-base --is-ancestor $expectedUpstream $actualHead
if ($LASTEXITCODE -ne 0) {
    throw "The working tree is not based on the pinned original Mod Loader revision $expectedUpstream."
}

# Copy the VCS helpers and the bootstrap implementation into the temporary upstream checkout.
$helperSource = Join-Path $repoRoot "include\modloader\vcs_x64"
$helperDestination = Join-Path $UpstreamPath "include\modloader\vcs_x64"
New-Item -ItemType Directory -Force -Path $helperDestination | Out-Null
if ([System.IO.Path]::GetFullPath($helperSource) -ne [System.IO.Path]::GetFullPath($helperDestination)) {
    Copy-Item -Path (Join-Path $helperSource "*") -Destination $helperDestination -Recurse -Force
}
Copy-Item -LiteralPath (Join-Path $repoRoot "patches\vcs-x64\vcs_bootstrap.cpp") -Destination (Join-Path $UpstreamPath "src\core\vcs_bootstrap.cpp") -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "patches\vcs-x64\vcs_bootstrap.hpp") -Destination (Join-Path $UpstreamPath "src\core\vcs_bootstrap.hpp") -Force
$vcsMenuDirectory = Join-Path $UpstreamPath "src\core\extras\vcs"
New-Item -ItemType Directory -Force -Path $vcsMenuDirectory | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot "patches\vcs-x64\vcs_menu.cpp") -Destination (Join-Path $vcsMenuDirectory "menu.cpp") -Force

# Add the x64-side proxy for the original x86 Mod Loader plugin ABI.
$legacyWorkerHeader = Join-Path $repoRoot "patches\vcs-x64\legacy_plugin_worker.hpp"
$legacyWorkerSource = Join-Path $repoRoot "patches\vcs-x64\legacy_plugin_worker.cpp"
Copy-Item -LiteralPath $legacyWorkerHeader -Destination (Join-Path $UpstreamPath "src\core\legacy_plugin_worker.hpp") -Force
Copy-Item -LiteralPath $legacyWorkerSource -Destination (Join-Path $UpstreamPath "src\core\legacy_plugin_worker.cpp") -Force
$legacyProtocolDirectory = Join-Path $UpstreamPath "include\modloader\vcs_bridge"
New-Item -ItemType Directory -Force -Path $legacyProtocolDirectory | Out-Null
$legacyProtocolSource = Join-Path $repoRoot "include\modloader\vcs_bridge\legacy_plugin_protocol.hpp"
$legacyProtocolDestination = Join-Path $legacyProtocolDirectory "legacy_plugin_protocol.hpp"
if ([System.IO.Path]::GetFullPath($legacyProtocolSource) -ne [System.IO.Path]::GetFullPath($legacyProtocolDestination)) {
    Copy-Item -LiteralPath $legacyProtocolSource -Destination $legacyProtocolDestination -Force
}
$peImageHelperSource = Join-Path $repoRoot "include\modloader\vcs_bridge\pe_image.hpp"
$peImageHelperDestination = Join-Path $legacyProtocolDirectory "pe_image.hpp"
if ([System.IO.Path]::GetFullPath($peImageHelperSource) -ne [System.IO.Path]::GetFullPath($peImageHelperDestination)) {
    Copy-Item -LiteralPath $peImageHelperSource -Destination $peImageHelperDestination -Force
}
$legacyHostApiSource = Join-Path $repoRoot "include\modloader\vcs_bridge\legacy_host_api.hpp"
$legacyHostApiDestination = Join-Path $legacyProtocolDirectory "legacy_host_api.hpp"
if ([System.IO.Path]::GetFullPath($legacyHostApiSource) -ne [System.IO.Path]::GetFullPath($legacyHostApiDestination)) {
    Copy-Item -LiteralPath $legacyHostApiSource -Destination $legacyHostApiDestination -Force
}

# Build the VCS x64 core with the branch watcher implementation, including its
# VCS-specific AutoRefresh notification filtering.
$watcherSource = Join-Path $repoRoot "src\core\watcher.cpp"
$watcherDestination = Join-Path $UpstreamPath "src\core\watcher.cpp"
if ([System.IO.Path]::GetFullPath($watcherSource) -ne [System.IO.Path]::GetFullPath($watcherDestination)) {
    Copy-Item -LiteralPath $watcherSource -Destination $watcherDestination -Force
}

# Expose the original per-frame Tick to the VCS D3D9 Present callback.
$loaderHppPath = Join-Path $UpstreamPath "src\core\loader.hpp"
$loaderHpp = [System.IO.File]::ReadAllText($loaderHppPath)
$loaderHpp = Replace-Once $loaderHpp @'
#include <modloader/modloader.h>
'@ @'
#include <modloader/modloader.h>
#ifdef MODLOADER_VCS_X64
#include "legacy_plugin_worker.hpp"
#endif
'@ "legacy x86 plugin worker header include"
$loaderHpp = Replace-Once $loaderHpp @'
            protected:
                // Methods to install and uninstall files into this plugin
                friend class FileInformation;
'@ @'
#ifdef MODLOADER_VCS_X64
                PluginInformation(
                    const std::shared_ptr<modloader::vcs_legacy_plugin::LegacyPluginWorker>& worker,
                    const char* modulename)
                {
                    using namespace modloader;
                    using modloader::vcs_legacy_plugin::LegacyPluginWorker;

                    std::memset(this, 0, sizeof(modloader::plugin));
                    this->pModule = nullptr;
                    this->loader = &::loader;

                    ::modloader_plugin_t* legacyInterface = static_cast<::modloader_plugin_t*>(this);
                    const auto& info = worker->GetInfo();
                    this->major = info.major;
                    this->minor = info.minor;
                    this->revision = info.revision;
                    this->priority = info.priority;

                    const uint32_t callbacks = info.callback_flags;
                    legacyInterface->GetAuthor = (callbacks & vcs_legacy_plugin::CallbackGetAuthor)
                        ? &LegacyPluginWorker::ProxyGetAuthor : nullptr;
                    legacyInterface->GetVersion = (callbacks & vcs_legacy_plugin::CallbackGetVersion)
                        ? &LegacyPluginWorker::ProxyGetVersion : nullptr;
                    legacyInterface->OnStartup = (callbacks & vcs_legacy_plugin::CallbackStartup)
                        ? &LegacyPluginWorker::ProxyStartup : nullptr;
                    legacyInterface->OnShutdown = (callbacks & vcs_legacy_plugin::CallbackShutdown)
                        ? &LegacyPluginWorker::ProxyShutdown : nullptr;
                    legacyInterface->GetBehaviour = (callbacks & vcs_legacy_plugin::CallbackGetBehaviour)
                        ? &LegacyPluginWorker::ProxyGetBehaviour : nullptr;
                    legacyInterface->InstallFile = (callbacks & vcs_legacy_plugin::CallbackInstallFile)
                        ? &LegacyPluginWorker::ProxyInstallFile : nullptr;
                    legacyInterface->ReinstallFile = (callbacks & vcs_legacy_plugin::CallbackReinstallFile)
                        ? &LegacyPluginWorker::ProxyReinstallFile : nullptr;
                    legacyInterface->UninstallFile = (callbacks & vcs_legacy_plugin::CallbackUninstallFile)
                        ? &LegacyPluginWorker::ProxyUninstallFile : nullptr;
                    legacyInterface->Update = (callbacks & vcs_legacy_plugin::CallbackUpdate)
                        ? &LegacyPluginWorker::ProxyUpdate : nullptr;
                    legacyInterface->extable = worker->ExtensionTable();
                    legacyInterface->extable_len = static_cast<uint32_t>(worker->ExtensionCount());
                    LegacyPluginWorker::Bind(this, worker);

                    this->identifier = NormalizePath(modulename);
                    std::replace(identifier.begin(), identifier.end(), cNormalizedSlash, '.');
                    this->identifier.erase(identifier.length() - 4);
                    this->name = identifier.c_str();

                    auto it = ::loader.plugins_priority.find(identifier);
                    if (it != ::loader.plugins_priority.end()) {
                        Log("\tOverriding priority, from %d to %d", priority, it->second);
                        this->priority = it->second;
                        if (!worker->SetPriority(this->priority)) {
                            Log("\tFailed to synchronize legacy x86 plugin priority for \"%s\".", identifier.c_str());
                            this->priority = 0;
                        }
                    }
                }
#endif

            protected:
                // Methods to install and uninstall files into this plugin
                friend class FileInformation;
'@ "legacy x86 PluginInformation constructor"
$oldPublic = @'
    public:
        
        // Constructor
'@
$newPublic = @'
    public:
#ifdef MODLOADER_VCS_X64
        friend class VcsMenuManager;
        void TickVcs();
        void StartupMenuVcs();
#endif
        
        // Constructor
'@
$loaderHpp = Replace-Once $loaderHpp $oldPublic $newPublic "VCS public Tick wrapper"
Write-Utf8NoBom $loaderHppPath $loaderHpp

# Route original x86 Mod Loader plugins through the isolated 32-bit worker.
$pluginsCppPath = Join-Path $UpstreamPath "src\core\plugins.cpp"
$pluginsCpp = [System.IO.File]::ReadAllText($pluginsCppPath)
$pluginsCpp = Replace-Once $pluginsCpp @'
#include <stdinc.hpp>
#include "loader.hpp"
'@ @'
#include <stdinc.hpp>
#include "loader.hpp"
#include <modloader/vcs_bridge/pe_image.hpp>
'@ "PE machine reader include for original plugin loader"
$oldLegacyLoadAnchor = @'
    // Load the plugin module, use full path because we don't want to conflict with any other plugin with same name but different directory
'@
$newLegacyLoadAnchor = @'
#ifdef MODLOADER_VCS_X64
    const std::string fullPluginPath = this->modloaderPath + this->pluginPath + modulename;
    const WORD pluginMachine = modloader::vcs_bridge::ReadPeMachineType(fullPluginPath.c_str());
    if (pluginMachine == IMAGE_FILE_MACHINE_I386)
    {
        const std::string workerPath = this->modloaderPath + this->pluginPath +
            "vcs\\vcs-legacy-plugin-worker.exe";
        const std::string pluginDirectory = this->modloaderPath + this->pluginPath;
        std::string workerError;
        auto legacyWorker = modloader::vcs_legacy_plugin::LegacyPluginWorker::Start(
            workerPath, fullPluginPath, this->gamePath, pluginDirectory,
            this->commonAppDataPath, this->localAppDataPath,
            this->modloaderPath + "modloader.log", this->bEnableLog, workerError);
        if (!legacyWorker) {
            Log("Warning: Could not host original x86 plugin \"%s\": %s",
                modulename, workerError.c_str());
            return false;
        }

        const auto& info = legacyWorker->GetInfo();
        if (info.minor < 2) {
            Log("Warning: Failed to load module \"%s\", plugin was compiled for an older version of Mod Loader.",
                modulename);
            return false;
        }
        if (info.major > MODLOADER_VERSION_MAJOR ||
            (info.major == MODLOADER_VERSION_MAJOR && info.minor > MODLOADER_VERSION_MINOR)) {
            Log("Warning: Failed to load module \"%s\", it requires a newer version of Mod Loader!",
                modulename);
            return false;
        }

        this->plugins.emplace_back(legacyWorker, modulename);
        PluginInformation& data = this->plugins.back();
        if (ValidatePlugin(data)) {
            if (!modloader::vcs_legacy_plugin::LegacyPluginWorker::FinalizeMetadataForPlugin(&data)) {
                Log("\tFailed to finalize legacy x86 plugin metadata for \"%s\".", data.identifier.c_str());
                this->UnloadPlugin(data);
                return false;
            }
            data.version = data.GetVersion ? data.GetVersion(&data) : "";
            data.author = data.GetAuthor ? data.GetAuthor(&data) : "";
            Log("Plugin module \"%s\" loaded through the original x86 plugin API as %s %s %s %s",
                modulename, data.name, data.version,
                (data.author && *data.author) ? "by" : "", data.author);
            if (this->StartupPlugin(this->plugins.back())) {
                plugins.sort(PriorityPred<PluginInformation>());
                this->RebuildExtensionMap();
            }
            return true;
        }

        modloader::vcs_legacy_plugin::LegacyPluginWorker::Unbind(&data);
        this->plugins.pop_back();
        return false;
    }
#endif

    // Load the plugin module, use full path because we don't want to conflict with any other plugin with same name but different directory
'@
$pluginsCpp = Replace-Once $pluginsCpp $oldLegacyLoadAnchor $newLegacyLoadAnchor "original x86 Mod Loader plugin worker dispatch"
$pluginsCpp = Replace-Once $pluginsCpp @'
    plugin.Shutdown();
    FreeLibrary( (HMODULE)(plugin.pModule) );
'@ @'
    plugin.Shutdown();
#ifdef MODLOADER_VCS_X64
    if (modloader::vcs_legacy_plugin::LegacyPluginWorker::IsBound(&plugin))
        modloader::vcs_legacy_plugin::LegacyPluginWorker::Unbind(&plugin);
    else
#endif
        FreeLibrary( (HMODULE)(plugin.pModule) );
'@ "original x86 Mod Loader plugin worker unload"
Write-Utf8NoBom $pluginsCppPath $pluginsCpp

# Add the VCS-only bootstrap branch to the original Loader::Patch implementation.
$loaderCppPath = Join-Path $UpstreamPath "src\core\loader.cpp"
$loaderCpp = [System.IO.File]::ReadAllText($loaderCppPath)

$oldLegacyHostApiAnchor = @'
        modloader_t::FindSharedData  = this->FindSharedData;
'@
$newLegacyHostApiAnchor = @'
        modloader_t::FindSharedData  = this->FindSharedData;
#ifdef MODLOADER_VCS_X64
        modloader_t::_rsvc = reinterpret_cast<const char*>(
            modloader::vcs_legacy_plugin::LegacyPluginWorker::GetHostRegistryAPI());
#endif
'@
$loaderCpp = Replace-Once $loaderCpp $oldLegacyHostApiAnchor $newLegacyHostApiAnchor "legacy x86 host-service registry pointer"

$oldIncludes = @'
#include <stdinc.hpp>
#include "loader.hpp"
#include <unicode.hpp>
'@
$newIncludes = @'
#include <stdinc.hpp>
#include "loader.hpp"
#ifdef MODLOADER_VCS_X64
#include "vcs_bootstrap.hpp"
#include <modloader/vcs_x64/target_profile.hpp>
#include <modloader/vcs_x64/iat_hook.hpp>
#endif
#include <unicode.hpp>
'@
$loaderCpp = Replace-Once $loaderCpp $oldIncludes $newIncludes "VCS x64 helper includes"

$oldPatchStart = @'
bool Loader::Patch()
{
    typedef function_hooker_stdcall<0x8246EC, int(HINSTANCE, HINSTANCE, LPSTR, int)> winmain_hook;
'@
$newPatchStart = @'
bool Loader::Patch()
{
#ifdef MODLOADER_VCS_X64
    if (!InstallVcsBootstrapHooks()) {
        OutputDebugStringA("VCS-ModLoader: target validation or bootstrap IAT hook installation failed; refusing to load.\n");
        return false;
    }
    OutputDebugStringA("VCS-ModLoader: first-file-query bootstrap hooks installed.\n");
    return true;
#else
    typedef function_hooker_stdcall<0x8246EC, int(HINSTANCE, HINSTANCE, LPSTR, int)> winmain_hook;
'@
$loaderCpp = Replace-Once $loaderCpp $oldPatchStart $newPatchStart "VCS x64 Loader::Patch branch"

$oldPatchEnd = @'
    else
    {
        char buf[128];
        this->Error("This game is not supported\nGame Info:\n%s", gvm.GetVersionText(buf));
        return false;
    }
}

/*
 *  Loader::Startup
'@
$newPatchEnd = @'
    else
    {
        char buf[128];
        this->Error("This game is not supported\nGame Info:\n%s", gvm.GetVersionText(buf));
        return false;
    }
#endif
}

/*
 *  Loader::Startup
'@
$loaderCpp = Replace-Once $loaderCpp $oldPatchEnd $newPatchEnd "VCS x64 Loader::Patch end"

# Keep the original 32-bit AppData namespace intact; use a distinct 64-bit hash namespace for VCS.
$oldHash = @'
            static_assert(sizeof(size_t) == 4, "%.8x not correct");
            sprintf(hash_as_string, "%.8x", modloader::hash(normal_path));

            std::string unique_id;
            unique_id += "10"; // version of the hashing method, increase if it changes
'@
$newHash = @'
#ifdef MODLOADER_VCS_X64
            sprintf_s(hash_as_string, "%016llx",
                static_cast<unsigned long long>(modloader::hash(normal_path)));
#else
            static_assert(sizeof(size_t) == 4, "%.8x not correct");
            sprintf(hash_as_string, "%.8x", modloader::hash(normal_path));
#endif

            std::string unique_id;
#ifdef MODLOADER_VCS_X64
            unique_id += "11"; // 64-bit path-hash namespace for the x64 target
#else
            unique_id += "10"; // original 32-bit hashing method
#endif
'@
$loaderCpp = Replace-Once $loaderCpp $oldHash $newHash "x64 AppData path hash"

$oldTick = @'
void Loader::Tick()
{
    static int& gGameState = *mem_ptr(0xC8D4C0).get<int>();
    this->has_game_started = (gGameState >= 7);
    this->has_game_loaded  = (gGameState >= 9);
    this->CheckWatcher();   // updates from changes in the filesystem
    this->TestHotkeys();
}
'@
$newTick = @'
void Loader::Tick()
{
#ifdef MODLOADER_VCS_X64
    // Called from IDirect3DDevice9::Present on the game/render thread.
    // Do not read GTA III/VC/SA game-state addresses in the VCS executable.
    this->CheckWatcher();
    this->TestHotkeys();
#else
    static int& gGameState = *mem_ptr(0xC8D4C0).get<int>();
    this->has_game_started = (gGameState >= 7);
    this->has_game_loaded  = (gGameState >= 9);
    this->CheckWatcher();   // updates from changes in the filesystem
    this->TestHotkeys();
#endif
}
'@
$loaderCpp = Replace-Once $loaderCpp $oldTick $newTick "VCS main-thread watcher tick"

$oldTickMarker = @'
void Loader::LogGameVersion()
'@
$newTickMarker = @'
#ifdef MODLOADER_VCS_X64
void Loader::TickVcs()
{
    if (this->bRunning) {
        this->Tick();
        modloader::vcs_legacy_plugin::LegacyPluginWorker::BroadcastGameState(
            this->has_game_started != 0, this->has_game_loaded != 0);
    }
}
#endif

void Loader::LogGameVersion()
'@
$loaderCpp = Replace-Once $loaderCpp $oldTickMarker $newTickMarker "VCS public Tick wrapper implementation"

$oldLogVersion = @'
void Loader::LogGameVersion()
{
    char buffer[128];
    Log("Game version: %s", injector::address_manager::singleton().GetVersionText(buffer));
}
'@
$newLogVersion = @'
void Loader::LogGameVersion()
{
#ifdef MODLOADER_VCS_X64
    Log("Game version: GTA Vice City Stories 20th Anniversary Edition x64");
#else
    char buffer[128];
    Log("Game version: %s", injector::address_manager::singleton().GetVersionText(buffer));
#endif
}

#ifdef MODLOADER_VCS_X64
void StartVcsMenu(Loader& loader);
void StopVcsMenu();

void Loader::StartupMenu()
{
    StartVcsMenu(*this);
}

void Loader::ShutdownMenu()
{
    StopVcsMenu();
}

void Loader::StartupMenuVcs()
{
    static bool started = false;
    if (!started && this->bRunning) {
        started = true;
        this->StartupMenu();
    }
}
#endif
'@
$loaderCpp = Replace-Once $loaderCpp $oldLogVersion $newLogVersion "VCS x64 game-version log and menu stubs"

$oldShutdown = @'
        this->ShutdownMenu();
        this->UnloadPlugins();
'@
$newShutdown = @'
        this->ShutdownMenu();
#ifdef MODLOADER_VCS_X64
        ShutdownVcsBootstrapHooks();
#endif
        this->UnloadPlugins();
'@
$loaderCpp = Replace-Once $loaderCpp $oldShutdown $newShutdown "VCS x64 menu table shutdown"

Write-Utf8NoBom $loaderCppPath $loaderCpp

# Configure the original Premake project for an x64 core-only target.
$premakePath = Join-Path $UpstreamPath "premake5.lua"
$premake = [System.IO.File]::ReadAllText($premakePath)

$oldOutdirOption = @'
newoption {
    trigger     = "outdir",
    value       = "path",
    description = "Output directory for the build files"
}
'@
$newOutdirOption = @'
newoption {
    trigger     = "outdir",
    value       = "path",
    description = "Output directory for the build files"
}

newoption {
    trigger     = "vcs-x64",
    description = "Build the original Mod Loader core for VCS 20th Anniversary Edition x64"
}
'@
$premake = Replace-Once $premake $oldOutdirOption $newOutdirOption "Premake VCS x64 option"

$oldSolution = @'
    configurations { "Release", "Debug" }
'@
$newSolution = @'
    configurations { "Release", "Debug" }

    if _OPTIONS["vcs-x64"] then
        architecture "x86_64"
        platforms { "x64" }
    end
'@
$premake = Replace-Once $premake $oldSolution $newSolution "Premake x64 architecture"

$oldToolset = @'
    -- Visual Studio 2017+ (v141_xp)
    filter "action:vs*"
        toolset "v141_xp"
        buildoptions { "/arch:IA32" }           -- disable the use of SSE/SSE2 instructions (old game, old computers)
        buildoptions { "/Zm250", "/bigobj" }    -- gta3.std.data is a monster
        buildoptions { "/Zc:threadSafeInit-" }  -- threadSafeInit not available in WinXP
    filter {}
'@
$newToolset = @'
    -- Visual Studio 2017+ (v141_xp), or VS2022 for the VCS x64 target
    filter "action:vs*"
        if _OPTIONS["vcs-x64"] then
            toolset "v143"
        else
            toolset "v141_xp"
            buildoptions { "/arch:IA32" }           -- disable SSE/SSE2 for legacy 32-bit games
            buildoptions { "/Zc:threadSafeInit-" }  -- legacy XP compatibility
        end
        buildoptions { "/Zm250", "/bigobj" }
    filter {}
'@
$premake = Replace-Once $premake $oldToolset $newToolset "Premake x64 toolset"

$oldModloaderLinks = @'
    links { "addr", "shlwapi", "dbghelp" }
'@
$newModloaderLinks = @'
    if _OPTIONS["vcs-x64"] then
        defines { "MODLOADER_VCS_X64" }
        links { "shlwapi", "dbghelp", "user32" }
    else
        links { "addr", "shlwapi", "dbghelp" }
    end
'@
$premake = Replace-Once $premake $oldModloaderLinks $newModloaderLinks "Premake VCS core-only links"

$oldCoreFiles = @'
        setupfiles "src/core"
'@
$newCoreFiles = @'
        setupfiles "src/core"
        if _OPTIONS["vcs-x64"] then
            removefiles {
                "src/core/extras/gta3/menu.cpp",
                "src/core/extras/gta3/MenuExtender/MenuExtender.cpp",
                "src/core/exception.cpp"
            }
        end
'@
$premake = Replace-Once $premake $oldCoreFiles $newCoreFiles "Premake VCS menu source exclusion"

Write-Utf8NoBom $premakePath $premake

# Make the original core's 32-bit-sized fields explicit in the temporary x64 checkout.
# These edits preserve the original ABI and reject paths that cannot fit its 8-bit offsets.
$pathHeaderPath = Join-Path $UpstreamPath "include\modloader\util\path.hpp"
$pathHeader = [System.IO.File]::ReadAllText($pathHeaderPath)
$pathHeader = Replace-Once $pathHeader "int numFolds = std::count(file.begin(), file.end(), cNormalizedSlash);" "int numFolds = static_cast<int>(std::count(file.begin(), file.end(), cNormalizedSlash));" "x64 path component count"
Write-Utf8NoBom $pathHeaderPath $pathHeader

$injectorHeaderPath = Join-Path $UpstreamPath "deps\injector\include\injector\injector.hpp"
$injectorHeader = [System.IO.File]::ReadAllText($injectorHeaderPath)
$injectorHeader = Replace-Once $injectorHeader "return uintptr_t(abs_value.get<char>() - end_of_instruction.get<char>());" "return static_cast<int>(reinterpret_cast<std::intptr_t>(abs_value.get<char>()) - reinterpret_cast<std::intptr_t>(end_of_instruction.get<char>()));" "signed x64 relative instruction offset"
Write-Utf8NoBom $injectorHeaderPath $injectorHeader

$configCppPath = Join-Path $UpstreamPath "src\core\config.cpp"
$configCpp = [System.IO.File]::ReadAllText($configCppPath)
$configCpp = Replace-Once $configCpp "auto toASCII = [](const wchar_t* wstr, char* abuf, size_t asize)" "auto toASCII = [](const wchar_t* wstr, char* abuf, int asize)" "WideCharToMultiByte buffer length type"
Write-Utf8NoBom $configCppPath $configCpp

$modinfoCppPath = Join-Path $UpstreamPath "src\core\modinfo.cpp"
$modinfoCpp = [System.IO.File]::ReadAllText($modinfoCppPath)
$oldFileBufferSetup = @'
            // This buffer setup is tricky but should work fine
            m.buffer       = filepath.data();
            m.pos_eos      = (uint8_t)(filepath.length());   // TODO make sure (len <= 255)?
            m.pos_filedir  = (uint8_t)(this->path.length()); // ^ 
            m.pos_filename = m.pos_filedir + (file.filename - file.filebuf);
            m.pos_filext   = m.pos_filedir + (file.filext - file.filebuf);
            m.hash         = modloader::hash(filepath.data() + m.pos_filename);
'@
$newFileBufferSetup = @'
            // The original plugin ABI stores these offsets as 8-bit values.
            // Reject paths that cannot be represented instead of silently truncating them.
            const size_t filedir_length = this->path.length();
            const auto filename_offset_signed = file.filename - file.filebuf;
            const auto filext_offset_signed = file.filext - file.filebuf;
            if (filename_offset_signed < 0 || filext_offset_signed < 0)
                return true;

            const size_t filename_offset = static_cast<size_t>(filename_offset_signed);
            const size_t filext_offset = static_cast<size_t>(filext_offset_signed);
            const size_t filename_absolute_offset = filedir_length + filename_offset;
            const size_t filext_absolute_offset = filedir_length + filext_offset;
            if (filepath.length() >= 0x80000000ull ||
                filedir_length >= 0x80000000ull ||
                filename_absolute_offset >= 0x80000000ull ||
                filext_absolute_offset >= 0x80000000ull)
            {
                Log("Skipping mod file whose path exceeds the extended VCS x64 path limit: \"%s\"", file.filebuf);
                return true;
            }

            // Keep the original 8-bit fields bounded; VCS plugins read full offsets through modloader.h.
            m.buffer       = filepath.data();
            m.pos_eos      = static_cast<uint8_t>(filepath.length() > 0xFFu ? 0xFFu : filepath.length());
            m.pos_filedir  = static_cast<uint8_t>(filedir_length > 0xFFu ? 0xFFu : filedir_length);
            m.pos_filename = static_cast<uint8_t>(filename_absolute_offset > 0xFFu ? 0xFFu : filename_absolute_offset);
            m.pos_filext   = static_cast<uint8_t>(filext_absolute_offset > 0xFFu ? 0xFFu : filext_absolute_offset);
            m.hash         = static_cast<uint32_t>(modloader::hash(filepath.data() + filename_absolute_offset));
'@
$modinfoCpp = Replace-Once $modinfoCpp $oldFileBufferSetup $newFileBufferSetup "x64-safe original file buffer offsets"
$modinfoCpp = Replace-Once $modinfoCpp "m._rsv1   = 0;" "m._rsv1   = MODLOADER_FILE_EXTENDED_PATH_FLAG | static_cast<uint32_t>(filedir_length);" "extended VCS file path metadata"
$modinfoCpp = Replace-Once $modinfoCpp "std::forward_as_tuple(std::string(m.filedir()))," "std::forward_as_tuple(filedir)," "full-length mod-relative file map key"
Write-Utf8NoBom $modinfoCppPath $modinfoCpp

$profilesCppPath = Join-Path $UpstreamPath "src\core\profiles.cpp"
$profilesCpp = [System.IO.File]::ReadAllText($profilesCppPath)
$profilesCpp = Replace-Once $profilesCpp "return pair_type(std::move(comps[1]), std::distance(sortby.begin(), it));" "return pair_type(std::move(comps[1]), static_cast<int>(std::distance(sortby.begin(), it)));" "x64 profile section index narrowing"
Write-Utf8NoBom $profilesCppPath $profilesCpp

# Generate and build only the original core. The legacy x86 translator and GTA menu hooks
# are deliberately not linked into this x64 VCS target.
$premakeDir = Join-Path $PSScriptRoot "premake"
$premakeExe = Join-Path $premakeDir "premake5.exe"
if (-not (Test-Path $premakeExe)) {
    New-Item -ItemType Directory -Force -Path $premakeDir | Out-Null
    $zipPath = Join-Path $premakeDir "premake5-beta3.zip"
    $url = "https://github.com/premake/premake-core/releases/download/v5.0.0-beta3/premake-5.0.0-beta3-windows.zip"
    Invoke-WebRequest -Uri $url -OutFile $zipPath
    Expand-Archive -LiteralPath $zipPath -DestinationPath $premakeDir -Force
}
$premakeExe = (Get-ChildItem -Path $premakeDir -Filter "premake5.exe" -Recurse |
    Select-Object -First 1).FullName
if (-not $premakeExe) { throw "Premake executable was not found after extraction." }

New-Item -ItemType Directory -Force -Path $OutputPath | Out-Null
Push-Location $UpstreamPath
try {
    & $premakeExe vs2022 --vcs-x64 --outdir=build_vcs
    if ($LASTEXITCODE -ne 0) { throw "Premake generation failed with exit code $LASTEXITCODE." }

    & msbuild ".\build_vcs\modloader.sln" /m /p:Configuration=Release /p:Platform=x64 /t:modloader /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "The original Mod Loader core x64 build failed with exit code $LASTEXITCODE." }

    $coreOutput = Join-Path $UpstreamPath "bin\modloader.asi"
    if (-not (Test-Path $coreOutput)) { throw "Expected core output was not produced: $coreOutput" }
    $gameRootDirectory = Join-Path $OutputPath "game-root"
$gameModloaderDirectory = Join-Path $gameRootDirectory "modloader"
New-Item -ItemType Directory -Force -Path $gameRootDirectory, $gameModloaderDirectory | Out-Null
$corePackagePath = Join-Path $gameRootDirectory "modloader.asi"
Copy-Item -LiteralPath $coreOutput -Destination $corePackagePath -Force
}
finally {
    Pop-Location
}

$pluginOutput = Join-Path $repoRoot "build\std.vcsfs.dll"
if (-not (Test-Path $pluginOutput)) {
    throw "The x64 VCS file plugin was not found at the expected build path: $pluginOutput"
}
$pluginDirectory = Join-Path $gameModloaderDirectory ".data\plugins\vcs"
New-Item -ItemType Directory -Force -Path $pluginDirectory | Out-Null
$packagedPlugin = Join-Path $pluginDirectory "std.vcsfs.dll"
Copy-Item -LiteralPath $pluginOutput -Destination $packagedPlugin -Force
if (-not (Test-Path $packagedPlugin)) {
    throw "The x64 VCS file plugin was not copied into the package: $packagedPlugin"
}
Write-Host "Packaged VCS file plugin at: $packagedPlugin"

$nativeModulePluginOutput = Join-Path $repoRoot "build\std.vcsasi.dll"
if (-not (Test-Path $nativeModulePluginOutput)) {
    throw "The native x64 ASI/DLL plugin was not found at the expected build path: $nativeModulePluginOutput"
}
$packagedNativeModulePlugin = Join-Path $pluginDirectory "std.vcsasi.dll"
Copy-Item -LiteralPath $nativeModulePluginOutput -Destination $packagedNativeModulePlugin -Force
if (-not (Test-Path $packagedNativeModulePlugin)) {
    throw "The native x64 ASI/DLL plugin was not copied into the package: $packagedNativeModulePlugin"
}
Write-Host "Packaged native x64 ASI/DLL plugin at: $packagedNativeModulePlugin"

$x86BridgeWorkerOutput = Join-Path $repoRoot "build\vcs-x86-worker.exe"
if (-not (Test-Path $x86BridgeWorkerOutput)) {
    throw "The x86 bridge worker was not found at the expected build path: $x86BridgeWorkerOutput"
}
$packagedX86BridgeWorker = Join-Path $pluginDirectory "vcs-x86-worker.exe"
Copy-Item -LiteralPath $x86BridgeWorkerOutput -Destination $packagedX86BridgeWorker -Force
if (-not (Test-Path $packagedX86BridgeWorker)) {
    throw "The x86 bridge worker was not copied into the package: $packagedX86BridgeWorker"
}
Write-Host "Packaged x86 bridge worker at: $packagedX86BridgeWorker"

$legacyX86WorkerOutput = Join-Path $repoRoot "build\vcs-legacy-plugin-worker.exe"
if (-not (Test-Path $legacyX86WorkerOutput)) {
    throw "The original Mod Loader x86 plugin worker was not found: $legacyX86WorkerOutput"
}
$packagedLegacyX86Worker = Join-Path $pluginDirectory "vcs-legacy-plugin-worker.exe"
Copy-Item -LiteralPath $legacyX86WorkerOutput -Destination $packagedLegacyX86Worker -Force
if (-not (Test-Path $packagedLegacyX86Worker)) {
    throw "The original Mod Loader x86 plugin worker was not copied into the package: $packagedLegacyX86Worker"
}
Write-Host "Packaged original Mod Loader x86 plugin worker at: $packagedLegacyX86Worker"

$dataDirectory = Join-Path $gameModloaderDirectory ".data"
$profilesDirectory = Join-Path $gameModloaderDirectory ".profiles"
New-Item -ItemType Directory -Force -Path $dataDirectory, $profilesDirectory | Out-Null
foreach ($configName in @("modloader.ini.0", "config.ini.0", "plugins.ini.0")) {
    $sourceConfig = Join-Path $UpstreamPath ("doc\config\" + $configName)
    if (-not (Test-Path $sourceConfig)) {
        throw "Required original Mod Loader config template is missing: $sourceConfig"
    }
    Copy-Item -LiteralPath $sourceConfig -Destination (Join-Path $dataDirectory $configName) -Force
}

$packageReadme = @'
MolidumLader — GTA Vice City Stories 20th Anniversary Edition x64

This is an experimental MolidumLader package for VCS 20th Anniversary Edition x64.

Installation:
1. Close the game.
2. Make sure a compatible ASI Loader is installed for the VCS 20th Anniversary Edition x64 executable. The ASI Loader is not included in this package.
3. Open the "game-root" folder from this package.
4. Copy the CONTENTS of "game-root" directly into the game directory containing the GTA VCS executable. Do not copy "game-root" itself as an additional nested folder.
5. If a "modloader" directory already exists, merge its contents. Do not delete existing mods or custom configuration files.
6. Keep "modloader.asi" next to the game executable.
7. Put each mod in its own subfolder inside "modloader". Do not place loose files directly in "modloader" or inside "modloader/.data".
8. Start the game. The Mod Loader log is located at "modloader/modloader.log".

Package contents:
- game-root/modloader.asi — original Mod Loader core with VCS x64 integration;
- game-root/modloader/.data/plugins/vcs/std.vcsfs.dll — VCS resource and overlay support;
- game-root/modloader/.data/plugins/vcs/std.vcsasi.dll — native VCS x64 module support;
- game-root/modloader/.data/plugins/vcs/vcs-x86-worker.exe — worker process for the explicit x86 bridge;
- game-root/modloader/.data/plugins/vcs/vcs-legacy-plugin-worker.exe — worker for original x86 Mod Loader plugin callbacks;
- game-root/modloader/.data — configuration templates;
- game-root/modloader/.profiles — profiles directory.

Important:
- Original x86 Mod Loader plugins that use the original plugin callbacks are hosted in a separate worker process. Plugins that require direct game-memory access or in-process engine hooks still need a VCS x64 adapter.
- The explicit MolidumLader x86 bridge is separate and supports only modules built for its bridge ABI; it does not make arbitrary x86 ASI/DLL engine hooks compatible.
- A successful build and CI tests do not guarantee that every third-party mod will work in-game.
'@
Write-Utf8NoBom (Join-Path $OutputPath "README.txt") $packageReadme
Write-Host "VCS x64 core build package created at: $OutputPath"
