#include "anie_format.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace anie {
namespace {

constexpr std::uint64_t kMaxFileBytes = 512ull * 1024u * 1024u;
constexpr std::uint64_t kMaxImagePixels = 64ull * 1024u * 1024u;
constexpr std::uint32_t kMaxImageSide = 32768u;
constexpr int kMaxNodes = 200000;
constexpr int kMaxDepth = 64;
constexpr std::uint32_t kMaxString = 1024u * 1024u;
constexpr std::uint32_t kMaxAudioBlock = 4u * 1024u * 1024u;
constexpr int kMaxThumbnailSide = 4096;

class Reader {
public:
    Reader(const std::uint8_t* aData, std::size_t aSize): mData(aData), mSize(aSize), mPos(0) {}

    std::size_t pos() const { return mPos; }
    std::size_t size() const { return mSize; }
    std::size_t remaining() const { return mSize - mPos; }
    const std::uint8_t* data() const { return mData; }

    bool seek(std::size_t aPos) {
        if (aPos > mSize)
            return false;
        mPos = aPos;
        return true;
    }

    bool skip(std::uint64_t aCount) {
        if (aCount > remaining())
            return false;
        mPos += static_cast<std::size_t>(aCount);
        return true;
    }

    bool readBytes(void* aDst, std::size_t aCount) {
        if (aCount > remaining())
            return false;
        if (aCount)
            std::memcpy(aDst, mData + mPos, aCount);
        mPos += aCount;
        return true;
    }

    bool u8(std::uint8_t& aValue) {
        if (remaining() < 1)
            return false;
        aValue = mData[mPos++];
        return true;
    }

    bool u32(std::uint32_t& aValue) {
        if (remaining() < 4)
            return false;
        aValue = std::uint32_t(mData[mPos]) | (std::uint32_t(mData[mPos + 1]) << 8) |
                 (std::uint32_t(mData[mPos + 2]) << 16) | (std::uint32_t(mData[mPos + 3]) << 24);
        mPos += 4;
        return true;
    }

    bool i32(std::int32_t& aValue) {
        std::uint32_t value = 0;
        if (!u32(value))
            return false;
        aValue = static_cast<std::int32_t>(value);
        return true;
    }

    bool u64(std::uint64_t& aValue) {
        std::uint32_t lo = 0;
        std::uint32_t hi = 0;
        if (!u32(lo) || !u32(hi))
            return false;
        aValue = (std::uint64_t(hi) << 32) | lo;
        return true;
    }

    bool f32(float& aValue) {
        std::uint32_t bits = 0;
        if (!u32(bits))
            return false;
        std::memcpy(&aValue, &bits, sizeof(aValue));
        return std::isfinite(aValue);
    }

    // The project stores strings as NUL-terminated UTF-8, padded so that
    // (length + 1) is a multiple of four.
    bool string(std::string& aValue) {
        if (remaining() < 1)
            return false;
        const std::size_t maxLen = std::min<std::size_t>(remaining(), kMaxString);
        const void* nul = std::memchr(mData + mPos, 0, maxLen);
        if (!nul)
            return false;
        const std::size_t length = static_cast<const std::uint8_t*>(nul) - (mData + mPos);
        aValue.assign(reinterpret_cast<const char*>(mData + mPos), length);
        mPos += length + 1;
        const std::size_t pad = (4 - ((length + 1) & 3)) & 3;
        return skip(pad);
    }

    bool fixedString(char* aDst, std::size_t aCount) { return readBytes(aDst, aCount); }

    bool alignAfter(std::uint64_t aLength) {
        const std::size_t pad = static_cast<std::size_t>((4 - (aLength & 3)) & 3);
        return skip(pad);
    }

private:
    const std::uint8_t* mData;
    std::size_t mSize;
    std::size_t mPos;
};

struct ImageSpan {
    bool present = false;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct Layer {
    std::int32_t id = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    ImageSpan image;
};

// Frame-0 presentation state of one image node in the object tree. The
// resource tree holds the PSD reference sheet; the object tree holds what the
// project actually shows: which layers are used, hidden, transparent, and
// which blend mode each one applies.
struct HsvFilter {
    bool active = false;
    int hue = 0;
    int saturation = 100;
    int value = 100;
    int absolute = 0;
};

struct ObjectNodeInfo;

struct ParsedProject {
    std::int64_t canvasWidth = 0;
    std::int64_t canvasHeight = 0;
    std::vector<Layer> layers;
    std::unique_ptr<ObjectNodeInfo> objectRoot;
    int startFrame = 0;
};

bool IsSignature(Reader& aIn, const char* aSignature, std::size_t aCount) {
    if (aIn.remaining() < aCount)
        return false;
    return std::memcmp(aIn.data() + aIn.pos(), aSignature, aCount) == 0;
}

bool ReadImageHeader(Reader& aIn, ImageSpan& aImage) {
    std::uint32_t compression = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (!aIn.u32(compression) || !aIn.u32(width) || !aIn.u32(height))
        return false;

    if (compression == 0) {
        if (width != 0 || height != 0)
            return false;
        aImage = ImageSpan();
        return true;
    }
    if (compression != 1)
        return false;
    if (width == 0 || height == 0 || width > kMaxImageSide || height > kMaxImageSide)
        return false;
    if (std::uint64_t(width) * height > kMaxImagePixels)
        return false;

    std::uint64_t total = 0;
    if (!aIn.u64(total) || total == 0 || total > aIn.remaining())
        return false;

    const std::uint64_t start = aIn.pos();
    const std::uint64_t worstLine = std::uint64_t(width) + width / 128u + 1u;
    std::uint64_t consumed = 0;

    for (std::uint32_t y = 0; y < height; ++y) {
        for (int channel = 0; channel < 4; ++channel) {
            std::uint32_t lineLength = 0;
            if (!aIn.u32(lineLength))
                return false;
            if (lineLength > worstLine || lineLength > aIn.remaining())
                return false;
            if (!aIn.skip(lineLength))
                return false;
            consumed += 4ull + lineLength;
        }
    }

    if (consumed != total || aIn.pos() - start != total)
        return false;
    if (!aIn.alignAfter(total))
        return false;

    aImage.present = true;
    aImage.offset = start;
    aImage.length = total;
    aImage.width = width;
    aImage.height = height;
    return true;
}

bool ParseNode(
    Reader& aIn,
    std::uint64_t aLimit,
    int aDepth,
    int& aNodeCount,
    std::unordered_set<std::uint32_t>& aSeenRefs,
    std::vector<Layer>& aLayers
) {
    if (aDepth > kMaxDepth || ++aNodeCount > kMaxNodes)
        return false;
    if (!IsSignature(aIn, "ResNode_", 8))
        return false;

    if (!aIn.skip(8))
        return false;
    std::uint64_t blockLength = 0;
    if (!aIn.u64(blockLength))
        return false;
    const std::uint64_t blockEnd = aIn.pos() + blockLength;
    if (blockEnd > aLimit || blockEnd < aIn.pos())
        return false;

    std::string identifier;
    std::int32_t childCount = 0;
    std::int32_t reference = 0;
    std::int32_t isLayer = 0;
    std::int32_t rect[4] = {0, 0, 0, 0};
    char blend[4] = {0, 0, 0, 0};

    if (!aIn.string(identifier) || !aIn.i32(childCount) || !aIn.i32(reference) || !aIn.i32(isLayer) ||
        !aIn.i32(rect[0]) || !aIn.i32(rect[1]) || !aIn.i32(rect[2]) || !aIn.i32(rect[3]) ||
        !aIn.fixedString(blend, 4))
        return false;
    if (childCount < 0 || childCount > kMaxNodes)
        return false;
    (void)isLayer;
    (void)blend;

    ImageSpan image;
    if (!ReadImageHeader(aIn, image))
        return false;

    if (aIn.pos() > blockEnd)
        return false;
    if (aIn.pos() < blockEnd) {
        // Older readers stop at the block end. Skipping, rather than failing,
        // keeps the thumbnailer usable when a later format appends a field.
        if (!aIn.seek(static_cast<std::size_t>(blockEnd)))
            return false;
    }

    if (image.present) {
        bool duplicate = false;
        if (reference > 0)
            duplicate = !aSeenRefs.insert(static_cast<std::uint32_t>(reference)).second;
        if (!duplicate) {
            Layer layer;
            layer.id = reference;
            layer.x = rect[0];
            layer.y = rect[1];
            layer.image = image;
            aLayers.push_back(layer);
        }
    }

    for (std::int32_t i = 0; i < childCount; ++i) {
        if (!ParseNode(aIn, aLimit, aDepth + 1, aNodeCount, aSeenRefs, aLayers))
            return false;
    }
    return aIn.pos() <= aLimit;
}

bool DecodePackBits(
    const std::uint8_t* aSrc,
    std::size_t aSrcSize,
    std::uint8_t* aDst,
    std::size_t aDstSize
) {
    std::size_t src = 0;
    std::size_t dst = 0;
    while (src < aSrcSize) {
        const std::int8_t header = static_cast<std::int8_t>(aSrc[src++]);
        if (header >= 0) {
            const std::size_t count = static_cast<std::size_t>(header) + 1;
            if (count > aSrcSize - src || count > aDstSize - dst)
                return false;
            std::memcpy(aDst + dst, aSrc + src, count);
            src += count;
            dst += count;
        } else if (header != -128) {
            const std::size_t count = static_cast<std::size_t>(1 - static_cast<int>(header));
            if (src >= aSrcSize || count > aDstSize - dst)
                return false;
            std::memset(aDst + dst, aSrc[src++], count);
            dst += count;
        }
    }
    return dst == aDstSize;
}

bool DecodeLayer(
    const std::uint8_t* aFile,
    std::size_t aFileSize,
    const Layer& aLayer,
    std::vector<std::uint8_t>& aRgba
) {
    const ImageSpan& image = aLayer.image;
    if (!image.present || image.width == 0 || image.height == 0)
        return false;
    if (image.offset > aFileSize || image.length > aFileSize - image.offset)
        return false;

    const std::uint64_t pixelCount = std::uint64_t(image.width) * image.height;
    if (pixelCount > kMaxImagePixels)
        return false;
    const std::size_t byteCount = static_cast<std::size_t>(pixelCount) * 4u;

    Reader in(aFile, aFileSize);
    if (!in.seek(static_cast<std::size_t>(image.offset)))
        return false;

    aRgba.assign(byteCount, 0);
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(image.width) + image.width / 128u + 1u);
    std::vector<std::uint8_t> row(image.width);
    std::uint64_t consumed = 0;

