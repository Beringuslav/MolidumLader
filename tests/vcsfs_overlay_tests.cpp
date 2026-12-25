#include "../plugins/vcs/std.vcsfs/vcsfs.cpp"
#include "../plugins/vcs/std.vcsfs/vcs_gxt_overlay.hpp"
#include "../include/modloader/vcs_x64/stream_resource_classification.hpp"

#include <cassert>
#include <iostream>
#include <stdexcept>

namespace {

const ArchiveSpec kTestMainlaArchive(
    "mainla", "models\\mainla.dir", "models\\mainla.img");

void ClearDataDiscoveredArchiveSpecsForTests() {
    AcquireSRWLockExclusive(&g_discovered_archive_lock);
    g_discovered_archive_specs.erase(
        std::remove_if(g_discovered_archive_specs.begin(), g_discovered_archive_specs.end(),
            [](const ArchiveSpec& spec) {
                return spec.source_data_file != "@filesystem";
            }),
        g_discovered_archive_specs.end());
    ReleaseSRWLockExclusive(&g_discovered_archive_lock);
}

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string MakeTempRoot() {
    char temp_path[MAX_PATH] = {};
    char temp_file[MAX_PATH] = {};
    if (!GetTempPathA(MAX_PATH, temp_path) ||
        !GetTempFileNameA(temp_path, "vcs", 0, temp_file)) {
        throw std::runtime_error("Could not allocate a temporary test directory.");
    }
    DeleteFileA(temp_file);
    if (!CreateDirectoryA(temp_file, nullptr))
        throw std::runtime_error("Could not create the temporary test directory.");
    std::string root = temp_file;
    root.push_back('\\');
    return root;
}

void WriteBytes(const std::string& path, const std::vector<char>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Could not create fixture: " + path);
    if (!bytes.empty())
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!output) throw std::runtime_error("Could not write fixture: " + path);
}

void WriteText(const std::string& path, const std::string& text) {
    std::vector<char> bytes(text.begin(), text.end());
    WriteBytes(path, bytes);
}

std::vector<char> ReadBytes(const std::string& path) {
    std::ifstream input(ExtendedLengthPathA(path), std::ios::binary);
    if (!input) throw std::runtime_error("Could not read generated file: " + path);
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size < 0) throw std::runtime_error("Could not size generated file: " + path);
    input.seekg(0, std::ios::beg);
    std::vector<char> bytes(static_cast<std::size_t>(size));
    if (!bytes.empty())
        input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!input && !input.eof())
        throw std::runtime_error("Could not read generated file: " + path);
    return bytes;
}

std::string ReadText(const std::string& path) {
    const std::vector<char> bytes = ReadBytes(path);
    return std::string(bytes.begin(), bytes.end());
}

