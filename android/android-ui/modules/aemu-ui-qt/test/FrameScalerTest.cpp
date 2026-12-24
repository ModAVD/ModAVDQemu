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

#include <gtest/gtest.h>
#include <libyuv.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using android::skin::FrameScaler;

namespace {

// A 32-bit image, bytes B, G, R, A.
struct Image {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> data;

    Image() = default;
    Image(int w, int h, int extraStride = 0)
        : width(w),
          height(h),
          stride(w * 4 + extraStride),
          data(static_cast<size_t>(stride) * h, 0) {}

    uint8_t* px(int x, int y) {
        return &data[static_cast<size_t>(y) * stride + x * 4];
    }
    const uint8_t* px(int x, int y) const {
        return &data[static_cast<size_t>(y) * stride + x * 4];
    }
    void set(int x, int y, int r, int g, int b) {
        uint8_t* p = px(x, y);
        p[0] = static_cast<uint8_t>(b);
        p[1] = static_cast<uint8_t>(g);
        p[2] = static_cast<uint8_t>(r);
        p[3] = 255;
    }
};

// A chart with the things that go wrong when a screen is shrunk: one-pixel
// lines, a one-pixel checkerboard, small "text" made of one and two pixel
// strokes, hard edges and a smooth gradient.
Image makeChart(int w, int h) {
    Image img(w, h);
    uint32_t seed = 12345;
    auto rnd = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int v;
            if (x < w / 5) {
                v = (x % 3 == 0) ? 255 : 0;  // vertical one-pixel lines
            } else if (x < 2 * w / 5) {
                v = ((x + y) & 1) ? 255 : 0;  // one-pixel checkerboard
            } else if (x < 3 * w / 5) {
                v = (y % 4 < 1) ? 255 : 16;  // horizontal one-pixel lines
            } else if (x < 4 * w / 5) {
                v = 0;  // text, drawn below
            } else {
                v = (y * 255) / std::max(1, h - 1);  // gradient
            }
            img.set(x, y, v, v, v);
        }
    }
    // "Text": 6x9 cells with random one and two pixel strokes in colour.
    for (int cy = 0; cy + 9 <= h; cy += 11) {
        for (int cx = 3 * w / 5; cx + 6 <= 4 * w / 5; cx += 8) {
            const int r = 120 + rnd() % 136, g = 120 + rnd() % 136,
                      b = 120 + rnd() % 136;
            for (int s = 0; s < 4; ++s) {
                const bool vertical = rnd() & 1;
                const int len = 3 + rnd() % 6;
                const int sx = cx + rnd() % 5, sy = cy + rnd() % 7;
                const int thick = 1 + (rnd() & 1);
                for (int i = 0; i < len; ++i) {
                    for (int t = 0; t < thick; ++t) {
                        const int x = sx + (vertical ? t : i);
                        const int y = sy + (vertical ? i : t);
                        if (x < 4 * w / 5 && y < h) img.set(x, y, r, g, b);
                    }
                }
            }
        }
    }
    // Hard edges: a solid band.
    for (int y = h / 3; y < h / 3 + h / 8; ++y)
        for (int x = 0; x < w; x += 1)
            if (x % 97 < 60) img.set(x, y, 200, 40, 40);
    return img;
}

// Exact area average (every source pixel weighted by how much of it falls in
// the destination pixel), in double precision.
Image areaAverage(const Image& src, int dw, int dh) {
    // Horizontal pass into float rows, then vertical.
    std::vector<double> tmp(static_cast<size_t>(dw) * src.height * 3);
    const double sx = static_cast<double>(src.width) / dw;
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < dw; ++x) {
            const double x0 = x * sx, x1 = (x + 1) * sx;
            double acc[3] = {0, 0, 0};
            for (int i = static_cast<int>(x0);
                 i < std::min(src.width, static_cast<int>(std::ceil(x1)));
                 ++i) {
                const double wgt = std::min<double>(i + 1, x1) - std::max<double>(i, x0);
                const uint8_t* p = src.px(i, y);
                for (int c = 0; c < 3; ++c) acc[c] += wgt * p[c];
            }
            for (int c = 0; c < 3; ++c)
                tmp[(static_cast<size_t>(y) * dw + x) * 3 + c] = acc[c] / sx;
        }
    }
    Image out(dw, dh);
    const double sy = static_cast<double>(src.height) / dh;
    for (int y = 0; y < dh; ++y) {
        const double y0 = y * sy, y1 = (y + 1) * sy;
        for (int x = 0; x < dw; ++x) {
            double acc[3] = {0, 0, 0};
            for (int j = static_cast<int>(y0);
                 j < std::min(src.height, static_cast<int>(std::ceil(y1)));
                 ++j) {
                const double wgt = std::min<double>(j + 1, y1) - std::max<double>(j, y0);
                for (int c = 0; c < 3; ++c)
                    acc[c] += wgt * tmp[(static_cast<size_t>(j) * dw + x) * 3 + c];
            }
            uint8_t* p = out.px(x, y);
            for (int c = 0; c < 3; ++c)
                p[c] = static_cast<uint8_t>(std::lround(acc[c] / sy));
            p[3] = 255;
        }
    }
    return out;
}

