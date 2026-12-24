// Copyright 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include "android/skin/qt/frame-scaler.h"

#include <libyuv.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#include <emmintrin.h>
#endif

#if defined(__x86_64__) || (defined(_M_X64) && !defined(_M_ARM64EC))
#define SCALES_PACKED_PIXELS 1
#include <immintrin.h>
#if defined(__clang__) || defined(__GNUC__)
#define WITH_AVX2 __attribute__((target("avx2")))
#else
#define WITH_AVX2
#endif
#endif

namespace android {
namespace skin {

namespace {
constexpr int kBytesPerPixel = 4;

// The target is scaled in bands of this many rows, small enough for the planes
// of a band to stay in the cache.
constexpr int kBandRows = 48;

// Step::cost() of a picture that keeps one thread busy for roughly a
// millisecond. Below that, waking other threads is not worth it.
constexpr int64_t kCostWorthHelp = 1000000;

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
// For an exact 3:2 reduction the two output samples for each three input
// samples are at 1/4 and 3/4. Match ScalePlane's rounded vertical pass,
// then its rounded horizontal pass. Averaging packed ARGB with the generic
// 7-bit ARGB scaler would darken constant colours.
inline __m128i quarter(__m128i outer, __m128i middle) {
    // (3 * outer + middle + 2) >> 2, independently in all sixteen bytes.
    const auto odd = _mm_and_si128(_mm_xor_si128(outer, middle), _mm_set1_epi8(1));
    const auto half = _mm_sub_epi8(_mm_avg_epu8(outer, middle), odd);
    return _mm_avg_epu8(outer, half);
}

inline __m128i horizontal(__m128i left, __m128i right) {
    // The two loads span pixels [0..3] and [2..5] of the same source row.
    const auto a = _mm_castsi128_ps(left);
    const auto b = _mm_castsi128_ps(right);
    const auto outer = _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 2, 0));
    const auto middle = _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 2, 1, 1));
    const auto rgb = quarter(_mm_castps_si128(outer), _mm_castps_si128(middle));
    return _mm_or_si128(rgb, _mm_set1_epi32(-16777216));  // Opaque alpha.
}

void scaleTwoThirds(const uint8_t* src, int srcStride, uint8_t* dst,
                    int dstStride, int dstWidth, int dstHeight) {
    const auto load = [](const uint8_t* p) {
        return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    };
    for (int y = 0; y < dstHeight; y += 2) {
        const auto* row = src + static_cast<size_t>(y / 2) * 3 * srcStride;
        auto* out = dst + static_cast<size_t>(y) * dstStride;
        for (int x = 0; x < dstWidth; x += 4, row += 24, out += 16) {
            const auto* mid = row + srcStride;
            const auto* bottom = mid + srcStride;
            const auto m0 = load(mid);
            const auto m1 = load(mid + 8);
            const auto top = horizontal(quarter(load(row), m0), quarter(load(row + 8), m1));
            const auto bot = horizontal(quarter(load(bottom), m0), quarter(load(bottom + 8), m1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out), top);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + dstStride), bot);
        }
    }
}
#endif

// Rows [begin, end) of a picture.
struct Rows {
    int begin;
    int end;
    int count() const { return end - begin; }
};

// Only grows, so that bands of different sizes do not clear it every time.
class Buffer {
public:
    uint8_t* atLeast(int width, int height) {
        const size_t size = static_cast<size_t>(width) * height;
        if (mData.size() < size) {
            mData.resize(size);
        }
        return mData.data();
    }

private:
    std::vector<uint8_t> mData;
};

