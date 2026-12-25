#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <Windows.h>

#pragma warning(push)
#pragma warning(disable: 4201)
#include <modloader/modloader.h>
#pragma warning(pop)
#include <modloader/vcs_x64/target_profile.hpp>
#include <modloader/vcs_x64/module_path.hpp>
#include <modloader/vcs_x64/iat_hook.hpp>
#include <modloader/vcs_x64/inline_hook.hpp>
#include <modloader/vcs_x64/stream_resource_classification.hpp>
#include <modloader/vcsfs_shared_api.hpp>
#include "vcs_ide_merge.hpp"
#include "vcs_gxt_overlay.hpp"
#include "vcs_extended_data_merge.hpp"
#include "vcs_carcols_merge.hpp"
#include "vcs_pedstats_merge.hpp"
#include "vcs_surface_merge.hpp"
#include "vcs_ped_merge.hpp"
#include "vcs_pedgrp_merge.hpp"
#include "vcs_weapon_merge.hpp"
#include "vcs_object_merge.hpp"
#include "vcs_particle_merge.hpp"
#include "vcs_handling_merge.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <limits>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using namespace modloader::vcs_x64;

struct OverlayEntry {
    std::string full_path;
    std::string mod_name;
    std::uint64_t mod_id = 0;
    std::uint32_t priority = 50;
};

#pragma pack(push, 1)
struct ImgV1DirectoryEntry {
    std::uint32_t offset_blocks;
    std::uint32_t size_blocks;
    char filename[24];
};
#pragma pack(pop)
static_assert(sizeof(ImgV1DirectoryEntry) == 32, "VCS IMG V1 directory entry must be 32 bytes");
static_assert(offsetof(ImgV1DirectoryEntry, filename) == 8,
    "VCS IMG V1 filename must begin at byte offset 8");
#pragma pack(push, 1)
struct ImgV2DirectoryEntry {
    std::uint32_t offset_blocks;
    std::uint16_t stream_size_blocks;
    std::uint16_t archive_size_blocks;
    char filename[24];
};
#pragma pack(pop)
static_assert(sizeof(ImgV2DirectoryEntry) == 32, "GTA SA IMG V2 directory entry must be 32 bytes");
static_assert(offsetof(ImgV2DirectoryEntry, filename) == 8,
    "GTA SA IMG V2 filename must begin at byte offset 8");
constexpr std::size_t kImgV1FilenameLength = 24;

struct RedirectedHandleInfo {
    std::string path;
    BY_HANDLE_FILE_INFORMATION identity{};
    bool first_read_logged = false;
};

SRWLOCK g_redirected_handles_lock = SRWLOCK_INIT;
std::unordered_map<HANDLE, RedirectedHandleInfo> g_redirected_handles;

struct ArchiveSpec {
    std::string id;
    std::string directory_relative;
    std::string image_relative;
    std::string source_data_file;
    // True only when the archive belongs to the base game's DAT files.
    // Custom archives added by a merged DAT remain mod-owned across rebuilds.
    bool stock;
    bool directoryless = false;

    ArchiveSpec() : stock(true) {}
    ArchiveSpec(std::string archive_id, std::string directory_path,
                std::string image_path, bool is_stock = true)
        : id(std::move(archive_id)),
          directory_relative(std::move(directory_path)),
          image_relative(std::move(image_path)),
          stock(is_stock) {}
};

struct ArchiveState {
    bool dirty = true;
    bool ready = false;
    bool used = false;
    bool explicit_pair_used = false;
    std::string explicit_directory_path;
    std::string explicit_image_path;
    bool restart_log_sent = false;
    bool incomplete_override_log_sent = false;
};

struct ArchiveBaseOverride {
    std::string directory_path;
    std::string image_path;
    std::string mod_name;
    std::uint32_t priority = 0;
    bool active = false;
};

using OverlayCandidates = std::unordered_map<std::uint64_t, OverlayEntry>;
using OverlayMap = std::unordered_map<std::string, OverlayCandidates>;
using StreamResourceCandidates = std::unordered_map<std::string, OverlayEntry>;
using StreamResourceOverlayMap = std::unordered_map<std::string, StreamResourceCandidates>;
using AudioFileCandidates = std::vector<OverlayEntry>;
using AudioFileOverlayMap = std::unordered_map<std::string, AudioFileCandidates>;
using StreamPakOverlayMap = OverlayMap;
SRWLOCK g_overlay_lock = SRWLOCK_INIT;
OverlayMap g_overlay;
OverlayMap g_directoryless_img_overlays;
std::unordered_map<std::string, std::vector<std::string>> g_directoryless_img_file_targets;
// Upstream std.stream resolves loose streamed resources by filename hash,
// independently of the mod folder name. Keep the equivalent filename index.
StreamResourceOverlayMap g_stream_resource_overlays;
// Loose streamed files outside a registered IMG folder need a real VCS IMG V1
// directory entry. Keep them separate from per-archive overlays so they can be
// packed into priority-ordered synthetic archives just like upstream std.stream.
StreamResourceOverlayMap g_loose_stream_resource_overlays;
// VCS text, script, movie, FX and standard data files use filename lookup
// semantics. Keep these separate from streamed DFF/TXD/IFP resources.
OverlayMap g_named_file_overlays;
// std.dmaudio matches duplicate sample names by their longest common path
// suffix. Preserve insertion order for equal scores, as the original multimap did.
AudioFileOverlayMap g_audio_file_overlays;
// std.tracks redirects extensionless files from STREAMS/ and the stock stream
// pack names by basename, matching the original stream concatenation hook.
StreamPakOverlayMap g_stream_pak_overlays;
// std.bank redirects extensionless SFX packs by basename.
StreamPakOverlayMap g_sfx_pak_overlays;
SRWLOCK g_archive_lock = SRWLOCK_INIT;
std::unordered_map<std::string, OverlayMap> g_archive_overlays;
std::unordered_map<std::string, ArchiveState> g_archive_states;
std::unordered_map<std::string, std::string> g_directoryless_img_pinned_paths;

// The original core sorts mods by ascending priority and then ascending mod name;
// later installations win equal-priority conflicts. Keep that ordering here too.
bool OverlayOutranks(const OverlayEntry& candidate, const OverlayEntry& current) {
    if (candidate.priority != current.priority)
        return candidate.priority > current.priority;
    if (candidate.mod_name.empty() != current.mod_name.empty())
        return !candidate.mod_name.empty();
    if (!candidate.mod_name.empty() &&
        _stricmp(candidate.mod_name.c_str(), current.mod_name.c_str()) != 0)
        return _stricmp(candidate.mod_name.c_str(), current.mod_name.c_str()) > 0;
    return _stricmp(candidate.full_path.c_str(), current.full_path.c_str()) > 0;
}

bool OverlayOutranksArchiveBase(
    const OverlayEntry& candidate, const ArchiveBaseOverride& base) {
    if (candidate.priority != base.priority)
        return candidate.priority > base.priority;
    if (candidate.mod_name.empty() != base.mod_name.empty())
        return !candidate.mod_name.empty();
    if (!candidate.mod_name.empty() &&
        _stricmp(candidate.mod_name.c_str(), base.mod_name.c_str()) != 0)
        return _stricmp(candidate.mod_name.c_str(), base.mod_name.c_str()) > 0;
    return _stricmp(candidate.full_path.c_str(), base.directory_path.c_str()) > 0;
}

// Keep every installed mod candidate so priority selection and uninstall fallback
// do not depend on the order in which the core dispatches behaviour callbacks.
const OverlayEntry* FindBestOverlay(const OverlayCandidates& candidates) {
    const OverlayEntry* best = nullptr;
    for (const auto& candidate : candidates) {
        const OverlayEntry& entry = candidate.second;
        if (!best || OverlayOutranks(entry, *best))
            best = &entry;
    }
    return best;
}
void AddOverlayCandidate(OverlayMap& overlays, const std::string& key,
                         const OverlayEntry& entry) {
    overlays[key][entry.mod_id] = entry;
}
void RemoveOverlayCandidate(OverlayMap& overlays, const std::string& key,
                            std::uint64_t mod_id) {
    const auto found = overlays.find(key);
    if (found == overlays.end()) return;
    found->second.erase(mod_id);
    if (found->second.empty()) overlays.erase(found);
}
const OverlayEntry* FindBestStreamResourceCandidate(
    const StreamResourceCandidates& candidates) {
    const OverlayEntry* best = nullptr;
    for (const auto& candidate : candidates) {
        const OverlayEntry& entry = candidate.second;
        if (!best || OverlayOutranks(entry, *best))
            best = &entry;
    }
    return best;
}
std::string NormalizeStreamResourceName(std::string filename) {
    for (char& ch : filename)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return filename;
}
void AddStreamResourceCandidate(StreamResourceOverlayMap& overlays,
                                const std::string& key,
                                const OverlayEntry& entry) {
    overlays[NormalizeStreamResourceName(key)][entry.full_path] = entry;
}
void RemoveStreamResourceCandidate(StreamResourceOverlayMap& overlays,
                                   const std::string& key,
                                   const std::string& full_path) {
    const auto found = overlays.find(NormalizeStreamResourceName(key));
    if (found == overlays.end()) return;
    found->second.erase(full_path);
    if (found->second.empty()) overlays.erase(found);
}
bool GetLooseStreamResourceName(const std::string& key, std::string& filename) {
    const StreamResourceType type = ClassifyStreamResourcePath(key);
    if (type != StreamResourceType::Model &&
        type != StreamResourceType::TextureDictionary &&
        type != StreamResourceType::Collision &&
        type != StreamResourceType::Animation &&
        type != StreamResourceType::PedAnimation) return false;

    // Upstream std.stream accepts streamed resources inside arbitrary *.img
    // folders as loose abstract resources too; the folder name does not make
    // the DFF/TXD/COL/IFP part of the archive file itself.
    const std::size_t slash = key.find_last_of("/\\");
    filename = slash == std::string::npos ? key : key.substr(slash + 1);
    return !filename.empty();
}
const OverlayEntry* FindStreamResourceOverlay(
    const StreamResourceOverlayMap& overlays, const std::string& key) {
    std::string filename;
    if (!GetLooseStreamResourceName(key, filename)) return nullptr;
    const auto found = overlays.find(NormalizeStreamResourceName(filename));
    return found == overlays.end()
        ? nullptr : FindBestStreamResourceCandidate(found->second);
}

// Standard plugins with filename-based file overrides (std.text/std.scm,
// std.movies/std.fx, and the non-merging std.data files).
bool IsStandardDataOverrideName(const std::string& filename) {
    static const char* names[] = {
        "traklkup.dat", "strmpaks.dat", "banklkup.dat", "bankslot.dat",
        "eventvol.dat", "pakfiles.dat", "timecyc.dat", "timecycpsp.dat",
        "popcycle.dat", "cullzone.dat", "furnitur.dat", "clothes.dat",
        "roadblox.dat", "flight.dat", "flight2.dat", "flight3.dat", "flight4.dat",
        "animgrp.dat", "animviewer.dat", "ar_stats.dat", "caps.dat",
        "carcols_s.dat", "cargrp.dat", "carmods.dat", "chase.dat",
        "chinese.dat", "decisions.dat", "empire.dat", "fistfite.dat",
        "fonts.dat", "fonts_pes.dat", "fonts_pol.dat", "fonts_por.dat",
        "fonts_ru.dat", "fonts_slk.dat", "fonts_ua.dat", "melee.dat",
        "movie.dat", "pedcols.dat", "placgrp.dat", "plants.dat",
        "procobj.dat", "shopping.dat", "spath.dat", "statdisp.dat",
        "surfaud.dat", "surfinfo.dat", "surfaceaudio.dat", "surfaceinfo.dat",
        "texturefx.dat", "fontspl.dat",
        "tracks.dat", "tracks2.dat", "tracks3.dat", "tracks4.dat", "train.dat",
        "water.dat", "waterpro.dat", "xxxgrp.dat"
    };
    for (const char* name : names)
        if (_stricmp(filename.c_str(), name) == 0) return true;

    // VCS references numbered path data files through the spath%d.dat pattern.
    const std::size_t extension = filename.find_last_of('.');
    if (extension != std::string::npos && extension > 5 &&
        _strnicmp(filename.c_str(), "spath", 5) == 0 &&
        _stricmp(filename.c_str() + extension, ".dat") == 0 &&
        std::all_of(filename.begin() + 5, filename.begin() + extension,
            [](char value) { return value >= '0' && value <= '9'; }))
        return true;
    return false;
}

bool GetNamedFileOverlayKey(const std::string& path, std::string& lookup_key) {
    const std::size_t slash = path.find_last_of("\\/");
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return false;

    const std::string extension = path.substr(dot + 1);
    const std::string filename = slash == std::string::npos
        ? path : path.substr(slash + 1);
    if (filename.empty()) return false;

    const bool text_or_script =
        _stricmp(extension.c_str(), "gxt") == 0 ||
        _stricmp(extension.c_str(), "fxt") == 0 ||
        _stricmp(extension.c_str(), "scm") == 0 ||
        _stricmp(extension.c_str(), "cm") == 0 ||
        _stricmp(extension.c_str(), "cs") == 0 ||
        _stricmp(extension.c_str(), "cs3") == 0 ||
        _stricmp(extension.c_str(), "cs4") == 0 ||
        _stricmp(extension.c_str(), "cs5") == 0;
    // std.data's original IPL/ZON handlers override level files referenced by
    // gta.dat/default.dat. VCS uses the same filename-based lookup boundary;
    // these are data-file overrides, not unverified streamed IPL resources.
    const bool level_file =
        _stricmp(extension.c_str(), "ipl") == 0 ||
        _stricmp(extension.c_str(), "zon") == 0;
    const bool movie =
        _stricmp(extension.c_str(), "mpg") == 0 &&
        (_stricmp(filename.c_str(), "logo.mpg") == 0 ||
         _stricmp(filename.c_str(), "logow.mpg") == 0 ||
         _stricmp(filename.c_str(), "gtatitles.mpg") == 0 ||
         _stricmp(filename.c_str(), "gtatitlesw.mpg") == 0 ||
         _stricmp(filename.c_str(), "gtatitlesger.mpg") == 0 ||
         _stricmp(filename.c_str(), "gtatitlesgerw.mpg") == 0);
    // VCS PC builds may use Bink cutscenes instead of the original GTA MPG files.
    const bool bink_movie =
        _stricmp(extension.c_str(), "bik") == 0 ||
        _stricmp(extension.c_str(), "bk2") == 0;
    const bool effect =
        _stricmp(extension.c_str(), "fxp") == 0 &&
        _stricmp(filename.c_str(), "effects.fxp") == 0;
    const bool player_bitmap =
        _stricmp(extension.c_str(), "bmp") == 0 &&
        _stricmp(filename.c_str(), "player.bmp") == 0;
    const bool sfx_raw =
        _stricmp(extension.c_str(), "raw") == 0 &&
        _stricmp(filename.c_str(), "sfx.raw") == 0;
    const bool sfx_sdt =
        _stricmp(extension.c_str(), "sdt") == 0 &&
        _stricmp(filename.c_str(), "sfx.sdt") == 0;
    const bool standard_data =
        _stricmp(extension.c_str(), "dat") == 0 &&
        IsStandardDataOverrideName(filename);
    const bool stream_ini =
        _stricmp(extension.c_str(), "ini") == 0 &&
        _stricmp(filename.c_str(), "stream.ini") == 0;
    if (!text_or_script && !level_file && !movie && !bink_movie && !effect &&
        !player_bitmap && !sfx_raw && !sfx_sdt && !standard_data && !stream_ini)
        return false;

    lookup_key = NormalizeStreamResourceName(extension + "\\" + filename);
    return true;
}

void AddNamedFileCandidate(
    OverlayMap& overlays, const std::string& path, const OverlayEntry& entry) {
    std::string lookup_key;
    if (GetNamedFileOverlayKey(path, lookup_key))
        AddOverlayCandidate(overlays, lookup_key, entry);
}

void RemoveNamedFileCandidate(
    OverlayMap& overlays, const std::string& path, std::uint64_t mod_id) {
    std::string lookup_key;
    if (GetNamedFileOverlayKey(path, lookup_key))
        RemoveOverlayCandidate(overlays, lookup_key, mod_id);
}

const OverlayEntry* FindNamedFileOverlay(
    const OverlayMap& overlays, const std::string& path) {
    std::string lookup_key;
    if (!GetNamedFileOverlayKey(path, lookup_key)) return nullptr;
    const auto found = overlays.find(lookup_key);
    return found == overlays.end() ? nullptr : FindBestOverlay(found->second);
}

std::string NormalizeAudioPath(const std::string& path) {
    std::string normalized(path);
    for (char& ch : normalized) {
        if (ch == '/') ch = '\\';
        else ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return normalized;
}

bool GetAudioFileOverlayKey(const std::string& path, std::string& lookup_key) {
    const std::size_t slash = path.find_last_of("\\/");
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return false;
    const std::string extension = path.substr(dot + 1);
    if (_stricmp(extension.c_str(), "wav") != 0 &&
        _stricmp(extension.c_str(), "mp3") != 0 &&
        _stricmp(extension.c_str(), "adf") != 0 &&
        _stricmp(extension.c_str(), "vb") != 0) return false;
    const std::string filename = slash == std::string::npos
        ? path : path.substr(slash + 1);
    if (filename.empty()) return false;
    lookup_key = NormalizeAudioPath(extension + "\\" + filename);
    return true;
}

std::size_t CountCommonAudioPathSuffixComponents(
    const std::string& source_path, const std::string& candidate_path) {
    const std::string source = NormalizeAudioPath(source_path);
    const std::string candidate = NormalizeAudioPath(candidate_path);
    std::size_t source_end = source.size();
    std::size_t candidate_end = candidate.size();
    std::size_t score = 0;
    while (source_end && candidate_end) {
        const std::size_t source_separator = source.find_last_of('\\', source_end - 1);
        const std::size_t candidate_separator = candidate.find_last_of('\\', candidate_end - 1);
        const std::size_t source_start = source_separator == std::string::npos
            ? 0 : source_separator + 1;
        const std::size_t candidate_start = candidate_separator == std::string::npos
            ? 0 : candidate_separator + 1;
        const std::size_t source_length = source_end - source_start;
        const std::size_t candidate_length = candidate_end - candidate_start;
        if (source_length != candidate_length ||
            source.compare(source_start, source_length,
                candidate, candidate_start, candidate_length) != 0) break;
        ++score;
        if (source_start == 0 || candidate_start == 0) break;
        source_end = source_start - 1;
        candidate_end = candidate_start - 1;
    }
    return score;
}

void AddAudioFileCandidate(
    AudioFileOverlayMap& overlays, const std::string& path, const OverlayEntry& entry) {
    std::string lookup_key;
    if (!GetAudioFileOverlayKey(path, lookup_key)) return;
    AudioFileCandidates& candidates = overlays[lookup_key];
    const auto existing = std::find_if(candidates.begin(), candidates.end(),
        [&entry](const OverlayEntry& candidate) {
            return candidate.mod_id == entry.mod_id && candidate.full_path == entry.full_path;
        });
    if (existing != candidates.end()) {
        *existing = entry;
        return;
    }
    candidates.push_back(entry);
}

void RemoveAudioFileCandidate(
    AudioFileOverlayMap& overlays, const std::string& path,
    std::uint64_t mod_id, const std::string& full_path) {
    std::string lookup_key;
    if (!GetAudioFileOverlayKey(path, lookup_key)) return;
    const auto found = overlays.find(lookup_key);
    if (found == overlays.end()) return;
    AudioFileCandidates& candidates = found->second;
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
        [mod_id, &full_path](const OverlayEntry& existing) {
            return existing.mod_id == mod_id && existing.full_path == full_path;
        }), candidates.end());
    if (candidates.empty()) overlays.erase(found);
}

const OverlayEntry* FindAudioFileOverlay(
    const AudioFileOverlayMap& overlays, const std::string& path) {
    std::string lookup_key;
    if (!GetAudioFileOverlayKey(path, lookup_key)) return nullptr;
    const auto found = overlays.find(lookup_key);
    if (found == overlays.end() || found->second.empty()) return nullptr;
    const OverlayEntry* best = nullptr;
    std::size_t best_score = 0;
    for (const OverlayEntry& candidate : found->second) {
        const std::size_t score = CountCommonAudioPathSuffixComponents(
            path, candidate.full_path);
        if (!best || score > best_score ||
            (score == best_score && OverlayOutranks(candidate, *best))) {
            best = &candidate;
            best_score = score;
        }
    }
    return best;
}

bool IsStandardStreamPakName(const std::string& filename) {
    static const char* names[] = {
        "AA", "TK", "ADVERTS", "AMBIENCE", "CUTSCENE", "BEATS",
        "CH", "CO", "CR", "DS", "HC", "MH", "MR", "NJ", "RE", "RG"
    };
    for (const char* name : names)
        if (_stricmp(filename.c_str(), name) == 0) return true;
    return false;
}

bool GetStreamPakFileOverlayKey(const std::string& path, std::string& lookup_key) {
    const std::size_t slash = path.find_last_of("\\/");
    const std::string filename = slash == std::string::npos
        ? path : path.substr(slash + 1);
    if (filename.empty() || filename.find('.') != std::string::npos) return false;

    const std::string normalized = NormalizeStreamResourceName(path);
    const bool inside_streams =
        normalized.compare(0, 8, "streams\\") == 0 ||
        normalized.find("\\streams\\") != std::string::npos;
    if (!inside_streams && !IsStandardStreamPakName(filename)) return false;

    lookup_key = NormalizeStreamResourceName("stream\\" + filename);
    return true;
}

bool GetStreamPakLookupKey(const std::string& path, std::string& lookup_key) {
    return GetStreamPakFileOverlayKey(path, lookup_key);
}

void AddStreamPakCandidate(
    StreamPakOverlayMap& overlays, const std::string& path, const OverlayEntry& entry) {
    std::string lookup_key;
    if (GetStreamPakFileOverlayKey(path, lookup_key))
        AddOverlayCandidate(overlays, lookup_key, entry);
}

void RemoveStreamPakCandidate(
    StreamPakOverlayMap& overlays, const std::string& path, std::uint64_t mod_id) {
    std::string lookup_key;
    if (GetStreamPakFileOverlayKey(path, lookup_key))
        RemoveOverlayCandidate(overlays, lookup_key, mod_id);
}

const OverlayEntry* FindStreamPakOverlay(
    const StreamPakOverlayMap& overlays, const std::string& path) {
    std::string lookup_key;
    if (!GetStreamPakLookupKey(path, lookup_key)) return nullptr;
    const auto found = overlays.find(lookup_key);
    return found == overlays.end() ? nullptr : FindBestOverlay(found->second);
}

bool IsStandardSfxPakName(const std::string& filename) {
    static const char* names[] = {
        "FEET", "GENRL", "PAIN_A", "SCRIPT",
        "SPC_EA", "SPC_FA", "SPC_GA", "SPC_NA", "SPC_PA"
    };
    for (const char* name : names)
        if (_stricmp(filename.c_str(), name) == 0) return true;
    return false;
}

bool GetSfxPakFileOverlayKey(const std::string& path, std::string& lookup_key) {
    const std::size_t slash = path.find_last_of("\\/");
    const std::string filename = slash == std::string::npos
        ? path : path.substr(slash + 1);
    if (filename.empty() || filename.find('.') != std::string::npos) return false;

    const std::string normalized = NormalizeStreamResourceName(path);
    const bool inside_sfx =
        normalized.compare(0, 4, "sfx\\") == 0 ||
        normalized.find("\\sfx\\") != std::string::npos;
    if (!inside_sfx && !IsStandardSfxPakName(filename)) return false;

    lookup_key = NormalizeStreamResourceName("sfxpak\\" + filename);
    return true;
}

bool GetSfxPakLookupKey(const std::string& path, std::string& lookup_key) {
    return GetSfxPakFileOverlayKey(path, lookup_key);
}

void AddSfxPakCandidate(
    StreamPakOverlayMap& overlays, const std::string& path, const OverlayEntry& entry) {
    std::string lookup_key;
    if (GetSfxPakFileOverlayKey(path, lookup_key))
        AddOverlayCandidate(overlays, lookup_key, entry);
}

void RemoveSfxPakCandidate(
    StreamPakOverlayMap& overlays, const std::string& path, std::uint64_t mod_id) {
    std::string lookup_key;
    if (GetSfxPakFileOverlayKey(path, lookup_key))
        RemoveOverlayCandidate(overlays, lookup_key, mod_id);
}

const OverlayEntry* FindSfxPakOverlay(
    const StreamPakOverlayMap& overlays, const std::string& path) {
    std::string lookup_key;
    if (!GetSfxPakLookupKey(path, lookup_key)) return nullptr;
    const auto found = overlays.find(lookup_key);
    return found == overlays.end() ? nullptr : FindBestOverlay(found->second);
}

std::string ExtendedLengthPathA(const std::string& path);

bool IsImgV2ArchiveA(const std::string& path) {
    std::ifstream input(ExtendedLengthPathA(path), std::ios::binary);
    if (!input) return false;
    char magic[4]{};
    std::uint32_t entry_count = 0;
    input.read(magic, sizeof(magic));
    input.read(reinterpret_cast<char*>(&entry_count), sizeof(entry_count));
    if (!input || std::memcmp(magic, "VER2", sizeof(magic)) != 0 ||
        entry_count == 0 || entry_count > 1000000)
        return false;
    input.seekg(0, std::ios::end);
    const std::streamoff file_size = input.tellg();
    if (file_size < 0) return false;
    const std::uint64_t directory_end = 8ull +
        static_cast<std::uint64_t>(entry_count) * sizeof(ImgV2DirectoryEntry);
    return directory_end <= static_cast<std::uint64_t>(file_size);
}

bool FindMatchingArchivePair(const OverlayCandidates* directories,
                             const OverlayCandidates* images,
                             const OverlayEntry*& directory,
                             const OverlayEntry*& image) {
    directory = nullptr;
    image = nullptr;
    if (!images) return false;
    std::uint32_t best_priority = 0;
    std::uint64_t best_id = 0;
    std::string best_mod_name;
    bool found = false;
    if (directories) {
        for (const auto& candidate : *directories) {
            const auto matching_image = images->find(candidate.first);
            if (matching_image == images->end()) continue;
            const std::uint32_t pair_priority = std::min(
                candidate.second.priority, matching_image->second.priority);
            const bool better_tie = candidate.second.mod_name.empty() || best_mod_name.empty()
                ? candidate.first > best_id
                : _stricmp(candidate.second.mod_name.c_str(), best_mod_name.c_str()) > 0;
            if (!found || pair_priority > best_priority ||
                (pair_priority == best_priority && better_tie)) {
                found = true;
                best_priority = pair_priority;
                best_id = candidate.first;
                best_mod_name = candidate.second.mod_name;
                directory = &candidate.second;
                image = &matching_image->second;
            }
        }
    }
    // GTA SA IMG V2 stores its directory inside the .IMG file. Accept that
    // single-file archive as a base override and convert it to a VCS IMG V1 pair.
    // Compare its mod priority with any complete V1 pair instead of letting the
    // archive format determine which mod wins.
    const OverlayEntry* best_v2 = nullptr;
    for (const auto& candidate : *images) {
        if (!IsImgV2ArchiveA(candidate.second.full_path)) continue;
        if (!best_v2 || OverlayOutranks(candidate.second, *best_v2))
            best_v2 = &candidate.second;
    }
    if (best_v2) {
        if (!found) {
            directory = best_v2;
            image = best_v2;
            return true;
        }
        OverlayEntry pair_rank = *directory;
        pair_rank.priority = best_priority;
        pair_rank.mod_name = best_mod_name;
        pair_rank.mod_id = best_id;
        if (OverlayOutranks(*best_v2, pair_rank)) {
            directory = best_v2;
            image = best_v2;
            return true;
        }
    }
    return found;
}

SRWLOCK g_discovered_archive_lock = SRWLOCK_INIT;
std::vector<ArchiveSpec> g_discovered_archive_specs;
std::string g_game_path;
std::string ExtendedLengthPathA(const std::string& path);
bool IsArchiveRelativePath(const std::string& path);
std::string NormalizeDataPath(std::string value);
std::uint64_t HashPath(const std::string& key);
void LogVcsfs(const char* message);