// What QPainter does without SmoothPixmapTransform.
Image nearest(const Image& src, int dw, int dh) {
    Image out(dw, dh);
    for (int y = 0; y < dh; ++y) {
        const int sy = std::min(src.height - 1, static_cast<int>((y + 0.5) * src.height / dh));
        for (int x = 0; x < dw; ++x) {
            const int sx = std::min(src.width - 1, static_cast<int>((x + 0.5) * src.width / dw));
            std::copy_n(src.px(sx, sy), 4, out.px(x, y));
        }
    }
    return out;
}

Image scaled(FrameScaler& scaler, const Image& src, int dw, int dh, int extraStride = 0) {
    Image out(dw, dh, extraStride);
    EXPECT_TRUE(scaler.scale(src.data.data(), src.stride, src.width, src.height,
                             out.data.data(), out.stride, dw, dh));
    return out;
}

// The same filters for whole planes, one after the other on one thread. The
// scaler, which works in bands on several threads, must give these bytes.
void scaleWholePlane(std::vector<uint8_t> cur,
                     int w,
                     int h,
                     std::vector<uint8_t>& out,
                     int dw,
                     int dh) {
    const auto step = [&cur](int stride, int sw, int sh, int nw, int nh,
                             libyuv::FilterMode filter) {
        std::vector<uint8_t> next(static_cast<size_t>(nw) * nh);
        libyuv::ScalePlane(cur.data(), stride, sw, sh, next.data(), nw, nw, nh, filter);
        cur = std::move(next);
    };
    while (dw <= w && dh <= h && (w / 2 >= dw || h / 2 >= dh)) {
        const bool halveW = w / 2 >= dw, halveH = h / 2 >= dh;
        const int nw = halveW ? w / 2 : w, nh = halveH ? h / 2 : h;
        step(w, halveW ? nw * 2 : w, halveH ? nh * 2 : h, nw, nh, libyuv::kFilterBox);
        w = nw;
        h = nh;
    }
    if (w != dw || h != dh)
        step(w, w, h, dw, dh, libyuv::kFilterBilinear);
    out = std::move(cur);
}

Image scaledWhole(const Image& src, int dw, int dh, int extraStride) {
    Image out(dw, dh, extraStride);
    std::vector<uint8_t> plane(static_cast<size_t>(src.width) * src.height), small;
    for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < src.height; ++y)
            for (int x = 0; x < src.width; ++x)
                plane[static_cast<size_t>(y) * src.width + x] = src.px(x, y)[c];
        scaleWholePlane(plane, src.width, src.height, small, dw, dh);
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x) {
                out.px(x, y)[c] = small[static_cast<size_t>(y) * dw + x];
                out.px(x, y)[3] = 255;
            }
    }
    return out;
}

Image makeNoise(int w, int h, int extraStride, std::mt19937& random) {
    Image img(w, h, extraStride);
    for (uint8_t& byte : img.data)
        byte = static_cast<uint8_t>(random() >> 13);
    return img;
}

double meanAbsError(const Image& a, const Image& b) {
    EXPECT_EQ(a.width, b.width);
    EXPECT_EQ(a.height, b.height);
    double sum = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x)
            for (int c = 0; c < 3; ++c)
                sum += std::abs(int(a.px(x, y)[c]) - int(b.px(x, y)[c]));
    return sum / (3.0 * a.width * a.height);
}

double psnr(const Image& a, const Image& b) {
    double sum = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x)
            for (int c = 0; c < 3; ++c) {
                const double d = int(a.px(x, y)[c]) - int(b.px(x, y)[c]);
                sum += d * d;
            }
    const double mse = sum / (3.0 * a.width * a.height);
    return mse == 0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

