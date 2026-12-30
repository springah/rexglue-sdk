/**
 * The samples an XMA context hands to the title, against FFmpeg's own output for the
 * same frames. A program of its own: it needs a guest memory, and links FFmpeg itself.
 * No runtime is started and no sound device is opened.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <rex/audio/xma/context.h>
#include <rex/logging.h>
#include <rex/system/xmemory.h>

extern "C" {
#include "libavcodec/avcodec.h"
}

using rex::audio::XMA_CONTEXT_DATA;
using rex::audio::XmaContext;

namespace {

constexpr size_t kFrameSamples = XmaContext::kSamplesPerFrame;
constexpr size_t kBlockSamples = XmaContext::kOutputBytesPerBlock / sizeof(int16_t);
// How far the decoder's output runs ahead of the title's sample numbers.
constexpr size_t kStartPadding = 192;

struct Frame {
  uint32_t bits;
  std::array<uint8_t, 11> data;
};

// Mono frames: the length in the first 15 bits, "more frames follow" in the last one.
// Zeros but for the length are silence; the other one is noise the decoder takes.
constexpr Frame kSilence = {31, {0x00, 0x3E}};
constexpr Frame kNoise = {88, {0x00, 0xB0, 0xA6, 0x57, 0x66, 0x52, 0xCE, 0x61, 0xC4, 0x61, 0xFE}};

// One the decoder gives nothing for.
constexpr Frame kBroken = {88, {0x00, 0xB1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE}};

void PutBit(uint8_t* data, uint32_t offset, bool value) {
  const auto mask = static_cast<uint8_t>(0x80u >> (offset & 7));
  data[offset >> 3] =
      static_cast<uint8_t>(value ? (data[offset >> 3] | mask) : (data[offset >> 3] & ~mask));
}

// One packet with the frames after each other; the offset of each frame in bits.
struct Packet {
  std::array<uint8_t, XmaContext::kBytesPerPacket> data{};
  std::vector<uint32_t> offsets;

  explicit Packet(const std::vector<Frame>& frames) {
    uint32_t at = XmaContext::kBitsPerPacketHeader;
    for (size_t i = 0; i < frames.size(); ++i) {
      offsets.push_back(at);
      for (uint32_t bit = 0; bit < frames[i].bits; ++bit) {
        PutBit(data.data(), at + bit, (frames[i].data[bit >> 3] >> (7 - (bit & 7))) & 1);
      }
      at += frames[i].bits;
      PutBit(data.data(), at - 1, i + 1 < frames.size());
    }
  }
};

// What FFmpeg makes of the frames, one after the other, in the context's sample format.
std::vector<int16_t> Reference(const std::vector<Frame>& frames) {
  std::vector<int16_t> samples;
  auto* codec = avcodec_find_decoder(AV_CODEC_ID_XMAFRAMES);
  REQUIRE(codec != nullptr);
  auto* context = avcodec_alloc_context3(codec);
  context->sample_rate = 48000;
  context->channels = 1;
  context->flags2 |= AV_CODEC_FLAG2_SKIP_MANUAL;
  REQUIRE(avcodec_open2(context, codec, nullptr) >= 0);
  auto* packet = av_packet_alloc();
  auto* decoded = av_frame_alloc();
  for (const Frame& frame : frames) {
    std::array<uint8_t, 1 + 11 + AV_INPUT_BUFFER_PADDING_SIZE> data{};
    std::copy(frame.data.begin(), frame.data.end(), data.begin() + 1);
    packet->data = data.data();
    packet->size = static_cast<int>(1 + (frame.bits + 7) / 8);
    data[0] = static_cast<uint8_t>((packet->size * 8 - 8 - frame.bits) << 2);
    REQUIRE(avcodec_send_packet(context, packet) >= 0);
    REQUIRE(avcodec_receive_frame(context, decoded) >= 0);
    const auto* values = reinterpret_cast<const float*>(decoded->data[0]);
    for (size_t i = 0; i < kFrameSamples; ++i) {
      samples.push_back(
          static_cast<int16_t>(std::lrintf(std::clamp(values[i] * 32767.0f, -32768.0f, 32767.0f))));
    }
  }
  packet->data = nullptr;
  packet->size = 0;
  av_packet_free(&packet);
  av_frame_free(&decoded);
  avcodec_free_context(&context);
  return samples;
}

rex::memory::Memory& GuestMemory() {
  static rex::memory::Memory memory;
  static const bool ready = [] {
    rex::InitLogging();
    return memory.Initialize();
  }();
  REQUIRE(ready);
  return memory;
}

uint32_t AllocPhysical(uint32_t size) {
  uint32_t address = 0;
  auto* heap = GuestMemory().LookupHeapByType(true, 4096);
  REQUIRE(heap->Alloc(
      size, 4096, rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
      rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite, false, &address));
  return address;
}

struct Loop {
  uint32_t start = 0;
  uint32_t end = 0;
  uint32_t count = 0;
  uint32_t subframe_end = 0;
  uint32_t subframe_skip = 0;
};

// A context, and the title's side of it: hands over a packet and reads what comes out.
class Voice {
 public:
  Voice() {
    std::memset(memory_.TranslateVirtual(context_address_), 0, sizeof(XMA_CONTEXT_DATA));
    REQUIRE(context_.Setup(0, &memory_, context_address_) == 0);
    context_.set_is_allocated(true);
  }

  XMA_CONTEXT_DATA data() { return XMA_CONTEXT_DATA(memory_.TranslateVirtual(context_address_)); }

  void Recycle() {
    context_.Release();
    context_.set_is_allocated(true);
  }

  // What a title does to a voice it uses again: zeroes the chip's work buffer, and later hands
  // over new buffers. The context is neither released nor cleared.
  void ZeroWorkBuffer() { std::memset(memory_.TranslateVirtual(work_address_), 0, 256); }

  void Start(const Packet& packet, const Loop& loop = {}) {
    std::memcpy(memory_.TranslateVirtual(input_address_), packet.data.data(), packet.data.size());
    std::memset(memory_.TranslateVirtual(output_address_), 0x5A,
                kBlocks * XmaContext::kOutputBytesPerBlock);
    XMA_CONTEXT_DATA data = this->data();
    data.input_buffer_0_ptr = memory_.GetPhysicalAddress(input_address_);
    data.input_buffer_0_packet_count = 1;
    data.input_buffer_0_valid = 1;
    data.input_buffer_read_offset = XmaContext::kBitsPerPacketHeader;
    data.current_buffer = 0;
    data.output_buffer_ptr = memory_.GetPhysicalAddress(output_address_);
    data.output_buffer_read_offset = 0;
    data.output_buffer_write_offset = 0;
    data.work_buffer_ptr = memory_.GetPhysicalAddress(work_address_);
    data.output_buffer_block_count = kBlocks;
    data.output_buffer_valid = 1;
    data.subframe_decode_count = 4;
    data.sample_rate = 3;
    data.loop_start = loop.start;
    data.loop_end = loop.end;
    data.loop_count = loop.count;
    data.loop_subframe_end = loop.subframe_end;
    data.loop_subframe_skip = loop.subframe_skip;
    data.Store(memory_.TranslateVirtual(context_address_));
  }

  void SetSampleRate(uint32_t sample_rate) {
    XMA_CONTEXT_DATA data = this->data();
    data.sample_rate = sample_rate;
    data.Store(memory_.TranslateVirtual(context_address_));
  }

  void SetReadOffset(uint32_t offset) {
    XMA_CONTEXT_DATA data = this->data();
    data.input_buffer_read_offset = offset;
    data.Store(memory_.TranslateVirtual(context_address_));
  }

  void SetOutputBlocks(uint32_t blocks) {
    XMA_CONTEXT_DATA data = this->data();
    data.output_buffer_block_count = blocks;
    data.Store(memory_.TranslateVirtual(context_address_));
  }

  void Work() {
    context_.Enable();
    REQUIRE(context_.Work());
  }

  // Works until nothing more comes.
  std::vector<int16_t> Play() {
    std::vector<int16_t> samples;
    for (int idle = 0; idle < 4;) {
      Work();
      XMA_CONTEXT_DATA data = this->data();
      const uint32_t read = data.output_buffer_read_offset;
      const uint32_t write = data.output_buffer_write_offset;
      const uint32_t blocks = (write + kBlocks - read) % kBlocks;
      idle = blocks ? 0 : idle + 1;
      const uint8_t* output = memory_.TranslateVirtual(output_address_);
      for (uint32_t i = 0; i < blocks; ++i) {
        const uint8_t* block = output + ((read + i) % kBlocks) * XmaContext::kOutputBytesPerBlock;
        for (size_t sample = 0; sample < kBlockSamples; ++sample) {
          samples.push_back(static_cast<int16_t>((block[sample * 2] << 8) | block[sample * 2 + 1]));
        }
      }
      data.output_buffer_read_offset = write;
      data.output_buffer_valid = 1;
      data.Store(memory_.TranslateVirtual(context_address_));
      REQUIRE(samples.size() < 100 * kFrameSamples);
    }
    return samples;
  }

 private:
  // No multiple of the four blocks of a frame: the buffer never fills to the last one, where
  // its read and write offsets would be the same as when it is empty.
  static constexpr uint32_t kBlocks = 15;

  rex::memory::Memory& memory_ = GuestMemory();
  uint32_t context_address_ = AllocPhysical(4096);
  uint32_t input_address_ = AllocPhysical(4096);
  uint32_t output_address_ = AllocPhysical(4096);
  uint32_t work_address_ = AllocPhysical(4096);
  XmaContext context_;
};

bool Same(std::span<const int16_t> a, std::span<const int16_t> b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [](int x, int y) { return std::abs(x - y) <= 1; });
}

int Peak(std::span<const int16_t> samples) {
  int peak = 0;
  for (int sample : samples) {
    peak = std::max(peak, std::abs(sample));
  }
  return peak;
}

}  // namespace

TEST_CASE("xma: the decoder's start padding is not handed to the title", "[xma]") {
  const std::vector<Frame> frames = {kNoise, kSilence, kNoise, kNoise, kSilence, kSilence};
  Voice voice;
  voice.Start(Packet(frames));
  const std::vector<int16_t> played = voice.Play();
  const std::vector<int16_t> reference = Reference(frames);

  // The last frame waits for a next one that does not come.
  REQUIRE(played.size() == (frames.size() - 1) * kFrameSamples);
  CHECK(Peak(played) > 1000);
  CHECK(Same(played, std::span(reference).subspan(kStartPadding, played.size())));
}

TEST_CASE("xma: the last 192 samples of a loop are heard", "[xma]") {
  const std::vector<Frame> frames = {kSilence, kSilence, kSilence, kSilence,
                                     kSilence, kNoise,   kSilence, kSilence};
  const Packet packet(frames);
  constexpr size_t kLoopStart = 2;
  constexpr size_t kLoopEnd = 5;
  // Once round, from a warm-up frame that is not heard itself.
  Voice voice;
  voice.Start(packet, {.start = packet.offsets[kLoopStart],
                       .end = packet.offsets[kLoopEnd],
                       .count = 1,
                       .subframe_end = 3,
                       .subframe_skip = 4});
  const std::vector<int16_t> played = voice.Play();

  std::vector<Frame> order(frames.begin(), frames.begin() + kLoopEnd + 1);
  order.insert(order.end(), frames.begin() + kLoopStart, frames.end());
  std::vector<int16_t> expected = Reference(order);
  expected.erase(expected.begin(), expected.begin() + kStartPadding);
  expected.resize((order.size() - 1) * kFrameSamples);
  const auto warm_up = expected.begin() + (kLoopEnd + 1) * kFrameSamples;
  expected.erase(warm_up, warm_up + kFrameSamples);

  REQUIRE(played.size() == expected.size());
  CHECK(Same(played, expected));
  const size_t loop_end = (kLoopEnd + 1) * kFrameSamples;
  CHECK(Peak(std::span(played).subspan(loop_end - kStartPadding, kStartPadding)) > 1000);
}

TEST_CASE("xma: a loop that ends inside a frame plays up to that subframe", "[xma]") {
  const std::vector<Frame> frames = {kNoise, kNoise, kNoise, kNoise, kNoise, kNoise};
  const Packet packet(frames);
  Voice voice;
  voice.Start(packet, {.start = packet.offsets[1],
                       .end = packet.offsets[3],
                       .count = 1,
                       .subframe_end = 1,
                       .subframe_skip = 2});
  // Frames 0 to 2, two subframes of 3, two of 1, then 2 to 4; the last one waits.
  CHECK(voice.Play().size() == 7 * kFrameSamples);
}

TEST_CASE("xma: nothing of the last sound is left in a recycled context", "[xma]") {
  Voice voice;
  voice.Start(Packet({kNoise, kNoise, kNoise}));
  REQUIRE(Peak(voice.Play()) > 1000);

  voice.Recycle();
  voice.Start(Packet({kSilence, kSilence, kSilence}));
  const std::vector<int16_t> played = voice.Play();
  CHECK(played.size() == 2 * kFrameSamples);
  CHECK(Peak(played) == 0);
}

TEST_CASE("xma: nothing of the last sound is left when the title zeroes the work buffer", "[xma]") {
  Voice voice;
  voice.ZeroWorkBuffer();
  voice.Start(Packet({kNoise, kNoise, kNoise}));
  REQUIRE(Peak(voice.Play()) > 1000);

  voice.ZeroWorkBuffer();
  voice.Start(Packet({kSilence, kSilence, kSilence}));
  const std::vector<int16_t> played = voice.Play();
  CHECK(played.size() == 2 * kFrameSamples);
  CHECK(Peak(played) == 0);
}

TEST_CASE("xma: a loop left in the middle does not cut the next sound", "[xma]") {
  // One Work takes the four frames up to the loop's end: the end's limit and the skip at the
  // loop's start are still to come, and samples are left over.
  const Packet looped({kNoise, kNoise, kNoise, kNoise, kNoise});
  Voice voice;
  voice.ZeroWorkBuffer();
  voice.Start(looped, {.start = looped.offsets[1],
                       .end = looped.offsets[3],
                       .count = 255,
                       .subframe_end = 1,
                       .subframe_skip = 2});
  voice.Work();
  REQUIRE(voice.data().input_buffer_read_offset == looped.offsets[1]);

  voice.ZeroWorkBuffer();
  const std::vector<Frame> frames = {kSilence, kNoise, kSilence, kSilence};
  voice.Start(Packet(frames));
  const std::vector<int16_t> played = voice.Play();
  const std::vector<int16_t> reference = Reference(frames);
  REQUIRE(played.size() == (frames.size() - 1) * kFrameSamples);
  CHECK(Same(played, std::span(reference).subspan(kStartPadding, played.size())));
}

TEST_CASE("xma: a sound handed over in parts goes on without a gap", "[xma]") {
  // The title leaves the work buffer alone between two packets of one sound.
  const std::vector<Frame> first = {kNoise, kSilence, kNoise};
  const std::vector<Frame> second = {kNoise, kSilence, kSilence};
  Voice voice;
  voice.ZeroWorkBuffer();
  voice.Start(Packet(first));
  std::vector<int16_t> played = voice.Play();
  voice.Start(Packet(second));
  const std::vector<int16_t> rest = voice.Play();
  played.insert(played.end(), rest.begin(), rest.end());

  std::vector<Frame> all = first;
  all.insert(all.end(), second.begin(), second.end());
  const std::vector<int16_t> reference = Reference(all);
  REQUIRE(played.size() == (all.size() - 1) * kFrameSamples);
  CHECK(Same(played, std::span(reference).subspan(kStartPadding, played.size())));
}

TEST_CASE("xma: an output buffer nothing was written to is not a full one", "[xma]") {
  Voice voice;
  SECTION("the first frame of a sound") {
    voice.Start(Packet({kSilence}));
  }
  SECTION("a frame that does not decode") {
    voice.Start(Packet({kBroken}));
  }
  SECTION("a frame that does not decode, in mid-sound") {
    voice.Start(Packet({kNoise, kNoise, kNoise}));
    voice.Play();
    voice.Start(Packet({kBroken}));
  }
  SECTION("a packet with no frame") {
    voice.Start(Packet({}));
  }
  SECTION("another sample rate in mid-sound") {
    voice.Start(Packet({kNoise, kNoise, kNoise}));
    voice.Play();
    voice.Start(Packet({kNoise}));
    voice.SetSampleRate(2);
  }
  SECTION("no input") {
    voice.Start(Packet({kSilence}));
    voice.Work();
  }
  voice.Work();
  const XMA_CONTEXT_DATA data = voice.data();
  CHECK(data.input_buffer_0_valid == 0);
  CHECK(data.output_buffer_write_offset == 0);
  CHECK(data.output_buffer_valid == 1);
}

TEST_CASE("xma: an endless loop of two frames fills the output buffer", "[xma]") {
  // The least a loop can hold: a warm-up frame and one that is heard.
  const Packet packet({kNoise, kNoise});
  Voice voice;
  voice.Start(packet, {.start = packet.offsets[0],
                       .end = packet.offsets[1],
                       .count = 255,
                       .subframe_end = 3,
                       .subframe_skip = 4});
  voice.Work();
  CHECK(voice.data().output_buffer_write_offset == 12);
  CHECK(voice.data().loop_count == 255);
}

TEST_CASE("xma: damaged input that gives no samples does not hold up the title", "[xma]") {
  Voice voice;
  SECTION("an endless loop with a frame that does not decode") {
    const Packet packet({kNoise, kBroken});
    voice.Start(
        packet,
        {.start = packet.offsets[0], .end = packet.offsets[1], .count = 255, .subframe_end = 3});
  }
  SECTION("an endless loop of one frame that is skipped whole") {
    const Packet packet({kNoise});
    voice.Start(packet, {.start = packet.offsets[0],
                         .end = packet.offsets[0],
                         .count = 255,
                         .subframe_end = 3,
                         .subframe_skip = 4});
  }
  SECTION("a read offset past the end of the input") {
    voice.Start(Packet({kNoise}));
    voice.SetReadOffset(2 * XmaContext::kBitsPerPacket);
  }
  // That it comes back is the test.
  voice.Work();
  voice.Work();
  CHECK(voice.data().output_buffer_valid == 1);

  voice.Recycle();
  voice.Start(Packet({kNoise, kNoise, kNoise}));
  CHECK(voice.Play().size() == 2 * kFrameSamples);
}

TEST_CASE("xma: an output buffer that was filled to the last block is a full one", "[xma]") {
  Voice voice;
  voice.Start(Packet({kNoise, kNoise, kNoise, kNoise, kNoise, kNoise}));
  voice.SetOutputBlocks(12);
  voice.Work();
  CHECK(voice.data().output_buffer_write_offset == 0);
  CHECK(voice.data().output_buffer_valid == 0);
}