void TestImgV1Overlay() {
    Require(EnsureDirectoryA(g_game_path + "models"), "Could not create models fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\high"), "Could not create mod fixture folder.");

    ImgV1DirectoryEntry base_entry{};
    base_entry.offset_blocks = 0;
    // VCS IMG V1 stores a single 32-bit sector count.
    base_entry.size_blocks = 1;
    std::memcpy(base_entry.filename, "base.dff", 8);
    std::vector<char> base_directory(sizeof(base_entry));
    std::memcpy(base_directory.data(), &base_entry, sizeof(base_entry));
    WriteBytes(g_game_path + "models\\mainla.dir", base_directory);

    std::vector<char> base_image(2048, 0);
    std::memcpy(base_image.data(), "BASEIMG", 7);
    WriteBytes(g_game_path + "models\\mainla.img", base_image);

    std::vector<char> mod_bytes(3000, 0x5A);
    std::memcpy(mod_bytes.data(), "MODRESOURCE", 11);
    const std::string mod_path = g_game_path + "mods\\high\\custom.dff";
    WriteBytes(mod_path, mod_bytes);

    OverlayMap overlays;
    OverlayEntry overlay;
    overlay.full_path = mod_path;
    overlay.mod_id = 7;
    overlay.priority = 100;
    AddOverlayCandidate(overlays, "custom.dff", overlay);

    std::string cache_directory;
    std::string cache_image;
    Require(BuildArchiveCacheLocked(
        kTestMainlaArchive, overlays, {}, cache_directory, cache_image),
        "IMG V1 cache construction failed.");

    const std::vector<char> directory_bytes =
        ReadBytes(cache_directory + "\\vcsml_mainla.dir");
    Require(directory_bytes.size() == sizeof(ImgV1DirectoryEntry) * 2,
        "IMG V1 directory did not contain the base and added entries.");

    ImgV1DirectoryEntry entries[2]{};
    std::memcpy(entries, directory_bytes.data(), directory_bytes.size());
    Require(EntryFilenameLower(entries[0]) == "base.dff",
        "Base IMG V1 entry was not preserved.");
    Require(entries[0].size_blocks == 1,
        "The original 32-bit VCS IMG V1 sector count was not preserved.");
    Require(EntryFilenameLower(entries[1]) == "custom.dff",
        "Added IMG V1 entry has the wrong filename.");
    Require(entries[1].offset_blocks == 1,
        "Added IMG V1 entry does not start on the next 2048-byte sector.");
    Require(entries[1].size_blocks == 2,
        "Added IMG V1 entry has the wrong 32-bit sector count.");

    Require(GetFileAttributesA((cache_image + ".tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
        "A successful IMG cache build left its temporary image behind.");
    Require(GetFileAttributesA((cache_directory + "\\vcsml_mainla.dir.tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
        "A successful IMG cache build left its temporary directory behind.");

    OverlayMap broken_overlays;
    OverlayEntry broken_overlay;
    broken_overlay.mod_id = 99;
    broken_overlay.priority = 100;
    broken_overlay.full_path = g_game_path + "mods\\missing\\missing.dff";
    AddOverlayCandidate(broken_overlays, "missing.dff", broken_overlay);
    Require(!BuildArchiveCacheLocked(
        kTestMainlaArchive, broken_overlays, {}, cache_directory, cache_image),
        "IMG cache construction unexpectedly succeeded for a missing overlay file.");
    Require(GetFileAttributesA((cache_image + ".tmp").c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA((cache_directory + "\\vcsml_mainla.dir.tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
        "A failed IMG cache build left staged files behind.");

    const std::vector<char> image_bytes = ReadBytes(cache_image);
    Require(image_bytes.size() == 6144,
        "Generated IMG image does not have the expected sector-aligned size.");
    Require(std::memcmp(image_bytes.data(), "BASEIMG", 7) == 0,
        "Base IMG image data was not preserved.");
    Require(std::memcmp(image_bytes.data() + 2048, mod_bytes.data(), mod_bytes.size()) == 0,
        "Mod resource bytes were not appended at the directory offset.");
    for (std::size_t i = 2048 + mod_bytes.size(); i < image_bytes.size(); ++i)
        Require(image_bytes[i] == 0, "IMG sector padding is not zero-filled.");

    ImgV1DirectoryEntry oversized_entry = base_entry;
    oversized_entry.size_blocks = 0x00010000u;
    std::vector<char> oversized_directory(sizeof(oversized_entry));
    std::memcpy(oversized_directory.data(), &oversized_entry, sizeof(oversized_entry));
    WriteBytes(g_game_path + "models\\mainla.dir", oversized_directory);
    Require(!BuildArchiveCacheLocked(
        kTestMainlaArchive, overlays, {}, cache_directory, cache_image),
        "The upper half of the 32-bit VCS IMG V1 sector count was misread as a compressed-size field.");

    std::vector<char> ver2_directory(32, 0);
    std::memcpy(ver2_directory.data(), "VER2", 4);
    WriteBytes(g_game_path + "models\\mainla.dir", ver2_directory);
    Require(!BuildArchiveCacheLocked(
        kTestMainlaArchive, overlays, {}, cache_directory, cache_image),
        "IMG V2/VER2 directory was incorrectly accepted as IMG V1.");
}

void TestImgV2ArchiveConversion() {
    Require(EnsureDirectoryA(g_game_path + "mods\\v2"),
        "Could not create IMG V2 fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\v2overlay"),
        "Could not create IMG V2 overlay folder.");

    const std::string v2_path = g_game_path + "mods\\v2\\mainla.img";
    std::vector<char> v2_image(4096, 0);
    std::memcpy(v2_image.data(), "VER2", 4);
    const std::uint32_t entry_count = 1;
    std::memcpy(v2_image.data() + 4, &entry_count, sizeof(entry_count));

    ImgV2DirectoryEntry v2_entry{};
    v2_entry.offset_blocks = 1;
    v2_entry.stream_size_blocks = 1;
    v2_entry.archive_size_blocks = 0;
    std::memcpy(v2_entry.filename, "base.dff", 8);
    std::memcpy(v2_image.data() + 8, &v2_entry, sizeof(v2_entry));
    std::memcpy(v2_image.data() + 2048, "V2BASE", 6);
    WriteBytes(v2_path, v2_image);

    OverlayCandidates image_candidates;
    OverlayEntry image_candidate;
    image_candidate.full_path = v2_path;
    image_candidate.mod_name = "v2";
    image_candidate.mod_id = 901;
    image_candidate.priority = 80;
    image_candidates.emplace(image_candidate.mod_id, image_candidate);

    const OverlayEntry* selected_directory = nullptr;
    const OverlayEntry* selected_image = nullptr;
    Require(FindMatchingArchivePair(
                nullptr, &image_candidates, selected_directory, selected_image) &&
            selected_directory == selected_image &&
            selected_image->full_path == v2_path,
        "A single-file IMG V2 archive was not recognized as a complete archive override.");

    OverlayCandidates v1_directories;
    OverlayCandidates mixed_images;
    OverlayEntry v1_directory = image_candidate;
    v1_directory.full_path = g_game_path + "mods\\v1\\mainla.dir";
    v1_directory.mod_name = "low_v1";
    v1_directory.mod_id = 905;
    v1_directory.priority = 50;
    OverlayEntry v1_image = v1_directory;
    v1_image.full_path = g_game_path + "mods\\v1\\mainla.img";
    v1_directories.emplace(v1_directory.mod_id, v1_directory);
    mixed_images.emplace(v1_image.mod_id, v1_image);
    OverlayEntry high_v2 = image_candidate;
    high_v2.mod_name = "high_v2";
    high_v2.mod_id = 906;
    high_v2.priority = 100;
    mixed_images.emplace(high_v2.mod_id, high_v2);
    Require(FindMatchingArchivePair(
                &v1_directories, &mixed_images, selected_directory, selected_image) &&
            selected_directory == selected_image &&
            selected_image->mod_id == high_v2.mod_id,
        "A higher-priority IMG V2 archive did not outrank a lower-priority V1 pair.");

    mixed_images[high_v2.mod_id].priority = 40;
    Require(FindMatchingArchivePair(
                &v1_directories, &mixed_images, selected_directory, selected_image) &&
            selected_directory->mod_id == v1_directory.mod_id &&
            selected_image->mod_id == v1_image.mod_id,
        "A lower-priority IMG V2 archive incorrectly displaced a higher-priority V1 pair.");

    OverlayEntry custom_v2 = image_candidate;
    custom_v2.mod_name = "custom_v2_pack";
    custom_v2.mod_id = 903;
    AcquireSRWLockExclusive(&g_overlay_lock);
    AddOverlayCandidate(g_overlay, "models\\custom_v2.img", custom_v2);
    ReleaseSRWLockExclusive(&g_overlay_lock);
    const std::vector<CustomArchiveRegistration> custom_registrations =
        CollectCustomArchiveRegistrations();
    const auto custom_registration = std::find_if(
        custom_registrations.begin(), custom_registrations.end(),
        [](const CustomArchiveRegistration& registration) {
            return _stricmp(registration.image_path.c_str(),
                "models\\custom_v2.img") == 0;
        });
    Require(custom_registration != custom_registrations.end(),
        "A custom IMG V2 archive without a sibling DIR was not added to gta_vcs.dat.");
    AcquireSRWLockExclusive(&g_overlay_lock);
    RemoveOverlayCandidate(g_overlay, "models\\custom_v2.img", custom_v2.mod_id);
    ReleaseSRWLockExclusive(&g_overlay_lock);

    const std::string packed_v2_path = g_game_path + "mods\\v2\\packed.img";
    ImgV2DirectoryEntry packed_entry = v2_entry;
    packed_entry.archive_size_blocks = 2;
    std::memcpy(v2_image.data() + 8, &packed_entry, sizeof(packed_entry));
    WriteBytes(packed_v2_path, v2_image);
    OverlayEntry packed_override = image_candidate;
    packed_override.full_path = packed_v2_path;
    packed_override.mod_id = 904;
    AcquireSRWLockExclusive(&g_overlay_lock);
    AddOverlayCandidate(g_overlay, "models\\packed.img", packed_override);
    ReleaseSRWLockExclusive(&g_overlay_lock);
    std::string raw_packed_path;
    Require(!FindOverlayPathA("models\\packed.img", raw_packed_path),
        "An unsupported packed IMG V2 archive fell through as a raw IMG V1 path.");
    AcquireSRWLockExclusive(&g_overlay_lock);
    RemoveOverlayCandidate(g_overlay, "models\\packed.img", packed_override.mod_id);
    ReleaseSRWLockExclusive(&g_overlay_lock);

    const std::string overlay_path = g_game_path + "mods\\v2overlay\\custom.dff";
    std::vector<char> overlay_bytes(1024, 0x33);
    WriteBytes(overlay_path, overlay_bytes);
    OverlayMap overlays;
    OverlayEntry overlay;
    overlay.full_path = overlay_path;
    overlay.mod_name = "v2overlay";
    overlay.mod_id = 902;
    overlay.priority = 100;
    AddOverlayCandidate(overlays, "custom.dff", overlay);

    ArchiveBaseOverride base_override;
    base_override.active = true;
    base_override.directory_path = v2_path;
    base_override.image_path = v2_path;
    base_override.mod_name = "v2";
    base_override.priority = 80;

    AcquireSRWLockExclusive(&g_archive_lock);
    g_archive_states.erase(kTestMainlaArchive.id);
    g_archive_overlays.erase(kTestMainlaArchive.id);
    ReleaseSRWLockExclusive(&g_archive_lock);

    std::string cache_directory;
    std::string cache_image;
    Require(EnsureArchiveCacheBuilt(
        kTestMainlaArchive, base_override, cache_directory, cache_image),
        "An IMG V2 base archive without loose overlays was not converted into a VCS IMG V1 cache.");
    const std::vector<char> base_only_directory = ReadBytes(cache_directory);
    Require(base_only_directory.size() == sizeof(ImgV1DirectoryEntry),
        "The V2-only conversion did not create its V1 directory entry.");
    const std::vector<char> base_only_image = ReadBytes(cache_image);
    Require(base_only_image.size() == 2048 &&
            std::memcmp(base_only_image.data(), "V2BASE", 6) == 0,
        "The V2-only conversion did not strip the embedded directory and preserve payload bytes.");

    Require(BuildArchiveCacheLocked(
        kTestMainlaArchive, overlays, base_override, cache_directory, cache_image),
        "IMG V2 archive was not converted into a VCS IMG V1 cache with loose overlays.");

    const std::vector<char> directory_bytes =
        ReadBytes(cache_directory + "\\vcsml_mainla.dir");
    Require(directory_bytes.size() == sizeof(ImgV1DirectoryEntry) * 2,
        "Converted IMG V2 directory did not preserve its base entry and add the loose overlay.");

    ImgV1DirectoryEntry entries[2]{};
    std::memcpy(entries, directory_bytes.data(), directory_bytes.size());
    Require(EntryFilenameLower(entries[0]) == "base.dff" &&
            entries[0].offset_blocks == 0 && entries[0].size_blocks == 1,
        "IMG V2 base entry was not converted to VCS IMG V1 sector addressing.");
    Require(EntryFilenameLower(entries[1]) == "custom.dff" &&
            entries[1].offset_blocks == 1 && entries[1].size_blocks == 1,
        "Loose overlay was not appended after the converted IMG V2 payload.");

    const std::vector<char> cache_bytes = ReadBytes(cache_image);
    Require(cache_bytes.size() == 4096 &&
            std::memcmp(cache_bytes.data(), "V2BASE", 6) == 0,
        "IMG V2 payload was not copied without its embedded directory header.");
    Require(std::memcmp(cache_bytes.data() + 2048, overlay_bytes.data(), overlay_bytes.size()) == 0,
        "Loose overlay bytes were not appended to the converted IMG V2 archive.");

    const std::string converted_base =
        cache_directory + "\\vcsml_mainla_v2base";
    Require(GetFileAttributesA((converted_base + ".img").c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesA((converted_base + ".dir").c_str()) == INVALID_FILE_ATTRIBUTES,
        "Temporary V2-to-V1 conversion files were not cleaned up.");

    AcquireSRWLockExclusive(&g_archive_lock);
    g_archive_states.erase(kTestMainlaArchive.id);
    g_archive_overlays.erase(kTestMainlaArchive.id);
    ReleaseSRWLockExclusive(&g_archive_lock);
}

void TestImgV1WholeArchiveAndLooseOverlayMerge() {
    Require(EnsureDirectoryA(g_game_path + "mods\\entry_mid"),
        "Could not create whole-archive replacement fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\entry_high"),
        "Could not create high-priority IMG entry fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\entry_low"),
        "Could not create low-priority IMG entry fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\entry_zeta"),
        "Could not create equal-priority winning IMG entry fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\entry_alpha"),
        "Could not create equal-priority losing IMG entry fixture folder.");

    ImgV1DirectoryEntry base_entry{};
    base_entry.offset_blocks = 0;
    base_entry.size_blocks = 1;
    std::memcpy(base_entry.filename, "whole.dff", 9);
    std::vector<char> base_directory(sizeof(base_entry));
    std::memcpy(base_directory.data(), &base_entry, sizeof(base_entry));

    const std::string replacement_directory =
        g_game_path + "mods\\entry_mid\\mainla.dir";
    const std::string replacement_image =
        g_game_path + "mods\\entry_mid\\mainla.img";
    WriteBytes(replacement_directory, base_directory);
    std::vector<char> replacement_image_bytes(2048, 0);
    std::memcpy(replacement_image_bytes.data(), "OVERRIDEIMG", 11);
    WriteBytes(replacement_image, replacement_image_bytes);

    const std::string high_path =
        g_game_path + "mods\\entry_high\\added.dff";
    const std::string low_path =
        g_game_path + "mods\\entry_low\\ignored.dff";
    WriteText(high_path, "HIGH ENTRY");
    WriteText(low_path, "LOW ENTRY");

    g_overlay.clear();
    g_archive_overlays.clear();
    g_archive_states.clear();

    OverlayEntry pair_directory;
    pair_directory.full_path = replacement_directory;
    pair_directory.mod_name = "entry_mid";
    pair_directory.mod_id = 81;
    pair_directory.priority = 80;
    OverlayEntry pair_image = pair_directory;
    pair_image.full_path = replacement_image;
    AddOverlayCandidate(g_overlay, "models\\mainla.dir", pair_directory);
    AddOverlayCandidate(g_overlay, "models\\mainla.img", pair_image);

    OverlayEntry high;
    high.full_path = high_path;
    high.mod_name = "entry_high";
    high.mod_id = 82;
    high.priority = 90;
    AddOverlayCandidate(g_archive_overlays["mainla"], "added.dff", high);

    OverlayEntry low;
    low.full_path = low_path;
    low.mod_name = "entry_low";
    low.mod_id = 83;
    low.priority = 50;
    AddOverlayCandidate(g_archive_overlays["mainla"], "ignored.dff", low);

    const std::string equal_winner_path =
        g_game_path + "mods\\entry_zeta\\equal_zeta.dff";
    const std::string equal_loser_path =
        g_game_path + "mods\\entry_alpha\\equal_alpha.dff";
    WriteText(equal_winner_path, "ZETA ENTRY");
    WriteText(equal_loser_path, "ALPHA ENTRY");
    OverlayEntry equal_winner;
    equal_winner.full_path = equal_winner_path;
    equal_winner.mod_name = "entry_zeta";
    equal_winner.mod_id = 84;
    equal_winner.priority = 80;
    AddOverlayCandidate(g_archive_overlays["mainla"], "equal_zeta.dff", equal_winner);
    OverlayEntry equal_loser;
    equal_loser.full_path = equal_loser_path;
    equal_loser.mod_name = "entry_alpha";
    equal_loser.mod_id = 85;
    equal_loser.priority = 80;
    AddOverlayCandidate(g_archive_overlays["mainla"], "equal_alpha.dff", equal_loser);

    std::string selected_cache_path;
    Require(FindArchiveCachePathA("models\\mainla.dir", selected_cache_path),
        "A whole IMG replacement with higher-priority loose entries did not build a merged cache.");
    Require(selected_cache_path.find("vcsml_mainla.dir") != std::string::npos,
        "The merged whole-archive cache returned an unexpected directory path.");

    const std::vector<char> merged_directory = ReadBytes(selected_cache_path);
    Require(merged_directory.size() == sizeof(ImgV1DirectoryEntry) * 3,
        "The whole-archive cache did not preserve its base entry and add the winning loose entries.");
    ImgV1DirectoryEntry entries[3]{};
    std::memcpy(entries, merged_directory.data(), merged_directory.size());
    Require(EntryFilenameLower(entries[0]) == "whole.dff",
        "The replacement archive's original directory entry was not preserved.");
    Require(EntryFilenameLower(entries[1]) == "added.dff",
        "The higher-priority loose resource was not merged over the replacement archive.");
    Require(EntryFilenameLower(entries[2]) == "equal_zeta.dff",
        "Equal-priority IMG entries did not follow the original core's mod-name ordering.");

    const std::string merged_image_path =
        g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_mainla.img";
    const std::vector<char> merged_image = ReadBytes(merged_image_path);
    Require(std::memcmp(merged_image.data(), "OVERRIDEIMG", 11) == 0,
        "The merged cache was built from the stock archive instead of the selected whole-archive replacement.");
    Require(std::memcmp(merged_image.data() + 2048, "HIGH ENTRY", 10) == 0,
        "The winning loose resource bytes were not appended to the replacement archive.");
    const auto state = g_archive_states.find("mainla");
    Require(state != g_archive_states.end() && state->second.ready &&
            state->second.used && !state->second.explicit_pair_used,
        "The merged replacement archive was not marked as the active cache.");

    g_overlay.clear();
    g_archive_overlays.clear();
    g_archive_states.clear();
}

void TestGtaDatMerge() {
    Require(EnsureDirectoryA(g_game_path + "data"), "Could not create data fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\low\\data"),
        "Could not create low-priority data mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\high\\data"),
        "Could not create high-priority data mod folder.");
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    Require(EnsureDirectoryA(g_game_path + "mods\\loose"),
        "Could not create loose stream resource mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\low_stream"),
        "Could not create lower-priority loose stream resource mod folder.");

    const std::string low_loose_resource_path =
        g_game_path + "mods\\low_stream\\low_resource.txd";
    WriteText(low_loose_resource_path, "LOW-PRIORITY-TXD");
    OverlayEntry low_loose_resource;
    low_loose_resource.full_path = low_loose_resource_path;
    low_loose_resource.mod_name = "low_stream";
    low_loose_resource.mod_id = 11;
    low_loose_resource.priority = 25;
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "low_resource.txd", low_loose_resource);
    AddStreamResourceCandidate(
        g_loose_stream_resource_overlays, "low_resource.txd", low_loose_resource);
    const std::string low_duplicate_path =
        g_game_path + "mods\\low_stream\\loose_car.dff";
    WriteText(low_duplicate_path, "LOW-CAR-DFF");
    OverlayEntry low_duplicate;
    low_duplicate.full_path = low_duplicate_path;
    low_duplicate.mod_name = "low_stream";
    low_duplicate.mod_id = 11;
    low_duplicate.priority = 25;
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "loose_car.dff", low_duplicate);
    AddStreamResourceCandidate(
        g_loose_stream_resource_overlays, "loose_car.dff", low_duplicate);

    const std::string loose_resource_path = g_game_path + "mods\\loose\\loose_car.dff";
    WriteText(loose_resource_path, "LOOSE-CAR-DFF");

    OverlayEntry loose_resource;
    loose_resource.full_path = loose_resource_path;
    loose_resource.mod_name = "loose";
    loose_resource.mod_id = 30;
    loose_resource.priority = 75;
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "loose_car.dff", loose_resource);
    AddStreamResourceCandidate(
        g_loose_stream_resource_overlays, "loose_car.dff", loose_resource);

    OverlayEntry collision_resource = loose_resource;
    collision_resource.full_path = g_game_path + "mods\\loose\\collision.col";
    WriteText(collision_resource.full_path, "COLLISION-COL");
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "collision.col", collision_resource);
    AddStreamResourceCandidate(
        g_loose_stream_resource_overlays, "collision.col", collision_resource);

    OverlayEntry animation_resource = loose_resource;
    animation_resource.full_path = g_game_path + "mods\\loose\\animation.ifp";
    WriteText(animation_resource.full_path, "ANIMATION-IFP");
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "animation.ifp", animation_resource);
    AddStreamResourceCandidate(
        g_loose_stream_resource_overlays, "animation.ifp", animation_resource);

    OverlayEntry standalone_animation = loose_resource;
    standalone_animation.full_path = g_game_path + "mods\\loose\\custom.anim";
    WriteText(standalone_animation.full_path, "VCS-ANIM-RESOURCE");
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "custom.anim", standalone_animation);
    AddStreamResourceCandidate(
        g_loose_stream_resource_overlays, "custom.anim", standalone_animation);

    OverlayEntry ped_animation_resource = loose_resource;
    ped_animation_resource.full_path = g_game_path + "mods\\loose\\ped.ifp";
    WriteText(ped_animation_resource.full_path, "PED-ANIMATION-IFP");
    AddStreamResourceCandidate(
        g_stream_resource_overlays, "ped.ifp", ped_animation_resource);

    WriteText(g_game_path + "data\\gta_vcs.dat",
        "CDIMAGE models\\mainla.img\r\n"
        "IDE data\\default.ide\r\n"
        "IDE DATA\\MAPS\\NBEACHW\\.IDE\r\n"
        "COLFILE 0 models\\map.col\r\n"
        "COLFILE 0 DATA\\MAPS\\NBEACHW\\.COL\r\n"
        "COLFILE -1 data\\negative.col\r\n"
        "COLFILE invalid data\\invalid-level.col\r\n"
        "MAPZONE data\\mapzone.zon\r\n"
        "#SPLASH loadsc2\r\n"
        "IPL DATA\\MAP.ZON\r\n"
        "IPL DATA\\NAVIG.ZON\r\n"
        "IPL DATA\\INFO.ZON\r\n"
        "#SPLASH loadsc3\r\n"
        "IPL DATA\\PATHS.IPL\r\n"
        "IPL DATA\\CULL.IPL\r\n"
        "IPL DATA\\OCCLU.IPL\r\n"
        "IPL DATA\\MAPS\\NBEACHW\\.IPL\r\n"
        "#SPLASH loadsc4\r\n"
        "HIERFILE DATA\\MAP.HIER\r\n"
        "SPLASH DATA\\LOADSC.BMP\r\n"
        "EXIT data\\exit.ipl\r\n");

    const std::string low_path = g_game_path + "mods\\low\\data\\gta.dat";
    const std::string high_path = g_game_path + "mods\\high\\data\\gta_vc.dat";
    WriteText(low_path,
        "IMG models\\mainla.img\r\n"
        "CDIMAGE mods\\dat_overlay_extra.img\r\n"
        "IDE data\\custom.ide\r\n"
        "COLFILE 1 models\\map.col\r\n"
        "EXIT data\\custom_exit.ipl\r\n");
    WriteText(high_path,
        "IDE DATA/CUSTOM.IDE\r\n"
        "COLFILE 2 models/map.col\r\n");

    std::unordered_map<std::string, OverlayEntry> overlays;
    OverlayEntry low;
    low.full_path = low_path;
    low.mod_id = 10;
    low.priority = 50;
    overlays.emplace("data\\gta.dat#10", low);

    OverlayEntry high;
    high.full_path = high_path;
    high.mod_id = 20;
    high.priority = 100;
    overlays.emplace("data\\gta_vc.dat#20", high);

    std::string cache_path;
    Require(BuildDataCacheLocked(kDataSpecs[0], overlays, cache_path),
        "GTA DAT path-keyed merge failed.");

    const std::vector<char> merged_bytes = ReadBytes(cache_path);
    const std::string merged(merged_bytes.begin(), merged_bytes.end());
    const std::string expected =
        "CDIMAGE models\\mainla.img\r\n"
        "CDIMAGE modloader\\.data\\cache\\vcs-stream\\vcsml_stream_11.img\r\n"
        "CDIMAGE mods\\dat_overlay_extra.img\r\n"
        "CDIMAGE modloader\\.data\\cache\\vcs-stream\\vcsml_stream_30.img\r\n"
        "IDE data\\default.ide\r\n"
        "IDE data\\maps\\nbeachw\\.ide\r\n"
        "IDE data\\custom.ide\r\n"
        "COLFILE 2 models\\map.col\r\n"
        "COLFILE 0 data\\maps\\nbeachw\\.col\r\n"
        "COLFILE 4294967295 data\\negative.col\r\n"
        "COLFILE 0 data\\invalid-level.col\r\n"
        "MAPZONE data\\mapzone.zon\r\n"
        "IPL data\\map.zon\r\n"
        "IPL data\\navig.zon\r\n"
        "IPL data\\info.zon\r\n"
        "IPL data\\paths.ipl\r\n"
        "IPL data\\cull.ipl\r\n"
        "IPL data\\occlu.ipl\r\n"
        "IPL data\\maps\\nbeachw\\.ipl\r\n"
        "HIERFILE data\\map.hier\r\n"
        "SPLASH data\\loadsc.bmp\r\n"
        "EXIT data\\exit.ipl\r\n"
        "EXIT data\\custom_exit.ipl\r\n";
    Require(merged == expected,
        "GTA DAT merge did not preserve section/path order and higher-priority replacement.");
    Require(merged.find("MAPZONE data\\mapzone.zon\r\n") != std::string::npos,
        "The upstream MAPZONE DAT section was dropped from the merged VCS data file.");
    std::string discovered_directory;
    std::string discovered_image;
    std::string discovered_id;
    Require(GetArchivePairInfo(
        "mods\\dat_overlay_extra.dir", discovered_directory, discovered_image, discovered_id) &&
        discovered_directory == "mods\\dat_overlay_extra.dir" &&
        discovered_image == "mods\\dat_overlay_extra.img" &&
        discovered_id != "dat_overlay_extra" && !IsStockArchiveId(discovered_id),
        "A merged-DAT archive was not retained as a mod-owned VCS archive registration.");
    Require(GetArchivePairInfo(
        "other\\dat_overlay_extra.dir", discovered_directory, discovered_image, discovered_id) &&
        discovered_directory == "other\\dat_overlay_extra.dir" &&
        discovered_image == "other\\dat_overlay_extra.img" &&
        discovered_id == "other\\dat_overlay_extra",
        "A custom archive basename leaked into a different mod folder.");
    Require(GetArchivePairInfo(
        "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_11.dir",
        discovered_directory, discovered_image, discovered_id) &&
        discovered_image == "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_11.img",
        "A lower-priority loose streamed resource was not registered through a generated IMG V1 pair.");
    Require(GetArchivePairInfo(
        "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_30.dir",
        discovered_directory, discovered_image, discovered_id) &&
        discovered_image == "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_30.img",
        "A higher-priority loose streamed resource was not registered through a generated IMG V1 pair.");
    const std::vector<char> loose_directory_bytes = ReadBytes(
        g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_30.dir");
    Require(loose_directory_bytes.size() == 4 * sizeof(ImgV1DirectoryEntry),
        "The generated streamed-resource IMG directory has an invalid record count.");
    ImgV1DirectoryEntry loose_entries[4]{};
    std::memcpy(loose_entries, loose_directory_bytes.data(), sizeof(loose_entries));
    Require(EntryFilenameLower(loose_entries[0]) == "animation.ifp" &&
            EntryFilenameLower(loose_entries[1]) == "collision.col" &&
            EntryFilenameLower(loose_entries[2]) == "custom.anim" &&
            EntryFilenameLower(loose_entries[3]) == "loose_car.dff" &&
            loose_entries[0].offset_blocks == 0 &&
            loose_entries[1].offset_blocks == 1 &&
            loose_entries[2].offset_blocks == 2 &&
            loose_entries[3].offset_blocks == 3 &&
            loose_entries[0].size_blocks == 1 &&
            loose_entries[1].size_blocks == 1 &&
            loose_entries[2].size_blocks == 1 &&
            loose_entries[3].size_blocks == 1,
        "The generated streamed-resource IMG directory did not preserve DFF/TXD/COL/IFP/ANIM entry semantics.");
    const std::vector<char> loose_image_bytes = ReadBytes(
        g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_30.img");
    Require(loose_image_bytes.size() == 8192 &&
            std::string(loose_image_bytes.begin(), loose_image_bytes.begin() + 13) ==
                "ANIMATION-IFP" &&
            std::string(loose_image_bytes.begin() + 2048, loose_image_bytes.begin() + 2061) ==
                "COLLISION-COL" &&
            std::string(loose_image_bytes.begin() + 4096, loose_image_bytes.begin() + 4113) ==
                "VCS-ANIM-RESOURCE" &&
            std::string(loose_image_bytes.begin() + 6144, loose_image_bytes.begin() + 6157) ==
                "LOOSE-CAR-DFF",
        "The generated streamed-resource IMG payloads were not copied at their directory offsets.");
    for (const ImgV1DirectoryEntry& entry : loose_entries)
        Require(EntryFilenameLower(entry) != "ped.ifp",
            "The special non-streamed ped.ifp resource was incorrectly packed into an IMG archive.");
    const std::vector<char> low_loose_image_bytes = ReadBytes(
        g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_11.img");
    Require(low_loose_image_bytes.size() == 2048 &&
            std::string(low_loose_image_bytes.begin(), low_loose_image_bytes.begin() + 16) ==
                "LOW-PRIORITY-TXD",
        "The lower-priority loose-resource IMG payload was not copied correctly.");
    const std::vector<char> low_directory_bytes = ReadBytes(
        g_game_path + "modloader\\.data\\cache\\vcs-stream\\vcsml_stream_11.dir");
    Require(low_directory_bytes.size() == sizeof(ImgV1DirectoryEntry),
        "A lower-priority duplicate resource leaked into its mod's synthetic IMG archive.");
    ImgV1DirectoryEntry low_entry{};
    std::memcpy(&low_entry, low_directory_bytes.data(), sizeof(low_entry));
    Require(EntryFilenameLower(low_entry) == "low_resource.txd",
        "The lower-priority duplicate shadowed the higher-priority loose resource.");
    Require(GetFileAttributesA((cache_path + ".tmp").c_str()) == INVALID_FILE_ATTRIBUTES,
        "A successful DAT cache build left its temporary file behind.");
    const std::string original_cache = ReadText(cache_path);
    const std::string temporary_blocker = cache_path + ".tmp";
    Require(CreateDirectoryA(temporary_blocker.c_str(), nullptr),
        "Could not create the temporary-path blocker fixture.");
    Require(!BuildDataCacheLocked(kDataSpecs[0], overlays, cache_path),
        "DAT cache construction unexpectedly succeeded when its temporary path was unavailable.");
    Require(ReadText(cache_path) == original_cache,
        "A failed DAT cache write damaged the previously published cache.");
    Require(RemoveDirectoryA(temporary_blocker.c_str()),
        "Could not remove the temporary-path blocker fixture.");

    std::string target;
    Require(GetDataTargetForPath("data\\gta.dat", target) && target == "gta_vcs",
        "GTA SA gta.dat alias was not mapped to GTA_VCS.DAT.");
    Require(GetDataTargetForPath("data\\gta_vc.dat", target) && target == "gta_vcs",
        "GTA VC gta_vc.dat alias was not mapped to GTA_VCS.DAT.");
    Require(GetDataTargetForPath("data\\gta3.dat", target) && target == "gta_vcs",
        "GTA III gta3.dat alias was not mapped to GTA_VCS.DAT.");
    Require(GetDataTargetForPath("data\\default.dat", target) && target == "default",
        "default.dat was not mapped to DEFAULT.DAT.");
    Require(!GetDataTargetForPath("data\\fonts.dat", target),
        "VCS fonts.dat was incorrectly treated as a GTA_VCS.DAT merge instead of a direct file override.");
    Require(IsDataRelativePath("data\\gta_vc.dat"),
        "The legacy VCS GTA_VC.DAT path was not registered as a mergeable data file.");
    Require(IsHandlingRelativePath("data\\handling.dat"),
        "The VCS PC HANDLING.DAT filename was not routed through the handling merger.");
    Require(IsStandardDataOverrideName("fontspl.dat") &&
            IsStandardDataOverrideName("surfaceaudio.dat") &&
            IsStandardDataOverrideName("surfaceinfo.dat"),
        "VCS PC full-name font/surface data files were not recognized as standard data overlays.");
    Require(IsStandardDataOverrideName("animviewer.dat") &&
            IsStandardDataOverrideName("caps.dat") &&
            IsStandardDataOverrideName("carcols_s.dat") &&
            IsStandardDataOverrideName("chinese.dat") &&
            IsStandardDataOverrideName("empire.dat") &&
            IsStandardDataOverrideName("fonts_pes.dat") &&
            IsStandardDataOverrideName("fonts_pol.dat") &&
            IsStandardDataOverrideName("fonts_por.dat") &&
            IsStandardDataOverrideName("fonts_ru.dat") &&
            IsStandardDataOverrideName("fonts_slk.dat") &&
            IsStandardDataOverrideName("fonts_ua.dat") &&
            IsStandardDataOverrideName("movie.dat") &&
            IsStandardDataOverrideName("pedcols.dat") &&
            IsStandardDataOverrideName("placgrp.dat") &&
            IsStandardDataOverrideName("texturefx.dat") &&
            IsStandardDataOverrideName("timecycpsp.dat"),
        "VCS executable-backed data filenames were omitted from standard file overrides.");
    Require(IsStandardDataOverrideName("spath0.dat") &&
            IsStandardDataOverrideName("spath17.dat") &&
            !IsStandardDataOverrideName("spathx.dat") &&
            !IsStandardDataOverrideName("spath0.txt"),
        "The numbered VCS spathN.dat override pattern was not matched precisely.");

    WriteText(g_game_path + "data\\gta_vc.dat",
        "IMG models\\legacy_vcs.img\r\n");
    std::string legacy_data_cache;
    const std::string merged_alias_data = FindDataCachePathA(
        "data\\gta_vc.dat", legacy_data_cache) && IsRegularFileA(legacy_data_cache)
            ? ReadText(legacy_data_cache) : std::string();
    Require(!merged_alias_data.empty() &&
            merged_alias_data.find("mainla.img") != std::string::npos &&
            merged_alias_data.find("legacy_vcs.img") == std::string::npos,
        "The gta_vc.dat alias did not reuse the canonical modern gta_vcs.dat base when both exist.");

    const std::string bad_path = g_game_path + "mods\\high\\data\\gta3.dat";
    WriteText(bad_path, "UNKNOWN_DIRECTIVE data\\bad.dat\r\n");
    OverlayEntry bad;
    bad.full_path = bad_path;
    bad.mod_id = 30;
    bad.priority = 150;
    overlays.emplace("data\\gta3.dat#30", bad);
    Require(BuildDataCacheLocked(kDataSpecs[0], overlays, cache_path),
        "Unknown GTA DAT directives were rejected instead of being ignored like the upstream loader.");

    const std::string merged_with_unknown = ReadText(cache_path);
    Require(merged_with_unknown.find("UNKNOWN_DIRECTIVE") == std::string::npos &&
            merged_with_unknown.find("bad.dat") == std::string::npos,
        "An unknown GTA DAT directive leaked into the merged cache.");

    ClearDataDiscoveredArchiveSpecsForTests();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
}


void TestGtaVcDatAliasAndFallback() {
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the legacy GTA_VC.DAT fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\legacy_alias\\data"),
        "Could not create the legacy GTA_VC.DAT overlay folder.");

    const std::string modern_path = g_game_path + "data\\gta_vcs.dat";
    const std::string legacy_path = g_game_path + "data\\gta_vc.dat";
    const bool had_modern = IsRegularFileA(modern_path);
    const bool had_legacy = IsRegularFileA(legacy_path);
    const std::string modern_backup = had_modern ? ReadText(modern_path) : std::string();
    const std::string legacy_backup = had_legacy ? ReadText(legacy_path) : std::string();

    const std::string overlay_path =
        g_game_path + "mods\\legacy_alias\\data\\gta_vc.dat";
    const auto reset_state = []() {
        g_data_states.clear();
        g_data_overlays.clear();
        g_overlay.clear();
        g_archive_overlays.clear();
        g_archive_states.clear();
        g_stream_resource_overlays.clear();
        g_loose_stream_resource_overlays.clear();
        ClearDataDiscoveredArchiveSpecsForTests();
    };
    const auto install_overlay = [&](const std::string& text, std::uint64_t id) {
        WriteText(overlay_path, text);
        OverlayEntry entry;
        entry.full_path = overlay_path;
        entry.mod_name = "legacy_alias";
        entry.mod_id = id;
        entry.priority = 100;
        g_data_overlays["gta_vcs"]["data\\gta_vc.dat#" + std::to_string(id)] = entry;
    };

    try {
        // Legacy-only installations must use gta_vc.dat as the stock base,
        // even when the modern alias is requested first after cache creation.
        reset_state();
        DeleteFileA(modern_path.c_str());
        DeleteFileA(legacy_path.c_str());
        WriteText(legacy_path, "IDE data\\legacy_base.ide\r\n");
        install_overlay("IDE data\\legacy_overlay.ide\r\n", 701);
        std::string legacy_cache;
        Require(EnsureDataCacheBuilt(kDataSpecs[2], legacy_cache),
            "The legacy gta_vc.dat base and its Mod Loader overlay did not build.");
        std::string modern_alias_cache;
        Require(EnsureDataCacheBuilt(kDataSpecs[0], modern_alias_cache),
            "The gta_vcs.dat alias did not reuse the legacy data cache.");
        Require(legacy_cache == modern_alias_cache,
            "The two VCS DAT filenames did not share one canonical cache.");
        std::string merged = ReadText(legacy_cache);
        Require(merged.find("IDE data\\legacy_base.ide\r\n") != std::string::npos &&
                merged.find("IDE data\\legacy_overlay.ide\r\n") != std::string::npos,
            "The legacy base DAT or its higher-priority overlay was lost.");

        // When both stock names exist, the modern gta_vcs.dat base wins
        // regardless of the alias used to request the cache.
        reset_state();
        WriteText(modern_path, "IDE data\\modern_base.ide\r\n");
        WriteText(legacy_path, "IDE data\\legacy_base.ide\r\n");
        install_overlay("IDE data\\both_overlay.ide\r\n", 702);
        std::string both_cache;
        Require(EnsureDataCacheBuilt(kDataSpecs[2], both_cache),
            "The VCS DAT cache did not build when both stock aliases existed.");
        merged = ReadText(both_cache);
        Require(merged.find("IDE data\\modern_base.ide\r\n") != std::string::npos &&
                merged.find("IDE data\\legacy_base.ide\r\n") == std::string::npos &&
                merged.find("IDE data\\both_overlay.ide\r\n") != std::string::npos,
            "The shared VCS cache did not select the canonical modern stock DAT.");

        // A Mod Loader DAT overlay is sufficient to create the logical cache
        // when neither stock filename exists.
        reset_state();
        DeleteFileA(modern_path.c_str());
        DeleteFileA(legacy_path.c_str());
        install_overlay("IDE data\\overlay_only.ide\r\n", 703);
        std::string overlay_only_cache;
        Require(EnsureDataCacheBuilt(kDataSpecs[2], overlay_only_cache),
            "A gta_vc.dat Mod Loader overlay could not supply a missing stock DAT.");
        merged = ReadText(overlay_only_cache);
        Require(merged == "IDE data\\overlay_only.ide\r\n",
            "The overlay-only VCS DAT cache contains unexpected base directives.");
    } catch (...) {
        reset_state();
        if (had_modern) WriteText(modern_path, modern_backup);
        else DeleteFileA(modern_path.c_str());
        if (had_legacy) WriteText(legacy_path, legacy_backup);
        else DeleteFileA(legacy_path.c_str());
        throw;
    }

    reset_state();
    if (had_modern) WriteText(modern_path, modern_backup);
    else DeleteFileA(modern_path.c_str());
    if (had_legacy) WriteText(legacy_path, legacy_backup);
    else DeleteFileA(legacy_path.c_str());
}

void TestReadmeDatDirectiveMerge() {
    g_overlay.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_data_overlays.clear();
    g_data_states.clear();
    AcquireSRWLockExclusive(&g_readme_lock);
    g_readme_overlays.clear();
    ReleaseSRWLockExclusive(&g_readme_lock);

    const std::string readme_path = g_game_path + "mods\\readme_mod\\README.txt";
    Require(EnsureDirectoryA(g_game_path + "mods\\readme_mod"),
        "Could not create readme DAT fixture folder.");
    const std::string readme_content =
        "IMG, models\\readme_custom.img # README comment\r\n"
        "IDE data\\readme.ide\r\n"
        "COLFILE 3 data\\readme.col\r\n"
        "180 readme_ped generic PLAYER1 STAT_PLAYER player 0 anim 9 9\r\n"
        "autogyro  1 2\r\n"
        "IMG readme_custom.img\r\n"
        "  infernus, 100, 200, 0.3, 1, 2, 3, 80, 0.8, 0.9, 0.5, 5, 180, 20, 1, F, P, 10, 0.5, 0, 35, 1.0, 0.1, 0.2, 0.3, -0.2, 0.5, 0.4, 0.2, 1.5, 10000, 0x1234, 1, 2 ; trailing README comment\r\n"
        "ReadmeWeapon, INSTANT_HIT, 30.0, 150, 350, 10, 15, 80.0, 0.1, 0.8, 0.0, 0.0, 0.0, 0.0, pistol, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 108, 109, 2468, 3 # weapon README comment\r\n"
        "This is not a DAT directive.\r\n";
    WriteText(readme_path, readme_content);

    OverlayEntry readme_entry;
    readme_entry.full_path = readme_path;
    readme_entry.mod_name = "readme_mod";
    readme_entry.mod_id = 90;
    readme_entry.priority = 50;
    ReadmeOverlay readme_overlay;
    Require(ParseReadmeOverlay(readme_path, readme_entry, readme_overlay),
        "The VCS README parser rejected a file containing supported Mod Loader data entries.");
    Require(readme_overlay.dat_directives.size() == 3,
        "The VCS README parser did not normalize comma-separated DAT directives or strip inline comments.");
    Require(!readme_overlay.ide_text.empty(),
        "The VCS README parser did not recognize a valid IDE entry.");
    Require(!readme_overlay.carcols_text.empty(),
        "The VCS README parser did not recognize a valid carcols entry.");
    std::istringstream handling_readme_tokens(readme_overlay.handling_text);
    std::string handling_model;
    std::string handling_mass;
    handling_readme_tokens >> handling_model >> handling_mass;
    Require(handling_model == "infernus" && handling_mass == "100",
        "The VCS README parser did not preserve the handling entry's first data fields.");

    std::istringstream weapon_readme_tokens(readme_overlay.weapon_text);
    std::string weapon_name;
    std::string weapon_fire_type;
    std::string weapon_range;
    weapon_readme_tokens >> weapon_name >> weapon_fire_type >> weapon_range;
    Require(weapon_name == "ReadmeWeapon" && weapon_fire_type == "INSTANT_HIT" &&
            weapon_range == "30.0",
        "The VCS README parser did not preserve the weapon entry's first data fields.");

    AcquireSRWLockExclusive(&g_readme_lock);
    g_readme_overlays[NormalizeAbsolutePathKey(readme_path)] = readme_overlay;
    ReleaseSRWLockExclusive(&g_readme_lock);

    const std::string base_path = g_game_path + "data\\gta_vcs.dat";
    WriteText(base_path, "CDIMAGE models\\mainla.img\r\n");
    const std::string mod_dat_path = g_game_path + "mods\\readme_mod\\gta_vcs.dat";
    WriteText(mod_dat_path, "CDIMAGE models\\modded.img\r\n");
    OverlayEntry mod_dat;
    mod_dat.full_path = mod_dat_path;
    mod_dat.mod_name = "readme_mod";
    mod_dat.mod_id = 90;
    mod_dat.priority = 50;
    std::unordered_map<std::string, OverlayEntry> overlays;
    overlays.emplace("gta_vcs.dat#90", mod_dat);

    std::string merged_path;
    Require(BuildDataCacheLocked(kDataSpecs[0], overlays, merged_path),
        "The VCS DAT merger failed while adding readme directives.");
    const std::string merged = ReadText(merged_path);
    const std::size_t stock = merged.find("CDIMAGE models\\mainla.img");
    const std::size_t readme_pos = merged.find("CDIMAGE models\\readme_custom.img");
    const std::size_t ide = merged.find("IDE data\\readme.ide");
    const std::size_t col = merged.find("COLFILE 3 data\\readme.col");
    const std::size_t mod = merged.find("CDIMAGE models\\modded.img");
    Require(stock != std::string::npos && readme_pos != std::string::npos &&
            ide != std::string::npos && col != std::string::npos &&
            mod != std::string::npos && stock < readme_pos && readme_pos < mod &&
            readme_pos < ide && ide < col,
        "VCS DAT readme directives were not merged after stock data and before mod DAT overlays.");

    InvalidateIdeCachePaths();
    InvalidateCarcolsCachePaths();
    WriteText(g_game_path + "data\\default.ide", "cars\nend\npeds\nend\n");
    std::string ide_cache;
    Require(FindIdeCachePathA("data\\default.ide", ide_cache),
        "The VCS IDE merger did not build a cache from readme-only entries.");
    const std::string merged_ide = ReadText(ide_cache);
    Require(merged_ide.find("readme_ped") != std::string::npos,
        "VCS IDE readme entries were not merged into default.ide.");

    WriteText(g_game_path + "data\\carcols.dat",
        "col\n0, 0, 0, 0\nend\ncar\nend\n");
    std::string carcols_cache;
    Require(FindCarcolsCachePathA("data\\carcols.dat", carcols_cache),
        "The VCS carcols merger did not build a cache from readme-only entries.");
    const std::string merged_carcols = ReadText(carcols_cache);
    Require(merged_carcols.find("autogyro") != std::string::npos &&
            merged_carcols.find("3 4") == std::string::npos,
        "VCS carcols README data did not retain original std.data priority over ordinary mod files.");

    // Ordinary mod files have a higher numeric priority, but the original
    // std.data deliberately merges README stores after all ordinary files.
    const std::string priority_mod_dir = g_game_path + "mods\\readme_priority_mod\\data";
    Require(EnsureDirectoryA(priority_mod_dir),
        "Could not create README priority fixture folder.");
    const auto add_priority_overlay = [&](const char* key, const char* filename,
                                          const std::string& contents) {
        const std::string path = priority_mod_dir + "\\" + filename;
        WriteText(path, contents);
        OverlayEntry overlay;
        overlay.full_path = path;
        overlay.mod_name = "readme_priority_mod";
        overlay.mod_id = 91;
        overlay.priority = 100;
        AddOverlayCandidate(g_overlay, key, overlay);
    };
    add_priority_overlay("data\\handling.cfg", "handling.cfg",
        "infernus 999 200 0.3 1 2 3 80 0.8 0.9 0.5 5 180 20 1 F P 10 0.5 0 35 1.0 0.1 0.2 0.3 -0.2 0.5 0.4 0.2 1.5 10000 0x1234 1 2\n");
    add_priority_overlay("data\\weapon.dat", "weapon.dat",
        "ReadmeWeapon INSTANT_HIT 99.0 150 350 10 15 80.0 0.1 0.8 0.0 0.0 0.0 0.0 pistol 0.1 0.2 0.3 0.4 0.5 0.6 0.7 108 109 2468 3\n");
    add_priority_overlay("data\\carcols.dat", "carcols.dat",
        "car\nautogyro 3 4\nend\n");
    InvalidateHandlingCachePaths();
    InvalidateWeaponCachePaths();

    std::string handling_cache;
    Require(FindHandlingCachePathA("data\\handling.cfg", handling_cache),
        "The VCS handling merger did not build a cache from readme-only entries.");
    const std::string merged_handling = ReadText(handling_cache);
    Require(merged_handling.find("infernus 999") != std::string::npos &&
            merged_handling.find("infernus 100") == std::string::npos,
        "VCS handling merge did not apply original std.data dominance to the complete vehicle record.");

    std::string weapon_cache;
    Require(FindWeaponCachePathA("data\\weapon.dat", weapon_cache),
        "The VCS weapon merger did not build a cache from readme-only entries.");
    const std::string merged_weapon = ReadText(weapon_cache);
    Require(merged_weapon.find("ReadmeWeapon INSTANT_HIT 99") != std::string::npos &&
            merged_weapon.find("ReadmeWeapon INSTANT_HIT 30") == std::string::npos,
        "VCS weapon merge did not apply original std.data's first-store tie break between ordinary mod and README data.");

    Require(RemoveReadmeOverlay(readme_path),
        "Uninstalling a readme file did not remove its cached DAT directives.");
    AcquireSRWLockExclusive(&g_readme_lock);
    const bool readme_empty = g_readme_overlays.empty();
    ReleaseSRWLockExclusive(&g_readme_lock);
    Require(readme_empty, "A removed readme file remained in the VCS readme overlay index.");

    g_overlay.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_data_overlays.clear();
    g_data_states.clear();
    ClearDataDiscoveredArchiveSpecsForTests();
}

void TestDefaultDatVcsDirectives() {
    Require(EnsureDirectoryA(g_game_path + "data"), "Could not create default data fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\default\\data"),
        "Could not create default data mod folder.");

    WriteText(g_game_path + "data\\default.dat",
        "IDE DATA\\DEFAULT.IDE\r\n"
        "TEXDICTION MODELS\\GENERIC\\WHEELS.TXD\r\n"
        "TEXDICTION MODELS\\GENERIC.TXD\r\n"
        "MODELFILE MODELS\\GENERIC\\AIR_VLO.DFF\r\n"
        "MODELFILE MODELS\\GENERIC\\WHEELS.DFF\r\n"
        "COLFILE 0 MODELS\\COLL\\VEHICLES.COL\r\n"
        "COLFILE 0 MODELS\\COLL\\WEAPONS.COL\r\n"
        "PARTICLES MODELS\\PARTICLE.TXD\r\n"
        "PEDGRP DATA\\PEDGRP.DAT\r\n"
        "POPCYCLE DATA\\POPCYCLE.DAT\r\n"
        "TIMECYCLE DATA\\TIMECYC.DAT\r\n"
        "FRONTEND DATA\\FRONTEND.DAT\r\n"
        "P2DFX DATA\\P2DFX.DAT\r\n"
        "CARCOLS DATA\\CARCOLS.DAT\r\n"
        "VEHAUDIO DATA\\VEHAUDIO.DAT\r\n");

    const std::string mod_path = g_game_path + "mods\\default\\data\\default.dat";
    WriteText(mod_path,
        "IDE DATA/EXTRA.IDE\r\n"
        "TEXDICTION MODELS/EXTRA.TXD\r\n"
        "MODELFILE MODELS/EXTRA.DFF\r\n"
        "COLFILE 1 MODELS/EXTRA.COL\r\n"
        "PARTICLES MODS/PARTICLE.TXD\r\n"
        "CARCOLS MODS/CARCOLS.DAT\r\n"
        "VEHAUDIO MODS/VEHAUDIO.DAT\r\n");

    std::unordered_map<std::string, OverlayEntry> overlays;
    OverlayEntry mod;
    mod.full_path = mod_path;
    mod.mod_id = 41;
    mod.priority = 100;
    overlays.emplace("data\\default.dat#41", mod);

    std::string cache_path;
    Require(BuildDataCacheLocked(kDataSpecs[1], overlays, cache_path),
        "DEFAULT.DAT VCS directive merge failed.");

    const std::vector<char> bytes = ReadBytes(cache_path);
    const std::string merged(bytes.begin(), bytes.end());
    const std::string expected =
        "TEXDICTION models\\generic\\wheels.txd\r\n"
        "TEXDICTION models\\generic.txd\r\n"
        "TEXDICTION models\\extra.txd\r\n"
        "MODELFILE models\\generic\\air_vlo.dff\r\n"
        "MODELFILE models\\generic\\wheels.dff\r\n"
        "MODELFILE models\\extra.dff\r\n"
        "IDE data\\default.ide\r\n"
        "IDE data\\extra.ide\r\n"
        "COLFILE 0 models\\coll\\vehicles.col\r\n"
        "COLFILE 0 models\\coll\\weapons.col\r\n"
        "COLFILE 1 models\\extra.col\r\n"
        "PARTICLES models\\particle.txd\r\n"
        "PARTICLES mods\\particle.txd\r\n"
        "PEDGRP data\\pedgrp.dat\r\n"
        "POPCYCLE data\\popcycle.dat\r\n"
        "TIMECYCLE data\\timecyc.dat\r\n"
        "FRONTEND data\\frontend.dat\r\n"
        "P2DFX data\\p2dfx.dat\r\n"
        "CARCOLS data\\carcols.dat\r\n"
        "CARCOLS mods\\carcols.dat\r\n"
        "VEHAUDIO data\\vehaudio.dat\r\n"
        "VEHAUDIO mods\\vehaudio.dat\r\n";
    Require(merged == expected,
        "DEFAULT.DAT did not retain VCS directive sections, paths and COLFILE levels.");
}