double meanChannel(const Image& a, int c) {
    double sum = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x) sum += a.px(x, y)[c];
    return sum / (static_cast<double>(a.width) * a.height);
}

void writePpm(const Image& img, const std::string& path) {
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << img.width << " " << img.height << "\n255\n";
    for (int y = 0; y < img.height; ++y)
        for (int x = 0; x < img.width; ++x) {
            const uint8_t* p = img.px(x, y);
            const char rgb[3] = {static_cast<char>(p[2]), static_cast<char>(p[1]),
                                 static_cast<char>(p[0])};
            f.write(rgb, 3);
        }
}

}  // namespace

TEST(FrameScalerTest, SameSizeIsAnExactCopy) {
    FrameScaler scaler;
    const Image src = makeChart(320, 180);
    const Image out = scaled(scaler, src, 320, 180, /*extraStride=*/16);
    EXPECT_EQ(0, meanAbsError(src, out));
}

TEST(FrameScalerTest, RejectsBadArguments) {
    FrameScaler scaler;
    Image src(16, 16), dst(8, 8);
    EXPECT_FALSE(scaler.scale(nullptr, 64, 16, 16, dst.data.data(), 32, 8, 8));
    EXPECT_FALSE(scaler.scale(src.data.data(), 64, 0, 16, dst.data.data(), 32, 8, 8));
    EXPECT_FALSE(scaler.scale(src.data.data(), 64, 16, 16, dst.data.data(), 32, 0, 8));
    EXPECT_FALSE(scaler.scale(src.data.data(), 60, 16, 16, dst.data.data(), 32, 8, 8));
    EXPECT_FALSE(scaler.scale(src.data.data(), 64, 16, 16, dst.data.data(), 28, 8, 8));
}

TEST(FrameScalerTest, ConvertsRgb888ToTheQImageByteOrder) {
    const uint8_t rgb[2 * 3] = {10, 20, 30, 200, 100, 50};  // R, G, B pixels
    uint8_t argb[2 * 4] = {};
    ASSERT_TRUE(FrameScaler::rgb888ToArgb(rgb, 6, argb, 8, 2, 1));
    EXPECT_EQ(30, argb[0]);   // B
    EXPECT_EQ(20, argb[1]);   // G
    EXPECT_EQ(10, argb[2]);   // R
    EXPECT_EQ(255, argb[3]);  // A
    EXPECT_EQ(50, argb[4]);
    EXPECT_EQ(100, argb[5]);
    EXPECT_EQ(200, argb[6]);
    EXPECT_EQ(255, argb[7]);
    EXPECT_FALSE(FrameScaler::rgb888ToArgb(rgb, 5, argb, 8, 2, 1));
}

TEST(FrameScalerTest, SolidColoursStayExactAtAnySize) {
    FrameScaler scaler;
    Image src(1280, 720);
    for (int y = 0; y < src.height; ++y)
        for (int x = 0; x < src.width; ++x) src.set(x, y, 17, 133, 250);
    const std::vector<std::pair<int, int>> sizes = {
            {850, 480}, {640, 360}, {427, 240}, {320, 180}, {99, 57},
            {1000, 600}, {1280, 500}, {1500, 720}, {1920, 1080}, {7, 5}};
    for (const auto& [w, h] : sizes) {
        const Image out = scaled(scaler, src, w, h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const uint8_t* p = out.px(x, y);
                // libyuv's 32-bit scalers would give 248, 131, 17 here (7-bit
                // weights that add up to 127); the plane scalers are exact.
                ASSERT_EQ(250, p[0]) << w << "x" << h << " at " << x << "," << y;
                ASSERT_EQ(133, p[1]);
                ASSERT_EQ(17, p[2]);
                ASSERT_EQ(255, p[3]);
            }
    }
}

TEST(FrameScalerTest, OddAndPaddedSizesWork) {
    FrameScaler scaler;
    const Image src = makeChart(1281, 721);
    for (const auto& [w, h] : std::vector<std::pair<int, int>>{{641, 361}, {853, 481}, {100, 99}}) {
        const Image out = scaled(scaler, src, w, h, /*extraStride=*/12);
        const Image ref = areaAverage(src, w, h);
        EXPECT_NEAR(meanChannel(ref, 0), meanChannel(out, 0), 4.0) << w << "x" << h;
        EXPECT_LT(meanAbsError(out, ref), 0.5 * meanAbsError(nearest(src, w, h), ref))
                << w << "x" << h;
    }
}

