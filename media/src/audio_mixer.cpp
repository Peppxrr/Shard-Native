#include "audio_mixer.h"

#include "shard/media/timeline.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace shard::media {

namespace {

// Decoding restarts this much before a seek target: AAC frames overlap, so the
// first one after a seek is incomplete.
constexpr int64_t kPrerollSamples = kAudioRate / 10;
// Larger timestamp jumps are real holes in the recording, smaller ones are
// rounding.
constexpr int64_t kHoleSamples = kAudioRate / 100;
// Reading on is cheaper than seeking over short distances.
constexpr int64_t kReadOnSamples = kAudioRate;

int64_t toSamples(double seconds) { return static_cast<int64_t>(std::llround(seconds * kAudioRate)); }

struct SamplePiece {
  int64_t start = 0; // timeline samples
  int64_t end = 0;
  int64_t source = 0;
};

} // namespace

struct AudioMixer::Track {
  int streamIndex = 0;
  std::atomic<float> gain{1};
  float appliedGain = -1; // below zero: not started
  AVStream* stream = nullptr;
  ff::CodecPtr decoder;
  ff::SwrPtr resampler;
  // Decoded samples [first, first + frames) of the source.
  std::vector<float> samples;
  size_t head = 0; // in floats
  int64_t first = -1;

  int64_t available() const { return static_cast<int64_t>((samples.size() - head) / 2); }
  int64_t end() const { return first + available(); }

  void reset()
  {
    samples.clear();
    head = 0;
    first = -1;
    avcodec_flush_buffers(decoder.get());
    if (resampler) {
      swr_close(resampler.get());
      swr_init(resampler.get());
    }
  }

  void dropBefore(int64_t sample)
  {
    if (first < 0 || sample <= first)
      return;
    const int64_t count = std::min(sample - first, available());
    head += static_cast<size_t>(count) * 2;
    first += count;
    if (head > samples.size() / 2) {
      samples.erase(samples.begin(), samples.begin() + static_cast<ptrdiff_t>(head));
      head = 0;
    }
  }

  void append(const AVFrame& frame, int64_t streamStart)
  {
    const int64_t pts = frame.best_effort_timestamp != AV_NOPTS_VALUE ? frame.best_effort_timestamp : frame.pts;
    if (pts != AV_NOPTS_VALUE) {
      const int64_t at = av_rescale_q(pts - streamStart, stream->time_base, AVRational{1, kAudioRate});
      if (first < 0) {
        first = at;
      } else if (const int64_t hole = at - end(); hole > kHoleSamples) {
        samples.resize(samples.size() + static_cast<size_t>(hole) * 2, 0.0f);
      }
    } else if (first < 0) {
      first = 0;
    }
    if (!resampler) {
      SwrContext* raw = nullptr;
      const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
      AVChannelLayout source;
      if (frame.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
        av_channel_layout_default(&source, frame.ch_layout.nb_channels);
      else
        av_channel_layout_copy(&source, &frame.ch_layout);
      swr_alloc_set_opts2(&raw, &stereo, AV_SAMPLE_FMT_FLT, kAudioRate, &source,
                          static_cast<AVSampleFormat>(frame.format), frame.sample_rate, 0, nullptr);
      av_channel_layout_uninit(&source);
      resampler.reset(raw);
      if (!raw || swr_init(raw) < 0) {
        resampler.reset();
        return;
      }
    }
    const int capacity = swr_get_out_samples(resampler.get(), frame.nb_samples);
    if (capacity <= 0)
      return;
    const size_t old = samples.size();
    samples.resize(old + static_cast<size_t>(capacity) * 2);
    auto* target = reinterpret_cast<uint8_t*>(samples.data() + old);
    const int written = swr_convert(resampler.get(), &target, capacity, frame.extended_data, frame.nb_samples);
    samples.resize(old + static_cast<size_t>(std::max(0, written)) * 2);
  }
};

// Tracks cut at the same places read the file together; a track edited on its
// own needs its own read position.
struct AudioMixer::Source {
  ff::InputPtr input;
  std::vector<std::unique_ptr<Track>> tracks;
  std::vector<SamplePiece> pieces;
  bool ended = false;
  int64_t cursor = -1;  // source sample the next mix continues at
  int64_t readUpTo = 0; // newest packet time seen since the last seek

  void seek(int64_t sample)
  {
    // Near the start this goes below zero on purpose: the encoder's priming
    // frame lies before the first sample and has to be decoded too.
    AVStream* stream = tracks.front()->stream;
    const int64_t start = ff::startOffset(input.get(), stream);
    const int64_t target =
        start + av_rescale_q(sample - kPrerollSamples, AVRational{1, kAudioRate}, stream->time_base);
    if (av_seek_frame(input.get(), stream->index, target, AVSEEK_FLAG_BACKWARD) < 0)
      av_seek_frame(input.get(), stream->index, start, AVSEEK_FLAG_BACKWARD);
    for (const auto& track : tracks)
      track->reset();
    ended = false;
    readUpTo = std::max<int64_t>(0, sample - kPrerollSamples);
  }

