#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace modloader {
namespace vcs_x64 {

struct ViceGxtTextEntry {
    std::string key;
    std::vector<std::uint16_t> value;
};

struct ViceGxtTable {
    std::string name;
    std::vector<ViceGxtTextEntry> entries;
};

struct ViceGxtFile {
    std::vector<ViceGxtTable> tables;
};

inline bool ViceGxtReadU32(
    const std::vector<std::uint8_t>& bytes, std::size_t offset,
    std::uint32_t& value) {
    if (offset > bytes.size() || bytes.size() - offset < 4) return false;
    value = static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
    return true;
}

inline void ViceGxtAppendU32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    bytes.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
}

inline std::string ViceGxtReadName(
    const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    std::string value;
    value.reserve(8);
    for (std::size_t i = 0; i < 8; ++i) {
        const char ch = static_cast<char>(bytes[offset + i]);
        if (ch == '\0') break;
        value.push_back(ch);
    }
    return value;
}

inline void ViceGxtAppendName(
    std::vector<std::uint8_t>& bytes, const std::string& value) {
    for (std::size_t i = 0; i < 8; ++i)
        bytes.push_back(i < value.size() ? static_cast<std::uint8_t>(value[i]) : 0);
}

inline bool ParseViceGxt(
    const std::vector<std::uint8_t>& bytes, ViceGxtFile& output,
    std::string* error = nullptr) {
    const auto fail = [&](const char* message) {
        if (error) *error = message;
        return false;
    };

    output.tables.clear();
    if (bytes.size() < 8 || std::memcmp(bytes.data(), "TABL", 4) != 0)
        return fail("VCS GXT does not begin with a TABL block.");

    std::uint32_t tabl_size = 0;
    if (!ViceGxtReadU32(bytes, 4, tabl_size) || tabl_size == 0 ||
        (tabl_size % 12) != 0 || tabl_size > bytes.size() - 8)
        return fail("VCS GXT has an invalid TABL block size.");

    const std::size_t table_count = tabl_size / 12;
    if (table_count == 0 || table_count > 512)
        return fail("VCS GXT has an unsupported table count.");

    for (std::size_t table_index = 0; table_index < table_count; ++table_index) {
        const std::size_t table_entry = 8 + table_index * 12;
        const std::string table_name = ViceGxtReadName(bytes, table_entry);
        std::uint32_t table_offset_u32 = 0;
        if (!ViceGxtReadU32(bytes, table_entry + 8, table_offset_u32))
            return fail("VCS GXT has a truncated TABL entry.");

        const std::size_t table_offset = table_offset_u32;
        const bool is_main = table_index == 0;
        if (is_main && table_name != "MAIN")
            return fail("The first VCS GXT table is not MAIN.");
        if (table_offset > bytes.size() || bytes.size() - table_offset < (is_main ? 8u : 16u))
            return fail("VCS GXT table offset is outside the file.");

        const std::size_t tkey_offset = table_offset + (is_main ? 0u : 8u);
        if (!is_main && ViceGxtReadName(bytes, table_offset) != table_name)
            return fail("VCS GXT auxiliary table name does not match its TABL entry.");
        if (std::memcmp(bytes.data() + tkey_offset, "TKEY", 4) != 0)
            return fail("VCS GXT table is missing its TKEY block.");

        std::uint32_t tkey_size = 0;
        if (!ViceGxtReadU32(bytes, tkey_offset + 4, tkey_size) ||
            (tkey_size % 12) != 0 ||
            tkey_size > bytes.size() - (tkey_offset + 8))
            return fail("VCS GXT has an invalid TKEY block size.");

        const std::size_t tdat_offset = tkey_offset + 8 + tkey_size;
        if (tdat_offset > bytes.size() || bytes.size() - tdat_offset < 8 ||
            std::memcmp(bytes.data() + tdat_offset, "TDAT", 4) != 0)
            return fail("VCS GXT table is missing its TDAT block.");

        std::uint32_t tdat_size = 0;
        if (!ViceGxtReadU32(bytes, tdat_offset + 4, tdat_size) ||
            tdat_size > bytes.size() - (tdat_offset + 8))
            return fail("VCS GXT has an invalid TDAT block size.");

        const std::size_t entry_count = tkey_size / 12;
        const std::size_t entries_offset = tkey_offset + 8;
        const std::size_t tdat_data_offset = tdat_offset + 8;
        ViceGxtTable table;
        table.name = table_name;
        table.entries.reserve(entry_count);

        for (std::size_t entry_index = 0; entry_index < entry_count; ++entry_index) {
            const std::size_t entry_offset = entries_offset + entry_index * 12;
            std::uint32_t string_offset_u32 = 0;
            if (!ViceGxtReadU32(bytes, entry_offset, string_offset_u32))
                return fail("VCS GXT has a truncated TKEY entry.");
            const std::size_t string_offset = string_offset_u32;
            if (string_offset >= tdat_size || tdat_size - string_offset < 2)
                return fail("VCS GXT string offset is outside its TDAT block.");

            ViceGxtTextEntry text;
            text.key = ViceGxtReadName(bytes, entry_offset + 4);
            if (text.key.empty())
                return fail("VCS GXT contains an empty text key.");

            std::size_t cursor = tdat_data_offset + string_offset;
            const std::size_t tdat_end = tdat_data_offset + tdat_size;
            bool terminated = false;
            while (cursor <= tdat_end && tdat_end - cursor >= 2) {
                const std::uint16_t character =
                    static_cast<std::uint16_t>(bytes[cursor]) |
                    (static_cast<std::uint16_t>(bytes[cursor + 1]) << 8);
                cursor += 2;
                if (character == 0) {
                    terminated = true;
                    break;
                }
                text.value.push_back(character);
            }
            if (!terminated)
                return fail("VCS GXT contains an unterminated UTF-16 text value.");
            table.entries.push_back(std::move(text));
        }

        output.tables.push_back(std::move(table));
    }

    return true;
}