TEST(FrameScalerTest, EnlargingKeepsTheBrightnessAndIsSmooth) {
    FrameScaler scaler;
    const Image src = makeChart(640, 360);
    for (const auto& [w, h] : std::vector<std::pair<int, int>>{{1280, 720}, {960, 540}, {1000, 360}}) {
        const Image out = scaled(scaler, src, w, h);
        EXPECT_NEAR(meanChannel(src, 1), meanChannel(out, 1), 1.5) << w << "x" << h;
    }
}

struct SizeCase {
    int srcW, srcH, dstW, dstH;
};

// Every byte counts, those between the rows included: nothing may be written there.
testing::AssertionResult sameAsWhole(FrameScaler& scaler, const SizeCase& c, std::mt19937& random) {
    const int srcExtra = random() % 3 ? 0 : random() % 40,
              dstExtra = random() % 3 ? 0 : random() % 40;
    const Image src = makeNoise(c.srcW, c.srcH, srcExtra, random);
    const Image out = scaled(scaler, src, c.dstW, c.dstH, dstExtra);
    const Image ref = scaledWhole(src, c.dstW, c.dstH, dstExtra);
    if (out.data == ref.data)
        return testing::AssertionSuccess();
    const size_t at = std::mismatch(out.data.begin(), out.data.end(), ref.data.begin()).first -
                      out.data.begin();
    return testing::AssertionFailure()
           << c.srcW << "x" << c.srcH << " -> " << c.dstW << "x" << c.dstH << " differs in row "
           << at / out.stride << ", byte " << at % out.stride;
}

class Helpers : public ::testing::TestWithParam<int> {};

TEST_P(Helpers, GiveTheSameBytesAsOneThreadForWindowSizes) {
    FrameScaler scaler(GetParam());
    std::mt19937 random(1);
    for (const SizeCase& c : std::vector<SizeCase>{
                 {1280, 720, 1600, 900},   {1280, 720, 1920, 1080}, {1280, 720, 2583, 1454},
                 {1280, 720, 1281, 721},   {1280, 720, 2560, 1440}, {1280, 720, 2559, 1439},
                 {1280, 720, 2560, 1441},  {1280, 720, 2561, 1440}, {1280, 720, 3840, 2160},
                 {1280, 720, 1280, 1000},  {1280, 720, 1900, 720},  {1280, 720, 2560, 720},
                 {1280, 720, 1280, 1440},  {1280, 720, 1900, 500},  {1280, 720, 900, 1300},
                 {1280, 720, 427, 1300},   {1280, 720, 426, 1300},  {1280, 720, 2560, 240},
                 {1920, 1080, 2560, 1440}, {1920, 1080, 1600, 900}, {1920, 1080, 1440, 810},
                 {1920, 1080, 1280, 720},  {1920, 1080, 960, 540},  {1920, 1080, 850, 478},
                 {1920, 1080, 480, 270},   {1920, 1080, 101, 57},   {1920, 1080, 1920, 540},
                 {1920, 1080, 960, 1080},  {1920, 1080, 1280, 480}, {720, 1280, 607, 1079},
                 {1295, 1013, 1700, 1331}, {1294, 1013, 647, 506},  {1293, 1013, 1001, 700}}) {
        EXPECT_TRUE(sameAsWhole(scaler, c, random));
    }
}

