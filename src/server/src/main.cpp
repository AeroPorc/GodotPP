#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <entt/entt.hpp>
#include <iostream>
#include <string>
#include <thread>
#include <unordered_map>

#include "snl.h"
#include "network_protocol.h"

struct ObjectContext {
    uint32_t network_id;
    entt::entity local_entity;
    float x{0.0f};
    float y{0.0f};
    uint32_t spawn_request_nonce{0};
    uint32_t last_input_sequence{0};
    bool has_input_sequence{false};
};

static uint64_t now_ms() {
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
}

static bool is_strictly_newer(uint32_t sequence, uint32_t reference) {
    return static_cast<int32_t>(sequence - reference) > 0;
}

int main() {
    using namespace std::chrono_literals;

    const char *bind_address = "0.0.0.0:9000";
    GameSocket *socket = net_socket_create(bind_address);
    if (!socket) {
        std::cerr << "[Server] Failed to bind to " << bind_address << std::endl;
        return 1;
    }

    std::cout << "[Server] Listening on " << bind_address << std::endl;

    entt::registry registry;
    uint32_t next_network_id = 100;

    std::unordered_map<std::string, ObjectContext> clients;

    char sender_buf[64];
    uint8_t data_buf[1024];

    while (true) {
        const int32_t bytes = net_socket_poll(socket, data_buf, sizeof(data_buf), sender_buf, sizeof(sender_buf));

        if (bytes > 0) {
            std::string sender(sender_buf);

            if (bytes < 1) {
                continue;
            }

            const netproto::PacketKind kind = static_cast<netproto::PacketKind>(data_buf[0]);
            if (kind == netproto::PacketKind::Hello) {
                if (clients.find(sender) == clients.end()) {
                    std::cout << "[Server] HELLO from " << sender << std::endl;
                }
            } else if (kind == netproto::PacketKind::PingRequest) {
                if (bytes < static_cast<int32_t>(sizeof(netproto::PingRequestPacket))) {
                    std::cout << "[Server] PING request too small from " << sender << std::endl;
                    continue;
                }

                netproto::PingRequestPacket request{};
                std::memcpy(&request, data_buf, sizeof(request));

                netproto::PingResponsePacket response{};
                response.kind = netproto::PacketKind::PingResponse;
                response.id = request.id;
                response.t0 = request.t0;
                response.t1 = now_ms();

                net_socket_send(socket, sender.c_str(),
                                reinterpret_cast<const uint8_t *>(&response),
                                sizeof(response));
            } else if (kind == netproto::PacketKind::InputHistory) {
                if (bytes < static_cast<int32_t>(sizeof(netproto::InputHistoryPacket))) {
                    std::cout << "[Server] INPUT history packet too small from " << sender << std::endl;
                    continue;
                }

                auto client_it = clients.find(sender);
                if (client_it == clients.end()) {
                    std::cout << "[Server] INPUT history ignored from unknown client " << sender << std::endl;
                    continue;
                }

                netproto::InputHistoryPacket packet{};
                std::memcpy(&packet, data_buf, sizeof(packet));

                const uint8_t count = std::min<uint8_t>(packet.count, netproto::kInputHistorySize);
                uint8_t applied_count = 0;
                uint8_t ignored_count = 0;

                for (uint8_t i = 0; i < count; ++i) {
                    const netproto::InputSample &sample = packet.samples[i];

                    if (client_it->second.has_input_sequence &&
                        !is_strictly_newer(sample.sequence, client_it->second.last_input_sequence)) {
                        ignored_count++;
                        std::cout << "[Server][Input] IGNORE sender=" << sender
                                  << " seq=" << sample.sequence
                                  << " last=" << client_it->second.last_input_sequence
                                  << " reason=stale_or_out_of_order" << std::endl;
                        continue;
                    }

                    client_it->second.last_input_sequence = sample.sequence;
                    client_it->second.has_input_sequence = true;
                    applied_count++;

                    constexpr float kInputStep = 2.0f;
                    if ((sample.keys & netproto::InputUp) != 0) {
                        client_it->second.y -= kInputStep;
                    }
                    if ((sample.keys & netproto::InputDown) != 0) {
                        client_it->second.y += kInputStep;
                    }
                    if ((sample.keys & netproto::InputLeft) != 0) {
                        client_it->second.x -= kInputStep;
                    }
                    if ((sample.keys & netproto::InputRight) != 0) {
                        client_it->second.x += kInputStep;
                    }

                    std::cout << "[Server][Input] APPLY sender=" << sender
                              << " seq=" << sample.sequence
                              << " keys=" << static_cast<int>(sample.keys)
                              << " pos=(" << client_it->second.x << ", " << client_it->second.y << ")"
                              << std::endl;
                }

                std::cout << "[Server][Input] Summary sender=" << sender
                          << " packet_count=" << static_cast<int>(count)
                          << " applied=" << static_cast<int>(applied_count)
                          << " ignored=" << static_cast<int>(ignored_count)
                          << std::endl;

                if (applied_count > 0) {
                    netproto::SpawnPacket state_update{};
                    state_update.kind = netproto::PacketKind::Spawn;
                    state_update.type_id = netproto::type::kPlayer;
                    state_update.network_id = client_it->second.network_id;
                    state_update.x = client_it->second.x;
                    state_update.y = client_it->second.y;

                    for (const auto &[addr, _] : clients) {
                        netproto::SpawnPacket state_for_recipient = state_update;
                        state_for_recipient.spawn_request_nonce =
                            (addr == sender) ? client_it->second.spawn_request_nonce : 0;
                        net_socket_send(socket, addr.c_str(),
                                        reinterpret_cast<const uint8_t *>(&state_for_recipient),
                                        sizeof(state_for_recipient));
                    }

                    std::cout << "[Server][Replicate] Broadcast state NetworkID=" << state_update.network_id
                              << " pos=(" << state_update.x << ", " << state_update.y << ")"
                              << std::endl;
                }
            } else if (kind == netproto::PacketKind::Spawn) {
                if (bytes < static_cast<int32_t>(sizeof(netproto::SpawnPacket))) {
                    std::cout << "[Server] SPAWN packet too small from " << sender << std::endl;
                    continue;
                }

                netproto::SpawnPacket incoming{};
                std::memcpy(&incoming, data_buf, sizeof(incoming));

                auto existing = clients.find(sender);
                if (existing == clients.end()) {
                    if (incoming.network_id != 0) {
                        std::cout << "[Server] Ignoring SPAWN with non-zero NetworkID from " << sender << std::endl;
                        continue;
                    }

                    std::cout << "[Server] New client connecting: " << sender << std::endl;

                    ObjectContext ctx{};
                    ctx.network_id = next_network_id++;
                    ctx.local_entity = registry.create();
                    ctx.x = incoming.x + static_cast<float>(clients.size()) * 64.0f;
                    ctx.y = incoming.y;
                    ctx.spawn_request_nonce = incoming.spawn_request_nonce;
                    std::cout << "[Server] Client " << sender << " assigned NetworkID " << ctx.network_id
                              << " at position (" << ctx.x << ", " << ctx.y << ")" << std::endl;

                    for (const auto &[addr, existing_ctx] : clients) {
                        netproto::SpawnPacket spawn{};
                        spawn.kind = netproto::PacketKind::Spawn;
                        spawn.type_id = netproto::type::kPlayer;
                        spawn.network_id = existing_ctx.network_id;
                        spawn.spawn_request_nonce = 0;
                        spawn.x = existing_ctx.x;
                        spawn.y = existing_ctx.y;

                        net_socket_send(socket, sender.c_str(),
                                        reinterpret_cast<const uint8_t *>(&spawn),
                                        sizeof(spawn));

                        std::cout << "[Server] -> Sent SPAWN (NetworkID=" << existing_ctx.network_id
                                  << ") to new client " << sender << std::endl;
                    }

                    clients.emplace(sender, ctx);

                    netproto::SpawnPacket new_spawn{};
                    new_spawn.kind = netproto::PacketKind::Spawn;
                    new_spawn.type_id = netproto::type::kPlayer;
                    new_spawn.network_id = ctx.network_id;
                    new_spawn.x = ctx.x;
                    new_spawn.y = ctx.y;

                    for (const auto &[addr, _] : clients) {
                        netproto::SpawnPacket spawned_for_recipient = new_spawn;
                        if (addr == sender) {
                            spawned_for_recipient.spawn_request_nonce = incoming.spawn_request_nonce;
                        } else {
                            spawned_for_recipient.spawn_request_nonce = 0;
                        }

                        net_socket_send(socket, addr.c_str(),
                                        reinterpret_cast<const uint8_t *>(&spawned_for_recipient),
                                        sizeof(spawned_for_recipient));
                        std::cout << "[Server] -> Broadcast new SPAWN (NetworkID=" << ctx.network_id
                                  << ", nonce=" << spawned_for_recipient.spawn_request_nonce
                                  << ") to " << addr << std::endl;
                    }
                } else {
                    if (incoming.network_id == existing->second.network_id) {
                        existing->second.x = incoming.x;
                        existing->second.y = incoming.y;

                        netproto::SpawnPacket state_update{};
                        state_update.kind = netproto::PacketKind::Spawn;
                        state_update.type_id = netproto::type::kPlayer;
                        state_update.network_id = existing->second.network_id;
                        state_update.x = existing->second.x;
                        state_update.y = existing->second.y;

                        for (const auto &[addr, _] : clients) {
                            netproto::SpawnPacket state_for_recipient = state_update;
                            state_for_recipient.spawn_request_nonce =
                                (addr == sender) ? existing->second.spawn_request_nonce : 0;
                            net_socket_send(socket, addr.c_str(),
                                            reinterpret_cast<const uint8_t *>(&state_for_recipient),
                                            sizeof(state_for_recipient));
                        }
                    }
                }
            }
        }

        std::this_thread::sleep_for(16ms);
    }

    net_socket_destroy(socket);
    return 0;
}
