#include "ssh_policy.h"

#include <cctype>
#include <cstring>
#include <vector>

namespace {

constexpr ssh_legacy::LegacyAlgoOption kLegacyOptions[] = {
    {ssh_legacy::RSA_2048,        "rsa-2048",     "RSA-2048 (min 2048b)"},
    {ssh_legacy::RSA_1024,        "rsa-1024",     "RSA-1024 (min 1024b!)"},
    {ssh_legacy::SSH_RSA,         "ssh-rsa",      "ssh-rsa (RSA-SHA1)"},
    {ssh_legacy::NISTP256,        "p256",         "ECDH/ECDSA P-256"},
    {ssh_legacy::DH14_SHA256,     "dh14-sha256",  "dh-group14-sha256"},
    {ssh_legacy::DHGEX_SHA256,    "dhgex-sha256", "dh-gex-sha256"},
    {ssh_legacy::DH14_SHA1,       "dh14-sha1",    "dh-group14-sha1"},
    {ssh_legacy::DHGEX_SHA1,      "dhgex-sha1",   "dh-gex-sha1"},
    {ssh_legacy::DH1_SHA1,        "dh1-sha1",     "dh-group1-sha1 (1024b!)"},
    {ssh_legacy::HMAC_SHA2_NOETM, "hmac-sha2",    "hmac-sha2 (non-EtM)"},
    {ssh_legacy::HMAC_SHA1,       "hmac-sha1",    "hmac-sha1 (SHA-1 MAC)"},
    {ssh_legacy::AES_CBC,         "aes-cbc",      "aes-cbc (128/192/256)"},
    {ssh_legacy::DES3_CBC,        "3des-cbc",     "3des-cbc (very weak!)"},
};

std::string trimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool decodeBase64(const std::string& in, std::vector<uint8_t>& out) {
    static const int8_t kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };

    out.clear();
    uint32_t val = 0;
    int valb = -8;
    bool seen_pad = false;
    for (unsigned char c : in) {
        if (std::isspace(c)) {
            continue;
        }
        if (c == '=') {
            seen_pad = true;
            continue;
        }
        if (seen_pad) {
            return false;
        }
        int8_t d = kTable[c];
        if (d < 0) {
            return false;
        }
        val = (val << 6) + static_cast<uint32_t>(d);
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<uint8_t>((val >> valb) & 0xFFu));
            valb -= 8;
        }
    }
    return !out.empty();
}

bool readUint32BE(const uint8_t* data, size_t len, size_t& off, uint32_t& out) {
    if (off > len || len - off < 4) {
        return false;
    }
    out = (static_cast<uint32_t>(data[off]) << 24) |
          (static_cast<uint32_t>(data[off + 1]) << 16) |
          (static_cast<uint32_t>(data[off + 2]) << 8) |
          static_cast<uint32_t>(data[off + 3]);
    off += 4;
    return true;
}

bool readWireString(const uint8_t* data, size_t len, size_t& off,
                    const uint8_t*& ptr, size_t& str_len) {
    uint32_t slen = 0;
    if (!readUint32BE(data, len, off, slen)) {
        return false;
    }
    if (slen > len - off) {
        return false;
    }
    ptr = data + off;
    str_len = slen;
    off += slen;
    return true;
}

int mpintBitLength(const uint8_t* buf, size_t len) {
    size_t i = 0;
    while (i < len && buf[i] == 0) {
        ++i;
    }
    if (i >= len) {
        return 0;
    }
    uint8_t first = buf[i];
    int msb = 0;
    while (first != 0) {
        ++msb;
        first >>= 1;
    }
    return static_cast<int>((len - i - 1) * 8) + msb;
}

}  // namespace

namespace ssh_legacy {

const LegacyAlgoOption* options() {
    return kLegacyOptions;
}

size_t optionCount() {
    return sizeof(kLegacyOptions) / sizeof(kLegacyOptions[0]);
}

uint32_t parseMask(const std::string& spec) {
    std::string trimmed = toLowerAscii(trimAscii(spec));
    if (trimmed.empty() || trimmed == "none" || trimmed == "0") {
        return NONE;
    }
    if (trimmed == "all") {
        return ALL_MASK;
    }

    uint32_t mask = NONE;
    size_t start = 0;
    while (start <= trimmed.size()) {
        size_t pos = trimmed.find(';', start);
        std::string tok = trimAscii(
            pos == std::string::npos ? trimmed.substr(start) : trimmed.substr(start, pos - start));
        if (!tok.empty()) {
            for (const auto& opt : kLegacyOptions) {
                if (tok == opt.token) {
                    mask |= opt.bit;
                    break;
                }
            }
        }
        if (pos == std::string::npos) {
            break;
        }
        start = pos + 1;
    }
    return mask;
}

std::string formatMask(uint32_t mask) {
    std::string out;
    for (const auto& opt : kLegacyOptions) {
        if ((mask & opt.bit) != 0) {
            if (!out.empty()) {
                out.push_back(';');
            }
            out += opt.token;
        }
    }
    return out;
}

size_t countEnabled(uint32_t mask) {
    size_t cnt = 0;
    for (const auto& opt : kLegacyOptions) {
        if ((mask & opt.bit) != 0) {
            ++cnt;
        }
    }
    return cnt;
}

std::string summarizeMask(uint32_t mask) {
    size_t cnt = countEnabled(mask);
    if (cnt == 0) {
        return "None (Enter to pick)";
    }
    std::string out = std::to_string(cnt) + ": ";
    bool first = true;
    for (const auto& opt : kLegacyOptions) {
        if ((mask & opt.bit) != 0) {
            if (!first) {
                out.push_back(',');
            }
            out += opt.token;
            first = false;
        }
    }
    return out;
}

}  // namespace ssh_legacy