#ifdef SCALES_PACKED_PIXELS
// The bilinear filter across the width for whole 32-bit pixels, with the result
// of libyuv's ScaleFilterCols_SSSE3() for each colour, byte for byte: 7-bit
// weights that add up to 128. libyuv has it for single planes only, two pixels
// at a time; its 32-bit version darkens the picture (see scaleBand()).
class PackedColumns {
public:
    // False if the filter cannot do these widths.
    bool prepare(int srcWidth, int dstWidth) {
        mGroups.clear();
        if (srcWidth < 8 || dstWidth < 8 || srcWidth >= 32768) {
            return false;
        }
        // libyuv's ScaleSlope() for kFilterBilinear.
        int64_t step = (int64_t{srcWidth} << 16) / dstWidth;
        int64_t start = (step >> 1) - 0x8000;
        if (dstWidth > srcWidth) {
            step = ((int64_t{srcWidth} << 16) - 0x10001) / (dstWidth - 1);
            start = 0;
        }
        for (int at = 0; at < dstWidth; at += 8) {
            // The last eight pixels may overlap those before them.
            Group group;
            group.to = std::min(at, dstWidth - 8);
            for (int half = 0; half < 2; ++half) {
                const int64_t x = start + (group.to + half * 4) * step;
                const int first = std::min(static_cast<int>(x >> 16), srcWidth - 8);
                group.from[half] = first;
                for (int i = 0; i < 4; ++i) {
                    const int64_t position = x + i * step;
                    const int left = static_cast<int>(position >> 16) - first;
                    if (position < 0 || left > 6) {
                        return false;  // Not among the eight pixels from `first`.
                    }
                    const int weight = static_cast<int>(position >> 9) & 127;
                    group.pixels[half][i * 2] = static_cast<uint8_t>(left);
                    group.pixels[half][i * 2 + 1] = static_cast<uint8_t>(left + 1);
                    group.weights[half][i * 2] = static_cast<uint8_t>(128 - weight);
                    group.weights[half][i * 2 + 1] = static_cast<uint8_t>(weight);
                }
            }
            mGroups.push_back(group);
        }
        return true;
    }

    WITH_AVX2 void scaleRow(const uint8_t* src, uint8_t* dst) const {
        const __m256i opaque = _mm256_set1_epi32(-16777216);
        for (const Group& group : mGroups) {
            const __m256i sums = _mm256_packus_epi16(
                    fourPixels(src, group, 0), fourPixels(src, group, 1));
            _mm256_storeu_si256(
                    reinterpret_cast<__m256i*>(dst + group.to * kBytesPerPixel),
                    _mm256_or_si256(_mm256_permute4x64_epi64(sums, 0xD8), opaque));
        }
    }

private:
    // Where eight output pixels come from. Each half looks at eight source
    // pixels, and there at a left and a right one for each output pixel.
    struct Group {
        int to;
        int from[2];
        uint8_t pixels[2][8];
        uint8_t weights[2][8];
    };

    WITH_AVX2 static __m256i fourPixels(const uint8_t* src,
                                        const Group& group,
                                        int half) {
        const auto eightBytes = [](const uint8_t* bytes) WITH_AVX2 {
            return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(bytes));
        };
        // left 0, right 0, left 1, right 1 | left 2, right 2, left 3, right 3
        __m256i pixels = _mm256_permutevar8x32_epi32(
                _mm256_loadu_si256(reinterpret_cast<const __m256i*>(
                        src + group.from[half] * kBytesPerPixel)),
                _mm256_cvtepu8_epi32(eightBytes(group.pixels[half])));
        // The bytes of left and right by turns.
        pixels = _mm256_shuffle_epi8(
                pixels, _mm256_broadcastsi128_si256(_mm_setr_epi8(
                                0, 4, 1, 5, 2, 6, 3, 7, 8, 12, 9, 13, 10, 14, 11, 15)));
        const __m256i weights = _mm256_shuffle_epi8(
                _mm256_broadcastq_epi64(eightBytes(group.weights[half])),
                _mm256_setr_epi8(0, 1, 0, 1, 0, 1, 0, 1, 2, 3, 2, 3, 2, 3, 2, 3,
                                 4, 5, 4, 5, 4, 5, 4, 5, 6, 7, 6, 7, 6, 7, 6, 7));
        // The multiplication wants signed bytes: 128 less, and back again
        // together with the half for rounding.
        const __m256i sums = _mm256_maddubs_epi16(
                weights, _mm256_xor_si256(pixels, _mm256_set1_epi8(-128)));
        return _mm256_srli_epi16(
                _mm256_add_epi16(sums, _mm256_set1_epi16(128 * 128 + 64)), 7);
    }

    std::vector<Group> mGroups;
};