void TestCustomArchiveAutoRegistration() {
    ClearDataDiscoveredArchiveSpecsForTests();
    g_overlay.clear();
    g_archive_overlays.clear();
    g_archive_states.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_data_overlays.clear();
    g_data_states.clear();

    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the VCS data fixture folder.");
    WriteText(g_game_path + "data\\gta_vcs.dat",
        "IMG models\\mainla.img\r\n"
        "IDE data\\default.ide\r\n");

    OverlayEntry directory;
    directory.full_path = g_game_path + "mods\\qaz\\custom.dir";
    directory.mod_name = "middle_mod";
    directory.mod_id = 51;
    directory.priority = 80;
    OverlayEntry image;
    image.full_path = g_game_path + "mods\\qaz\\custom.img";
    image.mod_name = "middle_mod";
    image.mod_id = 51;
    image.priority = 80;
    AddOverlayCandidate(g_overlay, "qaz\\custom.dir", directory);
    AddOverlayCandidate(g_overlay, "qaz\\custom.img", image);

    OverlayEntry alpha_directory;
    alpha_directory.full_path = g_game_path + "mods\\alpha_custom\\alpha_custom.dir";
    alpha_directory.mod_name = "alpha_mod";
    alpha_directory.mod_id = 52;
    alpha_directory.priority = 80;
    OverlayEntry alpha_image = alpha_directory;
    alpha_image.full_path = g_game_path + "mods\\alpha_custom\\alpha_custom.img";
    AddOverlayCandidate(g_overlay, "alpha_custom.dir", alpha_directory);
    AddOverlayCandidate(g_overlay, "alpha_custom.img", alpha_image);

    OverlayEntry zeta_directory;
    zeta_directory.full_path = g_game_path + "mods\\zeta_custom\\zeta_custom.dir";
    zeta_directory.mod_name = "zeta_mod";
    zeta_directory.mod_id = 53;
    zeta_directory.priority = 80;
    OverlayEntry zeta_image = zeta_directory;
    zeta_image.full_path = g_game_path + "mods\\zeta_custom\\zeta_custom.img";
    AddOverlayCandidate(g_overlay, "zeta_custom.dir", zeta_directory);
    AddOverlayCandidate(g_overlay, "zeta_custom.img", zeta_image);
    std::string parsed_directory;
    std::string parsed_image;
    std::string parsed_archive_id;
    Require(GetArchivePairInfo(
        "qaz\\custom.dir", parsed_directory, parsed_image, parsed_archive_id),
        "The custom archive directory path was not parsed.");
    Require(parsed_directory == "qaz\\custom.dir" &&
            parsed_image == "qaz\\custom.img" &&
            parsed_archive_id == "qaz\\custom",
        "The custom archive pair parser returned unexpected paths or ID.");
    const auto directory_candidates = g_overlay.find(parsed_directory);
    const auto image_candidates = g_overlay.find(parsed_image);
    Require(directory_candidates != g_overlay.end() &&
            image_candidates != g_overlay.end(),
        "The custom archive pair candidates were not stored under their normalized paths.");
    const OverlayEntry* selected_directory = nullptr;
    const OverlayEntry* selected_image = nullptr;
    Require(FindMatchingArchivePair(
        &directory_candidates->second, &image_candidates->second,
        selected_directory, selected_image),
        "The custom archive pair candidates did not match by Mod Loader ID.");
    OverlayEntry resource;
    Require(EnsureDirectoryA(g_game_path + "mods\\qaz\\custom.img"),
        "Could not create the virtual custom IMG resource fixture folder.");
    resource.full_path = g_game_path + "mods\\qaz\\custom.img\\vehicle.dff";
    WriteText(resource.full_path, "CUSTOM-IMG-VEHICLE");
    resource.mod_name = "resource_mod";
    resource.mod_id = 54;
    resource.priority = 90;
    AddOverlayCandidate(g_overlay, "qaz\\custom.img\\vehicle.dff", resource);
    AddStreamResourceCandidate(g_stream_resource_overlays, "vehicle.dff", resource);
    std::string custom_stream_archive;
    std::string custom_stream_filename;
    Require(!GetStreamArchiveForPath(
        "qaz\\custom.img\\vehicle.dff", custom_stream_archive, custom_stream_filename),
        "A custom IMG resource was classified before its archive pair was discovered.");
    DiscoverModArchivePairsFromOverlay();
    ReclassifyInstalledStreamResources();
    Require(GetStreamArchiveForPath(
        "qaz\\custom.img\\vehicle.dff", custom_stream_archive, custom_stream_filename) &&
        custom_stream_archive != parsed_archive_id &&
        custom_stream_filename == "vehicle.dff",
        "A custom IMG pair installed by a mod was not discovered before stream-resource classification.");
    const auto custom_entries = g_archive_overlays.find(custom_stream_archive);
    Require(custom_entries != g_archive_overlays.end() &&
            custom_entries->second.find("vehicle.dff") != custom_entries->second.end(),
        "A resource installed before its custom IMG pair was not migrated into the archive overlay.");
    Require(FindStreamResourceOverlay(
        g_stream_resource_overlays, "models\\vehicle.dff") != nullptr &&
        g_loose_stream_resource_overlays.find("vehicle.dff") ==
            g_loose_stream_resource_overlays.end(),
        "A resource migrated into a custom IMG archive lost its global filename priority or remained in the synthetic loose-archive index.");
    Require(!IsStockArchiveId(parsed_archive_id),
        "A custom archive was incorrectly classified as a stock archive.");
    Require(HasCustomArchiveRegistrations(),
        "The complete custom IMG pair was not discovered for automatic DAT registration.");

    std::string cache_path;
    Require(EnsureDataCacheBuilt(kDataSpecs[0], cache_path),
        "A custom IMG pair did not cause a VCS DAT cache to be generated.");
    const std::string merged = ReadText(cache_path);
    Require(merged ==
        "CDIMAGE models\\mainla.img\r\n"
        "CDIMAGE alpha_custom.img\r\n"
        "CDIMAGE qaz\\custom.img\r\n"
        "CDIMAGE zeta_custom.img\r\n"
        "CDIMAGE modloader\\.data\\cache\\vcs-stream\\vcsml_stream_54.img\r\n"
        "IDE data\\default.ide\r\n",
        "Custom IMG registrations did not follow the original Mod Loader priority/name order.");

    std::string custom_directory;
    std::string custom_image;
    std::string custom_archive_id;
    Require(GetArchivePairInfo(
        "qaz\\custom.dir", custom_directory, custom_image, custom_archive_id) &&
        custom_directory == "qaz\\custom.dir" &&
        custom_image == "qaz\\custom.img" &&
        custom_archive_id != parsed_archive_id &&
        !IsStockArchiveId(custom_archive_id),
        "The merged-DAT custom archive did not receive a stable path-specific identity.");
    Require(custom_stream_archive == custom_archive_id &&
            custom_stream_filename == "vehicle.dff",
        "The merged-DAT custom archive identity did not match the pre-game archive registration.");
    std::string rebuilt_cache_path;
    Require(BuildDataCacheLocked(kDataSpecs[0], {}, rebuilt_cache_path),
        "The VCS DAT could not be rebuilt after registering a custom archive.");
    Require(ReadText(rebuilt_cache_path).find("CDIMAGE qaz\\custom.img\r\n") != std::string::npos,
        "A second DAT build dropped the custom archive after it was discovered from the first merged DAT.");
    RemoveOverlayCandidate(g_overlay, "qaz\\custom.dir", 51);
    RemoveOverlayCandidate(g_overlay, "qaz\\custom.img", 51);
    MarkCustomArchiveDataDirty("qaz\\custom");
    const auto state = g_data_states.find("gta_vcs");
    Require(state != g_data_states.end() && state->second.dirty &&
            state->second.ready && state->second.used && state->second.restart_log_sent,
        "Removing a loaded custom IMG pair did not preserve the active cache and request a restart.");
    std::string active_cache_path;
    Require(EnsureDataCacheBuilt(kDataSpecs[0], active_cache_path) &&
            ReadText(active_cache_path) == merged,
        "The active VCS DAT cache changed before restart after custom archive removal.");

    g_overlay.clear();
    g_archive_overlays.clear();
    g_archive_states.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_data_overlays.clear();
    g_data_states.clear();
    ClearDataDiscoveredArchiveSpecsForTests();
}

void TestReclassifyResourceBackToLooseBeforeDatOpen() {
    g_overlay.clear();
    g_archive_overlays.clear();
    g_archive_states.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_directoryless_img_overlays.clear();
    g_directoryless_img_file_targets.clear();
    g_data_overlays.clear();
    g_data_states.clear();
    ClearDataDiscoveredArchiveSpecsForTests();

    OverlayEntry directory;
    directory.full_path = g_game_path + "switch.dir";
    directory.mod_name = "switch_mod";
    directory.mod_id = 80;
    directory.priority = 80;
    OverlayEntry image = directory;
    image.full_path = g_game_path + "switch.img";
    AddOverlayCandidate(g_overlay, "switch.dir", directory);
    AddOverlayCandidate(g_overlay, "switch.img", image);

    OverlayEntry resource;
    resource.full_path = g_game_path + "mods\\resource\\switch.img\\vehicle.dff";
    resource.mod_name = "resource_mod";
    resource.mod_id = 81;
    resource.priority = 90;
    AddOverlayCandidate(g_overlay, "switch.img\\vehicle.dff", resource);
    AddStreamResourceCandidate(g_stream_resource_overlays, "vehicle.dff", resource);
    AddStreamResourceCandidate(g_loose_stream_resource_overlays, "vehicle.dff", resource);

    DiscoverModArchivePairsFromOverlay();
    ReclassifyInstalledStreamResources();
    std::string archive_id;
    std::string archive_filename;
    Require(GetStreamArchiveForPath(
        "switch.img\\vehicle.dff", archive_id, archive_filename),
        "The resource was not classified inside the newly installed custom IMG pair.");
    Require(g_archive_overlays.find(archive_id) != g_archive_overlays.end() &&
            FindStreamResourceOverlay(
                g_stream_resource_overlays, "switch.img\\vehicle.dff") != nullptr &&
            g_loose_stream_resource_overlays.find("vehicle.dff") ==
                g_loose_stream_resource_overlays.end(),
        "The resource was not migrated into its custom archive while preserving global filename priority.");

    RemoveOverlayCandidate(g_overlay, "switch.dir", directory.mod_id);
    RemoveOverlayCandidate(g_overlay, "switch.img", image.mod_id);
    DiscoverModArchivePairsFromOverlay();
    ReclassifyInstalledStreamResources();

    const auto archive = g_archive_overlays.find(archive_id);
    Require(archive == g_archive_overlays.end() ||
            archive->second.find("vehicle.dff") == archive->second.end(),
        "The removed custom IMG pair retained a stale streamed-resource entry.");
    const auto loose = g_loose_stream_resource_overlays.find("vehicle.dff");
    Require(loose != g_loose_stream_resource_overlays.end() &&
            loose->second.find(resource.full_path) != loose->second.end(),
        "The resource was not returned to the loose IMG registration after its pair disappeared.");
    Require(FindStreamResourceOverlay(
        g_stream_resource_overlays, "models\\vehicle.dff") != nullptr,
        "The reclassified loose resource was not restored to filename lookup.");

    g_overlay.clear();
    g_archive_overlays.clear();
    g_archive_states.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    g_directoryless_img_overlays.clear();
    g_directoryless_img_file_targets.clear();
    g_data_overlays.clear();
    g_data_states.clear();
    ClearDataDiscoveredArchiveSpecsForTests();
}