namespace ssh_policy {

AlgoPolicy buildAlgoPolicy(bool legacy_enabled, uint32_t legacy_mask) {
    uint32_t m = legacy_enabled ? legacy_mask : 0u;

    AlgoPolicy pol;
    pol.kex =
        "curve25519-sha256,curve25519-sha256@libssh.org,"
        "ecdh-sha2-nistp384,ecdh-sha2-nistp521,"
        "diffie-hellman-group18-sha512,diffie-hellman-group16-sha512";

    pol.hostkeys =
        "ssh-ed25519,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,"
        "rsa-sha2-512,rsa-sha2-256";

    // LibSSH-ESP32/src/kex.c supported_methods excludes chacha20-poly1305.
    pol.ciphers =
        "aes256-gcm@openssh.com,aes128-gcm@openssh.com,"
        "aes256-ctr,aes192-ctr,aes128-ctr";

    pol.hmacs =
        "hmac-sha2-512-etm@openssh.com,hmac-sha2-256-etm@openssh.com";

    if ((m & ssh_legacy::NISTP256) != 0) {
        pol.kex += ",ecdh-sha2-nistp256";
        pol.hostkeys += ",ecdsa-sha2-nistp256";
    }
    if ((m & ssh_legacy::DHGEX_SHA256) != 0) {
        pol.kex += ",diffie-hellman-group-exchange-sha256";
    }
    if ((m & ssh_legacy::DH14_SHA256) != 0) {
        pol.kex += ",diffie-hellman-group14-sha256";
    }
    if ((m & ssh_legacy::DH14_SHA1) != 0) {
        pol.kex += ",diffie-hellman-group14-sha1";
    }
    if ((m & ssh_legacy::DHGEX_SHA1) != 0) {
        pol.kex += ",diffie-hellman-group-exchange-sha1";
    }
    if ((m & ssh_legacy::DH1_SHA1) != 0) {
        pol.kex += ",diffie-hellman-group1-sha1";
    }

    if ((m & ssh_legacy::SSH_RSA) != 0) {
        pol.hostkeys += ",ssh-rsa";
    }

    if ((m & ssh_legacy::AES_CBC) != 0) {
        pol.ciphers += ",aes256-cbc,aes192-cbc,aes128-cbc";
    }
    if ((m & ssh_legacy::DES3_CBC) != 0) {
        pol.ciphers += ",3des-cbc";
    }

    if ((m & ssh_legacy::HMAC_SHA2_NOETM) != 0) {
        pol.hmacs += ",hmac-sha2-512,hmac-sha2-256";
    }
    if ((m & ssh_legacy::HMAC_SHA1) != 0) {
        pol.hmacs += ",hmac-sha1-etm@openssh.com,hmac-sha1";
    }

    if ((m & ssh_legacy::RSA_1024) != 0) {
        pol.rsa_min_size = 1024;
    } else if ((m & ssh_legacy::RSA_2048) != 0) {
        pol.rsa_min_size = 2048;
    } else {
        pol.rsa_min_size = 3072;
    }

    return pol;
}

void secureZero(void* ptr, size_t len) {
    if (!ptr || len == 0) {
        return;
    }
    volatile uint8_t* p = static_cast<volatile uint8_t*>(ptr);
    while (len-- > 0) {
        *p++ = 0;
    }
}

void secureClearString(std::string& s) {
    if (!s.empty()) {
        secureZero(&s[0], s.size());
    }
    s.clear();
}

KeyAlgoInfo inspectSshPubBlob(const uint8_t* data, size_t len) {
    KeyAlgoInfo info;
    if (!data || len == 0) {
        return info;
    }

    size_t off = 0;
    const uint8_t* type_ptr = nullptr;
    size_t type_len = 0;
    if (!readWireString(data, len, off, type_ptr, type_len)) {
        return info;
    }

    std::string ktype(reinterpret_cast<const char*>(type_ptr), type_len);
    if (ktype == "ssh-ed25519") {
        info.label = "ED25519";
        info.is_legacy = false;
        info.valid = true;
    } else if (ktype == "ecdsa-sha2-nistp384") {
        info.label = "ECDSA-384";
        info.is_legacy = false;
        info.valid = true;
    } else if (ktype == "ecdsa-sha2-nistp521") {
        info.label = "ECDSA-521";
        info.is_legacy = false;
        info.valid = true;
    } else if (ktype == "ecdsa-sha2-nistp256") {
        info.label = "ECDSA-256";
        info.is_legacy = true;
        info.valid = true;
    } else if (ktype == "ssh-rsa") {
        const uint8_t* e_ptr = nullptr;
        size_t e_len = 0;
        const uint8_t* n_ptr = nullptr;
        size_t n_len = 0;
        if (!readWireString(data, len, off, e_ptr, e_len) ||
            !readWireString(data, len, off, n_ptr, n_len)) {
            return info;
        }
        int bits = mpintBitLength(n_ptr, n_len);
        if (bits > 0) {
            info.rsa_bits = bits;
            info.label = "RSA-" + std::to_string(bits);
            info.is_legacy = (bits < 3072);
            info.valid = true;
        }
    } else if (ktype == "ssh-dss") {
        info.label = "DSA";
        info.is_legacy = true;
        info.valid = true;
    }

    return info;
}

KeyAlgoInfo inspectSshPubLine(const std::string& pub_line) {
    KeyAlgoInfo info;
    std::string s = trimAscii(pub_line);
    if (s.empty()) {
        return info;
    }

    size_t pos = 0;
    auto nextToken = [&]() -> std::string {
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) {
            ++pos;
        }
        size_t start = pos;
        while (pos < s.size() && !std::isspace(static_cast<unsigned char>(s[pos]))) {
            ++pos;
        }
        return s.substr(start, pos - start);
    };