// Averages 2x2 pixels into one, `width` of them (8 or more), like libyuv's
// ScaleRowDown2Box().
WITH_AVX2 void halveRow(const uint8_t* src, int srcStride, uint8_t* dst, int width) {
    // Adds up neighbours, both rows: eight 16-bit sums for two output pixels in
    // each half of the register.
    const auto sums = [srcStride](const uint8_t* at) WITH_AVX2 {
        const __m256i order = _mm256_broadcastsi128_si256(_mm_setr_epi8(
                0, 4, 1, 5, 2, 6, 3, 7, 8, 12, 9, 13, 10, 14, 11, 15));
        const __m256i one = _mm256_set1_epi8(1);
        const auto row = [&](const uint8_t* bytes) WITH_AVX2 {
            return _mm256_maddubs_epi16(
                    _mm256_shuffle_epi8(_mm256_loadu_si256(
                                                reinterpret_cast<const __m256i*>(bytes)),
                                        order),
                    one);
        };
        const __m256i four = _mm256_add_epi16(row(at), row(at + srcStride));
        return _mm256_srli_epi16(_mm256_add_epi16(four, _mm256_set1_epi16(2)), 2);
    };
    const __m256i opaque = _mm256_set1_epi32(-16777216);
    for (int x = 0; x < width; x += 8) {
        const int to = std::min(x, width - 8);
        const uint8_t* at = src + to * 2 * kBytesPerPixel;
        const __m256i pixels = _mm256_permute4x64_epi64(
                _mm256_packus_epi16(sums(at), sums(at + 32)), 0xD8);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + to * kBytesPerPixel),
                            _mm256_or_si256(pixels, opaque));
    }
}
#endif  // SCALES_PACKED_PIXELS

// Scales any rows of an 8-bit plane on their own, with the same result, byte
// for byte, as libyuv::ScalePlane(..., kFilterBilinear) for the whole plane.
//
// ScalePlane() cannot be asked for some of the rows: it finds the source rows
// of an output row, and how to blend them, by adding a 16.16 step row after
// row. So that position is computed here, with libyuv's numbers (ScaleSlope()),
// and libyuv only does the filtering.
//
// Most pictures need not be taken apart into planes: see preparePacked().
class Step {
public:
    Step(int srcWidth, int srcHeight, int dstWidth, int dstHeight)
        : mSrcWidth(srcWidth),
          mSrcHeight(srcHeight),
          mDstWidth(dstWidth),
          mDstHeight(dstHeight),
          mDoublesWidth((dstWidth + 1) / 2 == srcWidth) {
        if (srcWidth == 1 || srcHeight == 1 ||
            (mDoublesWidth && dstHeight * 3 == srcHeight)) {
            // libyuv changes to other filters here. Too rare to follow it.
            mSrcBlock = srcHeight;
            mDstBlock = dstHeight;
        } else if (dstHeight == srcHeight) {
            mSrcBlock = 1;
            mDstBlock = 1;
        } else if (dstWidth * 2 == srcWidth && dstHeight * 2 == srcHeight) {
            mSrcBlock = 2;
            mDstBlock = 1;
        } else if (dstWidth * 4 == srcWidth * 3 &&
                   dstHeight * 4 == srcHeight * 3) {
            mSrcBlock = 4;
            mDstBlock = 3;
        } else if (mDoublesWidth && (dstHeight + 1) / 2 == srcHeight) {
            mDoubles = true;
        } else if (dstHeight > srcHeight) {
            mStep = ((int64_t{srcHeight} << 16) - 0x10001) / (dstHeight - 1);
        } else {
            mStep = (int64_t{srcHeight} << 16) / dstHeight;
            mStart = (mStep >> 1) - 0x8000;
        }
    }

    // True if scalePacked() can do this step, which is several times faster.
    bool preparePacked() {
#ifdef SCALES_PACKED_PIXELS
        if (!libyuv::TestCpuFlag(libyuv::kCpuHasAVX2) || mDoubles ||
            mSrcWidth == mDstWidth) {
            return false;
        }
        if (mSrcBlock == 2) {
            return mSrcWidth == mDstWidth * 2 && mDstWidth >= 8;
        }
        if (mSrcBlock == 0 || (mSrcBlock == 1 && !mDoublesWidth)) {
            return mSrcHeight > 1 && mColumns.prepare(mSrcWidth, mDstWidth);
        }
#endif
        return false;
    }

    int srcWidth() const { return mSrcWidth; }
    int dstWidth() const { return mDstWidth; }
    bool onlyWhole() const { return mSrcBlock == mSrcHeight; }

    // In pixels at the speed of the bilinear filter across the width, about
    // 1 ns each. The other filters handle many pixels at a time.
    int64_t cost(bool packed) const {
        const int64_t pixels = int64_t{mSrcWidth} * mSrcHeight +
                               int64_t{mDstWidth} * mDstHeight;
        if (packed) {
            return pixels / 4;
        }
        const bool quick = mSrcBlock > 1 || mDoubles || mSrcWidth == mDstWidth;
        return quick ? pixels / 4 : pixels;
    }

