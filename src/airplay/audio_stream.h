#pragma once

#include "common/bytes.h"
#include "net/net_stack.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace carplay {

enum class AudioCodecKind { Lpcm, Opus, AacLc };

struct AudioFormat {
    AudioCodecKind codec = AudioCodecKind::Lpcm;
    int sample_rate = 48000;
    int channels = 2;
    int stream_type = 100; // 100=MainAudio, 101=AltAudio, 102=MainHighAudio
    std::string audio_type = "media";
    int latency_ms = 0; // how late the phone expects it to be heard; 0 = not said
    bool lpcm_le = false; // false = AirPlay wired LPCM (16-bit signed BE); true = 16-bit signed LE

    static AudioFormat from_bits(uint64_t bits, int stream_type, const std::string& audio_type);
};

struct MicUplinkConfig {
    std::string audio_type;
    AudioCodecKind codec = AudioCodecKind::Lpcm;
    int sample_rate = 48000;
    int clock_rate = 48000;
    int channels = 1;
    int payload_type = 100;
    int frame_ms = 20;
    int opus_bitrate = 48000;
    Ip6Endpoint peer;
    Bytes key32;
};

class AudioStream {
public:
    using StartedCb = std::function<void(uint32_t first_sample)>;
    // `lost`: packets missing right before this one
    using PayloadCb = std::function<void(const uint8_t* payload, size_t len, uint32_t rtp_ts, int lost)>;

    AudioStream(INetStack& stack, Bytes key32, AudioFormat fmt);
    ~AudioStream();

    // Must be called on the I/O thread; returns (data_port, control_port)
    std::pair<uint16_t, uint16_t> open(StartedCb on_started, PayloadCb on_payload);
    void close();

    const AudioFormat& format() const { return fmt_; }

private:
    void on_data_udp(const Ip6Endpoint& from, const uint8_t* data, size_t len);

    INetStack& stack_;
    Bytes key_;
    AudioFormat fmt_;
    std::shared_ptr<IUdpSocket> data_sock_;
    std::shared_ptr<IUdpSocket> ctrl_sock_;
    StartedCb on_started_;
    PayloadCb on_payload_;
    bool started_ = false;
    uint64_t rx_ok_ = 0;
    uint64_t rx_err_ = 0;
    uint64_t rx_lost_ = 0; // gaps in the sequence numbers
    uint16_t next_seq_ = 0;
    int missing_ = 0;      // lost or damaged since the last good packet
    int late_ = 0;         // in a row, behind next_seq_
    uint64_t logged_lost_ = 0;
    uint64_t last_lost_log_ms_ = 0;
};

// Microphone uplink packetizer (seals PCM BE or Opus into AirPlay RTP + ChaCha20-Poly1305)
class MicPacketizer {
public:
    MicPacketizer(Bytes key32, uint8_t payload_type);
    Bytes seal(const uint8_t* payload, size_t len, uint32_t rtp_samples);
    static Bytes swap_pcm_le_to_be(const int16_t* samples, size_t count);
    // Packet length for mono LPCM: 20 ms, or 10 ms where 20 ms would not fit into one Ethernet
    // frame (48 kHz: 1920 bytes) and would be sent as IP fragments.
    static constexpr int lpcm_frame_ms(int sample_rate) { return sample_rate * 2 / 50 > 1300 ? 10 : 20; }

private:
    Bytes key_;
    uint8_t pt_ = 100;
    uint16_t seq_ = 0;
    uint32_t ts_ = 0;
    uint64_t nonce_ = 0;
};

} // namespace carplay
