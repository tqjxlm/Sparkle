#include "io/TextureCompression.h"

#include "core/Exception.h"
#include "core/Logger.h"
#include "core/task/TaskManager.h"

#include <ConvectionKernels.h>
#include <astcenc.h>
#include <bc7decomp.h>
#include <bc7enc.h>

#if SPARKLE_ISPC_TEXCOMP
#include <ispc_texcomp.h>
#endif

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>

namespace sparkle
{
namespace
{
unsigned MipDim(unsigned base, unsigned level)
{
    return std::max(base >> level, 1u);
}

unsigned FullMipCount(unsigned width, unsigned height)
{
    unsigned count = 1;
    while (width > 1 || height > 1)
    {
        width = std::max(width / 2, 1u);
        height = std::max(height / 2, 1u);
        count++;
    }
    return count;
}

using PayloadHeader = TextureCompression::PayloadHeader;

constexpr size_t PayloadHeaderSize = sizeof(PayloadHeader);

constexpr unsigned CubeFaceCount = 6;

// bytes a full mip chain occupies, counting every face of every mip
size_t MipChainByteSize(PixelFormat format, unsigned width, unsigned height, unsigned mip_count, unsigned faces = 1)
{
    size_t total = 0;
    for (auto mip = 0u; mip < mip_count; mip++)
    {
        total += faces * static_cast<size_t>(GetImageMipByteSize(format, MipDim(width, mip), MipDim(height, mip)));
    }
    return total;
}

// a payload is a PayloadHeader followed by tightly packed bytes; these two are the only
// places that know the container layout
std::vector<char> MakePayload(PixelFormat format, unsigned width, unsigned height, unsigned mip_count, size_t body_size)
{
    std::vector<char> payload(PayloadHeaderSize + body_size);
    const PayloadHeader header{
        .format = static_cast<uint32_t>(format), .width = width, .height = height, .mip_count = mip_count};
    std::memcpy(payload.data(), &header, sizeof(header));
    return payload;
}

std::optional<PayloadHeader> ReadPayloadHeader(const std::vector<char> &payload)
{
    if (payload.size() < PayloadHeaderSize)
    {
        return std::nullopt;
    }
    PayloadHeader header;
    std::memcpy(&header, payload.data(), sizeof(header));
    if (header.format >= static_cast<uint32_t>(PixelFormat::Count) || header.width == 0 || header.height == 0 ||
        header.mip_count == 0)
    {
        return std::nullopt;
    }
    return header;
}

// filtering must happen in linear space; sRGB content is linearized first
std::vector<float> ToLinearFloat(const uint8_t *rgba, unsigned width, unsigned height, bool srgb)
{
    std::vector<float> linear(static_cast<size_t>(width) * height * 4);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; i++)
    {
        Vector3 rgb{static_cast<float>(rgba[i * 4 + 0]) / 255.f, static_cast<float>(rgba[i * 4 + 1]) / 255.f,
                    static_cast<float>(rgba[i * 4 + 2]) / 255.f};
        if (srgb)
        {
            rgb = utilities::SRGBtoLinear(rgb);
        }
        linear[i * 4 + 0] = rgb.x();
        linear[i * 4 + 1] = rgb.y();
        linear[i * 4 + 2] = rgb.z();
        linear[i * 4 + 3] = static_cast<float>(rgba[i * 4 + 3]) / 255.f;
    }
    return linear;
}

std::vector<float> DownsampleBox(const std::vector<float> &source, unsigned source_width, unsigned source_height,
                                 unsigned dest_width, unsigned dest_height)
{
    std::vector<float> dest(static_cast<size_t>(dest_width) * dest_height * 4);
    // Scale source-pixel boundaries by the destination dimensions so every overlap
    // weight is integral; each destination footprint then has this constant area.
    const double footprint_area = static_cast<double>(source_width) * source_height;
    for (unsigned y = 0; y < dest_height; y++)
    {
        const uint64_t y_begin = static_cast<uint64_t>(y) * source_height;
        const uint64_t y_end = static_cast<uint64_t>(y + 1) * source_height;
        const auto source_y_begin = static_cast<unsigned>(y_begin / dest_height);
        const unsigned source_y_end =
            std::min(static_cast<unsigned>((y_end + dest_height - 1) / dest_height), source_height);
        for (unsigned x = 0; x < dest_width; x++)
        {
            const uint64_t x_begin = static_cast<uint64_t>(x) * source_width;
            const uint64_t x_end = static_cast<uint64_t>(x + 1) * source_width;
            const auto source_x_begin = static_cast<unsigned>(x_begin / dest_width);
            const unsigned source_x_end =
                std::min(static_cast<unsigned>((x_end + dest_width - 1) / dest_width), source_width);
            std::array<double, 4> sum{};

            for (unsigned source_y = source_y_begin; source_y < source_y_end; source_y++)
            {
                const uint64_t source_y_begin_scaled = static_cast<uint64_t>(source_y) * dest_height;
                const uint64_t source_y_end_scaled = static_cast<uint64_t>(source_y + 1) * dest_height;
                const uint64_t y_weight =
                    std::min(y_end, source_y_end_scaled) - std::max(y_begin, source_y_begin_scaled);
                for (unsigned source_x = source_x_begin; source_x < source_x_end; source_x++)
                {
                    const uint64_t source_x_begin_scaled = static_cast<uint64_t>(source_x) * dest_width;
                    const uint64_t source_x_end_scaled = static_cast<uint64_t>(source_x + 1) * dest_width;
                    const uint64_t x_weight =
                        std::min(x_end, source_x_end_scaled) - std::max(x_begin, source_x_begin_scaled);
                    const double weight = static_cast<double>(x_weight) * static_cast<double>(y_weight);
                    const size_t source_offset = (static_cast<size_t>(source_y) * source_width + source_x) * 4;
                    for (unsigned channel = 0; channel < 4; channel++)
                    {
                        sum[channel] += static_cast<double>(source[source_offset + channel]) * weight;
                    }
                }
            }

            const size_t dest_offset = (static_cast<size_t>(y) * dest_width + x) * 4;
            for (unsigned channel = 0; channel < 4; channel++)
            {
                dest[dest_offset + channel] = static_cast<float>(sum[channel] / footprint_area);
            }
        }
    }
    return dest;
}

void RenormalizeTexels(std::vector<float> &texels)
{
    for (size_t i = 0; i < texels.size(); i += 4)
    {
        Vector3 normal{texels[i + 0] * 2.f - 1.f, texels[i + 1] * 2.f - 1.f, texels[i + 2] * 2.f - 1.f};
        const float length = normal.norm();
        if (length > 1e-6f)
        {
            normal /= length;
        }
        texels[i + 0] = normal.x() * 0.5f + 0.5f;
        texels[i + 1] = normal.y() * 0.5f + 0.5f;
        texels[i + 2] = normal.z() * 0.5f + 0.5f;
    }
}

uint8_t UnitFloatToUint8(float value)
{
    return static_cast<uint8_t>(std::lround(std::clamp(value, 0.f, 1.f) * 255.f));
}

std::vector<uint8_t> ToRgba8(const std::vector<float> &linear, bool srgb)
{
    std::vector<uint8_t> rgba(linear.size());
    for (size_t i = 0; i < linear.size(); i += 4)
    {
        Vector3 rgb{linear[i + 0], linear[i + 1], linear[i + 2]};
        if (srgb)
        {
            rgb = utilities::LinearToSrgb(rgb.cwiseMax(0.f).cwiseMin(1.f));
        }
        rgba[i + 0] = UnitFloatToUint8(rgb.x());
        rgba[i + 1] = UnitFloatToUint8(rgb.y());
        rgba[i + 2] = UnitFloatToUint8(rgb.z());
        rgba[i + 3] = UnitFloatToUint8(linear[i + 3]);
    }
    return rgba;
}

astcenc_profile GetAstcProfile(PixelFormat format)
{
    if (format == PixelFormat::ASTC4x4HDR)
    {
        return ASTCENC_PRF_HDR;
    }
    return IsSRGBFormat(format) ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR;
}

// owns an astcenc context for one format. astcenc contexts are not shareable across threads,
// so a caller that parallelizes creates one per unit of work
class AstcContext
{
public:
    AstcContext(PixelFormat format, float quality, unsigned flags = 0)
    {
        astcenc_config config;
        const unsigned block_dim = GetBlockDim(format);
        auto status = astcenc_config_init(GetAstcProfile(format), block_dim, block_dim, 1, quality, flags, &config);
        if (status == ASTCENC_SUCCESS)
        {
            status = astcenc_context_alloc(&config, 1, &context_, nullptr);
        }
        if (status != ASTCENC_SUCCESS)
        {
            Log(Error, "astc encoder setup failed: {}", astcenc_get_error_string(status));
            context_ = nullptr;
        }
    }

