// FFmpeg types shared by the fixture's encoding and decoding halves.
#pragma once

#include "media_fixture.h"

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244)
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <memory>
#include <string>

namespace shard::fixture {

constexpr int kWidth = 256;
constexpr int kHeight = 144;
constexpr int kBlock = 16; // one counter bit per 16x16 block, 16 bits per row
constexpr int kRate = 48000;

struct Free {
  void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
  void operator()(AVFrame* p) const { av_frame_free(&p); }
  void operator()(AVPacket* p) const { av_packet_free(&p); }
  void operator()(AVFormatContext* p) const { avformat_close_input(&p); }
};
template <class T> using Ptr = std::unique_ptr<T, Free>;

void require(bool ok, const std::string& what);
std::string trackTitle(int track);

} // namespace shard::fixture