    for (std::uint32_t y = 0; y < image.height; ++y) {
        const std::size_t rowOffset = static_cast<std::size_t>(y) * image.width * 4u;
        for (int channel = 0; channel < 4; ++channel) {
            std::uint32_t lineLength = 0;
            if (!in.u32(lineLength))
                return false;
            if (lineLength > encoded.size() || lineLength > in.remaining())
                return false;
            if (!in.readBytes(encoded.data(), lineLength))
                return false;
            if (!DecodePackBits(encoded.data(), lineLength, row.data(), row.size()))
                return false;
            for (std::uint32_t x = 0; x < image.width; ++x)
                aRgba[rowOffset + static_cast<std::size_t>(x) * 4u + channel] = row[x];
            consumed += 4ull + lineLength;
        }
    }
    return consumed == image.length;
}

enum class BlendId {
    Normal,
    Darken,
    Multiply,
    ColorBurn,
    LinearBurn,
    Lighten,
    Screen,
    ColorDodge,
    LinearDodge,
    Overlay,
    SoftLight,
    HardLight,
    VividLight,
    LinearLight,
    PinLight,
    HardMix,
    Difference,
    Exclusion,
    Subtract,
    Divide,
    Hue,
    Saturation,
    Color,
    Luminosity,
    DarkerColor,
    LighterColor
};

BlendId BlendFromQuad(const std::array<char, 4>& aQuad) {
    const auto is = [&](const char* aName) {
        return std::memcmp(aQuad.data(), aName, 4) == 0;
    };
    if (is("norm") || is("pass"))
        return BlendId::Normal;
    if (is("dark"))
        return BlendId::Darken;
    if (is("mul "))
        return BlendId::Multiply;
    if (is("idiv"))
        return BlendId::ColorBurn;
    if (is("lbrn"))
        return BlendId::LinearBurn;
    if (is("lite"))
        return BlendId::Lighten;
    if (is("scrn"))
        return BlendId::Screen;
    if (is("div ") || is("gldd"))
        return BlendId::ColorDodge;
    if (is("lddg") || is("adgl"))
        return BlendId::LinearDodge;
    if (is("over"))
        return BlendId::Overlay;
    if (is("sLit"))
        return BlendId::SoftLight;
    if (is("hLit"))
        return BlendId::HardLight;
    if (is("vLit"))
        return BlendId::VividLight;
    if (is("lLit"))
        return BlendId::LinearLight;
    if (is("pLit"))
        return BlendId::PinLight;
    if (is("hMix"))
        return BlendId::HardMix;
    if (is("diff"))
        return BlendId::Difference;
    if (is("smud"))
        return BlendId::Exclusion;
    if (is("fsub"))
        return BlendId::Subtract;
    if (is("fdiv"))
        return BlendId::Divide;
    if (is("hue "))
        return BlendId::Hue;
    if (is("sat "))
        return BlendId::Saturation;
    if (is("colr"))
        return BlendId::Color;
    if (is("lum "))
        return BlendId::Luminosity;
    if (is("dkCl"))
        return BlendId::DarkerColor;
    if (is("lgCl"))
        return BlendId::LighterColor;
    return BlendId::Normal;
}

float SeparableBlend(BlendId aMode, float aBackdrop, float aSource) {
    const float cb = std::clamp(aBackdrop, 0.0f, 1.0f);
    const float cs = std::clamp(aSource, 0.0f, 1.0f);
    const auto colorBurn = [](float b, float s) {
        if (s <= 0.0f)
            return 0.0f;
        return 1.0f - std::min(1.0f, (1.0f - b) / s);
    };
    const auto colorDodge = [](float b, float s) {
        if (s >= 1.0f)
            return 1.0f;
        return std::min(1.0f, b / (1.0f - s));
    };

    switch (aMode) {
    case BlendId::Normal: return cs;
    case BlendId::Darken: return std::min(cb, cs);
    case BlendId::Multiply: return cb * cs;
    case BlendId::ColorBurn: return colorBurn(cb, cs);
    case BlendId::LinearBurn: return std::max(0.0f, cb + cs - 1.0f);
    case BlendId::Lighten: return std::max(cb, cs);
    case BlendId::Screen: return cb + cs - cb * cs;
    case BlendId::ColorDodge: return colorDodge(cb, cs);
    case BlendId::LinearDodge: return std::min(1.0f, cb + cs);
    case BlendId::Overlay:
        return cb < 0.5f ? 2.0f * cb * cs : 1.0f - 2.0f * (1.0f - cb) * (1.0f - cs);
    case BlendId::SoftLight: {
        if (cs <= 0.5f)
            return cb - (1.0f - 2.0f * cs) * cb * (1.0f - cb);
        const float d = cb <= 0.25f ? ((16.0f * cb - 12.0f) * cb + 4.0f) * cb : std::sqrt(cb);
        return cb + (2.0f * cs - 1.0f) * (d - cb);
    }
    case BlendId::HardLight:
        return cs < 0.5f ? 2.0f * cb * cs : 1.0f - 2.0f * (1.0f - cb) * (1.0f - cs);
    case BlendId::VividLight:
        return cs < 0.5f ? colorBurn(cb, 2.0f * cs) : colorDodge(cb, 2.0f * cs - 1.0f);
    case BlendId::LinearLight:
        return std::clamp(cb + 2.0f * cs - 1.0f, 0.0f, 1.0f);
    case BlendId::PinLight:
        return cs < 0.5f ? std::min(cb, 2.0f * cs) : std::max(cb, 2.0f * cs - 1.0f);
    case BlendId::HardMix: return cb + cs >= 1.0f ? 1.0f : 0.0f;
    case BlendId::Difference: return std::fabs(cb - cs);
    case BlendId::Exclusion: return cb + cs - 2.0f * cb * cs;
    case BlendId::Subtract: return std::max(0.0f, cb - cs);
    case BlendId::Divide: return cs <= 0.0f ? 1.0f : std::min(1.0f, cb / cs);
    default: return cs;
    }
}

float Luminance(const float aColor[3]) {
    return 0.30f * aColor[0] + 0.59f * aColor[1] + 0.11f * aColor[2];
}

void ClipColor(float aColor[3]) {
    const float lum = Luminance(aColor);
    const float minC = std::min({aColor[0], aColor[1], aColor[2]});
    const float maxC = std::max({aColor[0], aColor[1], aColor[2]});
    if (minC < 0.0f && lum != minC) {
        for (int i = 0; i < 3; ++i)
            aColor[i] = lum + (aColor[i] - lum) * lum / (lum - minC);
    }
    if (maxC > 1.0f && maxC != lum) {
        for (int i = 0; i < 3; ++i)
            aColor[i] = lum + (aColor[i] - lum) * (1.0f - lum) / (maxC - lum);
    }
}

void SetLuminance(float aColor[3], float aLum) {
    const float d = aLum - Luminance(aColor);
    for (int i = 0; i < 3; ++i)
        aColor[i] += d;
    ClipColor(aColor);
}

void SetSaturation(float aColor[3], float aSaturation) {
    int minIndex = 0;
    int midIndex = 1;
    int maxIndex = 2;
    if (aColor[minIndex] > aColor[midIndex])
        std::swap(minIndex, midIndex);
    if (aColor[midIndex] > aColor[maxIndex])
        std::swap(midIndex, maxIndex);
    if (aColor[minIndex] > aColor[midIndex])
        std::swap(minIndex, midIndex);

    if (aColor[maxIndex] > aColor[minIndex]) {
        aColor[midIndex] =
            (aColor[midIndex] - aColor[minIndex]) * aSaturation / (aColor[maxIndex] - aColor[minIndex]);
        aColor[maxIndex] = aSaturation;
    } else {
        aColor[midIndex] = 0.0f;
        aColor[maxIndex] = 0.0f;
    }
    aColor[minIndex] = 0.0f;
}

void BlendRgb(BlendId aMode, const float aBackdrop[3], const float aSource[3], float aOut[3]) {
    // Non-separable modes need the whole RGB triple. Hue/Saturation drive the
    // saturation of one input from the other, so compute it explicitly.
    if (aMode == BlendId::Hue || aMode == BlendId::Saturation || aMode == BlendId::Color ||
        aMode == BlendId::Luminosity || aMode == BlendId::DarkerColor ||
        aMode == BlendId::LighterColor) {
        const auto sat = [](const float c[3]) {
            return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]});
        };
        float out[3] = {aSource[0], aSource[1], aSource[2]};
        if (aMode == BlendId::Hue) {
            SetSaturation(out, sat(aBackdrop));
            SetLuminance(out, Luminance(aBackdrop));
        } else if (aMode == BlendId::Saturation) {
            out[0] = aBackdrop[0];
            out[1] = aBackdrop[1];
            out[2] = aBackdrop[2];
            SetSaturation(out, sat(aSource));
            SetLuminance(out, Luminance(aBackdrop));
        } else if (aMode == BlendId::Color) {
            SetLuminance(out, Luminance(aBackdrop));
        } else if (aMode == BlendId::Luminosity) {
            out[0] = aBackdrop[0];
            out[1] = aBackdrop[1];
            out[2] = aBackdrop[2];
            SetLuminance(out, Luminance(aSource));
        } else if (aMode == BlendId::DarkerColor) {
            const bool useBackdrop = Luminance(aBackdrop) < Luminance(aSource);
            for (int i = 0; i < 3; ++i)
                out[i] = useBackdrop ? aBackdrop[i] : aSource[i];
        } else { // LighterColor
            const bool useBackdrop = Luminance(aBackdrop) >= Luminance(aSource);
            for (int i = 0; i < 3; ++i)
                out[i] = useBackdrop ? aBackdrop[i] : aSource[i];
        }
        aOut[0] = out[0];
        aOut[1] = out[1];
        aOut[2] = out[2];
        return;
    }

    for (int i = 0; i < 3; ++i)
        aOut[i] = SeparableBlend(aMode, aBackdrop[i], aSource[i]);
}

void RgbToHsv(const float aRgb[3], float aHsv[3]) {
    const float r = aRgb[0];
    const float g = aRgb[1];
    const float b = aRgb[2];
    const float maxC = std::max({r, g, b});
    const float minC = std::min({r, g, b});
    const float delta = maxC - minC;

    float hue = 0.0f;
    if (delta > 1.0e-10f) {
        if (maxC == r)
            hue = (g - b) / delta;
        else if (maxC == g)
            hue = 2.0f + (b - r) / delta;
        else
            hue = 4.0f + (r - g) / delta;
        hue *= 1.0f / 6.0f;
        if (hue < 0.0f)
            hue += 1.0f;
    }
    aHsv[0] = hue;
    aHsv[1] = maxC > 0.0f ? delta / maxC : 0.0f;
    aHsv[2] = maxC;
}

void HsvToRgb(const float aHsv[3], float aRgb[3]) {
    const float h = aHsv[0] - std::floor(aHsv[0]);
    const float s = std::clamp(aHsv[1], 0.0f, 1.0f);
    const float v = std::clamp(aHsv[2], 0.0f, 1.0f);
    const float p = v * (1.0f - s);
    const float q = v * (1.0f - s * std::fmod(h * 6.0f, 1.0f));
    const float t = v * (1.0f - s * (1.0f - std::fmod(h * 6.0f, 1.0f)));
    switch (int(h * 6.0f) % 6) {
    case 0: aRgb[0] = v; aRgb[1] = t; aRgb[2] = p; break;
    case 1: aRgb[0] = q; aRgb[1] = v; aRgb[2] = p; break;
    case 2: aRgb[0] = p; aRgb[1] = v; aRgb[2] = t; break;
    case 3: aRgb[0] = p; aRgb[1] = q; aRgb[2] = v; break;
    case 4: aRgb[0] = t; aRgb[1] = p; aRgb[2] = v; break;
    default: aRgb[0] = v; aRgb[1] = p; aRgb[2] = q; break;
    }
}

void ApplyHsvFilter(const HsvFilter& aFilter, float aRgb[3]) {
    if (!aFilter.active)
        return;
    if (!aFilter.absolute && aFilter.hue == 0 && aFilter.saturation == 100 && aFilter.value == 100)
        return;

    float hsv[3] = {0.0f, 0.0f, 0.0f};
    RgbToHsv(aRgb, hsv);
    const float hueShift = float(aFilter.hue) / 360.0f;
    hsv[0] = aFilter.absolute ? hueShift : hsv[0] + hueShift;
    hsv[0] -= std::floor(hsv[0]);
    hsv[1] = std::min(1.0f, hsv[1] * float(aFilter.saturation) / 100.0f);
    hsv[2] = std::min(1.0f, hsv[2] * float(aFilter.value) / 100.0f);
    HsvToRgb(hsv, aRgb);
}

struct Affine {
    double m00 = 1.0;
    double m01 = 0.0;
    double m02 = 0.0;
    double m10 = 0.0;
    double m11 = 1.0;
    double m12 = 0.0;
};

Affine Multiply(const Affine& a, const Affine& b) {
    Affine r;
    r.m00 = a.m00 * b.m00 + a.m01 * b.m10;
    r.m01 = a.m00 * b.m01 + a.m01 * b.m11;
    r.m02 = a.m00 * b.m02 + a.m01 * b.m12 + a.m02;
    r.m10 = a.m10 * b.m00 + a.m11 * b.m10;
    r.m11 = a.m10 * b.m01 + a.m11 * b.m11;
    r.m12 = a.m10 * b.m02 + a.m11 * b.m12 + a.m12;
    return r;
}

Affine Translation(double x, double y) {
    Affine r;
    r.m02 = x;
    r.m12 = y;
    return r;
}

Affine Scaling(double x, double y) {
    Affine r;
    r.m00 = x;
    r.m11 = y;
    return r;
}

bool Invert(const Affine& m, Affine& inverse) {
    const double det = m.m00 * m.m11 - m.m01 * m.m10;
    if (!std::isfinite(det) || std::abs(det) < 1e-12)
        return false;
    inverse.m00 = m.m11 / det;
    inverse.m01 = -m.m01 / det;
    inverse.m10 = -m.m10 / det;
    inverse.m11 = m.m00 / det;
    inverse.m02 = -(inverse.m00 * m.m02 + inverse.m01 * m.m12);
    inverse.m12 = -(inverse.m10 * m.m02 + inverse.m11 * m.m12);
    return std::isfinite(inverse.m00) && std::isfinite(inverse.m01) &&
        std::isfinite(inverse.m02) && std::isfinite(inverse.m10) &&
        std::isfinite(inverse.m11) && std::isfinite(inverse.m12);
}