bool IsRegularFileA(const std::string& path) {
    const DWORD attributes = GetFileAttributesA(ExtendedLengthPathA(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::vector<ArchiveSpec> GetArchiveSpecs() {
    std::vector<ArchiveSpec> specs;

    // VCS x64 registers these archives directly in its streaming setup; they
    // are not all represented by CDIMAGE lines in gta_vcs.dat/default.dat.
    const auto add_engine_archive = [&specs](
        const char* id, const char* directory_relative,
        const char* image_relative, bool directoryless) {
        ArchiveSpec spec;
        spec.id = id;
        spec.directory_relative = directory_relative;
        spec.image_relative = image_relative;
        spec.source_data_file = "@engine";
        spec.stock = true;
        spec.directoryless = directoryless;
        specs.push_back(std::move(spec));
    };
    add_engine_archive("gta3", "models\\gta3.dir", "models\\gta3.img", false);
    add_engine_archive("cuts", "anim\\cuts.dir", "anim\\cuts.img", false);
    // Some VCS distributions expose the optional TXD IMG pair; do not
    // register it as stock unless both files actually exist in this install.
    if (IsRegularFileA(g_game_path + "models\\txd.dir") &&
        IsRegularFileA(g_game_path + "models\\txd.img"))
        add_engine_archive("txd", "models\\txd.dir", "models\\txd.img", false);

    AcquireSRWLockShared(&g_discovered_archive_lock);
    for (const ArchiveSpec& candidate : g_discovered_archive_specs) {
        const auto existing = std::find_if(specs.begin(), specs.end(),
            [&candidate](const ArchiveSpec& current) {
                return _stricmp(
                    current.image_relative.c_str(), candidate.image_relative.c_str()) == 0;
            });
        if (existing == specs.end()) {
            specs.push_back(candidate);
        } else {
            const bool current_is_filesystem_fallback =
                existing->source_data_file == "@filesystem";
            const bool candidate_is_filesystem_fallback =
                candidate.source_data_file == "@filesystem";
            if ((current_is_filesystem_fallback && !candidate_is_filesystem_fallback) ||
                (current_is_filesystem_fallback == candidate_is_filesystem_fallback &&
                 existing->directoryless && !candidate.directoryless))
                *existing = candidate;
        }
    }
    ReleaseSRWLockShared(&g_discovered_archive_lock);
    return specs;
}

std::string GetPathBasename(const std::string& path) {
    const std::size_t slash = path.find_last_of("\\\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool IsImgFilePath(const std::string& path) {
    const std::size_t dot = path.find_last_of('.');
    return dot != std::string::npos && _stricmp(path.c_str() + dot, ".img") == 0;
}

std::string NormalizeAbsolutePathKey(std::string path) {
    for (char& ch : path) {
        if (ch == '/') ch = '\\';
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return path;
}

bool HasSiblingDirectoryFile(const std::string& image_full_path) {
    if (!IsImgFilePath(image_full_path)) return false;
    const std::size_t dot = image_full_path.find_last_of('.');
    if (dot == std::string::npos) return false;
    return IsRegularFileA(image_full_path.substr(0, dot) + ".dir");
}

// VCS Version 1A world archives use a same-stem LVZ master alongside
// the IMG payload instead of an external 32-byte .DIR table.
std::string GetDirectorylessArchiveTargetForSpec(
    const ArchiveSpec& spec, const std::string& extension) {
    const std::size_t dot = spec.image_relative.find_last_of('.');
    if (dot == std::string::npos) return {};
    return spec.image_relative.substr(0, dot) + extension;
}

std::vector<std::string> GetDirectorylessArchiveTargetsForModPath(
    const std::string& relative_path) {
    std::vector<std::string> targets;
    const std::size_t dot = relative_path.find_last_of('.');
    if (dot == std::string::npos) return targets;
    std::string extension = relative_path.substr(dot);
    for (char& ch : extension)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (extension != ".img" && extension != ".lvz") return targets;

    std::string basename = GetPathBasename(relative_path);
    basename.resize(basename.find_last_of('.'));
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (!spec.directoryless) continue;
        std::string spec_basename = GetPathBasename(spec.image_relative);
        spec_basename.resize(spec_basename.find_last_of('.'));
        if (_stricmp(spec_basename.c_str(), basename.c_str()) == 0)
            targets.push_back(GetDirectorylessArchiveTargetForSpec(spec, extension));
    }
    return targets;
}

bool IsDirectorylessArchivePath(const std::string& relative_key) {
    const std::string key = NormalizeDataPath(relative_key);
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (!spec.directoryless) continue;
        if (_stricmp(spec.image_relative.c_str(), key.c_str()) == 0 ||
            _stricmp(GetDirectorylessArchiveTargetForSpec(spec, ".lvz").c_str(),
                     key.c_str()) == 0) return true;
    }
    return false;
}

bool FindDirectorylessArchiveOverlayPathA(
    const std::string& relative_key, std::string& selected_path) {
    const std::string key = NormalizeDataPath(relative_key);
    if (!IsDirectorylessArchivePath(key)) return false;

    AcquireSRWLockShared(&g_archive_lock);
    const auto already_pinned = g_directoryless_img_pinned_paths.find(key);
    if (already_pinned != g_directoryless_img_pinned_paths.end()) {
        selected_path = already_pinned->second;
        ReleaseSRWLockShared(&g_archive_lock);
        return !selected_path.empty();
    }
    ReleaseSRWLockShared(&g_archive_lock);

    std::string candidate_path;
    AcquireSRWLockShared(&g_overlay_lock);
    const auto candidates = g_directoryless_img_overlays.find(key);
    if (candidates != g_directoryless_img_overlays.end()) {
        const OverlayEntry* best = FindBestOverlay(candidates->second);
        if (best) candidate_path = best->full_path;
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    AcquireSRWLockExclusive(&g_archive_lock);
    const auto inserted = g_directoryless_img_pinned_paths.emplace(key, candidate_path);
    selected_path = inserted.first->second;
    ReleaseSRWLockExclusive(&g_archive_lock);
    return !selected_path.empty();
}

void MarkDirectorylessArchiveTargetDirty(const std::string& target_relative) {
    bool used = false;
    AcquireSRWLockShared(&g_archive_lock);
    used = g_directoryless_img_pinned_paths.find(target_relative) !=
        g_directoryless_img_pinned_paths.end();
    ReleaseSRWLockShared(&g_archive_lock);
    if (used)
        LogVcsfs("std.vcsfs: VCS V1A IMG/LVZ archive companion changed after first use; restart required.");
}

void RefreshDirectorylessImageOverlayIndex() {
    std::unordered_map<std::string, std::vector<std::string>> targets_by_basename;
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (!spec.directoryless) continue;
        std::string basename = GetPathBasename(spec.image_relative);
        basename.resize(basename.find_last_of('.'));
        targets_by_basename[basename].push_back(spec.image_relative);
        targets_by_basename[basename].push_back(
            GetDirectorylessArchiveTargetForSpec(spec, ".lvz"));
    }

    std::vector<std::string> changed_targets;
    AcquireSRWLockExclusive(&g_overlay_lock);
    g_directoryless_img_overlays.clear();
    g_directoryless_img_file_targets.clear();
    for (const auto& overlay : g_overlay) {
        const std::size_t dot = overlay.first.find_last_of('.');
        if (dot == std::string::npos) continue;
        const std::string extension = overlay.first.substr(dot);
        if (_stricmp(extension.c_str(), ".img") != 0 &&
            _stricmp(extension.c_str(), ".lvz") != 0) continue;
        std::string basename = GetPathBasename(overlay.first);
        basename.resize(basename.find_last_of('.'));
        const auto targets = targets_by_basename.find(basename);
        if (targets == targets_by_basename.end()) continue;

        for (const auto& candidate : overlay.second) {
            const OverlayEntry& entry = candidate.second;
            if (HasSiblingDirectoryFile(entry.full_path)) continue;
            std::vector<std::string> file_targets;
            for (const std::string& target : targets->second) {
                const std::size_t target_dot = target.find_last_of('.');
                if (target_dot == std::string::npos ||
                    _stricmp(target.c_str() + target_dot, extension.c_str()) != 0) continue;
                AddOverlayCandidate(g_directoryless_img_overlays, target, entry);
                changed_targets.push_back(target);
                file_targets.push_back(target);
            }
            if (!file_targets.empty())
                g_directoryless_img_file_targets[NormalizeAbsolutePathKey(entry.full_path)] =
                    std::move(file_targets);
        }
    }
    ReleaseSRWLockExclusive(&g_overlay_lock);

    std::sort(changed_targets.begin(), changed_targets.end(),
        [](const std::string& left, const std::string& right) {
            return _stricmp(left.c_str(), right.c_str()) < 0;
        });
    changed_targets.erase(
        std::unique(changed_targets.begin(), changed_targets.end(),
            [](const std::string& left, const std::string& right) {
                return _stricmp(left.c_str(), right.c_str()) == 0;
            }),
        changed_targets.end());
    for (const std::string& target : changed_targets)
        MarkDirectorylessArchiveTargetDirty(target);
}

bool IsArchiveScanExcludedDirectory(const char* name) {
    return _stricmp(name, "modloader") == 0 ||
        _stricmp(name, "mods") == 0 ||
        _stricmp(name, ".data") == 0 ||
        _stricmp(name, ".git") == 0 ||
        _stricmp(name, "plugins") == 0 ||
        _stricmp(name, "scripts") == 0 ||
        _stricmp(name, "logs") == 0 ||
        _stricmp(name, "reshade-shaders") == 0;
}

void ScanArchivePairsInDirectory(
    const std::string& full_directory,
    const std::string& relative_directory,
    std::vector<ArchiveSpec>& discovered,
    std::size_t depth = 0) {
    if (depth > 16) return;

    std::string pattern = full_directory;
    if (!pattern.empty() && pattern.back() != '\\') pattern.push_back('\\');
    pattern.push_back('*');

    WIN32_FIND_DATAA find_data{};
    HANDLE find = FindFirstFileA(ExtendedLengthPathA(pattern).c_str(), &find_data);
    if (find == INVALID_HANDLE_VALUE) return;

    do {
        const char* name = find_data.cFileName;
        if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;
        if (find_data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        const std::string full_path = full_directory + "\\" + name;
        const std::string relative_path = relative_directory.empty()
            ? name : relative_directory + "\\" + name;
        if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!IsArchiveScanExcludedDirectory(name))
                ScanArchivePairsInDirectory(full_path, relative_path, discovered, depth + 1);
            continue;
        }

        std::string normalized_relative = relative_path;
        for (char& ch : normalized_relative) {
            if (ch == '/') ch = '\\';
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        const std::size_t dot = normalized_relative.find_last_of('.');
        if (dot == std::string::npos ||
            normalized_relative.compare(dot, std::string::npos, ".dir") != 0) continue;

        const std::string image_relative = normalized_relative.substr(0, dot) + ".img";
        if (!IsRegularFileA(g_game_path + image_relative)) continue;

        const std::string id = "custom_" + std::to_string(HashPath(image_relative));
        const bool duplicate = std::any_of(
            discovered.begin(), discovered.end(),
            [&image_relative](const ArchiveSpec& spec) {
                return _stricmp(spec.image_relative.c_str(), image_relative.c_str()) == 0;
            });
        if (duplicate) continue;

        ArchiveSpec spec;
        spec.id = id;
        spec.directory_relative = normalized_relative;
        spec.image_relative = image_relative;
        spec.source_data_file = "@filesystem";
        // A filesystem scan only proves that a pair exists. Only a DAT
        // declaration grants stock/basename routing semantics.
        spec.stock = false;
        discovered.push_back(std::move(spec));
    } while (FindNextFileA(find, &find_data));

    FindClose(find);
}

void DiscoverOnDiskArchivePairs() {
    std::vector<ArchiveSpec> scanned;
    std::string root = g_game_path;
    while (!root.empty() && (root.back() == '\\' || root.back() == '/'))
        root.pop_back();
    ScanArchivePairsInDirectory(root, "", scanned);

    AcquireSRWLockExclusive(&g_discovered_archive_lock);
    g_discovered_archive_specs.erase(
        std::remove_if(g_discovered_archive_specs.begin(), g_discovered_archive_specs.end(),
            [](const ArchiveSpec& spec) {
                return spec.source_data_file == "@filesystem";
            }),
        g_discovered_archive_specs.end());
    g_discovered_archive_specs.insert(
        g_discovered_archive_specs.end(), scanned.begin(), scanned.end());
    ReleaseSRWLockExclusive(&g_discovered_archive_lock);
}

modloader_plugin_t* g_plugin = nullptr;
modloader_shdata_t* g_bridge_resolver_shared_data = nullptr;
TargetProfile g_target;
bool g_started = false;

// Runtime diagnostics distinguish Mod Loader discovery/registration from actual
// game file-open redirection. The first 128 redirected paths are logged verbosely;
// aggregate counters remain available for the whole session.
volatile LONG g_diag_loose_installed = 0;
volatile LONG g_diag_img_entries_installed = 0;
volatile LONG g_diag_archive_pairs_installed = 0;
volatile LONG g_diag_dat_entries_installed = 0;
volatile LONG g_diag_uninstalled = 0;
volatile LONG g_diag_redirect_attempts = 0;
volatile LONG g_diag_redirect_successes = 0;
volatile LONG g_diag_redirect_failures = 0;
volatile LONG g_diag_redirected_read_handles = 0;
volatile LONG g_diag_redirect_read_calls = 0;
volatile LONG g_diag_redirect_read_bytes = 0;
volatile LONG g_diag_redirect_log_budget = 0;

void LogVcsfs(const char* message) {
    if (g_plugin && g_plugin->loader && g_plugin->loader->Log)
        g_plugin->loader->Log(message);
    else
        OutputDebugStringA(message);
}

IatHook g_create_file_a_hook;
IatHook g_create_file_w_hook;
IatHook g_read_file_hook;
IatHook g_find_first_file_a_hook;
IatHook g_find_first_file_ex_w_hook;
IatHook g_get_file_attributes_a_hook;
IatHook g_get_file_attributes_w_hook;
IatHook g_get_file_attributes_ex_a_hook;
IatHook g_get_file_attributes_ex_w_hook;
IatHook g_find_first_file_ex_a_hook;
IatHook g_bink_open_hook;
IatHook g_bass_stream_create_file_hook;
IatHook g_bass_music_load_hook;
IatHook g_bass_sample_load_hook;
IatHook g_mpg123_open_hook;
modloader::vcs_x64::InlineHook g_txd_load_from_path_hook;
PVOID volatile g_txd_load_from_path_trampoline = nullptr;
struct LoadedTxdEntry {
    std::string logical_path;
    std::string resolved_path;
    bool restart_log_sent = false;
};
SRWLOCK g_loaded_txd_lock = SRWLOCK_INIT;
std::unordered_map<int, LoadedTxdEntry> g_loaded_txd_slots;
using BinkOpenFn = void* (__cdecl*)(LPCSTR, unsigned int);
using BassStreamCreateFileFn = DWORD (WINAPI*)(BOOL, const void*, ULONGLONG, ULONGLONG, DWORD);
using BassMusicLoadFn = DWORD (WINAPI*)(BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
using BassSampleLoadFn = DWORD (WINAPI*)(BOOL, const void*, ULONGLONG, DWORD, DWORD, DWORD);
using Mpg123OpenFn = int (__cdecl*)(void*, const char*);
using TxdLoadFromPathFn = bool (__fastcall*)(int, const char*);
BinkOpenFn g_bink_open_original = nullptr;
BassStreamCreateFileFn g_bass_stream_create_file_original = nullptr;
BassMusicLoadFn g_bass_music_load_original = nullptr;
BassSampleLoadFn g_bass_sample_load_original = nullptr;
Mpg123OpenFn g_mpg123_open_original = nullptr;

using FindFirstFileExAFn = HANDLE(WINAPI*)(
    LPCSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
using GetFileAttributesAFn = DWORD(WINAPI*)(LPCSTR);
using GetFileAttributesWFn = DWORD(WINAPI*)(LPCWSTR);
using GetFileAttributesExAFn = BOOL(WINAPI*)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using GetFileAttributesExWFn = BOOL(WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using CreateFileAFn = HANDLE(WINAPI*)(
    LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using CreateFileWFn = HANDLE(WINAPI*)(
    LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FindFirstFileAFn = HANDLE(WINAPI*)(LPCSTR, LPWIN32_FIND_DATAA);
using FindFirstFileExWFn = HANDLE(WINAPI*)(
    LPCWSTR, FINDEX_INFO_LEVELS, LPVOID, FINDEX_SEARCH_OPS, LPVOID, DWORD);
using ReadFileFn = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);

void LogRedirect(const char* api, const char* requested,
                  const std::string& replacement, bool opened, DWORD error) {
    if (opened) InterlockedIncrement(&g_diag_redirect_successes);
    else InterlockedIncrement(&g_diag_redirect_failures);

    const LONG slot = InterlockedIncrement(&g_diag_redirect_log_budget);
    if (slot > 128) return;

    std::string message = "std.vcsfs: runtime ";
    message += api;
    message += opened ? " REDIRECT_OK requested='" : " REDIRECT_FAILED requested='";
    message += requested ? requested : "(null)";
    message += "' replacement='";
    message += replacement;
    message += "'";
    if (!opened) {
        message += " win32_error=";
        message += std::to_string(error);
    }
    LogVcsfs(message.c_str());
}

void TrackRedirectedHandle(HANDLE handle, const std::string& path) {
    if (handle == INVALID_HANDLE_VALUE) return;
    RedirectedHandleInfo info;
    info.path = path;
    if (!GetFileInformationByHandle(handle, &info.identity)) return;
    AcquireSRWLockExclusive(&g_redirected_handles_lock);
    g_redirected_handles[handle] = std::move(info);
    ReleaseSRWLockExclusive(&g_redirected_handles_lock);
}

BOOL WINAPI HookReadFile(
    HANDLE file, LPVOID buffer, DWORD bytes_to_read,
    LPDWORD bytes_read, LPOVERLAPPED overlapped) {
    const auto original = reinterpret_cast<ReadFileFn>(g_read_file_hook.original);
    if (!original) return ::ReadFile(file, buffer, bytes_to_read, bytes_read, overlapped);

    const BOOL result = original(file, buffer, bytes_to_read, bytes_read, overlapped);
    if (!result || !bytes_read || *bytes_read == 0) return result;

    RedirectedHandleInfo tracked;
    bool found = false;
    AcquireSRWLockShared(&g_redirected_handles_lock);
    const auto it = g_redirected_handles.find(file);
    if (it != g_redirected_handles.end()) {
        tracked = it->second;
        found = true;
    }
    ReleaseSRWLockShared(&g_redirected_handles_lock);
    if (!found) return result;

    BY_HANDLE_FILE_INFORMATION current{};
    const bool same_file = GetFileInformationByHandle(file, &current) &&
        current.dwVolumeSerialNumber == tracked.identity.dwVolumeSerialNumber &&
        current.nFileIndexHigh == tracked.identity.nFileIndexHigh &&
        current.nFileIndexLow == tracked.identity.nFileIndexLow;
    if (!same_file) {
        AcquireSRWLockExclusive(&g_redirected_handles_lock);
        g_redirected_handles.erase(file);
        ReleaseSRWLockExclusive(&g_redirected_handles_lock);
        return result;
    }

    InterlockedIncrement(&g_diag_redirect_read_calls);
    InterlockedExchangeAdd(&g_diag_redirect_read_bytes, static_cast<LONG>(*bytes_read));

    bool log_first_read = false;
    AcquireSRWLockExclusive(&g_redirected_handles_lock);
    const auto current_it = g_redirected_handles.find(file);
    if (current_it != g_redirected_handles.end() &&
        !current_it->second.first_read_logged) {
        current_it->second.first_read_logged = true;
        log_first_read = true;
    }
    ReleaseSRWLockExclusive(&g_redirected_handles_lock);

    if (log_first_read) {
        InterlockedIncrement(&g_diag_redirected_read_handles);
        std::string message = "std.vcsfs: runtime ReadFile CONFIRMED path='";
        message += tracked.path;
        message += "' first_read_bytes=";
        message += std::to_string(*bytes_read);
        LogVcsfs(message.c_str());
    }
    return result;
}

bool IsAbsolutePathA(const char* path) {
    if (!path || !path[0]) return false;
    if (path[0] == '\\' || path[0] == '/') return true;
    return path[1] == ':';
}

std::string NormalizeGameRoot(const char* path) {
    if (!path || !path[0]) return {};
    std::string root(path);
    for (char& ch : root) {
        if (ch == '/') ch = '\\';
    }
    while (!root.empty() && root.back() == '\\') root.pop_back();
    if (root.empty()) return {};
    root.push_back('\\');
    return root;
}

std::string NormalizeRelativePath(const char* path, std::size_t length) {
    if (!path || !length) return {};

    std::string result;
    std::size_t pos = 0;

    while (pos < length) {
        while (pos < length && (path[pos] == '\\' || path[pos] == '/')) ++pos;
        const std::size_t start = pos;
        while (pos < length && path[pos] != '\\' && path[pos] != '/') ++pos;
        if (start == pos) continue;

        std::string part(path + start, pos - start);
        if (part == "." || part.empty()) continue;
        if (part == ".." || part.find(':') != std::string::npos) return {};

        for (char& ch : part) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }

        if (!result.empty()) result.push_back('\\');
        result += part;
    }

    return result;
}

bool GetRelativeKeyFromFile(const modloader_file_t* file, std::string& key) {
    if (!file || !file->buffer || (file->flags & MODLOADER_FF_IS_DIRECTORY)) return false;
    const uint32_t path_length = modloader_file_path_length(file);
    const uint32_t relative_offset = modloader_file_mod_relative_offset(file);
    if (relative_offset > path_length) return false;
    const std::size_t length = static_cast<std::size_t>(path_length - relative_offset);
    key = NormalizeRelativePath(file->buffer + relative_offset, length);
    return !key.empty();
}

std::string GetModNameFromFile(const modloader_file_t* file) {
    if (!file || !file->buffer) return {};
    const std::uint32_t path_length = modloader_file_path_length(file);
    const std::uint32_t relative_offset = modloader_file_mod_relative_offset(file);
    if (!relative_offset || relative_offset > path_length) return {};

    std::size_t end = relative_offset;
    while (end && (file->buffer[end - 1] == '\\' ||
                   file->buffer[end - 1] == '/')) --end;
    std::size_t start = end;
    while (start && file->buffer[start - 1] != '\\' &&
                    file->buffer[start - 1] != '/') --start;
    if (start == end) return {};

    std::string name(file->buffer + start, end - start);
    for (char& ch : name)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return name;
}

std::uint32_t GetEffectiveModPriority(
    const std::string& mod_name, std::uint32_t configured_priority) {
    // The executable root is a compatibility fallback, never a higher
    // priority than a mod installed in the original Mod Loader folder.
    return mod_name.empty() ? 0u : configured_priority;
}

bool BuildModFilePath(const modloader_file_t* file, std::string& full_path) {
    if (!file || !file->buffer || !g_game_path.size()) return false;

    const std::size_t length = modloader_file_path_length(file);
    if (!length) return false;

    const std::string stored_path(file->buffer, length);
    if (stored_path.empty()) return false;

    if (IsAbsolutePathA(stored_path.c_str())) {
        full_path = stored_path;
    } else {
        std::size_t first = 0;
        while (first < stored_path.size() &&
               (stored_path[first] == '\\' || stored_path[first] == '/')) ++first;
        full_path = g_game_path + stored_path.substr(first);
    }
    return !full_path.empty();
}

std::uint64_t HashPath(const std::string& key) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : key) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    return hash ? hash : 1ull;
}


struct DataSpec {
    const char* id;
    const char* target_relative;
};

struct DataState {
    bool dirty = true;
    bool ready = false;
    bool used = false;
    bool restart_log_sent = false;
};

struct DataDirective {
    std::string section;
    std::uint32_t level = 0;
    std::string path;
    bool has_path = false;
};

struct ReadmeOverlay {
    OverlayEntry entry;
    std::vector<DataDirective> dat_directives;
    std::string ide_text;
    std::string carcols_text;
    std::string handling_text;
    std::string weapon_text;
};

struct CustomArchiveRegistration {
    std::string image_path;
    std::string mod_name;
    std::uint32_t priority = 50;
    std::uint64_t mod_id = 0;
};

bool GetArchivePairInfo(
    const std::string& relative_key,
    std::string& directory_relative,
    std::string& image_relative,
    std::string& archive_id);
bool IsStockArchiveId(const std::string& archive_id);
std::vector<CustomArchiveRegistration> CollectCustomArchiveRegistrations();
bool BuildStreamResourceArchiveRegistrations(
    std::vector<CustomArchiveRegistration>& registrations);
bool HasCustomArchiveRegistrations();
bool HasStreamResources();
void MarkStreamResourceDataDirty();
std::string ExtendedLengthPathA(const std::string& path);

constexpr DataSpec kDataSpecs[] = {
    {"gta_vcs", "data\\gta_vcs.dat"},
    {"default", "data\\default.dat"},
    // Older VCS PC data sets retain the GTA_VC.DAT filename.
    {"gta_vcs", "data\\gta_vc.dat"},
};

// IMG is accepted as the original GTA III/VC spelling and normalized to VCS CDIMAGE.
const char* const kGtaDatSections[] = {
    "IMG", "IMAGEPATH", "CDIMAGE", "TEXDICTION", "MODELFILE",
    "IDE", "COLFILE", "MAPZONE", "IPL", "HIERFILE", "SPLASH",
    // VCS-specific directives consumed by CFileLoader::ParseLevelFile.
    // These are not part of the original III/VC/SA gtadat_traits table.
    "PARTICLES", "PEDGRP", "POPCYCLE", "TIMECYCLE", "FRONTEND",
    "P2DFX", "CARCOLS", "VEHAUDIO", "EXIT"
};

// The upstream gtadat_traits merger uses one canonical section order for both
// gta.dat and default.dat. Section order is significant to the game's loaders.
const char* const* GetDataSectionOrder(std::size_t& count) {
    count = sizeof(kGtaDatSections) / sizeof(kGtaDatSections[0]);
    return kGtaDatSections;
}

SRWLOCK g_data_lock = SRWLOCK_INIT;
SRWLOCK g_readme_lock = SRWLOCK_INIT;
std::unordered_map<std::string, ReadmeOverlay> g_readme_overlays;
SRWLOCK g_ide_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_ide_cache_paths;
std::uint64_t g_ide_cache_generation = 0;
bool g_ide_restart_log_sent = false;
SRWLOCK g_carcols_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_carcols_cache_paths;
std::uint64_t g_carcols_cache_generation = 0;
bool g_carcols_restart_log_sent = false;
SRWLOCK g_handling_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_handling_cache_paths;
std::uint64_t g_handling_cache_generation = 0;
bool g_handling_restart_log_sent = false;
SRWLOCK g_pedstats_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_pedstats_cache_paths;
std::uint64_t g_pedstats_cache_generation = 0;
bool g_pedstats_restart_log_sent = false;
SRWLOCK g_surface_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_surface_cache_paths;
std::uint64_t g_surface_cache_generation = 0;
bool g_surface_restart_log_sent = false;
SRWLOCK g_ped_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_ped_cache_paths;
std::uint64_t g_ped_cache_generation = 0;
bool g_ped_restart_log_sent = false;
SRWLOCK g_pedgrp_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_pedgrp_cache_paths;
std::uint64_t g_pedgrp_cache_generation = 0;
bool g_pedgrp_restart_log_sent = false;
SRWLOCK g_weapon_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_weapon_cache_paths;
std::uint64_t g_weapon_cache_generation = 0;
bool g_weapon_restart_log_sent = false;
SRWLOCK g_object_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_object_cache_paths;
std::uint64_t g_object_cache_generation = 0;
bool g_object_restart_log_sent = false;
SRWLOCK g_particle_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_particle_cache_paths;
std::uint64_t g_particle_cache_generation = 0;
bool g_particle_restart_log_sent = false;
SRWLOCK g_text_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_text_cache_paths;
std::uint64_t g_text_cache_generation = 0;
bool g_text_restart_log_sent = false;
SRWLOCK g_extended_data_cache_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::string> g_extended_data_cache_paths;
std::uint64_t g_extended_data_cache_generation = 0;
bool g_extended_data_restart_log_sent = false;
std::unordered_map<std::string, std::unordered_map<std::string, OverlayEntry>> g_data_overlays;
std::unordered_map<std::string, DataState> g_data_states;

std::string TrimAscii(const std::string& value) {
    std::size_t first = 0;
    while (first < value.size() &&
           std::isspace(static_cast<unsigned char>(value[first]))) ++first;
    std::size_t last = value.size();
    while (last > first &&
           std::isspace(static_cast<unsigned char>(value[last - 1]))) --last;
    return value.substr(first, last - first);
}

std::string UpperAscii(std::string value) {
    for (char& ch : value)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return value;
}

std::string NormalizeDataPath(std::string value) {
    value = TrimAscii(value);
    for (char& ch : value) {
        if (ch == '/') ch = '\\';
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

bool GetDataTargetForPath(const std::string& key, std::string& target_id) {
    const std::size_t slash = key.find_last_of('\\');
    const std::string filename = slash == std::string::npos
        ? key : key.substr(slash + 1);

    if (filename == "gta.dat" || filename == "gta_vc.dat" ||
        filename == "gta3.dat" || filename == "gta_vcs.dat") {
        target_id = "gta_vcs";
        return true;
    }
    if (filename == "default.dat") {
        target_id = "default";
        return true;
    }
    return false;
}

bool ParseGtaDatLine(
    const std::string& raw_line, DataDirective& directive, bool& ignored_line) {
    const std::string line = TrimAscii(raw_line);
    ignored_line = false;
    if (line.empty() || line[0] == '#' || line[0] == ';' ||
        (line.size() > 1 && line[0] == '/' && line[1] == '/')) {
        ignored_line = true;
        return false;
    }

    const std::size_t section_end = line.find_first_of(" \t");
    const std::string section = UpperAscii(
        section_end == std::string::npos ? line : line.substr(0, section_end));

    bool known_section = false;
    for (const char* known : kGtaDatSections) {
        if (section == known) {
            known_section = true;
            break;
        }
    }
    // Match the original data preloader: directives outside its known
    // section table are ignored rather than copied into the merged cache.
    if (!known_section) {
        ignored_line = true;
        return false;
    }

    directive = DataDirective{};
    // GTA III/VC Mod Loader data files use IMG, while the VCS x64 executable
    // recognizes CDIMAGE. Normalize the upstream directive at the VCS boundary
    // so the native parser receives the directive it actually implements.
    directive.section = section == "IMG" ? "CDIMAGE" : section;

    std::string remainder = section_end == std::string::npos
        ? std::string() : TrimAscii(line.substr(section_end + 1));

    if (section == "COLFILE") {
        const std::size_t level_end = remainder.find_first_of(" \t");
        if (level_end == std::string::npos) return false;
        const std::string level_text = remainder.substr(0, level_end);
        // Match upstream gtadat_traits: std::stoi parses a signed int and the
        // result is stored in uint32_t. VCS DATs can therefore carry negative
        // COLFILE sentinels, which intentionally wrap to their 32-bit value.
        // The original parser also leaves the default level (zero) in place
        // when the token is malformed, rather than rejecting the whole line.
        try {
            directive.level = static_cast<std::uint32_t>(std::stoi(level_text));
        } catch (const std::logic_error&) {
            // Preserve the upstream default level of zero.
        }
        remainder = TrimAscii(remainder.substr(level_end + 1));
    }

    if (remainder.empty()) return false;
    directive.path = NormalizeDataPath(remainder);
    directive.has_path = !directive.path.empty();
    return directive.has_path;
}

bool IsReadmeTextPath(const std::string& key) {
    const std::size_t dot = key.find_last_of('.');
    return dot != std::string::npos &&
        _stricmp(key.c_str() + dot + 1, "txt") == 0;
}

bool ReadTextFileA(
    const std::string& full_path, std::string& content,
    std::uint64_t maximum_bytes) {
    std::ifstream input(ExtendedLengthPathA(full_path), std::ios::binary);
    if (!input) return false;

    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length <= 0 || static_cast<std::uint64_t>(length) > maximum_bytes)
        return false;
    input.seekg(0, std::ios::beg);

    std::string bytes(static_cast<std::size_t>(length), '\0');
    input.read(&bytes[0], static_cast<std::streamsize>(length));
    if (!input) return false;

    if (bytes.size() >= 3 &&
        static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        content.assign(bytes.begin() + 3, bytes.end());
        return true;
    }

    const bool utf16_le = bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE;
    const bool utf16_be = bytes.size() >= 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xFE &&
        static_cast<unsigned char>(bytes[1]) == 0xFF;
    if (utf16_le || utf16_be) {
        const std::size_t payload_length = (bytes.size() - 2) / 2;
        std::wstring wide;
        wide.reserve(payload_length);
        for (std::size_t i = 0; i < payload_length; ++i) {
            const unsigned char first =
                static_cast<unsigned char>(bytes[2 + i * 2]);
            const unsigned char second =
                static_cast<unsigned char>(bytes[3 + i * 2]);
            const wchar_t value = utf16_le
                ? static_cast<wchar_t>(first | (static_cast<unsigned int>(second) << 8))
                : static_cast<wchar_t>(second | (static_cast<unsigned int>(first) << 8));
            wide.push_back(value);
        }
        if (wide.empty()) {
            content.clear();
            return true;
        }
        const int required = WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
            nullptr, 0, nullptr, nullptr);
        if (required <= 0) return false;
        content.resize(static_cast<std::size_t>(required));
        return WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
            &content[0], required, nullptr, nullptr) == required;
    }

    content = std::move(bytes);
    return true;
}

bool ReadReadmeTextFile(const std::string& full_path, std::string& content) {
    // README files are intentionally bounded; extended game data files use
    // the larger reader below and must not inherit this 60 KB limit.
    return ReadTextFileA(full_path, content, 60000);
}

// Match the original Mod Loader's datalib::gta3::trim_config_line semantics:
// leading/trailing whitespace is removed, control characters and commas become
// spaces, and '#' / ';' start comments. README readers must see the same tokens
// regardless of how a mod author formats a configuration line.
std::string NormalizeReadmeConfigLine(std::string line) {
    bool trim_front = true;
    std::size_t trim_back = std::string::npos;

    for (std::size_t pos = 0; pos < line.size(); ++pos) {
        const unsigned char ch = static_cast<unsigned char>(line[pos]);
        if (ch <= ' ' || ch == ',') {
            if (trim_back == std::string::npos) trim_back = pos;
            line[pos] = ' ';
        } else if (ch == '#' || ch == ';') {
            if (trim_back == std::string::npos) trim_back = pos;
            line.erase(pos);
            break;
        } else {
            trim_back = std::string::npos;
            if (trim_front) {
                trim_front = false;
                line.erase(0, pos);
                pos = 0;
            }
        }
    }

    if (trim_front) line.clear();
    else if (trim_back != std::string::npos) line.erase(trim_back);
    return line;
}

bool ReadExtendedDataTextFile(
    const std::string& full_path, std::string& content) {
    constexpr std::uint64_t kMaximumExtendedDataBytes = 64ull * 1024ull * 1024ull;
    return ReadTextFileA(full_path, content, kMaximumExtendedDataBytes);
}

bool ParseReadmeDatDirectives(
    const std::string& content, std::vector<DataDirective>& directives) {
    static const std::regex readme_dat_line(
        R"(^(?:IDE|IPL|IMG|CDIMAGE|COLFILE\s+\d+|TEXDICTION|MODELFILE|MAPZONE|HIERFILE)\s+\w+[\\/].*\.(?:IDE|IPL|ZON|IMG|COL|TXD|DFF)\s*$)",
        std::regex_constants::ECMAScript | std::regex_constants::icase |
        std::regex_constants::optimize);

    std::istringstream lines(content);
    std::string line;
    while (std::getline(lines, line)) {
        line = NormalizeReadmeConfigLine(std::move(line));
        if (line.empty() || !std::regex_match(line, readme_dat_line)) continue;

        DataDirective directive;
        bool ignored_line = false;
        if (ParseGtaDatLine(line, directive, ignored_line))
            directives.push_back(std::move(directive));
    }
    return !directives.empty();
}

bool TryParseReadmeIdeLine(
    const std::string& line, const char* section) {
    const std::size_t token_end = line.find_first_of(" \t,");
    const std::string first_token = line.substr(0, token_end);
    if (first_token.empty()) return false;

    std::vector<std::string> sources;
    sources.push_back(std::string(section) + "\n" + line + "\nend\n");
    std::string parsed;
    return vcs_ide_merge::MergeTexts(sources, parsed) &&
        parsed.find(first_token) != std::string::npos;
}

bool TryParseReadmeCarcolsLine(const std::string& line) {
    static const std::regex readme_car_line(
        R"(^\w+\s*(?:((?: (?: \d+){2})+)|((?: (?: \d+){4})+))\s*$)",
        std::regex_constants::ECMAScript | std::regex_constants::optimize);
    if (!std::regex_match(line, readme_car_line)) return false;

    const std::size_t token_end = line.find_first_of(" \t,");
    const std::string first_token = line.substr(0, token_end);
    if (first_token.empty()) return false;

    std::vector<std::string> sources;
    sources.push_back("car\n" + line + "\nend\n");
    std::string parsed;
    return vcs_carcols_merge::MergeTexts(sources, parsed) &&
        parsed.find(first_token) != std::string::npos;
}

bool TryParseReadmeHandlingLine(const std::string& line) {
    return vcs_handling_merge::IsValidLine(line);
}

bool TryParseReadmeWeaponLine(const std::string& line) {
    return vcs_weapon_merge::IsValidReadmeLine(line);
}

bool ParseReadmeOverlay(
    const std::string& full_path, const OverlayEntry& entry, ReadmeOverlay& readme) {
    std::string content;
    if (!ReadReadmeTextFile(full_path, content)) return false;

    readme = ReadmeOverlay{};
    readme.entry = entry;
    ParseReadmeDatDirectives(content, readme.dat_directives);

    std::vector<std::string> ide_cars;
    std::vector<std::string> ide_peds;
    std::vector<std::string> carcols_cars;
    std::vector<std::string> handling_lines;
    std::vector<std::string> weapon_lines;
    std::istringstream lines(content);
    std::string line;
    while (std::getline(lines, line)) {
        line = NormalizeReadmeConfigLine(std::move(line));
        if (line.empty()) continue;

        if (TryParseReadmeIdeLine(line, "cars")) {
            ide_cars.push_back(line);
            continue;
        }
        if (TryParseReadmeIdeLine(line, "peds")) {
            ide_peds.push_back(line);
            continue;
        }
        if (TryParseReadmeCarcolsLine(line)) {
            carcols_cars.push_back(line);
            continue;
        }
        if (TryParseReadmeHandlingLine(line)) {
            handling_lines.push_back(line);
            continue;
        }
        if (TryParseReadmeWeaponLine(line))
            weapon_lines.push_back(line);
    }

    std::ostringstream ide_source;
    if (!ide_cars.empty()) {
        ide_source << "cars\n";
        for (const std::string& item : ide_cars) ide_source << item << '\n';
        ide_source << "end\n";
    }
    if (!ide_peds.empty()) {
        ide_source << "peds\n";
        for (const std::string& item : ide_peds) ide_source << item << '\n';
        ide_source << "end\n";
    }
    readme.ide_text = ide_source.str();

    if (!carcols_cars.empty()) {
        std::ostringstream carcols_source;
        carcols_source << "car\n";
        for (const std::string& item : carcols_cars) carcols_source << item << '\n';
        carcols_source << "end\n";
        readme.carcols_text = carcols_source.str();
    }

    if (!handling_lines.empty()) {
        std::ostringstream handling_source;
        for (const std::string& item : handling_lines) handling_source << item << '\n';
        readme.handling_text = handling_source.str();
    }

    if (!weapon_lines.empty()) {
        std::ostringstream weapon_source;
        for (const std::string& item : weapon_lines) weapon_source << item << '\n';
        readme.weapon_text = weapon_source.str();
    }

    return !readme.dat_directives.empty() ||
        !readme.ide_text.empty() || !readme.carcols_text.empty() ||
        !readme.handling_text.empty() || !readme.weapon_text.empty();
}

bool RemoveReadmeOverlay(
    const std::string& full_path, ReadmeOverlay* removed_readme = nullptr) {
    const std::string key = NormalizeAbsolutePathKey(full_path);
    AcquireSRWLockExclusive(&g_readme_lock);
    const auto found = g_readme_overlays.find(key);
    if (found == g_readme_overlays.end()) {
        ReleaseSRWLockExclusive(&g_readme_lock);
        return false;
    }
    if (removed_readme) *removed_readme = found->second;
    g_readme_overlays.erase(found);
    ReleaseSRWLockExclusive(&g_readme_lock);
    return true;
}

std::vector<ReadmeOverlay> GetReadmeOverlaysInOrder() {
    std::vector<ReadmeOverlay> readmes;
    AcquireSRWLockShared(&g_readme_lock);
    readmes.reserve(g_readme_overlays.size());
    for (const auto& item : g_readme_overlays)
        readmes.push_back(item.second);
    ReleaseSRWLockShared(&g_readme_lock);

    std::sort(readmes.begin(), readmes.end(),
        [](const ReadmeOverlay& left, const ReadmeOverlay& right) {
            if (left.entry.priority != right.entry.priority)
                return left.entry.priority < right.entry.priority;
            if (left.entry.mod_name.empty() != right.entry.mod_name.empty())
                return left.entry.mod_name.empty();
            if (!left.entry.mod_name.empty() &&
                _stricmp(left.entry.mod_name.c_str(), right.entry.mod_name.c_str()) != 0)
                return _stricmp(left.entry.mod_name.c_str(), right.entry.mod_name.c_str()) < 0;
            if (left.entry.mod_id != right.entry.mod_id)
                return left.entry.mod_id < right.entry.mod_id;
            return _stricmp(
                left.entry.full_path.c_str(), right.entry.full_path.c_str()) < 0;
        });
    return readmes;
}

std::string GetReadmeIdeText() {
    std::string text;
    for (const ReadmeOverlay& readme : GetReadmeOverlaysInOrder())
        text += readme.ide_text;
    return text;
}

std::string GetReadmeCarcolsText() {
    std::string text;
    for (const ReadmeOverlay& readme : GetReadmeOverlaysInOrder())
        text += readme.carcols_text;
    return text;
}

std::string GetReadmeHandlingText() {
    std::string text;
    for (const ReadmeOverlay& readme : GetReadmeOverlaysInOrder())
        text += readme.handling_text;
    return text;
}

std::string GetReadmeWeaponText() {
    std::string text;
    for (const ReadmeOverlay& readme : GetReadmeOverlaysInOrder())
        text += readme.weapon_text;
    return text;
}

void MarkReadmeDataDirty() {
    AcquireSRWLockExclusive(&g_data_lock);
    DataState& state = g_data_states["gta_vcs"];
    state.dirty = true;
    if (state.used && state.ready) {
        if (!state.restart_log_sent) {
            LogVcsfs("std.vcsfs: readme DAT directives changed after gta_vcs.dat was opened; restart the game to apply them.");
            state.restart_log_sent = true;
        }
    } else {
        state.ready = false;
    }
    ReleaseSRWLockExclusive(&g_data_lock);
}

std::string DataDirectiveKey(const DataDirective& directive) {
    // Match the upstream gtadat_traits key: section + normalized path.
    // COLFILE's level is stored as the value, so a higher-priority entry for
    // the same path replaces the previous level instead of creating a duplicate.
    std::string key = directive.section;
    key.push_back('|');
    key += directive.path;
    return key;
}

void DiscoverStockArchivesFromDataFile(
    const std::string& data_path, bool stock_archive = true) {
    std::string source_key = data_path;
    for (char& ch : source_key) {
        if (ch == '/') ch = '\\';
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    // Keep the last known archive registrations if a DAT cannot be opened.
    // In particular, optional game DAT paths may be absent on a given VCS build.
    std::ifstream input(ExtendedLengthPathA(data_path), std::ios::binary);
    if (!input) {
        LogVcsfs(("std.vcsfs: could not open DAT '" + data_path +
            "' while discovering IMG archives; previous registrations were preserved.").c_str());
        return;
    }

    AcquireSRWLockExclusive(&g_discovered_archive_lock);
    g_discovered_archive_specs.erase(
        std::remove_if(g_discovered_archive_specs.begin(), g_discovered_archive_specs.end(),
            [&source_key](const ArchiveSpec& spec) {
                return spec.source_data_file == source_key;
            }),
        g_discovered_archive_specs.end());
    ReleaseSRWLockExclusive(&g_discovered_archive_lock);

    std::vector<ArchiveSpec> source_specs;

    auto archive_path_exists = [&](const std::string& relative_path) -> bool {
        const std::string key = NormalizeDataPath(relative_path);
        if (key.empty()) return false;
        const bool absolute_path = key[0] == '\\' ||
            key.find(':') != std::string::npos;
        const std::string full_path = absolute_path ? key : g_game_path + key;
        const DWORD attributes =
            GetFileAttributesA(ExtendedLengthPathA(full_path).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return true;

        AcquireSRWLockShared(&g_overlay_lock);
        const auto overlay = g_overlay.find(key);
        const bool present = overlay != g_overlay.end() &&
            FindBestOverlay(overlay->second) != nullptr;
        ReleaseSRWLockShared(&g_overlay_lock);
        return present;
    };

    auto archive_pair_exists = [&](const std::string& image_path) -> bool {
        const std::size_t dot = image_path.find_last_of('.');
        if (dot == std::string::npos) return false;
        const std::string directory_path = image_path.substr(0, dot) + ".dir";
        if (IsRegularFileA(g_game_path + directory_path) &&
            IsRegularFileA(g_game_path + image_path)) return true;

        const std::string directory_key = NormalizeDataPath(directory_path);
        const std::string image_key = NormalizeDataPath(image_path);
        AcquireSRWLockShared(&g_overlay_lock);
        const auto directory_it = g_overlay.find(directory_key);
        const auto image_it = g_overlay.find(image_key);
        const OverlayEntry* selected_directory = nullptr;
        const OverlayEntry* selected_image = nullptr;
        const bool complete_pair = FindMatchingArchivePair(
            directory_it == g_overlay.end() ? nullptr : &directory_it->second,
            image_it == g_overlay.end() ? nullptr : &image_it->second,
            selected_directory, selected_image);
        ReleaseSRWLockShared(&g_overlay_lock);
        return complete_pair;
    };

    std::string line;
    std::vector<std::string> image_path_prefixes;
    while (std::getline(input, line)) {
        DataDirective directive;
        bool ignored_line = false;
        if (!ParseGtaDatLine(line, directive, ignored_line)) continue;

        if (directive.section == "IMAGEPATH") {
            image_path_prefixes.clear();
            std::size_t start = 0;
            while (start <= directive.path.size()) {
                const std::size_t separator = directive.path.find(';', start);
                std::string prefix = TrimAscii(directive.path.substr(
                    start, separator == std::string::npos
                        ? std::string::npos : separator - start));
                prefix = NormalizeDataPath(prefix);
                while (!prefix.empty() && prefix.back() == '\\')
                    prefix.pop_back();
                if (!prefix.empty()) image_path_prefixes.push_back(prefix);
                if (separator == std::string::npos) break;
                start = separator + 1;
            }
            continue;
        }
        if (directive.section != "CDIMAGE") continue;

        const std::string image_token = NormalizeDataPath(directive.path);
        const bool absolute_path = !image_token.empty() &&
            (image_token[0] == '\\' || image_token.find(':') != std::string::npos);
        const bool has_subdirectory =
            image_token.find_first_of("\\\\/") != std::string::npos;
        std::vector<std::string> image_candidates;
        if (!absolute_path && !has_subdirectory) {
            for (const std::string& prefix : image_path_prefixes)
                image_candidates.push_back(prefix + "\\" + image_token);
        }
        image_candidates.push_back(image_token);
        if (!absolute_path && has_subdirectory) {
            for (const std::string& prefix : image_path_prefixes)
                image_candidates.push_back(prefix + "\\" + image_token);
        }

        std::string image_relative;
        for (const std::string& candidate : image_candidates) {
            if (archive_pair_exists(candidate)) {
                image_relative = NormalizeDataPath(candidate);
                break;
            }
        }
        if (image_relative.empty()) {
            if (!absolute_path && !has_subdirectory &&
                !image_path_prefixes.empty()) {
                image_relative = image_path_prefixes.front() + "\\" + image_token;
            } else {
                image_relative = image_token;
            }
        }

        const std::size_t dot = image_relative.find_last_of('.');
        const std::size_t slash = image_relative.find_last_of('\\');
        if (dot == std::string::npos ||
            (slash != std::string::npos && dot < slash) ||
            _stricmp(image_relative.c_str() + dot + 1, "img") != 0) continue;

        const std::string stem = image_relative.substr(0, dot);
        const std::string directory_relative = stem + ".dir";
        const std::string world_master_relative = stem + ".lvz";
        const bool complete_pair = archive_pair_exists(image_relative);
        // Stories V1A world archives are a matched IMG/LVZ pair. A bare IMG
        // without either a DIR or its LVZ master is incomplete, not V1A.
        const bool complete_world_pair =
            archive_path_exists(image_relative) &&
            archive_path_exists(world_master_relative);
        if (!complete_pair &&
            (archive_path_exists(directory_relative) || !complete_world_pair)) continue;

        const std::size_t name_start = stem.find_last_of('\\');
        const std::string basename = name_start == std::string::npos
            ? stem : stem.substr(name_start + 1);
        if (basename.empty()) continue;
        // Base-game archives are addressed by their DAT basename. Mod-owned
        // archives need a path-derived ID so two folders may safely contain
        // identically named custom IMG pairs.
        const std::string id = stock_archive
            ? basename : "custom_" + std::to_string(HashPath(image_relative));

        bool already_known = std::any_of(
            source_specs.begin(), source_specs.end(),
            [&image_relative](const ArchiveSpec& spec) {
                return _stricmp(spec.image_relative.c_str(), image_relative.c_str()) == 0;
            });
        if (already_known) continue;

        ArchiveSpec spec;
        spec.id = id;
        spec.directory_relative = complete_pair ? directory_relative : std::string();
        spec.image_relative = image_relative;
        spec.source_data_file = source_key;
        spec.stock = stock_archive;
        spec.directoryless = !complete_pair;
        source_specs.push_back(std::move(spec));
    }

    AcquireSRWLockExclusive(&g_discovered_archive_lock);
    g_discovered_archive_specs.insert(
        g_discovered_archive_specs.end(), source_specs.begin(), source_specs.end());
    ReleaseSRWLockExclusive(&g_discovered_archive_lock);

    AcquireSRWLockShared(&g_discovered_archive_lock);
    const std::size_t discovered_count = g_discovered_archive_specs.size();
    ReleaseSRWLockShared(&g_discovered_archive_lock);
    const std::string message = "std.vcsfs: discovered " +
        std::to_string(discovered_count) +
        " additional IMG archive(s) from the VCS DAT files.";
    LogVcsfs(message.c_str());
}

bool EnsureDirectoryA(const std::string& path);

bool BuildDataCacheLocked(
    const DataSpec& spec,
    const std::unordered_map<std::string, OverlayEntry>& overlays,
    std::string& cache_path) {
    if (g_game_path.empty()) return false;

    std::size_t section_count = 0;
    const char* const* section_order = GetDataSectionOrder(section_count);
    std::vector<std::vector<DataDirective>> sections(section_count);
    std::unordered_map<std::string, std::pair<std::size_t, std::size_t>> indices;
    auto merge_file = [&](const std::string& path) -> bool {
        std::ifstream input(ExtendedLengthPathA(path), std::ios::binary);
        if (!input) return false;

        std::string line;
        bool first_line = true;
        while (std::getline(input, line)) {
            if (first_line && line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
            first_line = false;

            DataDirective directive;
            bool ignored_line = false;
            if (!ParseGtaDatLine(line, directive, ignored_line)) {
                if (ignored_line) continue;
                const std::string message =
                    "std.vcsfs: unsupported or malformed GTA DAT directive in " +
                    path + ": " + TrimAscii(line);
                LogVcsfs(message.c_str());
                return false;
            }
            std::size_t section_index = 0;
            while (section_index < section_count &&
                   directive.section != section_order[section_index]) ++section_index;
            if (section_index >= section_count) continue;

            const std::string key = DataDirectiveKey(directive);
            const auto existing = indices.find(key);
            if (existing != indices.end()) {
                sections[existing->second.first][existing->second.second] = std::move(directive);
            } else {
                const std::size_t item_index = sections[section_index].size();
                sections[section_index].push_back(std::move(directive));
                indices.emplace(key, std::make_pair(section_index, item_index));
            }

            // EXIT is a path-bearing DAT section in the upstream data_traits parser.
            // Keep it in its declared final section; do not truncate the source file.
        }
        return input.eof() || input.good();
    };

    std::string base_path;
    if (spec.id == std::string("gta_vcs")) {
        // gta_vc.dat is the legacy filename for the same logical VCS data set.
        // Select one canonical stock base independent of which alias the game
        // happens to open first; prefer the modern name when both are present.
        const std::string modern_path = g_game_path + "data\\gta_vcs.dat";
        const std::string legacy_path = g_game_path + "data\\gta_vc.dat";
        if (IsRegularFileA(modern_path))
            base_path = modern_path;
        else if (IsRegularFileA(legacy_path))
            base_path = legacy_path;
    } else {
        base_path = g_game_path + spec.target_relative;
    }

    if (!base_path.empty()) {
        if (!merge_file(base_path)) return false;
    } else if (spec.id != std::string("gta_vcs") ||
        (overlays.empty() && !HasCustomArchiveRegistrations() &&
            !HasStreamResources())) {
        // A VCS DAT overlay or generated archive can supply the logical data
        // file when neither stock filename exists in the installation.
        return false;
    }

    // Original std.data inserts parsed README directives after the stock DAT
    // and before installed mod DAT files. Readme keys are unique, so preserve
    // their entries instead of treating them as replacement keys.
    if (spec.id == std::string("gta_vcs")) {
        std::vector<ReadmeOverlay> readmes;
        AcquireSRWLockShared(&g_readme_lock);
        readmes.reserve(g_readme_overlays.size());
        for (const auto& item : g_readme_overlays)
            if (!item.second.dat_directives.empty())
                readmes.push_back(item.second);
        ReleaseSRWLockShared(&g_readme_lock);

        std::sort(readmes.begin(), readmes.end(),
            [](const ReadmeOverlay& left, const ReadmeOverlay& right) {
                if (left.entry.priority != right.entry.priority)
                    return left.entry.priority < right.entry.priority;
                if (left.entry.mod_name.empty() != right.entry.mod_name.empty())
                    return left.entry.mod_name.empty();
                if (!left.entry.mod_name.empty() &&
                    _stricmp(left.entry.mod_name.c_str(), right.entry.mod_name.c_str()) != 0)
                    return _stricmp(left.entry.mod_name.c_str(), right.entry.mod_name.c_str()) < 0;
                if (left.entry.mod_id != right.entry.mod_id)
                    return left.entry.mod_id < right.entry.mod_id;
                return _stricmp(
                    left.entry.full_path.c_str(), right.entry.full_path.c_str()) < 0;
            });

        for (const ReadmeOverlay& readme : readmes) {
            for (const DataDirective& directive : readme.dat_directives) {
                std::size_t section_index = 0;
                while (section_index < section_count &&
                       directive.section != section_order[section_index]) ++section_index;
                if (section_index < section_count)
                    sections[section_index].push_back(directive);
            }
        }
    }

    struct DataMergeEvent {
        bool is_archive = false;
        std::uint32_t priority = 0;
        std::string mod_name;
        std::string sort_path;
        std::uint64_t mod_id = 0;
        std::string file_path;
        CustomArchiveRegistration archive;
    };
    std::vector<DataMergeEvent> events;
    events.reserve(overlays.size());

    for (const auto& item : overlays) {
        DataMergeEvent event;
        event.priority = item.second.priority;
        event.mod_name = item.second.mod_name;
        event.sort_path = item.second.full_path;
        event.mod_id = item.second.mod_id;
        event.file_path = item.second.full_path;
        events.push_back(std::move(event));
    }

    std::size_t cdimage_section = section_count;
    if (spec.id == std::string("gta_vcs")) {
        while (cdimage_section > 0) {
            --cdimage_section;
            if (std::strcmp(section_order[cdimage_section], "CDIMAGE") == 0) break;
        }
        if (cdimage_section >= section_count ||
            std::strcmp(section_order[cdimage_section], "CDIMAGE") != 0) return false;

        // Both explicit custom IMG pairs and streamed resources are represented
        // as CDIMAGE events. Interleave them with DAT overlays by the original
        // Mod Loader priority/name ordering instead of appending every loose
        // archive last (which could let a lower-priority loose file win).
        std::vector<CustomArchiveRegistration> registrations =
            CollectCustomArchiveRegistrations();
        std::vector<CustomArchiveRegistration> loose_registrations;
        if (!BuildStreamResourceArchiveRegistrations(loose_registrations)) {
            LogVcsfs("std.vcsfs: failed to build a streamed-resource IMG archive.");
            return false;
        }
        registrations.insert(
            registrations.end(), loose_registrations.begin(), loose_registrations.end());

        for (const CustomArchiveRegistration& archive : registrations) {
            DataMergeEvent event;
            event.is_archive = true;
            event.priority = archive.priority;
            event.mod_name = archive.mod_name;
            event.sort_path = archive.image_path;
            event.mod_id = archive.mod_id;
            event.archive = archive;
            events.push_back(std::move(event));
        }
    }

    std::sort(events.begin(), events.end(),
        [](const DataMergeEvent& left, const DataMergeEvent& right) {
            if (left.priority != right.priority)
                return left.priority < right.priority;
            if (left.mod_name.empty() != right.mod_name.empty())
                return left.mod_name.empty();
            if (!left.mod_name.empty() &&
                _stricmp(left.mod_name.c_str(), right.mod_name.c_str()) != 0)
                return _stricmp(left.mod_name.c_str(), right.mod_name.c_str()) < 0;
            if (left.mod_id != right.mod_id)
                return left.mod_id < right.mod_id;
            if (left.is_archive != right.is_archive)
                return !left.is_archive; // keep a mod's DAT directives before its synthetic archive
            return _stricmp(left.sort_path.c_str(), right.sort_path.c_str()) < 0;
        });

    for (const DataMergeEvent& event : events) {
        if (!event.is_archive) {
            if (!merge_file(event.file_path)) return false;
            continue;
        }

        DataDirective directive;
        directive.section = "CDIMAGE";
        directive.path = NormalizeDataPath(event.archive.image_path);
        directive.has_path = !directive.path.empty();
        if (!directive.has_path) continue;

        const std::string key = DataDirectiveKey(directive);
        if (indices.find(key) != indices.end()) continue;
        const std::size_t item_index = sections[cdimage_section].size();
        sections[cdimage_section].push_back(std::move(directive));
        indices.emplace(key, std::make_pair(cdimage_section, item_index));
    }

    const std::string cache_directory = g_game_path + "modloader\\.data\\cache\\vcs-data";
    if (!EnsureDirectoryA(cache_directory)) return false;
    cache_path = cache_directory + "\\vcsml_" + spec.id + ".dat";

    // Build beside the final cache and publish it only after the complete
    // merged DAT has been written. A failed write must never leave a truncated
    // cache that a later game file-open could mistake for a valid data file.
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    std::ofstream output(ExtendedLengthPathA(temporary_path), std::ios::binary | std::ios::trunc);
    if (!output) return false;

    for (std::size_t section_index = 0; section_index < section_count; ++section_index) {
        for (const DataDirective& directive : sections[section_index]) {
            output << directive.section;
            if (directive.section == "COLFILE") {
                output << ' ' << directive.level << ' ' << directive.path;
            } else if (directive.has_path) {
                output << ' ' << directive.path;
            }
            output << "\r\n";
        }
    }

    output.flush();
    const bool write_succeeded = static_cast<bool>(output);
    output.close();
    if (!write_succeeded || !output) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(), ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        return false;
    }

    // The merged DAT may add CDIMAGE entries through IMAGEPATH or custom
    // archive registrations. Discover those effective paths before the game
    // starts opening the corresponding .dir/.img pairs.
    DiscoverStockArchivesFromDataFile(cache_path, false);
    RefreshDirectorylessImageOverlayIndex();
    return true;
}

bool EnsureDataCacheBuilt(const DataSpec& spec, std::string& cache_path) {
    AcquireSRWLockExclusive(&g_data_lock);
    DataState& state = g_data_states[spec.id];
    if (state.ready && (state.used || !state.dirty)) {
        cache_path = g_game_path + "modloader\\.data\\cache\\vcs-data\\vcsml_" +
                     spec.id + ".dat";
        state.used = true;
        ReleaseSRWLockExclusive(&g_data_lock);
        return true;
    }

    const auto data = g_data_overlays.find(spec.id);
    const bool has_data_overlays =
        data != g_data_overlays.end() && !data->second.empty();
    const bool has_custom_archives =
        spec.id == std::string("gta_vcs") && HasCustomArchiveRegistrations();
    const bool has_loose_stream_resources =
        spec.id == std::string("gta_vcs") && HasStreamResources();
    if (!has_data_overlays && !has_custom_archives && !has_loose_stream_resources) {
        state.ready = false;
        state.dirty = false;
        ReleaseSRWLockExclusive(&g_data_lock);
        return false;
    }

    static const std::unordered_map<std::string, OverlayEntry> empty_overlays;
    const auto& selected_overlays =
        has_data_overlays ? data->second : empty_overlays;

    std::string built_path;
    const bool built = BuildDataCacheLocked(spec, selected_overlays, built_path);
    state.ready = built;
    state.dirty = false;
    if (built) {
        cache_path = built_path;
        state.used = true;
    }
    ReleaseSRWLockExclusive(&g_data_lock);

    if (built) {
        const std::string message = std::string("std.vcsfs: merged VCS data file ") +
                                    spec.id + ".";
        LogVcsfs(message.c_str());
    } else {
        LogVcsfs("std.vcsfs: data merge failed; using the original game data file.");
    }
    return built;
}

bool FindDataCachePathA(const std::string& relative_key, std::string& cache_path) {
    for (const DataSpec& spec : kDataSpecs) {
        if (relative_key != spec.target_relative) continue;
        return EnsureDataCacheBuilt(spec, cache_path);
    }
    return false;
}


bool IsIdeRelativePath(const std::string& key) {
    return key.size() >= 4 &&
        _stricmp(key.c_str() + key.size() - 4, ".ide") == 0;
}

bool IsGxtRelativePath(const std::string& key) {
    return key.size() >= 4 &&
        _stricmp(key.c_str() + key.size() - 4, ".gxt") == 0;
}

bool IsFxtRelativePath(const std::string& key) {
    return key.size() >= 4 &&
        _stricmp(key.c_str() + key.size() - 4, ".fxt") == 0;
}

bool IsGxtOrFxtRelativePath(const std::string& key) {
    return IsGxtRelativePath(key) || IsFxtRelativePath(key);
}

bool IsExtendedDataMergeRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\/");
    const std::string filename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(filename.c_str(), "procobj.dat") == 0 ||
        _stricmp(filename.c_str(), "surfaud.dat") == 0 ||
        _stricmp(filename.c_str(), "surfaceaudio.dat") == 0 ||
        _stricmp(filename.c_str(), "surfinfo.dat") == 0 ||
        _stricmp(filename.c_str(), "surfaceinfo.dat") == 0;
}

bool FindIdeCachePathA(const std::string& relative_key, std::string& cache_path) {
    if (!IsIdeRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_ide_cache_lock);

    const auto cached = g_ide_cache_paths.find(relative_key);
    if (cached != g_ide_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_ide_cache_lock);
        return true;
    }
    if (cached != g_ide_cache_paths.end())
        g_ide_cache_paths.erase(cached);

    const std::size_t slash = relative_key.find_last_of("\\/");
    const std::string basename = slash == std::string::npos
        ? relative_key : relative_key.substr(slash + 1);

    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    // Upstream AddMerger<ide_store>(..., complete_path=true) matches the
    // requested relative path, not every IDE file sharing the same basename.
    const auto exact_path = g_overlay.find(relative_key);
    if (exact_path != g_overlay.end()) {
        for (const auto& candidate : exact_path->second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    const std::string readme_text =
        _stricmp(basename.c_str(), "default.ide") == 0
            ? GetReadmeIdeText() : std::string();
    if (overlays.empty() && readme_text.empty()) {
        ReleaseSRWLockExclusive(&g_ide_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1 && readme_text.empty()) {
        cache_path = overlays.front().full_path;
        g_ide_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_ide_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-ide";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_ide_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u) +
        (readme_text.empty() ? 0u : 1u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));

    std::string readme_source_path;
    if (!readme_text.empty()) {
        readme_source_path = cache_directory + "\\readme_" +
            std::to_string(HashPath(relative_key)) + "_" +
            std::to_string(g_ide_cache_generation) + ".ide";
        const std::string extended_readme_path = ExtendedLengthPathA(readme_source_path);
        SetFileAttributesA(extended_readme_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(extended_readme_path.c_str());
        std::ofstream readme_output(extended_readme_path, std::ios::binary | std::ios::trunc);
        if (!readme_output) {
            ReleaseSRWLockExclusive(&g_ide_cache_lock);
            return false;
        }
        readme_output.write(readme_text.data(),
            static_cast<std::streamsize>(readme_text.size()));
        readme_output.flush();
        const bool readme_written = static_cast<bool>(readme_output);
        readme_output.close();
        if (!readme_written || readme_output.fail()) {
            DeleteFileA(extended_readme_path.c_str());
            ReleaseSRWLockExclusive(&g_ide_cache_lock);
            return false;
        }
    }

    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));
    // The original std.data merges README stores after every ordinary mod file.
    if (!readme_source_path.empty())
        source_paths.push_back(ExtendedLengthPathA(readme_source_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_ide_cache_generation) + ".ide";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const std::size_t readme_source_index = readme_source_path.empty()
        ? vcs_data_dominance::kNoSource : source_paths.size() - 1;
    const bool merged = vcs_ide_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        readme_source_index, has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!readme_source_path.empty())
        DeleteFileA(ExtendedLengthPathA(readme_source_path).c_str());
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_ide_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_ide_cache_lock);
        return false;
    }

    g_ide_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS IDE file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_ide_cache_lock);
    return true;
}

void InvalidateIdeCachePaths() {
    AcquireSRWLockExclusive(&g_ide_cache_lock);
    if (!g_ide_cache_paths.empty() && !g_ide_restart_log_sent) {
        LogVcsfs("std.vcsfs: IDE overlay changed after an IDE file was opened; restart the game to apply it.");
        g_ide_restart_log_sent = true;
    }
    ++g_ide_cache_generation;
    g_ide_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_ide_cache_lock);
}

void InvalidateGxtCachePaths() {
    AcquireSRWLockExclusive(&g_text_cache_lock);
    if (!g_text_cache_paths.empty() && !g_text_restart_log_sent) {
        LogVcsfs("std.vcsfs: GXT/FXT text overlay changed after the language table was opened; restart the game to apply it.");
        g_text_restart_log_sent = true;
    }
    ++g_text_cache_generation;
    g_text_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_text_cache_lock);
}

