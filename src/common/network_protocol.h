#pragma once

#include <cstdint>

namespace netproto {

constexpr const char *kDefaultServerAddress = "127.0.0.1:9000";
constexpr uint16_t kServerPort = 9000;
constexpr uint8_t kInputHistorySize = 20;

enum class PacketKind : uint8_t {
    Hello = 0x00,
    Spawn = 0x01,
    InputHistory = 0x02,
    PingRequest = 0x03,
    PingResponse = 0x04,
};

enum InputKeyBits : uint8_t {
    InputUp = 1 << 0,
    InputDown = 1 << 1,
    InputLeft = 1 << 2,
    InputRight = 1 << 3,
    InputAction = 1 << 4,
};

namespace type {
constexpr uint32_t kPlayer = 1;
}

#pragma pack(push, 1)
struct HelloPacket {
    PacketKind kind{PacketKind::Hello};
    uint32_t requested_type{type::kPlayer};
};

struct SpawnPacket {
    PacketKind kind{PacketKind::Spawn};
    uint32_t type_id{type::kPlayer};
    uint32_t network_id{0};
    uint32_t spawn_request_nonce{0};
    uint32_t last_processed_input_sequence{0};
    uint8_t has_last_processed_input_sequence{0};
    float x{0.0f};
    float y{0.0f};
};

struct InputSample {
    uint32_t sequence{0};
    uint8_t keys{0};
    float aim_x{0.0f};
    float aim_y{0.0f};
};

struct InputHistoryPacket {
    PacketKind kind{PacketKind::InputHistory};
    uint8_t count{0};
    InputSample samples[kInputHistorySize]{};
};

struct PingRequestPacket {
    PacketKind kind{PacketKind::PingRequest};
    uint32_t id{0};
    uint64_t t0{0};
};

struct PingResponsePacket {
    PacketKind kind{PacketKind::PingResponse};
    uint32_t id{0};
    uint64_t t0{0};
    uint64_t t1{0};
};
#pragma pack(pop)

}