    ~AstcContext()
    {
        if (context_ != nullptr)
        {
            astcenc_context_free(context_);
        }
    }

    AstcContext(const AstcContext &) = delete;
    AstcContext &operator=(const AstcContext &) = delete;
    AstcContext(AstcContext &&) = delete;
    AstcContext &operator=(AstcContext &&) = delete;

    [[nodiscard]] bool IsValid() const
    {
        return context_ != nullptr;
    }

    [[nodiscard]] astcenc_context *Get() const
    {
        return context_;
    }

private:
    astcenc_context *context_ = nullptr;
};

// radiance data, not display color: the default luma-derived channel weights would starve
// red and blue of error budget. a single refine round runs at 2.7x the default speed while
// measuring within 4% of the exhaustive search's error; BC6H_FastIndexing costs real quality
// and stays off
cvtt::Options Bc6hOptions()
{
    cvtt::Options options;
    options.refineRoundsBC6H = 1;
    options.redWeight = 1.f;
    options.greenWeight = 1.f;
    options.blueWeight = 1.f;
    return options;
}

// edge blocks clamp-repeat the border texel exactly like the ASTC path's sampling assumptions
void GatherBc6hBlock(const uint8_t *fp16, unsigned width, unsigned height, unsigned block_x, unsigned block_y,
                     cvtt::PixelBlockF16 &block)
{
    const auto *pixels = reinterpret_cast<const int16_t *>(fp16);
    for (unsigned y = 0; y < 4; y++)
    {
        const unsigned source_y = std::min(block_y * 4 + y, height - 1);
        for (unsigned x = 0; x < 4; x++)
        {
            const unsigned source_x = std::min(block_x * 4 + x, width - 1);
            std::memcpy(block.m_pixels[y * 4 + x], pixels + ((static_cast<size_t>(source_y) * width) + source_x) * 4,
                        4 * sizeof(int16_t));
        }
    }
}

#if !SPARKLE_ISPC_TEXCOMP
// CVTT processes NumParallelBlocks 4x4 blocks per call
void EncodeBc6hMipCvtt(const uint8_t *fp16, unsigned width, unsigned height, uint8_t *out)
{
    const unsigned blocks_x = (width + 3) / 4;
    const unsigned blocks_y = (height + 3) / 4;
    const auto options = Bc6hOptions();

    std::array<cvtt::PixelBlockF16, cvtt::NumParallelBlocks> blocks{};
    std::array<uint8_t, cvtt::NumParallelBlocks * 16> encoded;
    std::array<size_t, cvtt::NumParallelBlocks> block_offsets{};
    unsigned batched = 0;

    auto flush = [&]() {
        if (batched == 0)
        {
            return;
        }
        for (unsigned i = batched; i < cvtt::NumParallelBlocks; i++)
        {
            blocks[i] = blocks[batched - 1];
        }
        cvtt::Kernels::EncodeBC6HU(encoded.data(), blocks.data(), options);
        for (unsigned i = 0; i < batched; i++)
        {
            std::memcpy(out + block_offsets[i], encoded.data() + static_cast<size_t>(i) * 16, 16);
        }
        batched = 0;
    };

    for (unsigned by = 0; by < blocks_y; by++)
    {
        for (unsigned bx = 0; bx < blocks_x; bx++)
        {
            GatherBc6hBlock(fp16, width, height, bx, by, blocks[batched]);
            block_offsets[batched] = (static_cast<size_t>(by) * blocks_x + bx) * 16;
            if (++batched == cvtt::NumParallelBlocks)
            {
                flush();
            }
        }
    }
    flush();
}

// the portable encoder for frameworks built without ispc kernels
void EncodeBc6hMip(const uint8_t *fp16, unsigned width, unsigned height, uint8_t *out)
{
    EncodeBc6hMipCvtt(fp16, width, height, out);
}
#else
float Bc6hTexelToFloat(int16_t bits)
{
    return static_cast<float>(std::bit_cast<Half>(bits));
}

// absolute rgb error of one decoded block against its source texels, and the signal it carries
std::pair<double, double> Bc6hBlockError(const cvtt::PixelBlockF16 &source, const cvtt::PixelBlockF16 &decoded)
{
    double error = 0.0;
    double signal = 0.0;
    for (unsigned texel = 0; texel < 16; texel++)
    {
        for (unsigned channel = 0; channel < 3; channel++)
        {
            const float reference = Bc6hTexelToFloat(source.m_pixels[texel][channel]);
            const float restored = Bc6hTexelToFloat(decoded.m_pixels[texel][channel]);
            error += std::abs(restored - reference);
            signal += std::abs(reference);
        }
    }
    return {error, signal};
}

// ispc_texcomp encodes whole blocks out of a surface, so a mip that is not block-aligned is
// staged into a padded copy whose border repeats, the same texels the block gather clamps to.
// its endpoint search gives up ground on blocks holding a concentrated highlight — a sun disk
// against dim sky — where more search effort does not help; those few blocks re-encode through
// the exhaustive CVTT search and keep whichever decodes closer. Measured on a downsampled sky
// face, that is 2 blocks in 1024 and lands below the error of CVTT alone at a sixteenth of its
// cost; a full-resolution face refines none of them
void EncodeBc6hMip(const uint8_t *fp16, unsigned width, unsigned height, uint8_t *out)
{
    constexpr double RefineErrorThreshold = 0.05;

    const unsigned block_dim = GetBlockDim(PixelFormat::BC6HUfloat);
    const unsigned padded_width = (width + block_dim - 1) / block_dim * block_dim;
    const unsigned padded_height = (height + block_dim - 1) / block_dim * block_dim;
    const size_t texel_size = GetPixelSize(PixelFormat::RGBAFloat16);

    std::vector<uint8_t> padded;
    const uint8_t *pixels = fp16;
    if (padded_width != width || padded_height != height)
    {
        padded.resize(static_cast<size_t>(padded_width) * padded_height * texel_size);
        for (unsigned y = 0; y < padded_height; y++)
        {
            const unsigned source_y = std::min(y, height - 1);
            for (unsigned x = 0; x < padded_width; x++)
            {
                const unsigned source_x = std::min(x, width - 1);
                std::memcpy(padded.data() + ((static_cast<size_t>(y) * padded_width) + x) * texel_size,
                            fp16 + ((static_cast<size_t>(source_y) * width) + source_x) * texel_size, texel_size);
            }
        }
        pixels = padded.data();
    }

    bc6h_enc_settings settings;
    GetProfile_bc6h_slow(&settings);

    // the surface is read-only to the encoder, but the api takes a mutable pointer
    rgba_surface surface{.ptr = const_cast<uint8_t *>(pixels),
                         .width = static_cast<int32_t>(padded_width),
                         .height = static_cast<int32_t>(padded_height),
                         .stride = static_cast<int32_t>(padded_width * texel_size)};

    CompressBlocksBC6H(&surface, out, &settings);

    const unsigned blocks_x = padded_width / block_dim;
    const unsigned blocks_y = padded_height / block_dim;
    const auto options = Bc6hOptions();
    const size_t total_blocks = static_cast<size_t>(blocks_x) * blocks_y;

    // every CVTT kernel call carries NumParallelBlocks blocks whatever it is handed, and on the
    // scalar path that is that many independent passes over the block. so both halves of this
    // work in whole batches: the survey below decodes NumParallelBlocks blocks per call, and the
    // refine collects its candidates and searches them together rather than one block per call
    // against seven copies of itself. the candidates are a fraction of a percent of the mip but
    // the exhaustive search is thousands of times the cost of the decode that finds them, so
    // grouping them is what this pass costs
    std::array<cvtt::PixelBlockF16, cvtt::NumParallelBlocks> sources{};
    std::array<cvtt::PixelBlockF16, cvtt::NumParallelBlocks> decoded{};
    std::array<uint8_t, cvtt::NumParallelBlocks * 16> batch{};

    std::vector<cvtt::PixelBlockF16> candidate_sources;
    std::vector<size_t> candidate_indices;
    std::vector<double> candidate_errors;

    for (size_t batch_start = 0; batch_start < total_blocks; batch_start += cvtt::NumParallelBlocks)
    {
        const size_t batch_size = std::min<size_t>(cvtt::NumParallelBlocks, total_blocks - batch_start);
        for (size_t lane = 0; lane < batch_size; lane++)
        {
            const size_t index = batch_start + lane;
            GatherBc6hBlock(pixels, padded_width, padded_height, static_cast<unsigned>(index % blocks_x),
                            static_cast<unsigned>(index / blocks_x), sources[lane]);
            std::memcpy(batch.data() + lane * 16, out + index * 16, 16);
        }
        cvtt::Kernels::DecodeBC6HU(decoded.data(), batch.data());

        for (size_t lane = 0; lane < batch_size; lane++)
        {
            const auto [error, signal] = Bc6hBlockError(sources[lane], decoded[lane]);
            if (signal > 0.0 && error > signal * RefineErrorThreshold)
            {
                candidate_sources.push_back(sources[lane]);
                candidate_indices.push_back(batch_start + lane);
                candidate_errors.push_back(error);
            }
        }
    }

    // the trailing lanes of the last batch repeat its final candidate: the kernel encodes all
    // NumParallelBlocks either way, and only the lanes a candidate claims are read back
    for (size_t start = 0; start < candidate_sources.size(); start += cvtt::NumParallelBlocks)
    {
        const size_t count = std::min<size_t>(cvtt::NumParallelBlocks, candidate_sources.size() - start);
        std::array<cvtt::PixelBlockF16, cvtt::NumParallelBlocks> blocks{};
        for (size_t lane = 0; lane < cvtt::NumParallelBlocks; lane++)
        {
            blocks[lane] = candidate_sources[start + std::min(lane, count - 1)];
        }

        std::array<uint8_t, cvtt::NumParallelBlocks * 16> encoded;
        cvtt::Kernels::EncodeBC6HU(encoded.data(), blocks.data(), options);
        cvtt::Kernels::DecodeBC6HU(decoded.data(), encoded.data());

        for (size_t lane = 0; lane < count; lane++)
        {
            if (Bc6hBlockError(candidate_sources[start + lane], decoded[lane]).first < candidate_errors[start + lane])
            {
                std::memcpy(out + candidate_indices[start + lane] * 16, encoded.data() + lane * 16, 16);
            }
        }
    }
}
#endif

// CVTT owns the decode on every platform: it is the spec-exact reference
void DecodeBc6hMip(const uint8_t *blocks_data, unsigned width, unsigned height, Half *out_fp16)
{
    const unsigned blocks_x = (width + 3) / 4;
    const unsigned blocks_y = (height + 3) / 4;
    constexpr int16_t OneHalf = 0x3C00;

    std::array<cvtt::PixelBlockF16, cvtt::NumParallelBlocks> blocks{};
    auto *out = reinterpret_cast<int16_t *>(out_fp16);

    const size_t total_blocks = static_cast<size_t>(blocks_x) * blocks_y;
    for (size_t batch_start = 0; batch_start < total_blocks; batch_start += cvtt::NumParallelBlocks)
    {
        const unsigned batch_size =
            static_cast<unsigned>(std::min<size_t>(cvtt::NumParallelBlocks, total_blocks - batch_start));

        std::array<uint8_t, cvtt::NumParallelBlocks * 16> batch_input{};
        std::memcpy(batch_input.data(), blocks_data + batch_start * 16, static_cast<size_t>(batch_size) * 16);
        cvtt::Kernels::DecodeBC6HU(blocks.data(), batch_input.data());

        for (unsigned i = 0; i < batch_size; i++)
        {
            const size_t block_index = batch_start + i;
            const auto bx = static_cast<unsigned>(block_index % blocks_x);
            const auto by = static_cast<unsigned>(block_index / blocks_x);
            for (unsigned py = 0; py < 4; py++)
            {
                const unsigned sy = by * 4 + py;
                if (sy >= height)
                {
                    break;
                }
                for (unsigned px = 0; px < 4; px++)
                {
                    const unsigned sx = bx * 4 + px;
                    if (sx >= width)
                    {
                        break;
                    }
                    int16_t *texel = out + (static_cast<size_t>(sy) * width + sx) * 4;
                    std::memcpy(texel, blocks[i].m_pixels[py * 4 + px], 3 * sizeof(int16_t));
                    texel[3] = OneHalf;
                }
            }
        }
    }
}

bool EncodeAstcMip(const uint8_t *rgba, unsigned width, unsigned height, astcenc_context *context, uint8_t *out,
                   size_t out_size)
{
    // the image is not modified, but the astcenc api takes mutable pointers
    void *slice = const_cast<uint8_t *>(rgba);
    astcenc_image image{.dim_x = width, .dim_y = height, .dim_z = 1, .data_type = ASTCENC_TYPE_U8, .data = &slice};
    const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};