void TestArchivePairPathMapping() {
    std::string directory;
    std::string image;
    std::string archive_id;

    Require(GetArchivePairInfo(
        "qaz\\gta3.dir", directory, image, archive_id),
        "A mod-provided gta3.dir was not recognized as an archive pair.");
    Require(directory == "models\\gta3.dir" &&
            image == "models\\gta3.img" &&
            archive_id == "gta3" && IsStockArchiveId("gta3"),
        "A mod-provided gta3 pair was not routed to the VCS engine's hardcoded stock archive.");
    Require(GetArchivePairInfo("qaz\\cuts.dir", directory, image, archive_id) &&
            directory == "anim\\cuts.dir" && image == "anim\\cuts.img" &&
            archive_id == "cuts" && IsStockArchiveId("cuts"),
        "The VCS engine's hardcoded CUTS archive pair was not registered.");
    Require(GetArchivePairInfo("qaz\\txd.dir", directory, image, archive_id) &&
            directory == "qaz\\txd.dir" && image == "qaz\\txd.img" &&
            archive_id == "qaz\\txd" && !IsStockArchiveId(archive_id),
        "A TXD IMG pair absent from this VCS installation was incorrectly assumed to be stock.");

    Require(GetArchivePairInfo(
        "qaz\\custom.img", directory, image, archive_id),
        "A custom IMG pair was not recognized.");
    Require(directory == "qaz\\custom.dir" &&
            image == "qaz\\custom.img" &&
            archive_id == "qaz\\custom",
        "An unknown archive name was incorrectly mapped to a stock archive.");

    g_overlay.clear();
    g_archive_states.clear();
    OverlayEntry mod_directory;
    mod_directory.full_path = g_game_path + "mods\\qaz\\gta3.dir";
    mod_directory.mod_id = 41;
    mod_directory.priority = 80;
    OverlayEntry mod_image;
    mod_image.full_path = g_game_path + "mods\\qaz\\gta3.img";
    mod_image.mod_id = 41;
    mod_image.priority = 80;
    AddOverlayCandidate(g_overlay, "qaz\\gta3.dir", mod_directory);
    AddOverlayCandidate(g_overlay, "qaz\\gta3.img", mod_image);

    std::string selected_path;
    Require(FindOverlayPathA("qaz\\gta3.dir", selected_path) &&
            selected_path == mod_directory.full_path,
        "A mod-provided gta3.dir was not redirected from its registered path.");
    Require(FindOverlayPathA("qaz\\gta3.img", selected_path) &&
            selected_path == mod_image.full_path,
        "The mod-provided gta3.img was not kept paired with its .dir partner.");

    g_overlay.clear();
    g_archive_states.clear();
}

void TestVirtualOverlayFilePathClassification() {
    std::string data_target;
    Require(GetDataTargetForPath("data\\gta_vcs.dat", data_target) &&
            data_target == "gta_vcs" &&
            IsVirtualOverlayFilePath("data\\gta_vcs.dat"),
        "The VCS gta_vcs.dat cache was not classified as a virtual file.");
    Require(GetDataTargetForPath("data\\default.dat", data_target) &&
            data_target == "default" &&
            IsVirtualOverlayFilePath("data\\default.dat"),
        "The default.dat cache was not classified as a virtual file.");

    const char* cache_backed_paths[] = {
        "models\\gta3.img",
        "data\\maps\\main.ide",
        "text\\american.gxt",
        "text\\custom.fxt",
        "data\\procobj.dat",
        "data\\carcols.dat",
        "data\\handling.cfg",
        "data\\pedstats.dat",
        "data\\surface.dat",
        "data\\ped.dat",
        "data\\pedgrp.dat",
        "data\\weapon.dat",
        "data\\object.dat",
        "data\\particle.cfg"
    };
    for (const char* path : cache_backed_paths) {
        Require(IsVirtualOverlayFilePath(path),
            "A cache-backed VCS overlay family was omitted from virtual file enumeration.");
    }
    Require(!IsVirtualOverlayFilePath("data\\readme.txt"),
        "An ordinary loose file was incorrectly classified as a cache-backed virtual file.");
}

void TestExtendedLengthPathHelpers() {
    const std::string short_path = "C:\\mods\\fronten1.txd";
    Require(ExtendedLengthPathA(short_path) == short_path,
        "A short ANSI path was unexpectedly extended.");

    const std::string long_path =
        "C:\\mods\\" + std::string(MAX_PATH, 'a') + "\\fronten1.txd";
    const std::string extended_path = ExtendedLengthPathA(long_path);
    Require(extended_path.compare(0, 4, "\\\\?\\") == 0 &&
            extended_path.substr(4) == long_path,
        "A long drive-letter ANSI path did not receive the extended-length prefix.");

    const std::string unc_path =
        "\\\\server\\share\\" + std::string(MAX_PATH, 'b') + "\\fronten1.txd";
    const std::string extended_unc = ExtendedLengthPathA(unc_path);
    Require(extended_unc.compare(0, 8, "\\\\?\\UNC\\") == 0 &&
            extended_unc.substr(8) == unc_path.substr(2),
        "A long UNC ANSI path did not receive the extended UNC prefix.");

    const std::wstring long_path_w =
        L"C:\\mods\\" + std::wstring(MAX_PATH, L'c') + L"\\fronten1.txd";
    const std::wstring extended_path_w = ExtendedLengthPathW(long_path_w);
    Require(extended_path_w.compare(0, 4, L"\\\\?\\") == 0 &&
            extended_path_w.substr(4) == long_path_w,
        "A long drive-letter UTF-16 path did not receive the extended-length prefix.");

    const std::string already_extended = "\\\\?\\C:\\mods\\file.txd";
    Require(ExtendedLengthPathA(already_extended) == already_extended,
        "An already extended ANSI path received a duplicate prefix.");

    std::string long_directory = g_game_path + "mods\\long_path";
    for (char segment = 'a'; segment < 'i'; ++segment) {
        long_directory += "\\" + std::string(40, segment);
    }
    Require(EnsureDirectoryA(long_directory),
        "The VFS could not create a directory tree longer than MAX_PATH.");
    const std::string long_file = long_directory + "\\fixture.bin";
    {
        std::ofstream output(ExtendedLengthPathA(long_file),
            std::ios::binary | std::ios::trunc);
        output << "long path fixture";
        output.close();
        Require(static_cast<bool>(output),
            "The VFS could not write a file through an extended-length path.");
    }
    Require(ReadText(long_file) == "long path fixture",
        "The VFS could not read a file through an extended-length path.");
}

void TestCreateFileOverlayHooks() {
    Require(EnsureDirectoryA(g_game_path + "models"),
        "Could not create game-root file-open fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\create_file_test\\models"),
        "Could not create mod file-open fixture folder.");

    const std::string mod_file =
        g_game_path + "mods\\create_file_test\\models\\fronten1.txd";
    WriteText(mod_file, "redirected VCS texture bytes");

    g_overlay.clear();
    OverlayEntry overlay;
    overlay.full_path = mod_file;
    overlay.mod_id = 71;
    overlay.priority = 80;
    AddOverlayCandidate(g_overlay, "models\\fronten1.txd", overlay);

    g_create_file_a_hook.original = reinterpret_cast<PVOID>(&CreateFileA);
    g_read_file_hook.original = reinterpret_cast<PVOID>(&ReadFile);
    HANDLE handle = HookCreateFileA(
        "models\\fronten1.txd", GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(handle != INVALID_HANDLE_VALUE,
        "CreateFileA did not open the selected loose-file overlay.");

    char bytes[64] = {};
    DWORD bytes_read = 0;
    Require(HookReadFile(handle, bytes, sizeof(bytes), &bytes_read, nullptr) != FALSE,
        "ReadFile did not read the redirected overlay handle.");
    Require(std::string(bytes, bytes_read) == "redirected VCS texture bytes",
        "CreateFileA/ReadFile returned the game-root file instead of the mod overlay.");
    CloseHandle(handle);

    g_create_file_w_hook.original = reinterpret_cast<PVOID>(&CreateFileW);
    handle = HookCreateFileW(
        L"models\\fronten1.txd", GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(handle != INVALID_HANDLE_VALUE,
        "CreateFileW did not open the selected loose-file overlay.");
    std::memset(bytes, 0, sizeof(bytes));
    bytes_read = 0;
    Require(HookReadFile(handle, bytes, sizeof(bytes), &bytes_read, nullptr) != FALSE,
        "ReadFile did not read the redirected Unicode handle.");
    Require(std::string(bytes, bytes_read) == "redirected VCS texture bytes",
        "CreateFileW/ReadFile returned the game-root file instead of the mod overlay.");
    CloseHandle(handle);

    const std::string root_file = g_game_path + "models\\root_base.txd";
    WriteText(root_file, "ROOT GAME FILE");
    OverlayEntry stale_overlay;
    stale_overlay.full_path = g_game_path + "mods\\missing\\root_base.txd";
    stale_overlay.mod_id = 72;
    stale_overlay.priority = 100;
    AddOverlayCandidate(g_overlay, "models\\root_base.txd", stale_overlay);
    handle = HookCreateFileA(
        root_file.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(handle != INVALID_HANDLE_VALUE,
        "CreateFileA did not fall back to the real game-root file after a stale mod path.");
    std::memset(bytes, 0, sizeof(bytes));
    bytes_read = 0;
    Require(HookReadFile(handle, bytes, sizeof(bytes), &bytes_read, nullptr) != FALSE &&
            std::string(bytes, bytes_read) == "ROOT GAME FILE",
        "The game-root fallback did not return the original file bytes.");
    CloseHandle(handle);

    g_create_file_a_hook.original = nullptr;
    g_create_file_w_hook.original = nullptr;
    g_read_file_hook.original = nullptr;
    AcquireSRWLockExclusive(&g_redirected_handles_lock);
    g_redirected_handles.clear();
    ReleaseSRWLockExclusive(&g_redirected_handles_lock);
    g_overlay.clear();
}

void TestFileAttributeOverlayHooks() {
    Require(EnsureDirectoryA(g_game_path + "mods\\attribute_test\\models"),
        "Could not create file-attribute overlay fixture.");
    const std::string mod_file = g_game_path + "mods\\attribute_test\\models\\fronten1.txd";
    WriteText(mod_file, "overlay texture fixture");

    g_overlay.clear();
    OverlayEntry overlay;
    overlay.full_path = mod_file;
    overlay.mod_id = 61;
    overlay.priority = 75;
    AddOverlayCandidate(g_overlay, "models\\fronten1.txd", overlay);

    g_get_file_attributes_a_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesA);
    const DWORD attributes_a = HookGetFileAttributesA("models\\fronten1.txd");
    Require(attributes_a != INVALID_FILE_ATTRIBUTES,
        "GetFileAttributesA did not resolve a loose mod overlay.");

    g_get_file_attributes_w_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesW);
    const DWORD attributes_w = HookGetFileAttributesW(L"models\\fronten1.txd");
    Require(attributes_w != INVALID_FILE_ATTRIBUTES,
        "GetFileAttributesW did not resolve a loose mod overlay.");

    g_get_file_attributes_a_hook.original = nullptr;
    g_get_file_attributes_w_hook.original = nullptr;

    g_get_file_attributes_ex_a_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesExA);
    WIN32_FILE_ATTRIBUTE_DATA information_a{};
    Require(HookGetFileAttributesExA(
        "models\\fronten1.txd", GetFileExInfoStandard, &information_a) != FALSE,
        "GetFileAttributesExA did not resolve a loose mod overlay.");

    g_get_file_attributes_ex_w_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesExW);
    WIN32_FILE_ATTRIBUTE_DATA information_w{};
    Require(HookGetFileAttributesExW(
        L"models\\fronten1.txd", GetFileExInfoStandard, &information_w) != FALSE,
        "GetFileAttributesExW did not resolve a loose mod overlay.");

    g_get_file_attributes_ex_a_hook.original = nullptr;
    g_get_file_attributes_ex_w_hook.original = nullptr;

    Require(EnsureDirectoryA(g_game_path + "models"),
        "Could not create base file-attribute fallback folder.");
    const std::string base_file = g_game_path + "models\\missing.txd";
    WriteText(base_file, "base texture fixture");
    Require(GetFileAttributesA(base_file.c_str()) != INVALID_FILE_ATTRIBUTES,
        "The base file-attribute fallback fixture was not created.");
    OverlayEntry missing_overlay;
    missing_overlay.full_path = g_game_path + "mods\\attribute_test\\models\\missing.txd";
    missing_overlay.mod_id = 62;
    missing_overlay.priority = 90;
    AddOverlayCandidate(g_overlay, "models\\missing.txd", missing_overlay);
    std::string selected_missing_path;
    Require(FindOverlayPathA(base_file.c_str(), selected_missing_path) &&
            selected_missing_path == missing_overlay.full_path,
        "The stale overlay fixture was not selected before base-file fallback.");
    std::wstring base_file_w;
    Require(AnsiToWide(base_file, base_file_w),
        "Could not convert the base fallback path to UTF-16.");

    g_get_file_attributes_a_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesA);
    Require(HookGetFileAttributesA(base_file.c_str()) != INVALID_FILE_ATTRIBUTES,
        "GetFileAttributesA did not fall back to the base file after a stale overlay path.");
    g_get_file_attributes_w_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesW);
    Require(HookGetFileAttributesW(base_file_w.c_str()) != INVALID_FILE_ATTRIBUTES,
        "GetFileAttributesW did not fall back to the base file after a stale overlay path.");

    g_get_file_attributes_ex_a_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesExA);
    WIN32_FILE_ATTRIBUTE_DATA fallback_a{};
    Require(HookGetFileAttributesExA(
        base_file.c_str(), GetFileExInfoStandard, &fallback_a) != FALSE,
        "GetFileAttributesExA did not fall back to the base file after a stale overlay path.");
    g_get_file_attributes_ex_w_hook.original =
        reinterpret_cast<PVOID>(&GetFileAttributesExW);
    WIN32_FILE_ATTRIBUTE_DATA fallback_w{};
    Require(HookGetFileAttributesExW(
        base_file_w.c_str(), GetFileExInfoStandard, &fallback_w) != FALSE,
        "GetFileAttributesExW did not fall back to the base file after a stale overlay path.");

    g_get_file_attributes_a_hook.original = nullptr;
    g_get_file_attributes_w_hook.original = nullptr;
    g_get_file_attributes_ex_a_hook.original = nullptr;
    g_get_file_attributes_ex_w_hook.original = nullptr;

    g_find_first_file_ex_a_hook.original =
        reinterpret_cast<PVOID>(&FindFirstFileExA);
    WIN32_FIND_DATAA find_data{};
    HANDLE find_handle = HookFindFirstFileExA(
        "models\\fronten1.txd", FindExInfoStandard, &find_data,
        FindExSearchNameMatch, nullptr, 0);
    Require(find_handle != INVALID_HANDLE_VALUE,
        "FindFirstFileExA did not resolve a loose mod overlay.");
    FindClose(find_handle);
    g_find_first_file_ex_a_hook.original = nullptr;
    g_overlay.clear();
}

void TestOverlayPriorityAndFallback() {
    OverlayMap overlays;
    OverlayEntry low;
    low.mod_id = 1;
    low.priority = 25;
    low.full_path = g_game_path + "mods\\low\\shared.txd";
    OverlayEntry high;
    high.mod_id = 2;
    high.priority = 90;
    high.full_path = g_game_path + "mods\\high\\shared.txd";
    AddOverlayCandidate(overlays, "models\\shared.txd", low);
    AddOverlayCandidate(overlays, "models\\shared.txd", high);
    auto selected = overlays.find("models\\shared.txd");
    Require(selected != overlays.end(), "Overlay candidates were not retained.");
    const OverlayEntry* winner = FindBestOverlay(selected->second);
    Require(winner && winner->mod_id == 2,
        "The higher-priority mod did not win the resource conflict.");
    RemoveOverlayCandidate(overlays, "models\\shared.txd", 2);
    selected = overlays.find("models\\shared.txd");
    Require(selected != overlays.end(), "Removing the winner discarded the fallback.");
    winner = FindBestOverlay(selected->second);
    Require(winner && winner->mod_id == 1,
        "Uninstalling the winner did not restore the next-highest-priority mod.");
}

void TestModLoaderPriorityTieOrder() {
    const char mod_file_path[] = "modloader\\zeta_mod\\models\\shared.txd";
    modloader_file_t file{};
    file.buffer = mod_file_path;
    file.pos_eos = static_cast<std::uint8_t>(sizeof(mod_file_path) - 1);
    file.pos_filedir = static_cast<std::uint8_t>(std::strlen("modloader\\zeta_mod\\"));
    Require(GetModNameFromFile(&file) == "zeta_mod",
        "The VCS filesystem plugin did not extract the original Mod Loader mod-folder name.");
    modloader_file_t extended_file = file;
    extended_file.pos_eos = 0;
    extended_file._rsv1 = MODLOADER_FILE_EXTENDED_PATH_FLAG |
        static_cast<std::uint32_t>(std::strlen("modloader\\zeta_mod\\"));
    Require(GetModNameFromFile(&extended_file) == "zeta_mod",
        "The VCS extended-path ABI did not preserve the original Mod Loader mod-folder name.");

    OverlayCandidates candidates;
    OverlayEntry alpha;
    alpha.full_path = g_game_path + "modloader\\alpha_mod\\shared.txd";
    alpha.mod_name = "alpha_mod";
    alpha.mod_id = 1;
    alpha.priority = 50;
    OverlayEntry zeta;
    zeta.full_path = g_game_path + "modloader\\zeta_mod\\shared.txd";
    zeta.mod_name = "zeta_mod";
    zeta.mod_id = 2;
    zeta.priority = 50;
    Require(GetEffectiveModPriority("", 100) == 0 &&
            GetEffectiveModPriority("zeta_mod", 10) == 10,
        "Game-root files were not assigned lower priority than files managed by Mod Loader.");
    OverlayEntry root_file;
    root_file.full_path = g_game_path + "z_root_shared.txd";
    root_file.mod_id = 0;
    root_file.priority = GetEffectiveModPriority("", 100);
    candidates.emplace(alpha.mod_id, alpha);
    candidates.emplace(zeta.mod_id, zeta);
    candidates.emplace(root_file.mod_id, root_file);
    const OverlayEntry* winner = FindBestOverlay(candidates);
    Require(winner && winner->mod_id == 2,
        "Equal-priority overlay selection did not follow the original core's mod-name ordering or prefer modloader files over root files.");

    StreamResourceCandidates stream_candidates;
    stream_candidates.emplace(alpha.full_path, alpha);
    stream_candidates.emplace(zeta.full_path, zeta);
    stream_candidates.emplace(root_file.full_path, root_file);
    winner = FindBestStreamResourceCandidate(stream_candidates);
    Require(winner && winner->mod_id == 2,
        "Equal-priority streamed-resource selection did not follow the original core's mod-name ordering or prefer modloader files over root files.");

    OverlayCandidates archive_directories;
    OverlayCandidates archive_images;
    OverlayEntry alpha_directory = alpha;
    alpha_directory.full_path = g_game_path + "modloader\\alpha_mod\\mainla.dir";
    OverlayEntry alpha_image = alpha_directory;
    alpha_image.full_path = g_game_path + "modloader\\alpha_mod\\mainla.img";
    OverlayEntry zeta_directory = zeta;
    zeta_directory.full_path = g_game_path + "modloader\\zeta_mod\\mainla.dir";
    OverlayEntry zeta_image = zeta_directory;
    zeta_image.full_path = g_game_path + "modloader\\zeta_mod\\mainla.img";
    archive_directories.emplace(alpha_directory.mod_id, alpha_directory);
    archive_directories.emplace(zeta_directory.mod_id, zeta_directory);
    archive_images.emplace(alpha_image.mod_id, alpha_image);
    archive_images.emplace(zeta_image.mod_id, zeta_image);
    const OverlayEntry* selected_directory = nullptr;
    const OverlayEntry* selected_image = nullptr;
    Require(FindMatchingArchivePair(
        &archive_directories, &archive_images, selected_directory, selected_image) &&
        selected_directory && selected_image && selected_directory->mod_id == 2 &&
        selected_image->mod_id == 2,
        "Equal-priority whole-archive pairs did not follow the original core's mod-name ordering.");
}

// Keep this fixture above TestStreamFilenamePriorityAcrossPaths, which invokes it.
int g_test_txd_load_slot = -1;
std::string g_test_txd_load_path;

bool __fastcall FakeTxdLoadFromPath(int txd_slot, const char* path) {
    g_test_txd_load_slot = txd_slot;
    g_test_txd_load_path = path ? path : "";
    return true;
}

void ClearLoadedTxdSlotsForTests() {
    AcquireSRWLockExclusive(&g_loaded_txd_lock);
    g_loaded_txd_slots.clear();
    ReleaseSRWLockExclusive(&g_loaded_txd_lock);
}

bool IsLoadedTxdSlotForTests(
    int slot, const std::string& logical_path, const std::string& resolved_path) {
    AcquireSRWLockShared(&g_loaded_txd_lock);
    const auto found = g_loaded_txd_slots.find(slot);
    const bool matches = found != g_loaded_txd_slots.end() &&
        found->second.logical_path == logical_path &&
        found->second.resolved_path == resolved_path;
    ReleaseSRWLockShared(&g_loaded_txd_lock);
    return matches;
}

bool IsLoadedTxdRestartSentForTests(int slot) {
    AcquireSRWLockShared(&g_loaded_txd_lock);
    const auto found = g_loaded_txd_slots.find(slot);
    const bool sent = found != g_loaded_txd_slots.end() &&
        found->second.restart_log_sent;
    ReleaseSRWLockShared(&g_loaded_txd_lock);
    return sent;
}

void TestStreamFilenamePriorityAcrossPaths() {
    g_overlay.clear();
    g_stream_resource_overlays.clear();
    ClearLoadedTxdSlotsForTests();

    OverlayEntry exact;
    exact.full_path = g_game_path + "modloader\\exact_path\\models\\shared.txd";
    exact.mod_name = "exact_path";
    exact.mod_id = 101;
    exact.priority = 40;
    AddOverlayCandidate(g_overlay, "models\\shared.txd", exact);

    OverlayEntry streamed;
    streamed.full_path = g_game_path + "modloader\\streamed_folder\\shared.txd";
    streamed.mod_name = "streamed_folder";
    streamed.mod_id = 102;
    streamed.priority = 90;
    AddStreamResourceCandidate(g_stream_resource_overlays, "shared.txd", streamed);

    std::string selected_path;
    Require(FindOverlayPathA("models\\shared.txd", selected_path) &&
            selected_path == streamed.full_path,
        "A lower-priority exact-path overlay shadowed a higher-priority filename-based stream resource.");

    InterlockedExchangePointer(&g_txd_load_from_path_trampoline,
        reinterpret_cast<PVOID>(&FakeTxdLoadFromPath));
    g_test_txd_load_slot = -1;
    g_test_txd_load_path.clear();
    Require(HookTxdLoadFromPath(7, "models\\shared.txd") &&
            g_test_txd_load_slot == 7 &&
            g_test_txd_load_path == streamed.full_path,
        "The VCS TXD loader hook did not use the higher-priority stream overlay.");
    Require(IsLoadedTxdSlotForTests(
                7, "models\\shared.txd", streamed.full_path),
        "The TXD loader hook did not record the successfully loaded slot and resolved path.");

    exact.priority = 100;
    AddOverlayCandidate(g_overlay, "models\\shared.txd", exact);
    Require(FindOverlayPathA("models\\shared.txd", selected_path) &&
            selected_path == exact.full_path,
        "A higher-priority exact-path overlay did not beat a lower-priority filename-based stream resource.");

    Require(HookTxdLoadFromPath(8, "models\\shared.txd") &&
            g_test_txd_load_slot == 8 &&
            g_test_txd_load_path == exact.full_path,
        "The VCS TXD loader hook did not honor the higher-priority exact-path overlay.");
    Require(IsLoadedTxdSlotForTests(
                8, "models\\shared.txd", exact.full_path),
        "The TXD loader hook did not update the recorded path when a slot loaded a replacement dictionary.");

    Require(HookTxdLoadFromPath(9, "models\\unmodded.txd") &&
            g_test_txd_load_slot == 9 &&
            g_test_txd_load_path == "models\\unmodded.txd",
        "The VCS TXD loader hook changed a path with no matching overlay.");
    InterlockedExchangePointer(&g_txd_load_from_path_trampoline, nullptr);
    g_test_txd_load_slot = -1;
    g_test_txd_load_path.clear();

    g_overlay.clear();
    g_stream_resource_overlays.clear();
    ClearLoadedTxdSlotsForTests();
}