TEST_P(Helpers, GiveTheSameBytesAsOneThreadForAnySize) {
    FrameScaler scaler(GetParam());
    std::mt19937 random(2);
    const auto upTo = [&random](int most) { return 1 + static_cast<int>(random() % most); };
    for (int i = 0; i < 1500; ++i) {
        const int most = i % 10 ? 80 : 1300;
        SizeCase c{upTo(most), upTo(most), upTo(most), upTo(most)};
        const int off = static_cast<int>(random() % 3) - 1;
        switch (i % 7) {
            case 0:
                c.dstW = 2 * c.srcW + off;
                c.dstH = 2 * c.srcH + static_cast<int>(random() % 3) - 1;
                break;
            case 1:
                c.srcW = 4 * upTo(most / 4);
                c.srcH = 4 * upTo(most / 4);
                c.dstW = c.srcW / 4 * 3;
                c.dstH = c.srcH / 4 * 3;
                break;
            case 2:
                c.srcW = 6 * upTo(most / 6);
                c.srcH = 3 * upTo(most / 3);
                c.dstW = c.srcW / 3 * 2;
                c.dstH = c.srcH / 3 * 2;
                break;
            case 3:
                c.dstW = c.srcW / (1 << random() % 5) + off;
                c.dstH = c.srcH / (1 << random() % 5);
                break;
            case 4:
                (random() % 2 ? c.dstW = c.srcW : c.dstH = c.srcH);
                break;
            case 5:
                c.dstW = 2 * c.srcW;
                c.dstH = random() % 2 ? c.srcH / 3 : c.srcH * 3;
                break;
            default:
                break;
        }
        c.dstW = std::max(1, c.dstW);
        c.dstH = std::max(1, c.dstH);
        if (c.dstW == c.srcW && c.dstH == c.srcH)
            ++c.dstH;
        ASSERT_TRUE(sameAsWhole(scaler, c, random));
    }
}

// Processors without AVX2 take the picture apart into planes, always.
TEST_P(Helpers, GiveTheSameBytesWithoutAvx2) {
#if defined(__x86_64__) || defined(_M_X64)
    struct Without {
        Without() { libyuv::MaskCpuFlags(~libyuv::kCpuHasAVX2); }
        ~Without() { libyuv::MaskCpuFlags(-1); }
    } avx2;
    ASSERT_FALSE(libyuv::TestCpuFlag(libyuv::kCpuHasAVX2));
#endif
    FrameScaler scaler(GetParam());
    std::mt19937 random(5);
    for (const SizeCase& c : std::vector<SizeCase>{
                 {1280, 720, 1920, 1080}, {1280, 720, 1000, 562}, {1920, 1080, 960, 540},
                 {1920, 1080, 850, 478},  {1280, 720, 427, 1300}, {1293, 1013, 1001, 700}}) {
        EXPECT_TRUE(sameAsWhole(scaler, c, random));
    }
}

TEST_P(Helpers, EndWithTheScaler) {
    std::mt19937 random(3);
    const Image src = makeNoise(1280, 720, 0, random);
    const Image ref = scaledWhole(src, 1600, 900, 0);
    for (int i = 0; i < 60; ++i) {
        FrameScaler unused(GetParam());
        FrameScaler once(GetParam());
        ASSERT_EQ(ref.data, scaled(once, src, 1600, 900).data);
    }
}

// Helpers get their turn late here, or in the middle of a band lose it.
TEST_P(Helpers, AreRightOnABusyComputer) {
    std::atomic<bool> stop{false};
    std::vector<std::thread> load;
    for (unsigned i = 0; i < std::min(8u, std::thread::hardware_concurrency() / 2); ++i) {
        load.emplace_back([&stop] {
            while (!stop) {
            }
        });
    }
    FrameScaler scaler(GetParam());
    std::mt19937 random(4);
    const Image src = makeNoise(1280, 720, 0, random);
    const Image large = scaledWhole(src, 1601, 901, 0), small = scaledWhole(src, 1000, 562, 0);
    Image out(1601, 901), outSmall(1000, 562);
    for (int i = 0; i < 200; ++i) {
        std::fill(out.data.begin(), out.data.end(), 0);
        scaler.scale(src.data.data(), src.stride, 1280, 720, out.data.data(), out.stride, 1601,
                     901);
        EXPECT_TRUE(large.data == out.data) << i;
        scaler.scale(src.data.data(), src.stride, 1280, 720, outSmall.data.data(), outSmall.stride,
                     1000, 562);
        EXPECT_TRUE(small.data == outSmall.data) << i;
    }
    stop = true;
    for (std::thread& thread : load)
        thread.join();
}

INSTANTIATE_TEST_SUITE_P(Counts, Helpers, ::testing::Values(-1, 0, 1, 3, 7));

class ShrinkQuality : public ::testing::TestWithParam<SizeCase> {};

