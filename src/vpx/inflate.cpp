// inflate.cpp - see inflate.h. A plain DEFLATE decoder (RFC 1951): stored, fixed and
// dynamic Huffman blocks, canonical codes decoded a bit at a time (meshes are small).
#include "inflate.h"

#include <cstdint>

namespace unspike::vpx {
namespace {

struct Bits {
    const unsigned char* p;
    size_t n, at = 0;  // at: bit position
    bool bad = false;
    int bit() {
        if ((at >> 3) >= n) { bad = true; return 0; }
        const int b = p[at >> 3] >> (at & 7) & 1;
        at++;
        return b;
    }
    unsigned get(int k) {  // k bits, least significant first
        unsigned v = 0;
        for (int i = 0; i < k; i++) v |= unsigned(bit()) << i;
        return v;
    }
};

struct Huff {
    uint16_t count[16] = {}, sym[320] = {};
    void build(const uint8_t* len, int n) {
        uint16_t off[16] = {};
        for (int i = 0; i < 16; i++) count[i] = 0;
        for (int i = 0; i < n; i++) count[len[i]]++;
        count[0] = 0;
        for (int i = 1; i < 16; i++) off[i] = uint16_t(off[i - 1] + count[i - 1]);
        for (int i = 0; i < n; i++)
            if (len[i]) sym[off[len[i]]++] = uint16_t(i);
    }
    int decode(Bits& b) const {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= b.bit();
            const int c = count[l];
            if (code - first < c) return sym[index + code - first];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
            if (b.bad) return -1;
        }
        return -1;
    }
};

const uint16_t kLenBase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                              1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t kDistExtra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool codes(Bits& b, std::string& out, const Huff& lit, const Huff& dist) {
    for (;;) {
        const int s = lit.decode(b);
        if (s < 0 || b.bad) return false;
        if (s < 256) { out.push_back(char(s)); continue; }
        if (s == 256) return true;
        if (s > 285) return false;
        const size_t len = kLenBase[s - 257] + b.get(kLenExtra[s - 257]);
        const int d = dist.decode(b);
        if (d < 0 || d > 29) return false;
        const size_t back = kDistBase[d] + b.get(kDistExtra[d]);
        if (back > out.size() || b.bad) return false;
        const size_t from = out.size() - back;
        for (size_t i = 0; i < len; i++) out.push_back(out[from + i]);
    }
}

}  // namespace

bool zlib_inflate(const std::string& in, std::string& out) {
    out.clear();
    if (in.size() < 6) return false;
    const auto* u = reinterpret_cast<const unsigned char*>(in.data());
    if ((u[0] & 15) != 8 || ((u[0] << 8) | u[1]) % 31 || (u[1] & 0x20)) return false;  // deflate, no preset dictionary
    Bits b{u + 2, in.size() - 2};
    for (int last = 0; !last;) {
        last = b.bit();
        const unsigned type = b.get(2);
        if (b.bad) return false;
        if (type == 0) {  // stored: to a byte boundary, LEN, NLEN, the bytes
            b.at = (b.at + 7) & ~size_t(7);
            size_t at = b.at >> 3;
            if (at + 4 > b.n) return false;
            const unsigned len = b.p[at] | b.p[at + 1] << 8, nlen = b.p[at + 2] | b.p[at + 3] << 8;
            if ((len ^ 0xffff) != nlen || at + 4 + len > b.n) return false;
            out.append(reinterpret_cast<const char*>(b.p + at + 4), len);
            b.at = (at + 4 + len) << 3;
        } else if (type == 1) {  // the fixed codes
            uint8_t l[288], d[30];
            for (int i = 0; i < 144; i++) l[i] = 8;
            for (int i = 144; i < 256; i++) l[i] = 9;
            for (int i = 256; i < 280; i++) l[i] = 7;
            for (int i = 280; i < 288; i++) l[i] = 8;
            for (int i = 0; i < 30; i++) d[i] = 5;
            Huff lit, dist;
            lit.build(l, 288);
            dist.build(d, 30);
            if (!codes(b, out, lit, dist)) return false;
        } else if (type == 2) {  // dynamic codes, themselves sent coded
            const int hlit = int(b.get(5)) + 257, hdist = int(b.get(5)) + 1, hclen = int(b.get(4)) + 4;
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t cl[19] = {}, lens[320] = {};
            for (int i = 0; i < hclen; i++) cl[order[i]] = uint8_t(b.get(3));
            Huff clh;
            clh.build(cl, 19);
            for (int i = 0; i < hlit + hdist;) {
                const int s = clh.decode(b);
                if (s < 0 || b.bad) return false;
                if (s < 16) { lens[i++] = uint8_t(s); continue; }
                int rep = 0;
                uint8_t v = 0;
                if (s == 16) {
                    if (!i) return false;
                    v = lens[i - 1];
                    rep = 3 + int(b.get(2));
                } else if (s == 17) rep = 3 + int(b.get(3));
                else rep = 11 + int(b.get(7));
                if (i + rep > hlit + hdist) return false;
                while (rep--) lens[i++] = v;
            }
            Huff lit, dist;
            lit.build(lens, hlit);
            dist.build(lens + hlit, hdist);
            if (!codes(b, out, lit, dist)) return false;
        } else {
            return false;
        }
    }
    return true;
}

}  // namespace unspike::vpx
