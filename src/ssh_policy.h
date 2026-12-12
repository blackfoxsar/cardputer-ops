#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

namespace ssh_legacy {

enum Bits : uint32_t {
    NONE            = 0u,
    RSA_2048        = 1u << 0,
    RSA_1024        = 1u << 1,
    SSH_RSA         = 1u << 2,
    NISTP256        = 1u << 3,
    DH14_SHA256     = 1u << 4,
    DHGEX_SHA256    = 1u << 5,
    DH14_SHA1       = 1u << 6,
    DHGEX_SHA1      = 1u << 7,
    DH1_SHA1        = 1u << 8,
    HMAC_SHA2_NOETM = 1u << 9,
    HMAC_SHA1       = 1u << 10,
    AES_CBC         = 1u << 11,
    DES3_CBC        = 1u << 12,
};

// Migrating legacy=1 rows from 7-column hosts.csv enables all except 3des-cbc.
constexpr uint32_t COMPAT_DEFAULT_MASK =
    RSA_2048 | RSA_1024 | SSH_RSA | NISTP256 | DH14_SHA256 | DHGEX_SHA256 |
    DH14_SHA1 | DHGEX_SHA1 | DH1_SHA1 | HMAC_SHA2_NOETM | HMAC_SHA1 | AES_CBC;

constexpr uint32_t ALL_MASK = COMPAT_DEFAULT_MASK | DES3_CBC;

struct LegacyAlgoOption {
    uint32_t bit;
    const char* token;
    const char* label;
};

const LegacyAlgoOption* options();
size_t optionCount();

uint32_t parseMask(const std::string& spec);
std::string formatMask(uint32_t mask);
size_t countEnabled(uint32_t mask);
std::string summarizeMask(uint32_t mask);

}  // namespace ssh_legacy

namespace ssh_policy {

struct AlgoPolicy {
    std::string kex;
    std::string hostkeys;
    std::string ciphers;
    std::string hmacs;
    int rsa_min_size = 3072;
};

AlgoPolicy buildAlgoPolicy(bool legacy_enabled, uint32_t legacy_mask);

void secureZero(void* ptr, size_t len);
void secureClearString(std::string& s);

struct KeyAlgoInfo {
    std::string label;
    int rsa_bits = 0;
    bool is_legacy = false;
    bool valid = false;
};

KeyAlgoInfo inspectSshPubBlob(const uint8_t* data, size_t len);
KeyAlgoInfo inspectSshPubLine(const std::string& pub_line);
KeyAlgoInfo inspectOpenSshPrivKey(const std::string& priv_text);
KeyAlgoInfo inspectPemHeaderOnly(const std::string& priv_text);

}  // namespace ssh_policy