    // The source rows that go into these output rows.
    Rows sourceRows(Rows rows) const {
        if (mSrcBlock) {
            return {rows.begin / mDstBlock * mSrcBlock,
                    (rows.end + mDstBlock - 1) / mDstBlock * mSrcBlock};
        }
        if (mDoubles) {
            // Output rows 2n + 1 and 2n + 2 lie between source rows n and
            // n + 1. Never one row alone: that would get another filter.
            const int begin = std::max(0, rows.begin - 1) / 2;
            const int end = std::min(mSrcHeight, rows.end / 2 + 1);
            return {std::max(0, std::min(begin, end - 2)), std::max(end, 2)};
        }
        const int64_t last = position(rows.end - 1);
        return {static_cast<int>(position(rows.begin) >> 16),
                static_cast<int>(last >> 16) + (weight(last) ? 2 : 1)};
    }

    // `src` starts at the first of sourceRows(rows). Returns the output rows,
    // which are in `out`, without gaps between them.
    const uint8_t* scale(const uint8_t* src,
                         int srcStride,
                         Rows rows,
                         Buffer& out,
                         Buffer& between) const {
        const Rows from = sourceRows(rows);
        if (mSrcBlock || mDoubles) {
            const int first = mDoubles ? from.begin * 2
                                       : from.begin / mSrcBlock * mDstBlock;
            const int count =
                    mDoubles ? std::min(from.count() * 2, mDstHeight - first)
                             : from.count() / mSrcBlock * mDstBlock;
            uint8_t* dst = out.atLeast(mDstWidth, count);
            libyuv::ScalePlane(src, srcStride, mSrcWidth, from.count(), dst,
                               mDstWidth, mDstWidth, count,
                               libyuv::kFilterBilinear);
            return dst + static_cast<size_t>(rows.begin - first) * mDstWidth;
        }
        uint8_t* dst = out.atLeast(mDstWidth, rows.count());
        if (mSrcWidth == mDstWidth) {
            blendRows(src, srcStride, from.begin, mSrcWidth, rows, dst);
        } else if (mDstHeight > mSrcHeight) {
            uint8_t* wide = between.atLeast(mDstWidth, from.count());
            scaleWidth(src, srcStride, from.count(), wide);
            blendRows(wide, mDstWidth, from.begin, mDstWidth, rows, dst);
        } else {
            uint8_t* blended = between.atLeast(mSrcWidth, rows.count());
            blendRows(src, srcStride, from.begin, mSrcWidth, rows, blended);
            scaleWidth(blended, mSrcWidth, rows.count(), dst);
        }
        return dst;
    }

#ifdef SCALES_PACKED_PIXELS
    // The same for 32-bit pixels as they are: `src` starts at the first of
    // sourceRows(rows), `dst` is where the first of `rows` goes.
    void scalePacked(const uint8_t* src,
                     int srcStride,
                     Rows rows,
                     uint8_t* dst,
                     int dstStride,
                     Buffer& between) const {
        const Rows from = sourceRows(rows);
        if (mSrcBlock) {
            for (int row = rows.begin; row < rows.end; ++row, dst += dstStride) {
                if (mSrcBlock == 2) {
                    halveRow(src, srcStride, dst, mDstWidth);
                } else {
                    mColumns.scaleRow(src, dst);
                }
                src += static_cast<size_t>(mSrcBlock) * srcStride;
            }
            return;
        }
        if (mDstHeight > mSrcHeight) {
            // The two source rows in use, scaled to the width of the target.
            const int bytes = mDstWidth * kBytesPerPixel;
            uint8_t* wide = between.atLeast(bytes, 2);
            int kept[2] = {-1, -1};
            const auto widened = [&](int row) {
                uint8_t* to = wide + (row & 1) * static_cast<size_t>(bytes);
                if (kept[row & 1] != row) {
                    kept[row & 1] = row;
                    mColumns.scaleRow(
                            src + static_cast<size_t>(row - from.begin) * srcStride, to);
                }
                return to;
            };
            for (int row = rows.begin; row < rows.end; ++row, dst += dstStride) {
                const int64_t at = position(row);
                const uint8_t* upper = widened(static_cast<int>(at >> 16));
                const uint8_t* lower =
                        weight(at) ? widened(static_cast<int>(at >> 16) + 1) : upper;
                libyuv::InterpolatePlane(upper, bytes, lower, bytes, dst, bytes,
                                         bytes, 1, weight(at));
            }
            return;
        }
        const int bytes = mSrcWidth * kBytesPerPixel;
        uint8_t* blended = between.atLeast(bytes, 1);
        for (int row = rows.begin; row < rows.end; ++row, dst += dstStride) {
            const int64_t at = position(row);
            const uint8_t* upper =
                    src + static_cast<size_t>((at >> 16) - from.begin) * srcStride;
            if (weight(at)) {
                libyuv::InterpolatePlane(upper, srcStride, upper + srcStride,
                                         srcStride, blended, bytes, bytes, 1,
                                         weight(at));
                upper = blended;
            }
            mColumns.scaleRow(upper, dst);
        }
    }
#endif

private:
    int64_t position(int row) const {
        return std::min(mStart + row * mStep, int64_t{mSrcHeight - 1} << 16);
    }
    static int weight(int64_t position) {
        return static_cast<int>(position >> 8) & 255;
    }

