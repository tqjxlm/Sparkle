#pragma once

#include "core/math/Utilities.h"
#include "io/ImageTypes.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace sparkle
{
struct Path;

class Image2D
{
public:
    Image2D() = default;

    Image2D(unsigned width, unsigned height, PixelFormat format)
        : pixel_format_(format), width_(width), height_(height), size_vector_{(width_ - 1), (height_ - 1)}
    {
        channel_count_ = GetFormatChannelCount(pixel_format_);
        pixels_.resize(width * height * GetPixelSize(format));
    }

    Image2D(unsigned width, unsigned height, PixelFormat format, const std::vector<uint8_t> &pixels)
        : Image2D(width, height, format)
    {
        pixels_.resize(width * height * GetPixelSize(format));
        memcpy(pixels_.data(), pixels.data(), pixels.size());
    }

    // block-compressed image owning a full mip chain (mip-major, tightly packed blocks).
    // per-pixel access decodes lazily through EnsureDecoded
    Image2D(unsigned width, unsigned height, PixelFormat format, unsigned mip_count, std::vector<uint8_t> payload,
            std::string name)
        : pixel_format_(format), width_(width), height_(height), mip_count_(mip_count),
          size_vector_{(width_ - 1), (height_ - 1)}, pixels_(std::move(payload)),
          decode_cache_(std::make_shared<DecodeCache>()), name_(std::move(name))
    {
        ASSERT(IsCompressedFormat(format));
        channel_count_ = GetFormatChannelCount(format);
    }

    // Creates an R8G8B8A8Srgb image from raw pixel data in the given source format.
    // Handles BGRA swizzle and linear-to-sRGB conversion for HDR formats.
    static Image2D CreateFromRawPixels(const uint8_t *data, unsigned width, unsigned height, PixelFormat source_format);

    // decodes 8-bit images to R8G8B8A8Unorm and HDR images to RGBAFloat16.
    // the string overload searches the packed folder, then the generated folder.
    bool LoadFromFile(const std::string &file_path);
    bool LoadFromFile(const Path &file_path);
    // decodes an encoded image file's content. file_path names it, as for LoadFromFile.
    bool LoadFromMemory(std::span<const char> data, const std::string &file_path);

    bool CopyFrom(const Image2D &other);

    [[nodiscard]] std::string GetName() const
    {
        return name_;
    }

    void SetName(std::string name)
    {
        name_ = std::move(name);
    }

    [[nodiscard]] unsigned GetMipCount() const
    {
        return mip_count_;
    }

    [[nodiscard]] unsigned GetWidth() const
    {
        return width_;
    }

    [[nodiscard]] unsigned GetHeight() const
    {
        return height_;
    }

    [[nodiscard]] const uint8_t *GetRawData() const
    {
        return pixels_.data();
    }

    [[nodiscard]] size_t GetStorageSize() const
    {
        return pixels_.size();
    }

    [[nodiscard]] PixelFormat GetFormat() const
    {
        return pixel_format_;
    }

    [[nodiscard]] unsigned GetRowByteSize() const
    {
        return GetImageRowByteSize(pixel_format_, width_);
    }

    [[nodiscard]] bool IsValid() const
    {
        return !pixels_.empty() && pixels_.size() == GetExpectedStorageSize() && pixel_format_ != PixelFormat::Count;
    }

    [[nodiscard]] bool WriteToFile(const Path &file_path) const;

    // the image as a .hdr file for HDR formats, a .png file otherwise. empty on failure.
    [[nodiscard]] std::vector<char> Encode() const;

    // content identity over pixels, dimensions and format
    [[nodiscard]] uint32_t GetContentHash() const;

    // decoded view of a block-compressed image, built once on first use
    [[nodiscard]] const Image2D &EnsureDecoded() const;

    [[nodiscard]] Vector3 Sample(const Vector2 &uv) const
    {
        if (IsCompressedFormat(pixel_format_))
        {
            return EnsureDecoded().Sample(uv);
        }

        // a simple bilinear interpolation with uv wrapping
        using utilities::Lerp;
        using utilities::WrapMod;

        const Vector2 pixel_position = uv.cwiseProduct(size_vector_);
        int u_pixel;
        int v_pixel;
        float u_cell;
        float v_cell;
        utilities::Decompose(pixel_position.x(), u_pixel, u_cell);
        utilities::Decompose(pixel_position.y(), v_pixel, v_cell);

        const auto &sample_00 = AccessPixel(WrapMod(u_pixel, width_), WrapMod(v_pixel, height_));
        const auto &sample_10 = AccessPixel(WrapMod(u_pixel + 1, width_), WrapMod(v_pixel, height_));
        const auto &sample_01 = AccessPixel(WrapMod(u_pixel, width_), WrapMod(v_pixel + 1, height_));
        const auto &sample_11 = AccessPixel(WrapMod(u_pixel + 1, width_), WrapMod(v_pixel + 1, height_));

        // lerp u direction
        const auto &lerp_0 = Lerp(sample_00, sample_10, u_cell);
        const auto &lerp_1 = Lerp(sample_01, sample_11, u_cell);

        // lerp v direction
        auto sampled = Lerp(lerp_0, lerp_1, v_cell);

        Vector3 sampled_rgb = sampled.head<3>();

        // pseudo srgb decode
        if (IsSRGBFormat(pixel_format_))
        {
            return utilities::SRGBtoLinear(sampled_rgb);
        }

        return sampled_rgb;
    }

    void SetPixel(unsigned x, unsigned y, const Vector3 &value)
    {
        const bool convert_srgb = IsSRGBFormat(pixel_format_);
        const bool swizzle_b_g = IsSwizzeldFormat(pixel_format_);

        const auto &color = utilities::ConcatVector(convert_srgb ? utilities::LinearToSrgb(value) : value, 1.f);

        switch (pixel_format_)
        {
        case PixelFormat::R8G8B8A8Srgb:
        case PixelFormat::R8G8B8A8Unorm:
        case PixelFormat::B8G8R8A8Srgb:
        case PixelFormat::B8G8R8A8Unorm: {
            auto color_int = utilities::VecToColor(color);
            SetPixel<Color4>(x, y, swizzle_b_g ? utilities::Rgba2Bgra(color_int) : color_int);
            break;
        }
        case PixelFormat::RGBAFloat: {
            SetPixel<Vector4>(x, y, swizzle_b_g ? utilities::Rgba2Bgra(color) : color);
            break;
        }
        case PixelFormat::RGBAFloat16: {
            Vector4h color_half = (swizzle_b_g ? utilities::Rgba2Bgra(color) : color).cast<Half>();
            SetPixel<Vector4h>(x, y, color_half);
            break;
        }
        default:
            UnImplemented(pixel_format_);
            break;
        }
    }

    [[nodiscard]] Vector4 AccessPixel(unsigned x, unsigned y) const
    {
        if (IsCompressedFormat(pixel_format_))
        {
            return EnsureDecoded().AccessPixel(x, y);
        }

        switch (pixel_format_)
        {
        case PixelFormat::R8G8B8A8Srgb:
        case PixelFormat::R8G8B8A8Unorm:
        case PixelFormat::B8G8R8A8Srgb:
        case PixelFormat::B8G8R8A8Unorm:
            return utilities::ColorToVec(AccessPixel<Color4>(x, y));
        case PixelFormat::RGBAFloat:
            return AccessPixel<Vector4>(x, y);
        case PixelFormat::RGBAFloat16:
            return AccessPixel<Vector4h>(x, y).cast<float>();
        default:
            UnImplemented(pixel_format_);
        }

        return Vector4::Zero();
    }

private:
    template <typename T> void SetPixel(unsigned x, unsigned y, const T &value)
    {
        AccessPixel<T>(x, y) = value;
    }

    template <typename T> [[nodiscard]] const T &AccessPixel(unsigned x, unsigned y) const
    {
        return AccessRow<T>(y)[x];
    }

    template <typename T> T &AccessPixel(unsigned x, unsigned y)
    {
        return AccessRow<T>(y)[x];
    }

    template <typename T> [[nodiscard]] const T *AccessRow(unsigned y) const
    {
        return reinterpret_cast<const T *>(pixels_.data() + y * width_ * GetPixelSize(pixel_format_));
    }

    template <typename T> T *AccessRow(unsigned y)
    {
        return reinterpret_cast<T *>(pixels_.data() + y * width_ * GetPixelSize(pixel_format_));
    }

    [[nodiscard]] size_t GetExpectedStorageSize() const
    {
        if (IsCompressedFormat(pixel_format_))
        {
            size_t total = 0;
            for (auto mip = 0u; mip < mip_count_; mip++)
            {
                total += GetImageMipByteSize(pixel_format_, std::max(width_ >> mip, 1u), std::max(height_ >> mip, 1u));
            }
            return total;
        }
        return static_cast<size_t>(width_) * height_ * GetPixelSize(pixel_format_);
    }

    PixelFormat pixel_format_ = PixelFormat::Count;
    unsigned width_ = 0;
    unsigned height_ = 0;
    unsigned channel_count_ = 0;
    unsigned mip_count_ = 1;

    Vector2 size_vector_ = Vector2::Zero();

    std::vector<uint8_t> pixels_;

    struct DecodeCache
    {
        std::once_flag once;
        std::shared_ptr<Image2D> image;
    };

    // copies share the cache: decoding is deterministic, so a shared result is benign
    mutable std::shared_ptr<DecodeCache> decode_cache_;

    std::string name_ = "Image2D";
};

class Image2DCube
{
public:
    enum FaceId : uint8_t
    {
        PositiveX = 0,
        NegativeX = 1,
        PositiveY = 2,
        NegativeY = 3,
        PositiveZ = 4,
        NegativeZ = 5,
        Count = 6
    };

    static Vector3 TextureCoordinateToDirection(FaceId face_id, Scalar u, Scalar v)
    {
        Vector3 direction;
        switch (face_id)
        {
        case Image2DCube::FaceId::PositiveX:
            direction = Vector3(1.f, -v, -u);
            break;
        case Image2DCube::FaceId::NegativeX:
            direction = Vector3(-1.f, -v, u);
            break;
        case Image2DCube::FaceId::PositiveY:
            direction = Vector3(u, 1.f, v);
            break;
        case Image2DCube::FaceId::NegativeY:
            direction = Vector3(u, -1.f, -v);
            break;
        case Image2DCube::FaceId::PositiveZ:
            direction = Vector3(u, -v, 1.f);
            break;
        case Image2DCube::FaceId::NegativeZ:
            direction = Vector3(-u, -v, -1.f);
            break;
        default:
            ASSERT(false);
        }

        return direction.normalized();
    }

    static void DirectionToTextureCoordinate(const Vector3 &direction, Vector2 &out_uv, FaceId &out_face_id);

    Image2DCube() = default;

    Image2DCube(unsigned width, unsigned height, PixelFormat format, std::string name) : name_(std::move(name))
    {
        for (auto &face : faces_)
        {
            face = std::make_unique<Image2D>(width, height, format);
        }
    }

    Image2DCube(std::array<std::unique_ptr<Image2D>, 6> faces, std::string name)
        : faces_(std::move(faces)), name_(std::move(name))
    {
        ASSERT(faces_[0]);
        for (const auto &face : faces_)
        {
            ASSERT(face && face->GetWidth() == faces_[0]->GetWidth() && face->GetHeight() == faces_[0]->GetHeight() &&
                   face->GetFormat() == faces_[0]->GetFormat());
        }
    }

    [[nodiscard]] Image2D &GetFace(FaceId face_id) const
    {
        return *faces_[face_id];
    }

    [[nodiscard]] std::string GetName() const
    {
        return name_;
    }

    [[nodiscard]] unsigned GetWidth() const
    {
        return faces_[0]->GetWidth();
    }

    [[nodiscard]] unsigned GetHeight() const
    {
        return faces_[0]->GetHeight();
    }

    [[nodiscard]] PixelFormat GetFormat() const
    {
        return faces_[0]->GetFormat();
    }

    // content identity over all face pixels, dimensions and format. cached on first call;
    // faces must not change afterwards
    [[nodiscard]] uint32_t GetContentHash() const;

    [[nodiscard]] Vector3 Sample(const Vector3 &direction) const;

private:
    std::array<std::unique_ptr<Image2D>, 6> faces_;

    std::string name_ = "Image2DCube";

    mutable std::atomic<uint32_t> content_hash_{0};
    mutable std::atomic<bool> content_hash_valid_{false};
};
} // namespace sparkle