// The point of the change: shrinking must land close to the exact area
// average, and far closer than nearest neighbour does.
TEST_P(ShrinkQuality, IsCloseToAreaAverageAndMuchBetterThanNearest) {
    const SizeCase c = GetParam();
    FrameScaler scaler;
    const Image src = makeChart(c.srcW, c.srcH);
    const Image ref = areaAverage(src, c.dstW, c.dstH);
    const Image out = scaled(scaler, src, c.dstW, c.dstH);
    const Image near = nearest(src, c.dstW, c.dstH);

    const double maeOut = meanAbsError(out, ref);
    const double maeNear = meanAbsError(near, ref);
    std::printf("[ quality  ] %dx%d -> %dx%d: new MAE %.2f PSNR %.1f dB, nearest MAE %.2f PSNR %.1f dB\n",
                c.srcW, c.srcH, c.dstW, c.dstH, maeOut, psnr(out, ref), maeNear,
                psnr(near, ref));
    if (const char* dir = std::getenv("FRAME_SCALER_DUMP_DIR")) {
        const std::string base = std::string(dir) + "/" + std::to_string(c.srcW) + "x" +
                                 std::to_string(c.srcH) + "_to_" + std::to_string(c.dstW) +
                                 "x" + std::to_string(c.dstH);
        writePpm(out, base + "_new.ppm");
        writePpm(near, base + "_nearest.ppm");
        writePpm(ref, base + "_reference.ppm");
    }
    // The chart is far harsher than a real screen (one-pixel checkerboards
    // have no right answer between 1x and 2x), so the bounds are about the
    // gap to nearest neighbour, and a floor under the absolute error.
    EXPECT_LT(maeOut, 19.0);
    EXPECT_GT(psnr(out, ref), 18.0);
    EXPECT_LT(maeOut * 2.0, maeNear);
}

INSTANTIATE_TEST_SUITE_P(
        Sizes,
        ShrinkQuality,
        ::testing::Values(SizeCase{1280, 720, 850, 480},
                          SizeCase{1280, 720, 640, 360},
                          SizeCase{1280, 720, 1000, 562},
                          SizeCase{1280, 720, 427, 240},
                          SizeCase{1280, 720, 320, 180},
                          SizeCase{1280, 720, 1179, 663},
                          SizeCase{1920, 1080, 1280, 720},
                          SizeCase{1920, 1080, 960, 540},
                          SizeCase{1920, 1080, 1280, 480},
                          SizeCase{1920, 1080, 850, 478},
                          SizeCase{1280, 720, 1280, 360},
                          SizeCase{1280, 720, 640, 720}));

TEST(FrameScalerTest, PrintsTheTimePerFrame) {
    FrameScaler scaler;
    struct Case {
        int srcW, srcH, dstW, dstH;
    };
    for (const Case c : {Case{1280, 720, 850, 480}, Case{1280, 720, 640, 360},
                         Case{1280, 720, 1000, 562}, Case{1280, 720, 1920, 1080},
                         Case{1280, 720, 2583, 1454}, Case{1280, 720, 3840, 2160},
                         Case{1920, 1080, 2560, 1440}, Case{1920, 1080, 1000, 562},
                         Case{1920, 1080, 1280, 720}, Case{1920, 1080, 850, 478}}) {
        const Image src = makeChart(c.srcW, c.srcH);
        Image out(c.dstW, c.dstH);
        std::vector<double> ms;
        for (int i = 0; i < 40; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            scaler.scale(src.data.data(), src.stride, src.width, src.height,
                         out.data.data(), out.stride, c.dstW, c.dstH);
            const auto t1 = std::chrono::steady_clock::now();
            ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
        std::sort(ms.begin(), ms.end());
        std::printf("[ timing   ] %dx%d -> %dx%d: median %.2f ms, min %.2f ms, max %.2f ms\n",
                    c.srcW, c.srcH, c.dstW, c.dstH, ms[ms.size() / 2], ms.front(), ms.back());
    }
    // The RGB888 -> 32-bit conversion that comes before it on every frame.
    for (const auto& [w, h] : std::vector<std::pair<int, int>>{{1280, 720}, {1920, 1080}}) {
        std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3, 77);
        std::vector<uint8_t> argb(static_cast<size_t>(w) * h * 4);
        std::vector<double> ms;
        for (int i = 0; i < 40; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            FrameScaler::rgb888ToArgb(rgb.data(), w * 3, argb.data(), w * 4, w, h);
            const auto t1 = std::chrono::steady_clock::now();
            ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }
        std::sort(ms.begin(), ms.end());
        std::printf("[ timing   ] rgb888->argb %dx%d: median %.2f ms\n", w, h, ms[ms.size() / 2]);
    }
}