void CompositeLayer(
    const std::vector<std::uint8_t>& aRgba,
    const ImageSpan& aImage,
    std::int32_t aLayerX,
    std::int32_t aLayerY,
    double aScale,
    float aOpacity,
    const std::array<char, 4>& aBlendMode,
    const std::vector<HsvFilter>& aHsvFilters,
    const std::vector<std::uint8_t>* aMaskRgba,
    const ImageSpan* aMaskImage,
    std::int32_t aMaskX,
    std::int32_t aMaskY,
    const Affine* aTransform,
    float aImageOffsetX,
    float aImageOffsetY,
    const Affine* aMaskTransform,
    float aMaskOffsetX,
    float aMaskOffsetY,
    float aMaskOpacity,
    const std::vector<std::uint8_t>* aScreenMask,
    int aOutWidth,
    int aOutHeight,
    std::vector<std::uint8_t>& aCanvas
) {
    Affine inverse;
    Affine maskInverse;
    if ((aTransform && !Invert(*aTransform, inverse)) ||
        (aMaskRgba && aMaskTransform && !Invert(*aMaskTransform, maskInverse)))
        return;

    if (!std::isfinite(aOpacity))
        return;
    const BlendId blend = BlendFromQuad(aBlendMode);
    const float layerOpacity = std::clamp(aOpacity, 0.0f, 1.0f);
    const int width = static_cast<int>(aImage.width);
    const int height = static_cast<int>(aImage.height);
    const double invScale = 1.0 / aScale;

    double left = double(aLayerX) * aScale;
    double top = double(aLayerY) * aScale;
    double right = double(std::int64_t(aLayerX) + width) * aScale;
    double bottom = double(std::int64_t(aLayerY) + height) * aScale;
    if (aTransform) {
        left = top = std::numeric_limits<double>::infinity();
        right = bottom = -std::numeric_limits<double>::infinity();
        const double xs[2] = {double(aLayerX), double(std::int64_t(aLayerX) + width)};
        const double ys[2] = {double(aLayerY), double(std::int64_t(aLayerY) + height)};
        for (double x : xs) {
            for (double y : ys) {
                const double tx = aTransform->m00 * x + aTransform->m01 * y + aTransform->m02;
                const double ty = aTransform->m10 * x + aTransform->m11 * y + aTransform->m12;
                left = std::min(left, tx);
                right = std::max(right, tx);
                top = std::min(top, ty);
                bottom = std::max(bottom, ty);
            }
        }
    }
    if (!(right > 0.0) || !(left < aOutWidth) || !(bottom > 0.0) || !(top < aOutHeight))
        return;

    const int tx0 = static_cast<int>(std::floor(std::max(0.0, left - 1.0)));
    const int tx1 = static_cast<int>(std::ceil(std::min(double(aOutWidth), right + 1.0)));
    const int ty0 = static_cast<int>(std::floor(std::max(0.0, top - 1.0)));
    const int ty1 = static_cast<int>(std::ceil(std::min(double(aOutHeight), bottom + 1.0)));

    for (int ty = ty0; ty < ty1; ++ty) {
        for (int tx = tx0; tx < tx1; ++tx) {
            const double worldX = aTransform
                ? inverse.m00 * (tx + 0.5) + inverse.m01 * (ty + 0.5) + inverse.m02
                : (tx + 0.5) * invScale;
            const double worldY = aTransform
                ? inverse.m10 * (tx + 0.5) + inverse.m11 * (ty + 0.5) + inverse.m12
                : (ty + 0.5) * invScale;
            const double fx = worldX - aLayerX - aImageOffsetX - 0.5;
            const double fy = worldY - aLayerY - aImageOffsetY - 0.5;
            if (!(fx >= -0.5 && fx <= width - 0.5 && fy >= -0.5 && fy <= height - 0.5))
                continue;

            const int x0 = static_cast<int>(std::floor(fx));
            const int y0 = static_cast<int>(std::floor(fy));
            const double wx = fx - x0;
            const double wy = fy - y0;
            const int x0c = std::clamp(x0, 0, width - 1);
            const int x1c = std::clamp(x0 + 1, 0, width - 1);
            const int y0c = std::clamp(y0, 0, height - 1);
            const int y1c = std::clamp(y0 + 1, 0, height - 1);
            const std::uint8_t* p00 = aRgba.data() + (static_cast<std::size_t>(y0c) * width + x0c) * 4u;
            const std::uint8_t* p10 = aRgba.data() + (static_cast<std::size_t>(y0c) * width + x1c) * 4u;
            const std::uint8_t* p01 = aRgba.data() + (static_cast<std::size_t>(y1c) * width + x0c) * 4u;
            const std::uint8_t* p11 = aRgba.data() + (static_cast<std::size_t>(y1c) * width + x1c) * 4u;

            double alpha = 0.0;
            double red = 0.0;
            double green = 0.0;
            double blue = 0.0;
            const auto tap = [&](const std::uint8_t* p, double weight) {
                if (weight <= 0.0 || p[3] == 0)
                    return;
                const double a = double(p[3]) / 255.0;
                alpha += weight * a;
                red += weight * double(p[0]) / 255.0 * a;
                green += weight * double(p[1]) / 255.0 * a;
                blue += weight * double(p[2]) / 255.0 * a;
            };
            tap(p00, (1.0 - wx) * (1.0 - wy));
            tap(p10, wx * (1.0 - wy));
            tap(p01, (1.0 - wx) * wy);
            tap(p11, wx * wy);
            if (alpha <= 0.0)
                continue;

            float sourceAlpha = float(alpha) * layerOpacity;
            if (sourceAlpha <= 0.0f)
                continue;
            if (aMaskRgba && aMaskImage && aMaskImage->present) {
                const int mw = static_cast<int>(aMaskImage->width);
                const int mh = static_cast<int>(aMaskImage->height);
                const double maskWorldX = aMaskTransform
                    ? maskInverse.m00 * (tx + 0.5) + maskInverse.m01 * (ty + 0.5) + maskInverse.m02
                    : (tx + 0.5) * invScale;
                const double maskWorldY = aMaskTransform
                    ? maskInverse.m10 * (tx + 0.5) + maskInverse.m11 * (ty + 0.5) + maskInverse.m12
                    : (ty + 0.5) * invScale;
                const double mfx = maskWorldX - aMaskX - aMaskOffsetX - 0.5;
                const double mfy = maskWorldY - aMaskY - aMaskOffsetY - 0.5;
                if (!(mfx >= -0.5 && mfx <= mw - 0.5 && mfy >= -0.5 && mfy <= mh - 0.5))
                    continue;
                const int mx = static_cast<int>(std::floor(mfx));
                const int my = static_cast<int>(std::floor(mfy));
                const double maskWX = mfx - mx;
                const double maskWY = mfy - my;
                const int mx0 = std::clamp(mx, 0, mw - 1);
                const int mx1 = std::clamp(mx + 1, 0, mw - 1);
                const int my0 = std::clamp(my, 0, mh - 1);
                const int my1 = std::clamp(my + 1, 0, mh - 1);
                const auto maskAt = [&](int x, int y) {
                    return double((*aMaskRgba)[(static_cast<std::size_t>(y) * mw + x) * 4u + 3]) /
                        255.0;
                };
                const double maskAlpha = (1.0 - maskWX) * (1.0 - maskWY) * maskAt(mx0, my0) +
                    maskWX * (1.0 - maskWY) * maskAt(mx1, my0) +
                    (1.0 - maskWX) * maskWY * maskAt(mx0, my1) + maskWX * maskWY * maskAt(mx1, my1);
                sourceAlpha *= float(maskAlpha) * std::clamp(aMaskOpacity, 0.0f, 1.0f);
                if (sourceAlpha <= 0.0f)
                    continue;
            }
            if (aScreenMask) {
                const std::size_t si = (static_cast<std::size_t>(ty) * aOutWidth + tx) * 4u;
                const float coverage = si + 3u < aScreenMask->size()
                    ? float((*aScreenMask)[si + 3u]) / 255.0f : 0.0f;
                sourceAlpha *= coverage;
                if (sourceAlpha <= 0.0f)
                    continue;
            }

            const float invAlpha = 1.0f / float(alpha);
            float source[3] = {float(red) * invAlpha, float(green) * invAlpha, float(blue) * invAlpha};
            for (const HsvFilter& filter : aHsvFilters)
                ApplyHsvFilter(filter, source);

            const std::size_t di = (static_cast<std::size_t>(ty) * aOutWidth + tx) * 4u;
            const float dstAlpha = float(aCanvas[di + 3]) / 255.0f;
            const float dstB = float(aCanvas[di + 0]) / 255.0f;
            const float dstG = float(aCanvas[di + 1]) / 255.0f;
            const float dstR = float(aCanvas[di + 2]) / 255.0f;
            const float backdropStraight[3] = {
                dstAlpha > 0.0f ? dstR / dstAlpha : 0.0f,
                dstAlpha > 0.0f ? dstG / dstAlpha : 0.0f,
                dstAlpha > 0.0f ? dstB / dstAlpha : 0.0f
            };
            const bool nonSeparable = blend == BlendId::Hue || blend == BlendId::Saturation ||
                blend == BlendId::Color || blend == BlendId::Luminosity ||
                blend == BlendId::DarkerColor || blend == BlendId::LighterColor;
            const float backdropPremul[3] = {dstR, dstG, dstB};
            const float* blendBackdrop = nonSeparable ? backdropStraight : backdropPremul;
            // LayerDrawingFrag multiplies source RGB by uColor.a before calling
            // BLEND_FUNC. For non-Normal modes opacity therefore changes the
            // blend input itself, rather than lerping the completed blend.
            const float blendSource[3] = {
                source[0] * (blend == BlendId::Normal ? 1.0f : layerOpacity),
                source[1] * (blend == BlendId::Normal ? 1.0f : layerOpacity),
                source[2] * (blend == BlendId::Normal ? 1.0f : layerOpacity)
            };
            float blended[3] = {blendSource[0], blendSource[1], blendSource[2]};
            BlendRgb(blend, blendBackdrop, blendSource, blended);

            const float invSource = 1.0f - sourceAlpha;
            const float outR = sourceAlpha * ((1.0f - dstAlpha) * source[0] + dstAlpha * blended[0]) +
                invSource * dstR;
            const float outG = sourceAlpha * ((1.0f - dstAlpha) * source[1] + dstAlpha * blended[1]) +
                invSource * dstG;
            const float outB = sourceAlpha * ((1.0f - dstAlpha) * source[2] + dstAlpha * blended[2]) +
                invSource * dstB;
            const float outA = sourceAlpha + dstAlpha * invSource;
            aCanvas[di + 0] = static_cast<std::uint8_t>(std::clamp(int(outB * 255.0f + 0.5f), 0, 255));
            aCanvas[di + 1] = static_cast<std::uint8_t>(std::clamp(int(outG * 255.0f + 0.5f), 0, 255));
            aCanvas[di + 2] = static_cast<std::uint8_t>(std::clamp(int(outR * 255.0f + 0.5f), 0, 255));
            aCanvas[di + 3] = static_cast<std::uint8_t>(std::clamp(int(outA * 255.0f + 0.5f), 0, 255));
        }
    }
}

// ---------------------------------------------------------------------------
// Object tree (legacy key storage, format < 0.23)
//
// The resource block is the PSD reference sheet. The object tree is what the
// project presents: it names the layers in use, hides others, and carries the
// initial frame's transforms, depth, opacity and blend mode of each one.
// Thumbnail fidelity depends on reading this instead of drawing every embedded layer.
// ---------------------------------------------------------------------------

constexpr int kMaxObjectNodes = 100000;
constexpr int kMaxTimeMaps = 64;
constexpr int kMaxTimeKeys = 1000000;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

// Bone-free data needed to skin a layer: the area mesh from the image's
// GridMesh block plus the bone/pose keys that own it.
struct GridMeshData {
    Vec2 originOffset;
    std::vector<Vec2> positions;
    std::vector<Vec2> texCoords;
    std::vector<std::uint32_t> indices;
};

struct MoveValue {
    Vec2 pos;
    Vec2 centroid;
};

struct ScaleValue {
    float x = 1.0f;
    float y = 1.0f;
};

struct BoneKeyData;
struct PoseKeyData;

struct ObjectNodeInfo {
    std::int32_t id = 0;
    std::string name;
    const ObjectNodeInfo* parent = nullptr;
    bool visible = true;
    bool clipped = false;
    float opacity = 1.0f;
    MoveValue move;
    float rotate = 0.0f;
    ScaleValue scale;
    float depth = 0.0f;
    bool hasImage = false;
    std::int32_t imageRef = 0;
    Vec2 imageOffset;
    Vec2 meshOffset;
    std::array<char, 4> blend = {'n', 'o', 'r', 'm'};
    HsvFilter hsv;
    std::shared_ptr<GridMeshData> mesh;
    std::shared_ptr<BoneKeyData> bone;
    std::shared_ptr<PoseKeyData> pose;
    std::vector<ObjectNodeInfo> children;
};

Affine NodeLocalTransform(const ObjectNodeInfo& node) {
    const double c = std::cos(static_cast<double>(node.rotate));
    const double s = std::sin(static_cast<double>(node.rotate));
    Affine rotate;
    rotate.m00 = c;
    rotate.m01 = -s;
    rotate.m10 = s;
    rotate.m11 = c;
    return Multiply(
        Translation(node.move.pos.x, node.move.pos.y),
        Multiply(rotate, Multiply(Scaling(node.scale.x, node.scale.y),
                                  Translation(node.move.centroid.x, node.move.centroid.y)))
    );
}

struct FloatKey {
    int frame = 0;
    float value = 1.0f;
};

