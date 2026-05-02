#ifndef NETWORK_MANAGER_H
#define NETWORK_MANAGER_H

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <array>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>
#include <string>

#include "../../common/network_protocol.h"

struct GameSocket;

namespace godot {

struct RemoteSnapshot {
    Vector2 position{0.0f, 0.0f};
    double received_at_seconds{0.0};
};

struct RemoteSnapshotHistory {
    std::array<RemoteSnapshot, 3> snapshots{};
    uint8_t count{0};
};

class NetworkManager : public Node {
    GDCLASS(NetworkManager, Node)

private:
    GameSocket* socket;
    std::unordered_map<uint32_t, Node*> network_to_node;
    std::unordered_map<uint32_t, RemoteSnapshotHistory> remote_snapshot_history;
    std::unordered_set<uint32_t> interpolation_ready_logged;

    bool is_connected;
    std::string server_address;

    uint8_t receive_buffer[1024];
    char sender_buffer[64];

    Node* local_actor{nullptr};
    uint32_t local_network_id{0};
    uint32_t local_spawn_nonce{0};
    bool pending_local_spawn{false};
    Vector2 local_spawn_position{0.0f, 0.0f};
    double spawn_retry_elapsed_seconds{0.0};
    double interpolation_back_time_seconds{0.05};

    uint32_t next_input_sequence{0};
    netproto::InputSample input_history[netproto::kInputHistorySize]{};
    uint8_t input_history_count{0};
    double input_send_elapsed_seconds{0.0};
    uint32_t last_server_ack_sequence{0};
    bool has_server_ack_sequence{false};

    double ping_elapsed_seconds{0.0};
    uint32_t next_ping_id{0};
    uint64_t last_rtt_ms{0};
    bool has_rtt_sample{false};

    static uint64_t now_ms();
    static double now_seconds();
    uint8_t collect_input_keys() const;
    Vector2 apply_input_to_position(const Vector2& start_position, uint8_t keys) const;
    void apply_local_input(uint8_t keys);
    void reconcile_local_actor(const netproto::SpawnPacket& spawn);
    void send_spawn_request();
    void send_input_history();
    void send_ping();
    void handle_ping_response(const uint8_t* data, int32_t size);
    void push_remote_snapshot(uint32_t network_id, const Vector2& position);
    void interpolate_remote_actors();

protected:
    static void _bind_methods();

public:
    NetworkManager();
    ~NetworkManager();

    void _ready() override;
    void _process(double delta) override;
    void _physics_process(double delta) override;

    void connect_to_server(const String& address);
    void disconnect_from_server();
    void set_local_actor(Node* actor);

    void poll_network();
    void handle_spawn_packet(const uint8_t* data, int32_t size);

    int64_t get_last_rtt_ms() const;
    bool get_is_connected() const;
};

}

#endif