    const auto status = astcenc_compress_image(context, &image, &swizzle, out, out_size, 0);
    if (status != ASTCENC_SUCCESS)
    {
        Log(Error, "astc encode failed: {}", astcenc_get_error_string(status));
        return false;
    }
    return astcenc_compress_reset(context) == ASTCENC_SUCCESS;
}

bool EncodeAstcHdrMip(const Half *fp16, unsigned width, unsigned height, astcenc_context *context, uint8_t *out,
                      size_t out_size)
{
    void *slice = const_cast<Half *>(fp16);
    astcenc_image image{.dim_x = width, .dim_y = height, .dim_z = 1, .data_type = ASTCENC_TYPE_F16, .data = &slice};
    // HDR cubes carry 3-channel radiance; GPU IBL cooks leave producer-dependent sample counts in alpha
    const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_1};

    const auto status = astcenc_compress_image(context, &image, &swizzle, out, out_size, 0);
    if (status != ASTCENC_SUCCESS)
    {
        Log(Error, "astc hdr encode failed: {}", astcenc_get_error_string(status));
        return false;
    }
    return astcenc_compress_reset(context) == ASTCENC_SUCCESS;
}

void ExtractBlockRgba8(const uint8_t *rgba, unsigned width, unsigned height, unsigned block_x, unsigned block_y,
                       uint8_t *block_texels)
{
    for (unsigned y = 0; y < 4; y++)
    {
        const unsigned source_y = std::min(block_y * 4 + y, height - 1);
        for (unsigned x = 0; x < 4; x++)
        {
            const unsigned source_x = std::min(block_x * 4 + x, width - 1);
            memcpy(block_texels + (y * 4 + x) * 4, rgba + (static_cast<size_t>(source_y) * width + source_x) * 4, 4);
        }
    }
}