void InvalidateExtendedDataCachePaths() {
    AcquireSRWLockExclusive(&g_extended_data_cache_lock);
    if (!g_extended_data_cache_paths.empty() && !g_extended_data_restart_log_sent) {
        LogVcsfs("std.vcsfs: keyed standard data overlay changed after a data file was opened; restart the game to apply it.");
        g_extended_data_restart_log_sent = true;
    }
    ++g_extended_data_cache_generation;
    g_extended_data_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
}

bool IsCarcolsRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "carcols.dat") == 0;
}

bool FindCarcolsCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsCarcolsRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_carcols_cache_lock);

    const auto cached = g_carcols_cache_paths.find(relative_key);
    if (cached != g_carcols_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_carcols_cache_lock);
        return true;
    }
    if (cached != g_carcols_cache_paths.end())
        g_carcols_cache_paths.erase(cached);

    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsCarcolsRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    const std::string readme_text = GetReadmeCarcolsText();
    if (overlays.empty() && readme_text.empty()) {
        ReleaseSRWLockExclusive(&g_carcols_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1 && readme_text.empty()) {
        cache_path = overlays.front().full_path;
        g_carcols_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_carcols_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-carcols";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_carcols_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u) +
        (readme_text.empty() ? 0u : 1u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));

    std::string readme_source_path;
    if (!readme_text.empty()) {
        readme_source_path = cache_directory + "\\readme_" +
            std::to_string(HashPath(relative_key)) + "_" +
            std::to_string(g_carcols_cache_generation) + ".dat";
        const std::string extended_readme_path = ExtendedLengthPathA(readme_source_path);
        SetFileAttributesA(extended_readme_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(extended_readme_path.c_str());
        std::ofstream readme_output(extended_readme_path, std::ios::binary | std::ios::trunc);
        if (!readme_output) {
            ReleaseSRWLockExclusive(&g_carcols_cache_lock);
            return false;
        }
        readme_output.write(readme_text.data(),
            static_cast<std::streamsize>(readme_text.size()));
        readme_output.flush();
        const bool readme_written = static_cast<bool>(readme_output);
        readme_output.close();
        if (!readme_written || readme_output.fail()) {
            DeleteFileA(extended_readme_path.c_str());
            ReleaseSRWLockExclusive(&g_carcols_cache_lock);
            return false;
        }
    }

    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));
    // The original std.data merges README stores after every ordinary mod file.
    if (!readme_source_path.empty())
        source_paths.push_back(ExtendedLengthPathA(readme_source_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_carcols_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const std::size_t readme_source_index = readme_source_path.empty()
        ? vcs_data_dominance::kNoSource : source_paths.size() - 1;
    const bool merged = vcs_carcols_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        readme_source_index, has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!readme_source_path.empty())
        DeleteFileA(ExtendedLengthPathA(readme_source_path).c_str());
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_carcols_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_carcols_cache_lock);
        return false;
    }

    g_carcols_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS carcols file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_carcols_cache_lock);
    return true;
}

