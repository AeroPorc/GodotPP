#include "network_manager.h"
#include "../../../build/_deps/snl-src/snl/include/snl.h"
#include "../../common/network_protocol.h"

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/classes/node2d.hpp>
#include <godot_cpp/classes/character_body2d.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/core/math.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/string.hpp>
#include <algorithm>
#include <chrono>
#include <cstring>

using namespace godot;

double NetworkManager::now_seconds() {
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(now.time_since_epoch()).count();
}

void NetworkManager::_bind_methods() {
    ClassDB::bind_method(D_METHOD("connect_to_server", "address"), &NetworkManager::connect_to_server);
    ClassDB::bind_method(D_METHOD("disconnect_from_server"), &NetworkManager::disconnect_from_server);
    ClassDB::bind_method(D_METHOD("set_local_actor", "actor"), &NetworkManager::set_local_actor);
    ClassDB::bind_method(D_METHOD("get_last_rtt_ms"), &NetworkManager::get_last_rtt_ms);
    ClassDB::bind_method(D_METHOD("get_is_connected"), &NetworkManager::get_is_connected);
}

NetworkManager::NetworkManager()
    : socket(nullptr), is_connected(false) {
    UtilityFunctions::print("[NetworkManager] Constructor called");
}

NetworkManager::~NetworkManager() {
    if (socket) {
        net_socket_destroy(socket);
        socket = nullptr;
    }
}

uint64_t NetworkManager::now_ms() {
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
}

void NetworkManager::_ready() {
    UtilityFunctions::print("[NetworkManager] Ready - Network system initialised");

    if (!local_actor) {
        if (Node* parent = get_parent()) {
            if (Node* candidate = parent->get_node_or_null(NodePath("LocalPlayer"))) {
                set_local_actor(candidate);
            }
        }
    }
}

void NetworkManager::_process(double delta) {
    if (is_connected && socket) {
        poll_network();
        interpolate_remote_actors();

        ping_elapsed_seconds += delta;
        if (ping_elapsed_seconds >= 1.0) {
            ping_elapsed_seconds = 0.0;
            send_ping();
        }
    }
}

void NetworkManager::_physics_process(double delta) {
    if (!is_connected || !socket) {
        return;
    }

    if (pending_local_spawn && local_network_id == 0) {
        spawn_retry_elapsed_seconds += delta;
        if (spawn_retry_elapsed_seconds >= 0.25) {
            spawn_retry_elapsed_seconds = 0.0;
            send_spawn_request();
        }
    }

    input_send_elapsed_seconds += delta;
    constexpr double kInputSendIntervalSeconds = 1.0 / 60.0;
    while (input_send_elapsed_seconds >= kInputSendIntervalSeconds) {
        input_send_elapsed_seconds -= kInputSendIntervalSeconds;
        send_input_history();
    }
}

void NetworkManager::connect_to_server(const String& address) {
    if (is_connected) {
        UtilityFunctions::print("[NetworkManager] Already connected");
        return;
    }

    UtilityFunctions::print("[NetworkManager] Connecting to: ", address);

    // Create socket
    socket = net_socket_create("0.0.0.0:0");
    if (!socket) {
        UtilityFunctions::print("[NetworkManager] ERROR: Failed to create socket");
        return;
    }

    CharString addr_str = address.utf8();
    server_address = addr_str.get_data();
    is_connected = true;
    ping_elapsed_seconds = 0.0;
    next_ping_id = 0;
    next_input_sequence = 0;
    input_history_count = 0;
    input_send_elapsed_seconds = 0.0;
    has_server_ack_sequence = false;
    last_server_ack_sequence = 0;
    local_network_id = 0;
    pending_local_spawn = false;
    local_spawn_nonce = 0;
    spawn_retry_elapsed_seconds = 0.0;

    // Send HELLO packet
    netproto::HelloPacket hello;
    hello.kind = netproto::PacketKind::Hello;
    hello.requested_type = netproto::type::kPlayer;

    int32_t sent = net_socket_send(socket, server_address.c_str(),
                                    reinterpret_cast<const uint8_t*>(&hello),
                                    sizeof(hello));

    if (sent > 0) {
        UtilityFunctions::print("[NetworkManager] HELLO sent (", sent, " bytes)");
    } else {
        UtilityFunctions::print("[NetworkManager] ERROR: Failed to send HELLO");
        disconnect_from_server();
        return;
    }

    // Send initial position
    if (!local_actor) {
        UtilityFunctions::print("[NetworkManager] WARNING: No local actor set");
        return;
    }

    Node2D* node2d = Object::cast_to<Node2D>(local_actor);
    if (!node2d) {
        UtilityFunctions::print("[NetworkManager] WARNING: Local actor is not a Node2D");
        return;
    }

    local_spawn_position = node2d->get_position();

    local_spawn_nonce = static_cast<uint32_t>((now_ms() ^ reinterpret_cast<uintptr_t>(this)) & 0xFFFFFFFFu);
    if (local_spawn_nonce == 0) {
        local_spawn_nonce = 1;
    }
    pending_local_spawn = true;
    spawn_retry_elapsed_seconds = 0.0;
    send_spawn_request();
}

