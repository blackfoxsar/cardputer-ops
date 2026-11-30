#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace totp_core {

enum class TotpAlgo : uint8_t {
    SHA1 = 0,
    SHA256 = 1,
    SHA512 = 2,
};

struct TotpEntry {
    std::string name;
    std::string secret;  // Normalized uppercase unpadded Base32
    TotpAlgo algo = TotpAlgo::SHA1;
    uint8_t digits = 6;
    uint16_t period = 30;
};

// Extract an ASCII-only display name from a .txt filename (without extension).
// Rejects dotfiles, non-.txt files, empty stems, names > 48 chars, and non-ASCII bytes.
bool extractAsciiTxtName(const std::string& filename, std::string& out_name,
                         std::string* out_err = nullptr);

// Decode RFC 4648 Base32 (case-insensitive, skips spaces/hyphens/newlines, optional '=' padding).
bool decodeBase32(const std::string& input, std::vector<uint8_t>& out_bytes);

// Validate and normalize a Base32 secret to uppercase without padding/separators.
bool normalizeBase32(const std::string& input, std::string& out_norm);

// Parse TOTP file content (otpauth://totp/... URI, plain Base32 secret, or key=value lines).
// Always assigns out_entry.name = name.
bool parseTotpFileContent(const std::string& name, const std::string& content,
                          TotpEntry& out_entry, std::string* out_err = nullptr);

// Compute RFC 6238 TOTP code for the given UNIX timestamp.
bool computeTotp(const TotpEntry& entry, uint64_t unix_time,
                 std::string& out_code, uint32_t* out_remaining = nullptr);

// Format code with a space separator (e.g. "123 456", "1234 5678").
std::string formatCodeSpaced(const std::string& code);

const char* algoLabel(TotpAlgo algo);

// Serialize/deserialize LittleFS persistence format (tab-separated lines).
std::string serializeEntries(const std::vector<TotpEntry>& entries);
std::vector<TotpEntry> parseEntries(const std::string& raw);

}  // namespace totp_core
