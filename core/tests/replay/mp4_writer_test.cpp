// Mp4Writer: codec headers from every extradata form, edit lists, B-frames,
// dropped-frame gaps, audio titles and sync, fragmented files and errors.
#include "media_fixture.h"

#include "codec_fixture.h"
#include "record/media_file.h"
#include "record/mp4_writer.h"
#include "replay/bitstream.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace shard;
using namespace shard::fixture;

namespace {

// Far from zero, like the media clock after weeks of uptime.
constexpr int64_t kBaseTick = 60LL * 3600 * 24 * 40 + 17;

bool writeFile(const std::string& path, const MediaFormat& format, Mp4Writer::Mode mode, int64_t originUs,
               const std::vector<EncodedPacket>& packets, std::string& error)
{
  error.clear();
  const auto writer = Mp4Writer::create();
  if (!writer->open(path, format, mode, originUs, error))
    return false;
  for (const auto& packet : packets)
    if (!writer->write(packet, error))
      return false;
  return writer->finish(error);
}

int64_t usOf(int tick)
{
  return (kBaseTick + tick) * 1000000 / 60;
}

// What a ring would hand over for a clip whose keyframe is at `keyTick`.
std::vector<EncodedPacket> from(const Material& material, int keyTick)
{
  std::vector<EncodedPacket> out;
  for (const auto& packet : material.arrival(0))
    if (packet.kind == EncodedPacket::Kind::Audio ? packet.dtsUs >= usOf(keyTick) - 60000
                                                  : packet.pts >= kBaseTick + keyTick)
      out.push_back(packet);
  return out;
}

void expectClip(const DecodedFile& file, const EncodeSpec& spec, int start, int frames)
{
  const double fps = spec.fps;
  CHECK(file.decodeErrors == 0);
  CHECK(static_cast<int>(file.video.size()) == frames);
  if (file.video.empty())
    return;
  CHECK(file.video.front().tick == start);
  int wrong = 0;
  int expected = start;
  for (const auto& frame : file.video) {
    while (spec.dropped.count(expected))
      ++expected;
    wrong += frame.tick != expected || std::fabs(frame.time - (frame.tick - start) / fps) > 0.0005;
    ++expected;
  }
  CHECK(wrong == 0);
  CHECK(static_cast<int>(file.audio.size()) == spec.tracks);
  for (size_t t = 0; t < file.audio.size(); ++t) {
    const auto& track = file.audio[t];
    CHECK(track.title == trackTitle(static_cast<int>(t)));
    CHECK(!track.beeps.empty());
    for (const double beep : track.beeps) {
      const double content = beep + start / fps;
      CHECK(std::fabs(content - std::round(content)) < 0.004);
    }
  }
}

void clips(const std::string& dir)
{
  for (const std::string codec : {"h264", "hevc", "av1"}) {
    for (const int bframes : codec == "av1" ? std::vector<int>{0} : std::vector<int>{0, 2}) {
      section("clip " + codec + " bframes=" + std::to_string(bframes));
      EncodeSpec spec;
      spec.codec = codec;
      spec.seconds = 6;
      spec.bframes = bframes;
      const Material material = encode(spec).at(kBaseTick);
      // Starts 50 frames after the keyframe at tick 120, which stays hidden.
      const int start = 170;
      const std::string path = dir + "/clip-" + codec + "-b" + std::to_string(bframes) + ".mp4";
      std::string error;
      CHECK(writeFile(path, material.format, Mp4Writer::Mode::Clip, usOf(start) + 1, from(material, 120), error));
      if (!error.empty())
        std::printf("   %s\n", error.c_str());
      const auto file = decodeFile(path);
      expectClip(file, spec, start, 360 - start);
      CHECK(file.videoTag == (codec == "h264" ? "avc1" : codec == "hevc" ? "hvc1" : "av01"));
      CHECK(file.rec709Limited);
      CHECK(std::fabs(file.videoSeconds - (360 - start) / 60.0) < 0.002);
      const auto boxes = topLevelBoxes(path);
      CHECK(std::count(boxes.begin(), boxes.end(), "moof") == 0);
      CHECK(std::count(boxes.begin(), boxes.end(), "moov") == 1);
    }
  }
}

void gaps(const std::string& dir)
{
  for (const int bframes : {0, 2}) {
    section("dropped frames are gaps, bframes=" + std::to_string(bframes));
    EncodeSpec spec;
    spec.seconds = 6;
    spec.bframes = bframes;
    for (int tick = 200; tick < 245; ++tick)
      spec.dropped.insert(tick);
    spec.dropped.insert(260);
    const Material material = encode(spec).at(kBaseTick);
    const std::string path = dir + "/gaps-b" + std::to_string(bframes) + ".mp4";
    std::string error;
    CHECK(writeFile(path, material.format, Mp4Writer::Mode::Clip, usOf(0) + 1, from(material, 0), error));
    expectClip(decodeFile(path), spec, 0, 360 - 46);
  }
}

// One frame with a timestamp hours off costs the frames that refer to it, not
// the file or a picture full of blocks.
void brokenTimestamp(const std::string& dir)
{
  section("a broken timestamp");
  EncodeSpec spec;
  spec.seconds = 6;
  spec.bframes = 2;
  const Material material = encode(spec).at(kBaseTick);
  auto packets = from(material, 0);
  const auto video = [&](size_t index) {
    return std::find_if(packets.begin(), packets.end(), [&](const EncodedPacket& packet) {
      return packet.kind == EncodedPacket::Kind::Video && index-- == 0;
    });
  };
  video(30)->pts += 35'000'000;
  int next = 31; // the keyframe that follows
  while (!video(static_cast<size_t>(next))->keyframe)
    ++next;
  const std::string path = dir + "/broken.mp4";
  std::string error;
  CHECK(writeFile(path, material.format, Mp4Writer::Mode::Clip, usOf(0) + 1, packets, error));
  const DecodedFile file = decodeFile(path);
  CHECK(file.decodeErrors == 0);
  CHECK(static_cast<int>(file.video.size()) == 360 - (next - 30));
}

// avcC/hvcC with the fields a reader of parameter sets needs.
std::vector<uint8_t> record(const std::string& codec, const std::vector<uint8_t>& annexB)
{
  std::vector<std::vector<uint8_t>> sets;
  const auto startCode = [&](size_t at) {
    while (at + 3 <= annexB.size() && !(annexB[at] == 0 && annexB[at + 1] == 0 && annexB[at + 2] == 1))
      ++at;
    return at + 3 <= annexB.size() ? at : annexB.size();
  };
  for (size_t at = startCode(0); at < annexB.size();) {
    const size_t next = startCode(at + 3);
    size_t end = next;
    while (end > at + 3 && next < annexB.size() && annexB[end - 1] == 0)
      --end;
    sets.emplace_back(annexB.begin() + static_cast<ptrdiff_t>(at + 3), annexB.begin() + static_cast<ptrdiff_t>(end));
    at = next;
  }
  std::vector<uint8_t> out;
  const auto nal = [&](const std::vector<uint8_t>& set) {
    out.push_back(static_cast<uint8_t>(set.size() >> 8));
    out.push_back(static_cast<uint8_t>(set.size()));
    out.insert(out.end(), set.begin(), set.end());
  };
  if (codec == "h264") {
    std::vector<uint8_t> sps;
    std::vector<uint8_t> pps;
    for (const auto& set : sets) {
      if ((set[0] & 31) == 7)
        sps = set;
      else if ((set[0] & 31) == 8)
        pps = set;
    }
    require(sps.size() > 4 && !pps.empty(), "no SPS/PPS in the extradata");
    out = {1, sps[1], sps[2], sps[3], 0xff, 0xe1};
    nal(sps);
    out.push_back(1);
    nal(pps);
  } else {
    out.assign(23, 0);
    out[0] = 1;
    for (const auto& set : sets) {
      const int type = (set[0] >> 1) & 63;
      if (type < 32 || type > 34)
        continue;
      ++out[22];
      out.push_back(static_cast<uint8_t>(0x80 | type));
      out.push_back(0);
      out.push_back(1);
      nal(set);
    }
  }
  return out;
}

void extradata(const std::string& dir)
{
  for (const std::string codec : {"h264", "hevc", "av1"}) {
    section("extradata forms " + codec);
    EncodeSpec spec;
    spec.codec = codec;
    spec.seconds = 2.5;
    const Material material = encode(spec).at(kBaseTick);
    const std::string path = dir + "/extradata-" + codec + ".mp4";
    std::string error;

    // Parameter sets only inside the keyframes.
    Material inBand = material;
    inBand.format.video.extradata.clear();
    if (codec != "av1") {
      for (auto& packet : inBand.video) {
        if (!packet.keyframe)
          continue;
        auto data = bitstream::parameterSets(codec, material.format.video.extradata.data(),
                                             material.format.video.extradata.size());
        CHECK(!data.empty());
        data.insert(data.end(), packet.buffer.data.get(), packet.buffer.data.get() + packet.buffer.size);
        packet.buffer = PacketBuffer::copyOf(data.data(), data.size());
      }
    }
    for (const auto mode : {Mp4Writer::Mode::Clip, Mp4Writer::Mode::Fragmented}) {
      CHECK(writeFile(path, inBand.format, mode, usOf(0) + 1, inBand.arrival(0), error));
      const auto file = decodeFile(path);
      CHECK(file.decodeErrors == 0 && file.video.size() == 150);
      CHECK(!file.video.empty() && file.video.back().tick == 149);
    }
    if (codec == "av1")
      continue;

    // avcC/hvcC together with Annex B packets.
    Material recordForm = material;
    recordForm.format.video.extradata = record(codec, material.format.video.extradata);
    CHECK(writeFile(path, recordForm.format, Mp4Writer::Mode::Clip, usOf(0) + 1, recordForm.arrival(0), error));
    const auto file = decodeFile(path);
    CHECK(file.decodeErrors == 0 && file.video.size() == 150);

    // Nothing to build a header from.
    Material none = material;
    none.format.video.extradata.clear();
    if (bitstream::parameterSets(codec, none.video[0].buffer.data.get(), none.video[0].buffer.size).empty()) {
      CHECK(!writeFile(path, none.format, Mp4Writer::Mode::Clip, usOf(0) + 1, none.arrival(0), error));
      CHECK(error.find("no usable codec parameters") == 0);
    }
  }
}

void fragmented(const std::string& dir)
{
  for (const std::string codec : {"h264", "hevc", "av1"}) {
    section("fragmented " + codec);
    EncodeSpec spec;
    spec.codec = codec;
    spec.seconds = 7;
    spec.bframes = codec == "av1" ? 0 : 2;
    const Material material = encode(spec).at(kBaseTick);
    const std::string path = dir + "/fragmented-" + codec + ".mp4";
    const int64_t origin = material.video.front().dtsUs;
    std::vector<EncodedPacket> packets;
    for (const auto& packet : material.arrival(80000)) // video trails audio
      if (packet.dtsUs >= origin)
        packets.push_back(packet);
    std::string error;
    CHECK(writeFile(path, material.format, Mp4Writer::Mode::Fragmented, origin, packets, error));
    const auto boxes = topLevelBoxes(path);
    CHECK(boxes.size() > 4 && boxes[0] == "ftyp" && boxes[1] == "moov");
    CHECK(std::count(boxes.begin(), boxes.end(), "moof") == 4); // 0-2, 2-4, 4-6, 6-7 s
    const auto file = decodeFile(path);
    CHECK(file.decodeErrors == 0);
    CHECK(file.video.size() == 420);
    if (file.video.empty())
      continue;
    // B-frames put the first picture after the first decode time.
    const double lead = file.video.front().time;
    CHECK(lead >= 0 && lead < 0.06);
    int wrong = 0;
    for (size_t i = 0; i < file.video.size(); ++i)
      wrong += file.video[i].tick != static_cast<int>(i) ||
               std::fabs(file.video[i].time - lead - static_cast<double>(i) / 60) > 0.0005;
    CHECK(wrong == 0);
    CHECK(file.audio.size() == 2);
    for (const auto& track : file.audio) {
      CHECK(track.beeps.size() >= 6);
      for (const double beep : track.beeps)
        CHECK(std::fabs(beep - lead - std::round(beep - lead)) < 0.004);
    }
  }
}

// Accepts `limit` bytes, then behaves like a full disk.
class LimitedFile final : public MediaFile {
public:
  LimitedFile(std::unique_ptr<MediaFile> file, size_t limit) : file_(std::move(file)), left_(limit) {}
  bool write(const uint8_t* data, size_t size) override
  {
    const size_t part = std::min(size, left_);
    left_ -= part;
    return file_->write(data, part) && part == size;
  }
  bool seek(uint64_t position) override { return file_->seek(position); }
  bool close() override { return file_->close(); }

private:
  std::unique_ptr<MediaFile> file_;
  size_t left_;
};

void errors(const std::string& dir)
{
  section("errors");
  EncodeSpec spec;
  spec.seconds = 8;
  const Material material = encode(spec).at(kBaseTick);
  const int64_t origin = material.video.front().dtsUs;
  std::string error;
  CHECK(!writeFile(dir + "/no such folder/x.mp4", material.format, Mp4Writer::Mode::Clip, origin, {}, error));
  CHECK(error.find("could not create the file") == 0);

  CHECK(!writeFile(dir + "/novideo.mp4", material.format, Mp4Writer::Mode::Clip, origin, {}, error));
  CHECK(error == "no video was written");

  const std::vector<EncodedPacket> midGop(material.video.begin() + 5, material.video.end());
  CHECK(!writeFile(dir + "/midgop.mp4", material.format, Mp4Writer::Mode::Clip, origin, midGop, error));

  // A bad packet is skipped, not fatal.
  auto disordered = material.arrival(0);
  const EncodedPacket stale = material.video[3];
  disordered.insert(disordered.begin() + 200, stale);
  CHECK(writeFile(dir + "/stale.mp4", material.format, Mp4Writer::Mode::Clip, origin, disordered, error));
  CHECK(decodeFile(dir + "/stale.mp4").video.size() == 480);

  // A full disk is reported, and a fragmented file can be cut back to a
  // playable one.
  for (const auto mode : {Mp4Writer::Mode::Clip, Mp4Writer::Mode::Fragmented}) {
    setMediaFileFactory([](const std::string& path, std::string& reason) -> std::unique_ptr<MediaFile> {
      setMediaFileFactory({});
      auto file = createMediaFile(path, reason);
      return file ? std::make_unique<LimitedFile>(std::move(file), 200000) : nullptr;
    });
    const std::string path = dir + "/full.mp4";
    CHECK(!writeFile(path, material.format, mode, origin, material.arrival(0), error));
    CHECK(error.find("could not write to the disk") == 0);
    if (mode == Mp4Writer::Mode::Fragmented) {
      const auto before = std::filesystem::file_size(pathFromUtf8(path));
      CHECK(trimToLastFragment(path));
      CHECK(std::filesystem::file_size(pathFromUtf8(path)) < before);
      const auto file = decodeFile(path);
      CHECK(file.decodeErrors == 0);
      CHECK(file.video.size() >= 120 && file.video.size() % 120 == 0);
    } else {
      CHECK(!trimToLastFragment(path)); // nothing to rescue in a clip
    }
  }
}

void bitstreams()
{
  section("bitstream helpers");
  const uint8_t key[] = {0x12, 0x00, 0x0a, 0x01, 0x00, 0x32, 0x02, 0x10, 0x00};
  CHECK(bitstream::av1KeyFrame(key, sizeof(key)));
  uint8_t other[sizeof(key)];
  std::copy(std::begin(key), std::end(key), other);
  other[7] = 0x30; // inter frame, shown
  CHECK(!bitstream::av1KeyFrame(other, sizeof(other)));
  other[7] = 0x00; // hidden key frame: decodes, but shows nothing yet
  CHECK(!bitstream::av1KeyFrame(other, sizeof(other)));
  other[7] = 0x80; // show_existing_frame
  CHECK(!bitstream::av1KeyFrame(other, sizeof(other)));
  for (size_t size = 0; size < 8; ++size) // truncated data
    CHECK(!bitstream::av1KeyFrame(key, size));
  CHECK(bitstream::annexBFromRecord("h264", {1, 2, 3}).empty());
  CHECK(bitstream::annexBFromRecord("hevc", std::vector<uint8_t>(23, 0xff)).empty());
}

} // namespace

int main()
{
  TempDir dir("mp4-writer");
  bitstreams();
  clips(dir.path());
  gaps(dir.path());
  brokenTimestamp(dir.path());
  extradata(dir.path());
  fragmented(dir.path());
  errors(dir.path());
  return finish();
}