void NetworkManager::send_spawn_request() {
    if (!socket || server_address.empty() || !pending_local_spawn || local_spawn_nonce == 0) {
        return;
    }

    netproto::SpawnPacket spawn{};
    spawn.kind = netproto::PacketKind::Spawn;
    spawn.type_id = netproto::type::kPlayer;
    spawn.network_id = 0;
    spawn.spawn_request_nonce = local_spawn_nonce;
    spawn.x = local_spawn_position.x;
    spawn.y = local_spawn_position.y;

    int32_t spawn_sent = net_socket_send(socket, server_address.c_str(),
                                         reinterpret_cast<const uint8_t*>(&spawn),
                                         sizeof(spawn));

    if (spawn_sent <= 0) {
        UtilityFunctions::print("[NetworkManager] ERROR: Failed to send SPAWN request");
        return;
    }

    UtilityFunctions::print("[NetworkManager] Sent SPAWN request nonce=",
                            static_cast<int64_t>(local_spawn_nonce),
                            " pos=(", spawn.x, ", ", spawn.y, ")");
}

void NetworkManager::disconnect_from_server() {
    if (socket) {
        net_socket_destroy(socket);
        socket = nullptr;
    }
    is_connected = false;
    server_address.clear();
    network_to_node.clear();
    remote_snapshot_history.clear();
    interpolation_ready_logged.clear();
    local_network_id = 0;
    local_spawn_nonce = 0;
    pending_local_spawn = false;
    spawn_retry_elapsed_seconds = 0.0;
    input_history_count = 0;
    input_send_elapsed_seconds = 0.0;
    has_server_ack_sequence = false;
    last_server_ack_sequence = 0;
    UtilityFunctions::print("[NetworkManager] Disconnected from server");
}

uint8_t NetworkManager::collect_input_keys() const {
    const Input* input = Input::get_singleton();
    if (!input) {
        return 0;
    }

    uint8_t keys = 0;
    if (input->is_key_pressed(Key::KEY_W) || input->is_key_pressed(Key::KEY_UP)) {
        keys |= netproto::InputUp;
    }
    if (input->is_key_pressed(Key::KEY_S) || input->is_key_pressed(Key::KEY_DOWN)) {
        keys |= netproto::InputDown;
    }
    if (input->is_key_pressed(Key::KEY_A) || input->is_key_pressed(Key::KEY_LEFT)) {
        keys |= netproto::InputLeft;
    }
    if (input->is_key_pressed(Key::KEY_D) || input->is_key_pressed(Key::KEY_RIGHT)) {
        keys |= netproto::InputRight;
    }
    if (input->is_mouse_button_pressed(MouseButton::MOUSE_BUTTON_LEFT) || input->is_key_pressed(Key::KEY_SPACE)) {
        keys |= netproto::InputAction;
    }

    return keys;
}

