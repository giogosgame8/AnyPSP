#include "libs/prx/prx_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <unordered_map>
#include <vector>

namespace anypsp::prx {
namespace {

// ---------- Adler-32 (RFC 1950) ----------
uint32_t calc_adler32(uint32_t adler, const uint8_t* data, size_t len) {
    constexpr uint32_t kMod = 65521u;
    uint32_t s1 = adler & 0xFFFFu;
    uint32_t s2 = (adler >> 16) & 0xFFFFu;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16) | s1;
}

void sceAdler32(CpuContext* ctx) {
    uint32_t adler = ctx->r[4];
    const uint32_t buf = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && buf != 0 && len > 0) {
        std::vector<uint8_t> tmp(len);
        ctx->mem->read_block(buf, tmp.data(), len);
        adler = calc_adler32(adler, tmp.data(), len);
    }
    ctx->r[2] = adler;
}

// ---------- MD5 (RFC 1321) ----------
struct Md5State {
    uint32_t h[4] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u};
    uint64_t total_len = 0;
    std::vector<uint8_t> buf;
};

constexpr uint32_t kMd5Shift[64] = {
    7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
    5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
    4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
    6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
};
constexpr uint32_t kMd5K[64] = {
    0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
    0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
    0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
    0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
    0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
    0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
    0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
    0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
};

inline uint32_t rotl32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32u - n)); }

void md5_compress(Md5State& st, const uint8_t block[64]) {
    uint32_t m[16]{};
    for (int i = 0; i < 16; ++i) {
        m[i] = static_cast<uint32_t>(block[i * 4]) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 8) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 3]) << 24);
    }
    uint32_t a = st.h[0], b = st.h[1], c = st.h[2], d = st.h[3];
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t f = 0, g = 0;
        if (i < 16) { f = (b & c) | ((~b) & d); g = i; }
        else if (i < 32) { f = (d & b) | ((~d) & c); g = (5u * i + 1u) % 16u; }
        else if (i < 48) { f = b ^ c ^ d; g = (3u * i + 5u) % 16u; }
        else { f = c ^ (b | (~d)); g = (7u * i) % 16u; }
        const uint32_t tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + kMd5K[i] + m[g], kMd5Shift[i]);
        a = tmp;
    }
    st.h[0] += a; st.h[1] += b; st.h[2] += c; st.h[3] += d;
}

template <typename State, typename Compress>
void hash_update(State& st, const uint8_t* data, size_t len, Compress compress) {
    st.total_len += len;
    if (!len) return;
    if (!st.buf.empty()) {
        const size_t n = std::min(len, 64 - st.buf.size());
        st.buf.insert(st.buf.end(), data, data + n);
        data += n; len -= n;
        if (st.buf.size() == 64) { compress(st, st.buf.data()); st.buf.clear(); }
    }
    while (len >= 64) {
        compress(st, data);
        data += 64; len -= 64;
    }
    if (len) st.buf.insert(st.buf.end(), data, data + len);
}

void md5_update(Md5State& st, const uint8_t* data, size_t len) {
    hash_update(st, data, len, md5_compress);
}

std::array<uint8_t, 16> md5_final(Md5State& st) {
    const uint64_t bit_len = st.total_len * 8ULL;
    st.buf.push_back(0x80u);
    while ((st.buf.size() % 64u) != 56u) st.buf.push_back(0x00u);
    for (int i = 0; i < 8; ++i) st.buf.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    for (size_t off = 0; off < st.buf.size(); off += 64u) md5_compress(st, st.buf.data() + off);
    std::array<uint8_t, 16> digest{};
    for (int i = 0; i < 4; ++i) {
        digest[i * 4 + 0] = static_cast<uint8_t>((st.h[i] >> 0) & 0xFFu);
        digest[i * 4 + 1] = static_cast<uint8_t>((st.h[i] >> 8) & 0xFFu);
        digest[i * 4 + 2] = static_cast<uint8_t>((st.h[i] >> 16) & 0xFFu);
        digest[i * 4 + 3] = static_cast<uint8_t>((st.h[i] >> 24) & 0xFFu);
    }
    return digest;
}

