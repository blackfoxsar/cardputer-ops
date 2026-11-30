#include "totp_core.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace {

constexpr size_t kMaxNameLen = 48;
constexpr size_t kMaxSecretBytes = 128;

void setErr(std::string* out_err, const char* msg) {
    if (out_err) *out_err = msg;
}

std::string trimAscii(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool startsWithNoCase(const std::string& s, const char* prefix) {
    size_t plen = std::strlen(prefix);
    if (s.size() < plen) return false;
    for (size_t i = 0; i < plen; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool endsWithNoCase(const std::string& s, const char* suffix) {
    size_t slen = std::strlen(suffix);
    if (s.size() < slen) return false;
    size_t off = s.size() - slen;
    for (size_t i = 0; i < slen; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[off + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string urlDecode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hexVal(s[i + 1]);
            int lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        } else if (s[i] == '+') {
            out.push_back(' ');
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

bool parseUintStrict(const std::string& s, uint32_t& out_val) {
    if (s.empty()) return false;
    uint64_t acc = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        acc = acc * 10 + static_cast<uint64_t>(c - '0');
        if (acc > 0xFFFFFFFFULL) return false;
    }
    out_val = static_cast<uint32_t>(acc);
    return true;
}

bool parseAlgo(const std::string& raw, totp_core::TotpAlgo& out_algo) {
    std::string low = toLowerAscii(trimAscii(raw));
    if (low == "sha1" || low == "sha-1") {
        out_algo = totp_core::TotpAlgo::SHA1;
        return true;
    }
    if (low == "sha256" || low == "sha-256") {
        out_algo = totp_core::TotpAlgo::SHA256;
        return true;
    }
    if (low == "sha512" || low == "sha-512") {
        out_algo = totp_core::TotpAlgo::SHA512;
        return true;
    }
    return false;
}

// ── Self-contained SHA-1 / SHA-256 / SHA-512 & HMAC ──────────────────────────

inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }
inline uint32_t rotl32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32 - n)); }
inline uint64_t rotr64(uint64_t x, uint64_t n) { return (x >> n) | (x << (64 - n)); }

inline uint32_t loadBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void storeBe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

inline uint64_t loadBe64(const uint8_t* p) {
    return (static_cast<uint64_t>(loadBe32(p)) << 32) |
           static_cast<uint64_t>(loadBe32(p + 4));
}

inline void storeBe64(uint8_t* p, uint64_t v) {
    storeBe32(p, static_cast<uint32_t>(v >> 32));
    storeBe32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
}

std::vector<uint8_t> sha1Digest(const uint8_t* data, size_t len) {
    uint32_t h0 = 0x67452301U;
    uint32_t h1 = 0xEFCDAB89U;
    uint32_t h2 = 0x98BADCFEU;
    uint32_t h3 = 0x10325476U;
    uint32_t h4 = 0xC3D2E1F0U;

    std::vector<uint8_t> msg(data, data + len);
    uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) {
        msg.push_back(0x00);
    }
    uint8_t len_buf[8];
    storeBe64(len_buf, bit_len);
    msg.insert(msg.end(), len_buf, len_buf + 8);

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = loadBe32(&msg[off + i * 4]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999U;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1U;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCU;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6U;
            }
            uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl32(b, 30);
            b = a;
            a = temp;
        }

        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    std::vector<uint8_t> out(20);
    storeBe32(&out[0], h0);
    storeBe32(&out[4], h1);
    storeBe32(&out[8], h2);
    storeBe32(&out[12], h3);
    storeBe32(&out[16], h4);
    return out;
}