void EncodeBc7Mip(const uint8_t *rgba, unsigned width, unsigned height, const bc7enc_compress_block_params &params,
                  uint8_t *out)
{
    const unsigned blocks_x = (width + 3) / 4;
    const unsigned blocks_y = (height + 3) / 4;
    for (unsigned block_y = 0; block_y < blocks_y; block_y++)
    {
        for (unsigned block_x = 0; block_x < blocks_x; block_x++)
        {
            std::array<uint8_t, 64> block_texels;
            ExtractBlockRgba8(rgba, width, height, block_x, block_y, block_texels.data());
            bc7enc_compress_block(out + (static_cast<size_t>(block_y) * blocks_x + block_x) * 16, block_texels.data(),
                                  &params);
        }
    }
}

bool DecodeAstcMipWithContext(astcenc_context *context, const uint8_t *blocks, size_t blocks_size, unsigned width,
                              unsigned height, astcenc_type data_type, void *out)
{
    if (context == nullptr)
    {
        return false;
    }

    void *slice = out;
    astcenc_image image{.dim_x = width, .dim_y = height, .dim_z = 1, .data_type = data_type, .data = &slice};
    const astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};

    const auto status = astcenc_decompress_image(context, blocks, blocks_size, &image, &swizzle, 0);
    if (status != ASTCENC_SUCCESS)
    {
        Log(Error, "astc decode failed: {}", astcenc_get_error_string(status));
        return false;
    }
    return astcenc_decompress_reset(context) == ASTCENC_SUCCESS;
}