    // Standard OpenSSH .pub format: "<key-type> <base64-blob> [comment]"
    // Also tolerate optional options prefix or bare base64 blob fallback.
    std::string tok1 = nextToken();
    std::string tok2 = nextToken();
    if (tok1.empty()) {
        return info;
    }

    std::vector<uint8_t> blob;
    if (!tok2.empty() && decodeBase64(tok2, blob)) {
        info = inspectSshPubBlob(blob.data(), blob.size());
        if (info.valid) {
            return info;
        }
    }

    if (decodeBase64(tok1, blob)) {
        info = inspectSshPubBlob(blob.data(), blob.size());
    }
    return info;
}

KeyAlgoInfo inspectOpenSshPrivKey(const std::string& priv_text) {
    KeyAlgoInfo info;
    static const char kBegin[] = "-----BEGIN OPENSSH PRIVATE KEY-----";
    static const char kEnd[] = "-----END OPENSSH PRIVATE KEY-----";

    size_t bpos = priv_text.find(kBegin);
    if (bpos == std::string::npos) {
        return info;
    }
    bpos += sizeof(kBegin) - 1;
    size_t epos = priv_text.find(kEnd, bpos);
    if (epos == std::string::npos) {
        return info;
    }

    std::vector<uint8_t> raw;
    if (!decodeBase64(priv_text.substr(bpos, epos - bpos), raw)) {
        return info;
    }

    static const char kMagic[15] = "openssh-key-v1";
    if (raw.size() < sizeof(kMagic) || std::memcmp(raw.data(), kMagic, sizeof(kMagic)) != 0) {
        secureZero(raw.data(), raw.size());
        return info;
    }

    size_t off = sizeof(kMagic);
    const uint8_t* tmp_ptr = nullptr;
    size_t tmp_len = 0;
    // Skip ciphername, kdfname, kdfoptions (unencrypted metadata even for encrypted keys)
    if (readWireString(raw.data(), raw.size(), off, tmp_ptr, tmp_len) &&
        readWireString(raw.data(), raw.size(), off, tmp_ptr, tmp_len) &&
        readWireString(raw.data(), raw.size(), off, tmp_ptr, tmp_len)) {
        uint32_t nkeys = 0;
        if (readUint32BE(raw.data(), raw.size(), off, nkeys) && nkeys >= 1) {
            const uint8_t* pub_ptr = nullptr;
            size_t pub_len = 0;
            if (readWireString(raw.data(), raw.size(), off, pub_ptr, pub_len)) {
                info = inspectSshPubBlob(pub_ptr, pub_len);
            }
        }
    }

    secureZero(raw.data(), raw.size());
    return info;
}

KeyAlgoInfo inspectPemHeaderOnly(const std::string& priv_text) {
    KeyAlgoInfo info;
    if (priv_text.find("-----BEGIN RSA PRIVATE KEY-----") != std::string::npos) {
        info.label = "RSA(ENC)";
        info.valid = true;
    } else if (priv_text.find("-----BEGIN EC PRIVATE KEY-----") != std::string::npos) {
        info.label = "EC(ENC)";
        info.valid = true;
    } else if (priv_text.find("-----BEGIN ENCRYPTED PRIVATE KEY-----") != std::string::npos) {
        info.label = "PKCS8(ENC)";
        info.valid = true;
    }
    return info;
}

}  // namespace ssh_policy