    void blendRows(const uint8_t* src,
                   int srcStride,
                   int srcBegin,
                   int width,
                   Rows rows,
                   uint8_t* dst) const {
        for (int row = rows.begin; row < rows.end; ++row, dst += width) {
            const int64_t at = position(row);
            const uint8_t* upper =
                    src + static_cast<size_t>((at >> 16) - srcBegin) * srcStride;
            const uint8_t* lower = weight(at) ? upper + srcStride : upper;
            libyuv::InterpolatePlane(upper, srcStride, lower, srcStride, dst,
                                     width, width, 1, weight(at));
        }
    }

    void scaleWidth(const uint8_t* src,
                    int srcStride,
                    int height,
                    uint8_t* dst) const {
        if (!mDoublesWidth) {
            libyuv::ScalePlane(src, srcStride, mSrcWidth, height, dst,
                               mDstWidth, mDstWidth, height,
                               libyuv::kFilterBilinear);
            return;
        }
        // To double only the width libyuv has another filter. It does not use
        // it for five times the same row, scaled to the one in the middle.
        for (int y = 0; y < height; ++y, src += srcStride, dst += mDstWidth) {
            libyuv::ScalePlane(src, 0, mSrcWidth, 5, dst, mDstWidth, mDstWidth,
                               1, libyuv::kFilterBilinear);
        }
    }

    int mSrcWidth;
    int mSrcHeight;
    int mDstWidth;
    int mDstHeight;
    bool mDoublesWidth;
    // If not 0, each mSrcBlock source rows make mDstBlock output rows.
    int mSrcBlock = 0;
    int mDstBlock = 0;
    bool mDoubles = false;
    // Otherwise the position of output row n is mStart + n * mStep.
    int64_t mStart = 0;
    int64_t mStep = 0;
#ifdef SCALES_PACKED_PIXELS
    PackedColumns mColumns;
#endif
};

// What a thread needs to scale a band.
struct Scratch {
    std::vector<Rows> rows;
    Buffer source[4];
    Buffer scaled[3];
    Buffer steps[2];
    Buffer between;
};