bool IsAstcFormat(PixelFormat format)
{
    return format == PixelFormat::ASTC4x4Srgb || format == PixelFormat::ASTC4x4Unorm ||
           format == PixelFormat::ASTC6x6Srgb || format == PixelFormat::ASTC6x6Unorm ||
           format == PixelFormat::ASTC4x4HDR;
}

PixelFormat DecodedPixelFormat(PixelFormat format)
{
    if (IsHDRCompressedFormat(format))
    {
        return PixelFormat::RGBAFloat16;
    }
    return IsSRGBFormat(format) ? PixelFormat::R8G8B8A8Srgb : PixelFormat::R8G8B8A8Unorm;
}

void DecodeBc7Mip(const uint8_t *blocks, unsigned width, unsigned height, uint8_t *out_rgba)
{
    const unsigned blocks_x = (width + 3) / 4;
    const unsigned blocks_y = (height + 3) / 4;
    for (unsigned block_y = 0; block_y < blocks_y; block_y++)
    {
        for (unsigned block_x = 0; block_x < blocks_x; block_x++)
        {
            std::array<bc7decomp::color_rgba, 16> texels;
            bc7decomp::unpack_bc7(blocks + (static_cast<size_t>(block_y) * blocks_x + block_x) * 16, texels.data());
            for (unsigned y = 0; y < 4; y++)
            {
                const unsigned dest_y = block_y * 4 + y;
                if (dest_y >= height)
                {
                    break;
                }
                for (unsigned x = 0; x < 4; x++)
                {
                    const unsigned dest_x = block_x * 4 + x;
                    if (dest_x >= width)
                    {
                        break;
                    }
                    memcpy(out_rgba + (static_cast<size_t>(dest_y) * width + dest_x) * 4, texels[y * 4 + x].m_comps, 4);
                }
            }
        }
    }
}

void DecodeMipInto(const uint8_t *mip_data, size_t mip_size, unsigned width, unsigned height, PixelFormat format,
                   astcenc_context *astc_context, uint8_t *out, size_t out_size)
{
    if (format == PixelFormat::BC6HUfloat)
    {
        DecodeBc6hMip(mip_data, width, height, reinterpret_cast<Half *>(out));
        return;
    }
    if (format == PixelFormat::BC7Srgb || format == PixelFormat::BC7Unorm)
    {
        DecodeBc7Mip(mip_data, width, height, out);
        return;
    }

    const astcenc_type data_type = IsHDRCompressedFormat(format) ? ASTCENC_TYPE_F16 : ASTCENC_TYPE_U8;
    if (!DecodeAstcMipWithContext(astc_context, mip_data, mip_size, width, height, data_type, out))
    {
        std::memset(out, 0, out_size);
    }
}