std::vector<uint8_t> sha256Digest(const uint8_t* data, size_t len) {
    static constexpr uint32_t k[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    uint32_t h[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    std::vector<uint8_t> msg(data, data + len);
    uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) {
        msg.push_back(0x00);
    }
    uint8_t len_buf[8];
    storeBe64(len_buf, bit_len);
    msg.insert(msg.end(), len_buf, len_buf + 8);

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = loadBe32(&msg[off + i * 4]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    std::vector<uint8_t> out(32);
    for (int i = 0; i < 8; ++i) {
        storeBe32(&out[i * 4], h[i]);
    }
    return out;
}

std::vector<uint8_t> sha512Digest(const uint8_t* data, size_t len) {
    static constexpr uint64_t k[80] = {
        0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
        0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
        0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
        0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
        0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
        0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
        0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
        0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
        0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
        0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
        0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
        0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
        0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
        0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
        0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
        0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
        0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
        0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
        0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
        0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
    };

    uint64_t h[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
        0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
        0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
    };

    std::vector<uint8_t> msg(data, data + len);
    uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 128) != 112) {
        msg.push_back(0x00);
    }
    // 128-bit big-endian bit length (high 64 bits are 0 for lengths < 2^61 bytes)
    for (int i = 0; i < 8; ++i) msg.push_back(0x00);
    uint8_t len_buf[8];
    storeBe64(len_buf, bit_len);
    msg.insert(msg.end(), len_buf, len_buf + 8);

    for (size_t off = 0; off < msg.size(); off += 128) {
        uint64_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = loadBe64(&msg[off + i * 8]);
        }
        for (int i = 16; i < 80; ++i) {
            uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
            uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint64_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint64_t e = h[4], f = h[5], g = h[6], hh = h[7];

        for (int i = 0; i < 80; ++i) {
            uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
            uint64_t ch = (e & f) ^ ((~e) & g);
            uint64_t temp1 = hh + S1 + ch + k[i] + w[i];
            uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
            uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint64_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }

    std::vector<uint8_t> out(64);
    for (int i = 0; i < 8; ++i) {
        storeBe64(&out[i * 8], h[i]);
    }
    return out;
}

std::vector<uint8_t> computeHash(totp_core::TotpAlgo algo, const uint8_t* data, size_t len) {
    switch (algo) {
        case totp_core::TotpAlgo::SHA256: return sha256Digest(data, len);
        case totp_core::TotpAlgo::SHA512: return sha512Digest(data, len);
        default: return sha1Digest(data, len);
    }
}

std::vector<uint8_t> computeHmac(totp_core::TotpAlgo algo,
                                 const std::vector<uint8_t>& key,
                                 const uint8_t* msg, size_t msg_len) {
    size_t block_size = (algo == totp_core::TotpAlgo::SHA512) ? 128 : 64;

    std::vector<uint8_t> k_pad(block_size, 0x00);
    if (key.size() > block_size) {
        std::vector<uint8_t> hashed = computeHash(algo, key.data(), key.size());
        std::copy(hashed.begin(), hashed.end(), k_pad.begin());
    } else {
        std::copy(key.begin(), key.end(), k_pad.begin());
    }

    std::vector<uint8_t> inner;
    inner.reserve(block_size + msg_len);
    for (size_t i = 0; i < block_size; ++i) {
        inner.push_back(static_cast<uint8_t>(k_pad[i] ^ 0x36));
    }
    inner.insert(inner.end(), msg, msg + msg_len);
    std::vector<uint8_t> inner_hash = computeHash(algo, inner.data(), inner.size());

    std::vector<uint8_t> outer;
    outer.reserve(block_size + inner_hash.size());
    for (size_t i = 0; i < block_size; ++i) {
        outer.push_back(static_cast<uint8_t>(k_pad[i] ^ 0x5C));
    }
    outer.insert(outer.end(), inner_hash.begin(), inner_hash.end());
    return computeHash(algo, outer.data(), outer.size());
}

}  // namespace

namespace totp_core {

bool extractAsciiTxtName(const std::string& filename, std::string& out_name,
                         std::string* out_err) {
    out_name.clear();
    size_t slash = filename.find_last_of('/');
    std::string base = (slash == std::string::npos) ? filename : filename.substr(slash + 1);

    if (base.empty() || base[0] == '.') {
        setErr(out_err, "Hidden or empty filename");
        return false;
    }
    if (base.size() <= 4 || !endsWithNoCase(base, ".txt")) {
        setErr(out_err, "Not a .txt file");
        return false;
    }

    std::string stem = trimAscii(base.substr(0, base.size() - 4));
    if (stem.empty()) {
        setErr(out_err, "Empty TOTP name");
        return false;
    }

    for (unsigned char uc : stem) {
        if (uc < 0x20 || uc > 0x7E) {
            setErr(out_err, "ASCII filenames only");
            return false;
        }
    }

    if (stem.size() > kMaxNameLen) {
        setErr(out_err, "Name > 48 chars");
        return false;
    }

    out_name = stem;
    return true;
}

bool decodeBase32(const std::string& input, std::vector<uint8_t>& out_bytes) {
    out_bytes.clear();
    uint32_t buffer = 0;
    int bits_left = 0;
    bool seen_pad = false;

    for (char raw : input) {
        if (raw == ' ' || raw == '-' || raw == '\r' || raw == '\n' || raw == '\t') {
            continue;
        }
        if (raw == '=') {
            seen_pad = true;
            continue;
        }
        if (seen_pad) {
            out_bytes.clear();
            return false;
        }

        int val = -1;
        char c = static_cast<char>(std::toupper(static_cast<unsigned char>(raw)));
        if (c >= 'A' && c <= 'Z') {
            val = c - 'A';
        } else if (c >= '2' && c <= '7') {
            val = 26 + (c - '2');
        } else {
            out_bytes.clear();
            return false;
        }

        buffer = (buffer << 5) | static_cast<uint32_t>(val);
        bits_left += 5;
        if (bits_left >= 8) {
            bits_left -= 8;
            out_bytes.push_back(static_cast<uint8_t>((buffer >> bits_left) & 0xFF));
        }
    }

    if (out_bytes.empty() || out_bytes.size() > kMaxSecretBytes) {
        out_bytes.clear();
        return false;
    }
    return true;
}

bool normalizeBase32(const std::string& input, std::string& out_norm) {
    out_norm.clear();
    std::vector<uint8_t> decoded;
    if (!decodeBase32(input, decoded)) {
        return false;
    }
    for (char raw : input) {
        if (raw == ' ' || raw == '-' || raw == '\r' || raw == '\n' || raw == '\t' || raw == '=') {
            continue;
        }
        out_norm.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(raw))));
    }
    return !out_norm.empty();
}