void NetworkManager::apply_local_input(uint8_t keys) {
    if (!local_actor || local_network_id == 0) {
        return;
    }

    if (auto* body = Object::cast_to<CharacterBody2D>(local_actor)) {
        constexpr float kLocalTickRate = 60.0f;
        constexpr float kInputStep = 2.0f;
        constexpr float kPlayerSpeed = kInputStep * kLocalTickRate;

        Vector2 direction(0.0f, 0.0f);
        if ((keys & netproto::InputUp) != 0) {
            direction.y -= 1.0f;
        }
        if ((keys & netproto::InputDown) != 0) {
            direction.y += 1.0f;
        }
        if ((keys & netproto::InputLeft) != 0) {
            direction.x -= 1.0f;
        }
        if ((keys & netproto::InputRight) != 0) {
            direction.x += 1.0f;
        }

        body->set_velocity(direction * kPlayerSpeed);
        body->move_and_slide();
        return;
    }

    auto node2d = Object::cast_to<Node2D>(local_actor);
    if (!node2d) {
        return;
    }

    node2d->set_position(apply_input_to_position(node2d->get_position(), keys));
}

Vector2 NetworkManager::apply_input_to_position(const Vector2& start_position, uint8_t keys) const {
    constexpr float kInputStep = 2.0f;
    Vector2 position = start_position;

    if ((keys & netproto::InputUp) != 0) {
        position.y -= kInputStep;
    }
    if ((keys & netproto::InputDown) != 0) {
        position.y += kInputStep;
    }
    if ((keys & netproto::InputLeft) != 0) {
        position.x -= kInputStep;
    }
    if ((keys & netproto::InputRight) != 0) {
        position.x += kInputStep;
    }

    return position;
}

void NetworkManager::reconcile_local_actor(const netproto::SpawnPacket& spawn) {
    if (!local_actor || spawn.network_id != local_network_id || local_network_id == 0) {
        return;
    }

    Node2D* node2d = Object::cast_to<Node2D>(local_actor);
    if (!node2d) {
        return;
    }

    Vector2 reconciled_position(spawn.x, spawn.y);

    if (spawn.has_last_processed_input_sequence != 0) {
        last_server_ack_sequence = spawn.last_processed_input_sequence;
        has_server_ack_sequence = true;
    }

    if (has_server_ack_sequence && input_history_count > 0) {
        const uint32_t oldest_available_sequence = next_input_sequence - input_history_count;
        uint32_t replay_sequence = last_server_ack_sequence + 1;
        if (replay_sequence < oldest_available_sequence) {
            replay_sequence = oldest_available_sequence;
        }

        for (uint32_t seq = replay_sequence; seq < next_input_sequence; ++seq) {
            const netproto::InputSample& sample = input_history[seq % netproto::kInputHistorySize];
            reconciled_position = apply_input_to_position(reconciled_position, sample.keys);
        }
    }

    const Vector2 current_position = node2d->get_position();
    const float correction_error = current_position.distance_to(reconciled_position);
    if (correction_error > 24.0f) {
        node2d->set_position(reconciled_position);
        if (auto* body = Object::cast_to<CharacterBody2D>(local_actor)) {
            body->set_velocity(Vector2(0.0f, 0.0f));
        }
        return;
    }

    if (correction_error > 0.01f) {
        node2d->set_position(current_position.lerp(reconciled_position, 0.5f));
    }
}

void NetworkManager::send_input_history() {
    if (!socket || server_address.empty()) {
        return;
    }

    const uint8_t keys = collect_input_keys();
    apply_local_input(keys);
    const uint32_t slot = next_input_sequence % netproto::kInputHistorySize;

    input_history[slot].sequence = next_input_sequence;
    input_history[slot].keys = keys;
    input_history[slot].aim_x = 0.0f;
    input_history[slot].aim_y = 0.0f;

    if (input_history_count < netproto::kInputHistorySize) {
        input_history_count++;
    }
    next_input_sequence++;

    netproto::InputHistoryPacket packet{};
    packet.kind = netproto::PacketKind::InputHistory;
    constexpr uint8_t kInputsPerPacket = 5;
    const uint8_t samples_to_send = std::min<uint8_t>(input_history_count, kInputsPerPacket);
    packet.count = samples_to_send;

    const uint32_t newest_sequence = next_input_sequence - 1;
    const uint32_t oldest_sequence = newest_sequence - (samples_to_send - 1);
    for (uint8_t i = 0; i < samples_to_send; ++i) {
        const uint32_t seq = oldest_sequence + i;
        packet.samples[i] = input_history[seq % netproto::kInputHistorySize];
    }

    net_socket_send(socket, server_address.c_str(),
                    reinterpret_cast<const uint8_t*>(&packet),
                    sizeof(packet));
}