inline bool WriteViceGxt(
    const ViceGxtFile& input, std::vector<std::uint8_t>& output,
    std::string* error = nullptr) {
    const auto fail = [&](const char* message) {
        if (error) *error = message;
        return false;
    };

    output.clear();
    if (input.tables.empty() || input.tables.front().name != "MAIN")
        return fail("VCS GXT output must contain MAIN as its first table.");
    if (input.tables.size() > 512)
        return fail("VCS GXT output contains too many tables.");

    struct EncodedTable {
        std::string name;
        std::vector<std::uint8_t> tkey;
        std::vector<std::uint8_t> tdat;
    };
    std::vector<EncodedTable> encoded;
    encoded.reserve(input.tables.size());

    for (const ViceGxtTable& table : input.tables) {
        if (table.name.empty() || table.name.size() > 8)
            return fail("VCS GXT table names must contain between 1 and 8 bytes.");
        if (table.entries.size() > std::numeric_limits<std::uint32_t>::max() / 12)
            return fail("VCS GXT table contains too many entries.");

        struct EncodedEntry {
            std::string key;
            std::uint32_t offset;
        };
        std::vector<EncodedEntry> entries;
        entries.reserve(table.entries.size());
        EncodedTable result;
        result.name = table.name;

        for (const ViceGxtTextEntry& text : table.entries) {
            if (text.key.empty() || text.key.size() > 8)
                return fail("VCS GXT text keys must contain between 1 and 8 bytes.");
            if (result.tdat.size() > std::numeric_limits<std::uint32_t>::max() - 2 ||
                text.value.size() >
                    (std::numeric_limits<std::uint32_t>::max() - result.tdat.size() - 2) / 2)
                return fail("VCS GXT TDAT block exceeds the 32-bit format limit.");

            EncodedEntry entry;
            entry.key = text.key;
            entry.offset = static_cast<std::uint32_t>(result.tdat.size());
            for (std::uint16_t character : text.value) {
                if (character == 0)
                    return fail("VCS GXT text values cannot contain embedded null characters.");
                result.tdat.push_back(static_cast<std::uint8_t>(character & 0xFF));
                result.tdat.push_back(static_cast<std::uint8_t>((character >> 8) & 0xFF));
            }
            result.tdat.push_back(0);
            result.tdat.push_back(0);
            entries.push_back(std::move(entry));
        }

        std::sort(entries.begin(), entries.end(),
            [](const EncodedEntry& left, const EncodedEntry& right) {
                return left.key < right.key;
            });
        for (const EncodedEntry& entry : entries) {
            ViceGxtAppendU32(result.tkey, entry.offset);
            ViceGxtAppendName(result.tkey, entry.key);
        }
        encoded.push_back(std::move(result));
    }

    const std::uint64_t tabl_size_64 = encoded.size() * 12ull;
    if (tabl_size_64 > std::numeric_limits<std::uint32_t>::max())
        return fail("VCS GXT TABL block exceeds the 32-bit format limit.");
    const std::uint32_t tabl_size = static_cast<std::uint32_t>(tabl_size_64);

    std::uint64_t current_offset = 8ull + tabl_size;
    std::vector<std::uint32_t> table_offsets;
    table_offsets.reserve(encoded.size());
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (current_offset > std::numeric_limits<std::uint32_t>::max())
            return fail("VCS GXT table offset exceeds the 32-bit format limit.");
        table_offsets.push_back(static_cast<std::uint32_t>(current_offset));
        current_offset += (i == 0 ? 0ull : 8ull) + 8ull +
            encoded[i].tkey.size() + 8ull + encoded[i].tdat.size();
    }

    std::vector<std::uint8_t> result;
    result.reserve(static_cast<std::size_t>(current_offset));
    result.insert(result.end(), {'T', 'A', 'B', 'L'});
    ViceGxtAppendU32(result, tabl_size);
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        ViceGxtAppendName(result, encoded[i].name);
        ViceGxtAppendU32(result, table_offsets[i]);
    }

    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (i != 0) ViceGxtAppendName(result, encoded[i].name);
        result.insert(result.end(), {'T', 'K', 'E', 'Y'});
        ViceGxtAppendU32(result, static_cast<std::uint32_t>(encoded[i].tkey.size()));
        result.insert(result.end(), encoded[i].tkey.begin(), encoded[i].tkey.end());
        result.insert(result.end(), {'T', 'D', 'A', 'T'});
        if (encoded[i].tdat.size() > std::numeric_limits<std::uint32_t>::max())
            return fail("VCS GXT TDAT block exceeds the 32-bit format limit.");
        ViceGxtAppendU32(result, static_cast<std::uint32_t>(encoded[i].tdat.size()));
        result.insert(result.end(), encoded[i].tdat.begin(), encoded[i].tdat.end());
    }

    if (result.size() != current_offset)
        return fail("VCS GXT output size does not match its computed table offsets.");
    output.swap(result);
    return true;
}