// Scales the 32-bit picture `src` to these rows of the target; `dst` is where
// the first of them goes.
void scaleBand(const std::vector<Step>& steps,
               bool packed,
               const uint8_t* src,
               int srcStride,
               uint8_t* dst,
               int dstStride,
               Rows rows,
               Scratch& scratch) {
    // rows[i] goes into step i, rows[i + 1] comes out of it.
    scratch.rows.assign(steps.size() + 1, rows);
    for (size_t i = steps.size(); i-- > 0;) {
        scratch.rows[i] = steps[i].sourceRows(scratch.rows[i + 1]);
    }

#ifdef SCALES_PACKED_PIXELS
    if (packed) {
        const uint8_t* at =
                src + static_cast<size_t>(scratch.rows.front().begin) * srcStride;
        int stride = srcStride;
        for (size_t i = 0; i < steps.size(); ++i) {
            const Rows to = scratch.rows[i + 1];
            const bool last = i + 1 == steps.size();
            const int toStride =
                    last ? dstStride : steps[i].dstWidth() * kBytesPerPixel;
            uint8_t* out =
                    last ? dst : scratch.steps[i % 2].atLeast(toStride, to.count());
            steps[i].scalePacked(at, stride, to, out, toStride, scratch.between);
            at = out;
            stride = toStride;
        }
        return;
    }
#else
    (void)packed;
#endif

    // libyuv's 32-bit scalers blend with 7-bit weights that add up to 127, so
    // they darken every pixel by 1/128 (250 becomes 248). The 8-bit plane
    // scalers do not, so scale the three colour planes one by one.
    const Rows from = scratch.rows.front();
    const int srcWidth = steps.front().srcWidth();
    uint8_t* source[4];
    for (int c = 0; c < 4; ++c) {
        source[c] = scratch.source[c].atLeast(srcWidth, from.count());
    }
    // Alpha is not used, but without it libyuv (SplitXRGBRow_Any_AVX2) writes
    // past the end of a buffer on its stack for widths like 1294.
    libyuv::SplitARGBPlane(src + static_cast<size_t>(from.begin) * srcStride,
                           srcStride, source[0], srcWidth, source[1], srcWidth,
                           source[2], srcWidth, source[3], srcWidth, srcWidth,
                           from.count());
    const uint8_t* scaled[3];
    for (int c = 0; c < 3; ++c) {
        scaled[c] = source[c];
        int stride = srcWidth;
        for (size_t i = 0; i < steps.size(); ++i) {
            const bool last = i + 1 == steps.size();
            scaled[c] = steps[i].scale(
                    scaled[c], stride, scratch.rows[i + 1],
                    last ? scratch.scaled[c] : scratch.steps[i % 2],
                    scratch.between);
            stride = steps[i].dstWidth();
        }
    }
    const int dstWidth = steps.back().dstWidth();
    libyuv::MergeARGBPlane(scaled[0], dstWidth, scaled[1], dstWidth, scaled[2],
                           dstWidth, nullptr, 0, dst, dstStride, dstWidth,
                           rows.count());
}

// The guest and its graphics need the processors too, so at most half of them,
// the calling thread included.
int helpersForThisComputer() {
    const int processors =
            static_cast<int>(std::thread::hardware_concurrency());
    return std::clamp(processors / 2 - 1, 0, 3);
}
}  // namespace

// The calling thread and a few more, which are started when they are first
// needed and sleep between the pictures.
class FrameScaler::Workers {
public:
    using Work = std::function<void(int, Scratch&)>;

    explicit Workers(int helpers) : mHelpers(helpers) {}

    ~Workers() {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStop = true;
        }
        mWake.notify_all();
        for (std::thread& thread : mThreads) {
            thread.join();
        }
    }

    // Calls work(n) once for every n below `pieces`.
    //
    // The calling thread takes pieces like the others do, until there are none
    // left. On a busy computer a helper may get its turn late or not at all;
    // this way only pieces that a helper has really begun are waited for.
    void run(int pieces, bool withHelp, const Work& work) {
        if (!withHelp || mHelpers == 0 || pieces < 2) {
            for (int n = 0; n < pieces; ++n) {
                work(n, mScratch);
            }
            return;
        }
        std::unique_lock<std::mutex> lock(mMutex);
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
        try {
            startHelpers();
        } catch (const std::system_error&) {
            mHelpers = static_cast<int>(mThreads.size());
        }
#else
        // Built with -fno-exceptions (not Windows): failing to start a thread
        // aborts, as any other std::thread here does.
        startHelpers();
#endif
        mWork = &work;
        mNext = 0;
        mPieces = pieces;
        mWake.notify_all();
        takePieces(lock, mScratch);
        mDone.wait(lock, [this] { return mBusy == 0; });
    }

private:
    void startHelpers() {
        while (static_cast<int>(mThreads.size()) < mHelpers) {
            mThreads.emplace_back([this] { help(); });
        }
    }

    void help() {
        Scratch scratch;
        std::unique_lock<std::mutex> lock(mMutex);
        while (true) {
            mWake.wait(lock, [this] { return mStop || mNext < mPieces; });
            if (mStop) {
                return;
            }
            takePieces(lock, scratch);
            if (mBusy == 0) {
                mDone.notify_one();
            }
        }
    }

    void takePieces(std::unique_lock<std::mutex>& lock, Scratch& scratch) {
        while (mNext < mPieces) {
            const int piece = mNext++;
            ++mBusy;
            lock.unlock();
            (*mWork)(piece, scratch);
            lock.lock();
            --mBusy;
        }
    }

    int mHelpers;
    std::vector<std::thread> mThreads;
    Scratch mScratch;  // The calling thread's.

    std::mutex mMutex;  // Guards everything below.
    std::condition_variable mWake;
    std::condition_variable mDone;
    const Work* mWork = nullptr;
    int mPieces = 0;
    int mNext = 0;
    int mBusy = 0;  // Pieces that are being worked on.
    bool mStop = false;
};