struct ImageKeyValue {
    std::int32_t ref = 0;
    std::array<char, 4> blend = {'n', 'o', 'r', 'm'};
    Vec2 offset;
    Vec2 meshOffset;
    std::shared_ptr<GridMeshData> mesh;
};

struct BoneDef {
    Vec2 world;
    float worldAngle = 0.0f;
};

struct BoneCache {
    std::int32_t node = 0;
    bool hasInner = false;
    double m00 = 1.0;
    double m01 = 0.0;
    double m02 = 0.0;
    double m10 = 0.0;
    double m11 = 1.0;
    double m12 = 0.0;
    std::vector<std::int32_t> indices0;
    std::vector<std::int32_t> indices1;
    std::vector<float> weights0;
    std::vector<float> weights1;
    int vertexCount = 0;
};

struct BoneKeyData {
    std::int32_t owner = 0;
    std::vector<BoneDef> bones;
    std::vector<BoneCache> caches;
};

struct PoseKeyData {
    std::vector<BoneDef> bones;
};

struct ImageKey {
    int frame = 0;
    ImageKeyValue value;
};

struct HsvKey {
    int frame = 0;
    HsvFilter value;
};

struct MoveKey {
    int frame = 0;
    MoveValue value;
};

struct ScaleKey {
    int frame = 0;
    ScaleValue value;
};

template<typename TValue, typename TKey>
TValue KeyValueAtFrame(
    const TValue& aBase,
    const std::vector<TKey>& aKeys,
    int aFrame
) {
    if (aKeys.empty())
        return aBase;

    bool foundExact = false;
    bool foundBefore = false;
    bool foundAfter = false;
    int bestBefore = std::numeric_limits<int>::min();
    int bestAfter = std::numeric_limits<int>::max();
    TValue before = aBase;
    TValue after = aBase;
    for (const TKey& key : aKeys) {
        if (key.frame == aFrame)
            foundExact = true;
        if (key.frame < aFrame && key.frame > bestBefore) {
            bestBefore = key.frame;
            before = key.value;
            foundBefore = true;
        }
        if (key.frame > aFrame && key.frame < bestAfter) {
            bestAfter = key.frame;
            after = key.value;
            foundAfter = true;
        }
    }
    if (foundExact) {
        for (auto it = aKeys.rbegin(); it != aKeys.rend(); ++it) {
            if (it->frame == aFrame)
                return it->value;
        }
    }
    if (foundBefore)
        return before;
    // A single gathered point perfectly follows the first future key.
    return foundAfter ? after : aBase;
}

float ValueAtFrame(float aBase, const std::vector<FloatKey>& aKeys, int aFrame) {
    if (aKeys.empty())
        return aBase;

    bool foundExact = false;
    bool foundBefore = false;
    bool foundAfter = false;
    int bestBefore = std::numeric_limits<int>::min();
    int bestAfter = std::numeric_limits<int>::max();
    float beforeValue = aBase;
    float afterValue = aBase;

    for (const FloatKey& key : aKeys) {
        if (key.frame == aFrame)
            foundExact = true;
        if (key.frame < aFrame && key.frame > bestBefore) {
            bestBefore = key.frame;
            beforeValue = key.value;
            foundBefore = true;
        }
        if (key.frame > aFrame && key.frame < bestAfter) {
            bestAfter = key.frame;
            afterValue = key.value;
            foundAfter = true;
        }
    }

    if (foundExact) {
        for (auto it = aKeys.rbegin(); it != aKeys.rend(); ++it) {
            if (it->frame == aFrame)
                return it->value;
        }
    }
    if (foundBefore)
        return beforeValue;
    return foundAfter ? afterValue : aBase;
}

ImageKeyValue ImageAtFrame(
    bool aHasBase,
    const ImageKeyValue& aBase,
    const std::vector<ImageKey>& aKeys,
    int aFrame
) {
    if (!aHasBase && aKeys.empty())
        return ImageKeyValue();

    if (!aKeys.empty()) {
        bool foundExact = false;
        bool foundBefore = false;
        int bestBefore = std::numeric_limits<int>::min();
        ImageKeyValue before = aBase;
        for (const ImageKey& key : aKeys) {
            if (key.frame == aFrame)
                foundExact = true;
            if (key.frame < aFrame && key.frame > bestBefore) {
                bestBefore = key.frame;
                before = key.value;
                foundBefore = true;
            }
        }
        if (foundExact) {
            for (auto it = aKeys.rbegin(); it != aKeys.rend(); ++it) {
                if (it->frame == aFrame)
                    return it->value;
            }
        }
        if (foundBefore)
            return before;
        // Image is a state track: before its first key AnimeEffects uses the
        // serialized base state, not the first future state.
        return aBase;
    }
    return aBase;
}

HsvFilter HsvAtFrame(const HsvFilter& aBase, const std::vector<HsvKey>& aKeys, int aFrame) {
    HsvFilter result = aBase;
    // A default without keys is not an active adjustment. Once a key map
    // exists, its first future key also activates the adjustment.
    if (aKeys.empty()) {
        result.active = false;
        return result;
    }

    bool foundExact = false;
    bool foundBefore = false;
    bool foundAfter = false;
    int bestBefore = std::numeric_limits<int>::min();
    int bestAfter = std::numeric_limits<int>::max();
    HsvFilter before = aBase;
    HsvFilter after = aBase;

    for (const HsvKey& key : aKeys) {
        if (key.frame == aFrame)
            foundExact = true;
        if (key.frame < aFrame && key.frame > bestBefore) {
            bestBefore = key.frame;
            before = key.value;
            foundBefore = true;
        }
        if (key.frame > aFrame && key.frame < bestAfter) {
            bestAfter = key.frame;
            after = key.value;
            foundAfter = true;
        }
    }
    if (foundExact) {
        for (auto it = aKeys.rbegin(); it != aKeys.rend(); ++it) {
            if (it->frame == aFrame)
                return it->value;
        }
    }
    return foundBefore ? before : (foundAfter ? after : result);
}

bool SkipEasings(Reader& aIn, int aMinor, int aComponents) {
    const std::uint64_t param =
        aMinor < 8 ? 12u : (aMinor < 13 ? 28u : (aMinor < 15 ? 32u : 36u));
    // Before 0.14 every key had one shared easing, even for vec2 values.
    const int storedComponents = aMinor < 14 ? 1 : aComponents;
    return aIn.skip(param * static_cast<std::uint64_t>(storedComponents));
}

bool SkipKeyTail(Reader& aIn, int aMinor) {
    if (aMinor >= 16) {
        if (!aIn.skip(4))
            return false;
        std::uint32_t proportional = 0;
        if (!aIn.u32(proportional))
            return false;
        if (proportional) {
            if (!aIn.skip(8 + 4 + 4))
                return false;
            const int components = aMinor >= 18 ? 5 : 3;
            if (!aIn.skip(8 * static_cast<std::uint64_t>(components)))
                return false;
        }
    }

    std::int32_t childCount = 0;
    if (!aIn.i32(childCount) || childCount < 0 || childCount > kMaxObjectNodes)
        return false;
    return aIn.skip(4ull * static_cast<std::uint64_t>(childCount));
}

bool ReadOpacityKey(Reader& aIn, int aMinor, float& aValue) {
    if (!aIn.skip(4)) // key reference id
        return false;
    if (!SkipEasings(aIn, aMinor, 1))
        return false;
    if (!aIn.f32(aValue))
        return false;
    return SkipKeyTail(aIn, aMinor);
}

bool ReadMoveKey(Reader& aIn, int aMinor, MoveValue& aValue) {
    std::int32_t spline = 0;
    if (!aIn.skip(4) || !SkipEasings(aIn, aMinor, 2) || !aIn.i32(spline) ||
        !aIn.f32(aValue.pos.x) || !aIn.f32(aValue.pos.y) ||
        !aIn.f32(aValue.centroid.x) || !aIn.f32(aValue.centroid.y))
        return false;
    (void)spline;
    return SkipKeyTail(aIn, aMinor);
}

bool ReadScaleKey(Reader& aIn, int aMinor, ScaleValue& aValue) {
    if (!aIn.skip(4) || !SkipEasings(aIn, aMinor, 2) ||
        !aIn.f32(aValue.x) || !aIn.f32(aValue.y))
        return false;
    return SkipKeyTail(aIn, aMinor);
}

bool ReadFloatKey(Reader& aIn, int aMinor, float& aValue) {
    return ReadOpacityKey(aIn, aMinor, aValue);
}

bool ReadHsvKey(Reader& aIn, int aMinor, HsvFilter& aValue) {
    if (!aIn.skip(4)) // key reference id
        return false;
    const int components = aMinor >= 14 ? 3 : 1;
    if (!SkipEasings(aIn, aMinor, components))
        return false;

    int hue = 0;
    int saturation = 100;
    int value = 100;
    int absolute = 0;
    if (!aIn.i32(hue) || !aIn.i32(saturation) || !aIn.i32(value) || !aIn.i32(absolute))
        return false;
    // HSV keys carry no child list: the historical (and observed) layout goes
    // straight to the next key. Reading a childCount here consumes the next
    // key's frame and desynchronises the map.

    aValue.active = true;
    aValue.hue = hue;
    aValue.saturation = saturation;
    aValue.value = value;
    aValue.absolute = absolute;
    return true;
}

bool ReadImageKey(Reader& aIn, int aMinor, ImageKeyValue& aValue) {
    if (!aIn.skip(4)) // key reference id
        return false;
    const int components = aMinor >= 14 ? 2 : 1;
    if (!SkipEasings(aIn, aMinor, components))
        return false;

    std::int32_t ref = 0;
    char blend[4] = {'n', 'o', 'r', 'm'};
    if (!aIn.i32(ref) || !aIn.fixedString(blend, 4) ||
        !aIn.f32(aValue.offset.x) || !aIn.f32(aValue.offset.y))
        return false;

    if (!IsSignature(aIn, "GridMesh", 8) || !aIn.skip(8))
        return false;
    std::uint64_t meshLength = 0;
    if (!aIn.u64(meshLength))
        return false;
    const std::uint64_t meshStart = aIn.pos();
    const std::uint64_t meshEnd = meshStart + meshLength;
    if (meshEnd < meshStart || meshEnd > aIn.size())
        return false;
    std::int32_t gridType = 0;
    std::int32_t gridWidth = 0;
    std::int32_t gridHeight = 0;
    if (!aIn.i32(gridType) || !aIn.i32(gridWidth) || !aIn.i32(gridHeight) ||
        !aIn.f32(aValue.meshOffset.x) || !aIn.f32(aValue.meshOffset.y))
        return false;

    // The GridMesh payload is optional for the thumbnail: when it cannot be
    // decoded we keep the existing affine path. The block length still tells
    // us exactly where the key continues.
    aValue.mesh.reset();
    auto mesh = std::make_shared<GridMeshData>();
    mesh->originOffset = aValue.meshOffset;
    std::int32_t cellPx = 0;
    std::int32_t primitive = 0;
    std::int32_t indexCount = 0;
    bool meshOk = aIn.i32(cellPx) && aIn.i32(primitive) && aIn.i32(indexCount);
    if (meshOk && indexCount >= 0 && indexCount <= 12000000) {
        mesh->indices.reserve(static_cast<std::size_t>(indexCount));
        for (std::int32_t i = 0; i < indexCount && meshOk; ++i) {
            std::uint32_t index = 0;
            meshOk = aIn.u32(index);
            if (meshOk)
                mesh->indices.push_back(index);
        }
        std::int32_t vertexCount = 0;
        meshOk = meshOk && aIn.i32(vertexCount) && vertexCount > 0 && vertexCount <= 1000000;
        if (meshOk) {
            mesh->positions.resize(static_cast<std::size_t>(vertexCount));
            mesh->texCoords.resize(static_cast<std::size_t>(vertexCount));
            for (std::int32_t i = 0; i < vertexCount && meshOk; ++i) {
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                meshOk = aIn.f32(x) && aIn.f32(y) && aIn.f32(z);
                mesh->positions[static_cast<std::size_t>(i)] = {x, y};
            }
            // GridMesh stores FFD offsets alongside the base positions; the
            // rendered vertex is position + offset (see MeshTransformer).
            for (std::int32_t i = 0; i < vertexCount && meshOk; ++i) {
                float ox = 0.0f;
                float oy = 0.0f;
                float oz = 0.0f;
                meshOk = aIn.f32(ox) && aIn.f32(oy) && aIn.f32(oz);
                mesh->positions[static_cast<std::size_t>(i)].x += ox;
                mesh->positions[static_cast<std::size_t>(i)].y += oy;
            }
            for (std::int32_t i = 0; i < vertexCount && meshOk; ++i) {
                float u = 0.0f;
                float v = 0.0f;
                meshOk = aIn.f32(u) && aIn.f32(v);
                mesh->texCoords[static_cast<std::size_t>(i)] = {u, v};
            }
            meshOk = meshOk && aIn.skip(std::uint64_t(vertexCount) * 12u);
            meshOk = meshOk && aIn.skip(std::uint64_t(vertexCount) * 24u);
            std::int32_t vr[4] = {0, 0, 0, 0};
            meshOk = meshOk && aIn.i32(vr[0]) && aIn.i32(vr[1]) && aIn.i32(vr[2]) &&
                aIn.i32(vr[3]);
            meshOk = meshOk && aIn.pos() <= static_cast<std::size_t>(meshEnd);
            if (meshOk && mesh->indices.size() >= 3 &&
                mesh->indices.size() % 3 == 0) {
                bool indicesOk = true;
                for (std::uint32_t index : mesh->indices) {
                    if (index >= mesh->positions.size()) {
                        indicesOk = false;
                        break;
                    }
                }
                if (indicesOk)
                    aValue.mesh = std::move(mesh);
            }
        }
    }
    if (!aIn.seek(meshEnd))
        return false;

    if (!SkipKeyTail(aIn, aMinor))
        return false;

    aValue.ref = ref;
    std::memcpy(aValue.blend.data(), blend, 4);
    return true;
}