inline bool ParseFxtText(
    const std::string& content, std::vector<ViceGxtTextEntry>& output,
    std::string* error = nullptr) {
    (void)error;
    output.clear();
    std::istringstream input(content);
    std::string line;

    while (std::getline(input, line)) {
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) line.resize(comment);

        std::size_t separator = std::string::npos;
        for (std::size_t i = 0; i < line.size(); ++i) {
            const unsigned char ch = static_cast<unsigned char>(line[i]);
            if (ch == 0x20 || (ch >= 0x09 && ch <= 0x0D)) {
                separator = i;
                break;
            }
        }
        if (separator == std::string::npos || separator == 0 ||
            separator + 1 >= line.size())
            continue;

        std::string key = line.substr(0, separator);
        const std::size_t value_start = separator + 1;
        std::size_t last_non_whitespace = value_start;
        for (std::size_t i = value_start; i < line.size(); ++i) {
            const unsigned char ch = static_cast<unsigned char>(line[i]);
            if (!(ch == 0x20 || (ch >= 0x09 && ch <= 0x0D)))
                last_non_whitespace = i;
        }
        const std::size_t value_length = last_non_whitespace - value_start + 1;
        if (value_length == 0) continue;

        if (key.size() > 7) key.resize(7);
        for (char& ch : key)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));

        ViceGxtTextEntry entry;
        entry.key = std::move(key);
        entry.value.reserve(value_length);
        for (std::size_t i = 0; i < value_length; ++i)
            entry.value.push_back(static_cast<unsigned char>(line[value_start + i]));
        output.push_back(std::move(entry));
    }

    return true;
}

inline void MergeFxtIntoViceGxt(
    ViceGxtFile& gxt, const std::vector<ViceGxtTextEntry>& entries) {
    if (gxt.tables.empty()) return;
    ViceGxtTable& main = gxt.tables.front();
    for (const ViceGxtTextEntry& incoming : entries) {
        auto existing = std::find_if(main.entries.begin(), main.entries.end(),
            [&](const ViceGxtTextEntry& candidate) {
                return _stricmp(candidate.key.c_str(), incoming.key.c_str()) == 0;
            });
        if (existing != main.entries.end()) {
            existing->value = incoming.value;
        } else {
            main.entries.push_back(incoming);
        }
    }
}

} // namespace vcs_x64
} // namespace modloader