const bc7enc_compress_block_params &GetBc7Params(bool perceptual)
{
    static std::once_flag init_once;
    std::call_once(init_once, [] { bc7enc_compress_block_init(); });

    static const auto PerceptualParams = [] {
        bc7enc_compress_block_params params;
        bc7enc_compress_block_params_init(&params);
        return params;
    }();
    static const auto LinearParams = [] {
        bc7enc_compress_block_params params;
        bc7enc_compress_block_params_init(&params);
        bc7enc_compress_block_params_init_linear_weights(&params);
        return params;
    }();
    return perceptual ? PerceptualParams : LinearParams;
}

// encodes RGBAFloat16 rows into the HDR block bytes they occupy. blocks compress
// independently, so a caller may hand over a block-aligned band of a larger image and get
// exactly that band's bytes
bool EncodeHdrRows(const uint8_t *fp16, unsigned width, unsigned height, PixelFormat target_format, uint8_t *out,
                   size_t out_size)
{
    ASSERT(out_size == GetImageMipByteSize(target_format, width, height));

    if (target_format == PixelFormat::BC6HUfloat)
    {
        EncodeBc6hMip(fp16, width, height, out);
        return true;
    }

    ASSERT(target_format == PixelFormat::ASTC4x4HDR);

    const AstcContext context(target_format, ASTCENC_PRE_MEDIUM);
    if (!context.IsValid())
    {
        return false;
    }

    return EncodeAstcHdrMip(reinterpret_cast<const Half *>(fp16), width, height, context.Get(), out, out_size);
}
} // namespace

const char *TextureCompression::GetFamilyName(Family family)
{
    switch (family)
    {
    case Family::Astc:
        return "astc";
    case Family::Bc:
        return "bc";
    default:
        UnImplemented(family);
        return "";
    }
}

std::string TextureCompression::MakeFamilyType(std::string_view base, Family family)
{
    return std::string(base) + "_" + GetFamilyName(family);
}

PixelFormat TextureCompression::SelectFormat(Profile profile, Family family)
{
    switch (family)
    {
    case Family::Astc:
        switch (profile)
        {
        case Profile::Color:
            return PixelFormat::ASTC6x6Srgb;
        case Profile::Data:
            return PixelFormat::ASTC6x6Unorm;
        case Profile::Normal:
            return PixelFormat::ASTC4x4Unorm;
        default:
            UnImplemented(profile);
            return PixelFormat::Count;
        }
    case Family::Bc:
        switch (profile)
        {
        case Profile::Color:
            return PixelFormat::BC7Srgb;
        case Profile::Data:
        case Profile::Normal:
            return PixelFormat::BC7Unorm;
        default:
            UnImplemented(profile);
            return PixelFormat::Count;
        }
    default:
        UnImplemented(family);
        return PixelFormat::Count;
    }
}

PixelFormat TextureCompression::SelectHdrFormat(Family family)
{
    switch (family)
    {
    case Family::Astc:
        return PixelFormat::ASTC4x4HDR;
    case Family::Bc:
        return PixelFormat::BC6HUfloat;
    default:
        UnImplemented(family);
        return PixelFormat::Count;
    }
}

std::vector<uint8_t> TextureCompression::EncodeHdrFace(const Image2D &source, PixelFormat target_format)
{
    ASSERT(source.GetFormat() == PixelFormat::RGBAFloat16);

    const unsigned width = source.GetWidth();
    const unsigned height = source.GetHeight();

    std::vector<uint8_t> blocks(GetImageMipByteSize(target_format, width, height));
    const bool ok = EncodeHdrRows(source.GetRawData(), width, height, target_format, blocks.data(), blocks.size());
    return ok ? blocks : std::vector<uint8_t>{};
}

std::vector<char> TextureCompression::EncodeHdrCube(const uint8_t *fp16, unsigned width, unsigned height,
                                                    unsigned mip_count, PixelFormat target_format)
{
    // encoding is the dominant cost of a release cook, and the six faces of the largest mip
    // would cap it to six parallel units: split every face into bands of block rows instead,
    // sized so a host with many cores still gets several units per face
    constexpr unsigned BlockRowsPerBand = 16;

    struct BandJob
    {
        size_t in_offset;
        size_t out_offset;
        size_t out_size;
        unsigned width;
        unsigned height;
    };

    const unsigned band_height = BlockRowsPerBand * GetBlockDim(target_format);

    std::vector<BandJob> band_jobs;
    size_t in_offset = 0;
    size_t out_offset = PayloadHeaderSize;
    for (unsigned mip = 0; mip < mip_count; mip++)
    {
        const unsigned mip_width = MipDim(width, mip);
        const unsigned mip_height = MipDim(height, mip);
        const size_t fp16_row_size = static_cast<size_t>(mip_width) * GetPixelSize(PixelFormat::RGBAFloat16);
        for (unsigned face = 0; face < CubeFaceCount; face++)
        {
            for (unsigned row = 0; row < mip_height; row += band_height)
            {
                const unsigned rows = std::min(band_height, mip_height - row);
                band_jobs.push_back({in_offset + row * fp16_row_size,
                                     out_offset + GetImageMipByteSize(target_format, mip_width, row),
                                     GetImageMipByteSize(target_format, mip_width, rows), mip_width, rows});
            }
            in_offset += fp16_row_size * mip_height;
            out_offset += GetImageMipByteSize(target_format, mip_width, mip_height);
        }
    }

    auto payload = MakePayload(target_format, width, height, mip_count, out_offset - PayloadHeaderSize);

    std::atomic<bool> success{true};
    TaskManager::ParallelFor(0u, static_cast<unsigned>(band_jobs.size()), [&](unsigned index) {
        const auto &job = band_jobs[index];
        if (!EncodeHdrRows(fp16 + job.in_offset, job.width, job.height, target_format,
                           reinterpret_cast<uint8_t *>(payload.data()) + job.out_offset, job.out_size))
        {
            success.store(false);
        }
    }).wait();

    return success.load() ? payload : std::vector<char>{};
}