void TestLoadedTxdOverlayChangeTracking() {
    Require(MayAffectLoadedTxd("models\\fronten1.txd"),
        "A loose TXD change was not classified as affecting loaded dictionaries.");
    Require(MayAffectLoadedTxd("models\\mainla.img") &&
            MayAffectLoadedTxd("models\\mainla.dir"),
        "A stock IMG pair change was not classified as potentially affecting loaded TXDs.");
    Require(!MayAffectLoadedTxd("models\\vehicle.dff") &&
            !MayAffectLoadedTxd("data\\gta_vcs.dat") &&
            !MayAffectLoadedTxd("audio\\radio.mp3"),
        "An unrelated model, DAT or audio file triggered loaded-TXD rechecks.");

    g_overlay.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
    ClearLoadedTxdSlotsForTests();

    const std::string low_path =
        g_game_path + "modloader\\loaded_txd_low\\fronten1.txd";
    const std::string high_path =
        g_game_path + "modloader\\loaded_txd_high\\fronten1.txd";
    Require(EnsureDirectoryA(g_game_path + "modloader\\loaded_txd_low") &&
            EnsureDirectoryA(g_game_path + "modloader\\loaded_txd_high"),
        "Could not create loaded-TXD tracking fixture folders.");
    WriteText(low_path, "LOW TXD");
    WriteText(high_path, "HIGH TXD");

    OverlayEntry low;
    low.full_path = low_path;
    low.mod_name = "loaded_txd_low";
    low.mod_id = 801;
    low.priority = 40;
    AddStreamResourceCandidate(g_stream_resource_overlays, "fronten1.txd", low);

    std::string selected_path;
    Require(FindOverlayPathA("models\\fronten1.txd", selected_path) &&
            selected_path == low_path,
        "The loaded-TXD tracking fixture did not select its initial overlay.");
    RecordLoadedTxd(41, "models\\fronten1.txd", selected_path.c_str());
    CheckLoadedTxdOverlayChanges();
    Require(!IsLoadedTxdRestartSentForTests(41),
        "An unchanged loaded TXD was incorrectly marked as requiring restart.");

    OverlayEntry high = low;
    high.full_path = high_path;
    high.mod_name = "loaded_txd_high";
    high.mod_id = 802;
    high.priority = 100;
    AddStreamResourceCandidate(g_stream_resource_overlays, "fronten1.txd", high);
    CheckLoadedTxdOverlayChanges();
    Require(IsLoadedTxdRestartSentForTests(41),
        "Changing the selected overlay for an already loaded TXD did not flag restart.");

    ClearLoadedTxdSlotsForTests();
    g_stream_resource_overlays.clear();
    AddStreamResourceCandidate(g_stream_resource_overlays, "fronten1.txd", high);
    RecordLoadedTxd(42, "models\\fronten1.txd", high_path.c_str());
    MarkLoadedTxdContentChanged("models\\fronten1.txd", high_path);
    Require(IsLoadedTxdRestartSentForTests(42),
        "Modifying the selected loaded TXD in place did not flag restart.");

    ClearLoadedTxdSlotsForTests();
    g_stream_resource_overlays.clear();
    AddStreamResourceCandidate(g_stream_resource_overlays, "fronten1.txd", low);
    AddStreamResourceCandidate(g_stream_resource_overlays, "fronten1.txd", high);
    RecordLoadedTxd(43, "models\\fronten1.txd", high_path.c_str());
    MarkLoadedTxdContentChanged("models\\fronten1.txd", low_path);
    Require(!IsLoadedTxdRestartSentForTests(43),
        "Changing a shadowed lower-priority TXD incorrectly flagged the loaded dictionary.");

    ClearLoadedTxdSlotsForTests();
    g_overlay.clear();
    g_stream_resource_overlays.clear();
    g_loose_stream_resource_overlays.clear();
}

void TestVcsStreamResourceClassification() {
    using modloader::vcs_x64::ClassifyStreamResourcePath;
    using modloader::vcs_x64::StreamResourceType;

    Require(ClassifyStreamResourcePath("car.dff") == StreamResourceType::Model,
        "A root-level DFF was not recognized as a loose model resource.");
    Require(ClassifyStreamResourcePath("xyz\\car.dff") == StreamResourceType::Model,
        "A DFF in an arbitrary xyz directory was not recognized.");
    Require(ClassifyStreamResourcePath("models\\custom\\vehicle.txd") ==
        StreamResourceType::TextureDictionary,
        "A TXD in an arbitrary nested directory was not recognized.");
    Require(ClassifyStreamResourcePath("collision.col") == StreamResourceType::Collision,
        "A root-level COL was not recognized as a collision resource.");
    Require(ClassifyStreamResourcePath("anim\\custom.ifp") == StreamResourceType::Animation,
        "A loose IFP was not recognized as an animation resource.");
    Require(ClassifyStreamResourcePath("animations\\custom.anim") == StreamResourceType::Animation,
        "A VCS standalone .anim file was not recognized as an animation resource.");
    Require(ClassifyStreamResourcePath("models\\custom.img") == StreamResourceType::ImgArchive,
        "A custom IMG archive was not recognized by extension.");
    Require(ClassifyStreamResourcePath("ped.ifp") == StreamResourceType::PedAnimation,
        "ped.ifp did not retain its dedicated upstream behaviour.");
    Require(ClassifyStreamResourcePath("xyz\\readme.txt") == StreamResourceType::None,
        "An unrelated TXT file was incorrectly classified as a stream resource.");
    Require(ClassifyStreamResourcePath("scripts\\main.scm") == StreamResourceType::None,
        "SCM was incorrectly classified as an IMG stream resource instead of using std.scm filename routing.");
    // The upstream std.stream recognizes nodes%d.dat, IPL, RRR and streamed
    // SCM only for San Andreas. Its GetResTypeFromExtension gates those types
    // behind gvm.IsSA(); they are not generic VCS resources and must stay out
    // of the VCS x64 classifier unless a VCS-specific engine path is proven.
    Require(ClassifyStreamResourcePath("data\\nodes0.dat") == StreamResourceType::None &&
        ClassifyStreamResourcePath("data\\nodes12.dat") == StreamResourceType::None,
        "San Andreas nodes%d.dat streaming was incorrectly enabled for VCS.");
    Require(ClassifyStreamResourcePath("data\\map.ipl") == StreamResourceType::None,
        "San Andreas streamed IPL was enabled without a verified VCS-specific behaviour.");
    Require(ClassifyStreamResourcePath("recordings\\carrec000.rrr") == StreamResourceType::None,
        "San Andreas vehicle recording streaming was incorrectly enabled for VCS.");
    Require(ClassifyStreamResourcePath("scripts\\main.scm") == StreamResourceType::None,
        "SCM was incorrectly classified as an IMG stream resource instead of using std.scm filename routing.");
    Require(ClassifyStreamResourcePath("data\\gta_vcs.dat") == StreamResourceType::None,
        "A VCS game DAT was incorrectly classified as a streamed nodes resource.");
}

void TestCleoScriptsRemainDistinctFromGenericInstallation() {
    std::string key;
    Require(GetNamedFileOverlayKey("CLEO\\mission.cm", key) &&
        key == "cm\\mission.cm",
        "A CLEO custom mission lost its filename-based path lookup key.");
    Require(GetNamedFileOverlayKey("CLEO\\script.cs", key) &&
        key == "cs\\script.cs",
        "A CLEO script lost its filename-based path lookup key.");
    Require(GetNamedFileOverlayKey("CLEO\\script.cs3", key) &&
        key == "cs3\\script.cs3" &&
        GetNamedFileOverlayKey("CLEO\\script.cs4", key) &&
        key == "cs4\\script.cs4" &&
        GetNamedFileOverlayKey("CLEO\\script.cs5", key) &&
        key == "cs5\\script.cs5",
        "A versioned CLEO script lost its original std.asi path lookup key.");
    Require(IsUnsupportedBinaryOrScriptPath("CLEO\\script.cs") &&
        IsUnsupportedBinaryOrScriptPath("CLEO\\script.cs3") &&
        IsUnsupportedBinaryOrScriptPath("CLEO\\script.cs4") &&
        IsUnsupportedBinaryOrScriptPath("CLEO\\script.cs5") &&
        IsUnsupportedBinaryOrScriptPath("CLEO\\mission.cm"),
        "A CLEO script was incorrectly claimed for generic file installation instead of a CLEO-aware runtime.");
    Require(GetNamedFileOverlayKey("scripts\\main.scm", key) &&
        key == "scm\\main.scm",
        "The standard std.scm main mission override was incorrectly disabled.");
}

void TestStandardMoviesFxAndSpritesRouting() {
    std::string filename;
    std::string key;

    Require(GetLooseStreamResourceName("models\\txd\\scriptdict.txd", filename) &&
        filename == "scriptdict.txd",
        "std.sprites script dictionaries under models/txd were not routed through the TXD stream overlay.");
    Require(GetLooseStreamResourceName("models/txd/short_01.txd", filename) &&
        filename == "short_01.txd",
        "std.sprites TXD lookup did not accept the original 1-8 character dictionary naming pattern.");

    Require(GetNamedFileOverlayKey("movies\\logo.mpg", key) &&
        key == "mpg\\logo.mpg",
        "The original std.movies logo.mpg override was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\gtatitles.mpg", key) &&
        key == "mpg\\gtatitles.mpg",
        "The original std.movies gtatitles.mpg override was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\gtatitlesger.mpg", key) &&
        key == "mpg\\gtatitlesger.mpg",
        "The original std.movies German title movie override was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\logow.mpg", key) &&
        key == "mpg\\logow.mpg",
        "The VCS wide logo movie override was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\gtatitlesw.mpg", key) &&
        key == "mpg\\gtatitlesw.mpg",
        "The VCS wide title movie override was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\gtatitlesgerw.mpg", key) &&
        key == "mpg\\gtatitlesgerw.mpg",
        "The VCS wide German title movie override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\movie.dat", key) &&
        key == "dat\\movie.dat",
        "The VCS movie.dat control file was not recognized as a standard data override.");
    Require(GetNamedFileOverlayKey("data\\fonts_pol.dat", key) &&
        key == "dat\\fonts_pol.dat",
        "The VCS localized Polish font data file was not recognized.");
    const char* const vcs_data_names[] = {
        "animviewer.dat", "caps.dat", "carcols_s.dat", "chinese.dat",
        "empire.dat", "fistfite.dat", "flight.dat", "fonts.dat",
        "fonts_pes.dat", "fonts_por.dat", "fonts_ru.dat", "fonts_slk.dat",
        "fonts_ua.dat", "pedcols.dat", "placgrp.dat", "texturefx.dat",
        "timecyc.dat", "timecycpsp.dat", "water.dat", "waterpro.dat"
    };
    for (const char* name : vcs_data_names) {
        const std::string path = std::string("data\\") + name;
        const std::string expected = std::string("dat\\") + name;
        Require(GetNamedFileOverlayKey(path, key) && key == expected,
            "A VCS executable-backed DAT filename was not routed by filename.");
    }
    Require(GetNamedFileOverlayKey("data\\paths\\spath17.dat", key) &&
        key == "dat\\spath17.dat",
        "The numbered VCS path data file was not recognized by filename.");
    Require(GetNamedFileOverlayKey("movies\\custom.bik", key) &&
        key == "bik\\custom.bik",
        "The VCS Bink movie extension was not routed through the movie overlay.");
    Require(GetNamedFileOverlayKey("movies\\custom.bk2", key) &&
        key == "bk2\\custom.bk2",
        "The VCS BK2 movie extension was not routed through the movie overlay.");
    Require(!GetNamedFileOverlayKey("movies\\unrelated.mpg", key),
        "An unrelated MPG file was incorrectly claimed by std.movies.");

    Require(GetNamedFileOverlayKey("models\\effects.fxp", key) &&
        key == "fxp\\effects.fxp",
        "The original std.fx effects.fxp override was not recognized.");
    Require(GetNamedFileOverlayKey("models\\player.bmp", key) &&
        key == "bmp\\player.bmp",
        "The original std.fx player.bmp override was not recognized.");
    Require(!GetNamedFileOverlayKey("models\\unrelated.fxp", key),
        "An unrelated FXP file was incorrectly claimed by std.fx.");
    Require(!GetNamedFileOverlayKey("models\\unrelated.bmp", key),
        "An unrelated BMP file was incorrectly claimed by std.fx.");
}

void TestLooseStreamResourceFilenameLookup() {
    std::string filename;
    Require(GetLooseStreamResourceName("fronten1.txd", filename) &&
        filename == "fronten1.txd",
        "A root-level loose TXD did not retain its filename lookup key.");
    Require(GetLooseStreamResourceName("xyz\\fronten1.txd", filename) &&
        filename == "fronten1.txd",
        "A loose TXD inside an arbitrary mod folder was incorrectly keyed by its folder.");
    Require(GetLooseStreamResourceName("models\\custom\\fronten1.txd", filename) &&
        filename == "fronten1.txd",
        "A nested loose TXD did not use the upstream filename lookup key.");
    Require(GetLooseStreamResourceName("models/custom/fronten1.txd", filename) &&
        filename == "fronten1.txd",
        "A loose streamed resource using forward-slash separators did not use its filename lookup key.");
    Require(GetLooseStreamResourceName("models\\mainla.img\\fronten1.txd", filename) &&
        filename == "fronten1.txd",
        "A streamed resource inside an IMG-named folder did not retain upstream filename lookup.");
    Require(GetLooseStreamResourceName("models\\mainla.img\\ped.ifp", filename) &&
        filename == "ped.ifp",
        "The dedicated ped.ifp override was not retained inside an IMG-named folder.");
    Require(GetLooseStreamResourceName("animations\\custom.anim", filename) &&
        filename == "custom.anim",
        "A standalone VCS .anim resource did not use its filename lookup key.");

    StreamResourceOverlayMap overlays;
    OverlayEntry low;
    low.mod_id = 1;
    low.priority = 20;
    low.full_path = g_game_path + "modloader\\xyz\\fronten1.txd";
    OverlayEntry high;
    high.mod_id = 2;
    high.priority = 90;
    high.full_path = g_game_path + "modloader\\other\\fronten1.txd";
    OverlayEntry high_same_mod_duplicate = high;
    high_same_mod_duplicate.full_path =
        g_game_path + "modloader\\z_other_archive\\fronten1.txd";
    AddStreamResourceCandidate(overlays, "fronten1.txd", low);
    AddStreamResourceCandidate(overlays, "fronten1.txd", high);
    AddStreamResourceCandidate(overlays, "fronten1.txd", high_same_mod_duplicate);
    // Windows paths and the game's model-name lookup are case-insensitive.
    OverlayEntry uppercase;
    uppercase.mod_id = 3;
    uppercase.priority = 95;
    uppercase.full_path = g_game_path + "modloader\\uppercase\\FRONTEN1.TXD";
    AddStreamResourceCandidate(overlays, "FRONTEN1.TXD", uppercase);
    const OverlayEntry* case_selected =
        FindStreamResourceOverlay(overlays, "models\\mainla.img\\fronten1.txd");
    Require(case_selected && case_selected->mod_id == 3,
        "Streamed-resource filename matching was case-sensitive.");
    RemoveStreamResourceCandidate(overlays, "fronten1.txd", uppercase.full_path);
    const OverlayEntry* selected =
        FindStreamResourceOverlay(overlays, "models\\fronten1.txd");
    Require(selected && selected->mod_id == 2 &&
            selected->full_path == high_same_mod_duplicate.full_path,
        "Loose streamed-resource lookup did not preserve and deterministically select same-mod filename duplicates.");
    selected = FindStreamResourceOverlay(overlays, "models\\mainla.img\\fronten1.txd");
    Require(selected && selected->mod_id == 2,
        "A loose streamed resource inside an IMG-named folder did not use upstream filename lookup.");
    RemoveStreamResourceCandidate(
        overlays, "fronten1.txd", high_same_mod_duplicate.full_path);
    selected = FindStreamResourceOverlay(overlays, "models\\fronten1.txd");
    Require(selected && selected->full_path == high.full_path,
        "Removing one duplicate stream resource also removed another file from the same mod.");
    RemoveStreamResourceCandidate(overlays, "fronten1.txd", high.full_path);
    selected = FindStreamResourceOverlay(overlays, "models\\fronten1.txd");
    Require(selected && selected->mod_id == 1,
        "Loose streamed-resource lookup did not restore the next filename match.");
}

void TestVcsExtendedStandardDataMergers() {
    std::string merged;

    const std::vector<std::string> surface_audio_sources = {
        "ASPHALT 1 0 0 0 0 0 0 0 0\n",
        "ASPHALT 0 1 0 0 0 0 0 0 0\n"
    };
    Require(vcs_surfaceaudio_merge::MergeTexts(surface_audio_sources, merged),
        "The VCS surface-audio data merger rejected a valid record.");
    Require(merged.find("ASPHALT") != std::string::npos &&
            merged.find("0 1 0 0 0 0 0 0 0") != std::string::npos,
        "The VCS surface-audio merger did not apply the higher-priority keyed record.");

    const std::vector<std::string> surface_info_sources = {
        "ASPHALT asphalt 1.0 2.0 a b 1 2 3 4 5 6 7 8 9 0 a b c d e f g h i j k l m n o p q r s c\n",
        "ASPHALT concrete 3.0 4.0 x y z y x w v u t s r q p o n m l k j i h g f e d c b a 9 8 7 z\n"
    };
    Require(vcs_surfaceinfo_merge::MergeTexts(surface_info_sources, merged),
        "The VCS surface-info data merger rejected a valid record.");
    Require(merged.find("concrete") != std::string::npos &&
            merged.find("asphalt") == std::string::npos,
        "The VCS surface-info merger did not replace the record by its surface key.");

    const std::vector<std::string> surface_audio_without_stock = {
        "ASPHALT 1 0 0 0 0 0 0 0 0\n",
        "ASPHALT 0 1 0 0 0 0 0 0 0\n"
    };
    Require(vcs_surfaceaudio_merge::MergeTexts(
            surface_audio_without_stock, merged, vcs_data_dominance::kNoSource),
        "The VCS surface-audio merger rejected custom stores without a stock file.");
    Require(merged.find("0 1 0 0 0 0 0 0 0") != std::string::npos &&
            merged.find("1 0 0 0 0 0 0 0 0") == std::string::npos,
        "The surface-audio merger did not clone the first custom store without stock data.");

    const std::string surface_info_a =
        "ASPHALT asphalt 1.0 2.0 a b 1 2 3 4 5 6 7 8 9 0 a b c d e f g h i j k l m n o p q r s c\n";
    const std::string surface_info_b =
        "ASPHALT concrete 3.0 4.0 x y z y x w v u t s r q p o n m l k j i h g f e d c b a 9 8 7 z\n";
    const std::vector<std::string> surface_info_without_stock = {
        surface_info_a, surface_info_b
    };
    Require(vcs_surfaceinfo_merge::MergeTexts(
            surface_info_without_stock, merged, vcs_data_dominance::kNoSource),
        "The VCS surface-info merger rejected custom stores without a stock file.");
    Require(merged.find("concrete") != std::string::npos &&
            merged.find("asphalt") == std::string::npos,
        "The surface-info merger did not clone the first custom store without stock data.");

    const std::vector<std::string> procedural_object_sources = {
        "object_a model_a 1 2 3 4 5 6 7 8 9 10 11 12\n",
        "object_b model_b 1 2 3 4 5 6 7 8 9 10 11 12\n"
    };
    Require(vcs_procobj_merge::MergeTexts(procedural_object_sources, merged),
        "The VCS procedural-object data merger rejected valid records.");
    Require(merged.find("object_a") != std::string::npos &&
            merged.find("object_b") != std::string::npos,
        "The VCS procedural-object merger did not retain unique records from both sources.");
}

void TestVcsExtendedDataMergeCache() {
    const std::string base_path = g_game_path + "data\\surfaceaudio.dat";
    const std::string mod_path =
        g_game_path + "modloader\\surface_audio_mod\\surfaceaudio.dat";
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the VCS surface-audio base directory.");
    Require(EnsureDirectoryA(g_game_path + "modloader\\surface_audio_mod"),
        "Could not create the VCS surface-audio mod directory.");
    WriteText(base_path, "ASPHALT 1 0 0 0 0 0 0 0 0\n");
    WriteText(mod_path, "ASPHALT 0 1 0 0 0 0 0 0 0\n");

    OverlayEntry overlay;
    overlay.full_path = mod_path;
    overlay.mod_name = "surface_audio_mod";
    overlay.mod_id = 9010;
    overlay.priority = 90;
    AddNamedFileCandidate(g_named_file_overlays, "surfaceaudio.dat", overlay);

    AcquireSRWLockExclusive(&g_extended_data_cache_lock);
    g_extended_data_cache_paths.clear();
    ++g_extended_data_cache_generation;
    ReleaseSRWLockExclusive(&g_extended_data_cache_lock);

    std::string redirected_path;
    Require(FindOverlayPathA("DATA\\SURFACEAUDIO.DAT", redirected_path),
        "The VCS SURFACEAUDIO.DAT file was not redirected through its keyed merge cache.");
    const std::string merged = ReadText(redirected_path);
    Require(merged.find("ASPHALT") != std::string::npos &&
            merged.find("0 1 0 0 0 0 0 0 0") != std::string::npos &&
            merged.find("1 0 0 0 0 0 0 0 0") == std::string::npos,
        "The VCS SURFACEAUDIO.DAT cache did not apply the higher-priority keyed record.");

    // Extended standard data is not a README: valid mod files may exceed the
    // README parser's historical 60 KB safety bound.
    std::string large_overlay;
    for (int i = 0; i < 5000; ++i) {
        large_overlay += "SURFACE_" + std::to_string(i) +
            " 1 0 0 0 0 0 0 0 0\n";
    }
    Require(large_overlay.size() > 60000,
        "The large extended-data fixture did not exceed the README size limit.");
    WriteText(mod_path, large_overlay);
    InvalidateExtendedDataCachePaths();
    Require(FindOverlayPathA("data\\surfaceaudio.dat", redirected_path),
        "The VCS surface-audio merger rejected a valid extended data overlay larger than 60 KB.");
    const std::string large_merged = ReadText(redirected_path);
    Require(large_merged.find("SURFACE_4999 ") != std::string::npos,
        "The VCS surface-audio merger silently dropped records from a large mod data file.");

    RemoveNamedFileCandidate(
        g_named_file_overlays, "surfaceaudio.dat", overlay.mod_id);
    InvalidateExtendedDataCachePaths();
}