// --- Bone / pose keys -------------------------------------------------------
// AnimeEffects stores a bind-pose skeleton (BoneKey), an animated pose
// (PoseKey) and a per-vertex influence map. They are enough to reproduce the
// first-frame deformation of skinned layers without Qt or OpenGL.

constexpr int kMaxBones = 4096;

Affine AffineFromColumnMajor(const float a[16]) {
    Affine m;
    m.m00 = a[0];
    m.m10 = a[1];
    m.m01 = a[4];
    m.m11 = a[5];
    m.m02 = a[12];
    m.m12 = a[13];
    return m;
}

bool ReadBoneShape(Reader& aIn) {
    std::uint32_t valid = 0;
    if (!aIn.u32(valid))
        return false;
    if (!aIn.skip(16 + 8 + 4 + 4 + 16 + 8 + 8 + 16))
        return false;
    std::int32_t polygonCount = 0;
    if (!aIn.i32(polygonCount) || polygonCount < 0 || polygonCount > 1000000)
        return false;
    return aIn.skip(std::uint64_t(polygonCount) * 8u);
}

bool ReadBoneRecursive(Reader& aIn, int aDepth, std::vector<BoneDef>& aBones) {
    if (aDepth > 64 || aBones.size() > static_cast<std::size_t>(kMaxBones))
        return false;
    std::int32_t childCount = 0;
    if (!aIn.i32(childCount) || childCount < 0 || childCount > kMaxBones)
        return false;
    std::int32_t id = 0;
    std::int32_t origin = 0;
    if (!aIn.i32(id) || !aIn.i32(origin))
        return false;
    float localX = 0.0f;
    float localY = 0.0f;
    float localAngle = 0.0f;
    if (!aIn.f32(localX) || !aIn.f32(localY) || !aIn.f32(localAngle))
        return false;
    if (!aIn.skip(16)) // local range
        return false;
    if (!ReadBoneShape(aIn))
        return false;
    std::int32_t bindCount = 0;
    if (!aIn.i32(bindCount) || bindCount < 0 || bindCount > kMaxBones)
        return false;
    if (!aIn.skip(std::uint64_t(bindCount) * 4u))
        return false;
    BoneDef def;
    float rotate = 0.0f;
    if (!aIn.f32(def.world.x) || !aIn.f32(def.world.y) || !aIn.f32(def.worldAngle) ||
        !aIn.f32(rotate))
        return false;
    aBones.push_back(def);
    for (std::int32_t i = 0; i < childCount; ++i) {
        if (!ReadBoneRecursive(aIn, aDepth + 1, aBones))
            return false;
    }
    return true;
}

bool ReadBoneKeyData(Reader& aIn, BoneKeyData& aKey) {
    std::int32_t topCount = 0;
    if (!aIn.i32(topCount) || topCount < 0 || topCount > kMaxBones)
        return false;
    for (std::int32_t i = 0; i < topCount; ++i) {
        if (!ReadBoneRecursive(aIn, 0, aKey.bones))
            return false;
    }
    std::int32_t owner = 0;
    std::int32_t cacheCount = 0;
    if (!aIn.i32(owner) || !aIn.i32(cacheCount) || cacheCount < 0 || cacheCount > kMaxBones)
        return false;
    aKey.owner = owner;
    for (std::int32_t c = 0; c < cacheCount; ++c) {
        BoneCache cache;
        if (!aIn.i32(cache.node))
            return false;
        float matrix[16] = {0.0f};
        for (float& value : matrix) {
            if (!aIn.f32(value))
                return false;
        }
        cache.hasInner = true;
        const Affine inner = AffineFromColumnMajor(matrix);
        cache.m00 = inner.m00;
        cache.m01 = inner.m01;
        cache.m02 = inner.m02;
        cache.m10 = inner.m10;
        cache.m11 = inner.m11;
        cache.m12 = inner.m12;
        if (!aIn.skip(8 + 8)) // obsolete origin offset + frame sign
            return false;
        std::int32_t vertexCount = 0;
        std::int32_t maxBoneCount = 0;
        if (!aIn.i32(vertexCount) || !aIn.i32(maxBoneCount) || vertexCount < 0 ||
            vertexCount > 1000000)
            return false;
        const std::size_t influenceCount = static_cast<std::size_t>(vertexCount) * 4u;
        cache.vertexCount = vertexCount;
        cache.indices0.resize(influenceCount);
        cache.indices1.resize(influenceCount);
        cache.weights0.resize(influenceCount);
        cache.weights1.resize(influenceCount);
        for (std::int32_t& index : cache.indices0) {
            if (!aIn.i32(index))
                return false;
        }
        for (std::int32_t& index : cache.indices1) {
            if (!aIn.i32(index))
                return false;
        }
        for (float& weight : cache.weights0) {
            if (!aIn.f32(weight))
                return false;
        }
        for (float& weight : cache.weights1) {
            if (!aIn.f32(weight))
                return false;
        }
        aKey.caches.push_back(std::move(cache));
    }
    std::int32_t bindingCount = 0;
    if (!aIn.i32(bindingCount) || bindingCount < 0 || bindingCount > kMaxBones)
        return false;
    return aIn.skip(std::uint64_t(bindingCount) * (8u + 64u));
}

bool ReadPoseKeyData(Reader& aIn, int aMinor, PoseKeyData& aKey) {
    if (!SkipEasings(aIn, aMinor, 1))
        return false;
    std::int32_t topCount = 0;
    if (!aIn.i32(topCount) || topCount < 0 || topCount > kMaxBones)
        return false;
    for (std::int32_t i = 0; i < topCount; ++i) {
        if (!ReadBoneRecursive(aIn, 0, aKey.bones))
            return false;
    }
    return true;
}

bool SkipTimeKeyTail(Reader& aIn) {
    std::int32_t childCount = 0;
    if (!aIn.i32(childCount) || childCount < 0 || childCount > kMaxBones)
        return false;
    return aIn.skip(std::uint64_t(childCount) * 4u);
}

// Reads one TimeMap_ block. Returns by leaving the stream at the block end.
bool ReadLegacyTimeMap(Reader& aIn, int aMinor, int aFrame, ObjectNodeInfo& aNode) {
    if (!IsSignature(aIn, "TimeMap_", 8) || !aIn.skip(8))
        return false;
    std::uint64_t blockLength = 0;
    if (!aIn.u64(blockLength))
        return false;
    const std::uint64_t blockEnd = aIn.pos() + blockLength;
    if (blockEnd < aIn.pos() || blockEnd > aIn.size())
        return false;

    std::string name;
    if (!aIn.string(name))
        return false;
    const bool isOpacity = name == "Opa" || name == "Opacity";
    const bool isMove = name == "Move";
    const bool isRotate = name == "Rotate";
    const bool isScale = name == "Scale";
    const bool isDepth = name == "Depth";
    const bool isFloatKey = isOpacity || isRotate || isDepth;
    const bool isImage = name == "Image";
    const bool isHsv = name == "HSV";
    const bool isBone = name == "Bone";
    const bool isPose = name == "Pose";

    if (isBone || isPose) {
        std::uint32_t hasBase = 0;
        if (!aIn.u32(hasBase) || hasBase > 1)
            return false;
        if (hasBase) {
            if (!aIn.skip(4)) // base key reference id
                return false;
            if (isBone) {
                BoneKeyData base;
                if (!ReadBoneKeyData(aIn, base) || !SkipTimeKeyTail(aIn))
                    return false;
            } else {
                PoseKeyData base;
                if (!ReadPoseKeyData(aIn, aMinor, base) || !SkipTimeKeyTail(aIn))
                    return false;
            }
        }
        std::int32_t keyCount = 0;
        if (!aIn.i32(keyCount) || keyCount < 0 || keyCount > kMaxTimeKeys)
            return false;
        std::shared_ptr<BoneKeyData> bestBone;
        std::shared_ptr<PoseKeyData> bestPose;
        int bestFrame = std::numeric_limits<int>::min();
        for (std::int32_t i = 0; i < keyCount; ++i) {
            std::int32_t frame = 0;
            if (!aIn.i32(frame) || !aIn.skip(4)) // frame + key reference id
                return false;
            if (isBone) {
                auto key = std::make_shared<BoneKeyData>();
                if (!ReadBoneKeyData(aIn, *key) || !SkipTimeKeyTail(aIn))
                    return false;
                if (frame <= aFrame && frame >= bestFrame) {
                    bestFrame = frame;
                    bestBone = std::move(key);
                }
            } else {
                auto key = std::make_shared<PoseKeyData>();
                if (!ReadPoseKeyData(aIn, aMinor, *key) || !SkipTimeKeyTail(aIn))
                    return false;
                if (frame <= aFrame && frame >= bestFrame) {
                    bestFrame = frame;
                    bestPose = std::move(key);
                }
            }
        }
        if (isBone)
            aNode.bone = std::move(bestBone);
        else
            aNode.pose = std::move(bestPose);
        if (aIn.pos() > blockEnd)
            return false;
        return aIn.seek(static_cast<std::size_t>(blockEnd));
    }

    if (isFloatKey || isMove || isScale || isImage || isHsv) {
        std::uint32_t hasBase = 0;
        if (!aIn.u32(hasBase) || hasBase > 1)
            return false;

        float floatBase = isRotate || isDepth ? 0.0f : 1.0f;
        MoveValue moveBase;
        ScaleValue scaleBase;
        ImageKeyValue imageBase;
        HsvFilter hsvBase;
        std::vector<FloatKey> floatKeys;
        std::vector<MoveKey> moveKeys;
        std::vector<ScaleKey> scaleKeys;
        std::vector<ImageKey> imageKeys;
        std::vector<HsvKey> hsvKeys;

        if (hasBase) {
            if (isFloatKey) {
                if (!ReadFloatKey(aIn, aMinor, floatBase))
                    return false;
            } else if (isMove) {
                if (!ReadMoveKey(aIn, aMinor, moveBase))
                    return false;
            } else if (isScale) {
                if (!ReadScaleKey(aIn, aMinor, scaleBase))
                    return false;
            } else if (isImage) {
                if (!ReadImageKey(aIn, aMinor, imageBase))
                    return false;
            } else {
                if (!ReadHsvKey(aIn, aMinor, hsvBase))
                    return false;
            }
        }

        std::int32_t keyCount = 0;
        if (!aIn.i32(keyCount) || keyCount < 0 || keyCount > kMaxTimeKeys)
            return false;
        if (isFloatKey)
            floatKeys.reserve(static_cast<std::size_t>(std::min(keyCount, 4096)));
        if (isMove)
            moveKeys.reserve(static_cast<std::size_t>(std::min(keyCount, 4096)));
        if (isScale)
            scaleKeys.reserve(static_cast<std::size_t>(std::min(keyCount, 4096)));
        if (isImage)
            imageKeys.reserve(static_cast<std::size_t>(std::min(keyCount, 4096)));
        if (isHsv)
            hsvKeys.reserve(static_cast<std::size_t>(std::min(keyCount, 4096)));

        for (std::int32_t i = 0; i < keyCount; ++i) {
            int frame = 0;
            if (!aIn.i32(frame))
                return false;
            if (isFloatKey) {
                FloatKey key;
                key.frame = frame;
                if (!ReadFloatKey(aIn, aMinor, key.value))
                    return false;
                floatKeys.push_back(key);
            } else if (isMove) {
                MoveKey key;
                key.frame = frame;
                if (!ReadMoveKey(aIn, aMinor, key.value))
                    return false;
                moveKeys.push_back(key);
            } else if (isScale) {
                ScaleKey key;
                key.frame = frame;
                if (!ReadScaleKey(aIn, aMinor, key.value))
                    return false;
                scaleKeys.push_back(key);
            } else if (isImage) {
                ImageKey key;
                key.frame = frame;
                if (!ReadImageKey(aIn, aMinor, key.value))
                    return false;
                imageKeys.push_back(key);
            } else {
                HsvKey key;
                key.frame = frame;
                if (!ReadHsvKey(aIn, aMinor, key.value))
                    return false;
                hsvKeys.push_back(key);
            }
        }

        if (isOpacity) {
            aNode.opacity = ValueAtFrame(floatBase, floatKeys, aFrame);
        } else if (isRotate) {
            aNode.rotate = ValueAtFrame(floatBase, floatKeys, aFrame);
        } else if (isDepth) {
            aNode.depth = ValueAtFrame(floatBase, floatKeys, aFrame);
        } else if (isMove) {
            aNode.move = KeyValueAtFrame(moveBase, moveKeys, aFrame);
        } else if (isScale) {
            aNode.scale = KeyValueAtFrame(scaleBase, scaleKeys, aFrame);
        } else if (isImage) {
            const ImageKeyValue value = ImageAtFrame(hasBase != 0, imageBase, imageKeys, aFrame);
            aNode.hasImage = value.ref > 0;
            aNode.imageRef = value.ref;
            aNode.imageOffset = value.offset;
            aNode.meshOffset = value.meshOffset;
            aNode.mesh = value.mesh;
            aNode.blend = value.blend;
        } else {
            aNode.hsv = HsvAtFrame(hsvBase, hsvKeys, aFrame);
        }
    }

    if (aIn.pos() > blockEnd)
        return false;
    return aIn.seek(static_cast<std::size_t>(blockEnd));
}