void InvalidateCarcolsCachePaths() {
    AcquireSRWLockExclusive(&g_carcols_cache_lock);
    if (!g_carcols_cache_paths.empty() && !g_carcols_restart_log_sent) {
        LogVcsfs("std.vcsfs: carcols overlay changed after the file was opened; restart the game to apply it.");
        g_carcols_restart_log_sent = true;
    }
    ++g_carcols_cache_generation;
    g_carcols_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_carcols_cache_lock);
}

bool IsHandlingRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "handling.cfg") == 0 ||
        _stricmp(basename.c_str(), "handling.dat") == 0;
}

bool FindHandlingCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsHandlingRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_handling_cache_lock);

    const auto cached = g_handling_cache_paths.find(relative_key);
    if (cached != g_handling_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_handling_cache_lock);
        return true;
    }
    if (cached != g_handling_cache_paths.end())
        g_handling_cache_paths.erase(cached);

    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsHandlingRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    const std::string readme_text = GetReadmeHandlingText();
    if (overlays.empty() && readme_text.empty()) {
        ReleaseSRWLockExclusive(&g_handling_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1 && readme_text.empty()) {
        cache_path = overlays.front().full_path;
        g_handling_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_handling_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-handling";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_handling_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u) +
        (readme_text.empty() ? 0u : 1u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));

    std::string readme_source_path;
    if (!readme_text.empty()) {
        readme_source_path = cache_directory + "\\readme_" +
            std::to_string(HashPath(relative_key)) + "_" +
            std::to_string(g_handling_cache_generation) + ".cfg";
        const std::string extended_readme_path = ExtendedLengthPathA(readme_source_path);
        SetFileAttributesA(extended_readme_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(extended_readme_path.c_str());
        std::ofstream readme_output(extended_readme_path, std::ios::binary | std::ios::trunc);
        if (!readme_output) {
            ReleaseSRWLockExclusive(&g_handling_cache_lock);
            return false;
        }
        readme_output.write(readme_text.data(),
            static_cast<std::streamsize>(readme_text.size()));
        readme_output.flush();
        const bool readme_written = static_cast<bool>(readme_output);
        readme_output.close();
        if (!readme_written || readme_output.fail()) {
            DeleteFileA(extended_readme_path.c_str());
            ReleaseSRWLockExclusive(&g_handling_cache_lock);
            return false;
        }
    }

    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));
    // The original std.data merges README stores after every ordinary mod file.
    if (!readme_source_path.empty())
        source_paths.push_back(ExtendedLengthPathA(readme_source_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_handling_cache_generation) + ".cfg";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const std::size_t readme_source_index = readme_source_path.empty()
        ? vcs_data_dominance::kNoSource : source_paths.size() - 1;
    const bool merged = vcs_handling_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        readme_source_index, has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!readme_source_path.empty())
        DeleteFileA(ExtendedLengthPathA(readme_source_path).c_str());
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_handling_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_handling_cache_lock);
        return false;
    }

    g_handling_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS handling file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_handling_cache_lock);
    return true;
}

void InvalidateHandlingCachePaths() {
    AcquireSRWLockExclusive(&g_handling_cache_lock);
    if (!g_handling_cache_paths.empty() && !g_handling_restart_log_sent) {
        LogVcsfs("std.vcsfs: handling overlay changed after the file was opened; restart the game to apply it.");
        g_handling_restart_log_sent = true;
    }
    ++g_handling_cache_generation;
    g_handling_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_handling_cache_lock);
}

bool IsPedstatsRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "pedstats.dat") == 0;
}

bool FindPedstatsCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsPedstatsRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_pedstats_cache_lock);

    const auto cached = g_pedstats_cache_paths.find(relative_key);
    if (cached != g_pedstats_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
        return true;
    }
    if (cached != g_pedstats_cache_paths.end())
        g_pedstats_cache_paths.erase(cached);

    // Upstream std.data identifies pedstats by filename and merges records by
    // their zero-based line index. Collect same-named overlays from any mod
    // subdirectory rather than requiring the mod to mirror the stock path.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsPedstatsRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_pedstats_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-pedstats";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_pedstats_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const bool merged = vcs_pedstats_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
        return false;
    }

    g_pedstats_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS pedstats file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
    return true;
}

void InvalidatePedstatsCachePaths() {
    AcquireSRWLockExclusive(&g_pedstats_cache_lock);
    if (!g_pedstats_cache_paths.empty() && !g_pedstats_restart_log_sent) {
        LogVcsfs("std.vcsfs: pedstats overlay changed after the file was opened; restart the game to apply it.");
        g_pedstats_restart_log_sent = true;
    }
    ++g_pedstats_cache_generation;
    g_pedstats_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_pedstats_cache_lock);
}

bool IsSurfaceRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "surface.dat") == 0;
}

bool FindSurfaceCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsSurfaceRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_surface_cache_lock);

    const auto cached = g_surface_cache_paths.find(relative_key);
    if (cached != g_surface_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_surface_cache_lock);
        return true;
    }
    if (cached != g_surface_cache_paths.end())
        g_surface_cache_paths.erase(cached);

    // Upstream std.data identifies surface by filename and merges records by
    // their zero-based line index. Collect same-named overlays from any mod
    // subdirectory rather than requiring the mod to mirror the stock path.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsSurfaceRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_surface_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_surface_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_surface_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-surface";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_surface_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_surface_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const bool merged = vcs_surface_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_surface_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_surface_cache_lock);
        return false;
    }

    g_surface_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS surface file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_surface_cache_lock);
    return true;
}

void InvalidateSurfaceCachePaths() {
    AcquireSRWLockExclusive(&g_surface_cache_lock);
    if (!g_surface_cache_paths.empty() && !g_surface_restart_log_sent) {
        LogVcsfs("std.vcsfs: surface overlay changed after the file was opened; restart the game to apply it.");
        g_surface_restart_log_sent = true;
    }
    ++g_surface_cache_generation;
    g_surface_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_surface_cache_lock);
}

bool IsPedRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "ped.dat") == 0;
}

bool FindPedCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsPedRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_ped_cache_lock);

    const auto cached = g_ped_cache_paths.find(relative_key);
    if (cached != g_ped_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_ped_cache_lock);
        return true;
    }
    if (cached != g_ped_cache_paths.end())
        g_ped_cache_paths.erase(cached);

    // Upstream std.data identifies ped.dat by filename and keys entries by
    // ped type plus relationship. Collect same-named overlays from any mod
    // subdirectory rather than requiring the mod to mirror the stock path.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsPedRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_ped_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_ped_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_ped_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-ped";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_ped_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_ped_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const bool merged = vcs_ped_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_ped_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_ped_cache_lock);
        return false;
    }

    g_ped_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS ped file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_ped_cache_lock);
    return true;
}

void InvalidatePedCachePaths() {
    AcquireSRWLockExclusive(&g_ped_cache_lock);
    if (!g_ped_cache_paths.empty() && !g_ped_restart_log_sent) {
        LogVcsfs("std.vcsfs: ped overlay changed after the file was opened; restart the game to apply it.");
        g_ped_restart_log_sent = true;
    }
    ++g_ped_cache_generation;
    g_ped_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_ped_cache_lock);
}

bool IsPedgrpRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "pedgrp.dat") == 0;
}

bool FindPedgrpCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsPedgrpRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_pedgrp_cache_lock);

    const auto cached = g_pedgrp_cache_paths.find(relative_key);
    if (cached != g_pedgrp_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
        return true;
    }
    if (cached != g_pedgrp_cache_paths.end())
        g_pedgrp_cache_paths.erase(cached);

    // Upstream std.data identifies pedgrp.dat by filename and merges its
    // fixed-length group rows by line index. Collect same-named overlays from
    // any mod subdirectory rather than requiring the stock directory layout.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsPedgrpRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_pedgrp_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-pedgrp";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_pedgrp_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const bool merged = vcs_pedgrp_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
        return false;
    }

    g_pedgrp_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS pedgrp file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
    return true;
}

void InvalidatePedgrpCachePaths() {
    AcquireSRWLockExclusive(&g_pedgrp_cache_lock);
    if (!g_pedgrp_cache_paths.empty() && !g_pedgrp_restart_log_sent) {
        LogVcsfs("std.vcsfs: pedgrp overlay changed after the file was opened; restart the game to apply it.");
        g_pedgrp_restart_log_sent = true;
    }
    ++g_pedgrp_cache_generation;
    g_pedgrp_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_pedgrp_cache_lock);
}

bool IsWeaponRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "weapon.dat") == 0 ||
        _stricmp(basename.c_str(), "weapon_multi.dat") == 0;
}

bool FindWeaponCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsWeaponRelativePath(relative_key) || g_game_path.empty()) return false;

    const std::size_t target_separator = relative_key.find_last_of("\\\\/");
    const std::string target_basename = target_separator == std::string::npos
        ? relative_key : relative_key.substr(target_separator + 1);
    const std::string readme_text =
        _stricmp(target_basename.c_str(), "weapon.dat") == 0
            ? GetReadmeWeaponText() : std::string();

    AcquireSRWLockExclusive(&g_weapon_cache_lock);

    const auto cached = g_weapon_cache_paths.find(relative_key);
    if (cached != g_weapon_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_weapon_cache_lock);
        return true;
    }
    if (cached != g_weapon_cache_paths.end())
        g_weapon_cache_paths.erase(cached);

    // The VCS weapon and weapon_multi tables share the same record layout,
    // but remain independent stores. Match the requested basename exactly
    // while collecting same-named overlays from any mod subdirectory.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsWeaponRelativePath(item.first)) continue;
        const std::size_t item_separator = item.first.find_last_of("\\\\/");
        const std::string item_basename = item_separator == std::string::npos
            ? item.first : item.first.substr(item_separator + 1);
        if (_stricmp(item_basename.c_str(), target_basename.c_str()) != 0) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty() && readme_text.empty()) {
        ReleaseSRWLockExclusive(&g_weapon_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1 && readme_text.empty()) {
        cache_path = overlays.front().full_path;
        g_weapon_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_weapon_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-weapon";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_weapon_cache_lock);
        return false;
    }
    std::string readme_source_path;
    if (!readme_text.empty()) {
        readme_source_path = cache_directory + "\\readme_" +
            std::to_string(HashPath(relative_key)) + "_" +
            std::to_string(g_weapon_cache_generation) + ".dat";
        const std::string extended_readme_path = ExtendedLengthPathA(readme_source_path);
        SetFileAttributesA(extended_readme_path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(extended_readme_path.c_str());
        std::ofstream readme_output(
            extended_readme_path, std::ios::binary | std::ios::trunc);
        if (!readme_output) {
            DeleteFileA(extended_readme_path.c_str());
            ReleaseSRWLockExclusive(&g_weapon_cache_lock);
            return false;
        }
        readme_output.write(readme_text.data(),
            static_cast<std::streamsize>(readme_text.size()));
        readme_output.flush();
        const bool readme_written = static_cast<bool>(readme_output);
        readme_output.close();
        if (!readme_written || readme_output.fail()) {
            DeleteFileA(extended_readme_path.c_str());
            ReleaseSRWLockExclusive(&g_weapon_cache_lock);
            return false;
        }
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u) +
        (readme_source_path.empty() ? 0u : 1u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));
    // The original std.data merges README stores after every ordinary mod file.
    if (!readme_source_path.empty())
        source_paths.push_back(ExtendedLengthPathA(readme_source_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_weapon_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const std::size_t readme_source_index = readme_source_path.empty()
        ? vcs_data_dominance::kNoSource : source_paths.size() - 1;
    const bool merged = vcs_weapon_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        readme_source_index, has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!readme_source_path.empty())
        DeleteFileA(ExtendedLengthPathA(readme_source_path).c_str());
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_weapon_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_weapon_cache_lock);
        return false;
    }

    g_weapon_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS weapon file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_weapon_cache_lock);
    return true;
}

void InvalidateWeaponCachePaths() {
    AcquireSRWLockExclusive(&g_weapon_cache_lock);
    if (!g_weapon_cache_paths.empty() && !g_weapon_restart_log_sent) {
        LogVcsfs("std.vcsfs: weapon overlay changed after the file was opened; restart the game to apply it.");
        g_weapon_restart_log_sent = true;
    }
    ++g_weapon_cache_generation;
    g_weapon_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_weapon_cache_lock);
}

bool IsObjectRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "object.dat") == 0;
}

bool FindObjectCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsObjectRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_object_cache_lock);

    const auto cached = g_object_cache_paths.find(relative_key);
    if (cached != g_object_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_object_cache_lock);
        return true;
    }
    if (cached != g_object_cache_paths.end())
        g_object_cache_paths.erase(cached);

    // Upstream std.data identifies object.dat by filename and keys each
    // record by the case-insensitive model name. Collect same-named overlays
    // from any mod subdirectory rather than requiring the stock directory layout.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsObjectRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_object_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_object_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_object_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-object";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_object_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_object_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const bool merged = vcs_object_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_object_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_object_cache_lock);
        return false;
    }

    g_object_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS object file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_object_cache_lock);
    return true;
}

void InvalidateObjectCachePaths() {
    AcquireSRWLockExclusive(&g_object_cache_lock);
    if (!g_object_cache_paths.empty() && !g_object_restart_log_sent) {
        LogVcsfs("std.vcsfs: object overlay changed after the file was opened; restart the game to apply it.");
        g_object_restart_log_sent = true;
    }
    ++g_object_cache_generation;
    g_object_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_object_cache_lock);
}

bool IsParticleRelativePath(const std::string& key) {
    const std::size_t separator = key.find_last_of("\\\\/");
    const std::string basename = separator == std::string::npos
        ? key : key.substr(separator + 1);
    return _stricmp(basename.c_str(), "particle.cfg") == 0;
}

bool FindParticleCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsParticleRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_particle_cache_lock);

    const auto cached = g_particle_cache_paths.find(relative_key);
    if (cached != g_particle_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_particle_cache_lock);
        return true;
    }
    if (cached != g_particle_cache_paths.end())
        g_particle_cache_paths.erase(cached);

    // Upstream std.data identifies particle.cfg by filename and merges
    // particle records by their zero-based line index. Collect same-named
    // overlays from any mod subdirectory rather than requiring stock layout.
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        if (!IsParticleRelativePath(item.first)) continue;
        for (const auto& candidate : item.second)
            overlays.push_back(candidate.second);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_particle_cache_lock);
        return false;
    }

    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const std::string base_path = g_game_path + relative_key;
    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_particle_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_particle_cache_lock);
        return true;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-particle";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_particle_cache_lock);
        return false;
    }

    std::vector<std::string> source_paths;
    source_paths.reserve(overlays.size() + (has_base ? 1u : 0u));
    if (has_base) source_paths.push_back(ExtendedLengthPathA(base_path));
    for (const OverlayEntry& candidate : overlays)
        source_paths.push_back(ExtendedLengthPathA(candidate.full_path));

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_particle_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    const bool merged = vcs_particle_merge::MergeFiles(
        source_paths, ExtendedLengthPathA(temporary_path),
        has_base ? 0 : vcs_data_dominance::kNoSource);
    if (!merged) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_particle_cache_lock);
        return false;
    }

    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_particle_cache_lock);
        return false;
    }

    g_particle_cache_paths[relative_key] = cache_path;
    const std::string message =
        "std.vcsfs: merged VCS particle file " + relative_key + ".";
    LogVcsfs(message.c_str());
    ReleaseSRWLockExclusive(&g_particle_cache_lock);
    return true;
}

void InvalidateParticleCachePaths() {
    AcquireSRWLockExclusive(&g_particle_cache_lock);
    if (!g_particle_cache_paths.empty() && !g_particle_restart_log_sent) {
        LogVcsfs("std.vcsfs: particle overlay changed after the file was opened; restart the game to apply it.");
        g_particle_restart_log_sent = true;
    }
    ++g_particle_cache_generation;
    g_particle_cache_paths.clear();
    ReleaseSRWLockExclusive(&g_particle_cache_lock);
}

bool GetStreamArchiveForPath(
    const std::string& key, std::string& archive_id, std::string& filename) {
    const std::size_t slash = key.find_last_of('\\');
    if (slash == std::string::npos || slash + 1 >= key.size()) return false;

    filename = key.substr(slash + 1);
    if (filename.empty() || filename.size() >= kImgV1FilenameLength) return false;

    // Match the resource behaviours implemented by the original std.stream:
    // only DFF/TXD/COL/IFP/ANIM resources are archive entries. Arbitrary files
    // (settings, shader data, images, etc.) inside an *.img folder must remain
    // ordinary loose-file overlays instead of being injected into the IMG.
    // ped.ifp is handled by the original dedicated non-IMG overrider.
    const StreamResourceType resource_type = ClassifyStreamResourcePath(key);
    if (resource_type != StreamResourceType::Model &&
        resource_type != StreamResourceType::TextureDictionary &&
        resource_type != StreamResourceType::Collision &&
        resource_type != StreamResourceType::Animation) return false;

    const std::size_t parent_end = slash;
    const std::size_t parent_start = key.find_last_of('\\', parent_end == 0 ? 0 : parent_end - 1);
    const std::size_t component_start = parent_start == std::string::npos ? 0 : parent_start + 1;
    const std::string parent = key.substr(component_start, parent_end - component_start);
    const std::string parent_relative = key.substr(0, parent_end);
    const std::size_t dot = parent.find_last_of('.');
    if (dot == std::string::npos || dot + 1 >= parent.size() ||
        _stricmp(parent.c_str() + dot + 1, "img") != 0) return false;

    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (spec.directoryless) continue;
        if (_stricmp(parent_relative.c_str(), spec.image_relative.c_str()) == 0) {
            archive_id = spec.id;
            return true;
        }
    }
    return false;
}
std::string EntryFilenameLower(const ImgV1DirectoryEntry& entry) {
    std::size_t length = 0;
    while (length < sizeof(entry.filename) && entry.filename[length]) ++length;
    std::string result(entry.filename, length);
    for (char& ch : result)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return result;
}

bool EnsureDirectoryA(const std::string& path) {
    if (path.empty()) return false;
    std::string normalized = path;
    for (char& ch : normalized) if (ch == '/') ch = '\\';

    std::size_t start = 0;
    if (normalized.size() >= 3 && normalized[1] == ':' && normalized[2] == '\\') {
        start = 3;
    } else if (normalized.size() >= 2 && normalized[0] == '\\' && normalized[1] == '\\') {
        const std::size_t server_end = normalized.find('\\', 2);
        if (server_end == std::string::npos) return false;
        const std::size_t share_end = normalized.find('\\', server_end + 1);
        if (share_end == std::string::npos) return false;
        start = share_end + 1;
    }

    for (std::size_t i = start; i <= normalized.size(); ++i) {
        if (i != normalized.size() && normalized[i] != '\\') continue;
        const std::string directory = normalized.substr(0, i);
        if (directory.empty()) continue;
        if (!CreateDirectoryA(ExtendedLengthPathA(directory).c_str(), nullptr) &&
            GetLastError() != ERROR_ALREADY_EXISTS) return false;
    }
    return true;
}

std::uint32_t HashFxtFilename(const std::string& filename) {
    std::uint32_t hash = 2166136261u;
    for (unsigned char ch : filename) {
        hash ^= ch;
        hash *= 16777619u;
    }
    return hash;
}

bool ReadFxtFile(const std::string& full_path, std::string& content) {
    std::ifstream input(ExtendedLengthPathA(full_path), std::ios::binary);
    if (!input) return false;

    std::ostringstream stream;
    stream << input.rdbuf();
    if (input.bad()) return false;
    content = stream.str();
    if (content.size() > 8u * 1024u * 1024u) return false;

    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF)
        content.erase(0, 3);

    // The original std.text parser consumes ANSI/UTF-8 byte text, not UTF-16.
    if (content.size() >= 2 &&
        ((static_cast<unsigned char>(content[0]) == 0xFF &&
          static_cast<unsigned char>(content[1]) == 0xFE) ||
         (static_cast<unsigned char>(content[0]) == 0xFE &&
          static_cast<unsigned char>(content[1]) == 0xFF)))
        return false;
    return true;
}