void TestVcsViceGxtCodecAndFxtInjection() {
    using namespace modloader::vcs_x64;

    ViceGxtFile original;
    ViceGxtTable main;
    main.name = "MAIN";
    main.entries.push_back({"HELLO", {'S', 'T', 'O', 'C', 'K'}});
    main.entries.push_back({"WORLD", {'W', 'O', 'R', 'L', 'D'}});
    original.tables.push_back(main);

    ViceGxtTable mission;
    mission.name = "MISSION";
    mission.entries.push_back({"MIS01", {'M', 'I', 'S', 'S', 'I', 'O', 'N'}});
    original.tables.push_back(mission);

    std::vector<std::uint8_t> encoded;
    std::string error;
    if (!WriteViceGxt(original, encoded, &error))
        throw std::runtime_error(
            "Could not write a synthetic VCS Vice-format GXT fixture: " + error);

    ViceGxtFile parsed;
    Require(ParseViceGxt(encoded, parsed, &error),
        "Could not parse a synthetic VCS Vice-format GXT fixture.");
    Require(parsed.tables.size() == 2 &&
            parsed.tables[0].name == "MAIN" &&
            parsed.tables[1].name == "MISSION",
        "VCS GXT round-trip did not preserve the MAIN and auxiliary tables.");

    std::vector<ViceGxtTextEntry> fxt_entries;
    Require(ParseFxtText(
        "HELLO Replaced text # inline comment\n"
        "NEWKEY Added by FXT\n"
        "LONGKEYS Truncated to seven\n"
        "# full-line comment\n"
        "INVALIDWITHOUTVALUE\n",
        fxt_entries, &error),
        "The original std.text FXT line parser rejected a valid input file.");
    Require(fxt_entries.size() == 3 &&
            fxt_entries[0].key == "HELLO" &&
            fxt_entries[1].key == "NEWKEY" &&
            fxt_entries[2].key == "LONGKEY",
        "The VCS FXT parser did not preserve key normalization and seven-byte hashing.");

    MergeFxtIntoViceGxt(parsed, fxt_entries);
    std::vector<std::uint8_t> merged_bytes;
    Require(WriteViceGxt(parsed, merged_bytes, &error),
        "Could not write a VCS GXT file with injected FXT entries.");

    ViceGxtFile merged;
    Require(ParseViceGxt(merged_bytes, merged, &error),
        "Could not re-open the VCS GXT file after FXT injection.");
    const auto find_text = [](const ViceGxtTable& table, const char* key)
        -> const ViceGxtTextEntry* {
        const auto found = std::find_if(table.entries.begin(), table.entries.end(),
            [&](const ViceGxtTextEntry& entry) {
                return entry.key == key;
            });
        return found == table.entries.end() ? nullptr : &*found;
    };
    const ViceGxtTextEntry* replaced = find_text(merged.tables[0], "HELLO");
    const ViceGxtTextEntry* added = find_text(merged.tables[0], "NEWKEY");
    const ViceGxtTextEntry* truncated = find_text(merged.tables[0], "LONGKEY");
    const ViceGxtTextEntry* preserved = find_text(merged.tables[0], "WORLD");
    Require(replaced && replaced->value == std::vector<std::uint16_t>(
                {'R', 'e', 'p', 'l', 'a', 'c', 'e', 'd', ' ', 't', 'e', 'x', 't'}),
        "An FXT entry did not replace the matching VCS GXT key.");
    Require(added && added->value == std::vector<std::uint16_t>(
                {'A', 'd', 'd', 'e', 'd', ' ', 'b', 'y', ' ', 'F', 'X', 'T'}),
        "A new FXT entry was not injected into the VCS MAIN GXT table.");
    Require(truncated && preserved &&
            preserved->value == std::vector<std::uint16_t>({'W', 'O', 'R', 'L', 'D'}),
        "FXT injection damaged an unrelated stock GXT entry.");
    Require(merged.tables.size() == 2 &&
            find_text(merged.tables[1], "MIS01") != nullptr,
        "FXT injection did not preserve an existing auxiliary mission table.");

    std::vector<std::uint8_t> invalid = encoded;
    invalid[16] = 0xFF;
    invalid[17] = 0xFF;
    invalid[18] = 0xFF;
    invalid[19] = 0xFF;
    ViceGxtFile rejected;
    Require(!ParseViceGxt(invalid, rejected, &error),
        "The VCS GXT parser accepted an out-of-range TKEY table offset.");
}

void TestVcsFxtFileOverlayCache() {
    using namespace modloader::vcs_x64;

    const std::string relative_gxt = "text\\vcs_fxt_test.gxt";
    const std::string base_gxt_path = g_game_path + relative_gxt;
    const std::string fxt_path =
        g_game_path + "modloader\\fxt_test\\strings.fxt";
    const std::string alpha_fxt_path =
        g_game_path + "modloader\\fxt_alpha\\alpha.fxt";
    const std::string beta_fxt_path =
        g_game_path + "modloader\\fxt_beta\\beta.fxt";
    const std::string same_low_path =
        g_game_path + "modloader\\fxt_same_low\\same.fxt";
    const std::string same_high_path =
        g_game_path + "modloader\\fxt_same_high\\same.fxt";
    Require(EnsureDirectoryA(g_game_path + "text"),
        "Could not create the VCS text fixture directory.");
    Require(EnsureDirectoryA(g_game_path + "modloader\\fxt_test") &&
            EnsureDirectoryA(g_game_path + "modloader\\fxt_alpha") &&
            EnsureDirectoryA(g_game_path + "modloader\\fxt_beta") &&
            EnsureDirectoryA(g_game_path + "modloader\\fxt_same_low") &&
            EnsureDirectoryA(g_game_path + "modloader\\fxt_same_high"),
        "Could not create all FXT fixture directories.");

    ViceGxtFile base;
    ViceGxtTable main;
    main.name = "MAIN";
    main.entries.push_back({"HELLO", {'S', 'T', 'O', 'C', 'K'}});
    base.tables.push_back(main);
    std::vector<std::uint8_t> base_bytes;
    std::string error;
    Require(WriteViceGxt(base, base_bytes, &error),
        "Could not create the base GXT fixture.");
    WriteBytes(base_gxt_path,
        std::vector<char>(base_bytes.begin(), base_bytes.end()));
    WriteText(fxt_path,
        "HELLO Replaced by FXT\n"
        "NEWKEY Added by VCS std.text\n");
    WriteText(alpha_fxt_path, "DUPKEY Alpha table\n");
    WriteText(beta_fxt_path, "DUPKEY Beta table\n");
    WriteText(same_low_path, "SAMEKEY Lower priority\n");
    WriteText(same_high_path, "SAMEKEY Higher priority\n");

    OverlayEntry fxt;
    fxt.full_path = fxt_path;
    fxt.mod_name = "fxt_test";
    fxt.mod_id = 9001;
    fxt.priority = 90;
    AddNamedFileCandidate(g_named_file_overlays, "strings.fxt", fxt);

    OverlayEntry alpha;
    alpha.full_path = alpha_fxt_path;
    alpha.mod_name = "fxt_alpha";
    alpha.mod_id = 9002;
    alpha.priority = 10;
    AddNamedFileCandidate(g_named_file_overlays, "alpha.fxt", alpha);

    OverlayEntry beta;
    beta.full_path = beta_fxt_path;
    beta.mod_name = "fxt_beta";
    beta.mod_id = 9003;
    beta.priority = 100;
    AddNamedFileCandidate(g_named_file_overlays, "beta.fxt", beta);

    OverlayEntry same_low;
    same_low.full_path = same_low_path;
    same_low.mod_name = "fxt_same_low";
    same_low.mod_id = 9004;
    same_low.priority = 10;
    AddNamedFileCandidate(g_named_file_overlays, "same.fxt", same_low);

    OverlayEntry same_high;
    same_high.full_path = same_high_path;
    same_high.mod_name = "fxt_same_high";
    same_high.mod_id = 9005;
    same_high.priority = 90;
    AddNamedFileCandidate(g_named_file_overlays, "same.fxt", same_high);

    AcquireSRWLockExclusive(&g_text_cache_lock);
    g_text_cache_paths.clear();
    ++g_text_cache_generation;
    ReleaseSRWLockExclusive(&g_text_cache_lock);

    std::string redirected_path;
    Require(FindOverlayPathA("TEXT\\VCS_FXT_TEST.GXT", redirected_path),
        "The VCS language GXT was not redirected through the FXT cache.");
    Require(redirected_path.find("vcs-text") != std::string::npos,
        "The VCS FXT resolver did not return its generated GXT cache.");

    const std::vector<char> merged_bytes = ReadBytes(redirected_path);
    ViceGxtFile merged;
    Require(ParseViceGxt(
        std::vector<std::uint8_t>(merged_bytes.begin(), merged_bytes.end()),
        merged, &error),
        "The generated VCS FXT cache is not a valid Vice-format GXT.");
    const auto find_text = [](const ViceGxtTable& table, const char* key)
        -> const ViceGxtTextEntry* {
        const auto found = std::find_if(table.entries.begin(), table.entries.end(),
            [&](const ViceGxtTextEntry& entry) {
                return entry.key == key;
            });
        return found == table.entries.end() ? nullptr : &*found;
    };
    Require(find_text(merged.tables[0], "HELLO") &&
            find_text(merged.tables[0], "NEWKEY"),
        "The generated VCS GXT cache did not contain both replaced and injected FXT keys.");

    const ViceGxtTextEntry* duplicate = find_text(merged.tables[0], "DUPKEY");
    const bool alpha_hash_first =
        HashFxtFilename("alpha.fxt") < HashFxtFilename("beta.fxt");
    const std::vector<std::uint16_t> expected_duplicate = alpha_hash_first
        ? std::vector<std::uint16_t>({'A', 'l', 'p', 'h', 'a', ' ', 't', 'a', 'b', 'l', 'e'})
        : std::vector<std::uint16_t>({'B', 'e', 't', 'a', ' ', 't', 'a', 'b', 'l', 'e'});
    Require(duplicate && duplicate->value == expected_duplicate,
        "FXT duplicate keys did not follow the original filename-hash table ordering.");

    const ViceGxtTextEntry* same_name = find_text(merged.tables[0], "SAMEKEY");
    Require(same_name && same_name->value == std::vector<std::uint16_t>(
                {'H', 'i', 'g', 'h', 'e', 'r', ' ', 'p', 'r', 'i', 'o', 'r', 'i', 't', 'y'}),
        "Two same-named FXT files did not follow Mod Loader priority ordering.");

    RemoveNamedFileCandidate(g_named_file_overlays, "strings.fxt", fxt.mod_id);
    RemoveNamedFileCandidate(g_named_file_overlays, "alpha.fxt", alpha.mod_id);
    RemoveNamedFileCandidate(g_named_file_overlays, "beta.fxt", beta.mod_id);
    RemoveNamedFileCandidate(g_named_file_overlays, "same.fxt", same_low.mod_id);
    RemoveNamedFileCandidate(g_named_file_overlays, "same.fxt", same_high.mod_id);
    InvalidateGxtCachePaths();
}

void TestGxtAndScmFilenameOverlayLookup() {
    g_named_file_overlays.clear();

    OverlayEntry low_gxt;
    low_gxt.full_path = g_game_path + "modloader\\low_text\\TEXT\\ENGLISH.GXT";
    low_gxt.mod_name = "low_text";
    low_gxt.mod_id = 501;
    low_gxt.priority = 30;
    AddNamedFileCandidate(g_named_file_overlays, "TEXT\\ENGLISH.GXT", low_gxt);

    OverlayEntry high_gxt;
    high_gxt.full_path = g_game_path + "modloader\\high_text\\custom\\english.gxt";
    high_gxt.mod_name = "high_text";
    high_gxt.mod_id = 502;
    high_gxt.priority = 90;
    AddNamedFileCandidate(g_named_file_overlays, "custom\\english.gxt", high_gxt);

    std::string selected_path;
    Require(FindOverlayPathA("TEXT\\ENGLISH.GXT", selected_path) &&
            selected_path == high_gxt.full_path,
        "VCS GXT filename lookup did not select the highest-priority language file.");

    OverlayEntry scm;
    scm.full_path = g_game_path + "modloader\\mission_pack\\MAIN.SCM";
    scm.mod_name = "mission_pack";
    scm.mod_id = 503;
    scm.priority = 75;
    AddNamedFileCandidate(g_named_file_overlays, "MAIN.SCM", scm);
    Require(FindOverlayPathA("MAIN.SCM", selected_path) &&
            selected_path == scm.full_path,
        "VCS MAIN.SCM was not redirected from its original game-root filename.");

    OverlayEntry cleo_cs;
    cleo_cs.full_path = g_game_path + "modloader\\script_pack\\CLEO\\example.cs";
    cleo_cs.mod_name = "script_pack";
    cleo_cs.mod_id = 506;
    cleo_cs.priority = 85;
    AddNamedFileCandidate(g_named_file_overlays, "example.cs", cleo_cs);
    Require(FindOverlayPathA("CLEO\\example.cs", selected_path) &&
            selected_path == cleo_cs.full_path,
        "A CLEO .cs script was not redirected from its Mod Loader path.");

    OverlayEntry cleo_cm;
    cleo_cm.full_path = g_game_path + "modloader\\mission_pack\\example.cm";
    cleo_cm.mod_name = "mission_pack";
    cleo_cm.mod_id = 507;
    cleo_cm.priority = 85;
    AddNamedFileCandidate(g_named_file_overlays, "example.cm", cleo_cm);
    Require(FindOverlayPathA("example.cm", selected_path) &&
            selected_path == cleo_cm.full_path,
        "A CLEO .cm custom mission was not redirected from its Mod Loader path.");

    Require(GetNamedFileOverlayKey("CLEO\\version3.cs3", selected_path) &&
            GetNamedFileOverlayKey("CLEO\\version4.cs4", selected_path) &&
            GetNamedFileOverlayKey("CLEO\\version5.cs5", selected_path),
        "The original std.asi CLEO compatibility script extensions were not recognized.");

    OverlayEntry ipl;
    ipl.full_path = g_game_path + "modloader\\custom_map\\data\\maps\\custom.ipl";
    ipl.mod_name = "custom_map";
    ipl.mod_id = 504;
    ipl.priority = 80;
    AddNamedFileCandidate(g_named_file_overlays, "data\\maps\\custom.ipl", ipl);
    Require(FindOverlayPathA("data\\maps\\custom.ipl", selected_path) &&
            selected_path == ipl.full_path,
        "A VCS IPL referenced by the merged DAT was not redirected to its mod file.");

    OverlayEntry zon;
    zon.full_path = g_game_path + "modloader\\custom_zone\\data\\mapzone.zon";
    zon.mod_name = "custom_zone";
    zon.mod_id = 505;
    zon.priority = 70;
    AddNamedFileCandidate(g_named_file_overlays, "data\\mapzone.zon", zon);
    Require(FindOverlayPathA("data\\mapzone.zon", selected_path) &&
            selected_path == zon.full_path,
        "A VCS ZON data-file override was not redirected by its filename.");

    RemoveNamedFileCandidate(g_named_file_overlays, "example.cs", cleo_cs.mod_id);
    RemoveNamedFileCandidate(g_named_file_overlays, "example.cm", cleo_cm.mod_id);
    RemoveNamedFileCandidate(g_named_file_overlays, "custom\\english.gxt", high_gxt.mod_id);
    Require(FindOverlayPathA("TEXT\\ENGLISH.GXT", selected_path) &&
            selected_path == low_gxt.full_path,
        "Removing a high-priority GXT did not restore the lower-priority language override.");

    Require(!GetNamedFileOverlayKey("models\\vehicle.dff", selected_path),
        "A streamed DFF was incorrectly classified as a named file override.");
    Require(GetNamedFileOverlayKey("data\\maps\\custom.ipl", selected_path),
        "The original std.data IPL file override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\mapzone.zon", selected_path),
        "The original std.data ZON file override was not recognized.");
    Require(modloader::vcs_x64::ClassifyStreamResourcePath("models\\streamed.ipl") ==
            modloader::vcs_x64::StreamResourceType::None,
        "A data-file IPL override was incorrectly enabled as an unverified VCS streamed resource.");
    Require(GetNamedFileOverlayKey("movies\\logo.mpg", selected_path),
        "The original std.movies logo.mpg override was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\GTAtitlesGER.mpg", selected_path),
        "The original std.movies localized title movie was not recognized case-insensitively.");
    Require(!GetNamedFileOverlayKey("movies\\unrelated.mpg", selected_path),
        "An unrelated MPG was accepted outside the original std.movies filename set.");
    Require(GetNamedFileOverlayKey("movies\\intro.bik", selected_path),
        "A VCS Bink movie file was not recognized.");
    Require(GetNamedFileOverlayKey("movies\\cutscene.bk2", selected_path),
        "A VCS Bink2 movie file was not recognized.");
    Require(GetNamedFileOverlayKey("models\\effects.fxp", selected_path),
        "The original std.fx effects.fxp override was not recognized.");
    Require(GetNamedFileOverlayKey("player.bmp", selected_path),
        "The original std.fx player.bmp override was not recognized.");
    Require(GetNamedFileOverlayKey("audio\\sfx.raw", selected_path),
        "The original std.dmaudio sfx.raw override was not recognized.");
    Require(GetNamedFileOverlayKey("audio\\sfx.sdt", selected_path),
        "The original std.dmaudio sfx.sdt override was not recognized.");
    g_named_file_overlays.clear();
}

std::string g_test_mpg123_open_path;
void* g_test_mpg123_open_handle = nullptr;

int __cdecl FakeMpg123Open(void* handle, const char* path) {
    g_test_mpg123_open_handle = handle;
    g_test_mpg123_open_path = path ? path : "";
    return 17;
}

void TestAudioSamplePathSuffixLookup() {
    g_audio_file_overlays.clear();

    OverlayEntry generic;
    generic.full_path = g_game_path + "modloader\\generic_audio\\audio\\sfx\\genrl\\beep.wav";
    generic.mod_name = "generic_audio";
    generic.mod_id = 601;
    generic.priority = 90;
    AddAudioFileCandidate(g_audio_file_overlays, "audio\\sfx\\genrl\\beep.wav", generic);

    OverlayEntry radio;
    radio.full_path = g_game_path + "modloader\\radio_pack\\audio\\sfx\\radio\\beep.wav";
    radio.mod_name = "radio_pack";
    radio.mod_id = 602;
    radio.priority = 20;
    AddAudioFileCandidate(g_audio_file_overlays, "audio\\sfx\\radio\\beep.wav", radio);

    std::string selected_path;
    Require(FindOverlayPathA("AUDIO\\SFX\\RADIO\\BEEP.WAV", selected_path) &&
            selected_path == radio.full_path,
        "std.dmaudio path-suffix lookup did not select the closest duplicate WAV filename.");

    OverlayEntry radio_high;
    radio_high.full_path =
        g_game_path + "modloader\\radio_high\\audio\\sfx\\radio\\beep.wav";
    radio_high.mod_name = "radio_high";
    radio_high.mod_id = 604;
    radio_high.priority = 95;
    AddAudioFileCandidate(
        g_audio_file_overlays, "audio\\sfx\\radio\\beep.wav", radio_high);
    Require(FindOverlayPathA("AUDIO\\SFX\\RADIO\\BEEP.WAV", selected_path) &&
            selected_path == radio_high.full_path,
        "Equally specific audio samples did not follow Mod Loader priority ordering.");

    RemoveAudioFileCandidate(g_audio_file_overlays,
        "audio\\sfx\\radio\\beep.wav", radio_high.mod_id, radio_high.full_path);
    Require(FindOverlayPathA("AUDIO\\SFX\\RADIO\\BEEP.WAV", selected_path) &&
            selected_path == radio.full_path,
        "Removing the highest-priority audio sample did not restore the next matching mod.");

    OverlayEntry music;
    music.full_path = g_game_path + "modloader\\music_pack\\audio\\streams\\track.vb";
    music.mod_name = "music_pack";
    music.mod_id = 603;
    music.priority = 50;
    AddAudioFileCandidate(g_audio_file_overlays, "audio\\streams\\track.vb", music);
    Require(FindOverlayPathA("AUDIO\\STREAMS\\TRACK.VB", selected_path) &&
            selected_path == music.full_path,
        "A VCS VB audio stream was not routed through the standard audio filename index.");

    Require(GetAudioFileOverlayKey("audio\\sfx\\sample.adf", selected_path),
        "The original std.dmaudio ADF sample extension was not recognized.");
    Require(GetAudioFileOverlayKey("audio\\sfx\\sample.mp3", selected_path),
        "The original std.dmaudio MP3 sample extension was not recognized.");
    Require(!GetAudioFileOverlayKey("audio\\sfx\\sample.flac", selected_path),
        "An unsupported audio extension was accepted as an std.dmaudio sample.");

    void* const fake_mpg123_handle =
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x1234));
    g_mpg123_open_original = &FakeMpg123Open;
    g_test_mpg123_open_path.clear();
    g_test_mpg123_open_handle = nullptr;
    Require(HookMpg123Open(fake_mpg123_handle, "AUDIO\\SFX\\RADIO\\BEEP.WAV") == 17 &&
            g_test_mpg123_open_handle == fake_mpg123_handle &&
            g_test_mpg123_open_path == radio.full_path,
        "mpg123_open did not use the selected std.dmaudio path overlay.");

    const char* unmatched_mpg123_path = "C:\\outside\\track.mp3";
    Require(HookMpg123Open(fake_mpg123_handle, unmatched_mpg123_path) == 17 &&
            g_test_mpg123_open_handle == fake_mpg123_handle &&
            g_test_mpg123_open_path == unmatched_mpg123_path,
        "mpg123_open changed a path that has no Mod Loader overlay.");
    g_mpg123_open_original = nullptr;
    g_test_mpg123_open_path.clear();
    g_test_mpg123_open_handle = nullptr;

    RemoveAudioFileCandidate(g_audio_file_overlays,
        "audio\\sfx\\radio\\beep.wav", radio.mod_id, radio.full_path);
    Require(FindOverlayPathA("AUDIO\\SFX\\RADIO\\BEEP.WAV", selected_path) &&
            selected_path == generic.full_path,
        "Removing a matching audio sample did not restore the remaining duplicate candidate.");
    g_audio_file_overlays.clear();
}