  void drain(Track& track)
  {
    ff::FramePtr frame = ff::makeFrame();
    while (frame && avcodec_receive_frame(track.decoder.get(), frame.get()) >= 0) {
      track.append(*frame, ff::startOffset(input.get(), track.stream));
      av_frame_unref(frame.get());
    }
  }

  // Decodes until every track reaches `sample` or the file ends.
  void readTo(int64_t sample)
  {
    ff::PacketPtr packet = ff::makePacket();
    // A track can end early or have holes. Once the file is well past the wanted
    // time, its missing part is silence; reading on would decode everything.
    const auto satisfied = [&] {
      return readUpTo > sample + kReadOnSamples || std::all_of(tracks.begin(), tracks.end(), [&](const auto& track) {
               return track->first >= 0 && track->end() >= sample;
             });
    };
    while (packet && !ended && !satisfied()) {
      if (av_read_frame(input.get(), packet.get()) < 0) {
        ended = true;
        for (const auto& track : tracks) {
          avcodec_send_packet(track->decoder.get(), nullptr);
          drain(*track);
        }
        return;
      }
      for (const auto& track : tracks) {
        if (track->stream->index != packet->stream_index)
          continue;
        if (packet->dts != AV_NOPTS_VALUE)
          readUpTo = std::max(readUpTo, av_rescale_q(packet->dts - ff::startOffset(input.get(), track->stream),
                                                     track->stream->time_base, AVRational{1, kAudioRate}));
        // A damaged packet leaves a hole, which append() fills with silence.
        avcodec_send_packet(track->decoder.get(), packet.get());
        drain(*track);
      }
      av_packet_unref(packet.get());
    }
  }

