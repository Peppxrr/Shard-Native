#include "encode/encoder_catalog.h"

namespace shard {

namespace {

constexpr EncoderCatalogEntry kCatalog[] = {
    {"obs_x264", "x264 H.264 (CPU)", "h264", "cpu", "libx264", false},
    {"obs_x265", "x265 HEVC (CPU)", "hevc", "cpu", "libx265", false},
    {"obs_nvenc_h264_tex", "NVIDIA NVENC H.264", "h264", "nvidia", "h264_nvenc", true},
    {"obs_nvenc_hevc_tex", "NVIDIA NVENC HEVC", "hevc", "nvidia", "hevc_nvenc", true},
    {"obs_nvenc_av1_tex", "NVIDIA NVENC AV1", "av1", "nvidia", "av1_nvenc", true},
    {"h264_texture_amf", "AMD AMF H.264", "h264", "amd", "h264_amf", true},
    {"h265_texture_amf", "AMD AMF HEVC", "hevc", "amd", "hevc_amf", true},
    {"av1_texture_amf", "AMD AMF AV1", "av1", "amd", "av1_amf", true},
    {"obs_qsv11_v2", "Intel Quick Sync H.264", "h264", "intel", "h264_qsv", true},
    {"obs_qsv11_hevc", "Intel Quick Sync HEVC", "hevc", "intel", "hevc_qsv", true},
    {"obs_qsv11_av1", "Intel Quick Sync AV1", "av1", "intel", "av1_qsv", true},
    {"ffmpeg_vaapi_tex", "VA-API H.264", "h264", "vaapi", "h264_vaapi", true},
    {"hevc_ffmpeg_vaapi_tex", "VA-API HEVC", "hevc", "vaapi", "hevc_vaapi", true},
    {"av1_ffmpeg_vaapi_tex", "VA-API AV1", "av1", "vaapi", "av1_vaapi", true},
};

} // namespace

std::span<const EncoderCatalogEntry> encoderCatalog() { return kCatalog; }

const EncoderCatalogEntry* findEncoder(const std::string& id)
{
  for (const auto& entry : kCatalog)
    if (id == entry.id)
      return &entry;
  return nullptr;
}

} // namespace shard