void NetworkManager::send_ping() {
    if (!socket || server_address.empty()) {
        return;
    }

    netproto::PingRequestPacket ping{};
    ping.kind = netproto::PacketKind::PingRequest;
    ping.id = next_ping_id++;
    ping.t0 = now_ms();

    net_socket_send(socket, server_address.c_str(),
                    reinterpret_cast<const uint8_t*>(&ping),
                    sizeof(ping));
}

void NetworkManager::poll_network() {
    if (!socket) {
        return;
    }

    constexpr int kMaxPacketsPerFrame = 256;
    for (int i = 0; i < kMaxPacketsPerFrame; ++i) {
        int32_t bytes_received = net_socket_poll(socket, receive_buffer,
                                                 sizeof(receive_buffer),
                                                 sender_buffer, sizeof(sender_buffer));

        if (bytes_received <= 0) {
            if (bytes_received < 0) {
                UtilityFunctions::print("[NetworkManager] ERROR: Poll failed: ", bytes_received);
            }
            break;
        }

        if (bytes_received < 1) {
            continue;
        }

        netproto::PacketKind kind = static_cast<netproto::PacketKind>(receive_buffer[0]);

        switch (kind) {
            case netproto::PacketKind::Spawn:
                handle_spawn_packet(receive_buffer, bytes_received);
                break;
            case netproto::PacketKind::Hello:
                UtilityFunctions::print("[NetworkManager] Received HELLO response");
                break;
            case netproto::PacketKind::PingResponse:
                handle_ping_response(receive_buffer, bytes_received);
                break;
            default:
                UtilityFunctions::print("[NetworkManager] Unknown packet type: ", static_cast<int>(kind));
                break;
        }
    }
}

void NetworkManager::handle_ping_response(const uint8_t* data, int32_t size) {
    if (size < static_cast<int32_t>(sizeof(netproto::PingResponsePacket))) {
        UtilityFunctions::print("[NetworkManager] ERROR: PING response too small");
        return;
    }

    netproto::PingResponsePacket response{};
    std::memcpy(&response, data, sizeof(response));

    const uint64_t t2 = now_ms();
    if (t2 < response.t0) {
        return;
    }

    last_rtt_ms = t2 - response.t0;
    has_rtt_sample = true;

    UtilityFunctions::print("[Ping #", static_cast<int64_t>(response.id), "] RTT = ", static_cast<int64_t>(last_rtt_ms), " ms");
}

void NetworkManager::handle_spawn_packet(const uint8_t* data, int32_t size) {
    if (size < sizeof(netproto::SpawnPacket)) {
        UtilityFunctions::print("[NetworkManager] ERROR: SPAWN packet too small");
        return;
    }

    netproto::SpawnPacket spawn;
    std::memcpy(&spawn, data, sizeof(spawn));

    UtilityFunctions::print("[NetworkManager] SPAWN: ID=", spawn.network_id,
                            " nonce=", static_cast<int64_t>(spawn.spawn_request_nonce),
                            " Pos=(", spawn.x, ", ", spawn.y, ")");

    if (pending_local_spawn && local_actor && local_network_id == 0 &&
        spawn.spawn_request_nonce == local_spawn_nonce && local_spawn_nonce != 0) {
        auto existing_local_it = network_to_node.find(spawn.network_id);
        if (existing_local_it != network_to_node.end() && existing_local_it->second != local_actor) {
            existing_local_it->second->queue_free();
            remote_snapshot_history.erase(spawn.network_id);
            interpolation_ready_logged.erase(spawn.network_id);
        }

        if (Node2D* node2d = Object::cast_to<Node2D>(local_actor)) {
            node2d->set_position(Vector2(spawn.x, spawn.y));
            if (auto* body = Object::cast_to<CharacterBody2D>(local_actor)) {
                body->set_velocity(Vector2(0.0f, 0.0f));
            }
        }
        local_network_id = spawn.network_id;
        network_to_node[spawn.network_id] = local_actor;
        pending_local_spawn = false;
        has_server_ack_sequence = false;
        last_server_ack_sequence = 0;
        UtilityFunctions::print("[NetworkManager] + Local actor bound to ID=", spawn.network_id,
                                " using nonce=", static_cast<int64_t>(local_spawn_nonce));
        return;
    }

    auto it = network_to_node.find(spawn.network_id);
    if (it != network_to_node.end()) {
        if (spawn.network_id == local_network_id && local_network_id != 0) {
            reconcile_local_actor(spawn);
            return;
        }

        push_remote_snapshot(spawn.network_id, Vector2(spawn.x, spawn.y));
        if (Node2D* node2d = Object::cast_to<Node2D>(it->second)) {
            const auto& history = remote_snapshot_history[spawn.network_id];
            if (history.count < 3) {
                node2d->set_position(history.snapshots[history.count - 1].position);
            }
        }
        return;
    }

    // Spawn
    if (!local_actor) {
        UtilityFunctions::print("[NetworkManager] ERROR: No local actor template");
        return;
    }

    Node* new_entity = local_actor->duplicate();
    if (!new_entity) {
        UtilityFunctions::print("[NetworkManager] ERROR: Failed to duplicate");
        return;
    }

    if (Node2D* node2d = Object::cast_to<Node2D>(new_entity)) {
        node2d->set_position(Vector2(spawn.x, spawn.y));
    }

    Node* parent_node = get_parent();
    if (parent_node) {
        parent_node->add_child(new_entity);
    } else {
        add_child(new_entity);
    }
    network_to_node[spawn.network_id] = new_entity;
    push_remote_snapshot(spawn.network_id, Vector2(spawn.x, spawn.y));

    UtilityFunctions::print("[NetworkManager] + Spawned remote entity ID=", spawn.network_id);
}