bool ReadLegacyTimeLine(Reader& aIn, int aMinor, int aFrame, ObjectNodeInfo& aNode) {
    if (!IsSignature(aIn, "TimeLine", 8) || !aIn.skip(8))
        return false;
    std::uint64_t length = 0;
    if (!aIn.u64(length))
        return false;
    const std::uint64_t end = aIn.pos() + length;
    if (end < aIn.pos() || end > aIn.size())
        return false;

    std::int32_t mapCount = 0;
    if (!aIn.i32(mapCount) || mapCount < 0 || mapCount > kMaxTimeMaps)
        return false;

    for (std::int32_t i = 0; i < mapCount; ++i) {
        if (!ReadLegacyTimeMap(aIn, aMinor, aFrame, aNode))
            return false;
    }
    if (aIn.pos() > end)
        return false;
    return aIn.seek(static_cast<std::size_t>(end));
}

bool ReadObjectNode(
    Reader& aIn,
    int aMinor,
    int aFrame,
    std::uint64_t aLimit,
    int aDepth,
    int& aNodeCount,
    ObjectNodeInfo& aNode
) {
    if (aDepth > kMaxDepth || ++aNodeCount > kMaxObjectNodes)
        return false;
    if (!IsSignature(aIn, "ObjNode_", 8) || !aIn.skip(8))
        return false;
    std::uint64_t nodeLength = 0;
    if (!aIn.u64(nodeLength))
        return false;
    const std::uint64_t nodeEnd = aIn.pos() + nodeLength;
    if (nodeEnd < aIn.pos() || nodeEnd > aLimit)
        return false;

    std::int32_t type = 0;
    std::int32_t childCount = 0;
    std::int32_t reference = 0;
    if (!aIn.i32(type) || !aIn.i32(childCount) || !aIn.i32(reference))
        return false;
    if (type < 0 || type > 1 || childCount < 0 || childCount > kMaxObjectNodes)
        return false;
    aNode.id = reference;

    const char* nodeSignature = type == 0 ? "LayerNd_" : "FolderNd";
    if (!IsSignature(aIn, nodeSignature, 8) || !aIn.skip(8))
        return false;
    std::uint64_t blockLength = 0;
    if (!aIn.u64(blockLength))
        return false;
    const std::uint64_t blockEnd = aIn.pos() + blockLength;
    if (blockEnd < aIn.pos() || blockEnd > nodeEnd)
        return false;

    std::string name;
    std::uint32_t visible = 0;
    std::uint32_t slim = 0;
    std::int32_t rect[4] = {0, 0, 0, 0};
    std::uint32_t clipped = 0;
    if (!aIn.string(name) || !aIn.u32(visible) || !aIn.u32(slim) || !aIn.i32(rect[0]) ||
        !aIn.i32(rect[1]) || !aIn.i32(rect[2]) || !aIn.i32(rect[3]) || !aIn.u32(clipped))
        return false;
    (void)slim;
    (void)rect;

    aNode.name = std::move(name);
    aNode.visible = visible != 0;
    aNode.clipped = clipped != 0;
    if (!ReadLegacyTimeLine(aIn, aMinor, aFrame, aNode))
        return false;

    if (aIn.pos() > blockEnd)
        return false;
    if (!aIn.seek(static_cast<std::size_t>(blockEnd)))
        return false;
    if (!aIn.seek(static_cast<std::size_t>(nodeEnd)))
        return false;

    for (std::int32_t i = 0; i < childCount; ++i) {
        ObjectNodeInfo child;
        if (!ReadObjectNode(aIn, aMinor, aFrame, aLimit, aDepth + 1, aNodeCount, child))
            return false;
        aNode.children.push_back(std::move(child));
    }
    return aIn.pos() <= aLimit;
}

void SetNodeParents(ObjectNodeInfo& aNode, const ObjectNodeInfo* aParent) {
    aNode.parent = aParent;
    for (ObjectNodeInfo& child : aNode.children)
        SetNodeParents(child, &aNode);
}

bool ParseLegacyObjectTree(Reader& aIn, int aMinor, int aFrame, ParsedProject& aProject) {
    // 0.23 moved Move/Opacity/etc. to channel tracks. The remaining projects
    // that need this path (and the reported samples) are older; a newer file
    // falls back to the resource composite with blend modes.
    if (aMinor >= 23)
        return false;
    if (!IsSignature(aIn, "ObjTree_", 8) || !aIn.skip(8))
        return false;

    std::uint64_t length = 0;
    if (!aIn.u64(length))
        return false;
    const std::uint64_t end = aIn.pos() + length;
    if (end < aIn.pos() || end > aIn.size())
        return false;

    std::int32_t topCount = 0;
    if (!aIn.i32(topCount) || topCount < 0 || topCount > 1)
        return false;

    if (topCount == 1) {
        auto root = std::make_unique<ObjectNodeInfo>();
        int nodeCount = 0;
        if (!ReadObjectNode(aIn, aMinor, aFrame, end, 0, nodeCount, *root))
            return false;
        SetNodeParents(*root, nullptr);
        aProject.objectRoot = std::move(root);
    }
    return aIn.pos() <= end;
}

bool ParseProject(const std::uint8_t* aData, std::size_t aSize, ParsedProject& aProject) {
    Reader in(aData, aSize);
    char signature[6] = {0};
    if (!in.fixedString(signature, 6) || std::memcmp(signature, "ANIMFX", 6) != 0)
        return false;

    std::uint8_t endian[2] = {0, 0};
    if (!in.fixedString(reinterpret_cast<char*>(endian), 2) || endian[0] != 0xff || endian[1] != 0x00)
        return false;

    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    if (!in.u32(major) || !in.u32(minor))
        return false;
    if (major != 0 || minor < 4)
        return false;
    if (!in.skip(16))
        return false;

    // Global block: 4-byte signature, 4-byte payload length, then the canvas
    // size, frame range, fps and loop flag.
    if (!IsSignature(in, "GLBL", 4) || !in.skip(4))
        return false;
    std::uint32_t globalLength = 0;
    if (!in.u32(globalLength) || globalLength < 21 || globalLength > 1024u * 1024u)
        return false;
    const std::size_t globalStart = in.pos();
    if (globalStart + globalLength > in.size())
        return false;

    std::uint32_t canvasWidth = 0;
    std::uint32_t canvasHeight = 0;
    std::uint32_t ignored = 0;
    std::uint8_t loop = 0;
    std::uint32_t startFrame = 0;
    if (!in.u32(canvasWidth) || !in.u32(canvasHeight) || !in.u32(ignored) || !in.u32(ignored) ||
        !in.u8(loop))
        return false;
    if (minor >= 11 && !in.u32(startFrame)) // first frame of the project range
        return false;
    aProject.startFrame = static_cast<int>(startFrame);
    if (!in.seek(globalStart + globalLength))
        return false;

    // 0.26 inserts the audio track block before the resources. Older files do
    // not have it. Its length field is 32-bit (unlike beginBlock's 64-bit).
    if (IsSignature(in, "AUDI", 4)) {
        if (!in.skip(4))
            return false;
        std::uint32_t audioLength = 0;
        if (!in.u32(audioLength) || audioLength > kMaxAudioBlock || audioLength > in.remaining())
            return false;
        if (!in.skip(audioLength))
            return false;
    }

    if (!IsSignature(in, "Resource", 8) || !in.skip(8))
        return false;
    std::uint64_t resourceLength = 0;
    if (!in.u64(resourceLength))
        return false;
    const std::uint64_t resourceStart = in.pos();
    const std::uint64_t resourceEnd = resourceStart + resourceLength;
    if (resourceEnd > in.size() || resourceEnd < resourceStart)
        return false;

    std::int32_t treeCount = 0;
    if (!in.i32(treeCount) || treeCount < 0 || treeCount > 4096)
        return false;

    std::unordered_set<std::uint32_t> seenRefs;
    int nodeCount = 0;
    for (std::int32_t tree = 0; tree < treeCount; ++tree) {
        std::string filePath;
        if (!in.string(filePath))
            return false;
        if (!ParseNode(in, resourceEnd, 0, nodeCount, seenRefs, aProject.layers))
            return false;
    }
    if (in.pos() > resourceEnd)
        return false;

    // The object tree follows the resource block. A failure here is not fatal:
    // an unknown/future layout still gets the resource composite.
    if (minor < 23 && in.seek(static_cast<std::size_t>(resourceEnd)))
        ParseLegacyObjectTree(in, static_cast<int>(minor), aProject.startFrame, aProject);

    aProject.canvasWidth = canvasWidth;
    aProject.canvasHeight = canvasHeight;

    // A corrupt or empty canvas size still gets a usable aspect ratio from the
    // artwork's own bounds.
    if (aProject.canvasWidth <= 0 || aProject.canvasHeight <= 0) {
        std::int64_t minX = std::numeric_limits<std::int64_t>::max();
        std::int64_t minY = std::numeric_limits<std::int64_t>::max();
        std::int64_t maxX = std::numeric_limits<std::int64_t>::min();
        std::int64_t maxY = std::numeric_limits<std::int64_t>::min();
        for (const Layer& layer : aProject.layers) {
            minX = std::min(minX, std::int64_t(layer.x));
            minY = std::min(minY, std::int64_t(layer.y));
            maxX = std::max(maxX, std::int64_t(layer.x) + layer.image.width);
            maxY = std::max(maxY, std::int64_t(layer.y) + layer.image.height);
        }
        if (maxX > minX && maxY > minY) {
            aProject.canvasWidth = maxX - minX;
            aProject.canvasHeight = maxY - minY;
        }
    }
    if (aProject.canvasWidth <= 0 || aProject.canvasHeight <= 0) {
        aProject.canvasWidth = 1;
        aProject.canvasHeight = 1;
    }

    constexpr std::int64_t kMaxCanvasSide = 1000000;
    aProject.canvasWidth = std::min(aProject.canvasWidth, kMaxCanvasSide);
    aProject.canvasHeight = std::min(aProject.canvasHeight, kMaxCanvasSide);
    return true;
}

struct MeshGeometry {
    std::vector<Vec2> screen;
    std::vector<Vec2> source;
    std::vector<std::uint32_t> indices;
};