void TestTrackStreamPakFilenameLookup() {
    g_stream_pak_overlays.clear();

    OverlayEntry stream;
    stream.full_path = g_game_path + "modloader\\track_pack\\STREAMS\\AA";
    stream.mod_name = "track_pack";
    stream.mod_id = 701;
    stream.priority = 65;
    AddStreamPakCandidate(g_stream_pak_overlays, "STREAMS\\AA", stream);

    std::string selected_path;
    Require(FindOverlayPathA("AUDIO\\STREAMS\\AA", selected_path) &&
            selected_path == stream.full_path,
        "An extensionless STREAMS audio pack was not redirected by its filename.");

    OverlayEntry custom_stream;
    custom_stream.full_path = g_game_path + "modloader\\track_pack\\STREAMS\\custom_track";
    custom_stream.mod_name = "track_pack";
    custom_stream.mod_id = 702;
    custom_stream.priority = 50;
    AddStreamPakCandidate(g_stream_pak_overlays, "STREAMS\\custom_track", custom_stream);
    Require(FindOverlayPathA("AUDIO\\STREAMS\\custom_track", selected_path) &&
            selected_path == custom_stream.full_path,
        "An extensionless STREAMS file was not found through its game STREAMS path.");

    Require(GetStreamPakFileOverlayKey("AA", selected_path),
        "The original std.tracks stock stream-pack name AA was not recognized.");
    Require(GetStreamPakFileOverlayKey("STREAMS\\custom_track", selected_path),
        "An extensionless file in a STREAMS folder was not recognized.");
    Require(!GetStreamPakFileOverlayKey("models\\custom_track", selected_path),
        "An unrelated extensionless file outside STREAMS was accepted.");
    Require(!GetStreamPakFileOverlayKey("STREAMS\\custom_track.ogg", selected_path),
        "An OGG file was incorrectly treated as an extensionless stream pack.");
    Require(GetStreamPakLookupKey("AUDIO\\STREAMS\\custom_track", selected_path),
        "The std.tracks lookup did not resolve an extensionless stream through its STREAMS path.");

    Require(GetNamedFileOverlayKey("data\\traklkup.dat", selected_path),
        "The original std.tracks traklkup.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\strmpaks.dat", selected_path),
        "The original std.tracks strmpaks.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\timecyc.dat", selected_path),
        "The original std.data timecyc.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\popcycle.dat", selected_path),
        "The original std.data popcycle.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\flight3.dat", selected_path),
        "The original std.data flight3.dat override was not recognized.");
    Require(!GetNamedFileOverlayKey("data\\unrelated.dat", selected_path),
        "An unrelated DAT file was accepted as a standard data override.");

    RemoveStreamPakCandidate(g_stream_pak_overlays,
        "STREAMS\\AA", stream.mod_id);
    Require(!FindOverlayPathA("AUDIO\\STREAMS\\AA", selected_path),
        "Removing an extensionless stream pack left a stale filename override.");
    g_stream_pak_overlays.clear();
}

void TestSfxBankFilenameLookup() {
    g_sfx_pak_overlays.clear();

    OverlayEntry bank;
    bank.full_path = g_game_path + "modloader\\sfx_pack\\SFX\\GENRL";
    bank.mod_name = "sfx_pack";
    bank.mod_id = 801;
    bank.priority = 70;
    AddSfxPakCandidate(g_sfx_pak_overlays, "SFX\\GENRL", bank);

    std::string selected_path;
    Require(FindOverlayPathA("audio\\sfx\\GENRL", selected_path) &&
            selected_path == bank.full_path,
        "An extensionless SFX bank was not redirected by its filename.");

    Require(GetSfxPakFileOverlayKey("SFX\\CUSTOM_BANK", selected_path),
        "An extensionless file in an SFX folder was not recognized.");
    Require(GetSfxPakFileOverlayKey("GENRL", selected_path),
        "The original std.bank stock GENRL SFX pack was not recognized.");
    Require(!GetSfxPakFileOverlayKey("models\\CUSTOM_BANK", selected_path),
        "An unrelated extensionless file outside SFX was accepted.");
    Require(!GetSfxPakFileOverlayKey("SFX\\CUSTOM_BANK.WAV", selected_path),
        "A WAV sample was incorrectly classified as an extensionless SFX pack.");

    Require(GetNamedFileOverlayKey("data\\banklkup.dat", selected_path),
        "The original std.bank banklkup.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\bankslot.dat", selected_path),
        "The original std.bank bankslot.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\eventvol.dat", selected_path),
        "The original std.bank eventvol.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\pakfiles.dat", selected_path),
        "The original std.bank pakfiles.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\animgrp.dat", selected_path),
        "An original std.data animation group file was not recognized.");
    Require(GetNamedFileOverlayKey("data\\surfaud.dat", selected_path),
        "An original std.data surface audio file was not recognized.");
    Require(GetNamedFileOverlayKey("data\\tracks.dat", selected_path),
        "An original std.data tracks file was not recognized.");
    Require(GetNamedFileOverlayKey("data\\tracks2.dat", selected_path) &&
            GetNamedFileOverlayKey("data\\tracks3.dat", selected_path) &&
            GetNamedFileOverlayKey("data\\tracks4.dat", selected_path),
        "The original std.data secondary tracks files were not recognized.");
    Require(GetNamedFileOverlayKey("data\\cargrp.dat", selected_path),
        "The original std.data cargrp.dat override was not recognized.");
    Require(GetNamedFileOverlayKey("data\\stream.ini", selected_path),
        "The original std.stream configuration file was not recognized.");

    RemoveSfxPakCandidate(g_sfx_pak_overlays, "SFX\\GENRL", bank.mod_id);
    Require(!FindOverlayPathA("audio\\sfx\\GENRL", selected_path),
        "Removing an SFX bank left a stale filename override.");
    g_sfx_pak_overlays.clear();
}

void TestUnsupportedBinaryAndScriptExtensionsAreCaseInsensitive() {
    Require(IsUnsupportedBinaryOrScriptPath("modloader\\proper shaders\\ProperShaders.ASI"),
        "An uppercase ASI was incorrectly classified as an ordinary loose file.");
    Require(IsUnsupportedBinaryOrScriptPath("modloader\\plugins\\NativePlugin.DLL"),
        "An uppercase DLL was incorrectly classified as an ordinary loose file.");
    Require(!IsUnsupportedBinaryOrScriptPath("modloader\\scripts\\mission.SCM"),
        "A VCS SCM script was incorrectly rejected instead of being routed through std.scm filename lookup.");
    Require(IsUnsupportedBinaryOrScriptPath("modloader\\scripts\\mission.Cs"),
        "A mixed-case CLEO script extension was incorrectly classified as an ordinary loose file.");
    Require(!IsUnsupportedBinaryOrScriptPath("modloader\\models\\vehicle.DFF"),
        "A DFF model was incorrectly rejected as a binary or script module.");
}

void TestResourceRouting() {
    for (const char* stem : {"mall", "beach"}) {
        WriteText(g_game_path + "models\\" + stem + ".dir", "VCS DIR");
        WriteText(g_game_path + "models\\" + stem + ".img", "VCS IMG");
    }
    WriteText(g_game_path + "data\\gta_vcs.dat",
        "CDIMAGE MODELS\\MAINLA.IMG\r\n"
        "CDIMAGE MODELS\\MALL.IMG\r\n"
        "CDIMAGE MODELS\\BEACH.IMG\r\n");
    DiscoverStockArchivesFromDataFile(g_game_path + "data\\gta_vcs.dat");
    std::string archive;
    std::string filename;

    Require(!GetStreamArchiveForPath("models\\car.dff", archive, filename),
        "A loose DFF must not be assigned to an archive by extension.");
    Require(!GetStreamArchiveForPath("models\\collision.col", archive, filename),
        "A loose COL must not be assigned to an archive by extension.");
    Require(!GetStreamArchiveForPath("models\\custom.txd", archive, filename),
        "A loose TXD must not be assigned to an archive by extension.");
    Require(!GetStreamArchiveForPath("models\\mainla.img\\ped.ifp", archive, filename),
        "The dedicated ped.ifp override was incorrectly inserted into an IMG V1 archive.");
    Require(!GetStreamArchiveForPath("models\\txd.img\\custom.txd", archive, filename),
        "A TXD IMG archive absent from this VCS installation was incorrectly treated as stock.");
    Require(!GetStreamArchiveForPath("models\\mainla.img\\settings.ini", archive, filename),
        "An INI file inside an IMG folder must not be injected as a streamed resource.");
    Require(!GetStreamArchiveForPath("models\\mainla.img\\shader.dds", archive, filename),
        "A DDS file inside an IMG folder must remain a loose overlay, not an IMG stream entry.");
    Require(!GetStreamArchiveForPath("models\\mainla.img\\notes.txt", archive, filename),
        "An unrelated TXT file inside an IMG folder must not be injected as a streamed resource.");

    Require(GetStreamArchiveForPath("models\\gta3.img\\car.dff", archive, filename) &&
        archive == "gta3" && filename == "car.dff",
        "The VCS engine's hardcoded MODELS\\GTA3.IMG archive was not registered for streamed resources.");
    Require(GetStreamArchiveForPath("models\\mainla.img\\car.dff", archive, filename) &&
        archive == "mainla" && filename == "car.dff",
        "A resource in the VCS MAINLA archive directory was not routed by its parent directory.");
    Require(GetStreamArchiveForPath("models\\mainla.img\\custom.txd", archive, filename) &&
        archive == "mainla" && filename == "custom.txd",
        "A TXD in mainla.img directory was not routed by its parent directory.");
    Require(GetStreamArchiveForPath("models\\mall.img\\collision.col", archive, filename) &&
        archive == "mall" && filename == "collision.col",
        "A COL in mall.img directory was not routed by its parent directory.");
    Require(GetStreamArchiveForPath("models\\beach.img\\custom.dff", archive, filename) &&
        archive == "beach" && filename == "custom.dff",
        "A DFF in beach.img directory was not routed by its parent directory.");
    Require(GetStreamArchiveForPath("anim\\cuts.img\\cutscene.ifp", archive, filename) &&
        archive == "cuts" && filename == "cutscene.ifp",
        "The VCS engine's hardcoded ANIM\\CUTS.IMG archive was not registered for streamed resources.");
    Require(!GetStreamArchiveForPath("anim\\cuts.img\\ped.ifp", archive, filename),
        "ped.ifp must remain on its special non-IMG path.");
    Require(!GetStreamArchiveForPath(
        "models\\mainla.img\\a_resource_filename_longer_than_23_bytes.dff", archive, filename),
        "An IMG V1 filename longer than 23 bytes was incorrectly accepted.");
    Require(!GetStreamArchiveForPath("models\\unknown.img\\car.dff", archive, filename),
        "An unknown archive name was accepted without a verified VCS archive pair.");
    Require(!IsUnsupportedBinaryOrScriptPath("scripts\\main.scm"),
        "SCM script files must reach the std.scm filename-override path.");
    Require(IsUnsupportedBinaryOrScriptPath("cleo\\main.cs"),
        "CLEO CS script files must not be treated as loose resources.");
}

void TestDirectorylessVcsImgIsNotTreatedAsImgV1Pair() {
    ClearDataDiscoveredArchiveSpecsForTests();
    Require(EnsureDirectoryA(g_game_path + "models"),
        "Could not create the directory-less VCS IMG fixture folder.");
    WriteText(g_game_path + "models\\beach.img", "VCS directory-less world IMG");
    DeleteFileA((g_game_path + "models\\beach.dir").c_str());
    DeleteFileA((g_game_path + "models\\beach.lvz").c_str());
    DiscoverOnDiskArchivePairs();
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the directory-less VCS DAT fixture folder.");
    WriteText(g_game_path + "data\\gta_vcs.dat",
        "CDIMAGE MODELS\\BEACH.IMG\r\n");

    DiscoverStockArchivesFromDataFile(g_game_path + "data\\gta_vcs.dat");
    std::vector<ArchiveSpec> specs = GetArchiveSpecs();
    auto beach = std::find_if(specs.begin(), specs.end(),
        [](const ArchiveSpec& spec) {
            return _stricmp(spec.image_relative.c_str(), "models\\beach.img") == 0;
        });
    Require(beach == specs.end(),
        "A bare VCS IMG without a DIR or LVZ companion was incorrectly registered as V1A.");

    WriteText(g_game_path + "models\\beach.lvz", "VCS directory-less world LVZ");
    DiscoverStockArchivesFromDataFile(g_game_path + "data\\gta_vcs.dat");
    specs = GetArchiveSpecs();
    beach = std::find_if(specs.begin(), specs.end(),
        [](const ArchiveSpec& spec) {
            return _stricmp(spec.image_relative.c_str(), "models\\beach.img") == 0;
        });
    Require(beach != specs.end() && beach->directoryless,
        "A valid VCS IMG/LVZ V1A pair was not registered as directory-less.");
    std::string archive;
    std::string filename;
    Require(!GetStreamArchiveForPath(
        "models\\beach.img\\custom.dff", archive, filename),
        "A directory-less VCS world IMG was incorrectly routed through the IMG V1 cache.");

    OverlayEntry image_override;
    image_override.full_path = g_game_path + "mods\\beach_mod\\beach.img";
    image_override.mod_name = "beach_mod";
    image_override.mod_id = 601;
    image_override.priority = 80;
    OverlayEntry lvz_override;
    lvz_override.full_path = g_game_path + "mods\\beach_mod\\beach.lvz";
    lvz_override.mod_name = "beach_mod";
    lvz_override.mod_id = 602;
    lvz_override.priority = 80;
    AcquireSRWLockExclusive(&g_overlay_lock);
    AddOverlayCandidate(g_overlay, "mods\\beach_mod\\beach.img", image_override);
    AddOverlayCandidate(g_overlay, "mods\\beach_mod\\beach.lvz", lvz_override);
    ReleaseSRWLockExclusive(&g_overlay_lock);
    RefreshDirectorylessImageOverlayIndex();

    const std::vector<std::string> lvz_targets =
        GetDirectorylessArchiveTargetsForModPath("mods\\beach_mod\\BEACH.LVZ");
    Require(std::find(lvz_targets.begin(), lvz_targets.end(), "models\\beach.lvz") !=
            lvz_targets.end(),
        "A VCS V1A companion LVZ was not associated with its IMG archive.");
    std::string selected_path;
    Require(FindOverlayPathA("models\\beach.img", selected_path) &&
            selected_path == image_override.full_path,
        "A loose VCS V1A IMG replacement was not redirected by archive basename.");
    selected_path.clear();
    Require(FindOverlayPathA("models\\beach.lvz", selected_path) &&
            selected_path == lvz_override.full_path,
        "A loose VCS V1A LVZ companion was not redirected by archive basename.");

    AcquireSRWLockExclusive(&g_overlay_lock);
    RemoveOverlayCandidate(g_directoryless_img_overlays, "models\\beach.img", image_override.mod_id);
    RemoveOverlayCandidate(g_directoryless_img_overlays, "models\\beach.lvz", lvz_override.mod_id);
    ReleaseSRWLockExclusive(&g_overlay_lock);
    selected_path.clear();
    Require(FindOverlayPathA("models\\beach.img", selected_path) &&
            selected_path == image_override.full_path,
        "A directory-less VCS IMG path was not pinned after first use.");
    selected_path.clear();
    Require(FindOverlayPathA("models\\beach.lvz", selected_path) &&
            selected_path == lvz_override.full_path,
        "A directory-less VCS LVZ path was not pinned after first use.");

    AcquireSRWLockExclusive(&g_overlay_lock);
    g_directoryless_img_overlays.clear();
    g_directoryless_img_file_targets.clear();
    g_overlay.erase("mods\\beach_mod\\beach.img");
    g_overlay.erase("mods\\beach_mod\\beach.lvz");
    ReleaseSRWLockExclusive(&g_overlay_lock);
    AcquireSRWLockExclusive(&g_archive_lock);
    g_directoryless_img_pinned_paths.clear();
    ReleaseSRWLockExclusive(&g_archive_lock);

    ClearDataDiscoveredArchiveSpecsForTests();
}

void TestDirectorylessIndexRebuiltAfterDatRefresh() {
    ClearDataDiscoveredArchiveSpecsForTests();
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the directory-less DAT refresh fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "modloader"),
        "Could not create the directory-less cache fixture folder.");

    const std::string image_path = g_game_path + "modloader\\beach_mod\\beach.img";
    const std::string lvz_path = g_game_path + "modloader\\beach_mod\\beach.lvz";
    Require(EnsureDirectoryA(g_game_path + "modloader\\beach_mod"),
        "Could not create the directory-less mod fixture folder.");
    WriteText(image_path, "VCS directory-less IMG override");
    WriteText(lvz_path, "VCS directory-less LVZ override");
    WriteText(g_game_path + "data\\gta_vcs.dat",
        "CDIMAGE MODELS\\BEACH.IMG\r\n");

    OverlayEntry image;
    image.full_path = image_path;
    image.mod_name = "beach_mod";
    image.mod_id = 701;
    image.priority = 80;
    OverlayEntry lvz = image;
    lvz.full_path = lvz_path;
    lvz.mod_id = 702;

    AddOverlayCandidate(g_overlay, "models\\beach.img", image);
    AddOverlayCandidate(g_overlay, "models\\beach.lvz", lvz);

    std::unordered_map<std::string, OverlayEntry> no_dat_overlays;
    std::string cache_path;
    Require(BuildDataCacheLocked(kDataSpecs[0], no_dat_overlays, cache_path),
        "The VCS DAT refresh fixture could not rebuild its merged cache.");

    const auto refreshed = g_directoryless_img_overlays.find("models\\beach.img");
    Require(refreshed != g_directoryless_img_overlays.end() &&
            refreshed->second.find(image.mod_id) != refreshed->second.end(),
        "A DAT cache refresh did not rebuild the directory-less IMG overlay index.");
    const auto refreshed_lvz = g_directoryless_img_overlays.find("models\\beach.lvz");
    Require(refreshed_lvz != g_directoryless_img_overlays.end() &&
            refreshed_lvz->second.find(lvz.mod_id) != refreshed_lvz->second.end(),
        "A DAT cache refresh did not rebuild the directory-less LVZ companion index.");

    std::string selected_path;
    Require(FindOverlayPathA("models\\beach.img", selected_path) &&
            selected_path == image_path,
        "A refreshed directory-less IMG overlay was not selected for the game's DAT path.");
    selected_path.clear();
    Require(FindOverlayPathA("models\\beach.lvz", selected_path) &&
            selected_path == lvz_path,
        "A refreshed directory-less LVZ overlay was not selected for the game's DAT path.");

    g_overlay.clear();
    g_directoryless_img_overlays.clear();
    g_directoryless_img_file_targets.clear();
    AcquireSRWLockExclusive(&g_archive_lock);
    g_directoryless_img_pinned_paths.clear();
    ReleaseSRWLockExclusive(&g_archive_lock);
    ClearDataDiscoveredArchiveSpecsForTests();
}


void TestBridgeResolverReturnsSelectedLooseOverlay() {
    g_overlay.clear();
    const std::string key = "models\\bridge_probe.txd";
    OverlayEntry overlay;
    overlay.full_path =
        g_game_path + "mods\\bridge_resolver\\models\\bridge_probe.txd";
    overlay.mod_name = "BridgeResolver";
    overlay.mod_id = 9901;
    overlay.priority = 75;
    AddOverlayCandidate(g_overlay, key, overlay);

    char output[32768] = {};
    Require(ResolveGamePathForBridge(key.c_str(), output, sizeof(output)) != 0,
        "The bridge resolver did not expose the selected loose-file overlay.");
    Require(std::string(output) == ExtendedLengthPathA(overlay.full_path),
        "The bridge resolver returned a path different from the VCSFS overlay winner.");
    Require(ResolveGamePathForBridge("..\\outside.txt", output, sizeof(output)) == 0,
        "The bridge resolver accepted a path outside the game root.");

    g_overlay.clear();
}

void TestStockArchiveDiscoveryFromVcsDat() {
    ClearDataDiscoveredArchiveSpecsForTests();
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the VCS DAT archive-discovery fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "models"),
        "Could not create the VCS stock IMG fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "anim"),
        "Could not create the VCS animation IMG fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods"),
        "Could not create the VCS alternate IMAGEPATH fixture folder.");
    for (const char* stem : {"beach", "mainla", "mall", "extra", "undeclared"}) {
        WriteText(g_game_path + "models\\" + stem + ".dir", "VCS DIR");
        WriteText(g_game_path + "models\\" + stem + ".img", "VCS IMG");
    }
    WriteText(g_game_path + "anim\\extra2.dir", "VCS DIR");
    WriteText(g_game_path + "anim\\extra2.img", "VCS IMG");
    WriteText(g_game_path + "mods\\extra3.dir", "VCS DIR");
    WriteText(g_game_path + "mods\\extra3.img", "VCS IMG");

    WriteText(g_game_path + "data\\gta_vcs.dat",
        "# Base VCS archive declarations\r\n"
        "CDIMAGE MODELS\\BEACH.IMG\r\n"
        "CDIMAGE MODELS\\MAINLA.IMG\r\n"
        "CDIMAGE MODELS\\MALL.IMG\r\n"
        "CDIMAGE MODELS\\EXTRA.IMG\r\n"
        "IMG ANIM\\EXTRA2.IMG\r\n");
    Require(EnsureDirectoryA(g_game_path + "mods"),
        "Could not create the second IMAGEPATH search directory.");
    WriteText(g_game_path + "mods\\extra3.img", "VCS image path fixture");
    DiscoverOnDiskArchivePairs();
    WriteText(g_game_path + "data\\default.dat",
        "IMAGEPATH MODELS;MODS\r\n"
        "CDIMAGE EXTRA3.IMG\r\n");

    DiscoverStockArchivesFromDataFile(g_game_path + "data\\gta_vcs.dat");
    DiscoverStockArchivesFromDataFile(g_game_path + "data\\default.dat");
    Require(GetArchiveSpecs().size() == 9,
        "The on-disk scan, hardcoded VCS archives and DAT discovery did not register every archive.");

    std::string archive;
    std::string filename;
    Require(GetStreamArchiveForPath(
        "models\\extra.img\\custom.dff", archive, filename) &&
        archive == "extra" && filename == "custom.dff",
        "A stock IMG archive declared by CDIMAGE was not enabled for streamed loose resources.");
    Require(GetStreamArchiveForPath(
        "anim\\extra2.img\\custom.txd", archive, filename) &&
        archive == "extra2" && filename == "custom.txd",
        "A stock IMG archive declared by IMG was not enabled for streamed loose resources.");
    Require(GetStreamArchiveForPath(
        "mods\\extra3.img\\custom.dff", archive, filename) &&
        archive == "extra3" && filename == "custom.dff",
        "An IMG archive declared by default.dat was not discovered at its resolved IMAGEPATH.");

    std::string directory;
    std::string image;
    std::string archive_id;
    Require(GetArchivePairInfo("mods\\beach.dir", directory, image, archive_id) &&
        directory == "models\\beach.dir" && image == "models\\beach.img" &&
        archive_id == "beach" && IsStockArchiveId("beach"),
        "The VCS base BEACH archive from gta_vcs.dat was not recognized.");
    Require(GetArchivePairInfo("mods\\mainla.dir", directory, image, archive_id) &&
        directory == "models\\mainla.dir" && image == "models\\mainla.img" &&
        archive_id == "mainla" && IsStockArchiveId("mainla"),
        "The VCS base MAINLA archive from gta_vcs.dat was not recognized.");
    Require(GetArchivePairInfo("mods\\mall.dir", directory, image, archive_id) &&
        directory == "models\\mall.dir" && image == "models\\mall.img" &&
        archive_id == "mall" && IsStockArchiveId("mall"),
        "The VCS base MALL archive from gta_vcs.dat was not recognized.");
    Require(GetArchivePairInfo(
        "mods\\extra.dir", directory, image, archive_id) &&
        directory == "models\\extra.dir" &&
        image == "models\\extra.img" && archive_id == "extra",
        "A DAT-discovered archive pair was not mapped to its actual VCS game paths.");
    Require(GetArchivePairInfo(
        "mods\\extra3.dir", directory, image, archive_id) &&
        directory == "mods\\extra3.dir" &&
        image == "mods\\extra3.img" && archive_id == "extra3" &&
        IsStockArchiveId("extra3"),
        "The native semicolon-separated IMAGEPATH search list was not used for stock archive routing.");
    Require(GetArchivePairInfo(
        "models\\undeclared.dir", directory, image, archive_id) &&
        directory == "models\\undeclared.dir" &&
        image == "models\\undeclared.img" &&
        !IsStockArchiveId(archive_id),
        "An IMG pair found on disk but absent from the DAT was incorrectly granted stock routing semantics.");

    ClearDataDiscoveredArchiveSpecsForTests();
}