bool FindGxtCachePathA(const std::string& relative_key, std::string& cache_path) {
    if (!IsGxtRelativePath(relative_key) || g_game_path.empty()) return false;

    AcquireSRWLockExclusive(&g_text_cache_lock);
    const auto cached = g_text_cache_paths.find(relative_key);
    if (cached != g_text_cache_paths.end() && IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return true;
    }
    if (cached != g_text_cache_paths.end())
        g_text_cache_paths.erase(cached);

    std::string base_path;
    std::unordered_map<std::uint32_t, OverlayEntry> fxt_by_filename_hash;
    AcquireSRWLockShared(&g_overlay_lock);
    const OverlayEntry* base_override =
        FindNamedFileOverlay(g_named_file_overlays, relative_key);
    base_path = base_override ? base_override->full_path : g_game_path + relative_key;

    for (const auto& item : g_named_file_overlays) {
        if (item.first.compare(0, 4, "fxt\\") != 0) continue;
        const std::string filename = item.first.substr(4);
        const std::uint32_t filename_hash = HashFxtFilename(filename);
        for (const auto& candidate : item.second) {
            const auto existing = fxt_by_filename_hash.find(filename_hash);
            if (existing == fxt_by_filename_hash.end() ||
                OverlayOutranks(candidate.second, existing->second))
                fxt_by_filename_hash[filename_hash] = candidate.second;
        }
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (fxt_by_filename_hash.empty() || !IsRegularFileA(base_path)) {
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    std::vector<std::pair<std::uint32_t, OverlayEntry>> fxt_files;
    fxt_files.reserve(fxt_by_filename_hash.size());
    for (const auto& item : fxt_by_filename_hash)
        fxt_files.push_back(item);
    std::sort(fxt_files.begin(), fxt_files.end(),
        [](const std::pair<std::uint32_t, OverlayEntry>& left,
           const std::pair<std::uint32_t, OverlayEntry>& right) {
            return left.first < right.first;
        });

    std::ifstream gxt_input(ExtendedLengthPathA(base_path), std::ios::binary);
    if (!gxt_input) {
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }
    gxt_input.seekg(0, std::ios::end);
    const std::streamoff gxt_length = gxt_input.tellg();
    if (gxt_length <= 0 || gxt_length > 128ll * 1024ll * 1024ll) {
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }
    gxt_input.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> gxt_bytes(static_cast<std::size_t>(gxt_length));
    gxt_input.read(reinterpret_cast<char*>(gxt_bytes.data()), gxt_length);
    if (!gxt_input) {
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    ViceGxtFile gxt;
    std::string error;
    if (!ParseViceGxt(gxt_bytes, gxt, &error)) {
        const std::string message =
            "std.vcsfs: could not parse VCS GXT " + relative_key + ": " + error;
        LogVcsfs(message.c_str());
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    std::unordered_map<std::string, ViceGxtTextEntry> fxt_entries_by_key;
    for (const auto& fxt_file : fxt_files) {
        std::string fxt_text;
        if (!ReadFxtFile(fxt_file.second.full_path, fxt_text)) {
            const std::string message =
                "std.vcsfs: could not read FXT file " + fxt_file.second.full_path + ".";
            LogVcsfs(message.c_str());
            continue;
        }

        std::vector<ViceGxtTextEntry> parsed_entries;
        if (!ParseFxtText(fxt_text, parsed_entries, &error)) {
            const std::string message =
                "std.vcsfs: could not parse FXT file " + fxt_file.second.full_path + ".";
            LogVcsfs(message.c_str());
            continue;
        }

        // Within one FXT file, the last duplicate key wins. Across files, the
        // original std.text manager's filename-hash table order wins first.
        std::unordered_map<std::string, ViceGxtTextEntry> entries_in_file;
        for (const ViceGxtTextEntry& entry : parsed_entries)
            entries_in_file[entry.key] = entry;
        for (const auto& entry : entries_in_file) {
            if (fxt_entries_by_key.find(entry.first) == fxt_entries_by_key.end())
                fxt_entries_by_key.emplace(entry.first, entry.second);
        }
    }

    if (fxt_entries_by_key.empty()) {
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    std::vector<ViceGxtTextEntry> merged_entries;
    merged_entries.reserve(fxt_entries_by_key.size());
    for (const auto& entry : fxt_entries_by_key)
        merged_entries.push_back(entry.second);
    MergeFxtIntoViceGxt(gxt, merged_entries);

    std::vector<std::uint8_t> merged_bytes;
    if (!WriteViceGxt(gxt, merged_bytes, &error)) {
        const std::string message =
            "std.vcsfs: could not build merged VCS GXT " + relative_key + ": " + error;
        LogVcsfs(message.c_str());
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-text";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_text_cache_generation) + ".gxt";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    std::ofstream output(ExtendedLengthPathA(temporary_path), std::ios::binary | std::ios::trunc);
    if (!output) {
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }
    output.write(reinterpret_cast<const char*>(merged_bytes.data()),
        static_cast<std::streamsize>(merged_bytes.size()));
    output.flush();
    const bool written = static_cast<bool>(output);
    output.close();
    if (!written || output.fail() ||
        !MoveFileExA(ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_text_cache_lock);
        return false;
    }

    g_text_cache_paths[relative_key] = cache_path;
    LogVcsfs(("std.vcsfs: merged FXT text into VCS GXT " + relative_key + ".").c_str());
    ReleaseSRWLockExclusive(&g_text_cache_lock);
    return true;
}

bool FindExtendedDataMergeCachePathA(
    const std::string& relative_key, std::string& cache_path) {
    if (!IsExtendedDataMergeRelativePath(relative_key) || g_game_path.empty())
        return false;

    std::string lookup_key;
    if (!GetNamedFileOverlayKey(relative_key, lookup_key)) return false;

    AcquireSRWLockExclusive(&g_extended_data_cache_lock);
    const auto cached = g_extended_data_cache_paths.find(relative_key);
    if (cached != g_extended_data_cache_paths.end() &&
        IsRegularFileA(cached->second)) {
        cache_path = cached->second;
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return true;
    }
    if (cached != g_extended_data_cache_paths.end())
        g_extended_data_cache_paths.erase(cached);

    const std::string base_path = g_game_path + relative_key;
    std::vector<OverlayEntry> overlays;
    AcquireSRWLockShared(&g_overlay_lock);
    const auto named = g_named_file_overlays.find(lookup_key);
    if (named != g_named_file_overlays.end()) {
        for (const auto& candidate : named->second) {
            if (_stricmp(candidate.second.full_path.c_str(), base_path.c_str()) == 0)
                continue;
            overlays.push_back(candidate.second);
        }
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (overlays.empty()) {
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return false;
    }
    std::sort(overlays.begin(), overlays.end(),
        [](const OverlayEntry& left, const OverlayEntry& right) {
            return OverlayOutranks(right, left);
        });

    const bool has_base = IsRegularFileA(base_path);
    if (!has_base && overlays.size() == 1) {
        cache_path = overlays.front().full_path;
        g_extended_data_cache_paths[relative_key] = cache_path;
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return true;
    }

    std::vector<std::string> sources;
    std::vector<bool> source_ready;
    std::string source_text;
    if (has_base) {
        source_text.clear();
        const bool loaded = ReadExtendedDataTextFile(base_path, source_text);
        sources.push_back(loaded ? source_text : std::string());
        source_ready.push_back(loaded);
    }
    for (const OverlayEntry& overlay : overlays) {
        source_text.clear();
        const bool loaded = ReadExtendedDataTextFile(overlay.full_path, source_text);
        sources.push_back(loaded ? source_text : std::string());
        source_ready.push_back(loaded);
    }
    if (sources.empty()) {
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return false;
    }

    const std::size_t separator = relative_key.find_last_of("\\\\/");
    const std::string filename = separator == std::string::npos
        ? relative_key : relative_key.substr(separator + 1);
    std::string merged_text;
    bool merged = false;
    if (_stricmp(filename.c_str(), "procobj.dat") == 0) {
        merged = vcs_procobj_merge::MergeTexts(sources, merged_text, &source_ready);
    } else if (_stricmp(filename.c_str(), "surfaud.dat") == 0 ||
               _stricmp(filename.c_str(), "surfaceaudio.dat") == 0) {
        merged = vcs_surfaceaudio_merge::MergeTexts(
            sources, merged_text,
            has_base ? 0 : vcs_data_dominance::kNoSource, &source_ready);
    } else if (_stricmp(filename.c_str(), "surfinfo.dat") == 0 ||
               _stricmp(filename.c_str(), "surfaceinfo.dat") == 0) {
        merged = vcs_surfaceinfo_merge::MergeTexts(
            sources, merged_text,
            has_base ? 0 : vcs_data_dominance::kNoSource, &source_ready);
    }
    if (!merged || merged_text.empty()) {
        const std::string message =
            "std.vcsfs: keyed data merge failed for " + relative_key +
            "; using the original game data file.";
        LogVcsfs(message.c_str());
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return false;
    }

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-data";
    if (!EnsureDirectoryA(cache_directory)) {
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return false;
    }

    cache_path = cache_directory + "\\vcsml_" +
        std::to_string(HashPath(relative_key)) + "_" +
        std::to_string(g_extended_data_cache_generation) + ".dat";
    const std::string temporary_path = cache_path + ".tmp";
    SetFileAttributesA(ExtendedLengthPathA(cache_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());

    std::ofstream output(ExtendedLengthPathA(temporary_path),
        std::ios::binary | std::ios::trunc);
    if (!output) {
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return false;
    }
    output.write(merged_text.data(), static_cast<std::streamsize>(merged_text.size()));
    output.flush();
    const bool written = static_cast<bool>(output);
    output.close();
    if (!written || output.fail() ||
        !MoveFileExA(ExtendedLengthPathA(temporary_path).c_str(),
            ExtendedLengthPathA(cache_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_path).c_str());
        cache_path.clear();
        ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
        return false;
    }

    g_extended_data_cache_paths[relative_key] = cache_path;
    LogVcsfs(("std.vcsfs: merged keyed standard data file " + relative_key + ".").c_str());
    ReleaseSRWLockExclusive(&g_extended_data_cache_lock);
    return true;
}

bool WriteArchivePadding(std::fstream& output, std::uint64_t& position) {
    const std::uint64_t aligned = (position + 2047ull) & ~2047ull;
    static const char zeros[2048] = {};
    while (position < aligned) {
        const std::size_t count = static_cast<std::size_t>(
            (aligned - position) < sizeof(zeros) ? (aligned - position) : sizeof(zeros));
        output.seekp(static_cast<std::streamoff>(position), std::ios::beg);
        output.write(zeros, static_cast<std::streamsize>(count));
        if (!output) return false;
        position += count;
    }
    return true;
}

bool BuildStreamResourceArchiveRegistrations(
    std::vector<CustomArchiveRegistration>& registrations) {
    struct LooseArchiveGroup {
        OverlayEntry owner;
        std::vector<std::pair<std::string, OverlayEntry>> resources;
    };
    std::vector<LooseArchiveGroup> groups;

    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_stream_resource_overlays) {
        // ped.ifp is handled by the dedicated upstream non-streamed override,
        // not by an IMG directory entry.
        if (item.first == "ped.ifp") continue;
        const OverlayEntry* selected = FindBestStreamResourceCandidate(item.second);
        if (!selected || item.first.empty() ||
            item.first.size() >= kImgV1FilenameLength) continue;

        auto group = std::find_if(groups.begin(), groups.end(),
            [selected](const LooseArchiveGroup& candidate) {
                return candidate.owner.mod_id == selected->mod_id;
            });
        if (group == groups.end()) {
            groups.push_back(LooseArchiveGroup{});
            group = groups.end() - 1;
            group->owner = *selected;
        }
        group->resources.emplace_back(item.first, *selected);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    const std::string cache_directory =
        g_game_path + "modloader\\.data\\cache\\vcs-stream";
    if (!groups.empty() && !EnsureDirectoryA(cache_directory)) return false;

    for (LooseArchiveGroup& group : groups) {
        std::sort(group.resources.begin(), group.resources.end(),
            [](const auto& left, const auto& right) {
                return left.first < right.first;
            });

        const std::string stem =
            "vcsml_stream_" + std::to_string(group.owner.mod_id);
        const std::string image_relative =
            "modloader\\.data\\cache\\vcs-stream\\" + stem + ".img";
        const std::string image_path = g_game_path + image_relative;
        const std::string directory_path =
            image_path.substr(0, image_path.find_last_of('.')) + ".dir";
        const std::string temporary_image_path = image_path + ".tmp";
        const std::string temporary_directory_path = directory_path + ".tmp";

        SetFileAttributesA(ExtendedLengthPathA(image_path).c_str(), FILE_ATTRIBUTE_NORMAL);
        SetFileAttributesA(ExtendedLengthPathA(directory_path).c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
        DeleteFileA(ExtendedLengthPathA(temporary_directory_path).c_str());

        std::fstream image_output(
            ExtendedLengthPathA(temporary_image_path),
            std::ios::binary | std::ios::out | std::ios::trunc);
        if (!image_output) return false;

        std::vector<ImgV1DirectoryEntry> entries;
        std::uint64_t position = 0;
        bool okay = true;
        for (const auto& resource : group.resources) {
            const std::string& filename = resource.first;
            const OverlayEntry& overlay = resource.second;
            if (filename.empty() || filename.size() >= kImgV1FilenameLength) continue;

            std::ifstream input(ExtendedLengthPathA(overlay.full_path), std::ios::binary);
            if (!input) {
                okay = false;
                break;
            }
            input.seekg(0, std::ios::end);
            const std::streamoff size_signed = input.tellg();
            if (size_signed <= 0) {
                okay = false;
                break;
            }
            const std::uint64_t size = static_cast<std::uint64_t>(size_signed);
            if (size > std::numeric_limits<std::uint64_t>::max() - 2047ull) {
                okay = false;
                break;
            }
            const std::uint64_t size_blocks = (size + 2047ull) / 2048ull;
            const std::uint64_t offset_blocks = position / 2048ull;
            if (size_blocks > std::numeric_limits<std::uint32_t>::max() ||
                offset_blocks > std::numeric_limits<std::uint32_t>::max()) {
                okay = false;
                break;
            }

            if (!WriteArchivePadding(image_output, position)) {
                okay = false;
                break;
            }
            const std::uint64_t aligned_offset_blocks = position / 2048ull;
            input.clear();
            input.seekg(0, std::ios::beg);
            image_output.seekp(static_cast<std::streamoff>(position), std::ios::beg);
            char buffer[64 * 1024];
            while (input) {
                input.read(buffer, sizeof(buffer));
                const std::streamsize count = input.gcount();
                if (count > 0) image_output.write(buffer, count);
                if (!image_output) {
                    okay = false;
                    break;
                }
            }
            if (!okay || !input.eof()) {
                okay = false;
                break;
            }

            position += size;
            if (!WriteArchivePadding(image_output, position)) {
                okay = false;
                break;
            }

            ImgV1DirectoryEntry entry{};
            entry.offset_blocks = static_cast<std::uint32_t>(aligned_offset_blocks);
            entry.size_blocks = static_cast<std::uint32_t>(size_blocks);
            std::memcpy(entry.filename, filename.data(), filename.size());
            entries.push_back(entry);
        }

        image_output.flush();
        okay = okay && static_cast<bool>(image_output);
        image_output.close();
        okay = okay && !image_output.fail();
        if (!okay || entries.empty()) {
            DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
            DeleteFileA(ExtendedLengthPathA(temporary_directory_path).c_str());
            return false;
        }

        std::ofstream directory_output(
            ExtendedLengthPathA(temporary_directory_path),
            std::ios::binary | std::ios::out | std::ios::trunc);
        if (!directory_output) {
            DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
            return false;
        }
        directory_output.write(
            reinterpret_cast<const char*>(entries.data()),
            static_cast<std::streamsize>(entries.size() * sizeof(ImgV1DirectoryEntry)));
        directory_output.flush();
        okay = static_cast<bool>(directory_output);
        directory_output.close();
        okay = okay && !directory_output.fail();
        if (!okay) {
            DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
            DeleteFileA(ExtendedLengthPathA(temporary_directory_path).c_str());
            return false;
        }

        if (!MoveFileExA(
                ExtendedLengthPathA(temporary_image_path).c_str(),
                ExtendedLengthPathA(image_path).c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
            DeleteFileA(ExtendedLengthPathA(temporary_directory_path).c_str());
            return false;
        }
        if (!MoveFileExA(
                ExtendedLengthPathA(temporary_directory_path).c_str(),
                ExtendedLengthPathA(directory_path).c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileA(ExtendedLengthPathA(image_path).c_str());
            DeleteFileA(ExtendedLengthPathA(temporary_directory_path).c_str());
            return false;
        }

        CustomArchiveRegistration registration;
        registration.image_path = image_relative;
        registration.mod_name = group.owner.mod_name;
        registration.priority = group.owner.priority;
        registration.mod_id = group.owner.mod_id;
        registrations.push_back(std::move(registration));
    }
    return true;
}

bool BuildV1ArchiveFromV2(
    const std::string& source_image_path,
    const std::string& target_directory_path,
    const std::string& target_image_path) {
    std::ifstream input(ExtendedLengthPathA(source_image_path), std::ios::binary);
    if (!input) return false;

    char magic[4]{};
    std::uint32_t entry_count = 0;
    input.read(magic, sizeof(magic));
    input.read(reinterpret_cast<char*>(&entry_count), sizeof(entry_count));
    if (!input || std::memcmp(magic, "VER2", sizeof(magic)) != 0 ||
        entry_count == 0 || entry_count > 1000000)
        return false;

    input.seekg(0, std::ios::end);
    const std::streamoff source_size_signed = input.tellg();
    if (source_size_signed <= 0) return false;
    const std::uint64_t source_size = static_cast<std::uint64_t>(source_size_signed);
    const std::uint64_t directory_end = 8ull +
        static_cast<std::uint64_t>(entry_count) * sizeof(ImgV2DirectoryEntry);
    if (directory_end > source_size) return false;
    const std::uint64_t payload_start_bytes =
        ((directory_end + 2047ull) / 2048ull) * 2048ull;
    if (payload_start_bytes >= source_size) return false;
    const std::uint64_t payload_start_blocks = payload_start_bytes / 2048ull;
    std::vector<ImgV2DirectoryEntry> v2_entries(entry_count);
    input.clear();
    input.seekg(8, std::ios::beg);
    input.read(reinterpret_cast<char*>(v2_entries.data()),
        static_cast<std::streamsize>(v2_entries.size() * sizeof(ImgV2DirectoryEntry)));
    if (!input) return false;

    std::vector<ImgV1DirectoryEntry> v1_entries;
    v1_entries.reserve(v2_entries.size());
    for (const ImgV2DirectoryEntry& source_entry : v2_entries) {
        if (!source_entry.filename[0]) continue;

        // Stock IMG V2 archives use the streaming-size field and leave the
        // archive-size field at zero. Differing non-zero sizes imply a packed
        // representation that cannot be passed to the VCS IMG V1 loader.
        if (source_entry.stream_size_blocks && source_entry.archive_size_blocks &&
            source_entry.stream_size_blocks != source_entry.archive_size_blocks)
            return false;
        const std::uint32_t size_blocks = source_entry.stream_size_blocks
            ? source_entry.stream_size_blocks : source_entry.archive_size_blocks;
        if (!size_blocks || source_entry.offset_blocks < payload_start_blocks)
            return false;

        const std::uint64_t source_offset =
            static_cast<std::uint64_t>(source_entry.offset_blocks) * 2048ull;
        const std::uint64_t stored_size =
            static_cast<std::uint64_t>(size_blocks) * 2048ull;
        if (source_offset < payload_start_bytes ||
            source_offset > source_size || stored_size > source_size - source_offset)
            return false;

        ImgV1DirectoryEntry converted{};
        converted.offset_blocks = static_cast<std::uint32_t>(
            source_entry.offset_blocks - payload_start_blocks);
        converted.size_blocks = size_blocks;
        std::memcpy(converted.filename, source_entry.filename,
            sizeof(converted.filename));
        v1_entries.push_back(converted);
    }
    if (v1_entries.empty()) return false;

    DeleteFileA(ExtendedLengthPathA(target_image_path).c_str());
    DeleteFileA(ExtendedLengthPathA(target_directory_path).c_str());
    struct TemporaryV2ConversionFiles {
        const std::string& image_path;
        const std::string& directory_path;
        bool keep;
        TemporaryV2ConversionFiles(
            const std::string& image, const std::string& directory)
            : image_path(image), directory_path(directory), keep(false) {}
        ~TemporaryV2ConversionFiles() {
            if (!keep) {
                DeleteFileA(ExtendedLengthPathA(image_path).c_str());
                DeleteFileA(ExtendedLengthPathA(directory_path).c_str());
            }
        }
    } temporary_files{target_image_path, target_directory_path};

    std::ofstream image_output(
        ExtendedLengthPathA(target_image_path), std::ios::binary | std::ios::trunc);
    if (!image_output) return false;
    input.clear();
    input.seekg(static_cast<std::streamoff>(payload_start_bytes), std::ios::beg);
    char buffer[64 * 1024];
    while (input) {
        input.read(buffer, sizeof(buffer));
        const std::streamsize count = input.gcount();
        if (count > 0) image_output.write(buffer, count);
        if (!image_output) return false;
    }
    image_output.flush();
    const bool image_ok = static_cast<bool>(image_output);
    image_output.close();
    if (!image_ok) return false;

    std::ofstream directory_output(
        ExtendedLengthPathA(target_directory_path), std::ios::binary | std::ios::trunc);
    if (!directory_output) return false;
    directory_output.write(reinterpret_cast<const char*>(v1_entries.data()),
        static_cast<std::streamsize>(v1_entries.size() * sizeof(ImgV1DirectoryEntry)));
    directory_output.flush();
    const bool directory_ok = static_cast<bool>(directory_output);
    directory_output.close();
    if (!directory_ok) return false;

    temporary_files.keep = true;
    return true;
}

bool BuildArchiveCacheLocked(
    const ArchiveSpec& spec,
    const OverlayMap& overlays,
    const ArchiveBaseOverride& base_override,
    std::string& cache_directory_path,
    std::string& cache_image_path) {
    if (g_game_path.empty() || (overlays.empty() && !base_override.active)) return false;

    const std::string base_directory_path = base_override.active
        ? base_override.directory_path : g_game_path + spec.directory_relative;
    const std::string base_image_path = base_override.active
        ? base_override.image_path : g_game_path + spec.image_relative;

    const bool base_is_v2 = base_override.active &&
        _stricmp(base_directory_path.c_str(), base_image_path.c_str()) == 0 &&
        IsImgV2ArchiveA(base_image_path);
    if (base_is_v2) {
        cache_directory_path = g_game_path + "modloader\\.data\\cache\\vcs-stream";
        if (!EnsureDirectoryA(cache_directory_path)) return false;
        const std::string converted_base = cache_directory_path +
            "\\vcsml_" + spec.id + "_v2base";
        const std::string converted_image = converted_base + ".img";
        const std::string converted_directory = converted_base + ".dir";
        if (!BuildV1ArchiveFromV2(
                base_image_path, converted_directory, converted_image)) {
            LogVcsfs("std.vcsfs: rejected an IMG V2 archive with invalid or packed entries.");
            return false;
        }

        ArchiveBaseOverride converted_override = base_override;
        converted_override.directory_path = converted_directory;
        converted_override.image_path = converted_image;
        const bool built = BuildArchiveCacheLocked(
            spec, overlays, converted_override, cache_directory_path, cache_image_path);
        DeleteFileA(ExtendedLengthPathA(converted_image).c_str());
        DeleteFileA(ExtendedLengthPathA(converted_directory).c_str());
        return built;
    }

    std::ifstream directory_input(ExtendedLengthPathA(base_directory_path), std::ios::binary);
    if (!directory_input) return false;
    directory_input.seekg(0, std::ios::end);
    const std::streamoff directory_size = directory_input.tellg();
    if (directory_size <= 0 ||
        directory_size % static_cast<std::streamoff>(sizeof(ImgV1DirectoryEntry)) != 0)
        return false;
    directory_input.seekg(0, std::ios::beg);

    std::vector<ImgV1DirectoryEntry> entries(
        static_cast<std::size_t>(directory_size / sizeof(ImgV1DirectoryEntry)));
    directory_input.read(
        reinterpret_cast<char*>(entries.data()), static_cast<std::streamsize>(directory_size));
    if (!directory_input || entries.empty()) return false;

    // The VCS x64 loader reads 0x20-byte directory records and compares the
    // filename at byte offset 0x08, matching IMG V1's 8-byte header plus 24-byte
    // filename. Keep generated caches headerless; actual archive payloads still
    // need validation against the user's .dir/.img files when they are available.
    if (std::memcmp(entries.data(), "VER2", 4) == 0 ||
        std::memcmp(entries.data(), "VER1", 4) == 0) return false;

    std::ifstream image_input(ExtendedLengthPathA(base_image_path), std::ios::binary);
    if (!image_input) return false;
    image_input.seekg(0, std::ios::end);
    const std::streamoff base_image_size_signed = image_input.tellg();
    if (base_image_size_signed <= 0) return false;
    const std::uint64_t base_image_size = static_cast<std::uint64_t>(base_image_size_signed);

    for (const ImgV1DirectoryEntry& entry : entries) {
        if (!entry.filename[0]) continue;
        const std::uint64_t offset = static_cast<std::uint64_t>(entry.offset_blocks) * 2048ull;
        // VCS uses the GTA III/VC IMG V1 record: offset and sector count are
        // separate 32-bit values followed by a 24-byte filename.
        const std::uint64_t stored_size =
            static_cast<std::uint64_t>(entry.size_blocks) * 2048ull;
        if (offset > base_image_size || stored_size > base_image_size - offset) return false;
    }

    cache_directory_path = g_game_path + "modloader\\.data\\cache\\vcs-stream";
    if (!EnsureDirectoryA(cache_directory_path)) return false;
    cache_image_path = cache_directory_path + "\\vcsml_" + spec.id + ".img";
    const std::string cache_dir_path = cache_directory_path + "\\vcsml_" + spec.id + ".dir";
    const std::string temporary_image_path = cache_image_path + ".tmp";
    const std::string temporary_dir_path = cache_dir_path + ".tmp";

    struct TemporaryCacheFiles {
        const std::string& image_path;
        const std::string& directory_path;
        bool keep = false;
        ~TemporaryCacheFiles() {
            if (!keep) {
                DeleteFileA(ExtendedLengthPathA(image_path).c_str());
                DeleteFileA(ExtendedLengthPathA(directory_path).c_str());
            }
        }
    } temporary_files{temporary_image_path, temporary_dir_path};

    SetFileAttributesA(ExtendedLengthPathA(cache_image_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(cache_dir_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_image_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesA(ExtendedLengthPathA(temporary_dir_path).c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
    DeleteFileA(ExtendedLengthPathA(temporary_dir_path).c_str());
    if (!CopyFileA(ExtendedLengthPathA(base_image_path).c_str(), ExtendedLengthPathA(temporary_image_path).c_str(), FALSE))
        return false;

    std::fstream image_output(
        ExtendedLengthPathA(temporary_image_path), std::ios::binary | std::ios::in | std::ios::out);
    if (!image_output) {
        DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
        return false;
    }
    image_output.seekp(0, std::ios::end);
    const std::streampos end_position = image_output.tellp();
    if (end_position < 0) return false;
    std::uint64_t position = static_cast<std::uint64_t>(end_position);

    std::vector<std::pair<std::string, OverlayEntry>> ordered_overlays;
    ordered_overlays.reserve(overlays.size());
    for (const auto& item : overlays) {
        const OverlayEntry* selected = FindBestOverlay(item.second);
        const bool outranks_base = !base_override.active ||
            (selected && OverlayOutranksArchiveBase(*selected, base_override));
        if (selected && outranks_base)
            ordered_overlays.emplace_back(item.first, *selected);
    }
    std::sort(ordered_overlays.begin(), ordered_overlays.end(),
        [](const auto& left, const auto& right) { return left.first < right.first; });

    for (const auto& item : ordered_overlays) {
        const std::string& filename = item.first;
        const OverlayEntry& overlay = item.second;
        if (filename.empty() || filename.size() >= kImgV1FilenameLength)
            continue;

        std::ifstream mod_input(ExtendedLengthPathA(overlay.full_path), std::ios::binary);
        if (!mod_input) return false;
        mod_input.seekg(0, std::ios::end);
        const std::streamoff mod_size_signed = mod_input.tellg();
        if (mod_size_signed <= 0) return false;
        const std::uint64_t mod_size = static_cast<std::uint64_t>(mod_size_signed);
        const std::uint64_t size_blocks = (mod_size + 2047ull) / 2048ull;
        if (size_blocks > std::numeric_limits<std::uint32_t>::max()) return false;

        if (!WriteArchivePadding(image_output, position)) return false;
        const std::uint64_t offset_blocks = position / 2048ull;
        if (offset_blocks > std::numeric_limits<std::uint32_t>::max()) return false;

        mod_input.clear();
        mod_input.seekg(0, std::ios::beg);
        image_output.seekp(static_cast<std::streamoff>(position), std::ios::beg);
        char buffer[64 * 1024];
        while (mod_input) {
            mod_input.read(buffer, sizeof(buffer));
            const std::streamsize count = mod_input.gcount();
            if (count > 0) image_output.write(buffer, count);
            if (!image_output) return false;
        }
        position += mod_size;
        if (!WriteArchivePadding(image_output, position)) return false;

        ImgV1DirectoryEntry replacement{};
        replacement.offset_blocks = static_cast<std::uint32_t>(offset_blocks);
        replacement.size_blocks = static_cast<std::uint32_t>(size_blocks);
        std::memcpy(replacement.filename, filename.data(), filename.size());

        const auto existing = std::find_if(entries.begin(), entries.end(),
            [&filename](const ImgV1DirectoryEntry& entry) {
                return EntryFilenameLower(entry) == filename;
            });
        if (existing != entries.end()) *existing = replacement;
        else entries.push_back(replacement);
    }

    image_output.flush();
    const bool image_write_succeeded = static_cast<bool>(image_output);
    image_output.close();
    if (!image_write_succeeded || !image_output) {
        DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
        return false;
    }

    std::ofstream directory_output(ExtendedLengthPathA(temporary_dir_path), std::ios::binary | std::ios::trunc);
    if (!directory_output) {
        DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
        DeleteFileA(ExtendedLengthPathA(temporary_dir_path).c_str());
        return false;
    }
    directory_output.write(
        reinterpret_cast<const char*>(entries.data()),
        static_cast<std::streamsize>(entries.size() * sizeof(ImgV1DirectoryEntry)));
    directory_output.flush();
    const bool directory_write_succeeded = static_cast<bool>(directory_output);
    directory_output.close();
    if (!directory_write_succeeded || !directory_output) {
        DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
        DeleteFileA(ExtendedLengthPathA(temporary_dir_path).c_str());
        return false;
    }

    // Publish the image first and its directory last. The runtime never marks
    // the pair ready unless both final files have been moved into place.
    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_image_path).c_str(), ExtendedLengthPathA(cache_image_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(temporary_image_path).c_str());
        DeleteFileA(ExtendedLengthPathA(temporary_dir_path).c_str());
        return false;
    }
    if (!MoveFileExA(
            ExtendedLengthPathA(temporary_dir_path).c_str(), ExtendedLengthPathA(cache_dir_path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(ExtendedLengthPathA(cache_image_path).c_str());
        DeleteFileA(ExtendedLengthPathA(temporary_dir_path).c_str());
        return false;
    }

    temporary_files.keep = true;
    return true;
}

bool EnsureArchiveCacheBuilt(
    const ArchiveSpec& spec, const ArchiveBaseOverride& base_override,
    std::string& cache_directory_path, std::string& cache_image_path) {
    AcquireSRWLockExclusive(&g_archive_lock);
    ArchiveState& state = g_archive_states[spec.id];
    if (state.ready && (state.used || !state.dirty)) {
        cache_directory_path = g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_" +
                               spec.id + ".dir";
        cache_image_path = g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_" +
                           spec.id + ".img";
        state.used = true;
        ReleaseSRWLockExclusive(&g_archive_lock);
        return true;
    }

    const auto archive = g_archive_overlays.find(spec.id);
    const bool has_entry_overlays =
        archive != g_archive_overlays.end() && !archive->second.empty();
    const bool needs_v2_conversion = base_override.active &&
        _stricmp(base_override.directory_path.c_str(),
            base_override.image_path.c_str()) == 0 &&
        IsImgV2ArchiveA(base_override.image_path);
    if (!has_entry_overlays && !needs_v2_conversion) {
        state.ready = false;
        state.dirty = false;
        ReleaseSRWLockExclusive(&g_archive_lock);
        return false;
    }

    const OverlayMap empty_overlays;
    const OverlayMap& selected_overlays =
        has_entry_overlays ? archive->second : empty_overlays;
    std::string cache_directory;
    std::string cache_image;
    const bool built = BuildArchiveCacheLocked(
        spec, selected_overlays, base_override, cache_directory, cache_image);
    state.ready = built;
    state.dirty = false;
    if (built) {
        cache_directory_path = cache_directory + "\\vcsml_" + spec.id + ".dir";
        cache_image_path = cache_image;
        state.used = true;
    }
    ReleaseSRWLockExclusive(&g_archive_lock);

    if (built) {
        const std::string message = std::string("std.vcsfs: built IMG V1 cache for ") +
                                    spec.id + ".";
        LogVcsfs(message.c_str());
    } else {
        LogVcsfs("std.vcsfs: IMG V1 cache could not be built; using the original archive paths.");
    }
    return built;
}

bool FindArchiveCachePathA(const std::string& relative_key, std::string& cache_path) {
    if (!IsArchiveRelativePath(relative_key)) return false;
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (spec.directoryless) continue;
        if (relative_key != spec.directory_relative && relative_key != spec.image_relative)
            continue;

        bool cache_already_active = false;
        bool explicit_pair_already_used = false;
        AcquireSRWLockShared(&g_archive_lock);
        const auto state_it = g_archive_states.find(spec.id);
        if (state_it != g_archive_states.end()) {
            cache_already_active = state_it->second.ready && state_it->second.used;
            explicit_pair_already_used =
                state_it->second.used && state_it->second.explicit_pair_used &&
                !state_it->second.ready;
        }
        ReleaseSRWLockShared(&g_archive_lock);

        if (explicit_pair_already_used) return false;

        ArchiveBaseOverride base_override;
        bool has_any_pair_override = false;
        bool has_entry_overlays = false;
        if (!cache_already_active) {
            AcquireSRWLockShared(&g_overlay_lock);
            const auto directory_it = g_overlay.find(spec.directory_relative);
            const auto image_it = g_overlay.find(spec.image_relative);
            has_any_pair_override =
                directory_it != g_overlay.end() || image_it != g_overlay.end();

            const OverlayEntry* selected_directory = nullptr;
            const OverlayEntry* selected_image = nullptr;
            if (FindMatchingArchivePair(
                    directory_it == g_overlay.end() ? nullptr : &directory_it->second,
                    image_it == g_overlay.end() ? nullptr : &image_it->second,
                    selected_directory, selected_image)) {
                base_override.directory_path = selected_directory->full_path;
                base_override.image_path = selected_image->full_path;
                base_override.mod_name = selected_directory->mod_name;
                base_override.priority = std::min(
                    selected_directory->priority, selected_image->priority);
                base_override.active = true;
            }
            ReleaseSRWLockShared(&g_overlay_lock);

            // An incomplete whole-archive replacement is never mixed with the
            // stock archive. The ordinary overlay path reports and ignores it.
            if (has_any_pair_override && !base_override.active) return false;

            AcquireSRWLockShared(&g_archive_lock);
            const auto archive_it = g_archive_overlays.find(spec.id);
            has_entry_overlays =
                archive_it != g_archive_overlays.end() && !archive_it->second.empty();
            ReleaseSRWLockShared(&g_archive_lock);

            // A complete V1 replacement pair is used directly unless there are
            // per-entry resources to merge on top of it. A single-file V2 archive
            // must still be converted to the VCS IMG V1 pair, even without overlays.
            const bool needs_v2_conversion = base_override.active &&
                _stricmp(base_override.directory_path.c_str(),
                    base_override.image_path.c_str()) == 0 &&
                IsImgV2ArchiveA(base_override.image_path);
            if (base_override.active && !has_entry_overlays && !needs_v2_conversion)
                return false;
        }

        std::string cache_directory_path;
        std::string cache_image_path;
        if (!EnsureArchiveCacheBuilt(
                spec, base_override, cache_directory_path, cache_image_path))
            return false;

        cache_path = relative_key == spec.directory_relative
            ? cache_directory_path : cache_image_path;
        return true;
    }
    return false;
}

bool GetArchivePairInfo(
    const std::string& relative_key,
    std::string& directory_relative,
    std::string& image_relative,
    std::string& archive_id) {
    const std::size_t slash = relative_key.find_last_of('\\');
    const std::size_t dot = relative_key.find_last_of('.');
    if (dot == std::string::npos ||
        (slash != std::string::npos && dot < slash) ||
        dot + 1 >= relative_key.size()) return false;

    const std::string extension = relative_key.substr(dot + 1);
    if (_stricmp(extension.c_str(), "dir") != 0 &&
        _stricmp(extension.c_str(), "img") != 0) return false;

    const std::string stem = relative_key.substr(0, dot);
    if (stem.empty()) return false;

    const std::string normalized_key = NormalizeDataPath(relative_key);
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (spec.directoryless &&
            _stricmp(normalized_key.c_str(), spec.image_relative.c_str()) == 0)
            return false;
    }

    directory_relative = stem + ".dir";
    image_relative = stem + ".img";
    archive_id = stem;

    // A mod folder may contain a complete replacement pair such as
    // "qaz\\gta3.dir" + "qaz\\gta3.img". The game still opens the stock
    // archive paths, so route known archive basenames to their real VCS paths.
    const std::size_t stem_slash = stem.find_last_of('\\');
    const std::string archive_name = stem_slash == std::string::npos
        ? stem : stem.substr(stem_slash + 1);
    // Prefer a path declared by DAT or discovered as a concrete custom pair.
    // Only fall back to a stock basename when no exact archive path exists.
    bool exact_match = false;
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (spec.directoryless) continue;
        if (_stricmp(normalized_key.c_str(), spec.directory_relative.c_str()) == 0 ||
            _stricmp(normalized_key.c_str(), spec.image_relative.c_str()) == 0) {
            directory_relative = spec.directory_relative;
            image_relative = spec.image_relative;
            archive_id = spec.id;
            exact_match = true;
            break;
        }
    }
    if (!exact_match) {
        for (const ArchiveSpec& spec : GetArchiveSpecs()) {
            if (spec.directoryless || !spec.stock) continue;
            if (_stricmp(archive_name.c_str(), spec.id.c_str()) == 0) {
                directory_relative = spec.directory_relative;
                image_relative = spec.image_relative;
                archive_id = spec.id;
                break;
            }
        }
    }
    return true;
}

bool IsStockArchiveId(const std::string& archive_id) {
    for (const ArchiveSpec& spec : GetArchiveSpecs()) {
        if (!spec.directoryless && spec.stock && archive_id == spec.id) return true;
    }
    return false;
}

std::vector<CustomArchiveRegistration> CollectCustomArchiveRegistrations() {
    std::vector<CustomArchiveRegistration> registrations;

    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& candidate : g_overlay) {
        const std::string& key = candidate.first;
        const std::size_t dot = key.find_last_of('.');
        if (dot == std::string::npos ||
            _stricmp(key.c_str() + dot + 1, "dir") != 0) continue;

        std::string directory_relative;
        std::string image_relative;
        std::string archive_id;
        if (!GetArchivePairInfo(
                key, directory_relative, image_relative, archive_id) ||
            directory_relative != key || IsStockArchiveId(archive_id)) continue;

        const auto directory = g_overlay.find(directory_relative);
        const auto image = g_overlay.find(image_relative);
        if (directory == g_overlay.end() || image == g_overlay.end()) continue;

        const OverlayEntry* selected_directory = nullptr;
        const OverlayEntry* selected_image = nullptr;
        if (!FindMatchingArchivePair(
                &directory->second, &image->second,
                selected_directory, selected_image)) continue;

        CustomArchiveRegistration registration;
        registration.image_path = image_relative;
        registration.mod_name = selected_directory->mod_name;
        registration.priority = std::min(
            selected_directory->priority, selected_image->priority);
        registration.mod_id = selected_directory->mod_id;
        registrations.push_back(std::move(registration));
    }

    // IMG V2 embeds its directory in the .IMG file and has no sibling .DIR.
    // Register these custom archives so gta_vcs.dat can point at the converted
    // V1 cache pair generated when the game opens the archive.
    for (const auto& candidate : g_overlay) {
        const std::string& key = candidate.first;
        const std::size_t dot = key.find_last_of('.');
        if (dot == std::string::npos ||
            _stricmp(key.c_str() + dot + 1, "img") != 0) continue;

        std::string directory_relative;
        std::string image_relative;
        std::string archive_id;
        if (!GetArchivePairInfo(
                key, directory_relative, image_relative, archive_id) ||
            image_relative != key || IsStockArchiveId(archive_id) ||
            g_overlay.find(directory_relative) != g_overlay.end()) continue;

        const OverlayEntry* selected_directory = nullptr;
        const OverlayEntry* selected_image = nullptr;
        if (!FindMatchingArchivePair(
                nullptr, &candidate.second, selected_directory, selected_image))
            continue;

        CustomArchiveRegistration registration;
        registration.image_path = image_relative;
        registration.mod_name = selected_image->mod_name;
        registration.priority = selected_image->priority;
        registration.mod_id = selected_image->mod_id;
        registrations.push_back(std::move(registration));
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    std::sort(registrations.begin(), registrations.end(),
        [](const CustomArchiveRegistration& left,
           const CustomArchiveRegistration& right) {
            if (left.priority != right.priority)
                return left.priority < right.priority;
            if (left.mod_name.empty() != right.mod_name.empty())
                return left.mod_name.empty();
            if (!left.mod_name.empty() &&
                _stricmp(left.mod_name.c_str(), right.mod_name.c_str()) != 0)
                return _stricmp(left.mod_name.c_str(), right.mod_name.c_str()) < 0;
            if (left.image_path != right.image_path)
                return _stricmp(left.image_path.c_str(), right.image_path.c_str()) < 0;
            return left.mod_id < right.mod_id;
        });

    registrations.erase(
        std::unique(registrations.begin(), registrations.end(),
            [](const CustomArchiveRegistration& left,
               const CustomArchiveRegistration& right) {
                return _stricmp(left.image_path.c_str(), right.image_path.c_str()) == 0;
            }),
        registrations.end());
    return registrations;
}

bool HasCustomArchiveRegistrations() {
    return !CollectCustomArchiveRegistrations().empty();
}

bool HasStreamResources() {
    AcquireSRWLockShared(&g_overlay_lock);
    bool has_resources = false;
    for (const auto& item : g_stream_resource_overlays) {
        if (item.first != "ped.ifp" && !item.second.empty()) {
            has_resources = true;
            break;
        }
    }
    ReleaseSRWLockShared(&g_overlay_lock);
    return has_resources;
}

bool IsArchiveRelativePath(const std::string& relative_key) {
    std::string directory_relative;
    std::string image_relative;
    std::string archive_id;
    return GetArchivePairInfo(
        relative_key, directory_relative, image_relative, archive_id);
}

bool IsDataRelativePath(const std::string& relative_key) {
    for (const DataSpec& spec : kDataSpecs) {
        if (relative_key == spec.target_relative) return true;
    }
    return false;
}


bool FindExplicitArchivePathA(
    const std::string& relative_key, std::string& explicit_path) {
    std::string directory_relative;
    std::string image_relative;
    std::string archive_id;
    if (!GetArchivePairInfo(
            relative_key, directory_relative, image_relative, archive_id)) return false;

    AcquireSRWLockShared(&g_archive_lock);
    const auto state = g_archive_states.find(archive_id);
    if (state != g_archive_states.end() &&
        state->second.explicit_pair_used && !state->second.ready) {
        explicit_path = relative_key == directory_relative
            ? state->second.explicit_directory_path
            : state->second.explicit_image_path;
    }
    ReleaseSRWLockShared(&g_archive_lock);
    return !explicit_path.empty();
}

void MarkExplicitArchivePairUsed(const std::string& relative_key) {
    std::string directory_relative;
    std::string image_relative;
    std::string archive_id;
    if (!GetArchivePairInfo(
            relative_key, directory_relative, image_relative, archive_id)) return;

    std::string directory_path;
    std::string image_path;

    AcquireSRWLockShared(&g_overlay_lock);
    const auto directory = g_overlay.find(directory_relative);
    const auto image = g_overlay.find(image_relative);
    const OverlayEntry* selected_directory = nullptr;
    const OverlayEntry* selected_image = nullptr;
    if (FindMatchingArchivePair(
            directory == g_overlay.end() ? nullptr : &directory->second,
            image == g_overlay.end() ? nullptr : &image->second,
            selected_directory, selected_image)) {
        directory_path = selected_directory->full_path;
        image_path = selected_image->full_path;
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    if (directory_path.empty() || image_path.empty()) return;

    AcquireSRWLockExclusive(&g_archive_lock);
    ArchiveState& state = g_archive_states[archive_id];
    if (!state.ready && !state.explicit_pair_used) {
        state.used = true;
        state.explicit_pair_used = true;
        state.explicit_directory_path = std::move(directory_path);
        state.explicit_image_path = std::move(image_path);
    }
    ReleaseSRWLockExclusive(&g_archive_lock);
}

bool IsIncompleteArchiveOverride(const std::string& relative_key) {
    std::string directory_relative;
    std::string image_relative;
    std::string archive_id;
    if (!GetArchivePairInfo(
            relative_key, directory_relative, image_relative, archive_id)) return false;

    AcquireSRWLockShared(&g_overlay_lock);
    const auto directory_it = g_overlay.find(directory_relative);
    const auto image_it = g_overlay.find(image_relative);
    const OverlayEntry* selected_directory = nullptr;
    const OverlayEntry* selected_image = nullptr;
    const bool has_directory_override = directory_it != g_overlay.end();
    const bool has_image_override = image_it != g_overlay.end();
    const bool has_complete_pair = FindMatchingArchivePair(
        has_directory_override ? &directory_it->second : nullptr,
        has_image_override ? &image_it->second : nullptr,
        selected_directory, selected_image);
    ReleaseSRWLockShared(&g_overlay_lock);

    if (!has_directory_override && !has_image_override) return false;
    if (has_complete_pair) return false;

    AcquireSRWLockExclusive(&g_archive_lock);
    ArchiveState& state = g_archive_states[archive_id];
    const bool should_log = !state.incomplete_override_log_sent;
    state.incomplete_override_log_sent = true;
    ReleaseSRWLockExclusive(&g_archive_lock);
    if (should_log) {
        LogVcsfs("std.vcsfs: an IMG archive override must provide both matching .dir and .img files from the same mod; ignoring the incomplete pair.");
    }
    return true;
}

void PinExplicitArchivePairPath(
    const std::string& relative_key, std::string& selected_path) {
    MarkExplicitArchivePairUsed(relative_key);
    std::string pinned_path;
    if (FindExplicitArchivePathA(relative_key, pinned_path))
        selected_path = std::move(pinned_path);
}

const char* BasenameA(const char* path) {
    const char* basename = path;
    if (!path) return "";
    for (const char* current = path; *current; ++current)
        if (*current == '\\' || *current == '/') basename = current + 1;
    return basename;
}

const wchar_t* BasenameW(const wchar_t* path) {
    const wchar_t* basename = path;
    if (!path) return L"";
    for (const wchar_t* current = path; *current; ++current)
        if (*current == L'\\' || *current == L'/') basename = current + 1;
    return basename;
}

bool ResolveGamePathA(LPCSTR input, std::string& key) {
    if (!input || !input[0] || g_game_path.empty()) return false;
    if (std::strchr(input, '*') || std::strchr(input, '?')) return false;

    std::string combined;
    if (IsAbsolutePathA(input)) combined = input;
    else combined = g_game_path + input;

    constexpr DWORD kPathCapacity = 32768;
    std::vector<char> full_path(kPathCapacity);
    const DWORD length = GetFullPathNameA(
        combined.c_str(), kPathCapacity, full_path.data(), nullptr);
    if (!length || length >= kPathCapacity) return false;

    if (length < g_game_path.size() ||
        _strnicmp(full_path.data(), g_game_path.c_str(), g_game_path.size()) != 0)
        return false;

    key = NormalizeRelativePath(
        full_path.data() + g_game_path.size(),
        static_cast<std::size_t>(length) - g_game_path.size());
    return !key.empty();
}

bool AnsiToWide(const std::string& input, std::wstring& output) {
    if (input.empty()) return false;
    const int needed = MultiByteToWideChar(CP_ACP, 0, input.c_str(), -1, nullptr, 0);
    if (needed <= 0) return false;

    std::vector<wchar_t> buffer(static_cast<std::size_t>(needed));
    if (!MultiByteToWideChar(CP_ACP, 0, input.c_str(), -1, buffer.data(), needed))
        return false;

    output.assign(buffer.data());
    return true;
}

bool WideToAnsi(LPCWSTR input, std::string& output) {
    if (!input || !input[0]) return false;
    const int needed = WideCharToMultiByte(CP_ACP, 0, input, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return false;

    std::vector<char> buffer(static_cast<std::size_t>(needed));
    if (!WideCharToMultiByte(CP_ACP, 0, input, -1, buffer.data(), needed, nullptr, nullptr))
        return false;

    output.assign(buffer.data());
    return true;
}

std::string ExtendedLengthPathA(const std::string& path) {
    return vcsml_module_path::ExtendedLengthPathA(path);
}

std::wstring ExtendedLengthPathW(const std::wstring& path) {
    return vcsml_module_path::ExtendedLengthPathW(path);
}

bool FindOverlayPathA(LPCSTR input, std::string& mod_path) {
    mod_path.clear();
    std::string key;
    if (!ResolveGamePathA(input, key)) return false;

    if (FindGxtCachePathA(key, mod_path)) return true;
    if (FindExtendedDataMergeCachePathA(key, mod_path)) return true;
    if (FindDataCachePathA(key, mod_path)) return true;
    if (FindIdeCachePathA(key, mod_path)) return true;
    if (FindCarcolsCachePathA(key, mod_path)) return true;
    if (FindHandlingCachePathA(key, mod_path)) return true;
    if (FindPedstatsCachePathA(key, mod_path)) return true;
    if (FindSurfaceCachePathA(key, mod_path)) return true;
    if (FindPedCachePathA(key, mod_path)) return true;
    if (FindPedgrpCachePathA(key, mod_path)) return true;
    if (FindWeaponCachePathA(key, mod_path)) return true;
    if (FindObjectCachePathA(key, mod_path)) return true;
    if (FindParticleCachePathA(key, mod_path)) return true;
    if (FindArchiveCachePathA(key, mod_path)) return true;

    // Never expose a raw IMG V2 file to the VCS IMG V1 loader if conversion
    // failed (for example, because the archive contains packed entries).
    std::string archive_directory;
    std::string archive_image;
    std::string archive_id;
    if (GetArchivePairInfo(key, archive_directory, archive_image, archive_id) &&
        _stricmp(key.c_str(), archive_image.c_str()) == 0) {
        bool unconverted_v2 = false;
        AcquireSRWLockShared(&g_overlay_lock);
        const auto image_override = g_overlay.find(key);
        if (image_override != g_overlay.end()) {
            const OverlayEntry* candidate = FindBestOverlay(image_override->second);
            unconverted_v2 = candidate && IsImgV2ArchiveA(candidate->full_path);
        }
        ReleaseSRWLockShared(&g_overlay_lock);
        if (unconverted_v2) return false;
    }

    if (FindExplicitArchivePathA(key, mod_path)) return true;
    if (FindDirectorylessArchiveOverlayPathA(key, mod_path)) return true;
    if (IsDirectorylessArchivePath(key)) return false;
    if (IsIncompleteArchiveOverride(key)) return false;

    AcquireSRWLockShared(&g_overlay_lock);
    const auto it = g_overlay.find(key);
    const OverlayEntry* exact = it == g_overlay.end()
        ? nullptr : FindBestOverlay(it->second);
    // Exact-path and upstream filename-based resource candidates participate
    // in the same Mod Loader priority order; neither lookup may shadow a
    // higher-priority candidate merely because it was checked first.
    const OverlayEntry* streamed =
        FindStreamResourceOverlay(g_stream_resource_overlays, key);
    const OverlayEntry* named = FindNamedFileOverlay(g_named_file_overlays, key);
    const OverlayEntry* audio = FindAudioFileOverlay(g_audio_file_overlays, key);
    const OverlayEntry* stream_pak = FindStreamPakOverlay(g_stream_pak_overlays, key);
    const OverlayEntry* sfx_pak = FindSfxPakOverlay(g_sfx_pak_overlays, key);
    const OverlayEntry* selected = exact;
    if (streamed && (!selected || OverlayOutranks(*streamed, *selected)))
        selected = streamed;
    if (named && (!selected || OverlayOutranks(*named, *selected)))
        selected = named;
    if (stream_pak && (!selected || OverlayOutranks(*stream_pak, *selected)))
        selected = stream_pak;
    if (sfx_pak && (!selected || OverlayOutranks(*sfx_pak, *selected)))
        selected = sfx_pak;
    // Audio samples use std.dmaudio's longest-common-path-suffix matching;
    // this lookup is more specific than the generic exact-path fallback.
    if (audio) selected = audio;
    if (selected) mod_path = selected->full_path;
    ReleaseSRWLockShared(&g_overlay_lock);

    if (!mod_path.empty() && IsArchiveRelativePath(key))
        PinExplicitArchivePairPath(key, mod_path);

    return !mod_path.empty();
}

uint32_t __cdecl ResolveGamePathForBridge(
    const char* relative_path, char* output_path, uint32_t output_capacity) {
    if (!relative_path || !relative_path[0] || !output_path || output_capacity == 0)
        return 0;

    std::string selected_path;
    if (!FindOverlayPathA(relative_path, selected_path))
        return 0;

    const std::string extended_path = ExtendedLengthPathA(selected_path);
    if (extended_path.empty() || extended_path.size() >= output_capacity)
        return 0;

    std::memcpy(output_path, extended_path.c_str(), extended_path.size() + 1);
    return 1;
}

void* __cdecl HookBinkOpen(LPCSTR file_name, unsigned int flags) {
    const BinkOpenFn original = g_bink_open_original;
    if (!original) return nullptr;

    if (file_name) {
        std::string redirected_path;
        if (FindOverlayPathA(file_name, redirected_path))
            return original(redirected_path.c_str(), flags);
    }
    return original(file_name, flags);
}

DWORD WINAPI HookBassStreamCreateFile(
    BOOL memory, const void* file, ULONGLONG offset, ULONGLONG length, DWORD flags) {
    const BassStreamCreateFileFn original = g_bass_stream_create_file_original;
    if (!original) return 0;
    if (!memory && file) {
        std::string redirected_path;
        if (FindOverlayPathA(static_cast<LPCSTR>(file), redirected_path))
            return original(memory, redirected_path.c_str(), offset, length, flags);
    }
    return original(memory, file, offset, length, flags);
}

DWORD WINAPI HookBassMusicLoad(
    BOOL memory, const void* file, ULONGLONG offset,
    DWORD length, DWORD flags, DWORD frequency) {
    const BassMusicLoadFn original = g_bass_music_load_original;
    if (!original) return 0;
    if (!memory && file) {
        std::string redirected_path;
        if (FindOverlayPathA(static_cast<LPCSTR>(file), redirected_path))
            return original(memory, redirected_path.c_str(),
                offset, length, flags, frequency);
    }
    return original(memory, file, offset, length, flags, frequency);
}

DWORD WINAPI HookBassSampleLoad(
    BOOL memory, const void* file, ULONGLONG offset,
    DWORD length, DWORD max_samples, DWORD flags) {
    const BassSampleLoadFn original = g_bass_sample_load_original;
    if (!original) return 0;
    if (!memory && file) {
        std::string redirected_path;
        if (FindOverlayPathA(static_cast<LPCSTR>(file), redirected_path))
            return original(memory, redirected_path.c_str(),
                offset, length, max_samples, flags);
    }
    return original(memory, file, offset, length, max_samples, flags);
}

int __cdecl HookMpg123Open(void* mpg123_handle, const char* path) {
    const Mpg123OpenFn original = g_mpg123_open_original;
    if (!original) return -1;
    if (path) {
        std::string redirected_path;
        if (FindOverlayPathA(path, redirected_path))
            return original(mpg123_handle, redirected_path.c_str());
    }
    return original(mpg123_handle, path);
}

void RecordLoadedTxd(int txd_slot, const char* logical_path, const char* resolved_path) {
    if (!logical_path || !*logical_path) return;
    LoadedTxdEntry entry;
    entry.logical_path = logical_path;
    entry.resolved_path = resolved_path ? resolved_path : logical_path;
    AcquireSRWLockExclusive(&g_loaded_txd_lock);
    g_loaded_txd_slots[txd_slot] = std::move(entry);
    ReleaseSRWLockExclusive(&g_loaded_txd_lock);
}

bool MayAffectLoadedTxd(const std::string& key) {
    using modloader::vcs_x64::StreamResourceType;
    const StreamResourceType type =
        modloader::vcs_x64::ClassifyStreamResourcePath(key);
    if (type == StreamResourceType::TextureDictionary ||
        type == StreamResourceType::ImgArchive)
        return true;

    std::string directory_path;
    std::string image_path;
    std::string archive_id;
    return GetArchivePairInfo(
        key, directory_path, image_path, archive_id);
}

void CheckLoadedTxdOverlayChanges() {
    struct Snapshot {
        int txd_slot = -1;
        LoadedTxdEntry entry;
    };
    std::vector<Snapshot> entries;
    AcquireSRWLockShared(&g_loaded_txd_lock);
    entries.reserve(g_loaded_txd_slots.size());
    for (const auto& item : g_loaded_txd_slots) {
        if (!item.second.restart_log_sent)
            entries.push_back({item.first, item.second});
    }
    ReleaseSRWLockShared(&g_loaded_txd_lock);

    for (const Snapshot& snapshot : entries) {
        std::string current_path = snapshot.entry.logical_path;
        std::string redirected_path;
        if (FindOverlayPathA(snapshot.entry.logical_path.c_str(), redirected_path))
            current_path = std::move(redirected_path);
        if (_stricmp(current_path.c_str(), snapshot.entry.resolved_path.c_str()) == 0)
            continue;

        bool should_log = false;
        AcquireSRWLockExclusive(&g_loaded_txd_lock);
        const auto loaded = g_loaded_txd_slots.find(snapshot.txd_slot);
        if (loaded != g_loaded_txd_slots.end() &&
            !loaded->second.restart_log_sent &&
            _stricmp(loaded->second.resolved_path.c_str(),
                snapshot.entry.resolved_path.c_str()) == 0) {
            loaded->second.restart_log_sent = true;
            should_log = true;
        }
        ReleaseSRWLockExclusive(&g_loaded_txd_lock);
        if (should_log) {
            const std::string message =
                "std.vcsfs: TXD slot " + std::to_string(snapshot.txd_slot) +
                " (" + snapshot.entry.logical_path +
                ") is already loaded and its selected overlay changed; restart required until a verified VCS live-reload adapter is available.";
            LogVcsfs(message.c_str());
        }
    }
}

void MarkLoadedTxdContentChanged(
    const std::string& changed_key, const std::string& changed_full_path) {
    std::string changed_filename;
    if (!GetLooseStreamResourceName(changed_key, changed_filename)) return;
    const std::string normalized_changed_path =
        NormalizeAbsolutePathKey(changed_full_path);

    struct Snapshot {
        int txd_slot = -1;
        LoadedTxdEntry entry;
    };
    std::vector<Snapshot> entries;
    AcquireSRWLockShared(&g_loaded_txd_lock);
    entries.reserve(g_loaded_txd_slots.size());
    for (const auto& item : g_loaded_txd_slots)
        if (!item.second.restart_log_sent)
            entries.push_back({item.first, item.second});
    ReleaseSRWLockShared(&g_loaded_txd_lock);

    for (const Snapshot& snapshot : entries) {
        std::string loaded_filename;
        if (!GetLooseStreamResourceName(
                snapshot.entry.logical_path, loaded_filename) ||
            _stricmp(loaded_filename.c_str(), changed_filename.c_str()) != 0)
            continue;

        std::string current_path = snapshot.entry.logical_path;
        std::string redirected_path;
        if (FindOverlayPathA(snapshot.entry.logical_path.c_str(), redirected_path))
            current_path = std::move(redirected_path);
        if (NormalizeAbsolutePathKey(current_path) != normalized_changed_path)
            continue;

        bool should_log = false;
        AcquireSRWLockExclusive(&g_loaded_txd_lock);
        const auto loaded = g_loaded_txd_slots.find(snapshot.txd_slot);
        if (loaded != g_loaded_txd_slots.end() &&
            !loaded->second.restart_log_sent &&
            _stricmp(loaded->second.resolved_path.c_str(),
                snapshot.entry.resolved_path.c_str()) == 0) {
            loaded->second.restart_log_sent = true;
            should_log = true;
        }
        ReleaseSRWLockExclusive(&g_loaded_txd_lock);
        if (should_log) {
            const std::string message =
                "std.vcsfs: loaded TXD slot " + std::to_string(snapshot.txd_slot) +
                " (" + snapshot.entry.logical_path +
                ") was modified in place; restart required until a verified VCS live-reload adapter is available.";
            LogVcsfs(message.c_str());
        }
    }
}

bool __fastcall HookTxdLoadFromPath(int txd_slot, const char* path) {
    const PVOID trampoline = InterlockedCompareExchangePointer(
        &g_txd_load_from_path_trampoline, nullptr, nullptr);
    const TxdLoadFromPathFn original =
        reinterpret_cast<TxdLoadFromPathFn>(trampoline);
    if (!original) return false;

    std::string redirected_path;
    const char* selected_path = path;
    if (path && FindOverlayPathA(path, redirected_path))
        selected_path = redirected_path.c_str();

    const bool loaded = original(txd_slot, selected_path);
    if (loaded && path)
        RecordLoadedTxd(txd_slot, path, selected_path);
    return loaded;
}

bool CanRedirectRead(DWORD desired_access, DWORD creation_disposition) {
    if (creation_disposition != OPEN_EXISTING) return false;

    const DWORD write_access =
        GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED | DELETE | FILE_DELETE_CHILD |
        WRITE_DAC | WRITE_OWNER | FILE_WRITE_DATA | FILE_APPEND_DATA |
        FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES;
    return (desired_access & write_access) == 0;
}

bool IsVirtualOverlayFilePath(const std::string& relative_key) {
    // Cache-backed overlays are exposed under their original logical filename.
    // Keep FindFirstFile* consistent with CreateFile/attribute redirection so
    // callers never observe an internal vcsml_*.img/.dat cache basename.
    std::string data_target;
    return GetDataTargetForPath(relative_key, data_target) ||
        IsArchiveRelativePath(relative_key) ||
        IsDataRelativePath(relative_key) ||
        IsIdeRelativePath(relative_key) ||
        IsGxtOrFxtRelativePath(relative_key) ||
        IsExtendedDataMergeRelativePath(relative_key) ||
        IsCarcolsRelativePath(relative_key) ||
        IsHandlingRelativePath(relative_key) ||
        IsPedstatsRelativePath(relative_key) ||
        IsSurfaceRelativePath(relative_key) ||
        IsPedRelativePath(relative_key) ||
        IsPedgrpRelativePath(relative_key) ||
        IsWeaponRelativePath(relative_key) ||
        IsObjectRelativePath(relative_key) ||
        IsParticleRelativePath(relative_key);
}

HANDLE WINAPI HookFindFirstFileExA(
    LPCSTR file_name, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD additional_flags) {
    const auto original =
        reinterpret_cast<FindFirstFileExAFn>(g_find_first_file_ex_a_hook.original);
    if (!original) {
        return ::FindFirstFileExA(file_name, info_level, find_data,
                                  search_op, search_filter, additional_flags);
    }

    std::string relative_key;
    const bool virtual_file_path =
        ResolveGamePathA(file_name, relative_key) &&
        IsVirtualOverlayFilePath(relative_key);

    std::string mod_path;
    if (FindOverlayPathA(file_name, mod_path)) {
        HANDLE handle = original(ExtendedLengthPathA(mod_path).c_str(), info_level, find_data,
                                 search_op, search_filter, additional_flags);
        if (handle != INVALID_HANDLE_VALUE) {
            if (virtual_file_path && find_data) {
                auto* data = static_cast<LPWIN32_FIND_DATAA>(find_data);
                strncpy_s(data->cFileName, sizeof(data->cFileName),
                          BasenameA(file_name), _TRUNCATE);
                data->cAlternateFileName[0] = '\0';
            }
            return handle;
        }
    }

    return original(file_name, info_level, find_data,
                    search_op, search_filter, additional_flags);
}

DWORD WINAPI HookGetFileAttributesA(LPCSTR file_name) {
    const auto original =
        reinterpret_cast<GetFileAttributesAFn>(g_get_file_attributes_a_hook.original);
    if (!original) return ::GetFileAttributesA(file_name);

    std::string mod_path;
    if (FindOverlayPathA(file_name, mod_path)) {
        const DWORD attributes = original(ExtendedLengthPathA(mod_path).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) return attributes;
    }
    return original(file_name);
}

DWORD WINAPI HookGetFileAttributesW(LPCWSTR file_name) {
    const auto original =
        reinterpret_cast<GetFileAttributesWFn>(g_get_file_attributes_w_hook.original);
    if (!original) return ::GetFileAttributesW(file_name);

    std::string ansi_path;
    std::string mod_path_a;
    std::wstring mod_path_w;
    if (WideToAnsi(file_name, ansi_path) &&
        FindOverlayPathA(ansi_path.c_str(), mod_path_a) &&
        AnsiToWide(mod_path_a, mod_path_w)) {
        const DWORD attributes = original(ExtendedLengthPathW(mod_path_w).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) return attributes;
    }
    return original(file_name);
}

BOOL WINAPI HookGetFileAttributesExA(
    LPCSTR file_name, GET_FILEEX_INFO_LEVELS info_level, LPVOID information) {
    const auto original =
        reinterpret_cast<GetFileAttributesExAFn>(g_get_file_attributes_ex_a_hook.original);
    if (!original) return ::GetFileAttributesExA(file_name, info_level, information);

    std::string mod_path;
    if (FindOverlayPathA(file_name, mod_path) &&
        original(ExtendedLengthPathA(mod_path).c_str(), info_level, information))
        return TRUE;
    return original(file_name, info_level, information);
}

BOOL WINAPI HookGetFileAttributesExW(
    LPCWSTR file_name, GET_FILEEX_INFO_LEVELS info_level, LPVOID information) {
    const auto original =
        reinterpret_cast<GetFileAttributesExWFn>(g_get_file_attributes_ex_w_hook.original);
    if (!original) return ::GetFileAttributesExW(file_name, info_level, information);

    std::string ansi_path;
    std::string mod_path_a;
    std::wstring mod_path_w;
    if (WideToAnsi(file_name, ansi_path) &&
        FindOverlayPathA(ansi_path.c_str(), mod_path_a) &&
        AnsiToWide(mod_path_a, mod_path_w) &&
        original(ExtendedLengthPathW(mod_path_w).c_str(), info_level, information))
        return TRUE;
    return original(file_name, info_level, information);
}

HANDLE WINAPI HookCreateFileA(
    LPCSTR file_name, DWORD desired_access, DWORD share_mode,
    LPSECURITY_ATTRIBUTES security_attributes, DWORD creation_disposition,
    DWORD flags_and_attributes, HANDLE template_file) {
    const auto original = reinterpret_cast<CreateFileAFn>(g_create_file_a_hook.original);
    if (!original) {
        return ::CreateFileA(file_name, desired_access, share_mode, security_attributes,
                             creation_disposition, flags_and_attributes, template_file);
    }

    if (CanRedirectRead(desired_access, creation_disposition)) {
        std::string mod_path;
        if (FindOverlayPathA(file_name, mod_path)) {
            InterlockedIncrement(&g_diag_redirect_attempts);
            HANDLE handle = original(ExtendedLengthPathA(mod_path).c_str(), desired_access, share_mode,
                                     security_attributes, creation_disposition,
                                     flags_and_attributes, template_file);
            const DWORD error = handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
            LogRedirect("CreateFileA", file_name, mod_path,
                        handle != INVALID_HANDLE_VALUE, error);
            if (handle != INVALID_HANDLE_VALUE) {
                TrackRedirectedHandle(handle, mod_path);
                return handle;
            }
        }
    }

    return original(file_name, desired_access, share_mode, security_attributes,
                    creation_disposition, flags_and_attributes, template_file);
}

HANDLE WINAPI HookCreateFileW(
    LPCWSTR file_name, DWORD desired_access, DWORD share_mode,
    LPSECURITY_ATTRIBUTES security_attributes, DWORD creation_disposition,
    DWORD flags_and_attributes, HANDLE template_file) {
    const auto original = reinterpret_cast<CreateFileWFn>(g_create_file_w_hook.original);
    if (!original) {
        return ::CreateFileW(file_name, desired_access, share_mode, security_attributes,
                             creation_disposition, flags_and_attributes, template_file);
    }

    if (CanRedirectRead(desired_access, creation_disposition)) {
        std::string ansi_path;
        std::string mod_path_a;
        std::wstring mod_path_w;
        if (WideToAnsi(file_name, ansi_path) &&
            FindOverlayPathA(ansi_path.c_str(), mod_path_a) &&
            AnsiToWide(mod_path_a, mod_path_w)) {
            InterlockedIncrement(&g_diag_redirect_attempts);
            HANDLE handle = original(ExtendedLengthPathW(mod_path_w).c_str(), desired_access, share_mode,
                                     security_attributes, creation_disposition,
                                     flags_and_attributes, template_file);
            const DWORD error = handle == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
            LogRedirect("CreateFileW", ansi_path.c_str(), mod_path_a,
                        handle != INVALID_HANDLE_VALUE, error);
            if (handle != INVALID_HANDLE_VALUE) {
                TrackRedirectedHandle(handle, mod_path_a);
                return handle;
            }
        }
    }

    return original(file_name, desired_access, share_mode, security_attributes,
                    creation_disposition, flags_and_attributes, template_file);
}

HANDLE WINAPI HookFindFirstFileA(LPCSTR file_name, LPWIN32_FIND_DATAA find_data) {
    const auto original = reinterpret_cast<FindFirstFileAFn>(g_find_first_file_a_hook.original);
    if (!original) return ::FindFirstFileA(file_name, find_data);

    std::string relative_key;
    const bool virtual_file_path =
        ResolveGamePathA(file_name, relative_key) &&
        IsVirtualOverlayFilePath(relative_key);

    std::string mod_path;
    if (FindOverlayPathA(file_name, mod_path)) {
        HANDLE handle = original(ExtendedLengthPathA(mod_path).c_str(), find_data);
        if (handle != INVALID_HANDLE_VALUE) {
            if (virtual_file_path && find_data) {
                strncpy_s(find_data->cFileName, sizeof(find_data->cFileName),
                          BasenameA(file_name), _TRUNCATE);
                find_data->cAlternateFileName[0] = '\0';
            }
            return handle;
        }
    }
    return original(file_name, find_data);
}

HANDLE WINAPI HookFindFirstFileExW(
    LPCWSTR file_name, FINDEX_INFO_LEVELS info_level, LPVOID find_data,
    FINDEX_SEARCH_OPS search_op, LPVOID search_filter, DWORD additional_flags) {
    const auto original = reinterpret_cast<FindFirstFileExWFn>(g_find_first_file_ex_w_hook.original);
    if (!original) {
        return ::FindFirstFileExW(file_name, info_level, find_data,
                                  search_op, search_filter, additional_flags);
    }

    std::string ansi_path;
    std::string mod_path_a;
    std::wstring mod_path_w;
    const bool converted = WideToAnsi(file_name, ansi_path);
    std::string relative_key;
    const bool virtual_file_path =
        converted && ResolveGamePathA(ansi_path.c_str(), relative_key) &&
        IsVirtualOverlayFilePath(relative_key);

    if (converted && FindOverlayPathA(ansi_path.c_str(), mod_path_a) &&
        AnsiToWide(mod_path_a, mod_path_w)) {
        HANDLE handle = original(ExtendedLengthPathW(mod_path_w).c_str(), info_level, find_data,
                                 search_op, search_filter, additional_flags);
        if (handle != INVALID_HANDLE_VALUE) {
            if (virtual_file_path && find_data) {
                auto* data = static_cast<LPWIN32_FIND_DATAW>(find_data);
                wcsncpy_s(data->cFileName, MAX_PATH, BasenameW(file_name), _TRUNCATE);
                data->cAlternateFileName[0] = L'\0';
            }
            return handle;
        }
    }

    return original(file_name, info_level, find_data,
                    search_op, search_filter, additional_flags);
}

// std.vcsasi installs inline hooks into the entity constructor/destructor before
// std.vcsfs starts. The full engine profile validator intentionally checks those
// function prologues, so rerunning it here would reject the already-hooked image.
// File overlay only needs the executable identity and stable file-API IAT slots.
bool ValidateFileOverlayTarget(HMODULE module, TargetProfile& output) {
    output = TargetProfile{};
    if (!module || module != GetModuleHandleW(nullptr)) return false;

    auto* base = reinterpret_cast<std::uint8_t*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE ||
        dos->e_lfanew <= 0 || dos->e_lfanew > 0x100000)
        return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->FileHeader.TimeDateStamp != 0x6B2233C4u ||
        nt->OptionalHeader.SizeOfImage != 0x2609000u ||
        nt->OptionalHeader.AddressOfEntryPoint != 0x3AC78Bu)
        return false;

    const std::uint32_t image_size = nt->OptionalHeader.SizeOfImage;
    const std::uint32_t entry_rva = nt->OptionalHeader.AddressOfEntryPoint;
    if (!modloader::vcs_x64::detail::RvaRangeValid(entry_rva, 5, image_size))
        return false;
    const std::uint8_t expected_entry_jump[5] = {0xE9, 0x30, 0x11, 0x63, 0x00};
    if (std::memcmp(base + entry_rva, expected_entry_jump,
            sizeof(expected_entry_jump)) != 0)
        return false;

    TargetProfile candidate{};
    candidate.module = module;
    candidate.base = reinterpret_cast<std::uintptr_t>(base);
    candidate.image_size = image_size;

    struct ImportCheck {
        const char* name;
        std::uint32_t expected_rva;
        PVOID* TargetProfile::*member;
    };
    const ImportCheck imports[] = {
        {"CreateFileA", 0x2597358, &TargetProfile::create_file_a_iat},
        {"CreateFileW", 0x2597588, &TargetProfile::create_file_w_iat},
        {"FindFirstFileA", 0x25973A0, &TargetProfile::find_first_file_a_iat},
        {"FindFirstFileExW", 0x25973F0, &TargetProfile::find_first_file_ex_w_iat},
        {"ReadFile", 0x2597140, &TargetProfile::read_file_iat},
    };
    for (const ImportCheck& check : imports) {
        PVOID* slot = modloader::vcs_x64::detail::FindImportSlot(base, nt, "KERNEL32.dll", check.name);
        if (!slot || !*slot ||
            reinterpret_cast<std::uintptr_t>(slot) - candidate.base != check.expected_rva)
            return false;
        candidate.*(check.member) = slot;
    }

    // These imports are optional; populate only the slots the overlay can hook.
    candidate.get_file_attributes_a_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesA");
    candidate.get_file_attributes_w_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesW");
    candidate.get_file_attributes_ex_a_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesExA");
    candidate.get_file_attributes_ex_w_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "KERNEL32.dll", "GetFileAttributesExW");
    candidate.find_first_file_ex_a_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "KERNEL32.dll", "FindFirstFileExA");
    candidate.bink_open_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "binkw64.dll", "BinkOpen");
    if (!candidate.bink_open_iat)
        candidate.bink_open_iat =
            modloader::vcs_x64::detail::FindImportSlot(base, nt, "bink2w64.dll", "BinkOpen");
    if (candidate.bink_open_iat && !*candidate.bink_open_iat)
        candidate.bink_open_iat = nullptr;
    candidate.bass_stream_create_file_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "bass.dll", "BASS_StreamCreateFile");
    candidate.bass_music_load_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "bass.dll", "BASS_MusicLoad");
    candidate.bass_sample_load_iat =
        modloader::vcs_x64::detail::FindImportSlot(base, nt, "bass.dll", "BASS_SampleLoad");
    if (candidate.bass_stream_create_file_iat &&
        !*candidate.bass_stream_create_file_iat)
        candidate.bass_stream_create_file_iat = nullptr;
    if (candidate.bass_music_load_iat &&
        !*candidate.bass_music_load_iat)
        candidate.bass_music_load_iat = nullptr;
    if (candidate.bass_sample_load_iat &&
        !*candidate.bass_sample_load_iat)
        candidate.bass_sample_load_iat = nullptr;

    output = candidate;
    return true;
}

int OnStartup(modloader_plugin_t* data) {
    if (!data || !data->loader || !data->loader->gamepath) return 1;
    g_plugin = data;

    g_game_path = NormalizeGameRoot(data->loader->gamepath);
    if (g_game_path.empty()) return 1;

    AcquireSRWLockExclusive(&g_discovered_archive_lock);
    g_discovered_archive_specs.clear();
    ReleaseSRWLockExclusive(&g_discovered_archive_lock);
    DiscoverOnDiskArchivePairs();
    const std::string gta_vcs_data_path = g_game_path + "data\\gta_vcs.dat";
    const std::string gta_vc_data_path = g_game_path + "data\\gta_vc.dat";
    const std::string default_data_path = g_game_path + "data\\default.dat";
    if (IsRegularFileA(gta_vcs_data_path))
        DiscoverStockArchivesFromDataFile(gta_vcs_data_path);
    if (IsRegularFileA(gta_vc_data_path))
        DiscoverStockArchivesFromDataFile(gta_vc_data_path);
    if (IsRegularFileA(default_data_path))
        DiscoverStockArchivesFromDataFile(default_data_path);
    RefreshDirectorylessImageOverlayIndex();

    if (!ValidateFileOverlayTarget(GetModuleHandleW(nullptr), g_target)) {
        if (data->loader->Log)
            data->loader->Log("std.vcsfs: unsupported or unverified VCS executable; file overlay disabled.");
        return 1;
    }

    if (!InstallIatHook(g_target.create_file_a_iat,
                        reinterpret_cast<PVOID>(&HookCreateFileA), g_create_file_a_hook)) {
        if (data->loader->Log) data->loader->Log("std.vcsfs: failed to hook CreateFileA.");
        return 1;
    }
    if (!InstallIatHook(g_target.create_file_w_iat,
                        reinterpret_cast<PVOID>(&HookCreateFileW), g_create_file_w_hook)) {
        RemoveIatHook(g_create_file_a_hook);
        if (data->loader->Log) data->loader->Log("std.vcsfs: failed to hook CreateFileW.");
        return 1;
    }
    if (!InstallIatHook(g_target.find_first_file_a_iat,
                        reinterpret_cast<PVOID>(&HookFindFirstFileA), g_find_first_file_a_hook)) {
        RemoveIatHook(g_create_file_w_hook);
        RemoveIatHook(g_create_file_a_hook);
        if (data->loader->Log) data->loader->Log("std.vcsfs: failed to hook FindFirstFileA.");
        return 1;
    }
    if (!InstallIatHook(g_target.find_first_file_ex_w_iat,
                        reinterpret_cast<PVOID>(&HookFindFirstFileExW), g_find_first_file_ex_w_hook)) {
        RemoveIatHook(g_find_first_file_a_hook);
        RemoveIatHook(g_create_file_w_hook);
        RemoveIatHook(g_create_file_a_hook);
        if (data->loader->Log) data->loader->Log("std.vcsfs: failed to hook FindFirstFileExW.");
        return 1;
    }
    if (!InstallIatHook(g_target.read_file_iat,
                        reinterpret_cast<PVOID>(&HookReadFile), g_read_file_hook)) {
        RemoveIatHook(g_find_first_file_ex_w_hook);
        RemoveIatHook(g_find_first_file_a_hook);
        RemoveIatHook(g_create_file_w_hook);
        RemoveIatHook(g_create_file_a_hook);
        if (data->loader->Log) data->loader->Log("std.vcsfs: failed to hook ReadFile; runtime byte-read diagnostics unavailable.");
        return 1;
    }

    unsigned optional_hooks = 0;
    if (g_target.get_file_attributes_a_iat &&
        InstallIatHook(g_target.get_file_attributes_a_iat,
                       reinterpret_cast<PVOID>(&HookGetFileAttributesA),
                       g_get_file_attributes_a_hook)) {
        ++optional_hooks;
    } else if (g_target.get_file_attributes_a_iat) {
        LogVcsfs("std.vcsfs: optional GetFileAttributesA hook could not be installed.");
    }
    if (g_target.get_file_attributes_w_iat &&
        InstallIatHook(g_target.get_file_attributes_w_iat,
                       reinterpret_cast<PVOID>(&HookGetFileAttributesW),
                       g_get_file_attributes_w_hook)) {
        ++optional_hooks;
    } else if (g_target.get_file_attributes_w_iat) {
        LogVcsfs("std.vcsfs: optional GetFileAttributesW hook could not be installed.");
    }
    if (g_target.get_file_attributes_ex_a_iat &&
        InstallIatHook(g_target.get_file_attributes_ex_a_iat,
                       reinterpret_cast<PVOID>(&HookGetFileAttributesExA),
                       g_get_file_attributes_ex_a_hook)) {
        ++optional_hooks;
    } else if (g_target.get_file_attributes_ex_a_iat) {
        LogVcsfs("std.vcsfs: optional GetFileAttributesExA hook could not be installed.");
    }
    if (g_target.get_file_attributes_ex_w_iat &&
        InstallIatHook(g_target.get_file_attributes_ex_w_iat,
                       reinterpret_cast<PVOID>(&HookGetFileAttributesExW),
                       g_get_file_attributes_ex_w_hook)) {
        ++optional_hooks;
    } else if (g_target.get_file_attributes_ex_w_iat) {
        LogVcsfs("std.vcsfs: optional GetFileAttributesExW hook could not be installed.");
    }
    if (g_target.find_first_file_ex_a_iat &&
        InstallIatHook(g_target.find_first_file_ex_a_iat,
                       reinterpret_cast<PVOID>(&HookFindFirstFileExA),
                       g_find_first_file_ex_a_hook)) {
        ++optional_hooks;
    } else if (g_target.find_first_file_ex_a_iat) {
        LogVcsfs("std.vcsfs: optional FindFirstFileExA hook could not be installed.");
    }

    if (g_target.bink_open_iat) {
        g_bink_open_original = reinterpret_cast<BinkOpenFn>(*g_target.bink_open_iat);
        if (g_bink_open_original &&
            InstallIatHook(g_target.bink_open_iat,
                reinterpret_cast<PVOID>(&HookBinkOpen), g_bink_open_hook)) {
            ++optional_hooks;
            LogVcsfs("std.vcsfs: optional BinkOpen hook installed for Bink movie overlays.");
        } else {
            g_bink_open_original = nullptr;
            LogVcsfs("std.vcsfs: optional BinkOpen hook could not be installed.");
        }
    }

    if (g_target.bass_stream_create_file_iat) {
        g_bass_stream_create_file_original =
            reinterpret_cast<BassStreamCreateFileFn>(*g_target.bass_stream_create_file_iat);
        if (g_bass_stream_create_file_original &&
            InstallIatHook(g_target.bass_stream_create_file_iat,
                reinterpret_cast<PVOID>(&HookBassStreamCreateFile),
                g_bass_stream_create_file_hook)) {
            ++optional_hooks;
            LogVcsfs("std.vcsfs: optional BASS_StreamCreateFile hook installed.");
        } else {
            g_bass_stream_create_file_original = nullptr;
            LogVcsfs("std.vcsfs: optional BASS_StreamCreateFile hook could not be installed.");
        }
    }
    if (g_target.bass_music_load_iat) {
        g_bass_music_load_original =
            reinterpret_cast<BassMusicLoadFn>(*g_target.bass_music_load_iat);
        if (g_bass_music_load_original &&
            InstallIatHook(g_target.bass_music_load_iat,
                reinterpret_cast<PVOID>(&HookBassMusicLoad),
                g_bass_music_load_hook)) {
            ++optional_hooks;
            LogVcsfs("std.vcsfs: optional BASS_MusicLoad hook installed.");
        } else {
            g_bass_music_load_original = nullptr;
            LogVcsfs("std.vcsfs: optional BASS_MusicLoad hook could not be installed.");
        }
    }
    if (g_target.bass_sample_load_iat) {
        g_bass_sample_load_original =
            reinterpret_cast<BassSampleLoadFn>(*g_target.bass_sample_load_iat);
        if (g_bass_sample_load_original &&
            InstallIatHook(g_target.bass_sample_load_iat,
                reinterpret_cast<PVOID>(&HookBassSampleLoad),
                g_bass_sample_load_hook)) {
            ++optional_hooks;
            LogVcsfs("std.vcsfs: optional BASS_SampleLoad hook installed.");
        } else {
            g_bass_sample_load_original = nullptr;
            LogVcsfs("std.vcsfs: optional BASS_SampleLoad hook could not be installed.");
        }
    }

    if (g_target.mpg123_open_iat) {
        g_mpg123_open_original =
            reinterpret_cast<Mpg123OpenFn>(*g_target.mpg123_open_iat);
        if (g_mpg123_open_original &&
            InstallIatHook(g_target.mpg123_open_iat,
                reinterpret_cast<PVOID>(&HookMpg123Open), g_mpg123_open_hook)) {
            ++optional_hooks;
            LogVcsfs("std.vcsfs: optional mpg123_open hook installed for MP3 file overlays.");
        } else {
            g_mpg123_open_original = nullptr;
            LogVcsfs("std.vcsfs: optional mpg123_open hook could not be installed.");
        }
    } else {
        LogVcsfs("std.vcsfs: main executable has no direct mpg123_open import; MP3 path hook is unavailable.");
    }

    if (g_target.txd_load_from_path) {
        static const std::uint8_t expected_txd_load_from_path[] = {
            0x48, 0x89, 0x54, 0x24, 0x10,
            0x89, 0x4C, 0x24, 0x08,
            0x55, 0x57,
            0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00
        };
        if (modloader::vcs_x64::InstallInlineHook(
                reinterpret_cast<PVOID>(g_target.txd_load_from_path),
                reinterpret_cast<PVOID>(&HookTxdLoadFromPath),
                expected_txd_load_from_path,
                sizeof(expected_txd_load_from_path),
                g_txd_load_from_path_hook,
                sizeof(expected_txd_load_from_path),
                &::VirtualProtect,
                &g_txd_load_from_path_trampoline)) {
            LogVcsfs("std.vcsfs: VCS TXD path-loader hook installed; TXD requests now use the standard overlay priority lookup.");
        } else {
            LogVcsfs("std.vcsfs: VCS TXD path-loader hook could not be installed; Win32 path hooks remain active.");
        }
    } else {
        LogVcsfs("std.vcsfs: VCS TXD path-loader signature was not verified; Win32 path hooks remain active.");
    }

    if (!g_target.bink_open_iat)
        LogVcsfs("std.vcsfs: main executable has no direct BinkOpen import; Bink API path hook is unavailable.");
    if (!g_target.bass_stream_create_file_iat &&
        !g_target.bass_music_load_iat && !g_target.bass_sample_load_iat)
        LogVcsfs("std.vcsfs: main executable has no direct BASS file-loader imports; BASS API path hooks are unavailable.");

    g_started = true;
    if (data->loader->Log) {
        const std::string message =
            "std.vcsfs: VCS x64 loose-file, IMG V1/V2-to-V1, DAT, GXT/SCM, movie, FX, audio, track and SFX filename overlays initialized; " +
            std::to_string(5 + optional_hooks) +
            " game IAT hooks installed (including ReadFile verification and optional attributes).";
        data->loader->Log(message.c_str());
    }
    if (data->loader->CreateSharedData) {
        g_bridge_resolver_shared_data =
            data->loader->CreateSharedData(VCSML_VCSFS_RESOLVE_GAME_PATH_SHARED_DATA);
        if (g_bridge_resolver_shared_data) {
            g_bridge_resolver_shared_data->type = MODLOADER_SHDATA_FUNCTION;
            g_bridge_resolver_shared_data->f =
                reinterpret_cast<void*>(&ResolveGamePathForBridge);
            LogVcsfs("std.vcsfs: shared game-path resolver registered for x86 bridge file reads.");
        } else {
            LogVcsfs("std.vcsfs: shared game-path resolver registration failed; bridge will use game-root fallback.");
        }
    }
    return 0;
}

int OnShutdown(modloader_plugin_t* data) {
    {
        std::string summary = "std.vcsfs: runtime summary: loose_installed=" +
            std::to_string(g_diag_loose_installed) +
            " img_entries_installed=" + std::to_string(g_diag_img_entries_installed) +
            " whole_archive_pairs_installed=" + std::to_string(g_diag_archive_pairs_installed) +
            " dat_entries_installed=" + std::to_string(g_diag_dat_entries_installed) +
            " uninstalled=" + std::to_string(g_diag_uninstalled) +
            " redirect_attempts=" + std::to_string(g_diag_redirect_attempts) +
            " redirect_open_successes=" + std::to_string(g_diag_redirect_successes) +
            " redirect_open_failures=" + std::to_string(g_diag_redirect_failures) +
            " redirected_handles_read=" + std::to_string(g_diag_redirected_read_handles) +
            " redirected_read_calls=" + std::to_string(g_diag_redirect_read_calls) +
            " redirected_read_bytes=" + std::to_string(g_diag_redirect_read_bytes) +
            " detailed_redirect_logs=" + std::to_string(
                g_diag_redirect_log_budget < 128 ? g_diag_redirect_log_budget : 128);
        LogVcsfs(summary.c_str());
    }
    bool okay = true;
    if (g_txd_load_from_path_hook.installed ||
        g_txd_load_from_path_hook.cleanup_pending)
        okay = modloader::vcs_x64::RemoveInlineHook(
            g_txd_load_from_path_hook) && okay;
    if (!g_txd_load_from_path_hook.installed &&
        !g_txd_load_from_path_hook.cleanup_pending)
        InterlockedExchangePointer(&g_txd_load_from_path_trampoline, nullptr);
    if (g_mpg123_open_hook.installed)
        okay = RemoveIatHook(g_mpg123_open_hook) && okay;
    if (!g_mpg123_open_hook.installed)
        g_mpg123_open_original = nullptr;
    if (g_bass_sample_load_hook.installed)
        okay = RemoveIatHook(g_bass_sample_load_hook) && okay;
    if (!g_bass_sample_load_hook.installed)
        g_bass_sample_load_original = nullptr;
    if (g_bass_music_load_hook.installed)
        okay = RemoveIatHook(g_bass_music_load_hook) && okay;
    if (!g_bass_music_load_hook.installed)
        g_bass_music_load_original = nullptr;
    if (g_bass_stream_create_file_hook.installed)
        okay = RemoveIatHook(g_bass_stream_create_file_hook) && okay;
    if (!g_bass_stream_create_file_hook.installed)
        g_bass_stream_create_file_original = nullptr;
    if (g_bink_open_hook.installed)
        okay = RemoveIatHook(g_bink_open_hook) && okay;
    if (!g_bink_open_hook.installed)
        g_bink_open_original = nullptr;
    if (g_find_first_file_ex_a_hook.installed)
        okay = RemoveIatHook(g_find_first_file_ex_a_hook) && okay;
    if (g_get_file_attributes_ex_w_hook.installed)
        okay = RemoveIatHook(g_get_file_attributes_ex_w_hook) && okay;
    if (g_get_file_attributes_ex_a_hook.installed)
        okay = RemoveIatHook(g_get_file_attributes_ex_a_hook) && okay;
    if (g_get_file_attributes_w_hook.installed)
        okay = RemoveIatHook(g_get_file_attributes_w_hook) && okay;
    if (g_get_file_attributes_a_hook.installed)
        okay = RemoveIatHook(g_get_file_attributes_a_hook) && okay;
    if (g_read_file_hook.installed) okay = RemoveIatHook(g_read_file_hook) && okay;
    if (g_find_first_file_ex_w_hook.installed) okay = RemoveIatHook(g_find_first_file_ex_w_hook) && okay;
    if (g_find_first_file_a_hook.installed) okay = RemoveIatHook(g_find_first_file_a_hook) && okay;
    if (g_create_file_w_hook.installed) okay = RemoveIatHook(g_create_file_w_hook) && okay;
    if (g_create_file_a_hook.installed) okay = RemoveIatHook(g_create_file_a_hook) && okay;

    AcquireSRWLockExclusive(&g_redirected_handles_lock);
    g_redirected_handles.clear();
    ReleaseSRWLockExclusive(&g_redirected_handles_lock);

    AcquireSRWLockExclusive(&g_overlay_lock);
    g_overlay.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_named_file_overlays.clear();
    g_audio_file_overlays.clear();
    g_stream_pak_overlays.clear();
    g_sfx_pak_overlays.clear();
    g_directoryless_img_overlays.clear();
    g_directoryless_img_file_targets.clear();
    ReleaseSRWLockExclusive(&g_overlay_lock);

    AcquireSRWLockExclusive(&g_archive_lock);
    g_archive_overlays.clear();
    g_archive_states.clear();
    g_directoryless_img_pinned_paths.clear();
    ReleaseSRWLockExclusive(&g_archive_lock);

    AcquireSRWLockExclusive(&g_readme_lock);
    g_readme_overlays.clear();
    ReleaseSRWLockExclusive(&g_readme_lock);

    AcquireSRWLockExclusive(&g_data_lock);
    g_data_overlays.clear();
    g_data_states.clear();
    ReleaseSRWLockExclusive(&g_data_lock);

    if (g_bridge_resolver_shared_data && data && data->loader &&
        data->loader->DeleteSharedData) {
        data->loader->DeleteSharedData(g_bridge_resolver_shared_data);
    }
    g_bridge_resolver_shared_data = nullptr;
    g_started = false;
    g_plugin = nullptr;
    if (!okay && data && data->loader && data->loader->Log)
        data->loader->Log("std.vcsfs: one or more IAT hooks could not be restored.");
    return okay ? 0 : 1;
}

bool IsUnsupportedBinaryOrScriptPath(const std::string& key) {
    const std::size_t slash = key.find_last_of('\\');
    const std::size_t dot = key.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return false;

    const std::string extension = key.substr(dot + 1);
    return _stricmp(extension.c_str(), "asi") == 0 ||
           _stricmp(extension.c_str(), "dll") == 0 ||
           _stricmp(extension.c_str(), "cleo") == 0 ||
           _stricmp(extension.c_str(), "exe") == 0 ||
           _stricmp(extension.c_str(), "cs") == 0 ||
           _stricmp(extension.c_str(), "cs3") == 0 ||
           _stricmp(extension.c_str(), "cs4") == 0 ||
           _stricmp(extension.c_str(), "cs5") == 0 ||
           _stricmp(extension.c_str(), "cm") == 0;
}

int GetBehaviour(modloader_plugin_t*, modloader_file_t* file) {
    if (!g_started || !file || !file->buffer ||
        (file->flags & MODLOADER_FF_IS_DIRECTORY)) return MODLOADER_BEHAVIOUR_NO;

    std::string key;
    if (!GetRelativeKeyFromFile(file, key) || IsUnsupportedBinaryOrScriptPath(key))
        return MODLOADER_BEHAVIOUR_NO;

    std::string data_target;
    if (GetDataTargetForPath(key, data_target)) {
        const std::uint64_t mod_id = file->parent ? file->parent->id : 0;
        file->behaviour = HashPath(
            "data\\merge\\" + data_target + "\\" +
            std::to_string(mod_id) + "\\" + key);
        return MODLOADER_BEHAVIOUR_YES;
    }

    std::string archive_id;
    std::string archive_filename;
    if (GetStreamArchiveForPath(key, archive_id, archive_filename)) {
        file->behaviour = HashPath("img\\" + archive_id + "\\" + archive_filename);
    } else {
        file->behaviour = HashPath(key);
    }
    return MODLOADER_BEHAVIOUR_YES;
}

void MarkCustomArchiveDataDirty(const std::string& archive_id) {
    if (IsStockArchiveId(archive_id)) return;

    AcquireSRWLockExclusive(&g_data_lock);
    DataState& state = g_data_states["gta_vcs"];
    state.dirty = true;
    if (state.used && state.ready) {
        if (!state.restart_log_sent) {
            LogVcsfs("std.vcsfs: custom IMG archive pair changed after gta_vcs.dat was opened; restart the game to apply it.");
            state.restart_log_sent = true;
        }
    } else {
        state.ready = false;
    }
    ReleaseSRWLockExclusive(&g_data_lock);
}

void MarkStreamResourceDataDirty() {
    AcquireSRWLockExclusive(&g_data_lock);
    DataState& state = g_data_states["gta_vcs"];
    state.dirty = true;
    if (state.used && state.ready) {
        if (!state.restart_log_sent) {
            LogVcsfs("std.vcsfs: streamed resources changed after gta_vcs.dat was opened; restart the game to apply them.");
            state.restart_log_sent = true;
        }
    } else {
        state.ready = false;
    }
    ReleaseSRWLockExclusive(&g_data_lock);
}

int InstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    std::string key;
    std::string full_path;
    if (!GetRelativeKeyFromFile(file, key) || !BuildModFilePath(file, full_path))
        return 1;

    OverlayEntry entry;
    entry.full_path = std::move(full_path);
    entry.mod_name = GetModNameFromFile(file);
    entry.mod_id = file->parent ? file->parent->id : 0;
    entry.priority = GetEffectiveModPriority(
        entry.mod_name, file->parent ? file->parent->priority : 50);

    if (IsReadmeTextPath(key)) {
        ReadmeOverlay readme;
        const std::string readme_key = NormalizeAbsolutePathKey(entry.full_path);
        const bool parsed = ParseReadmeOverlay(entry.full_path, entry, readme);
        bool dat_changed = false;
        bool ide_changed = false;
        bool carcols_changed = false;
        bool handling_changed = false;
        bool weapon_changed = false;
        AcquireSRWLockExclusive(&g_readme_lock);
        const auto existing = g_readme_overlays.find(readme_key);
        if (existing != g_readme_overlays.end()) {
            dat_changed = !existing->second.dat_directives.empty();
            ide_changed = !existing->second.ide_text.empty();
            carcols_changed = !existing->second.carcols_text.empty();
            handling_changed = !existing->second.handling_text.empty();
            weapon_changed = !existing->second.weapon_text.empty();
        }
        if (parsed) {
            dat_changed = dat_changed || !readme.dat_directives.empty();
            ide_changed = ide_changed || !readme.ide_text.empty();
            carcols_changed = carcols_changed || !readme.carcols_text.empty();
            handling_changed = handling_changed || !readme.handling_text.empty();
            weapon_changed = weapon_changed || !readme.weapon_text.empty();
            g_readme_overlays[readme_key] = std::move(readme);
        } else if (existing != g_readme_overlays.end()) {
            g_readme_overlays.erase(existing);
        }
        ReleaseSRWLockExclusive(&g_readme_lock);
        if (dat_changed) MarkReadmeDataDirty();
        if (ide_changed) InvalidateIdeCachePaths();
        if (carcols_changed) InvalidateCarcolsCachePaths();
        if (handling_changed) InvalidateHandlingCachePaths();
        if (weapon_changed) InvalidateWeaponCachePaths();
        return 0;
    }

    std::string data_target;
    if (GetDataTargetForPath(key, data_target)) {
        AcquireSRWLockExclusive(&g_data_lock);
        const std::string overlay_key = key + "#" + std::to_string(entry.mod_id);
        g_data_overlays[data_target][overlay_key] = entry;
        DataState& state = g_data_states[data_target];
        state.dirty = true;
        if (state.used && state.ready) {
            if (!state.restart_log_sent) {
                LogVcsfs("std.vcsfs: gta.dat/default.dat overlay changed after data file open; restart the game to apply it.");
                state.restart_log_sent = true;
            }
        } else {
            state.ready = false;
        }
        ReleaseSRWLockExclusive(&g_data_lock);
        InterlockedIncrement(&g_diag_dat_entries_installed);
        return 0;
    }

    const std::vector<std::string> directoryless_targets =
        GetDirectorylessArchiveTargetsForModPath(key);
    if (!directoryless_targets.empty() && !HasSiblingDirectoryFile(entry.full_path)) {
        AcquireSRWLockExclusive(&g_overlay_lock);
        AddOverlayCandidate(g_overlay, key, entry);
        for (const std::string& target : directoryless_targets)
            AddOverlayCandidate(g_directoryless_img_overlays, target, entry);
        g_directoryless_img_file_targets[NormalizeAbsolutePathKey(entry.full_path)] =
            directoryless_targets;
        ReleaseSRWLockExclusive(&g_overlay_lock);
        for (const std::string& target : directoryless_targets)
            MarkDirectorylessArchiveTargetDirty(target);
        if (IsIdeRelativePath(key)) InvalidateIdeCachePaths();
        if (IsCarcolsRelativePath(key)) InvalidateCarcolsCachePaths();
        InterlockedIncrement(&g_diag_loose_installed);
        return 0;
    }

    std::string archive_id;
    std::string archive_filename;
    if (GetStreamArchiveForPath(key, archive_id, archive_filename)) {
        AcquireSRWLockExclusive(&g_overlay_lock);
        AddOverlayCandidate(g_overlay, key, entry);
        ReleaseSRWLockExclusive(&g_overlay_lock);

        AcquireSRWLockExclusive(&g_archive_lock);
        AddOverlayCandidate(g_archive_overlays[archive_id], archive_filename, entry);
        ArchiveState& state = g_archive_states[archive_id];
        state.dirty = true;
        if (state.used) {
            if (!state.restart_log_sent) {
                LogVcsfs("std.vcsfs: IMG V1 overlay changed after archive open; restart the game to apply it.");
                state.restart_log_sent = true;
            }
        } else {
            state.ready = false;
        }
        ReleaseSRWLockExclusive(&g_archive_lock);
        AcquireSRWLockExclusive(&g_overlay_lock);
        std::string streamed_filename;
        if (GetLooseStreamResourceName(key, streamed_filename)) {
            AddStreamResourceCandidate(g_stream_resource_overlays, streamed_filename, entry);
            RemoveStreamResourceCandidate(
                g_loose_stream_resource_overlays, streamed_filename, entry.full_path);
        }
        ReleaseSRWLockExclusive(&g_overlay_lock);
        if (GetLooseStreamResourceName(key, streamed_filename) &&
            ClassifyStreamResourcePath(key) != StreamResourceType::PedAnimation)
            MarkStreamResourceDataDirty();
        InterlockedIncrement(&g_diag_img_entries_installed);
    } else if (IsArchiveRelativePath(key)) {
        std::string directory_relative;
        std::string image_relative;
        std::string pair_archive_id;
        if (!GetArchivePairInfo(
                key, directory_relative, image_relative, pair_archive_id)) return 1;

        const std::size_t dot = key.find_last_of('.');
        const bool is_directory_file = dot != std::string::npos &&
            _stricmp(key.c_str() + dot + 1, "dir") == 0;
        const std::string target_key = is_directory_file
            ? directory_relative : image_relative;

        AcquireSRWLockExclusive(&g_overlay_lock);
        AddOverlayCandidate(g_overlay, target_key, entry);
        ReleaseSRWLockExclusive(&g_overlay_lock);

        {
            AcquireSRWLockExclusive(&g_archive_lock);
            ArchiveState& state = g_archive_states[pair_archive_id];
            state.dirty = true;
            if (state.used) {
                if (!state.restart_log_sent) {
                    LogVcsfs("std.vcsfs: whole IMG archive pair changed after archive open; restart the game to apply it.");
                    state.restart_log_sent = true;
                }
            } else {
                state.ready = false;
            }
            ReleaseSRWLockExclusive(&g_archive_lock);
            InterlockedIncrement(&g_diag_archive_pairs_installed);
        }
        MarkCustomArchiveDataDirty(pair_archive_id);
    } else {
        AcquireSRWLockExclusive(&g_overlay_lock);
        AddOverlayCandidate(g_overlay, key, entry);
        AddNamedFileCandidate(g_named_file_overlays, key, entry);
        AddAudioFileCandidate(g_audio_file_overlays, key, entry);
        AddStreamPakCandidate(g_stream_pak_overlays, key, entry);
        AddSfxPakCandidate(g_sfx_pak_overlays, key, entry);
        std::string streamed_filename;
        if (GetLooseStreamResourceName(key, streamed_filename)) {
            AddStreamResourceCandidate(g_stream_resource_overlays, streamed_filename, entry);
            if (ClassifyStreamResourcePath(key) != StreamResourceType::PedAnimation)
                AddStreamResourceCandidate(
                    g_loose_stream_resource_overlays, streamed_filename, entry);
        }
        ReleaseSRWLockExclusive(&g_overlay_lock);
        if (GetLooseStreamResourceName(key, streamed_filename) &&
            ClassifyStreamResourcePath(key) != StreamResourceType::PedAnimation)
            MarkStreamResourceDataDirty();
        InterlockedIncrement(&g_diag_loose_installed);
    }
    if (IsIdeRelativePath(key)) InvalidateIdeCachePaths();
    if (IsCarcolsRelativePath(key)) InvalidateCarcolsCachePaths();
    if (IsHandlingRelativePath(key)) InvalidateHandlingCachePaths();
    if (IsWeaponRelativePath(key)) InvalidateWeaponCachePaths();
    if (IsObjectRelativePath(key)) InvalidateObjectCachePaths();
    if (IsParticleRelativePath(key)) InvalidateParticleCachePaths();
    if (IsPedstatsRelativePath(key)) InvalidatePedstatsCachePaths();
    if (IsSurfaceRelativePath(key)) InvalidateSurfaceCachePaths();
    if (IsPedRelativePath(key)) InvalidatePedCachePaths();
    if (IsPedgrpRelativePath(key)) InvalidatePedgrpCachePaths();
    if (IsGxtOrFxtRelativePath(key)) InvalidateGxtCachePaths();
    if (IsExtendedDataMergeRelativePath(key)) InvalidateExtendedDataCachePaths();
    if (MayAffectLoadedTxd(key)) CheckLoadedTxdOverlayChanges();
    return 0;
}

int ReinstallFile(modloader_plugin_t* data, const modloader_file_t* file) {
    const int result = InstallFile(data, file);
    if (result == 0) {
        std::string key;
        std::string full_path;
        // ReinstallFile can be called for every changed mod file. Keep the
        // loaded-TXD comparison limited to TXD resources and IMG pairs so
        // large AutoRefresh batches do not scan every loaded TXD for DFF,
        // COL, audio, DAT and unrelated files.
        if (GetRelativeKeyFromFile(file, key) &&
            MayAffectLoadedTxd(key) &&
            BuildModFilePath(file, full_path))
            MarkLoadedTxdContentChanged(key, full_path);
    }
    return result;
}

int UninstallFile(modloader_plugin_t*, const modloader_file_t* file) {
    std::string key;
    std::string full_path;
    if (!GetRelativeKeyFromFile(file, key) || !BuildModFilePath(file, full_path)) return 1;

    if (IsReadmeTextPath(key)) {
        ReadmeOverlay removed_readme;
        if (RemoveReadmeOverlay(full_path, &removed_readme)) {
            if (!removed_readme.dat_directives.empty()) MarkReadmeDataDirty();
            if (!removed_readme.ide_text.empty()) InvalidateIdeCachePaths();
            if (!removed_readme.carcols_text.empty()) InvalidateCarcolsCachePaths();
            if (!removed_readme.handling_text.empty()) InvalidateHandlingCachePaths();
            if (!removed_readme.weapon_text.empty()) InvalidateWeaponCachePaths();
        }
        InterlockedIncrement(&g_diag_uninstalled);
        return 0;
    }

    InterlockedIncrement(&g_diag_uninstalled);
    const std::uint64_t mod_id = file->parent ? file->parent->id : 0;
    std::string data_target;
    if (GetDataTargetForPath(key, data_target)) {
        AcquireSRWLockExclusive(&g_data_lock);
        const auto data = g_data_overlays.find(data_target);
        if (data != g_data_overlays.end()) {
            const std::string overlay_key = key + "#" + std::to_string(mod_id);
            const auto item = data->second.find(overlay_key);
            if (item != data->second.end() && item->second.mod_id == mod_id) {
                data->second.erase(item);
                DataState& state = g_data_states[data_target];
                state.dirty = true;
                if (state.used && state.ready) {
                    if (!state.restart_log_sent) {
                        LogVcsfs("std.vcsfs: gta.dat/default.dat overlay changed after data file open; restart the game to apply it.");
                        state.restart_log_sent = true;
                    }
                } else {
                    state.ready = false;
                }
            }
        }
        ReleaseSRWLockExclusive(&g_data_lock);
        return 0;
    }

    const std::string normalized_full_path = NormalizeAbsolutePathKey(full_path);
    std::vector<std::string> directoryless_targets;
    AcquireSRWLockExclusive(&g_overlay_lock);
    const auto directoryless_file = g_directoryless_img_file_targets.find(normalized_full_path);
    if (directoryless_file != g_directoryless_img_file_targets.end()) {
        directoryless_targets = directoryless_file->second;
        for (const std::string& target : directoryless_targets)
            RemoveOverlayCandidate(g_directoryless_img_overlays, target, mod_id);
        RemoveOverlayCandidate(g_overlay, key, mod_id);
        g_directoryless_img_file_targets.erase(directoryless_file);
    }
    ReleaseSRWLockExclusive(&g_overlay_lock);
    if (!directoryless_targets.empty()) {
        for (const std::string& target : directoryless_targets)
            MarkDirectorylessArchiveTargetDirty(target);
        if (IsIdeRelativePath(key)) InvalidateIdeCachePaths();
        if (IsCarcolsRelativePath(key)) InvalidateCarcolsCachePaths();
        return 0;
    }

    std::string archive_id;
    std::string archive_filename;
    if (GetStreamArchiveForPath(key, archive_id, archive_filename)) {
        AcquireSRWLockExclusive(&g_archive_lock);
        const auto archive = g_archive_overlays.find(archive_id);
        if (archive != g_archive_overlays.end()) {
            RemoveOverlayCandidate(archive->second, archive_filename, mod_id);
            {
                ArchiveState& state = g_archive_states[archive_id];
                state.dirty = true;
                if (state.used) {
                    if (!state.restart_log_sent) {
                        LogVcsfs("std.vcsfs: IMG V1 overlay changed after archive open; restart the game to apply it.");
                        state.restart_log_sent = true;
                    }
                } else {
                    state.ready = false;
                }
            }
        }
        ReleaseSRWLockExclusive(&g_archive_lock);

        AcquireSRWLockExclusive(&g_overlay_lock);
        RemoveOverlayCandidate(g_overlay, key, mod_id);
        std::string streamed_filename;
        if (GetLooseStreamResourceName(key, streamed_filename)) {
            RemoveStreamResourceCandidate(g_stream_resource_overlays, streamed_filename, full_path);
            RemoveStreamResourceCandidate(
                g_loose_stream_resource_overlays, streamed_filename, full_path);
        }
        ReleaseSRWLockExclusive(&g_overlay_lock);
        if (GetLooseStreamResourceName(key, streamed_filename) &&
            ClassifyStreamResourcePath(key) != StreamResourceType::PedAnimation)
            MarkStreamResourceDataDirty();
    } else if (IsArchiveRelativePath(key)) {
        std::string directory_relative;
        std::string image_relative;
        std::string pair_archive_id;
        if (!GetArchivePairInfo(
                key, directory_relative, image_relative, pair_archive_id)) return 1;

        const std::size_t dot = key.find_last_of('.');
        const bool is_directory_file = dot != std::string::npos &&
            _stricmp(key.c_str() + dot + 1, "dir") == 0;
        const std::string target_key = is_directory_file
            ? directory_relative : image_relative;

        AcquireSRWLockExclusive(&g_overlay_lock);
        RemoveOverlayCandidate(g_overlay, target_key, mod_id);
        ReleaseSRWLockExclusive(&g_overlay_lock);

        { 
            AcquireSRWLockExclusive(&g_archive_lock);
            ArchiveState& state = g_archive_states[pair_archive_id];
            state.dirty = true;
            if (state.used) {
                if (!state.restart_log_sent) {
                    LogVcsfs("std.vcsfs: whole IMG archive pair changed after archive open; restart the game to apply it.");
                    state.restart_log_sent = true;
                }
            } else {
                state.ready = false;
            }
            ReleaseSRWLockExclusive(&g_archive_lock);
        }
        MarkCustomArchiveDataDirty(pair_archive_id);
    } else {
        AcquireSRWLockExclusive(&g_overlay_lock);
        RemoveOverlayCandidate(g_overlay, key, mod_id);
        RemoveNamedFileCandidate(g_named_file_overlays, key, mod_id);
        RemoveAudioFileCandidate(g_audio_file_overlays, key, mod_id, full_path);
        RemoveStreamPakCandidate(g_stream_pak_overlays, key, mod_id);
        RemoveSfxPakCandidate(g_sfx_pak_overlays, key, mod_id);
        std::string streamed_filename;
        if (GetLooseStreamResourceName(key, streamed_filename)) {
            RemoveStreamResourceCandidate(g_stream_resource_overlays, streamed_filename, full_path);
            if (ClassifyStreamResourcePath(key) != StreamResourceType::PedAnimation)
                RemoveStreamResourceCandidate(
                    g_loose_stream_resource_overlays, streamed_filename, full_path);
        }
        ReleaseSRWLockExclusive(&g_overlay_lock);
        if (GetLooseStreamResourceName(key, streamed_filename) &&
            ClassifyStreamResourcePath(key) != StreamResourceType::PedAnimation)
            MarkStreamResourceDataDirty();
    }
    if (IsIdeRelativePath(key)) InvalidateIdeCachePaths();
    if (IsCarcolsRelativePath(key)) InvalidateCarcolsCachePaths();
    if (IsHandlingRelativePath(key)) InvalidateHandlingCachePaths();
    if (IsWeaponRelativePath(key)) InvalidateWeaponCachePaths();
    if (IsObjectRelativePath(key)) InvalidateObjectCachePaths();
    if (IsParticleRelativePath(key)) InvalidateParticleCachePaths();
    if (IsPedstatsRelativePath(key)) InvalidatePedstatsCachePaths();
    if (IsSurfaceRelativePath(key)) InvalidateSurfaceCachePaths();
    if (IsPedRelativePath(key)) InvalidatePedCachePaths();
    if (IsPedgrpRelativePath(key)) InvalidatePedgrpCachePaths();
    if (IsGxtOrFxtRelativePath(key)) InvalidateGxtCachePaths();
    if (IsExtendedDataMergeRelativePath(key)) InvalidateExtendedDataCachePaths();
    if (MayAffectLoadedTxd(key)) CheckLoadedTxdOverlayChanges();
    return 0;
}

void DiscoverModArchivePairsFromOverlay() {
    std::vector<std::string> directory_paths;
    AcquireSRWLockShared(&g_overlay_lock);
    directory_paths.reserve(g_overlay.size());
    for (const auto& item : g_overlay) {
        const std::size_t dot = item.first.find_last_of('.');
        if (dot != std::string::npos &&
            _stricmp(item.first.c_str() + dot + 1, "dir") == 0)
            directory_paths.push_back(item.first);
    }
    ReleaseSRWLockShared(&g_overlay_lock);

    std::vector<ArchiveSpec> discovered;
    for (const std::string& directory_key : directory_paths) {
        std::string directory_relative;
        std::string image_relative;
        std::string archive_id;
        if (!GetArchivePairInfo(
                directory_key, directory_relative, image_relative, archive_id) ||
            _stricmp(directory_relative.c_str(), directory_key.c_str()) != 0 ||
            IsStockArchiveId(archive_id)) continue;

        bool complete_pair = false;
        AcquireSRWLockShared(&g_overlay_lock);
        const auto directory = g_overlay.find(directory_relative);
        const auto image = g_overlay.find(image_relative);
        const OverlayEntry* selected_directory = nullptr;
        const OverlayEntry* selected_image = nullptr;
        complete_pair = FindMatchingArchivePair(
            directory == g_overlay.end() ? nullptr : &directory->second,
            image == g_overlay.end() ? nullptr : &image->second,
            selected_directory, selected_image);
        ReleaseSRWLockShared(&g_overlay_lock);
        if (!complete_pair) continue;

        ArchiveSpec spec;
        spec.id = "custom_" + std::to_string(HashPath(image_relative));
        spec.directory_relative = directory_relative;
        spec.image_relative = image_relative;
        spec.source_data_file = "@modoverlay";
        spec.stock = false;
        spec.directoryless = false;

        const bool duplicate = std::any_of(
            discovered.begin(), discovered.end(),
            [&spec](const ArchiveSpec& current) {
                return _stricmp(
                    current.image_relative.c_str(), spec.image_relative.c_str()) == 0;
            });
        if (!duplicate) discovered.push_back(std::move(spec));
    }

    AcquireSRWLockExclusive(&g_discovered_archive_lock);
    g_discovered_archive_specs.erase(
        std::remove_if(g_discovered_archive_specs.begin(), g_discovered_archive_specs.end(),
            [](const ArchiveSpec& spec) {
                return spec.source_data_file == "@modoverlay";
            }),
        g_discovered_archive_specs.end());
    g_discovered_archive_specs.insert(
        g_discovered_archive_specs.end(), discovered.begin(), discovered.end());
    ReleaseSRWLockExclusive(&g_discovered_archive_lock);

    // A newly installed or removed .DIR/.IMG pair changes whether files inside
    // a matching directory-less archive folder are loose resources or archive
    // entries. Rebuild that index before reclassifying the installed files.
    RefreshDirectorylessImageOverlayIndex();
}

void ReclassifyInstalledStreamResources() {
    struct PendingResource {
        std::string key;
        std::string filename;
        std::string archive_id;
        bool in_archive = false;
        OverlayEntry entry;
    };
    std::vector<PendingResource> pending;

    AcquireSRWLockShared(&g_overlay_lock);
    for (const auto& item : g_overlay) {
        std::string filename;
        if (!GetLooseStreamResourceName(item.first, filename) ||
            ClassifyStreamResourcePath(item.first) == StreamResourceType::PedAnimation)
            continue;

        for (const auto& candidate : item.second) {
            const OverlayEntry& entry = candidate.second;
            if (g_directoryless_img_file_targets.find(
                    NormalizeAbsolutePathKey(entry.full_path)) !=
                g_directoryless_img_file_targets.end()) continue;

            PendingResource resource;
            resource.key = item.first;
            resource.filename = filename;
            resource.entry = entry;
            std::string archive_filename;
            resource.in_archive = GetStreamArchiveForPath(
                item.first, resource.archive_id, archive_filename);
            if (resource.in_archive) resource.filename = archive_filename;
            pending.push_back(std::move(resource));
        }
    }
    ReleaseSRWLockShared(&g_overlay_lock);
    if (pending.empty()) return;

    std::vector<std::string> restart_messages;
    auto mark_archive_dirty = [&](const std::string& archive_id) {
        ArchiveState& state = g_archive_states[archive_id];
        state.dirty = true;
        if (state.used) {
            if (!state.restart_log_sent) {
                restart_messages.push_back(archive_id);
                state.restart_log_sent = true;
            }
        } else {
            state.ready = false;
        }
    };

    AcquireSRWLockExclusive(&g_archive_lock);
    for (const PendingResource& resource : pending) {
        // Remove stale registrations from any previous archive classification.
        // This is required when a custom IMG pair is uninstalled or replaced.
        for (auto archive_it = g_archive_overlays.begin();
             archive_it != g_archive_overlays.end();) {
            if (resource.in_archive && archive_it->first == resource.archive_id) {
                ++archive_it;
                continue;
            }

            auto resource_it = archive_it->second.find(resource.filename);
            if (resource_it != archive_it->second.end()) {
                const auto candidate = resource_it->second.find(resource.entry.mod_id);
                if (candidate != resource_it->second.end() &&
                    candidate->second.full_path == resource.entry.full_path) {
                    resource_it->second.erase(candidate);
                    if (resource_it->second.empty())
                        archive_it->second.erase(resource_it);
                    mark_archive_dirty(archive_it->first);
                }
            }

            if (archive_it->second.empty())
                archive_it = g_archive_overlays.erase(archive_it);
            else
                ++archive_it;
        }

        if (resource.in_archive) {
            OverlayCandidates& candidates =
                g_archive_overlays[resource.archive_id][resource.filename];
            const auto existing = candidates.find(resource.entry.mod_id);
            const bool unchanged = existing != candidates.end() &&
                existing->second.full_path == resource.entry.full_path &&
                existing->second.priority == resource.entry.priority &&
                existing->second.mod_name == resource.entry.mod_name;
            if (!unchanged) {
                AddOverlayCandidate(
                    g_archive_overlays[resource.archive_id],
                    resource.filename, resource.entry);
                mark_archive_dirty(resource.archive_id);
            }
        }
    }
    ReleaseSRWLockExclusive(&g_archive_lock);

    AcquireSRWLockExclusive(&g_overlay_lock);
    for (const PendingResource& resource : pending) {
        const std::string normalized_name =
            NormalizeStreamResourceName(resource.filename);
        auto has_candidate = [&](const StreamResourceOverlayMap& map) {
            const auto found = map.find(normalized_name);
            return found != map.end() &&
                found->second.find(resource.entry.full_path) != found->second.end();
        };

        if (resource.in_archive) {
            // Keep the global filename index: upstream std.stream resolves
            // resources by their hashed filename across every registered IMG.
            RemoveStreamResourceCandidate(
                g_loose_stream_resource_overlays, resource.filename, resource.entry.full_path);
        } else {
            AddStreamResourceCandidate(
                g_stream_resource_overlays, resource.filename, resource.entry);
            AddStreamResourceCandidate(
                g_loose_stream_resource_overlays, resource.filename, resource.entry);
        }
    }
    ReleaseSRWLockExclusive(&g_overlay_lock);

    for (const std::string& archive_id : restart_messages) {
        const std::string message =
            "std.vcsfs: resources for IMG archive " + archive_id +
            " were reclassified after the archive was opened; restart required.";
        LogVcsfs(message.c_str());
    }
}

void Update(modloader_plugin_t*) {
    // The core installs a mod's files before calling Update. Discover custom
    // .DIR/.IMG pairs now, then move resources that arrived before their pair
    // from the loose filename index into the matching IMG V1 archive overlay.
    DiscoverModArchivePairsFromOverlay();
    ReclassifyInstalledStreamResources();
}

const char* GetVersion(modloader_plugin_t*) {
    return "0.10";
}

const char* GetAuthor(modloader_plugin_t*) {
    return "VCS-ModLoader project";
}

} // namespace

extern "C" __declspec(dllexport)
void GetLoaderVersion(std::uint8_t* major, std::uint8_t* minor, std::uint8_t* revision) {
    if (major) *major = MODLOADER_VERSION_MAJOR;
    if (minor) *minor = MODLOADER_VERSION_MINOR;
    if (revision) *revision = MODLOADER_VERSION_REVISION;
}

extern "C" __declspec(dllexport)
void GetPluginData(modloader_plugin_t* data) {
    if (!data) return;
    data->priority = 100;
    data->GetAuthor = &GetAuthor;
    data->GetVersion = &GetVersion;
    data->OnStartup = &OnStartup;
    data->OnShutdown = &OnShutdown;
    data->GetBehaviour = &GetBehaviour;
    data->InstallFile = &InstallFile;
    data->ReinstallFile = &ReinstallFile;
    data->UninstallFile = &UninstallFile;
    data->Update = &Update;
    data->extable = nullptr;
    data->extable_len = 0;
}