// Rasterises a bone-deformed layer. Each triangle carries three screen-space
// vertices and the matching image-space texcoords; the per-pixel blend, HSV and
// clipping math mirrors CompositeLayer so skinned layers keep their look.
void CompositeMeshLayer(
    const std::vector<std::uint8_t>& aRgba,
    const ImageSpan& aImage,
    const MeshGeometry& aMesh,
    float aOpacity,
    const std::array<char, 4>& aBlendMode,
    const std::vector<HsvFilter>& aHsvFilters,
    const std::vector<std::uint8_t>* aMaskRgba,
    const ImageSpan* aMaskImage,
    const Affine* aMaskTransform,
    float aMaskOffsetX,
    float aMaskOffsetY,
    float aMaskOpacity,
    const std::vector<std::uint8_t>* aScreenMask,
    int aOutWidth,
    int aOutHeight,
    std::vector<std::uint8_t>& aCanvas
) {
    if (aMesh.indices.size() < 3 || aMesh.indices.size() % 3 != 0 ||
        aMesh.screen.size() != aMesh.source.size() || aImage.width == 0 || aImage.height == 0)
        return;

    Affine maskInverse;
    if (aMaskRgba && aMaskTransform && !Invert(*aMaskTransform, maskInverse))
        return;

    if (!std::isfinite(aOpacity))
        return;
    const BlendId blend = BlendFromQuad(aBlendMode);
    const float layerOpacity = std::clamp(aOpacity, 0.0f, 1.0f);
    if (layerOpacity <= 0.0f)
        return;
    const int width = static_cast<int>(aImage.width);
    const int height = static_cast<int>(aImage.height);

    const auto edge = [](const Vec2& a, const Vec2& b, double x, double y) {
        return (double(b.x) - a.x) * (y - a.y) - (double(b.y) - a.y) * (x - a.x);
    };

    const auto shade = [&](int tx, int ty, double fx, double fy) {
        if (!(fx >= -0.5 && fx <= width - 0.5 && fy >= -0.5 && fy <= height - 0.5))
            return;

        const int x0 = static_cast<int>(std::floor(fx));
        const int y0 = static_cast<int>(std::floor(fy));
        const double wx = fx - x0;
        const double wy = fy - y0;
        const int x0c = std::clamp(x0, 0, width - 1);
        const int x1c = std::clamp(x0 + 1, 0, width - 1);
        const int y0c = std::clamp(y0, 0, height - 1);
        const int y1c = std::clamp(y0 + 1, 0, height - 1);
        const std::uint8_t* p00 = aRgba.data() + (static_cast<std::size_t>(y0c) * width + x0c) * 4u;
        const std::uint8_t* p10 = aRgba.data() + (static_cast<std::size_t>(y0c) * width + x1c) * 4u;
        const std::uint8_t* p01 = aRgba.data() + (static_cast<std::size_t>(y1c) * width + x0c) * 4u;
        const std::uint8_t* p11 = aRgba.data() + (static_cast<std::size_t>(y1c) * width + x1c) * 4u;

        double alpha = 0.0;
        double red = 0.0;
        double green = 0.0;
        double blue = 0.0;
        const auto tap = [&](const std::uint8_t* p, double weight) {
            if (weight <= 0.0 || p[3] == 0)
                return;
            const double a = double(p[3]) / 255.0;
            alpha += weight * a;
            red += weight * double(p[0]) / 255.0 * a;
            green += weight * double(p[1]) / 255.0 * a;
            blue += weight * double(p[2]) / 255.0 * a;
        };
        tap(p00, (1.0 - wx) * (1.0 - wy));
        tap(p10, wx * (1.0 - wy));
        tap(p01, (1.0 - wx) * wy);
        tap(p11, wx * wy);
        if (alpha <= 0.0)
            return;

        float sourceAlpha = float(alpha) * layerOpacity;
        if (sourceAlpha <= 0.0f)
            return;
        if (aMaskRgba && aMaskImage && aMaskImage->present) {
            const int mw = static_cast<int>(aMaskImage->width);
            const int mh = static_cast<int>(aMaskImage->height);
            const double maskWorldX = aMaskTransform
                ? maskInverse.m00 * (tx + 0.5) + maskInverse.m01 * (ty + 0.5) + maskInverse.m02
                : (tx + 0.5);
            const double maskWorldY = aMaskTransform
                ? maskInverse.m10 * (tx + 0.5) + maskInverse.m11 * (ty + 0.5) + maskInverse.m12
                : (ty + 0.5);
            const double mfx = maskWorldX - aMaskOffsetX - 0.5;
            const double mfy = maskWorldY - aMaskOffsetY - 0.5;
            if (!(mfx >= -0.5 && mfx <= mw - 0.5 && mfy >= -0.5 && mfy <= mh - 0.5))
                return;
            const int mx = static_cast<int>(std::floor(mfx));
            const int my = static_cast<int>(std::floor(mfy));
            const double maskWX = mfx - mx;
            const double maskWY = mfy - my;
            const int mx0 = std::clamp(mx, 0, mw - 1);
            const int mx1 = std::clamp(mx + 1, 0, mw - 1);
            const int my0 = std::clamp(my, 0, mh - 1);
            const int my1 = std::clamp(my + 1, 0, mh - 1);
            const auto maskAt = [&](int x, int y) {
                return double((*aMaskRgba)[(static_cast<std::size_t>(y) * mw + x) * 4u + 3]) / 255.0;
            };
            const double maskAlpha = (1.0 - maskWX) * (1.0 - maskWY) * maskAt(mx0, my0) +
                maskWX * (1.0 - maskWY) * maskAt(mx1, my0) +
                (1.0 - maskWX) * maskWY * maskAt(mx0, my1) + maskWX * maskWY * maskAt(mx1, my1);
            sourceAlpha *= float(maskAlpha) * std::clamp(aMaskOpacity, 0.0f, 1.0f);
            if (sourceAlpha <= 0.0f)
                return;
        }
        if (aScreenMask) {
            const std::size_t si = (static_cast<std::size_t>(ty) * aOutWidth + tx) * 4u;
            const float coverage = si + 3u < aScreenMask->size()
                ? float((*aScreenMask)[si + 3u]) / 255.0f : 0.0f;
            sourceAlpha *= coverage;
            if (sourceAlpha <= 0.0f)
                return;
        }

        const float invAlpha = 1.0f / float(alpha);
        float source[3] = {float(red) * invAlpha, float(green) * invAlpha, float(blue) * invAlpha};
        for (const HsvFilter& filter : aHsvFilters)
            ApplyHsvFilter(filter, source);

        const std::size_t di = (static_cast<std::size_t>(ty) * aOutWidth + tx) * 4u;
        const float dstAlpha = float(aCanvas[di + 3]) / 255.0f;
        const float dstB = float(aCanvas[di + 0]) / 255.0f;
        const float dstG = float(aCanvas[di + 1]) / 255.0f;
        const float dstR = float(aCanvas[di + 2]) / 255.0f;
        const float backdropStraight[3] = {
            dstAlpha > 0.0f ? dstR / dstAlpha : 0.0f,
            dstAlpha > 0.0f ? dstG / dstAlpha : 0.0f,
            dstAlpha > 0.0f ? dstB / dstAlpha : 0.0f
        };
        const bool nonSeparable = blend == BlendId::Hue || blend == BlendId::Saturation ||
            blend == BlendId::Color || blend == BlendId::Luminosity ||
            blend == BlendId::DarkerColor || blend == BlendId::LighterColor;
        const float backdropPremul[3] = {dstR, dstG, dstB};
        const float* blendBackdrop = nonSeparable ? backdropStraight : backdropPremul;
        const float blendSource[3] = {
            source[0] * (blend == BlendId::Normal ? 1.0f : layerOpacity),
            source[1] * (blend == BlendId::Normal ? 1.0f : layerOpacity),
            source[2] * (blend == BlendId::Normal ? 1.0f : layerOpacity)
        };
        float blended[3] = {blendSource[0], blendSource[1], blendSource[2]};
        BlendRgb(blend, blendBackdrop, blendSource, blended);

        const float invSource = 1.0f - sourceAlpha;
        const float outR = sourceAlpha * ((1.0f - dstAlpha) * source[0] + dstAlpha * blended[0]) +
            invSource * dstR;
        const float outG = sourceAlpha * ((1.0f - dstAlpha) * source[1] + dstAlpha * blended[1]) +
            invSource * dstG;
        const float outB = sourceAlpha * ((1.0f - dstAlpha) * source[2] + dstAlpha * blended[2]) +
            invSource * dstB;
        const float outA = sourceAlpha + dstAlpha * invSource;
        aCanvas[di + 0] = static_cast<std::uint8_t>(std::clamp(int(outB * 255.0f + 0.5f), 0, 255));
        aCanvas[di + 1] = static_cast<std::uint8_t>(std::clamp(int(outG * 255.0f + 0.5f), 0, 255));
        aCanvas[di + 2] = static_cast<std::uint8_t>(std::clamp(int(outR * 255.0f + 0.5f), 0, 255));
        aCanvas[di + 3] = static_cast<std::uint8_t>(std::clamp(int(outA * 255.0f + 0.5f), 0, 255));
    };

    for (std::size_t i = 0; i + 2 < aMesh.indices.size(); i += 3) {
        const std::uint32_t i0 = aMesh.indices[i];
        const std::uint32_t i1 = aMesh.indices[i + 1];
        const std::uint32_t i2 = aMesh.indices[i + 2];
        if (i0 >= aMesh.screen.size() || i1 >= aMesh.screen.size() || i2 >= aMesh.screen.size())
            continue;
        const Vec2& v0 = aMesh.screen[i0];
        const Vec2& v1 = aMesh.screen[i1];
        const Vec2& v2 = aMesh.screen[i2];
        const double area = edge(v0, v1, v2.x, v2.y);
        if (!std::isfinite(area) || std::abs(area) < 1e-9)
            continue;
        const double minX = std::min({double(v0.x), double(v1.x), double(v2.x)});
        const double maxX = std::max({double(v0.x), double(v1.x), double(v2.x)});
        const double minY = std::min({double(v0.y), double(v1.y), double(v2.y)});
        const double maxY = std::max({double(v0.y), double(v1.y), double(v2.y)});
        const int tx0 = std::max(0, static_cast<int>(std::floor(minX - 1.0)));
        const int tx1 = std::min(aOutWidth, static_cast<int>(std::ceil(maxX + 1.0)));
        const int ty0 = std::max(0, static_cast<int>(std::floor(minY - 1.0)));
        const int ty1 = std::min(aOutHeight, static_cast<int>(std::ceil(maxY + 1.0)));
        for (int ty = ty0; ty < ty1; ++ty) {
            for (int tx = tx0; tx < tx1; ++tx) {
                const double px = tx + 0.5;
                const double py = ty + 0.5;
                const double w0 = edge(v1, v2, px, py) / area;
                const double w1 = edge(v2, v0, px, py) / area;
                const double w2 = 1.0 - w0 - w1;
                constexpr double kEpsilon = 1e-7;
                if (w0 < -kEpsilon || w1 < -kEpsilon || w2 < -kEpsilon)
                    continue;
                const Vec2& s0 = aMesh.source[i0];
                const Vec2& s1 = aMesh.source[i1];
                const Vec2& s2 = aMesh.source[i2];
                const double fx = w0 * s0.x + w1 * s1.x + w2 * s2.x;
                const double fy = w0 * s0.y + w1 * s1.y + w2 * s2.y;
                shade(tx, ty, fx, fy);
            }
        }
    }
}

} // namespace

