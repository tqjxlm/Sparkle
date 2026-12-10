#pragma once

#include "io/Image.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sparkle
{
// cook-time block compression for material textures, plus the CPU decode the compressed
// images fall back to. a payload is self-describing: PayloadHeader followed by tightly
// packed blocks, mip-major, full chain down to 1x1
class TextureCompression
{
public:
    enum class Profile : uint8_t
    {
        Color,  // sRGB content: base color, emissive
        Data,   // linear packed data: metallic-roughness
        Normal, // tangent-space normals: tighter blocks, renormalized mips
    };

    enum class Family : uint8_t
    {
        Astc,
        Bc,
    };

    struct PayloadHeader
    {
        uint32_t format = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t mip_count = 0;
    };

    // desktop GPUs have no ASTC; Apple and Android GPUs prefer ASTC over BC. which family
    // a target carries is CookTargets' to answer, from cook_targets.json
    [[nodiscard]] static const char *GetFamilyName(Family family);

    // artifact type for a family-specific variant of a base type, e.g. skylight -> skylight_astc.
    // packaging filters a target's artifacts by this suffix
    [[nodiscard]] static std::string MakeFamilyType(std::string_view base, Family family);

    [[nodiscard]] static PixelFormat SelectFormat(Profile profile, Family family);

    // the HDR format a family carries for sky and IBL cube maps: ASTC-HDR on Apple/Android,
    // BC6H on desktop
    [[nodiscard]] static PixelFormat SelectHdrFormat(Family family);

    // encodes one RGBAFloat16 image into the target HDR format's tightly-packed single-mip
    // block bytes. target must be an HDR block-compressed format. returns empty on failure
    [[nodiscard]] static std::vector<uint8_t> EncodeHdrFace(const Image2D &source, PixelFormat target_format);

    // wraps RGBAFloat16 image bytes (RHIImage byte order) in the self-describing payload
    // container: the master form of the sky and IBL cube artifacts
    [[nodiscard]] static std::vector<char> WrapFp16Payload(const uint8_t *fp16, size_t size, unsigned width,
                                                           unsigned height, unsigned mip_count);

    // encodes an RGBAFloat16 cube map (RHIImage byte order: mip-major, 6 faces inside each mip)
    // into a self-describing payload (PayloadHeader + the same mip-major faces, compressed).
    // returns empty on failure
    [[nodiscard]] static std::vector<char> EncodeHdrCube(const uint8_t *fp16, unsigned width, unsigned height,
                                                         unsigned mip_count, PixelFormat target_format);

    // re-encodes an fp16 master cube payload into a family HDR format; bytes after the cube
    // region (e.g. the sky payload's sun stats) carry over verbatim. returns empty on failure
    [[nodiscard]] static std::vector<char> TranscodeHdrCube(const std::vector<char> &master, PixelFormat target_format);

    // inverse of EncodeHdrCube: decodes a payload back to RGBAFloat16 cube bytes in RHIImage byte
    // order, ignoring bytes after the cube region, for the software-sampling fallback and cook
    // parity checks. returns empty on failure
    [[nodiscard]] static std::vector<uint8_t> DecodeHdrCube(const std::vector<char> &payload);

    // source must be an uncompressed RGBA8 image. returns empty on failure
    [[nodiscard]] static std::vector<char> Encode(const Image2D &source, Profile profile, Family family);

    // validates the header against the payload size. returns nullptr on failure
    [[nodiscard]] static std::shared_ptr<Image2D> CreateImageFromPayload(const std::vector<char> &payload,
                                                                         const std::string &name);

    // decodes one mip of a block-compressed image into RGBA8 (or RGBAFloat16 for HDR), preserving sRGB-ness
    [[nodiscard]] static Image2D Decode(const Image2D &compressed, unsigned mip_level = 0);

    // decodes every mip of a block-compressed image into one mip-major uncompressed Image2D
    [[nodiscard]] static Image2D DecodeMipChain(const Image2D &compressed);
};
} // namespace sparkle
