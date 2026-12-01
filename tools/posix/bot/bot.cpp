// coop-bot: a headless test client that speaks the real protocol (common/api/protocol) over ENet.
// Used to check the POSIX server: it logs in, sets its status to in-game, chats, walks and prints
// what the server sends it.
//
// usage: coop-bot <host> <port> [--name N] [--password P] [--chat TEXT] [--walk X Y Z] [--seconds N]

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "common/api/net/Net.h"
#include "common/api/protocol/Protocol.h"
#include "common/config/version/Version.h"
#include "common/lib/buffer/Buffer.h"

namespace proto = coop::proto;

static const char* StatusName(uint8_t s) {
    switch (s) {
        case proto::STATUS_MENU: return "menu";
        case proto::STATUS_LOADING: return "loading";
        case proto::STATUS_INGAME: return "ingame";
        case proto::STATUS_PAUSED: return "paused";
        default: return "?";
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: coop-bot <host> <port> [--name N] [--password P] [--chat TEXT] [--walk X Y Z] [--seconds N]\n");
        return 2;
    }
    std::string host = argv[1];
    int port = std::atoi(argv[2]);
    std::string name = "Bot";
    std::string password;
    std::string chat;
    float walk[3] = {0, 0, 0};
    double seconds = 6;

    for (int i = 3; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--name" && i + 1 < argc) name = argv[++i];
        else if (a == "--password" && i + 1 < argc) password = argv[++i];
        else if (a == "--chat" && i + 1 < argc) chat = argv[++i];
        else if (a == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
        else if (a == "--walk" && i + 3 < argc) {
            for (int k = 0; k < 3; ++k) walk[k] = (float)std::atof(argv[++i]);
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            return 2;
        }
    }

    if (!coop::net::Init()) {
        std::fprintf(stderr, "net::Init failed\n");
        return 1;
    }
    ENetHost* client = enet_host_create(nullptr, 1, proto::CH_COUNT, 0, 0);
    if (!client) {
        std::fprintf(stderr, "enet_host_create failed\n");
        return 1;
    }
    // the client and server must match: the server compresses, so the bot does too
    enet_host_compress_with_range_coder(client);

    ENetAddress addr;
    enet_address_set_host(&addr, host.c_str());
    addr.port = (uint16_t)port;
    ENetPeer* peer = enet_host_connect(client, &addr, proto::CH_COUNT, 0);
    if (!peer) {
        std::fprintf(stderr, "enet_host_connect failed\n");
        return 1;
    }

    std::printf("[bot %s] connecting to %s:%d\n", name.c_str(), host.c_str(), port);

    auto start = std::chrono::steady_clock::now();
    auto elapsed = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    bool connected = false;
    bool welcomed = false;
    bool sentChat = false;
    double lastWalk = 0;

    while (elapsed() < seconds) {
        ENetEvent ev;
        while (enet_host_service(client, &ev, 50) > 0) {
            if (ev.type == ENET_EVENT_TYPE_CONNECT) {
                connected = true;
                std::printf("[bot %s] connected, sending hello\n", name.c_str());
                proto::Hello h;
                h.protocol = coop::kProtocolVersion;
                h.version = COOP_VERSION_STR;
                h.name = name;
                h.password = password;
                h.wantsHost = false;
                h.exeSize = coop::kSupportedExeSize;
                coop::Writer w(proto::C_HELLO);
                h.Write(w);
                coop::net::Send(peer, proto::CH_RELIABLE, w);
            } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                std::printf("[bot %s] disconnected\n", name.c_str());
                goto done;
            } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
                const uint8_t* d = ev.packet->data;
                size_t n = ev.packet->dataLength;
                if (n >= 1) {
                    uint8_t id = d[0];
                    if (id == proto::S_WELCOME) {
                        proto::Welcome wel;
                        coop::Reader r(d + 1, n - 1);
                        wel.Read(r);
                        std::printf("[bot %s] WELCOME id=%u host=%u server=\"%s\" world=%d players=%zu\n", name.c_str(),
                                    wel.yourId, wel.hostId, wel.serverName.c_str(), wel.worldAvailable ? 1 : 0,
                                    wel.players.size());
                        for (auto& p : wel.players)
                            std::printf("[bot %s]   already here: id=%u \"%s\"%s\n", name.c_str(), p.id, p.name.c_str(),
                                        p.isHost ? " [host]" : "");
                        welcomed = true;
                        coop::Writer s(proto::C_STATUS);
                        s.U8(proto::STATUS_INGAME);
                        coop::net::Send(peer, proto::CH_RELIABLE, s);
                        std::printf("[bot %s] status -> %s\n", name.c_str(), StatusName(proto::STATUS_INGAME));
                    } else if (id == proto::S_REJECT) {
                        coop::Reader r(d + 1, n - 1);
                        std::printf("[bot %s] REJECT: %s\n", name.c_str(), r.Str(512).c_str());
                    } else if (id == proto::S_PLAYER_JOIN) {
                        coop::Reader r(d + 1, n - 1);
                        uint8_t pid = r.U8();
                        std::string pname = r.Str(64);
                        bool host = r.Bool();
                        std::printf("[bot %s] JOIN id=%u \"%s\"%s\n", name.c_str(), pid, pname.c_str(), host ? " [host]" : "");
                    } else if (id == proto::S_PLAYER_LEAVE) {
                        coop::Reader r(d + 1, n - 1);
                        std::printf("[bot %s] LEAVE id=%u\n", name.c_str(), r.U8());
                    } else if (id == proto::S_CHAT) {
                        coop::Reader r(d + 1, n - 1);
                        uint8_t from = r.U8();
                        r.U32();  // rgba
                        std::string text = r.Str(512);
                        std::printf("[bot %s] CHAT from=%u: %s\n", name.c_str(), from, text.c_str());
                    } else if (id == proto::G_PLAYER_ONFOOT) {
                        // relayed: [id][sender][payload]
                        if (n >= 2) {
                            coop::Reader r(d + 2, n - 2);
                            r.U32();  // time
                            coop::Vec3 v = r.Vec();
                            std::printf("[bot %s] STATE onfoot from=%u pos=(%.2f, %.2f, %.2f)\n", name.c_str(), d[1],
                                        v.x, v.y, v.z);
                        }
                    } else {
                        std::printf("[bot %s] message id=%u (%zu bytes)\n", name.c_str(), id, n);
                    }
                }
                enet_packet_destroy(ev.packet);
            }
        }

        if (welcomed && !sentChat && !chat.empty()) {
            coop::Writer c(proto::C_CHAT);
            c.Str(chat);
            coop::net::Send(peer, proto::CH_RELIABLE, c);
            std::printf("[bot %s] sent chat: %s\n", name.c_str(), chat.c_str());
            sentChat = true;
        }
        // position updates: unreliable state, 5 a second for the whole run (a silent player is dropped)
        if (welcomed && (elapsed() - lastWalk) > 0.2) {
            coop::Writer m(proto::G_PLAYER_ONFOOT);
            // OnFootState::Write (client PlayerState.cpp), standing still with the defaults of PlayerState.h
            m.U32((uint32_t)(elapsed() * 1000));
            m.Vec(coop::Vec3{walk[0], walk[1], walk[2]});
            m.VecQ(coop::Vec3{0, 0, 0}, 40.0f);
            m.Angle(0);
            m.Angle(0);
            m.U8(100), m.U8(0), m.U8(0), m.U16(0), m.U8(0), m.U8(0), m.I8(0), m.U8(0), m.U8(0), m.U8(0);
            m.U16(0), m.U8(0);
            m.VarU32(0);  // input table: no pad entries
            // CameraState::Write
            m.U16(0);
            const uint8_t weaponMode[12] = {};
            m.Raw(weaponMode, sizeof weaponMode);
            m.F32(70.0f);
            m.VecQ(coop::Vec3{0, 1, 0}, 1.0f);
            m.VecQ(coop::Vec3{0, -3, 1}, 64.0f);
            m.VecQ(coop::Vec3{0, 0, 1}, 1.0f);
            m.VecQ(coop::Vec3{0, 0, 0}, 2000.0f);
            m.Angle(0);
            m.I16(0);
            m.U8(1);
            coop::net::Send(peer, proto::CH_STATE, m);
            lastWalk = elapsed();
        }
    }

done:
    if (connected) enet_peer_disconnect(peer, 0);
    for (int i = 0; i < 10; ++i) {
        ENetEvent ev;
        if (enet_host_service(client, &ev, 50) > 0 && ev.type == ENET_EVENT_TYPE_RECEIVE) enet_packet_destroy(ev.packet);
    }
    enet_host_destroy(client);
    coop::net::Shutdown();
    return 0;
}