bool RenderThumbnail(
    const std::uint8_t* aData,
    std::size_t aSize,
    int aMaxSize,
    std::vector<std::uint8_t>& aBgra,
    int& aOutWidth,
    int& aOutHeight
) noexcept {
    aBgra.clear();
    aOutWidth = 0;
    aOutHeight = 0;
    if (!aData || aSize == 0 || aSize > kMaxFileBytes || aMaxSize <= 0)
        return false;

    try {
        ParsedProject project;
        if (!ParseProject(aData, aSize, project))
            return false;
        const int target = std::clamp(aMaxSize, 1, kMaxThumbnailSide);
        const std::int64_t longest = std::max(project.canvasWidth, project.canvasHeight);
        const double scale = double(target) / double(longest);

        const int outWidth = std::max(1, static_cast<int>(std::llround(double(project.canvasWidth) * scale)));
        const int outHeight = std::max(1, static_cast<int>(std::llround(double(project.canvasHeight) * scale)));
        if (outWidth <= 0 || outHeight <= 0 || outWidth > kMaxThumbnailSide || outHeight > kMaxThumbnailSide)
            return false;

        std::vector<std::uint8_t> canvas(static_cast<std::size_t>(outWidth) * outHeight * 4u, 0);
        std::vector<std::uint8_t> rgba;

        struct DrawItem {
            const ObjectNodeInfo* node = nullptr;
            const ObjectNodeInfo* clipper = nullptr;
            const Layer* layer = nullptr;
            Affine transform;
            float opacity = 1.0f;
            float depth = 0.0f;
            std::array<char, 4> blend = {'n', 'o', 'r', 'm'};
            std::vector<HsvFilter> hsvFilters;
            MeshGeometry mesh;
            bool skinned = false;
        };
        std::vector<DrawItem> drawOrder;
        drawOrder.reserve(project.layers.size());

        if (project.objectRoot) {
            std::unordered_map<std::int32_t, const Layer*> layersById;
            for (const Layer& layer : project.layers)
                layersById.emplace(layer.id, &layer);
            std::unordered_map<std::int32_t, Affine> worldById;

            std::function<void(
                const ObjectNodeInfo&, bool, const Affine&, float, float,
                const std::vector<HsvFilter>&, const ObjectNodeInfo*
            )> collect;
            collect = [&](const ObjectNodeInfo& node, bool push, const Affine& parentTransform,
                          float parentOpacity, float parentDepth,
                          const std::vector<HsvFilter>& parentFilters,
                          const ObjectNodeInfo* inheritedClipper) {
                if (!node.visible)
                    return;
                const float opacity = parentOpacity * node.opacity;
                if (!std::isfinite(opacity) || opacity <= 0.0f)
                    return;
                const Affine world = Multiply(parentTransform, NodeLocalTransform(node));
                if (node.id != 0)
                    worldById[node.id] = world;
                const float depth = parentDepth + node.depth;
                if (!std::isfinite(depth))
                    return;
                std::vector<HsvFilter> filters = parentFilters;
                if (node.hsv.active)
                    filters.insert(filters.begin(), node.hsv);
                if (node.hasImage) {
                    const auto found = layersById.find(node.imageRef);
                    if (found != layersById.end()) {
                        DrawItem item;
                        item.node = &node;
                        item.clipper = inheritedClipper;
                        item.layer = found->second;
                        // MeshTransformer maps content-local vertices through the
                        // serialized GridMesh origin and then the node's world SRT.
                        // The PSD resource rectangle is only the fallback layout.
                        item.transform = Multiply(
                            Scaling(scale, scale),
                            Multiply(world, Translation(node.meshOffset.x, node.meshOffset.y))
                        );
                        item.opacity = opacity;
                        item.depth = depth;
                        item.blend = node.blend;
                        item.hsvFilters = filters;
                        if (push)
                            drawOrder.push_back(std::move(item));
                        else if (inheritedClipper)
                            drawOrder.push_back(std::move(item));
                    }
                }

                // AnimeEffects walks main render units in reverse child order.
                // A clipped sibling run belongs to the next visible base node.
                for (auto it = node.children.rbegin(); it != node.children.rend(); ++it) {
                    const ObjectNodeInfo& child = *it;
                    const ObjectNodeInfo* clipper = inheritedClipper;
                    if (child.clipped) {
                        clipper = nullptr;
                        const std::size_t index = static_cast<std::size_t>(
                            node.children.size() - 1 - (it - node.children.rbegin())
                        );
                        for (std::size_t j = index + 1; j < node.children.size(); ++j) {
                            const ObjectNodeInfo& candidate = node.children[j];
                            if (!candidate.clipped) {
                                if (candidate.visible && candidate.hasImage)
                                    clipper = &candidate;
                                break;
                            }
                        }
                    }
                    collect(child, push && !child.clipped, world, opacity, depth, filters, clipper);
                }
            };
            const std::vector<HsvFilter> noFilters;
            collect(*project.objectRoot, true, Affine(), 1.0f, 0.0f, noFilters, nullptr);
            const auto byDepth = [](const DrawItem& a, const DrawItem& b) { return a.depth < b.depth; };
            std::stable_sort(drawOrder.begin(), drawOrder.end(), byDepth);

            // Attach the bone-deformed geometry. The skeleton lives on an
            // ancestor (the folder that owns the Bone/Pose tracks) and lists
            // every affected descendant in its cache array.
            const auto identity = Affine();
            for (DrawItem& item : drawOrder) {
                if (!item.node || !item.node->mesh)
                    continue;
                const ObjectNodeInfo* owner = nullptr;
                const BoneCache* cache = nullptr;
                for (const ObjectNodeInfo* p = item.node; p && !cache; p = p->parent) {
                    if (!p->bone)
                        continue;
                    for (const BoneCache& candidate : p->bone->caches) {
                        if (candidate.node == item.node->id) {
                            owner = p;
                            cache = &candidate;
                            break;
                        }
                    }
                }
                if (!owner || !cache || !owner->bone)
                    continue;
                if (cache->vertexCount <= 0 ||
                    static_cast<std::size_t>(cache->vertexCount) != item.node->mesh->positions.size() ||
                    item.node->mesh->positions.size() != item.node->mesh->texCoords.size())
                    continue;
                const std::vector<BoneDef>& rest = owner->bone->bones;
                const std::vector<BoneDef>* posed = owner->pose ? &owner->pose->bones : nullptr;
                if (posed && posed->size() < rest.size())
                    continue;

                std::vector<Affine> palette(rest.size());
                bool paletteOk = true;
                for (std::size_t i = 0; i < rest.size(); ++i) {
                    const BoneDef& r = rest[i];
                    const BoneDef& p = posed ? (*posed)[i] : r;
                    const double angle = double(p.worldAngle) - double(r.worldAngle);
                    const double c = std::cos(angle);
                    const double s = std::sin(angle);
                    // T(pose) * R(delta) * T(-rest)
                    Affine rot;
                    rot.m00 = c;
                    rot.m01 = -s;
                    rot.m10 = s;
                    rot.m11 = c;
                    palette[i] = Multiply(
                        Translation(p.world.x, p.world.y),
                        Multiply(rot, Translation(-r.world.x, -r.world.y)));
                    if (!std::isfinite(palette[i].m00) || !std::isfinite(palette[i].m11))
                        paletteOk = false;
                }
                if (!paletteOk)
                    continue;
                const Affine ownerWorld = worldById.count(owner->id) ? worldById[owner->id] : identity;
                Affine inner;
                inner.m00 = cache->m00;
                inner.m01 = cache->m01;
                inner.m02 = cache->m02;
                inner.m10 = cache->m10;
                inner.m11 = cache->m11;
                inner.m12 = cache->m12;
                const Affine bind = Multiply(inner, Translation(item.node->meshOffset.x, item.node->meshOffset.y));

                const std::vector<Vec2>& positions = item.node->mesh->positions;
                const std::vector<Vec2>& texCoords = item.node->mesh->texCoords;

                item.mesh.screen.resize(positions.size());
                item.mesh.source.resize(positions.size());
                const float offsetX = item.node->imageOffset.x - item.node->meshOffset.x;
                const float offsetY = item.node->imageOffset.y - item.node->meshOffset.y;
                for (std::size_t v = 0; v < positions.size(); ++v) {
                    Affine skin;
                    skin.m00 = 0.0;
                    skin.m11 = 0.0;
                    double total = 0.0;
                    const auto addInfluence = [&](std::int32_t index, float weight) {
                        if (weight <= 0.0f || index < 0 || static_cast<std::size_t>(index) >= palette.size())
                            return;
                        const Affine& m = palette[static_cast<std::size_t>(index)];
                        skin.m00 += m.m00 * weight;
                        skin.m01 += m.m01 * weight;
                        skin.m02 += m.m02 * weight;
                        skin.m10 += m.m10 * weight;
                        skin.m11 += m.m11 * weight;
                        skin.m12 += m.m12 * weight;
                        total += weight;
                    };
                    for (int j = 0; j < 4; ++j) {
                        const std::size_t slot = v * 4u + static_cast<std::size_t>(j);
                        addInfluence(cache->indices0[slot], cache->weights0[slot]);
                        addInfluence(cache->indices1[slot], cache->weights1[slot]);
                    }
                    if (total > 1e-6) {
                        skin.m00 /= total;
                        skin.m01 /= total;
                        skin.m02 /= total;
                        skin.m10 /= total;
                        skin.m11 /= total;
                        skin.m12 /= total;
                    } else {
                        skin = identity;
                    }
                    const Affine model = Multiply(
                        Multiply(ownerWorld, Multiply(skin, bind)),
                        Affine());
                    const Affine screenTransform = Multiply(Scaling(scale, scale), model);
                    const Vec2& p = positions[v];
                    item.mesh.screen[v] = {
                        float(screenTransform.m00 * p.x + screenTransform.m01 * p.y + screenTransform.m02),
                        float(screenTransform.m10 * p.x + screenTransform.m11 * p.y + screenTransform.m12)
                    };
                    const Vec2& uv = texCoords[v];
                    item.mesh.source[v] = {uv.x - offsetX, uv.y - offsetY};
                }
                item.mesh.indices = item.node->mesh->indices;
                item.skinned = true;
            }
        } else {
            // Without an object tree (>= 0.23, or a malformed one), the
            // resource tree is only a reference sheet. Draw every layer Normal
            // rather than applying PSD blend modes to layers a project hides.
            for (auto it = project.layers.rbegin(); it != project.layers.rend(); ++it) {
                DrawItem item;
                item.layer = &*it;
                drawOrder.push_back(std::move(item));
            }
        }

        const auto drawItem = [&](const DrawItem& item, const DrawItem* mask,
                                  const std::vector<std::uint8_t>* maskRgba,
                                  std::vector<std::uint8_t>& target,
                                  const std::vector<std::uint8_t>* screenMask) {
            const float opacity = item.opacity;
            if (opacity <= 0.0f)
                return;
            if (!DecodeLayer(aData, aSize, *item.layer, rgba))
                return;
            static const std::vector<HsvFilter> noFilters;
            if (item.skinned && !item.mesh.indices.empty()) {
                CompositeMeshLayer(
                    rgba, item.layer->image, item.mesh, opacity, item.blend,
                    item.node ? item.hsvFilters : noFilters,
                    maskRgba, mask ? &mask->layer->image : nullptr,
                    mask && mask->node ? &mask->transform : nullptr,
                    mask && mask->node ? mask->node->imageOffset.x - mask->node->meshOffset.x : 0.0f,
                    mask && mask->node ? mask->node->imageOffset.y - mask->node->meshOffset.y : 0.0f,
                    mask ? mask->opacity : 1.0f,
                    screenMask,
                    outWidth, outHeight, target
                );
                return;
            }
            CompositeLayer(
                rgba, item.layer->image, item.node ? 0 : item.layer->x,
                item.node ? 0 : item.layer->y, scale, opacity, item.blend,
                item.node ? item.hsvFilters : noFilters,
                maskRgba, mask ? &mask->layer->image : nullptr,
                mask && mask->node ? 0 : (mask ? mask->layer->x : 0),
                mask && mask->node ? 0 : (mask ? mask->layer->y : 0),
                item.node ? &item.transform : nullptr,
                // LayerDrawing samples texcoord + (mesh origin - image origin).
                item.node ? item.node->imageOffset.x - item.node->meshOffset.x : 0.0f,
                item.node ? item.node->imageOffset.y - item.node->meshOffset.y : 0.0f,
                mask && mask->node ? &mask->transform : nullptr,
                mask && mask->node ? mask->node->imageOffset.x - mask->node->meshOffset.x : 0.0f,
                mask && mask->node ? mask->node->imageOffset.y - mask->node->meshOffset.y : 0.0f,
                mask ? mask->opacity : 1.0f,
                screenMask,
                outWidth, outHeight, target
            );
        };

        // Split clipped layers from the main paint order. A clipper owns the
        // clipped run immediately before it in its sibling list; it is the base
        // layer, and its clippees paint over it through the clipper's alpha.
        std::unordered_map<const ObjectNodeInfo*, std::vector<const DrawItem*>> clippees;
        std::vector<const DrawItem*> mainOrder;
        mainOrder.reserve(drawOrder.size());
        for (const DrawItem& item : drawOrder) {
            if (item.clipper)
                clippees[item.clipper].push_back(&item);
            else
                mainOrder.push_back(&item);
        }
        for (auto& entry : clippees) {
            std::stable_sort(entry.second.begin(), entry.second.end(),
                             [](const DrawItem* a, const DrawItem* b) { return a->depth < b->depth; });
        }

        for (const DrawItem* item : mainOrder) {
            drawItem(*item, nullptr, nullptr, canvas, nullptr);
            const auto owned = clippees.find(item->node);
            if (item->node && owned != clippees.end()) {
                // The clipper and its clippees share a skeleton, but not a mesh,
                // so clip in screen space: render the clipper's coverage once and
                // let every clippee sample it at its own deformed position.
                std::vector<std::uint8_t> clipCanvas(
                    static_cast<std::size_t>(outWidth) * outHeight * 4u, 0);
                drawItem(*item, nullptr, nullptr, clipCanvas, nullptr);
                for (const DrawItem* clippee : owned->second)
                    drawItem(*clippee, nullptr, nullptr, canvas, &clipCanvas);
            }
        }

        // Keep the canvas alpha: a project without a background layer is
        // transparent in AnimeEffects, and the shell composites the thumbnail
        // over its own surface. The canvas is already premultiplied BGRA, which
        // is the form the shell expects for WTSAT_ARGB.
        aBgra = canvas;

        aOutWidth = outWidth;
        aOutHeight = outHeight;
        return true;
    } catch (...) {
        aBgra.clear();
        aOutWidth = 0;
        aOutHeight = 0;
        return false;
    }
}

bool ReadFileBytes(const wchar_t* aPath, std::vector<std::uint8_t>& aOut) noexcept {
    aOut.clear();
    if (!aPath || !*aPath)
        return false;

    HANDLE file = CreateFileW(
        aPath,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
    if (file == INVALID_HANDLE_VALUE)
        return false;

    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || std::uint64_t(size.QuadPart) > kMaxFileBytes) {
        CloseHandle(file);
        return false;
    }

    try {
        aOut.resize(static_cast<std::size_t>(size.QuadPart));
    } catch (...) {
        CloseHandle(file);
        return false;
    }

    std::size_t offset = 0;
    while (offset < aOut.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(aOut.size() - offset, 1u << 20));
        DWORD read = 0;
        if (!ReadFile(file, aOut.data() + offset, chunk, &read, nullptr) || read == 0) {
            CloseHandle(file);
            aOut.clear();
            return false;
        }
        offset += read;
    }
    CloseHandle(file);
    return true;
}

} // namespace anie