bool parseTotpFileContent(const std::string& name, const std::string& content,
                          TotpEntry& out_entry, std::string* out_err) {
    if (name.empty() || name.size() > kMaxNameLen) {
        setErr(out_err, "Invalid TOTP name");
        return false;
    }
    for (unsigned char uc : name) {
        if (uc < 0x20 || uc > 0x7E) {
            setErr(out_err, "ASCII name required");
            return false;
        }
    }

    // Strip optional UTF-8 BOM
    std::string body = content;
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEF &&
        static_cast<unsigned char>(body[1]) == 0xBB &&
        static_cast<unsigned char>(body[2]) == 0xBF) {
        body.erase(0, 3);
    }

    out_entry = TotpEntry{};
    out_entry.name = name;

    std::string trimmed = trimAscii(body);
    if (trimmed.empty()) {
        setErr(out_err, "Empty .txt file");
        return false;
    }

    // Collect non-empty lines
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < body.size()) {
        size_t nl = body.find('\n', pos);
        std::string line = (nl == std::string::npos) ? body.substr(pos) : body.substr(pos, nl - pos);
        line = trimAscii(line);
        if (!line.empty()) {
            lines.push_back(line);
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }

    if (lines.empty()) {
        setErr(out_err, "Empty .txt file");
        return false;
    }

    std::string raw_secret;
    std::string raw_algo;
    std::string raw_digits;
    std::string raw_period;

    if (startsWithNoCase(lines[0], "otpauth://")) {
        const std::string& uri = lines[0];
        if (!startsWithNoCase(uri, "otpauth://totp/")) {
            setErr(out_err, "Only otpauth://totp/ supported");
            return false;
        }
        size_t q = uri.find('?');
        if (q == std::string::npos || q + 1 >= uri.size()) {
            setErr(out_err, "Missing URI query params");
            return false;
        }
        std::string query = uri.substr(q + 1);
        size_t qp = 0;
        while (qp < query.size()) {
            size_t amp = query.find('&', qp);
            std::string pair = (amp == std::string::npos) ? query.substr(qp) : query.substr(qp, amp - qp);
            size_t eq = pair.find('=');
            if (eq != std::string::npos) {
                std::string k = toLowerAscii(urlDecode(pair.substr(0, eq)));
                std::string v = urlDecode(pair.substr(eq + 1));
                if (k == "secret") raw_secret = v;
                else if (k == "algorithm") raw_algo = v;
                else if (k == "digits") raw_digits = v;
                else if (k == "period") raw_period = v;
            }
            if (amp == std::string::npos) break;
            qp = amp + 1;
        }
    } else {
        // Check if lines use known key=value fields (must not confuse trailing Base32 '=')
        bool has_kv = false;
        for (const auto& line : lines) {
            size_t eq = line.find('=');
            if (eq != std::string::npos && eq > 0) {
                std::string k = toLowerAscii(trimAscii(line.substr(0, eq)));
                if (k == "secret" || k == "algorithm" || k == "algo" ||
                    k == "digits" || k == "period") {
                    has_kv = true;
                    std::string v = trimAscii(line.substr(eq + 1));
                    if (k == "secret") raw_secret = v;
                    else if (k == "algorithm" || k == "algo") raw_algo = v;
                    else if (k == "digits") raw_digits = v;
                    else if (k == "period") raw_period = v;
                }
            }
        }
        if (!has_kv) {
            raw_secret = lines[0];
        }
    }

    if (!normalizeBase32(raw_secret, out_entry.secret)) {
        setErr(out_err, "Invalid Base32 secret");
        return false;
    }

    if (!raw_algo.empty()) {
        if (!parseAlgo(raw_algo, out_entry.algo)) {
            setErr(out_err, "Unsupported algorithm");
            return false;
        }
    }

    if (!raw_digits.empty()) {
        uint32_t d = 0;
        if (!parseUintStrict(trimAscii(raw_digits), d) || d < 6 || d > 8) {
            setErr(out_err, "Digits must be 6-8");
            return false;
        }
        out_entry.digits = static_cast<uint8_t>(d);
    }

    if (!raw_period.empty()) {
        uint32_t p = 0;
        if (!parseUintStrict(trimAscii(raw_period), p) || p < 15 || p > 300) {
            setErr(out_err, "Period must be 15-300s");
            return false;
        }
        out_entry.period = static_cast<uint16_t>(p);
    }

    return true;
}

