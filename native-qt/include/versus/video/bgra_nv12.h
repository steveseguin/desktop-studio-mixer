#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace versus::video::detail {
// BT.601 limited range, with the same rounded 2x2 chroma average as the
// scalar encoder path. Handles padded input and unaligned buffers.
// Read each pair of rows once. The stream encoders and local camera share
// this conversion. I420 uses separate U/V planes instead of interleaved UV.
template<bool planar>
inline void bgraTo420(const uint8_t *src, int width, int height, int stride,
                      uint8_t *dst, uint8_t *uv, uint8_t *v) {
    if ((width & 1) || (height & 1)) {
        const size_t pixels = static_cast<size_t>(width)*height;
        std::fill_n(uv, pixels/(planar ? 4 : 2), uint8_t(128));
        if constexpr (planar) std::fill_n(v, pixels/4, uint8_t(128));
    }
#if defined(_M_X64) || defined(__SSE2__)
    const auto zero = _mm_setzero_si128();
    const auto yWeights = _mm_setr_epi16(25,129,66,0,25,129,66,0);
    const auto uWeights = _mm_setr_epi16(112,-74,-38,0,112,-74,-38,0);
    const auto vWeights = _mm_setr_epi16(-18,-94,112,0,-18,-94,112,0);
    const auto dot = [](__m128i pixels, __m128i weights) {
        const auto pairs = _mm_madd_epi16(pixels, weights);
        const auto sums = _mm_add_epi32(pairs, _mm_srli_si128(pairs,4));
        return _mm_shuffle_epi32(sums, _MM_SHUFFLE(2,0,2,0));
    };
    const auto pack4 = [zero](__m128i values) {
        const auto bytes = _mm_packus_epi16(_mm_packs_epi32(values,zero),zero);
        return _mm_cvtsi128_si32(bytes);
    };
    const auto luma4 = [&](uint8_t *out, __m128i low, __m128i high) {
        const auto sums = _mm_unpacklo_epi64(dot(low,yWeights),dot(high,yWeights));
        const auto packed = pack4(_mm_srli_epi32(_mm_add_epi32(sums,_mm_set1_epi32(128+16*256)),8));
        std::memcpy(out,&packed,4);
    };
#endif
    const auto luma = [](const uint8_t *p) {
        return static_cast<uint8_t>(((66*p[2]+129*p[1]+25*p[0]+128)>>8)+16);
    };
    int y = 0;
    for (; y+1 < height; y += 2) {
        const auto *row0 = src+static_cast<size_t>(y)*stride, *row1 = row0+stride;
        auto *y0 = dst+static_cast<size_t>(y)*width, *y1 = y0+width;
        const auto offset = static_cast<size_t>(y/2)*(planar ? width/2 : width);
        auto *out = uv+offset;
        int x = 0;
#if defined(_M_X64) || defined(__SSE2__)
        for (; x+3 < width; x += 4) {
            const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row0+x*4));
            const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row1+x*4));
            const auto al = _mm_unpacklo_epi8(a,zero), ah = _mm_unpackhi_epi8(a,zero);
            const auto bl = _mm_unpacklo_epi8(b,zero), bh = _mm_unpackhi_epi8(b,zero);
            luma4(y0+x, al, ah);
            luma4(y1+x, bl, bh);
            const auto low = _mm_add_epi16(al,bl), high = _mm_add_epi16(ah,bh);
            const auto sums = _mm_unpacklo_epi64(_mm_add_epi16(low,_mm_srli_si128(low,8)),
                                                 _mm_add_epi16(high,_mm_srli_si128(high,8)));
            const auto average = _mm_srli_epi16(_mm_add_epi16(sums,_mm_set1_epi16(2)),2);
            const auto chroma = _mm_unpacklo_epi32(dot(average,uWeights),dot(average,vWeights));
            const auto packed = static_cast<uint32_t>(pack4(_mm_srli_epi32(_mm_add_epi32(chroma,_mm_set1_epi32(128+128*256)),8)));
            if constexpr (planar) {
                out[x/2] = uint8_t(packed);
                v[offset+x/2] = uint8_t(packed>>8);
                out[x/2+1] = uint8_t(packed>>16);
                v[offset+x/2+1] = uint8_t(packed>>24);
            } else std::memcpy(out+x,&packed,4);
        }
#endif
        for (; x+1 < width; x += 2) {
            const auto *a = row0+x*4, *b = row1+x*4;
            const int blue=(a[0]+a[4]+b[0]+b[4]+2)/4;
            const int green=(a[1]+a[5]+b[1]+b[5]+2)/4;
            const int red=(a[2]+a[6]+b[2]+b[6]+2)/4;
            y0[x]=luma(a); y0[x+1]=luma(a+4);
            y1[x]=luma(b); y1[x+1]=luma(b+4);
            out[planar ? x/2 : x]=uint8_t(((-38*red-74*green+112*blue+128)>>8)+128);
            const auto cr=uint8_t(((112*red-94*green-18*blue+128)>>8)+128);
            if constexpr (planar) v[offset+x/2]=cr;
            else out[x+1]=cr;
        }
        if (x < width) { y0[x]=luma(row0+x*4); y1[x]=luma(row1+x*4); }
    }
    if (y < height) {
        const auto *row = src+static_cast<size_t>(y)*stride;
        for (int x=0; x<width; ++x) dst[static_cast<size_t>(y)*width+x]=luma(row+x*4);
    }
}
inline void bgraToNv12(const uint8_t *src, int width, int height, int stride, uint8_t *dst) {
    bgraTo420<false>(src,width,height,stride,dst,dst+static_cast<size_t>(width)*height,nullptr);
}
}