// Both PSP hash contexts place the remaining-byte count at offset 20,
// the computed flag at 22, the total byte count at 24 and the buffer at 32.
struct Sha1State {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint64_t total_len = 0;
    std::vector<uint8_t> buf;
};

void sha1_compress(Sha1State& st, const uint8_t* block) {
    nid::sha1_compress(block, st.h);
}
std::array<uint8_t, 20> sha1_final(Sha1State& st) {
    const uint64_t bits = st.total_len * 8;
    st.buf.push_back(0x80);
    while (st.buf.size() % 64 != 56) st.buf.push_back(0);
    for (int i = 7; i >= 0; --i) st.buf.push_back(static_cast<uint8_t>(bits >> (i * 8)));
    for (size_t i = 0; i < st.buf.size(); i += 64) sha1_compress(st, st.buf.data() + i);
    std::array<uint8_t, 20> out{};
    for (size_t i = 0; i < 20; ++i) out[i] = static_cast<uint8_t>(st.h[i / 4] >> (24 - (i % 4) * 8));
    return out;
}

constexpr uint32_t kHashAddressError = 0x8001000Eu;
constexpr uint32_t kHashStateError = 0x80010016u;
bool hash_range(GuestMemory* mem, uint32_t addr, size_t size) {
    if (!mem || !addr) return false;
    try { mem->host_ptr(addr, size); return true; }
    catch (const MemoryAccessError&) { return false; }
}