std::vector<char> TextureCompression::WrapFp16Payload(const uint8_t *fp16, size_t size, unsigned width, unsigned height,
                                                      unsigned mip_count)
{
    auto payload = MakePayload(PixelFormat::RGBAFloat16, width, height, mip_count, size);
    std::memcpy(payload.data() + PayloadHeaderSize, fp16, size);
    return payload;
}

std::vector<char> TextureCompression::TranscodeHdrCube(const std::vector<char> &master, PixelFormat target_format)
{
    const auto header = ReadPayloadHeader(master);
    if (!header || static_cast<PixelFormat>(header->format) != PixelFormat::RGBAFloat16)
    {
        return {};
    }

    const size_t fp16_total =
        MipChainByteSize(PixelFormat::RGBAFloat16, header->width, header->height, header->mip_count, CubeFaceCount);
    if (master.size() < PayloadHeaderSize + fp16_total)
    {
        return {};
    }

    auto payload = EncodeHdrCube(reinterpret_cast<const uint8_t *>(master.data()) + PayloadHeaderSize, header->width,
                                 header->height, header->mip_count, target_format);
    if (payload.empty())
    {
        return {};
    }
    payload.insert(payload.end(), master.begin() + static_cast<std::ptrdiff_t>(PayloadHeaderSize + fp16_total),
                   master.end());
    return payload;
}

std::vector<uint8_t> TextureCompression::DecodeHdrCube(const std::vector<char> &payload)
{
    const auto header = ReadPayloadHeader(payload);
    if (!header)
    {
        return {};
    }
    const auto format = static_cast<PixelFormat>(header->format);
    if (!IsHDRFormat(format))
    {
        return {};
    }

    const size_t fp16_total =
        MipChainByteSize(PixelFormat::RGBAFloat16, header->width, header->height, header->mip_count, CubeFaceCount);
    const size_t compressed_total =
        MipChainByteSize(format, header->width, header->height, header->mip_count, CubeFaceCount);
    if (payload.size() < PayloadHeaderSize + compressed_total)
    {
        return {};
    }

    std::vector<uint8_t> fp16(fp16_total);
    if (format == PixelFormat::RGBAFloat16)
    {
        std::memcpy(fp16.data(), payload.data() + PayloadHeaderSize, fp16_total);
        return fp16;
    }

    size_t in_offset = PayloadHeaderSize;
    size_t out_offset = 0;
    for (unsigned mip = 0; mip < header->mip_count; mip++)
    {
        const unsigned mip_width = MipDim(header->width, mip);
        const unsigned mip_height = MipDim(header->height, mip);
        const size_t fp16_face_size =
            static_cast<size_t>(mip_width) * mip_height * GetPixelSize(PixelFormat::RGBAFloat16);
        const size_t compressed_face_size = GetImageMipByteSize(format, mip_width, mip_height);
        for (unsigned face = 0; face < CubeFaceCount; face++)
        {
            std::vector<uint8_t> blocks(payload.begin() + static_cast<std::ptrdiff_t>(in_offset),
                                        payload.begin() +
                                            static_cast<std::ptrdiff_t>(in_offset + compressed_face_size));
            Image2D fp16_face(mip_width, mip_height, PixelFormat::RGBAFloat16);
            if (IsCompressedFormat(format))
            {
                const Image2D compressed(mip_width, mip_height, format, 1, std::move(blocks), "ibl_cube");
                fp16_face = Decode(compressed, 0);
            }
            else
            {
                const Image2D packed(mip_width, mip_height, format, blocks);
                fp16_face.CopyFrom(packed);
            }
            std::memcpy(fp16.data() + out_offset, fp16_face.GetRawData(), fp16_face_size);
            in_offset += compressed_face_size;
            out_offset += fp16_face_size;
        }
    }
    return fp16;
}

std::vector<char> TextureCompression::Encode(const Image2D &source, Profile profile, Family family)
{
    if (source.GetFormat() != PixelFormat::R8G8B8A8Srgb && source.GetFormat() != PixelFormat::R8G8B8A8Unorm)
    {
        Log(Error, "texture compression needs an RGBA8 source, got {} for {}", Enum2Str(source.GetFormat()),
            source.GetName());
        return {};
    }

    const PixelFormat target_format = SelectFormat(profile, family);
    const unsigned width = source.GetWidth();
    const unsigned height = source.GetHeight();
    const unsigned mip_count = FullMipCount(width, height);
    const bool srgb = profile == Profile::Color;

    auto payload =
        MakePayload(target_format, width, height, mip_count, MipChainByteSize(target_format, width, height, mip_count));

    // one context for the whole chain: allocation dominates a small mip's encode
    const auto astc_context =
        family == Family::Astc ? std::make_unique<AstcContext>(target_format, ASTCENC_PRE_MEDIUM) : nullptr;
    if (astc_context && !astc_context->IsValid())
    {
        return {};
    }

    bool success = true;
    size_t mip_offset = PayloadHeaderSize;
    std::vector<float> linear_mip;
    for (auto mip = 0u; mip < mip_count && success; mip++)
    {
        const unsigned mip_width = MipDim(width, mip);
        const unsigned mip_height = MipDim(height, mip);

        // mip 0 reuses the source bytes untouched; coarser mips are filtered in linear
        // space and re-quantized
        std::vector<uint8_t> filtered;
        const uint8_t *mip_rgba = nullptr;
        if (mip == 0)
        {
            mip_rgba = source.GetRawData();
        }
        else
        {
            if (mip == 1)
            {
                linear_mip = ToLinearFloat(source.GetRawData(), width, height, srgb);
            }
            linear_mip =
                DownsampleBox(linear_mip, MipDim(width, mip - 1), MipDim(height, mip - 1), mip_width, mip_height);
            if (profile == Profile::Normal)
            {
                RenormalizeTexels(linear_mip);
            }
            filtered = ToRgba8(linear_mip, srgb);
            mip_rgba = filtered.data();
        }

        const size_t mip_size = GetImageMipByteSize(target_format, mip_width, mip_height);
        auto *out = reinterpret_cast<uint8_t *>(payload.data()) + mip_offset;
        if (astc_context)
        {
            success = EncodeAstcMip(mip_rgba, mip_width, mip_height, astc_context->Get(), out, mip_size);
        }
        else
        {
            EncodeBc7Mip(mip_rgba, mip_width, mip_height, GetBc7Params(srgb), out);
        }
        mip_offset += mip_size;
    }

    return success ? payload : std::vector<char>{};
}