void NetworkManager::set_local_actor(Node* actor) {
    local_actor = actor;
    if (local_actor) {
        UtilityFunctions::print("[NetworkManager] Local actor set: ", local_actor->get_name());
    } else {
        UtilityFunctions::print("[NetworkManager] Local actor cleared");
    }
}

int64_t NetworkManager::get_last_rtt_ms() const {
    return has_rtt_sample ? static_cast<int64_t>(last_rtt_ms) : -1;
}

bool NetworkManager::get_is_connected() const {
    return is_connected;
}

void NetworkManager::push_remote_snapshot(uint32_t network_id, const Vector2& position) {
    if (network_id == local_network_id && local_network_id != 0) {
        return;
    }

    RemoteSnapshotHistory& history = remote_snapshot_history[network_id];
    const RemoteSnapshot snapshot{position, now_seconds()};

    if (history.count < history.snapshots.size()) {
        history.snapshots[history.count++] = snapshot;
        if (history.count == history.snapshots.size() && interpolation_ready_logged.insert(network_id).second)
        {
            UtilityFunctions::print("[NetworkManager] Interpolation active for remote ID=", static_cast<int64_t>(network_id)," (3 snapshots ready)");
        }
        return;
    }

    for (size_t i = 1; i < history.snapshots.size(); ++i) {
        history.snapshots[i - 1] = history.snapshots[i];
    }
    history.snapshots.back() = snapshot;
}

void NetworkManager::interpolate_remote_actors() {
    const double target_time = now_seconds() - interpolation_back_time_seconds;

    for (const auto& [network_id, node] : network_to_node) {
        if (!node || network_id == local_network_id)
        {
            continue;
        }

        auto history_it = remote_snapshot_history.find(network_id);
        if (history_it == remote_snapshot_history.end()) {
            continue;
        }

        const RemoteSnapshotHistory& history = history_it->second;
        if (history.count == 0) {
            continue;
        }

        Vector2 output_position = history.snapshots[history.count - 1].position;
        if (history.count == 3) {
            const RemoteSnapshot* older = &history.snapshots[1];
            const RemoteSnapshot* newer = &history.snapshots[2];

            if (target_time <= history.snapshots[1].received_at_seconds) {
                older = &history.snapshots[0];
                newer = &history.snapshots[1];
            }

            const double duration = newer->received_at_seconds - older->received_at_seconds;
            if (duration > 0.0) {
                const float alpha = Math::clamp(static_cast<float>((target_time - older->received_at_seconds) / duration), 0.0f, 1.0f);
                output_position = older->position + (newer->position - older->position) * alpha;
            }
        }

        if (Node2D* node2d = Object::cast_to<Node2D>(node)) {
            node2d->set_position(output_position);
        }
    }
}