template <size_t N, typename State>
void store_hash(GuestMemory* mem, uint32_t addr, const State& st, bool computed = false) {
    std::array<uint8_t, 96> bytes{};
    auto put = [&](size_t p, uint64_t value, size_t n) {
        for (size_t i = 0; i < n; ++i) bytes[p + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    for (size_t i = 0; i < N; ++i) put(i * 4, st.h[i], 4);
    put(20, st.buf.size(), 2);
    put(22, computed ? 1 : 0, 2);
    put(24, st.total_len, 8);
    std::copy(st.buf.begin(), st.buf.end(), bytes.begin() + 32);
    mem->write_block(addr, bytes.data(), bytes.size());
}

template <size_t N, typename State>
bool load_hash(GuestMemory* mem, uint32_t addr, State& st) {
    const uint16_t remains = mem->read_u16(addr + 20);
    const uint16_t computed = mem->read_u16(addr + 22);
    const uint64_t total = uint64_t(mem->read_u32(addr + 24)) | (uint64_t(mem->read_u32(addr + 28)) << 32);
    if (remains >= 64 || computed || total % 64 != remains) return false;
    for (size_t i = 0; i < N; ++i) st.h[i] = mem->read_u32(addr + static_cast<uint32_t>(4 * i));
    st.total_len = total;
    st.buf.resize(remains);
    if (remains) mem->read_block(addr + 32, st.buf.data(), remains);
    return true;
}

template <size_t N, typename State>
void hash_init(CpuContext* ctx) {
    if (!hash_range(ctx->mem, ctx->r[4], 96)) { ctx->r[2] = kHashAddressError; return; }
    store_hash<N>(ctx->mem, ctx->r[4], State{});
    ctx->r[2] = 0;
}

template <size_t N, typename State, typename Compress>
void hash_block_update(CpuContext* ctx, Compress compress) {
    const uint32_t len = ctx->r[6];
    if (!hash_range(ctx->mem, ctx->r[4], 96) || (len && !hash_range(ctx->mem, ctx->r[5], len))) {
        ctx->r[2] = kHashAddressError; return;
    }
    State st;
    if (!load_hash<N>(ctx->mem, ctx->r[4], st)) { ctx->r[2] = kHashStateError; return; }
    if (len) hash_update(st, ctx->mem->host_ptr(ctx->r[5], len), len, compress);
    store_hash<N>(ctx->mem, ctx->r[4], st);
    ctx->r[2] = 0;
}

template <size_t N, typename State, typename Final>
void hash_block_result(CpuContext* ctx, Final final) {
    if (!hash_range(ctx->mem, ctx->r[4], 96) || !hash_range(ctx->mem, ctx->r[5], N * 4)) {
        ctx->r[2] = kHashAddressError; return;
    }
    State st;
    if (!load_hash<N>(ctx->mem, ctx->r[4], st)) { ctx->r[2] = kHashStateError; return; }
    const auto digest = final(st);
    ctx->mem->write_block(ctx->r[5], digest.data(), digest.size());
    ctx->mem->write_u16(ctx->r[4] + 22, 1);
    ctx->r[2] = 0;
}

template <typename State, typename Compress, typename Final>
void hash_digest(CpuContext* ctx, Compress compress, Final final, size_t size) {
    const uint32_t len = ctx->r[5];
    if (!hash_range(ctx->mem, ctx->r[6], size) || (len && !hash_range(ctx->mem, ctx->r[4], len))) {
        ctx->r[2] = kHashAddressError; return;
    }
    State st;
    if (len) hash_update(st, ctx->mem->host_ptr(ctx->r[4], len), len, compress);
    const auto digest = final(st);
    ctx->mem->write_block(ctx->r[6], digest.data(), digest.size());
    ctx->r[2] = 0;
}

void sceMd5BlockInit(CpuContext* ctx) { hash_init<4, Md5State>(ctx); }
void sceMd5BlockUpdate(CpuContext* ctx) { hash_block_update<4, Md5State>(ctx, md5_compress); }
void sceMd5BlockResult(CpuContext* ctx) { hash_block_result<4, Md5State>(ctx, md5_final); }
void sceMd5Digest(CpuContext* ctx) { hash_digest<Md5State>(ctx, md5_compress, md5_final, 16); }
void sceSha1BlockInit(CpuContext* ctx) { hash_init<5, Sha1State>(ctx); }
void sceSha1BlockUpdate(CpuContext* ctx) { hash_block_update<5, Sha1State>(ctx, sha1_compress); }
void sceSha1BlockResult(CpuContext* ctx) { hash_block_result<5, Sha1State>(ctx, sha1_final); }
void sceSha1Digest(CpuContext* ctx) { hash_digest<Sha1State>(ctx, sha1_compress, sha1_final, 20); }

// ---------- SHA-256 (FIPS 180-4) ----------
inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

constexpr uint32_t kSha256K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

std::array<uint8_t, 32> calc_sha256(const uint8_t* data, size_t len) {
    uint32_t h[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    std::vector<uint8_t> msg(data, data + len);
    const uint64_t bit_len = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80u);
    while ((msg.size() % 64u) != 56u) msg.push_back(0x00u);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));

    for (size_t off = 0; off < msg.size(); off += 64u) {
        uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(msg[off + i * 4]) << 24) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[off + i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(msg[off + i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t t1 = hh + S1 + ch + kSha256K[i] + w[i];
            const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((h[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFFu);
    }
    return out;
}

void sceSha256Digest(CpuContext* ctx) {
    std::vector<uint8_t> tmp;
    if (ctx->mem && ctx->r[4] != 0 && ctx->r[5] > 0) {
        tmp.resize(ctx->r[5]);
        ctx->mem->read_block(ctx->r[4], tmp.data(), ctx->r[5]);
    }
    if (ctx->mem && ctx->r[6] != 0) {
        const auto dig = calc_sha256(tmp.data(), tmp.size());
        ctx->mem->write_block(ctx->r[6], dig.data(), dig.size());
    }
    ctx->r[2] = 0;
}

// ---------- sceMt19937 & sceSfmt19937 ----------
std::unordered_map<uint32_t, std::mt19937_64> g_sfmt_map;

// PSP utility context: a 32-bit index followed by 624 state words.
constexpr uint32_t kMtWords = 624;
constexpr size_t kMtContextSize = (kMtWords + 1) * sizeof(uint32_t);

void sceMt19937Init(CpuContext* ctx) {
    const uint32_t addr = ctx->r[4];
    if (!hash_range(ctx->mem, addr, kMtContextSize)) { ctx->r[2] = kHashAddressError; return; }
    uint32_t value = ctx->r[5];
    ctx->mem->write_u32(addr + 4, value);
    for (uint32_t i = 1; i < kMtWords; ++i) {
        value = 1812433253u * (value ^ (value >> 30)) + i;
        ctx->mem->write_u32(addr + 4 + i * 4, value);
    }
    ctx->mem->write_u32(addr, kMtWords);
    ctx->r[2] = 0;
}

void sceMt19937UInt(CpuContext* ctx) {
    const uint32_t addr = ctx->r[4];
    if (!hash_range(ctx->mem, addr, kMtContextSize)) { ctx->r[2] = kHashAddressError; return; }
    uint32_t index = ctx->mem->read_u32(addr);
    if (index > kMtWords) { ctx->r[2] = kHashStateError; return; }
    if (index == kMtWords) {
        std::array<uint32_t, kMtWords> state{};
        for (uint32_t i = 0; i < kMtWords; ++i) state[i] = ctx->mem->read_u32(addr + 4 + i * 4);
        for (uint32_t i = 0; i < kMtWords; ++i) {
            const uint32_t y = (state[i] & 0x80000000u) | (state[(i + 1) % kMtWords] & 0x7fffffffu);
            state[i] = state[(i + 397) % kMtWords] ^ (y >> 1) ^ ((y & 1u) ? 0x9908b0dfu : 0u);
        }
        for (uint32_t i = 0; i < kMtWords; ++i) ctx->mem->write_u32(addr + 4 + i * 4, state[i]);
        index = 0;
    }
    uint32_t value = ctx->mem->read_u32(addr + 4 + index * 4);
    ctx->mem->write_u32(addr, index + 1);
    value ^= value >> 11;
    value ^= (value << 7) & 0x9d2c5680u;
    value ^= (value << 15) & 0xefc60000u;
    value ^= value >> 18;
    ctx->r[2] = value;
}

void sceSfmt19937InitGenRand(CpuContext* ctx) { g_sfmt_map[ctx->r[4]].seed(ctx->r[5]); ctx->r[2] = 0; }
void sceSfmt19937InitByArray(CpuContext* ctx) {
    std::vector<uint32_t> seeds;
    if (ctx->mem && ctx->r[5] != 0 && ctx->r[6] > 0 && ctx->r[6] <= 1024u) {
        seeds.resize(ctx->r[6]);
        for (uint32_t i = 0; i < ctx->r[6]; ++i) seeds[i] = ctx->mem->read_u32(ctx->r[5] + i * 4u);
    }
    std::seed_seq seq(seeds.begin(), seeds.end());
    g_sfmt_map[ctx->r[4]].seed(seq);
    ctx->r[2] = 0;
}
void sceSfmt19937GenRand32(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_sfmt_map[ctx->r[4]]()); }
void sceSfmt19937GenRand64(CpuContext* ctx) {
    const uint64_t v = g_sfmt_map[ctx->r[4]]();
    ctx->r[2] = static_cast<uint32_t>(v & 0xFFFFFFFFu);
    ctx->r[3] = static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu);
}
void sceSfmt19937FillArray32(CpuContext* ctx) {
    auto& rng = g_sfmt_map[ctx->r[4]];
    if (ctx->mem && ctx->r[5] != 0) {
        for (uint32_t i = 0; i < ctx->r[6]; ++i) {
            ctx->mem->write_u32(ctx->r[5] + i * 4u, static_cast<uint32_t>(rng()));
        }
    }
    ctx->r[2] = 0;
}
void sceSfmt19937FillArray64(CpuContext* ctx) {
    auto& rng = g_sfmt_map[ctx->r[4]];
    if (ctx->mem && ctx->r[5] != 0) {
        for (uint32_t i = 0; i < ctx->r[6]; ++i) {
            const uint64_t v = rng();
            ctx->mem->write_u32(ctx->r[5] + i * 8u + 0, static_cast<uint32_t>(v & 0xFFFFFFFFu));
            ctx->mem->write_u32(ctx->r[5] + i * 8u + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
        }
    }
    ctx->r[2] = 0;
}

} // namespace

void register_sce_utility_aliases(nid::NidRegistry& reg) {
    reg.register_by_name("UtilsForUser", "sceKernelUtilsMt19937Init", &sceMt19937Init, true);
    reg.register_by_name("UtilsForUser", "sceKernelUtilsMt19937UInt", &sceMt19937UInt, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsMt19937Init", &sceMt19937Init, true);
    reg.register_by_name("UtilsForKernel", "sceKernelUtilsMt19937UInt", &sceMt19937UInt, true);
    reg.register_by_name("sceSha1", "sceSha1BlockInit", &sceSha1BlockInit, true);
    reg.register_by_name("sceSha1", "sceSha1BlockUpdate", &sceSha1BlockUpdate, true);
    reg.register_by_name("sceSha1", "sceSha1BlockResult", &sceSha1BlockResult, true);
    reg.register_by_name("sceSha1", "sceSha1Digest", &sceSha1Digest, true);
    for (const char* library : {"UtilsForUser", "UtilsForKernel"}) {
        reg.register_by_name(library, "sceKernelUtilsMd5BlockInit", &sceMd5BlockInit, true);
        reg.register_by_name(library, "sceKernelUtilsMd5BlockUpdate", &sceMd5BlockUpdate, true);
        reg.register_by_name(library, "sceKernelUtilsMd5BlockResult", &sceMd5BlockResult, true);
        reg.register_by_name(library, "sceKernelUtilsMd5Digest", &sceMd5Digest, true);
        reg.register_by_name(library, "sceKernelUtilsSha1BlockInit", &sceSha1BlockInit, true);
        reg.register_by_name(library, "sceKernelUtilsSha1BlockUpdate", &sceSha1BlockUpdate, true);
        reg.register_by_name(library, "sceKernelUtilsSha1BlockResult", &sceSha1BlockResult, true);
        reg.register_by_name(library, "sceKernelUtilsSha1Digest", &sceSha1Digest, true);
    }
}

void register_sce_crypto(nid::NidRegistry& reg) {
    reg.register_by_name("sceAdler", "sceAdler32", &sceAdler32, true);
    reg.register_by_name("sceMd5", "sceMd5BlockInit", &sceMd5BlockInit, true);
    reg.register_by_name("sceMd5", "sceMd5BlockUpdate", &sceMd5BlockUpdate, true);
    reg.register_by_name("sceMd5", "sceMd5BlockResult", &sceMd5BlockResult, true);
    reg.register_by_name("sceMd5", "sceMd5Digest", &sceMd5Digest, true);
    reg.register_by_name("sceSha256", "sceSha256Digest", &sceSha256Digest, true);
    reg.register_by_name("sceMt19937", "sceMt19937Init", &sceMt19937Init, true);
    reg.register_by_name("sceMt19937", "sceMt19937UInt", &sceMt19937UInt, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937InitGenRand", &sceSfmt19937InitGenRand, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937InitByArray", &sceSfmt19937InitByArray, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937GenRand32", &sceSfmt19937GenRand32, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937GenRand64", &sceSfmt19937GenRand64, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937FillArray32", &sceSfmt19937FillArray32, true);
    reg.register_by_name("sceSfmt19937", "sceSfmt19937FillArray64", &sceSfmt19937FillArray64, true);
}

} // namespace anypsp::prx