bool computeTotp(const TotpEntry& entry, uint64_t unix_time,
                 std::string& out_code, uint32_t* out_remaining) {
    out_code.clear();
    if (entry.period < 15 || entry.period > 300 || entry.digits < 6 || entry.digits > 8) {
        return false;
    }

    std::vector<uint8_t> key;
    if (!decodeBase32(entry.secret, key)) {
        return false;
    }

    uint64_t counter = unix_time / entry.period;
    uint8_t msg[8];
    storeBe64(msg, counter);

    std::vector<uint8_t> hmac = computeHmac(entry.algo, key, msg, sizeof(msg));
    if (hmac.size() < 20) {
        return false;
    }

    size_t offset = hmac.back() & 0x0F;
    if (offset + 3 >= hmac.size()) {
        return false;
    }

    uint32_t bin_code =
        ((static_cast<uint32_t>(hmac[offset]) & 0x7F) << 24) |
        ((static_cast<uint32_t>(hmac[offset + 1]) & 0xFF) << 16) |
        ((static_cast<uint32_t>(hmac[offset + 2]) & 0xFF) << 8) |
        (static_cast<uint32_t>(hmac[offset + 3]) & 0xFF);

    uint32_t mod = 1;
    for (uint8_t i = 0; i < entry.digits; ++i) {
        mod *= 10U;
    }
    uint32_t otp = bin_code % mod;

    out_code.assign(entry.digits, '0');
    for (int i = static_cast<int>(entry.digits) - 1; i >= 0; --i) {
        out_code[static_cast<size_t>(i)] = static_cast<char>('0' + (otp % 10U));
        otp /= 10U;
    }

    if (out_remaining) {
        *out_remaining = entry.period - static_cast<uint32_t>(unix_time % entry.period);
    }
    return true;
}

std::string formatCodeSpaced(const std::string& code) {
    if (code.size() == 6) {
        return code.substr(0, 3) + " " + code.substr(3, 3);
    }
    if (code.size() == 7) {
        return code.substr(0, 3) + " " + code.substr(3, 4);
    }
    if (code.size() == 8) {
        return code.substr(0, 4) + " " + code.substr(4, 4);
    }
    return code;
}

const char* algoLabel(TotpAlgo algo) {
    switch (algo) {
        case TotpAlgo::SHA256: return "SHA256";
        case TotpAlgo::SHA512: return "SHA512";
        default: return "SHA1";
    }
}

std::string serializeEntries(const std::vector<TotpEntry>& entries) {
    std::string out;
    for (const auto& e : entries) {
        out += e.name;
        out.push_back('\t');
        out += e.secret;
        out.push_back('\t');
        out += algoLabel(e.algo);
        out.push_back('\t');
        out += std::to_string(e.digits);
        out.push_back('\t');
        out += std::to_string(e.period);
        out.push_back('\n');
    }
    return out;
}

std::vector<TotpEntry> parseEntries(const std::string& raw) {
    std::vector<TotpEntry> entries;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t nl = raw.find('\n', pos);
        std::string line = (nl == std::string::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        if (!line.empty()) {
            std::vector<std::string> fields;
            size_t fp = 0;
            while (fp <= line.size()) {
                size_t tab = line.find('\t', fp);
                if (tab == std::string::npos) {
                    fields.push_back(line.substr(fp));
                    break;
                }
                fields.push_back(line.substr(fp, tab - fp));
                fp = tab + 1;
            }

            if (fields.size() >= 5) {
                TotpEntry e;
                bool ok = !fields[0].empty() && fields[0].size() <= kMaxNameLen;
                for (unsigned char uc : fields[0]) {
                    if (uc < 0x20 || uc > 0x7E) ok = false;
                }
                e.name = fields[0];
                if (ok && normalizeBase32(fields[1], e.secret) && parseAlgo(fields[2], e.algo)) {
                    uint32_t d = 0, p = 0;
                    if (parseUintStrict(fields[3], d) && d >= 6 && d <= 8 &&
                        parseUintStrict(fields[4], p) && p >= 15 && p <= 300) {
                        e.digits = static_cast<uint8_t>(d);
                        e.period = static_cast<uint16_t>(p);
                        entries.push_back(std::move(e));
                    }
                }
            }
        }

        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return entries;
}

}  // namespace totp_core