FrameScaler::FrameScaler(int helpers)
    : mWorkers(std::make_unique<Workers>(helpers < 0 ? helpersForThisComputer()
                                                     : helpers)) {}

FrameScaler::~FrameScaler() = default;

bool FrameScaler::scale(const uint8_t* src,
                        int srcStride,
                        int srcWidth,
                        int srcHeight,
                        uint8_t* dst,
                        int dstStride,
                        int dstWidth,
                        int dstHeight) {
    if (!src || !dst || srcWidth <= 0 || srcHeight <= 0 || dstWidth <= 0 ||
        dstHeight <= 0 || srcStride < srcWidth * kBytesPerPixel ||
        dstStride < dstWidth * kBytesPerPixel) {
        return false;
    }

    if (srcWidth == dstWidth && srcHeight == dstHeight) {
        for (int y = 0; y < dstHeight; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        src + static_cast<size_t>(y) * srcStride,
                        static_cast<size_t>(dstWidth) * kBytesPerPixel);
        }
        return true;
    }

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    // Whole groups of six pixels keep all loads in bounds, even on the last
    // row. Non-exact window sizes still use the regular plane filters.
    if (srcWidth % 6 == 0 && srcHeight % 3 == 0 &&
        srcWidth / 3 * 2 == dstWidth && srcHeight / 3 * 2 == dstHeight) {
        scaleTwoThirds(src, srcStride, dst, dstStride, dstWidth, dstHeight);
        return true;
    }
#endif

    // Shrinking: halve each axis that is still at least twice the target (a box
    // filter, so each output pixel is the exact average of 2 or 4 source
    // pixels), then one bilinear step of less than 2x per axis.
    // Enlarging: bilinear.
    std::vector<Step> steps;
    int width = srcWidth;
    int height = srcHeight;
    if (dstWidth <= srcWidth && dstHeight <= srcHeight) {
        while (width / 2 >= dstWidth || height / 2 >= dstHeight) {
            // An odd size loses its last row or column here: libyuv only does
            // the exact 2:1 average when the ratio is exactly 2.
            const bool halveWidth = width / 2 >= dstWidth;
            const bool halveHeight = height / 2 >= dstHeight;
            const int usedWidth = halveWidth ? width & ~1 : width;
            const int usedHeight = halveHeight ? height & ~1 : height;
            width = halveWidth ? usedWidth / 2 : width;
            height = halveHeight ? usedHeight / 2 : height;
            steps.emplace_back(usedWidth, usedHeight, width, height);
        }
    }
    if (width != dstWidth || height != dstHeight) {
        steps.emplace_back(width, height, dstWidth, dstHeight);
    }

    const bool packed = std::all_of(steps.begin(), steps.end(),
                                    [](Step& step) { return step.preparePacked(); });
    int band = kBandRows;
    int64_t cost = 0;
    for (const Step& step : steps) {
        band = step.onlyWhole() ? dstHeight : band;
        cost += step.cost(packed);
    }
    const int bands = (dstHeight + band - 1) / band;
    mWorkers->run(bands, cost >= kCostWorthHelp, [&](int n, Scratch& scratch) {
        const Rows rows = {n * band, std::min((n + 1) * band, dstHeight)};
        scaleBand(steps, packed, src, srcStride,
                  dst + static_cast<size_t>(rows.begin) * dstStride, dstStride,
                  rows, scratch);
    });
    return true;
}

bool FrameScaler::rgb888ToArgb(const uint8_t* src,
                               int srcStride,
                               uint8_t* dst,
                               int dstStride,
                               int width,
                               int height) {
    if (!src || !dst || width <= 0 || height <= 0 || srcStride < width * 3 ||
        dstStride < width * kBytesPerPixel) {
        return false;
    }
    // libyuv names formats by the order of the bytes in a little-endian word:
    // "RAW" is R, G, B in memory and "ARGB" is B, G, R, A in memory.
    return libyuv::RAWToARGB(src, srcStride, dst, dstStride, width, height) ==
           0;
}

}  // namespace skin
}  // namespace android