std::shared_ptr<Image2D> TextureCompression::CreateImageFromPayload(const std::vector<char> &payload,
                                                                    const std::string &name)
{
    const auto header = ReadPayloadHeader(payload);
    if (!header)
    {
        Log(Error, "compressed texture payload for {} is too small or has a corrupt header", name);
        return nullptr;
    }

    const auto format = static_cast<PixelFormat>(header->format);
    if (!IsCompressedFormat(format) || header->mip_count != FullMipCount(header->width, header->height))
    {
        Log(Error, "compressed texture payload for {} has a corrupt header", name);
        return nullptr;
    }

    const size_t chain_size = MipChainByteSize(format, header->width, header->height, header->mip_count);
    if (payload.size() != PayloadHeaderSize + chain_size)
    {
        Log(Error, "compressed texture payload for {} has size {}, expected {}", name, payload.size(),
            PayloadHeaderSize + chain_size);
        return nullptr;
    }

    std::vector<uint8_t> chain(chain_size);
    memcpy(chain.data(), payload.data() + PayloadHeaderSize, chain_size);

    return std::make_shared<Image2D>(header->width, header->height, format, header->mip_count, std::move(chain), name);
}

Image2D TextureCompression::Decode(const Image2D &compressed, unsigned mip_level)
{
    const PixelFormat format = compressed.GetFormat();
    ASSERT(IsCompressedFormat(format));
    ASSERT(mip_level < compressed.GetMipCount());

    const unsigned width = MipDim(compressed.GetWidth(), mip_level);
    const unsigned height = MipDim(compressed.GetHeight(), mip_level);
    const PixelFormat decoded_format = DecodedPixelFormat(format);

    size_t mip_offset = 0;
    for (auto mip = 0u; mip < mip_level; mip++)
    {
        mip_offset +=
            GetImageMipByteSize(format, MipDim(compressed.GetWidth(), mip), MipDim(compressed.GetHeight(), mip));
    }
    const size_t mip_size = GetImageMipByteSize(format, width, height);
    const auto *mip_data = compressed.GetRawData() + mip_offset;

    const auto astc_context =
        IsAstcFormat(format) ? std::make_unique<AstcContext>(format, ASTCENC_PRE_MEDIUM, ASTCENC_FLG_DECOMPRESS_ONLY)
                             : nullptr;
    const size_t out_size = GetImageMipByteSize(decoded_format, width, height);
    std::vector<uint8_t> pixels(out_size);
    DecodeMipInto(mip_data, mip_size, width, height, format, astc_context ? astc_context->Get() : nullptr,
                  pixels.data(), out_size);

    return Image2D(width, height, decoded_format, 1, std::move(pixels), compressed.GetName());
}

Image2D TextureCompression::DecodeMipChain(const Image2D &compressed)
{
    const PixelFormat format = compressed.GetFormat();
    ASSERT(IsCompressedFormat(format));

    const unsigned width = compressed.GetWidth();
    const unsigned height = compressed.GetHeight();
    const unsigned mip_count = compressed.GetMipCount();
    const PixelFormat decoded_format = DecodedPixelFormat(format);

    const auto astc_context =
        IsAstcFormat(format) ? std::make_unique<AstcContext>(format, ASTCENC_PRE_MEDIUM, ASTCENC_FLG_DECOMPRESS_ONLY)
                             : nullptr;
    std::vector<uint8_t> chain(MipChainByteSize(decoded_format, width, height, mip_count));
    size_t in_offset = 0;
    size_t out_offset = 0;
    for (auto mip = 0u; mip < mip_count; mip++)
    {
        const unsigned mip_width = MipDim(width, mip);
        const unsigned mip_height = MipDim(height, mip);
        const size_t mip_size = GetImageMipByteSize(format, mip_width, mip_height);
        const size_t out_size = GetImageMipByteSize(decoded_format, mip_width, mip_height);
        DecodeMipInto(compressed.GetRawData() + in_offset, mip_size, mip_width, mip_height, format,
                      astc_context ? astc_context->Get() : nullptr, chain.data() + out_offset, out_size);
        in_offset += mip_size;
        out_offset += out_size;
    }
    ASSERT(out_offset == chain.size());

    return Image2D(width, height, decoded_format, mip_count, std::move(chain), compressed.GetName());
}
} // namespace sparkle