  void mixPiece(int64_t source, int frames, float* stereo)
  {
    if (cursor < 0 || source < cursor || source > cursor + kReadOnSamples)
      seek(source);
    cursor = source + frames;
    readTo(source + frames);
    for (const auto& track : tracks) {
      const float target = track->gain.load(std::memory_order_relaxed);
      float gain = track->appliedGain < 0 ? target : track->appliedGain;
      // Volume changes are spread over the block so they do not click.
      const float change = (target - gain) / static_cast<float>(frames);
      track->appliedGain = target;
      if (track->first < 0 || (gain == 0 && target == 0)) {
        track->dropBefore(source + frames);
        continue;
      }
      const int64_t from = std::max(source, track->first);
      const int64_t to = std::min(source + frames, track->end());
      const float* data = track->samples.data() + track->head;
      gain += change * static_cast<float>(std::max<int64_t>(0, from - source));
      for (int64_t s = from; s < to; s++) {
        const float* in = data + (s - track->first) * 2;
        float* out = stereo + (s - source) * 2;
        out[0] += in[0] * gain;
        out[1] += in[1] * gain;
        gain += change;
      }
      track->dropBefore(source + frames);
    }
  }
};

AudioMixer::AudioMixer() = default;
AudioMixer::~AudioMixer() = default;

size_t AudioMixer::trackCount() const
{
  size_t count = 0;
  for (const auto& source : sources_)
    count += source->tracks.size();
  return count;
}

bool AudioMixer::open(const std::string& path, const std::vector<AudioTrackPlan>& tracks, std::string& error)
{
  sources_.clear();
  std::vector<std::vector<const AudioTrackPlan*>> groups;
  for (const AudioTrackPlan& track : tracks) {
    if (!track.included)
      continue;
    const auto group = std::find_if(groups.begin(), groups.end(),
                                    [&](const auto& g) { return g.front()->segments == track.segments; });
    if (group == groups.end())
      groups.push_back({&track});
    else
      group->push_back(&track);
  }
  for (const auto& group : groups) {
    auto source = std::make_unique<Source>();
    source->input = ff::openInput(path, error, true);
    if (!source->input)
      return false;
    AVFormatContext* input = source->input.get();
    for (unsigned i = 0; i < input->nb_streams; i++)
      input->streams[i]->discard = AVDISCARD_ALL;
    for (const AudioTrackPlan* plan : group) {
      if (plan->streamIndex < 0 || plan->streamIndex >= static_cast<int>(input->nb_streams) ||
          input->streams[plan->streamIndex]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
        error = "Audio stream " + std::to_string(plan->streamIndex) + " does not exist in the source clip";
        return false;
      }
      auto track = std::make_unique<Track>();
      track->streamIndex = plan->streamIndex;
      track->stream = input->streams[plan->streamIndex];
      track->stream->discard = AVDISCARD_DEFAULT;
      const AVCodec* codec = avcodec_find_decoder(track->stream->codecpar->codec_id);
      if (!codec) {
        error = std::string("No decoder for ") + avcodec_get_name(track->stream->codecpar->codec_id);
        return false;
      }
      track->decoder.reset(avcodec_alloc_context3(codec));
      avcodec_parameters_to_context(track->decoder.get(), track->stream->codecpar);
      track->decoder->pkt_timebase = track->stream->time_base;
      track->decoder->thread_count = 1;
      if (const int result = avcodec_open2(track->decoder.get(), codec, nullptr); result < 0) {
        error = std::string("Could not start the ") + codec->name + " decoder: " + ff::errorText(result);
        return false;
      }
      source->tracks.push_back(std::move(track));
    }
    std::vector<Segment> segments = group.front()->segments;
    std::sort(segments.begin(), segments.end(),
              [](const Segment& a, const Segment& b) { return a.timelineStart < b.timelineStart; });
    if (!segments.empty()) {
      for (const TimelinePiece& piece :
           timelinePieces(segments, 0, segmentEnd(segments.back()))) {
        if (!piece.gap)
          source->pieces.push_back(
              {toSamples(piece.timelineStart), toSamples(piece.timelineEnd), toSamples(piece.sourceStart)});
      }
    }
    sources_.push_back(std::move(source));
  }
  setGains(tracks);
  return true;
}

void AudioMixer::setGains(const std::vector<AudioTrackPlan>& tracks)
{
  for (const AudioTrackPlan& plan : tracks) {
    const double volume = std::isfinite(plan.volume) ? std::clamp(plan.volume, 0.0, 2.0) : 1.0;
    for (const auto& source : sources_) {
      for (const auto& track : source->tracks) {
        if (track->streamIndex == plan.streamIndex)
          track->gain.store(plan.muted || !plan.included ? 0.0f : static_cast<float>(volume),
                            std::memory_order_relaxed);
      }
    }
  }
}

void AudioMixer::mix(int64_t at, int frames, float* stereo)
{
  std::fill(stereo, stereo + static_cast<size_t>(frames) * 2, 0.0f);
  for (const auto& source : sources_) {
    for (const SamplePiece& piece : source->pieces) {
      const int64_t from = std::max(at, piece.start);
      const int64_t to = std::min(at + frames, piece.end);
      if (from < to)
        source->mixPiece(piece.source + (from - piece.start), static_cast<int>(to - from), stereo + (from - at) * 2);
    }
  }
}

bool AudioFilter::open(const std::string& chain, std::string& error)
{
  ff::init();
  graph_.reset();
  input_ = output_ = nullptr;
  pushed_ = 0;
  if (chain.empty())
    return true;
  ff::GraphPtr graph(avfilter_graph_alloc());
  if (!graph) {
    error = "Out of memory";
    return false;
  }
  graph->nb_threads = 1;
  const std::string description = "abuffer=sample_rate=48000:sample_fmt=flt:channel_layout=stereo:time_base=1/48000," +
                                  chain +
                                  ",aformat=sample_fmts=flt:sample_rates=48000:channel_layouts=stereo,abuffersink";
  AVFilterInOut* inputs = nullptr;
  AVFilterInOut* outputs = nullptr;
  int result = avfilter_graph_parse2(graph.get(), description.c_str(), &inputs, &outputs);
  avfilter_inout_free(&inputs);
  avfilter_inout_free(&outputs);
  if (result >= 0)
    result = avfilter_graph_config(graph.get(), nullptr);
  if (result < 0) {
    error = "Could not set up audio processing: " + ff::errorText(result);
    return false;
  }
  for (unsigned i = 0; i < graph->nb_filters; i++) {
    const std::string name = graph->filters[i]->filter->name;
    if (name == "abuffer")
      input_ = graph->filters[i];
    else if (name == "abuffersink")
      output_ = graph->filters[i];
  }
  graph_ = std::move(graph);
  return true;
}

bool AudioFilter::push(const float* stereo, int frames)
{
  ff::FramePtr frame = ff::makeFrame();
  if (!frame)
    return false;
  frame->format = AV_SAMPLE_FMT_FLT;
  frame->sample_rate = kAudioRate;
  frame->nb_samples = frames;
  frame->pts = pushed_;
  frame->time_base = {1, kAudioRate};
  av_channel_layout_default(&frame->ch_layout, 2);
  if (av_frame_get_buffer(frame.get(), 0) < 0)
    return false;
  std::memcpy(frame->data[0], stereo, static_cast<size_t>(frames) * 2 * sizeof(float));
  pushed_ += frames;
  return av_buffersrc_add_frame(input_, frame.get()) >= 0;
}

bool AudioFilter::finish() { return av_buffersrc_add_frame(input_, nullptr) >= 0; }

bool AudioFilter::pull(std::vector<float>& stereo)
{
  ff::FramePtr frame = ff::makeFrame();
  for (;;) {
    const int result = av_buffersink_get_frame(output_, frame.get());
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
      return true;
    if (result < 0)
      return false;
    const auto* data = reinterpret_cast<const float*>(frame->data[0]);
    stereo.insert(stereo.end(), data, data + static_cast<size_t>(frame->nb_samples) * 2);
    av_frame_unref(frame.get());
  }
}

} // namespace shard::media