void TestDiscoveredArchiveRefreshRemovesStaleSpecs() {
    ClearDataDiscoveredArchiveSpecsForTests();
    Require(EnsureDirectoryA(g_game_path + "models"),
        "Could not create the archive refresh fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create the archive refresh DAT fixture folder.");
    WriteText(g_game_path + "models\\refresh.dir", "VCS DIR");
    WriteText(g_game_path + "models\\refresh.img", "VCS IMG");
    const std::string data_path = g_game_path + "data\\refresh.dat";
    WriteText(data_path, "CDIMAGE MODELS\\REFRESH.IMG\r\n");

    DiscoverStockArchivesFromDataFile(data_path);
    std::string archive;
    std::string filename;
    Require(GetStreamArchiveForPath(
        "models\\refresh.img\\custom.dff", archive, filename) &&
        archive == "refresh",
        "A DAT-discovered IMG pair was not registered.");

    WriteText(data_path, "# the custom CDIMAGE declaration was removed\r\n");
    DiscoverStockArchivesFromDataFile(data_path);
    Require(!GetStreamArchiveForPath(
        "models\\refresh.img\\custom.dff", archive, filename),
        "A removed DAT CDIMAGE declaration left a stale archive registration.");

    OverlayEntry mixed_directory;
    mixed_directory.full_path = g_game_path + "mods\\mixed_dir\\mixed.dir";
    mixed_directory.mod_name = "mixed_dir";
    mixed_directory.mod_id = 201;
    mixed_directory.priority = 50;
    OverlayEntry mixed_image;
    mixed_image.full_path = g_game_path + "mods\\mixed_img\\mixed.img";
    mixed_image.mod_name = "mixed_img";
    mixed_image.mod_id = 202;
    mixed_image.priority = 50;
    AddOverlayCandidate(g_overlay, "models\\mixed.dir", mixed_directory);
    AddOverlayCandidate(g_overlay, "models\\mixed.img", mixed_image);
    WriteText(data_path, "CDIMAGE MODELS\\MIXED.IMG\r\n");
    DiscoverStockArchivesFromDataFile(data_path);
    Require(!GetStreamArchiveForPath(
        "models\\mixed.img\\custom.dff", archive, filename),
        "An IMG pair split across different mods was incorrectly registered.");
    g_overlay.clear();

    ClearDataDiscoveredArchiveSpecsForTests();
}

void TestArchivePairGuard() {
    g_overlay.clear();
    g_archive_states.clear();

    std::string root_directory;
    std::string root_image;
    std::string root_archive_id;
    Require(GetArchivePairInfo(
            "gta3.dir", root_directory, root_image, root_archive_id) &&
            root_directory == "models\\gta3.dir" &&
            root_image == "models\\gta3.img" &&
            root_archive_id == "gta3",
        "A root-level GTA3 IMG pair was not mapped to the stock VCS archive paths.");

    Require(!IsIncompleteArchiveOverride("models\\mainla.dir"),
        "An archive without overrides was incorrectly considered incomplete.");

    OverlayEntry directory;
    directory.full_path = g_game_path + "mods\\dir\\gta3.dir";
    directory.mod_id = 7;
    AddOverlayCandidate(g_overlay, "models\\mainla.dir", directory);
    Require(IsIncompleteArchiveOverride("models\\mainla.dir"),
        "A single .dir override was not rejected.");

    OverlayEntry image;
    image.full_path = g_game_path + "mods\\dir\\gta3.img";
    image.mod_id = 8;
    AddOverlayCandidate(g_overlay, "models\\mainla.img", image);
    Require(IsIncompleteArchiveOverride("models\\mainla.img"),
        "A cross-mod .dir/.img pair was incorrectly accepted.");

    image.mod_id = 7;
    AddOverlayCandidate(g_overlay, "models\\mainla.img", image);
    Require(!IsIncompleteArchiveOverride("models\\mainla.img"),
        "A matching same-mod .dir/.img pair was incorrectly rejected.");

    MarkExplicitArchivePairUsed("models\\mainla.dir");
    const std::string original_directory_path = directory.full_path;
    OverlayEntry updated_directory = directory;
    OverlayEntry updated_image = image;
    updated_directory.full_path = g_game_path + "mods\\new\\gta3.dir";
    updated_image.full_path = g_game_path + "mods\\new\\gta3.img";
    AddOverlayCandidate(g_overlay, "models\\mainla.dir", updated_directory);
    AddOverlayCandidate(g_overlay, "models\\mainla.img", updated_image);

    std::string pinned_path;
    Require(FindExplicitArchivePathA("models\\mainla.dir", pinned_path),
        "The explicit archive directory path was not pinned.");
    Require(pinned_path == original_directory_path,
        "An active explicit archive path changed after a watcher update.");

    g_overlay.clear();
    g_archive_states.clear();
}

void TestVcsIdeOverlayMerge() {
    g_overlay.clear();
    g_ide_cache_paths.clear();
    g_ide_cache_generation = 0;
    g_ide_restart_log_sent = false;

    const std::string key = "data\\default.ide";
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create stock IDE fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods"),
        "Could not create IDE mods fixture root.");
    Require(EnsureDirectoryA(g_game_path + "mods\\low"),
        "Could not create low-priority IDE mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\high"),
        "Could not create high-priority IDE mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\newest"),
        "Could not create newest IDE mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\low\\data"),
        "Could not create low-priority IDE fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\high\\data"),
        "Could not create high-priority IDE fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\newest\\data"),
        "Could not create newest IDE fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\root"),
        "Could not create root-fallback IDE fixture folder.");

    WriteText(g_game_path + key,
        "objs\n"
        "310, stock_model, generic, 1, 80, 0\n"
        "320, stock_unique, generic, 1, 80, 0\n"
        "end\n");

    const std::string low_path = g_game_path + "mods\\low\\" + key;
    const std::string high_path = g_game_path + "mods\\high\\" + key;
    const std::string newest_path = g_game_path + "mods\\newest\\" + key;
    const std::string root_mod_path = g_game_path + "mods\\root\\default.ide";
    WriteText(low_path,
        "objs\n"
        "310, low_model, generic, 1, 90, 0\n"
        "311, low_unique, generic, 1, 90, 0\n"
        "end\n");
    WriteText(high_path,
        "objs\n"
        "310, high_model, generic, 1, 100, 0\n"
        "312, high_unique, generic, 1, 100, 0\n"
        "end\n");
    WriteText(root_mod_path,
        "objs\n"
        "330, modloader_model, generic, 1, 90, 0\n"
        "end\n");

    OverlayEntry low;
    low.full_path = low_path;
    low.mod_name = "Low";
    low.mod_id = 101;
    low.priority = 25;
    AddOverlayCandidate(g_overlay, key, low);

    OverlayEntry high;
    high.full_path = high_path;
    high.mod_name = "High";
    high.mod_id = 102;
    high.priority = 80;
    AddOverlayCandidate(g_overlay, key, high);

    OverlayEntry root_mod;
    root_mod.full_path = root_mod_path;
    root_mod.mod_name = "RootMod";
    root_mod.mod_id = 104;
    root_mod.priority = 50;
    AddOverlayCandidate(g_overlay, "default.ide", root_mod);

    std::string first_cache;
    Require(FindOverlayPathA((g_game_path + key).c_str(), first_cache),
        "The IDE path was not redirected to a merged cache.");
    const std::string first_merged = ReadText(first_cache);
    Require(first_merged.find("310 low_model") != std::string::npos &&
        first_merged.find("310 high_model") == std::string::npos &&
        first_merged.find("310 stock_model") == std::string::npos,
        "The IDE dominance merge did not preserve the first-store tie break for a key present in every custom store.");
    Require(first_merged.find("330 root_model") == std::string::npos &&
        first_merged.find("330 modloader_model") == std::string::npos,
        "The IDE merger incorrectly combined a root-level default.ide with data\\\\default.ide.");
    Require(first_merged.find("311 low_unique") != std::string::npos &&
        first_merged.find("312 high_unique") != std::string::npos &&
        first_merged.find("320 stock_unique") == std::string::npos,
        "The IDE merge did not preserve unique mod entries and original default-key removal.");

    std::string reused_cache;
    Require(FindIdeCachePathA(key, reused_cache) && reused_cache == first_cache,
        "The merged IDE cache path was not reused after its first build.");

    WriteText(newest_path,
        "objs\n"
        "310, newest_model, generic, 1, 110, 0\n"
        "313, newest_unique, generic, 1, 110, 0\n"
        "end\n");
    OverlayEntry newest;
    newest.full_path = newest_path;
    newest.mod_name = "Newest";
    newest.mod_id = 103;
    newest.priority = 100;
    AddOverlayCandidate(g_overlay, key, newest);
    InvalidateIdeCachePaths();

    std::string refreshed_cache;
    Require(FindOverlayPathA((g_game_path + key).c_str(), refreshed_cache),
        "The IDE cache was not rebuilt after a mod change.");
    Require(refreshed_cache != first_cache,
        "An IDE cache rebuild reused the old path while its previous file could still be open.");
    const std::string refreshed = ReadText(refreshed_cache);
    Require(refreshed.find("310 low_model") != std::string::npos &&
        refreshed.find("313 newest_unique") != std::string::npos,
        "The refreshed IDE cache did not preserve first-store dominance while adding the new mod's unique record.");
    Require(refreshed.find("310 stock_model") == std::string::npos &&
        refreshed.find("310 high_model") == std::string::npos &&
        refreshed.find("310 newest_model") == std::string::npos,
        "The refreshed IDE cache retained a non-dominant duplicate entry.");

    g_overlay.clear();
    g_ide_cache_paths.clear();
}

void TestVcsCarcolsOverlayMerge() {
    g_overlay.clear();
    g_carcols_cache_paths.clear();
    g_carcols_cache_generation = 0;
    g_carcols_restart_log_sent = false;

    const std::string key = "data\\carcols.dat";
    Require(EnsureDirectoryA(g_game_path + "data"),
        "Could not create stock carcols fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods"),
        "Could not create carcols mods fixture root.");
    Require(EnsureDirectoryA(g_game_path + "mods\\low"),
        "Could not create low-priority carcols mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\high"),
        "Could not create high-priority carcols mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\newest"),
        "Could not create newest carcols mod folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\low\\data"),
        "Could not create low-priority carcols fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\high\\data"),
        "Could not create high-priority carcols fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\newest\\data"),
        "Could not create newest carcols fixture folder.");
    Require(EnsureDirectoryA(g_game_path + "mods\\root"),
        "Could not create root-fallback carcols fixture folder.");

    WriteText(g_game_path + key,
        "col\n"
        "15.15.15\n"
        "202.202.202\n"
        "end\n"
        "car\n"
        "autogyro, -15,-16, -15,-16\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "end\n");

    const std::string low_path = g_game_path + "mods\\low\\" + key;
    const std::string high_path = g_game_path + "mods\\high\\" + key;
    const std::string newest_path = g_game_path + "mods\\newest\\" + key;
    const std::string root_path = g_game_path + "carcols.dat";
    const std::string root_mod_path = g_game_path + "mods\\root\\carcols.dat";
    WriteText(low_path,
        "col\n"
        "1.2.3\n"
        "4.5.6\n"
        "end\n"
        "car\n"
        "autogyro, 1,2\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "lowcar, 3,4\n"
        "end\n");
    WriteText(high_path,
        "col\n"
        "7.8.9\n"
        "10.11.12\n"
        "end\n"
        "car\n"
        "autogyro, 5,6\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "highcar, 7,8\n"
        "end\n");
    WriteText(root_path,
        "col\n1.1.1\n2.2.2\nend\n"
        "car\n"
        "autogyro, 0,1\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "rootcar, 1,2\n"
        "end\n");
    WriteText(root_mod_path,
        "col\n3.3.3\n4.4.4\nend\n"
        "car\n"
        "autogyro, 3,4\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "rootcar, 5,6\n"
        "end\n");

    OverlayEntry low;
    low.full_path = low_path;
    low.mod_name = "Low";
    low.mod_id = 201;
    low.priority = 25;
    AddOverlayCandidate(g_overlay, key, low);

    OverlayEntry high;
    high.full_path = high_path;
    high.mod_name = "High";
    high.mod_id = 202;
    high.priority = 80;
    AddOverlayCandidate(g_overlay, key, high);

    OverlayEntry root;
    root.full_path = root_path;
    root.mod_name = "";
    root.mod_id = 0;
    root.priority = 0;
    AddOverlayCandidate(g_overlay, "carcols.dat", root);

    OverlayEntry root_mod;
    root_mod.full_path = root_mod_path;
    root_mod.mod_name = "RootMod";
    root_mod.mod_id = 204;
    root_mod.priority = 50;
    AddOverlayCandidate(g_overlay, "carcols.dat", root_mod);

    std::string first_cache;
    Require(FindOverlayPathA((g_game_path + key).c_str(), first_cache),
        "The carcols path was not redirected to a merged cache.");
    const std::string first_merged = ReadText(first_cache);
    Require(first_merged.find("1 1 1") != std::string::npos &&
        first_merged.find("2 2 2") != std::string::npos,
        "The first custom carcols store did not dominate later palette rows.");
    Require(first_merged.find("7 8 9") == std::string::npos &&
        first_merged.find("1 2 3") == std::string::npos,
        "A later carcols palette store overrode the first custom store.");
    Require(first_merged.find("autogyro 0 1") != std::string::npos &&
        first_merged.find("autogyro 1 2") == std::string::npos &&
        first_merged.find("autogyro 5 6") == std::string::npos,
        "The first custom vehicle-colour store did not win the dominance tie.");
    Require(first_merged.find("rootcar 1 2") != std::string::npos &&
        first_merged.find("rootcar 5 6") == std::string::npos,
        "The first root-level carcols store did not retain upstream first-store dominance.");
    Require(first_merged.find("lowcar 3 4") != std::string::npos &&
        first_merged.find("highcar 7 8") != std::string::npos &&
        first_merged.find("admiral 10 10 74 74") != std::string::npos,
        "The carcols merge did not preserve unique vehicle assignments.");
    Require(first_merged.find("biplane -15 -16 -15 -16") != std::string::npos,
        "VCS negative sentinel colour IDs were not preserved as signed values.");

    std::string reused_cache;
    Require(FindCarcolsCachePathA(key, reused_cache) && reused_cache == first_cache,
        "The merged carcols cache path was not reused after its first build.");

    WriteText(newest_path,
        "col\n"
        "13.14.15\n"
        "16.17.18\n"
        "end\n"
        "car\n"
        "autogyro, 9,10\n"
        "admiral, 10,10, 74,74\n"
        "biplane, -15,-16, -15,-16\n"
        "newestcar, 11,12\n"
        "end\n");
    OverlayEntry newest;
    newest.full_path = newest_path;
    newest.mod_name = "Newest";
    newest.mod_id = 203;
    newest.priority = 100;
    AddOverlayCandidate(g_overlay, key, newest);
    InvalidateCarcolsCachePaths();

    std::string refreshed_cache;
    Require(FindOverlayPathA((g_game_path + key).c_str(), refreshed_cache),
        "The carcols cache was not rebuilt after a mod change.");
    Require(refreshed_cache != first_cache,
        "A carcols cache rebuild reused the old path while its previous file could still be open.");
    const std::string refreshed = ReadText(refreshed_cache);
    Require(refreshed.find("1 1 1") != std::string::npos &&
        refreshed.find("2 2 2") != std::string::npos &&
        refreshed.find("autogyro 0 1") != std::string::npos &&
        refreshed.find("newestcar 11 12") != std::string::npos,
        "The refreshed carcols cache did not preserve first-store dominance and the newest unique record.");
    Require(refreshed.find("autogyro 9 10") == std::string::npos &&
        refreshed.find("biplane -15 -16 -15 -16") != std::string::npos,
        "The refreshed carcols cache lost first-store or signed-sentinel semantics.");

    g_overlay.clear();
    g_carcols_cache_paths.clear();
    g_carcols_cache_generation = 0;
    g_carcols_restart_log_sent = false;
}

void TestCustomArchivePairGuard() {
    g_overlay.clear();
    g_archive_states.clear();

    const std::string directory_key = "models\\custom_assets.dir";
    const std::string image_key = "models\\custom_assets.img";
    std::string parsed_directory;
    std::string parsed_image;
    std::string archive_id;
    Require(GetArchivePairInfo(
        image_key, parsed_directory, parsed_image, archive_id),
        "A custom IMG archive pair was not recognized.");
    Require(parsed_directory == directory_key && parsed_image == image_key &&
        archive_id == "models\\custom_assets",
        "A custom IMG archive pair was mapped to incorrect relative paths.");
    Require(IsArchiveRelativePath(directory_key) && IsArchiveRelativePath(image_key),
        "Custom .dir/.img files were not recognized as an archive pair.");

    OverlayEntry directory;
    directory.full_path = g_game_path + "mods\\custom_mod\\models\\custom_assets.dir";
    directory.mod_id = 21;
    directory.priority = 100;
    AddOverlayCandidate(g_overlay, directory_key, directory);
    Require(IsIncompleteArchiveOverride(directory_key),
        "A custom archive with only its .dir file was not rejected.");

    OverlayEntry image;
    image.full_path = g_game_path + "mods\\other_mod\\models\\custom_assets.img";
    image.mod_id = 22;
    image.priority = 90;
    AddOverlayCandidate(g_overlay, image_key, image);
    Require(IsIncompleteArchiveOverride(image_key),
        "A custom archive pair assembled from different mods was incorrectly accepted.");

    OverlayEntry custom_image = image;
    custom_image.full_path = g_game_path + "mods\\custom_mod\\models\\custom_assets.img";
    custom_image.mod_id = 21;
    custom_image.priority = 10;
    AddOverlayCandidate(g_overlay, image_key, custom_image);
    Require(!IsIncompleteArchiveOverride(image_key),
        "A complete custom archive pair from one mod was incorrectly rejected.");

    OverlayEntry other_directory = directory;
    other_directory.full_path = g_game_path + "mods\\other_mod\\models\\custom_assets.dir";
    other_directory.mod_id = 22;
    other_directory.priority = 90;
    AddOverlayCandidate(g_overlay, directory_key, other_directory);

    const OverlayEntry* highest_directory = FindBestOverlay(g_overlay[directory_key]);
    Require(highest_directory && highest_directory->mod_id == 21,
        "The fixture did not create a higher-priority individual .dir candidate.");

    std::string first_open_path = highest_directory->full_path;
    PinExplicitArchivePairPath(directory_key, first_open_path);
    Require(first_open_path == other_directory.full_path,
        "The first opened archive file did not use the highest-ranked matching pair.");

    std::string pinned_image_path;
    Require(FindExplicitArchivePathA(image_key, pinned_image_path) &&
        pinned_image_path == image.full_path,
        "The .img half was not pinned to the same matching mod as the .dir half.");

    MarkExplicitArchivePairUsed(image_key);
    OverlayEntry updated_directory = other_directory;
    OverlayEntry updated_image = image;
    updated_directory.full_path = g_game_path + "mods\\replacement\\models\\custom_assets.dir";
    updated_image.full_path = g_game_path + "mods\\replacement\\models\\custom_assets.img";
    AddOverlayCandidate(g_overlay, directory_key, updated_directory);
    AddOverlayCandidate(g_overlay, image_key, updated_image);

    std::string pinned_path;
    Require(FindExplicitArchivePathA(image_key, pinned_path),
        "The custom IMG path was not pinned after the game opened its archive pair.");
    Require(pinned_path == image.full_path,
        "An active custom IMG archive pair changed paths after a watcher update.");

    g_overlay.clear();
    g_archive_states.clear();
}

} // namespace

int main() {
    try {
        g_game_path = MakeTempRoot();
        Require(EnsureDirectoryA(g_game_path + "models"),
            "Could not create initial stock IMG pair fixture folder.");
        for (const char* stem : {"mainla", "mall", "beach"}) {
            WriteText(g_game_path + "models\\" + stem + ".dir", "VCS DIR");
            WriteText(g_game_path + "models\\" + stem + ".img", "VCS IMG");
        }
        Require(EnsureDirectoryA(g_game_path + "data"),
            "Could not create initial VCS DAT fixture folder.");
        WriteText(g_game_path + "data\\gta_vcs.dat",
            "CDIMAGE MODELS\\MAINLA.IMG\r\n"
            "CDIMAGE MODELS\\MALL.IMG\r\n"
            "CDIMAGE MODELS\\BEACH.IMG\r\n");
        DiscoverOnDiskArchivePairs();
        DiscoverStockArchivesFromDataFile(g_game_path + "data\\gta_vcs.dat");
        TestImgV1Overlay();
        TestImgV2ArchiveConversion();
        TestImgV1WholeArchiveAndLooseOverlayMerge();
        TestGtaDatMerge();
        TestGtaVcDatAliasAndFallback();
        TestReadmeDatDirectiveMerge();
        TestDefaultDatVcsDirectives();
        TestVcsIdeOverlayMerge();
        TestVcsCarcolsOverlayMerge();
        TestCustomArchiveAutoRegistration();
        TestReclassifyResourceBackToLooseBeforeDatOpen();
        TestVirtualOverlayFilePathClassification();
        TestExtendedLengthPathHelpers();
        TestCreateFileOverlayHooks();
        TestFileAttributeOverlayHooks();
        TestArchivePairPathMapping();
        TestOverlayPriorityAndFallback();
        TestModLoaderPriorityTieOrder();
        TestStreamFilenamePriorityAcrossPaths();
        TestLoadedTxdOverlayChangeTracking();
        TestVcsExtendedStandardDataMergers();
        TestVcsExtendedDataMergeCache();
        TestVcsViceGxtCodecAndFxtInjection();
        TestVcsFxtFileOverlayCache();
        TestGxtAndScmFilenameOverlayLookup();
        TestAudioSamplePathSuffixLookup();
        TestTrackStreamPakFilenameLookup();
        TestSfxBankFilenameLookup();
        TestVcsStreamResourceClassification();
        TestUnsupportedBinaryAndScriptExtensionsAreCaseInsensitive();
        TestResourceRouting();
        TestDirectorylessVcsImgIsNotTreatedAsImgV1Pair();
        TestDirectorylessIndexRebuiltAfterDatRefresh();
        TestBridgeResolverReturnsSelectedLooseOverlay();
        TestStockArchiveDiscoveryFromVcsDat();
        TestCleoScriptsRemainDistinctFromGenericInstallation();
    TestStandardMoviesFxAndSpritesRouting();
        TestLooseStreamResourceFilenameLookup();
        TestDiscoveredArchiveRefreshRemovesStaleSpecs();
        TestArchivePairGuard();
        TestCustomArchivePairGuard();
        std::cout << "VCS std.vcsfs overlay tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VCS std.vcsfs overlay tests failed: " << error.what() << "\n";
        return 1;
    }
}
