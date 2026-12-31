#include "net/lan_net.hpp"
#include "core/crypto.hpp"
#include "core/i18n.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace ch::net {

namespace {

constexpr size_t kMaxFrameBytes = 16 * 1024 * 1024;
constexpr size_t kSnapshotBackpressureBytes = 48 * 1024;
constexpr size_t kSnapshotResumeBytes = 16 * 1024;
constexpr float kConnectTimeoutSec = 8.0f;
constexpr float kIdleTimeoutSec = 18.0f;
constexpr float kPingIntervalSec = 2.0f;
constexpr float kDirtySnapshotMinIntervalSec = 0.04f;

#ifdef _WIN32
using SockLen = int;

void ensure_winsock() {
    struct WsaGuard {
        WsaGuard() {
            WSADATA wsa{};
            WSAStartup(MAKEWORD(2, 2), &wsa);
        }
        ~WsaGuard() {
            WSACleanup();
        }
    };
    static WsaGuard guard;
    (void)guard;
}

SOCKET to_native(SocketHandle s) { return static_cast<SOCKET>(s); }
SocketHandle from_native(SOCKET s) { return static_cast<SocketHandle>(s); }

void close_socket(SocketHandle s) {
    if (is_valid_socket(s)) closesocket(to_native(s));
}

void shutdown_write(SocketHandle s) {
    if (is_valid_socket(s)) shutdown(to_native(s), SD_SEND);
}

bool set_nonblocking(SocketHandle s) {
    u_long mode = 1;
    return ioctlsocket(to_native(s), FIONBIO, &mode) == 0;
}

int last_sock_err() { return WSAGetLastError(); }
bool is_interrupted(int e) { return e == WSAEINTR; }
bool is_would_block(int e) { return e == WSAEWOULDBLOCK; }
bool is_in_progress(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
bool is_conn_refused(int e) { return e == WSAECONNREFUSED; }
bool is_addr_in_use(int e) { return e == WSAEADDRINUSE; }

int sock_setsockopt_int(SocketHandle s, int level, int opt, int val) {
    return setsockopt(to_native(s), level, opt, reinterpret_cast<const char*>(&val), static_cast<int>(sizeof(val)));
}
ptrdiff_t sock_send(SocketHandle s, const uint8_t* data, size_t len) {
    return static_cast<ptrdiff_t>(send(to_native(s), reinterpret_cast<const char*>(data), static_cast<int>(len), 0));
}
ptrdiff_t sock_recv(SocketHandle s, uint8_t* buf, size_t len) {
    return static_cast<ptrdiff_t>(recv(to_native(s), reinterpret_cast<char*>(buf), static_cast<int>(len), 0));
}
ptrdiff_t sock_sendto(SocketHandle s, const uint8_t* data, size_t len, const sockaddr_in& to) {
    return static_cast<ptrdiff_t>(sendto(to_native(s), reinterpret_cast<const char*>(data), static_cast<int>(len), 0,
                                         reinterpret_cast<const sockaddr*>(&to), static_cast<int>(sizeof(to))));
}
ptrdiff_t sock_recvfrom(SocketHandle s, uint8_t* buf, size_t len, sockaddr_in& from, SockLen& flen) {
    return static_cast<ptrdiff_t>(recvfrom(to_native(s), reinterpret_cast<char*>(buf), static_cast<int>(len), 0,
                                           reinterpret_cast<sockaddr*>(&from), &flen));
}
#else
using SockLen = socklen_t;

void ensure_winsock() {}
int to_native(SocketHandle s) { return s; }
SocketHandle from_native(int s) { return s; }

void close_socket(SocketHandle s) {
    if (is_valid_socket(s)) close(s);
}

void shutdown_write(SocketHandle s) {
    if (is_valid_socket(s)) shutdown(s, SHUT_WR);
}

bool set_nonblocking(SocketHandle s) {
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}

int last_sock_err() { return errno; }
bool is_interrupted(int e) { return e == EINTR; }
bool is_would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK; }
bool is_in_progress(int e) { return e == EINPROGRESS; }
bool is_conn_refused(int e) { return e == ECONNREFUSED; }
bool is_addr_in_use(int e) { return e == EADDRINUSE; }

int sock_setsockopt_int(SocketHandle s, int level, int opt, int val) {
    return setsockopt(s, level, opt, &val, sizeof(val));
}
ptrdiff_t sock_send(SocketHandle s, const uint8_t* data, size_t len) {
    return static_cast<ptrdiff_t>(send(s, data, len, MSG_NOSIGNAL));
}
ptrdiff_t sock_recv(SocketHandle s, uint8_t* buf, size_t len) {
    return static_cast<ptrdiff_t>(recv(s, buf, len, 0));
}
ptrdiff_t sock_sendto(SocketHandle s, const uint8_t* data, size_t len, const sockaddr_in& to) {
    return static_cast<ptrdiff_t>(sendto(s, data, len, 0,
                                         reinterpret_cast<const sockaddr*>(&to), sizeof(to)));
}
ptrdiff_t sock_recvfrom(SocketHandle s, uint8_t* buf, size_t len, sockaddr_in& from, SockLen& flen) {
    return static_cast<ptrdiff_t>(recvfrom(s, buf, len, 0,
                                           reinterpret_cast<sockaddr*>(&from), &flen));
}
#endif

void configure_tcp_socket(SocketHandle s) {
    if (!is_valid_socket(s)) return;
    sock_setsockopt_int(s, IPPROTO_TCP, TCP_NODELAY, 1);
    sock_setsockopt_int(s, SOL_SOCKET, SO_KEEPALIVE, 1);
    sock_setsockopt_int(s, SOL_SOCKET, SO_SNDBUF, 512 * 1024);
    sock_setsockopt_int(s, SOL_SOCKET, SO_RCVBUF, 512 * 1024);
}

int score_ipv4(uint32_t host_order_ip) {
    uint8_t a = static_cast<uint8_t>((host_order_ip >> 24) & 0xFF);
    uint8_t b = static_cast<uint8_t>((host_order_ip >> 16) & 0xFF);
    if (a == 127 || a == 0) return -1;          // loopback / unspecified
    if (a == 169 && b == 254) return -1;        // link-local APIPA
    if (a == 10 && b == 99) return 100;         // Virtual LAN subnet (highest priority)
    if (a == 10) return 80;
    if (a == 192 && b == 168) return 70;
    if (a == 172 && b >= 16 && b <= 31) return 60;
    return 30;
}

void flush_tx_buf(SocketHandle fd, std::vector<uint8_t>& tx_buf, bool& dead) {
    dead = false;
    while (!tx_buf.empty()) {
        ptrdiff_t n = sock_send(fd, tx_buf.data(), tx_buf.size());
        if (n > 0) {
            tx_buf.erase(tx_buf.begin(), tx_buf.begin() + n);
        } else if (n == 0) {
            dead = true;
            return;
        } else {
            int e = last_sock_err();
            if (is_interrupted(e)) continue;
            if (is_would_block(e)) return;
            dead = true;
            return;
        }
    }
}

void queue_and_flush(ClientSlot& c, const std::vector<uint8_t>& frame) {
    if (!is_valid_socket(c.fd)) return;
    c.tx_buf.insert(c.tx_buf.end(), frame.begin(), frame.end());
    bool dead = false;
    flush_tx_buf(c.fd, c.tx_buf, dead);
    if (dead) {
        c.closing = true;
        c.close_timer = 0.0f;
    }
}

std::vector<uint8_t> build_frame(MsgType type, const std::vector<uint8_t>& payload) {
    uint32_t total_len = static_cast<uint32_t>(1 + payload.size());
    std::vector<uint8_t> out(4 + total_len);
    for (int i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>((total_len >> (i * 8)) & 0xFF);
    out[4] = static_cast<uint8_t>(type);
    if (!payload.empty()) std::memcpy(out.data() + 5, payload.data(), payload.size());
    return out;
}

bool pop_frame(std::vector<uint8_t>& buf, MsgType& out_type, std::vector<uint8_t>& out_payload, bool& out_invalid) {
    out_invalid = false;
    if (buf.size() < 5) return false;
    uint32_t len = 0;
    for (int i = 0; i < 4; ++i) len |= (static_cast<uint32_t>(buf[i]) << (i * 8));
    if (len < 1 || len > kMaxFrameBytes) {
        buf.clear();
        out_invalid = true;
        return false;
    }
    if (buf.size() < 4 + len) return false;
    out_type = static_cast<MsgType>(buf[4]);
    out_payload.assign(buf.begin() + 5, buf.begin() + 4 + len);
    buf.erase(buf.begin(), buf.begin() + 4 + len);
    return true;
}

void recv_into_buf(SocketHandle fd, std::vector<uint8_t>& buf, bool& closed, bool& got_data) {
    got_data = false;
    uint8_t tmp[16384];
    for (;;) {
        ptrdiff_t n = sock_recv(fd, tmp, sizeof(tmp));
        if (n > 0) {
            buf.insert(buf.end(), tmp, tmp + n);
            got_data = true;
            if (buf.size() > kMaxFrameBytes + 1024) {
                closed = true;
                return;
            }
        } else if (n == 0) {
            closed = true;
            return;
        } else {
            int e = last_sock_err();
            if (is_interrupted(e)) continue;
            if (is_would_block(e)) return;
            closed = true;
            return;
        }
    }
}

LobbyState make_lobby_state(const Simulation& sim, NationId assigned, uint32_t assigned_peer, bool started,
                            const WorldGenConfig& world_cfg, bool is_custom, const std::string& scen_name,
                            const std::string& room_name, const std::string& host_status,
                            const std::vector<ClientSlot>& clients, NationId host_nation,
                            bool host_ready, bool host_spectator, bool allow_midgame_join,
                            uint32_t world_revision) {
    LobbyState ls;
    ls.world_cfg = world_cfg;
    ls.rules = sim.state().rules;
    ls.allow_midgame_join = allow_midgame_join;
    ls.difficulty = sim.state().difficulty;
    ls.game_started = started;
    ls.is_custom_scenario = is_custom;
    ls.scenario_name = scen_name;
    ls.room_name = room_name;
    ls.host_status = host_status;
    ls.assigned_nation = assigned;
    ls.assigned_peer_id = assigned_peer;
    ls.world_hash = compute_world_sync_hash(sim.state());
    ls.world_revision = world_revision;
    for (const auto& n : sim.state().nations) {
        LobbyNationInfo info;
        info.id = n.id;
        info.name = n.name;
        info.color = n.color;
        info.controller_peer_id = n.controller_peer_id;
        info.disconnected_human = n.disconnected_human;
        info.playable = n.playable;
        info.taken_by_player = (!host_spectator && n.id == host_nation) || n.disconnected_human;
        for (const auto& c : clients) {
            if (!c.closing && is_valid_socket(c.fd) && !c.is_spectator && c.nation_id == n.id) {
                info.taken_by_player = true;
                info.controller_peer_id = c.peer_id;
            }
        }
        ls.nations.push_back(info);
    }
    LobbyParticipant hp;
    hp.peer_id = kPeerHost;
    hp.name = tr("Host", "Хост");
    hp.nation_id = host_spectator ? 0 : host_nation;
    hp.is_host = true;
    hp.is_ready = host_ready;
    hp.is_spectator = host_spectator;
    ls.participants.push_back(hp);
    for (const auto& c : clients) {
        if (c.closing || !is_valid_socket(c.fd)) continue;
        LobbyParticipant p;
        p.peer_id = c.peer_id;
        p.name = c.player_name.empty() ? (std::string(tr("Player ", "Игрок ")) + std::to_string(c.peer_id)) : c.player_name;
        p.nation_id = c.is_spectator ? 0 : c.nation_id;
        p.is_host = false;
        p.is_ready = c.is_ready;
        p.is_spectator = c.is_spectator;
        p.is_syncing_map = (!c.world_synced || c.synced_world_hash != ls.world_hash);
        ls.participants.push_back(p);
    }
    return ls;
}

} // namespace

std::string detect_preferred_lan_ip() {
    ensure_winsock();
    std::string best = "127.0.0.1";
    int best_score = -1;

#ifdef _WIN32
    char hostname[256]{};
    if (gethostname(hostname, static_cast<int>(sizeof(hostname))) == 0) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(hostname, nullptr, &hints, &res) == 0 && res) {
            for (addrinfo* cur = res; cur != nullptr; cur = cur->ai_next) {
                auto* sin = reinterpret_cast<sockaddr_in*>(cur->ai_addr);
                uint32_t hip = ntohl(sin->sin_addr.s_addr);
                int sc = score_ipv4(hip);
                if (sc > best_score) {
                    char buf[INET_ADDRSTRLEN]{};
                    if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
                        best = buf;
                        best_score = sc;
                    }
                }
            }
            freeaddrinfo(res);
        }
    }
#else
    ifaddrs* ifas = nullptr;
    if (getifaddrs(&ifas) == 0 && ifas) {
        for (ifaddrs* cur = ifas; cur != nullptr; cur = cur->ifa_next) {
            if (!cur->ifa_addr || cur->ifa_addr->sa_family != AF_INET) continue;
            if ((cur->ifa_flags & IFF_UP) == 0 || (cur->ifa_flags & IFF_LOOPBACK) != 0) continue;
            auto* sin = reinterpret_cast<sockaddr_in*>(cur->ifa_addr);
            uint32_t hip = ntohl(sin->sin_addr.s_addr);
            int sc = score_ipv4(hip);
            if (sc > best_score) {
                char buf[INET_ADDRSTRLEN]{};
                if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
                    best = buf;
                    best_score = sc;
                }
            }
        }
        freeifaddrs(ifas);
    }
#endif
    return best;
}

LanHost::~LanHost() {
    stop();
}

int LanHost::connected_clients() const {
    int cnt = 0;
    for (const auto& c : clients_) {
        if (!c.closing && !c.awaiting_hello && !c.awaiting_mods && is_valid_socket(c.fd)) ++cnt;
    }
    return cnt;
}

void LanHost::set_password(const std::string& password) {
    password_hash_ = crypto::hash_lan_password(password);
}

void LanHost::set_required_mods(const std::vector<mods::ModDescriptor>& descs) {
    required_mods_ = descs;
}

void LanHost::set_snapshot_hz(float hz) {
    float clamped = std::clamp(hz, 2.0f, 20.0f);
    snapshot_interval_sec_ = 1.0f / clamped;
}

bool LanHost::start(uint16_t tcp_port, const std::string& host_name, uint16_t udp_discovery_port) {
    ensure_winsock();
    stop();
    last_error_.clear();
    tcp_port_ = tcp_port;
    udp_port_ = udp_discovery_port;
    host_name_ = host_name.empty() ? "CollapseHex Room" : host_name;
    host_ready_ = false;
    host_spectator_ = false;
    host_status_ = tr("In Lobby", "В лобби");

    listen_fd_ = from_native(socket(AF_INET, SOCK_STREAM, 0));
    if (!is_valid_socket(listen_fd_)) {
        last_error_ = tr("Failed to create TCP socket", "Не удалось создать TCP-сокет");
        return false;
    }

    sock_setsockopt_int(listen_fd_, SOL_SOCKET, SO_REUSEADDR, 1);
    set_nonblocking(listen_fd_);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(tcp_port_);

    if (bind(to_native(listen_fd_), reinterpret_cast<sockaddr*>(&addr), static_cast<SockLen>(sizeof(addr))) < 0) {
        last_error_ = is_addr_in_use(last_sock_err()) ? "Порт уже занят (ошибка bind)" : "Ошибка привязки порта (bind)";
        close_socket(listen_fd_);
        listen_fd_ = kInvalidSocket;
        return false;
    }
    if (listen(to_native(listen_fd_), 16) < 0) {
        last_error_ = "Ошибка прослушивания порта (listen)";
        close_socket(listen_fd_);
        listen_fd_ = kInvalidSocket;
        return false;
    }

    udp_fd_ = from_native(socket(AF_INET, SOCK_DGRAM, 0));
    if (is_valid_socket(udp_fd_)) {
        sock_setsockopt_int(udp_fd_, SOL_SOCKET, SO_BROADCAST, 1);
        set_nonblocking(udp_fd_);
    }

    beacon_timer_ = 1.0f;
    snapshot_timer_ = 0.0f;
    dirty_snapshot_cd_ = 0.0f;
    snapshot_dirty_ = false;
    return true;
}

void LanHost::stop() {
    for (auto& c : clients_) {
        if (is_valid_socket(c.fd)) close_socket(c.fd);
    }
    clients_.clear();
    incoming_mod_msgs_.clear();
    if (is_valid_socket(listen_fd_)) {
        close_socket(listen_fd_);
        listen_fd_ = kInvalidSocket;
    }
    if (is_valid_socket(udp_fd_)) {
        close_socket(udp_fd_);
        udp_fd_ = kInvalidSocket;
    }
}

bool LanHost::is_nation_taken_by_client(NationId nid) const {
    for (const auto& c : clients_) {
        if (!c.closing && is_valid_socket(c.fd) && !c.is_spectator && c.nation_id == nid) return true;
    }
    return false;
}

NationId LanHost::pick_unclaimed_nation(const Simulation& sim, uint32_t skip_peer_id, bool prefer_disconnected) const {
    auto is_taken = [&](NationId nid) -> bool {
        if (!host_spectator_ && nid == host_nation_) return true;
        for (const auto& ec : clients_) {
            if (!ec.closing && is_valid_socket(ec.fd) && ec.peer_id != skip_peer_id &&
                !ec.is_spectator && ec.nation_id == nid) return true;
        }
        return false;
    };
    if (prefer_disconnected) {
        for (const auto& n : sim.state().nations) {
            if (n.disconnected_human && n.alive && !is_taken(n.id)) return n.id;
        }
    }
    for (const auto& n : sim.state().nations) {
        if (!n.playable || !n.alive || n.disconnected_human) continue;
        if (!is_taken(n.id)) return n.id;
    }
    for (const auto& n : sim.state().nations) {
        if (!n.alive || n.disconnected_human) continue;
        if (!is_taken(n.id)) return n.id;
    }
    return 0;
}

std::vector<LobbyParticipant> LanHost::build_participants() const {
    std::vector<LobbyParticipant> out;
    LobbyParticipant hp;
    hp.peer_id = kPeerHost;
    hp.name = tr("Host", "Хост");
    hp.nation_id = host_spectator_ ? 0 : host_nation_;
    hp.is_host = true;
    hp.is_ready = host_ready_;
    hp.is_spectator = host_spectator_;
    out.push_back(hp);
    for (const auto& c : clients_) {
        if (c.closing || !is_valid_socket(c.fd)) continue;
        LobbyParticipant p;
        p.peer_id = c.peer_id;
        p.name = c.player_name.empty() ? (std::string(tr("Player ", "Игрок ")) + std::to_string(c.peer_id)) : c.player_name;
        p.nation_id = c.is_spectator ? 0 : c.nation_id;
        p.is_host = false;
        p.is_ready = c.is_ready;
        p.is_spectator = c.is_spectator;
        out.push_back(p);
    }
    return out;
}

void LanHost::sync_nation_controllers(Simulation& sim) const {
    for (auto& n : sim.state().nations) {
        if (!host_spectator_ && n.id == host_nation_) {
            n.controller = ControllerType::Human;
            n.controller_peer_id = kPeerHost;
            n.disconnected_human = false;
            continue;
        }
        uint32_t matched_peer = 0;
        for (const auto& c : clients_) {
            if (!c.closing && is_valid_socket(c.fd) && !c.is_spectator && c.nation_id == n.id) {
                matched_peer = c.peer_id;
                break;
            }
        }
        if (matched_peer != 0) {
            n.controller = ControllerType::Human;
            n.controller_peer_id = matched_peer;
            n.disconnected_human = false;
        } else if (!n.disconnected_human) {
            n.controller = ControllerType::AI;
            n.controller_peer_id = kPeerAi;
        }
    }
}

void LanHost::reassign_clients_after_regen(Simulation& sim) {
    auto& nations = sim.state().nations;
    if (nations.empty()) return;
    const Nation* hn = sim.state().find_nation(host_nation_);
    if (!host_spectator_ && (!hn || !hn->alive)) {
        for (const auto& n : nations) {
            if (n.alive && n.playable) { host_nation_ = n.id; break; }
        }
        if (!sim.state().find_nation(host_nation_) || !sim.state().find_nation(host_nation_)->alive) {
            for (const auto& n : nations) {
                if (n.alive) { host_nation_ = n.id; break; }
            }
        }
    }
    host_ready_ = false;

    for (auto& c : clients_) {
        if (c.closing || !is_valid_socket(c.fd)) continue;
        c.is_ready = false;
        if (c.is_spectator) { c.nation_id = 0; continue; }
        const Nation* cn = sim.state().find_nation(c.nation_id);
        bool valid = (cn != nullptr && cn->alive &&
                      (host_spectator_ || c.nation_id != host_nation_));
        if (valid) {
            for (const auto& oc : clients_) {
                if (&oc != &c && !oc.closing && is_valid_socket(oc.fd) && !oc.is_spectator && oc.nation_id == c.nation_id) {
                    valid = false;
                    break;
                }
            }
        }
        if (!valid) {
            NationId picked = pick_unclaimed_nation(sim, c.peer_id, false);
            if (picked != 0) {
                c.nation_id = picked;
            } else {
                c.nation_id = 0;
                c.is_spectator = true;
            }
        }
    }
    sync_nation_controllers(sim);
}

bool LanHost::kick_client(uint32_t peer_id, Simulation& sim, bool game_started,
                          const WorldGenConfig& world_cfg, const std::string& reason) {
    for (auto& c : clients_) {
        if (c.peer_id != peer_id || c.closing || !is_valid_socket(c.fd)) continue;
        ByteWriter w;
        w.str(reason);
        queue_and_flush(c, build_frame(MsgType::S2C_Kicked, w.data()));
        if (c.tx_buf.empty()) shutdown_write(c.fd);
        c.shutdown_sent = c.tx_buf.empty();
        c.closing = true;
        c.close_timer = 1.5f;
        if (!c.is_spectator && c.nation_id != 0) {
            if (auto* nat = sim.state().find_nation(c.nation_id)) {
                if (!game_started) {
                    nat->controller = ControllerType::AI;
                    nat->controller_peer_id = kPeerAi;
                    nat->disconnected_human = false;
                } else {
                    nat->controller = ControllerType::Human;
                    nat->disconnected_human = true;
                }
            }
        }
        sync_nation_controllers(sim);
        broadcast_lobby(sim, game_started, world_cfg);
        snapshot_dirty_ = true;
        return true;
    }
    return false;
}

bool LanHost::set_client_spectator(uint32_t peer_id, bool spec, Simulation& sim,
                                   bool game_started, const WorldGenConfig& world_cfg) {
    for (auto& c : clients_) {
        if (c.peer_id != peer_id || c.closing || !is_valid_socket(c.fd)) continue;
        if (c.is_spectator == spec) return true;
        c.is_ready = false;
        if (spec) {
            if (c.nation_id != 0) {
                if (auto* old_n = sim.state().find_nation(c.nation_id)) {
                    if (old_n->controller_peer_id == c.peer_id) {
                        old_n->controller = ControllerType::AI;
                        old_n->controller_peer_id = kPeerAi;
                        old_n->disconnected_human = false;
                    }
                }
            }
            c.is_spectator = true;
            c.nation_id = 0;
        } else {
            NationId picked = pick_unclaimed_nation(sim, c.peer_id, game_started);
            if (picked == 0) return false;
            c.is_spectator = false;
            c.nation_id = picked;
        }
        sync_nation_controllers(sim);
        broadcast_lobby(sim, game_started, world_cfg);
        snapshot_dirty_ = true;
        return true;
    }
    return false;
}

bool LanHost::cycle_client_nation(uint32_t peer_id, Simulation& sim,
                                  bool game_started, const WorldGenConfig& world_cfg) {
    for (auto& c : clients_) {
        if (c.peer_id != peer_id || c.closing || !is_valid_socket(c.fd)) continue;
        const auto& nats = sim.state().nations;
        if (nats.empty()) return false;
        size_t start_idx = 0;
        for (size_t i = 0; i < nats.size(); ++i) {
            if (nats[i].id == c.nation_id) { start_idx = (i + 1) % nats.size(); break; }
        }
        NationId chosen = 0;
        for (size_t off = 0; off < nats.size(); ++off) {
            const auto& n = nats[(start_idx + off) % nats.size()];
            if (!n.playable || !n.alive || (n.disconnected_human && !game_started)) continue;
            if (!host_spectator_ && n.id == host_nation_) continue;
            bool taken = false;
            for (const auto& oc : clients_) {
                if (&oc != &c && !oc.closing && is_valid_socket(oc.fd) && !oc.is_spectator && oc.nation_id == n.id) {
                    taken = true;
                    break;
                }
            }
            if (!taken) { chosen = n.id; break; }
        }
        if (chosen == 0) return false;
        if (!c.is_spectator && c.nation_id != 0 && c.nation_id != chosen) {
            if (auto* old_n = sim.state().find_nation(c.nation_id)) {
                if (old_n->controller_peer_id == c.peer_id) {
                    old_n->controller = ControllerType::AI;
                    old_n->controller_peer_id = kPeerAi;
                    old_n->disconnected_human = false;
                }
            }
        }
        c.is_spectator = false;
        c.nation_id = chosen;
        c.is_ready = false;
        sync_nation_controllers(sim);
        broadcast_lobby(sim, game_started, world_cfg);
        snapshot_dirty_ = true;
        return true;
    }
    return false;
}

bool LanHost::hand_disconnected_nation_to_ai(Simulation& sim, NationId nid) {
    auto* n = sim.state().find_nation(nid);
    if (!n || !n->disconnected_human) return false;
    n->controller = ControllerType::AI;
    n->controller_peer_id = kPeerAi;
    n->disconnected_human = false;
    sim.state().diplomacy.push_event("Страна " + n->name + " передана ИИ");
    snapshot_dirty_ = true;
    return true;
}

void LanHost::send_lobby_to(ClientSlot& c, const Simulation& sim, bool game_started, const WorldGenConfig& world_cfg) {
    if (c.closing || !is_valid_socket(c.fd)) return;
    ByteWriter w;
    LobbyState ls = make_lobby_state(sim, c.is_spectator ? 0 : c.nation_id, c.peer_id, game_started, world_cfg,
                                     is_custom_scenario_, scenario_name_, host_name_, host_status_,
                                     clients_, host_nation_, host_ready_, host_spectator_, allow_midgame_join_,
                                     world_revision_);
    write_lobby(w, ls);
    queue_and_flush(c, build_frame(MsgType::S2C_LobbyState, w.data()));
}

void LanHost::send_lobby_world_to(ClientSlot& c, const Simulation& sim) {
    if (c.closing || !is_valid_socket(c.fd)) return;
    ByteWriter payload;
    write_full_state(payload, sim.state());
    ByteWriter w;
    w.u16(c.is_spectator ? 0 : c.nation_id);
    w.u32(c.peer_id);
    w.bytes(payload.data().data(), payload.data().size());
    queue_and_flush(c, build_frame(MsgType::S2C_LobbyWorldData, w.data()));
}

void LanHost::send_full_reload_to(ClientSlot& c, const Simulation& sim) {
    if (c.closing || !is_valid_socket(c.fd)) return;
    c.needs_full_mod_sync = true;
    ByteWriter payload;
    write_full_state(payload, sim.state());
    ByteWriter w;
    w.u16(c.is_spectator ? 0 : c.nation_id);
    w.u32(c.peer_id);
    w.bytes(payload.data().data(), payload.data().size());
    queue_and_flush(c, build_frame(MsgType::S2C_FullWorldReload, w.data()));
}

void LanHost::broadcast_lobby_world(const Simulation& sim) {
    host_ready_ = false;
    ++world_revision_;
    ByteWriter payload;
    write_full_state(payload, sim.state());
    for (auto& c : clients_) {
        if (c.closing || !is_valid_socket(c.fd)) continue;
        c.is_ready = false;
        c.world_synced = false;
        c.synced_world_hash = 0;
        c.full_reload_cd = 1.5f;
        ByteWriter w;
        w.u16(c.is_spectator ? 0 : c.nation_id);
        w.u32(c.peer_id);
        w.bytes(payload.data().data(), payload.data().size());
        queue_and_flush(c, build_frame(MsgType::S2C_LobbyWorldData, w.data()));
    }
}

void LanHost::broadcast_lobby(const Simulation& sim, bool game_started, const WorldGenConfig& world_cfg) {
    for (auto& c : clients_) {
        if (!c.closing && is_valid_socket(c.fd)) send_lobby_to(c, sim, game_started, world_cfg);
    }
}

void LanHost::broadcast_start(Simulation& sim, const WorldGenConfig& world_cfg) {
    host_status_ = tr("In Game", "В игре");
    sync_nation_controllers(sim);
    uint64_t cur_hash = compute_world_sync_hash(sim.state());
    for (auto& c : clients_) {
        if (c.closing || !is_valid_socket(c.fd)) continue;
        if (is_custom_scenario_ || !c.world_synced || c.synced_world_hash != cur_hash) {
            c.full_reload_cd = 1.5f;
            send_full_reload_to(c, sim);
        }
        ByteWriter w;
        LobbyState ls = make_lobby_state(sim, c.is_spectator ? 0 : c.nation_id, c.peer_id, true, world_cfg,
                                         is_custom_scenario_, scenario_name_, host_name_, host_status_,
                                         clients_, host_nation_, host_ready_, host_spectator_, allow_midgame_join_,
                                         world_revision_);
        write_lobby(w, ls);
        queue_and_flush(c, build_frame(MsgType::S2C_StartGame, w.data()));
    }
}

void LanHost::broadcast_full_reload(const Simulation& sim) {
    ByteWriter payload;
    write_full_state(payload, sim.state());
    for (auto& c : clients_) {
        if (c.closing || !is_valid_socket(c.fd)) continue;
        ByteWriter w;
        w.u16(c.is_spectator ? 0 : c.nation_id);
        w.u32(c.peer_id);
        w.bytes(payload.data().data(), payload.data().size());
        queue_and_flush(c, build_frame(MsgType::S2C_FullWorldReload, w.data()));
    }
}

void LanHost::send_beacon(int num_nations, bool game_started) {
    if (!is_valid_socket(udp_fd_) || udp_port_ == 0) return;
    ByteWriter w;
    w.u32(kProtocolMagic);
    w.u16(tcp_port_);
    w.u8(static_cast<uint8_t>(std::min(255, 1 + connected_clients())));
    w.u8(static_cast<uint8_t>(std::min(255, num_nations)));
    w.str(host_name_);
    w.u8(static_cast<uint8_t>((game_started ? 1 : 0) | (allow_midgame_join_ ? 2 : 0) |
                              (!password_hash_.empty() ? 4 : 0)));

    sockaddr_in bcast{};
    bcast.sin_family = AF_INET;
    bcast.sin_port = htons(udp_port_);

    // 1. Standard LAN broadcast
    bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sock_sendto(udp_fd_, w.data().data(), w.data().size(), bcast);

    // 2. Virtual LAN mesh subnet broadcast (10.99.255.255)
    inet_pton(AF_INET, "10.99.255.255", &bcast.sin_addr);
    sock_sendto(udp_fd_, w.data().data(), w.data().size(), bcast);

    // 3. Loopback for same-machine testing
    bcast.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sock_sendto(udp_fd_, w.data().data(), w.data().size(), bcast);
}

void LanHost::send_mod_manifest_to(ClientSlot& c, const std::vector<mods::ModDescriptor>& missing) {
    if (c.closing || !is_valid_socket(c.fd)) return;
    ByteWriter w;
    w.u16(static_cast<uint16_t>(std::min<size_t>(missing.size(), 64)));
    for (const auto& m : missing) {
        w.str(m.id);
        w.str(m.name);
        w.str(m.version);
        w.str(m.author);
        w.str(m.description);
        w.str(m.sha256);
        w.u32(m.total_bytes);
        w.u32(m.caps);
        w.u8(static_cast<uint8_t>(m.kind));
    }
    queue_and_flush(c, build_frame(MsgType::S2C_ModManifestList, w.data()));
}

void LanHost::send_mod_bundle_to(ClientSlot& c, const std::string& mod_id) {
    if (c.closing || !is_valid_socket(c.fd)) return;
    const mods::ModDescriptor* found = nullptr;
    for (const auto& m : required_mods_) {
        if (m.id == mod_id) { found = &m; break; }
    }
    if (!found) {
        ByteWriter kw;
        kw.str(tr("Requested mod is no longer available on host", "Запрошенный мод недоступен на хосте"));
        queue_and_flush(c, build_frame(MsgType::S2C_Kicked, kw.data()));
        if (c.tx_buf.empty()) shutdown_write(c.fd);
        c.shutdown_sent = c.tx_buf.empty();
        c.closing = true;
        c.close_timer = 0.5f;
        return;
    }
    mods::ModBundle bundle;
    std::string err;
    if (!mods::pack_mod_bundle(*found, bundle, &err)) {
        ByteWriter kw;
        kw.str(std::string(tr("Host failed packing mod: ", "Хост не смог упаковать мод: ")) + err);
        queue_and_flush(c, build_frame(MsgType::S2C_Kicked, kw.data()));
        if (c.tx_buf.empty()) shutdown_write(c.fd);
        c.shutdown_sent = c.tx_buf.empty();
        c.closing = true;
        c.close_timer = 0.5f;
        return;
    }

    constexpr size_t kChunkBytes = 32u * 1024u;
    uint16_t total_files = static_cast<uint16_t>(bundle.files.size());
    for (uint16_t fi = 0; fi < total_files; ++fi) {
        const auto& f = bundle.files[fi];
        size_t total_sz = f.bytes.size();
        size_t offset = 0;
        do {
            size_t chunk_len = std::min(kChunkBytes, total_sz - offset);
            ByteWriter w;
            w.str(bundle.desc.id);
            w.u16(fi);
            w.u16(total_files);
            w.str(f.rel_path);
            w.u32(static_cast<uint32_t>(offset));
            w.u32(static_cast<uint32_t>(total_sz));
            w.u32(static_cast<uint32_t>(chunk_len));
            if (chunk_len > 0) w.bytes(f.bytes.data() + offset, chunk_len);
            queue_and_flush(c, build_frame(MsgType::S2C_ModChunk, w.data()));
            offset += chunk_len;
        } while (offset < total_sz);
    }
}

void LanHost::finalize_client_join(ClientSlot& c, Simulation& sim, bool game_started, const WorldGenConfig& world_cfg) {
    if (!c.awaiting_hello && !c.awaiting_mods) return;
    c.awaiting_hello = false;
    c.awaiting_mods = false;

    NationId picked = pick_unclaimed_nation(sim, c.peer_id, game_started);
    bool is_spec = (picked == 0);
    c.nation_id = picked;
    c.is_spectator = is_spec;
    c.is_ready = false;
    if (!is_spec) {
        if (auto* nat = sim.state().find_nation(picked)) {
            nat->controller = ControllerType::Human;
            nat->controller_peer_id = c.peer_id;
            nat->disconnected_human = false;
        }
    }
    sync_nation_controllers(sim);

    if (game_started) {
        send_full_reload_to(c, sim);
        ByteWriter w;
        LobbyState ls = make_lobby_state(sim, c.is_spectator ? 0 : c.nation_id,
                                         c.peer_id, true, world_cfg,
                                         is_custom_scenario_, scenario_name_, host_name_, host_status_,
                                         clients_, host_nation_, host_ready_, host_spectator_, allow_midgame_join_,
                                         world_revision_);
        write_lobby(w, ls);
        queue_and_flush(c, build_frame(MsgType::S2C_StartGame, w.data()));
        broadcast_lobby(sim, true, world_cfg);
        std::string jmsg = tr("New player joined the match", "Новый игрок подключился к матчу");
        sim.state().diplomacy.push_event(jmsg);
        sim.state().push_history(HistoryCategory::Diplomacy, 0, jmsg);
        snapshot_dirty_ = true;
    } else {
        c.world_synced = false;
        c.synced_world_hash = 0;
        c.full_reload_cd = 1.5f;
        broadcast_lobby(sim, false, world_cfg);
        send_lobby_world_to(c, sim);
    }
}

void LanHost::accept_new_clients(Simulation& sim, bool game_started, const WorldGenConfig& world_cfg) {
    (void)sim;
    (void)world_cfg;
    for (;;) {
        sockaddr_in caddr{};
        SockLen clen = static_cast<SockLen>(sizeof(caddr));
        SocketHandle cfd = from_native(accept(to_native(listen_fd_), reinterpret_cast<sockaddr*>(&caddr), &clen));
        if (!is_valid_socket(cfd)) break;
        set_nonblocking(cfd);
        configure_tcp_socket(cfd);

        if (game_started && !allow_midgame_join_) {
            ClientSlot reject;
            reject.fd = cfd;
            reject.closing = false;
            ByteWriter w;
            w.str(tr("Mid-game join is disabled by host", "Вход во время матча запрещён хостом"));
            queue_and_flush(reject, build_frame(MsgType::S2C_Kicked, w.data()));
            if (reject.tx_buf.empty()) shutdown_write(reject.fd);
            reject.shutdown_sent = reject.tx_buf.empty();
            reject.closing = true;
            reject.close_timer = 0.5f;
            clients_.push_back(std::move(reject));
            continue;
        }

        // Wait for C2S_Hello to verify password and required mod digests before assigning a nation.
        ClientSlot slot;
        slot.fd = cfd;
        slot.peer_id = next_peer_id_++;
        slot.nation_id = 0;
        slot.is_spectator = true;
        slot.is_ready = false;
        slot.awaiting_hello = true;
        slot.awaiting_mods = false;
        clients_.push_back(std::move(slot));
    }
}

void LanHost::tick(float dt, Simulation& sim, bool game_started, const WorldGenConfig& world_cfg) {
    if (!is_valid_socket(listen_fd_)) return;

    accept_new_clients(sim, game_started, world_cfg);

    if (dirty_snapshot_cd_ > 0.0f) dirty_snapshot_cd_ = std::max(0.0f, dirty_snapshot_cd_ - dt);

    bool lobby_dirty = false;
    for (auto& c : clients_) {
        if (!is_valid_socket(c.fd)) continue;

        if (c.closing) {
            bool dead = false;
            if (!c.tx_buf.empty()) flush_tx_buf(c.fd, c.tx_buf, dead);
            if (!dead && c.tx_buf.empty() && !c.shutdown_sent) {
                shutdown_write(c.fd);
                c.shutdown_sent = true;
            }
            bool peer_closed = false;
            uint8_t drain[4096];
            for (;;) {
                ptrdiff_t n = sock_recv(c.fd, drain, sizeof(drain));
                if (n > 0) continue;
                if (n == 0) { peer_closed = true; break; }
                int e = last_sock_err();
                if (is_interrupted(e)) continue;
                if (is_would_block(e)) break;
                peer_closed = true;
                break;
            }
            c.close_timer -= dt;
            if (dead || peer_closed || c.close_timer <= 0.0f) {
                close_socket(c.fd);
                c.fd = kInvalidSocket;
            }
            continue;
        }

        if (c.full_reload_cd > 0.0f) c.full_reload_cd = std::max(0.0f, c.full_reload_cd - dt);
        c.cmd_tokens = std::min(40.0f, c.cmd_tokens + dt * 25.0f);
        c.diplo_tokens = std::min(5.0f, c.diplo_tokens + dt * 0.5f);
        c.mod_msg_tokens = std::min(20.0f, c.mod_msg_tokens + dt * 12.0f);
        c.mod_msg_bytes_budget = std::min(65536.0f, c.mod_msg_bytes_budget + dt * 65536.0f);

        bool closed = false;
        bool got_data = false;
        recv_into_buf(c.fd, c.rx_buf, closed, got_data);
        if (got_data) c.idle_timer = 0.0f;
        else c.idle_timer += dt;

        bool tx_dead = false;
        if (!c.tx_buf.empty()) flush_tx_buf(c.fd, c.tx_buf, tx_dead);
        if (tx_dead || c.idle_timer >= kIdleTimeoutSec) closed = true;

        bool invalid_frame = false;
        if (!closed) {
            MsgType mt;
            std::vector<uint8_t> payload;
            while (pop_frame(c.rx_buf, mt, payload, invalid_frame)) {
                ByteReader r(payload.data(), payload.size());
                if (mt == MsgType::C2S_Hello) {
                    if (!c.awaiting_hello) continue;
                    c.player_name = r.str().substr(0, 48);
                    std::string pw_hash = (r.remaining() > 0) ? r.str() : std::string{};
                    std::vector<std::pair<std::string, std::string>> client_mods;
                    if (r.remaining() >= 2) {
                        uint16_t mc = r.u16();
                        if (r.ok() && mc <= 64) {
                            client_mods.reserve(mc);
                            for (uint16_t i = 0; i < mc; ++i) {
                                std::string mid = r.str();
                                std::string msha = r.str();
                                if (!r.ok()) break;
                                client_mods.emplace_back(std::move(mid), std::move(msha));
                            }
                        }
                    }
                    if (!password_hash_.empty() && !crypto::sha256_equal(pw_hash, password_hash_)) {
                        ByteWriter kw;
                        kw.str(tr("Wrong room password", "Неверный пароль комнаты"));
                        queue_and_flush(c, build_frame(MsgType::S2C_Kicked, kw.data()));
                        shutdown_write(c.fd);
                        c.closing = true;
                        c.close_timer = 0.5f;
                        break;
                    }
                    std::vector<mods::ModDescriptor> missing;
                    for (const auto& req : required_mods_) {
                        bool matched = false;
                        for (const auto& cm : client_mods) {
                            if (cm.first == req.id && crypto::sha256_equal(cm.second, req.sha256)) {
                                matched = true;
                                break;
                            }
                        }
                        if (!matched) missing.push_back(req);
                    }
                    if (!missing.empty()) {
                        c.awaiting_hello = false;
                        c.awaiting_mods = true;
                        send_mod_manifest_to(c, missing);
                    } else {
                        finalize_client_join(c, sim, game_started, world_cfg);
                    }
                } else if (mt == MsgType::C2S_RequestModBundle) {
                    std::string mod_id = r.str();
                    if (r.ok() && c.awaiting_mods && mods::is_safe_mod_id(mod_id)) {
                        send_mod_bundle_to(c, mod_id);
                    }
                } else if (mt == MsgType::C2S_ModsReady) {
                    if (c.awaiting_mods) {
                        finalize_client_join(c, sim, game_started, world_cfg);
                    }
                } else if (mt == MsgType::C2S_Ping) {
                    uint32_t seq = r.u32();
                    if (r.ok()) {
                        ByteWriter pw;
                        pw.u32(seq);
                        queue_and_flush(c, build_frame(MsgType::S2C_Pong, pw.data()));
                    }
                } else if (c.awaiting_hello || c.awaiting_mods) {
                    continue;
                } else if (mt == MsgType::C2S_RequestFullState) {
                    if (game_started && c.full_reload_cd <= 0.0f) {
                        c.full_reload_cd = 2.0f;
                        c.world_synced = false;
                        send_full_reload_to(c, sim);
                    }
                } else if (mt == MsgType::C2S_RequestLobbyWorld) {
                    if (c.full_reload_cd <= 0.0f) {
                        c.full_reload_cd = 0.8f;
                        c.world_synced = false;
                        c.synced_world_hash = 0;
                        if (game_started) send_full_reload_to(c, sim);
                        else send_lobby_world_to(c, sim);
                    }
                } else if (mt == MsgType::C2S_WorldSynced) {
                    uint64_t h = r.u64();
                    if (r.ok() && h == compute_world_sync_hash(sim.state())) {
                        c.world_synced = true;
                        c.synced_world_hash = h;
                        lobby_dirty = true;
                    }
                } else if (mt == MsgType::C2S_SelectNation) {
                    if (game_started) continue;
                    if (c.cmd_tokens < 1.0f) continue;
                    c.cmd_tokens -= 1.0f;
                    NationId want = r.u16();
                    std::string name = r.str();
                    Color4 col = r.color4();
                    if (r.ok() && std::isfinite(col.r) && std::isfinite(col.g) && std::isfinite(col.b)) {
                        col.r = clamp_val(col.r, 0.0f, 1.0f);
                        col.g = clamp_val(col.g, 0.0f, 1.0f);
                        col.b = clamp_val(col.b, 0.0f, 1.0f);
                        col.a = 1.0f;
                        if (want == 0) {
                            if (!c.is_spectator && c.nation_id != 0) {
                                if (auto* old_n = sim.state().find_nation(c.nation_id)) {
                                    if (old_n->controller_peer_id == c.peer_id) {
                                        old_n->controller = ControllerType::AI;
                                        old_n->controller_peer_id = kPeerAi;
                                        old_n->disconnected_human = false;
                                    }
                                }
                            }
                            c.is_spectator = true;
                            c.nation_id = 0;
                            c.is_ready = false;
                            c.needs_full_mod_sync = true;
                            lobby_dirty = true;
                        } else {
                            bool taken = (!host_spectator_ && want == host_nation_);
                            for (const auto& oc : clients_) {
                                if (&oc != &c && !oc.closing && is_valid_socket(oc.fd) && !oc.is_spectator && oc.nation_id == want) {
                                    taken = true;
                                }
                            }
                            const Nation* want_n = sim.state().find_nation(want);
                            if (!taken && want_n && want_n->playable && want_n->alive) {
                                if (!c.is_spectator && c.nation_id != 0 && c.nation_id != want) {
                                    if (auto* old_n = sim.state().find_nation(c.nation_id)) {
                                        if (old_n->controller_peer_id == c.peer_id) {
                                            old_n->controller = ControllerType::AI;
                                            old_n->controller_peer_id = kPeerAi;
                                            old_n->disconnected_human = false;
                                        }
                                    }
                                }
                                c.is_spectator = false;
                                c.nation_id = want;
                                c.is_ready = false;
                                c.needs_full_mod_sync = true;
                                if (auto* new_n = sim.state().find_nation(want)) {
                                    new_n->controller = ControllerType::Human;
                                    new_n->controller_peer_id = c.peer_id;
                                    new_n->disconnected_human = false;
                                    if (!name.empty()) new_n->name = name.substr(0, 48);
                                    new_n->color = col;
                                    new_n->color.a = 1.0f;
                                }
                                lobby_dirty = true;
                            }
                        }
                    }
                } else if (mt == MsgType::C2S_SetReady) {
                    if (game_started) continue;
                    if (c.cmd_tokens < 1.0f) continue;
                    c.cmd_tokens -= 1.0f;
                    bool rdy = (r.u8() != 0);
                    if (r.ok()) {
                        c.is_ready = rdy;
                        lobby_dirty = true;
                    }
                } else if (mt == MsgType::C2S_SetSpectator) {
                    if (c.cmd_tokens < 1.0f) continue;
                    c.cmd_tokens -= 1.0f;
                    bool spec = (r.u8() != 0);
                    if (r.ok()) {
                        if (game_started && !spec) continue;
                        if (spec) {
                            if (c.nation_id != 0) {
                                if (auto* old_n = sim.state().find_nation(c.nation_id)) {
                                    if (old_n->controller_peer_id == c.peer_id) {
                                        old_n->controller = ControllerType::AI;
                                        old_n->controller_peer_id = kPeerAi;
                                        old_n->disconnected_human = false;
                                    }
                                }
                            }
                            c.is_spectator = true;
                            c.nation_id = 0;
                            c.is_ready = false;
                            c.needs_full_mod_sync = true;
                            lobby_dirty = true;
                        } else {
                            NationId picked = pick_unclaimed_nation(sim, c.peer_id, game_started);
                            if (picked != 0) {
                                c.is_spectator = false;
                                c.nation_id = picked;
                                c.is_ready = false;
                                lobby_dirty = true;
                            }
                        }
                    }
                } else if (mt == MsgType::C2S_Command) {
                    if (c.is_spectator || c.nation_id == 0) continue;
                    GameCommand cmd;
                    if (read_command(r, cmd)) {
                        // In lobby only nation name/color customization is permitted.
                        if (!game_started && cmd.type != CommandType::CustomizeNation) continue;
                        if (c.cmd_tokens < 1.0f) continue;
                        if (cmd.type == CommandType::SendProposal && c.diplo_tokens < 1.0f) continue;
                        c.cmd_tokens -= 1.0f;
                        if (cmd.type == CommandType::SendProposal) c.diplo_tokens -= 1.0f;
                        if (cmd.type == CommandType::CustomizeNation) cmd.nation_id = c.nation_id;
                        if (sim.apply_command(cmd, c.nation_id)) {
                            snapshot_dirty_ = true;
                        }
                        if (cmd.type == CommandType::CustomizeNation) lobby_dirty = true;
                    }
                } else if (mt == MsgType::C2S_ModNetMsg) {
                    if (c.mod_msg_tokens < 1.0f) continue;
                    std::string mod_id = r.str();
                    std::string tag = r.str();
                    std::string msg_payload = r.str();
                    if (!r.ok() || mod_id.empty() || mod_id.size() > 48 || !mods::is_safe_mod_id(mod_id) ||
                        tag.empty() || tag.size() > 48 || msg_payload.size() > 8192) {
                        continue;
                    }
                    if (c.mod_msg_bytes_budget < static_cast<float>(msg_payload.size())) continue;
                    c.mod_msg_tokens -= 1.0f;
                    c.mod_msg_bytes_budget -= static_cast<float>(msg_payload.size());
                    if (incoming_mod_msgs_.size() < 64) {
                        incoming_mod_msgs_.push_back({c.peer_id, false, std::move(mod_id),
                                                      std::move(tag), std::move(msg_payload)});
                    }
                }
            }
            if (invalid_frame) closed = true;
        }

        if (closed) {
            if (!c.is_spectator && c.nation_id != 0) {
                if (auto* nat = sim.state().find_nation(c.nation_id)) {
                    if (!game_started) {
                        nat->controller = ControllerType::AI;
                        nat->controller_peer_id = kPeerAi;
                        nat->disconnected_human = false;
                    } else {
                        nat->controller = ControllerType::Human;
                        nat->disconnected_human = true;
                        sim.state().diplomacy.push_event(
                            "Игрок " + (c.player_name.empty() ? nat->name : c.player_name) + " отключился");
                        snapshot_dirty_ = true;
                    }
                }
            }
            close_socket(c.fd);
            c.fd = kInvalidSocket;
            lobby_dirty = true;
        }
    }

    clients_.erase(
        std::remove_if(clients_.begin(), clients_.end(), [](const ClientSlot& c) { return !is_valid_socket(c.fd); }),
        clients_.end());

    if (lobby_dirty) {
        sync_nation_controllers(sim);
        broadcast_lobby(sim, game_started, world_cfg);
    }

    beacon_timer_ += dt;
    if ((!game_started || allow_midgame_join_) && beacon_timer_ >= 1.0f) {
        beacon_timer_ = 0.0f;
        send_beacon(static_cast<int>(sim.state().nations.size()), game_started);
    }

    snapshot_timer_ += dt;
    bool need_regular = (snapshot_timer_ >= snapshot_interval_sec_);
    bool need_dirty = (snapshot_dirty_ && dirty_snapshot_cd_ <= 0.0f);
    bool any_backlog_ready = false;
    for (const auto& c : clients_) {
        if (!c.closing && !c.awaiting_hello && !c.awaiting_mods &&
            c.needs_snapshot && c.tx_buf.size() <= kSnapshotResumeBytes) {
            any_backlog_ready = true;
            break;
        }
    }
    if (game_started && connected_clients() > 0 && (need_regular || need_dirty || any_backlog_ready)) {
        if (need_regular) snapshot_timer_ = 0.0f;
        if (need_dirty) {
            snapshot_dirty_ = false;
            dirty_snapshot_cd_ = kDirtySnapshotMinIntervalSec;
        }
        ByteWriter w;
        write_snapshot(w, sim.state());
        auto frame = build_frame(MsgType::S2C_StateSnapshot, w.data());
        for (auto& c : clients_) {
            if (c.closing || c.awaiting_hello || c.awaiting_mods || !is_valid_socket(c.fd)) continue;
            if (!need_regular && !need_dirty && !(c.needs_snapshot && c.tx_buf.size() <= kSnapshotResumeBytes)) {
                continue;
            }
            if (c.tx_buf.size() > kSnapshotBackpressureBytes) {
                c.needs_snapshot = true;
                continue;
            }
            c.needs_snapshot = false;
            queue_and_flush(c, frame);
        }
    }

    // Replicate filtered mod state deltas (public + per-nation private visibility)
    if (connected_clients() > 0) {
        const auto& st = sim.state();
        for (auto& c : clients_) {
            if (c.closing || c.awaiting_hello || c.awaiting_mods || !is_valid_socket(c.fd)) continue;
            bool need_delta = c.needs_full_mod_sync ||
                              (st.replicated_state_rev > c.last_replicated_rev) ||
                              (st.tile_nation_data_rev > c.last_tile_nation_data_rev);
            if (!need_delta || c.tx_buf.size() > kSnapshotBackpressureBytes) continue;
            ByteWriter dw;
            write_mod_state_delta(dw, st, c.nation_id, c.is_spectator,
                                  c.last_replicated_rev, c.last_tile_nation_data_rev,
                                  c.needs_full_mod_sync);
            queue_and_flush(c, build_frame(MsgType::S2C_ModStateDelta, dw.data()));
            c.last_replicated_rev = st.replicated_state_rev;
            c.last_tile_nation_data_rev = st.tile_nation_data_rev;
            c.needs_full_mod_sync = false;
        }
    }

    for (auto& c : clients_) {
        if (c.closing || !is_valid_socket(c.fd) || c.tx_buf.empty()) continue;
        bool dead = false;
        flush_tx_buf(c.fd, c.tx_buf, dead);
        if (dead) {
            c.closing = true;
            c.close_timer = 0.0f;
        }
    }
}

void LanHost::send_mod_msg_broadcast(const std::string& mod_id, const std::string& tag, const std::string& payload) {
    if (!is_valid_socket(listen_fd_) || mod_id.empty() || mod_id.size() > 48 ||
        !mods::is_safe_mod_id(mod_id) || tag.empty() || tag.size() > 48 || payload.size() > 8192) {
        return;
    }
    ByteWriter w;
    w.str(mod_id);
    w.str(tag);
    w.str(payload);
    auto frame = build_frame(MsgType::S2C_ModNetMsg, w.data());
    for (auto& c : clients_) {
        if (c.closing || c.awaiting_hello || c.awaiting_mods || !is_valid_socket(c.fd)) continue;
        queue_and_flush(c, frame);
    }
}

void LanHost::send_mod_msg_to(uint32_t peer_id, const std::string& mod_id, const std::string& tag,
                              const std::string& payload) {
    if (!is_valid_socket(listen_fd_) || mod_id.empty() || mod_id.size() > 48 ||
        !mods::is_safe_mod_id(mod_id) || tag.empty() || tag.size() > 48 || payload.size() > 8192) {
        return;
    }
    ByteWriter w;
    w.str(mod_id);
    w.str(tag);
    w.str(payload);
    auto frame = build_frame(MsgType::S2C_ModNetMsg, w.data());
    for (auto& c : clients_) {
        if (c.peer_id != peer_id || c.closing || c.awaiting_hello || c.awaiting_mods || !is_valid_socket(c.fd)) continue;
        queue_and_flush(c, frame);
        break;
    }
}

std::unordered_map<uint32_t, NationId> LanHost::collect_peer_nations() const {
    std::unordered_map<uint32_t, NationId> out;
    if (!host_spectator_ && host_nation_ != kNeutralNation) {
        out[kPeerHost] = host_nation_;
    }
    for (const auto& c : clients_) {
        if (!c.closing && !c.awaiting_hello && !c.awaiting_mods && is_valid_socket(c.fd) &&
            !c.is_spectator && c.nation_id != kNeutralNation) {
            out[c.peer_id] = c.nation_id;
        }
    }
    return out;
}

std::vector<IncomingModNetMsg> LanHost::drain_incoming_mod_msgs() {
    std::vector<IncomingModNetMsg> out;
    out.swap(incoming_mod_msgs_);
    return out;
}

// ---------- LanClient ----------

LanClient::~LanClient() {
    disconnect();
    stop_discovery();
}

void LanClient::start_discovery(uint16_t udp_discovery_port) {
    ensure_winsock();
    stop_discovery();
    udp_fd_ = from_native(socket(AF_INET, SOCK_DGRAM, 0));
    if (!is_valid_socket(udp_fd_)) return;
    sock_setsockopt_int(udp_fd_, SOL_SOCKET, SO_REUSEADDR, 1);
#ifdef SO_REUSEPORT
    sock_setsockopt_int(udp_fd_, SOL_SOCKET, SO_REUSEPORT, 1);
#endif
    set_nonblocking(udp_fd_);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(udp_discovery_port);
    if (bind(to_native(udp_fd_), reinterpret_cast<sockaddr*>(&addr), static_cast<SockLen>(sizeof(addr))) < 0) {
        close_socket(udp_fd_);
        udp_fd_ = kInvalidSocket;
    }
}

void LanClient::stop_discovery() {
    if (is_valid_socket(udp_fd_)) {
        close_socket(udp_fd_);
        udp_fd_ = kInvalidSocket;
    }
    discovered_.clear();
}

bool LanClient::connect_to(const std::string& ip, uint16_t port,
                           const std::string& player_name,
                           const std::string& password,
                           const std::vector<std::pair<std::string, std::string>>& local_mod_digests) {
    ensure_winsock();
    disconnect();
    last_error_.clear();
    pending_player_name_ = player_name;
    pending_password_hash_ = crypto::hash_lan_password(password);
    local_mod_digests_ = local_mod_digests;
    pending_mods_.clear();
    awaiting_mod_approval_ = false;
    downloading_mods_ = false;
    mods_installed_flag_ = false;
    mod_dl_index_ = 0;
    mod_dl_bytes_total_ = 0;
    mod_dl_bytes_done_ = 0;
    current_bundle_ = mods::ModBundle{};
    current_file_buf_.clear();
    current_file_rel_.clear();
    connect_elapsed_ = 0.0f;
    ping_timer_ = 0.0f;
    idle_timer_ = 0.0f;
    awaiting_ping_seq_ = 0;
    rtt_ms_ = -1;
    resync_req_cd_ = 0.0f;
    conn_status_ = ConnStatus::Connecting;

    fd_ = from_native(socket(AF_INET, SOCK_STREAM, 0));
    if (!is_valid_socket(fd_)) {
        close_with_error("Не удалось создать сокет");
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        close_with_error("Некорректный IP-адрес");
        return false;
    }

    set_nonblocking(fd_);
    configure_tcp_socket(fd_);

    int rc = connect(to_native(fd_), reinterpret_cast<sockaddr*>(&addr), static_cast<SockLen>(sizeof(addr)));
    int err = (rc < 0) ? last_sock_err() : 0;
    if (rc < 0 && !is_in_progress(err)) {
        close_with_error(is_conn_refused(err) ? "Соединение отклонено (хост недоступен)"
                                              : "Не удалось подключиться к хосту");
        return false;
    }
    if (rc < 0) {
        // Brief 50ms non-blocking poll so localhost connects/refuses synchronously without freezing UI over virtual LAN
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(to_native(fd_), &wfds);
        FD_SET(to_native(fd_), &efds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 50000;
#ifdef _WIN32
        int sel = select(0, nullptr, &wfds, &efds, &tv);
#else
        int sel = select(to_native(fd_) + 1, nullptr, &wfds, &efds, &tv);
#endif
        if (sel == 0) {
            // Still negotiating over virtual LAN / WAN -> finish asynchronously in tick() (8s timeout)
            return true;
        }
        if (sel < 0) {
            close_with_error("Не удалось подключиться к хосту");
            return false;
        }
        int so_err = 0;
        SockLen len = static_cast<SockLen>(sizeof(so_err));
        int gs = getsockopt(to_native(fd_), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len);
        if (gs < 0 || so_err != 0 || FD_ISSET(to_native(fd_), &efds)) {
            int fail_code = (so_err != 0) ? so_err : last_sock_err();
            close_with_error(is_conn_refused(fail_code) ? "Соединение отклонено (хост недоступен)"
                                                        : "Не удалось подключиться к хосту");
            return false;
        }
    }

    conn_status_ = ConnStatus::Connected;
    is_ready_ = false;
    is_spectator_ = false;

    send_hello();
    send_ping();
    return true;
}

void LanClient::send_hello() {
    ByteWriter w;
    w.str(pending_player_name_);
    w.str(pending_password_hash_);
    uint16_t mc = static_cast<uint16_t>(std::min<size_t>(local_mod_digests_.size(), 64));
    w.u16(mc);
    for (uint16_t i = 0; i < mc; ++i) {
        w.str(local_mod_digests_[i].first);
        w.str(local_mod_digests_[i].second);
    }
    send_frame(MsgType::C2S_Hello, w.data());
}

float LanClient::mod_download_progress() const {
    if (mod_dl_bytes_total_ == 0) return downloading_mods_ ? 0.0f : 1.0f;
    return clamp_val(static_cast<float>(mod_dl_bytes_done_) / static_cast<float>(mod_dl_bytes_total_), 0.0f, 1.0f);
}

bool LanClient::consume_mods_installed_flag() {
    bool v = mods_installed_flag_;
    mods_installed_flag_ = false;
    return v;
}

void LanClient::request_mod_downloads() {
    if (!is_connected() || !awaiting_mod_approval_ || downloading_mods_) return;
    if (pending_mods_.empty()) {
        awaiting_mod_approval_ = false;
        send_frame(MsgType::C2S_ModsReady, {});
        return;
    }
    downloading_mods_ = true;
    mod_dl_index_ = 0;
    mod_dl_bytes_done_ = 0;
    mod_dl_bytes_total_ = 0;
    for (const auto& m : pending_mods_) mod_dl_bytes_total_ += std::max<uint32_t>(1, m.total_bytes);
    current_bundle_ = mods::ModBundle{};
    current_bundle_.desc = pending_mods_[0];
    current_file_buf_.clear();
    current_file_rel_.clear();
    ByteWriter w;
    w.str(pending_mods_[0].id);
    send_frame(MsgType::C2S_RequestModBundle, w.data());
}

void LanClient::close_with_error(const std::string& msg) {
    if (is_valid_socket(fd_)) {
        close_socket(fd_);
        fd_ = kInvalidSocket;
    }
    rx_buf_.clear();
    tx_buf_.clear();
    assigned_peer_id_ = 0;
    is_ready_ = false;
    rtt_ms_ = -1;
    awaiting_ping_seq_ = 0;
    last_error_ = msg;
    conn_status_ = ConnStatus::Error;
}

void LanClient::disconnect() {
    if (is_valid_socket(fd_)) {
        close_socket(fd_);
        fd_ = kInvalidSocket;
    }
    rx_buf_.clear();
    tx_buf_.clear();
    assigned_peer_id_ = 0;
    is_ready_ = false;
    is_spectator_ = false;
    awaiting_mod_approval_ = false;
    downloading_mods_ = false;
    pending_mods_.clear();
    rtt_ms_ = -1;
    awaiting_ping_seq_ = 0;
    connect_elapsed_ = 0.0f;
    syncing_map_ = false;
    sync_elapsed_ = 0.0f;
    sync_req_cd_ = 0.0f;
    local_world_hash_ = 0;
    expected_world_hash_ = 0;
    map_rx_progress_ = 0.0f;
    incoming_mod_msgs_.clear();
    conn_status_ = ConnStatus::Idle;
}

void LanClient::send_frame(MsgType type, const std::vector<uint8_t>& payload) {
    if (!is_valid_socket(fd_) || conn_status_ != ConnStatus::Connected) return;
    auto frame = build_frame(type, payload);
    tx_buf_.insert(tx_buf_.end(), frame.begin(), frame.end());
    bool dead = false;
    flush_tx_buf(fd_, tx_buf_, dead);
    if (dead) close_with_error("Соединение с хостом разорвано");
}

void LanClient::send_ping() {
    if (!is_connected()) return;
    uint32_t seq = ping_seq_++;
    if (awaiting_ping_seq_ == 0) {
        awaiting_ping_seq_ = seq;
        awaiting_ping_elapsed_ = 0.0f;
    }
    ByteWriter w;
    w.u32(seq);
    send_frame(MsgType::C2S_Ping, w.data());
}

void LanClient::request_full_state() {
    if (!is_connected() || resync_req_cd_ > 0.0f) return;
    resync_req_cd_ = 2.0f;
    send_frame(MsgType::C2S_RequestFullState, {});
}

void LanClient::request_lobby_world() {
    if (!is_connected() || sync_req_cd_ > 0.0f) return;
    sync_req_cd_ = 2.0f;
    send_frame(MsgType::C2S_RequestLobbyWorld, {});
}

void LanClient::send_world_synced(uint64_t hash) {
    if (!is_connected()) return;
    ByteWriter w;
    w.u64(hash);
    send_frame(MsgType::C2S_WorldSynced, w.data());
}

void LanClient::send_select_nation(NationId nid, const std::string& name, const Color4& color) {
    ByteWriter w;
    w.u16(nid);
    w.str(name);
    w.color4(color);
    send_frame(MsgType::C2S_SelectNation, w.data());
}

void LanClient::send_set_ready(bool ready) {
    ByteWriter w;
    w.u8(ready ? 1 : 0);
    send_frame(MsgType::C2S_SetReady, w.data());
}

void LanClient::send_set_spectator(bool spectator) {
    ByteWriter w;
    w.u8(spectator ? 1 : 0);
    send_frame(MsgType::C2S_SetSpectator, w.data());
}

void LanClient::send_command(const GameCommand& cmd) {
    if (is_spectator_) return;
    ByteWriter w;
    write_command(w, cmd);
    send_frame(MsgType::C2S_Command, w.data());
}

void LanClient::send_mod_msg_to_host(const std::string& mod_id, const std::string& tag, const std::string& payload) {
    if (!is_connected() || mod_id.empty() || mod_id.size() > 48 || !mods::is_safe_mod_id(mod_id) ||
        tag.empty() || tag.size() > 48 || payload.size() > 8192) {
        return;
    }
    ByteWriter w;
    w.str(mod_id);
    w.str(tag);
    w.str(payload);
    send_frame(MsgType::C2S_ModNetMsg, w.data());
}

std::vector<IncomingModNetMsg> LanClient::drain_incoming_mod_msgs() {
    std::vector<IncomingModNetMsg> out;
    out.swap(incoming_mod_msgs_);
    return out;
}

void LanClient::poll_udp(float dt) {
    for (auto& h : discovered_) h.age += dt;
    if (is_valid_socket(udp_fd_)) {
        uint8_t buf[512];
        sockaddr_in from{};
        SockLen flen = static_cast<SockLen>(sizeof(from));
        for (;;) {
            ptrdiff_t n = sock_recvfrom(udp_fd_, buf, sizeof(buf), from, flen);
            if (n <= 0) break;
            ByteReader r(buf, static_cast<size_t>(n));
            if (r.u32() != kProtocolMagic) continue;
            uint16_t port = r.u16();
            uint8_t pcnt = r.u8();
            uint8_t maxp = r.u8();
            std::string hname = r.str();
            if (!r.ok()) continue;
            bool game_started = false;
            bool allow_midgame = true;
            bool password_protected = false;
            if (r.remaining() > 0) {
                uint8_t bflags = r.u8();
                game_started = (bflags & 1) != 0;
                allow_midgame = (bflags & 2) != 0;
                password_protected = (bflags & 4) != 0;
            }

            char ipstr[INET_ADDRSTRLEN]{};
            inet_ntop(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));
            std::string ip(ipstr);

            bool updated = false;
            for (auto& h : discovered_) {
                if (h.ip == ip && h.port == port) {
                    h.host_name = hname;
                    h.player_count = pcnt;
                    h.max_players = maxp;
                    h.age = 0.0f;
                    h.game_started = game_started;
                    h.allow_midgame_join = allow_midgame;
                    h.password_protected = password_protected;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                discovered_.push_back({ip, port, hname, pcnt, maxp, 0.0f, game_started, allow_midgame, password_protected});
            }
        }
    }
    discovered_.erase(
        std::remove_if(discovered_.begin(), discovered_.end(),
                       [](const DiscoveredHost& h) { return h.age > 5.0f; }),
        discovered_.end());
}

bool LanClient::tick(float dt, Simulation& sim, bool& out_snapshot_applied, bool& out_lobby_updated, bool& out_full_reload) {
    out_snapshot_applied = false;
    out_lobby_updated = false;
    out_full_reload = false;
    poll_udp(dt);

    if (!is_valid_socket(fd_)) return false;

    if (conn_status_ == ConnStatus::Connecting) {
        connect_elapsed_ += dt;
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(to_native(fd_), &wfds);
        FD_SET(to_native(fd_), &efds);
        timeval tv{};
#ifdef _WIN32
        int sel = select(0, nullptr, &wfds, &efds, &tv);
#else
        int sel = select(to_native(fd_) + 1, nullptr, &wfds, &efds, &tv);
#endif
        if (sel > 0) {
            int so_err = 0;
            SockLen len = static_cast<SockLen>(sizeof(so_err));
            int gs = getsockopt(to_native(fd_), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len);
            if (gs < 0 || so_err != 0 || FD_ISSET(to_native(fd_), &efds)) {
                int fail_code = (so_err != 0) ? so_err : last_sock_err();
                close_with_error(is_conn_refused(fail_code) ? "Соединение отклонено (хост недоступен)"
                                                            : "Не удалось подключиться к хосту");
                return false;
            }
            conn_status_ = ConnStatus::Connected;
            is_ready_ = false;
            is_spectator_ = false;
            idle_timer_ = 0.0f;
            ping_timer_ = 0.0f;
            send_hello();
            send_ping();
        } else if (connect_elapsed_ >= kConnectTimeoutSec) {
            close_with_error(tr("Connection timeout (8s - check LAN / port)", "Таймаут подключения (8с — проверьте сеть / порт)"));
            return false;
        } else {
            return false;
        }
    }

    if (resync_req_cd_ > 0.0f) resync_req_cd_ = std::max(0.0f, resync_req_cd_ - dt);
    if (sync_req_cd_ > 0.0f) sync_req_cd_ = std::max(0.0f, sync_req_cd_ - dt);
    if (awaiting_ping_seq_ != 0) awaiting_ping_elapsed_ += dt;

    bool tx_dead = false;
    if (!tx_buf_.empty()) flush_tx_buf(fd_, tx_buf_, tx_dead);

    bool closed = false;
    bool got_data = false;
    recv_into_buf(fd_, rx_buf_, closed, got_data);
    if (tx_dead) closed = true;
    if (got_data) idle_timer_ = 0.0f;
    else idle_timer_ += dt;

    ping_timer_ += dt;
    if (ping_timer_ >= kPingIntervalSec) {
        ping_timer_ = 0.0f;
        send_ping();
    }

    bool start_received = false;
    bool kicked = false;
    bool invalid_frame = false;
    MsgType mt;
    std::vector<uint8_t> payload;
    while (pop_frame(rx_buf_, mt, payload, invalid_frame)) {
        ByteReader r(payload.data(), payload.size());
        if (mt == MsgType::S2C_Pong) {
            uint32_t seq = r.u32();
            if (r.ok() && seq == awaiting_ping_seq_) {
                rtt_ms_ = static_cast<int>(std::lround(awaiting_ping_elapsed_ * 1000.0f));
                awaiting_ping_seq_ = 0;
            }
        } else if (mt == MsgType::S2C_LobbyState || mt == MsgType::S2C_StartGame) {
            if (read_lobby(r, lobby_)) {
                assigned_nation_ = lobby_.assigned_nation;
                assigned_peer_id_ = lobby_.assigned_peer_id;
                is_spectator_ = (assigned_nation_ == 0);
                for (const auto& p : lobby_.participants) {
                    if (p.peer_id == assigned_peer_id_) {
                        is_spectator_ = p.is_spectator;
                        is_ready_ = p.is_ready;
                        break;
                    }
                }
                sim.state().rules = lobby_.rules;
                expected_world_hash_ = lobby_.world_hash;
                local_world_hash_ = compute_world_sync_hash(sim.state());
                if (expected_world_hash_ != 0) {
                    if (expected_world_hash_ != local_world_hash_) {
                        if (!syncing_map_) {
                            syncing_map_ = true;
                            sync_elapsed_ = 0.0f;
                            map_rx_progress_ = 0.0f;
                        }
                        if (mt == MsgType::S2C_LobbyState) {
                            request_lobby_world();
                        } else {
                            request_full_state();
                        }
                    } else {
                        syncing_map_ = false;
                        sync_elapsed_ = 0.0f;
                        map_rx_progress_ = 1.0f;
                        send_world_synced(local_world_hash_);
                    }
                }
                out_lobby_updated = true;
                if (mt == MsgType::S2C_StartGame) start_received = true;
            }
        } else if (mt == MsgType::S2C_StateSnapshot) {
            if (read_snapshot(r, sim.state())) {
                out_snapshot_applied = true;
            } else {
                request_full_state();
            }
        } else if (mt == MsgType::S2C_FullWorldReload || mt == MsgType::S2C_LobbyWorldData) {
            NationId assigned = r.u16();
            uint32_t peer_id = r.u32();
            if (r.ok() && read_full_state(r, sim.state())) {
                assigned_nation_ = assigned;
                assigned_peer_id_ = peer_id;
                is_spectator_ = (assigned_nation_ == 0);
                resync_req_cd_ = 0.0f;
                local_world_hash_ = compute_world_sync_hash(sim.state());
                send_world_synced(local_world_hash_);
                map_rx_progress_ = 1.0f;
                if (expected_world_hash_ == 0 || local_world_hash_ == expected_world_hash_) {
                    syncing_map_ = false;
                    sync_elapsed_ = 0.0f;
                }
                last_reload_was_lobby_ = (mt == MsgType::S2C_LobbyWorldData);
                out_full_reload = true;
            }
        } else if (mt == MsgType::S2C_ModManifestList) {
            uint16_t mc = r.u16();
            pending_mods_.clear();
            if (r.ok() && mc <= 64) {
                pending_mods_.reserve(mc);
                for (uint16_t i = 0; i < mc; ++i) {
                    mods::ModDescriptor d;
                    d.id = r.str();
                    d.name = r.str();
                    d.version = r.str();
                    d.author = r.str();
                    d.description = r.str();
                    d.sha256 = r.str();
                    d.total_bytes = r.u32();
                    d.caps = r.u32();
                    if (r.remaining() >= 1) {
                        uint8_t kv = r.u8();
                        d.kind = (kv == 1) ? mods::ModKind::TotalConversion : mods::ModKind::Addon;
                    }
                    if (!r.ok()) break;
                    pending_mods_.push_back(std::move(d));
                }
                if (!pending_mods_.empty()) {
                    // Never auto-download or auto-install; wait for explicit user approval.
                    awaiting_mod_approval_ = true;
                    downloading_mods_ = false;
                    out_lobby_updated = true;
                }
            }
        } else if (mt == MsgType::S2C_ModChunk) {
            if (!downloading_mods_ || mod_dl_index_ >= pending_mods_.size()) continue;
            std::string mid = r.str();
            uint16_t fi = r.u16();
            uint16_t total_files = r.u16();
            std::string rel = r.str();
            uint32_t offset = r.u32();
            uint32_t total_sz = r.u32();
            uint32_t chunk_len = r.u32();
            if (!r.ok() || mid != pending_mods_[mod_dl_index_].id || total_files == 0 ||
                total_files > mods::kMaxModFiles || total_sz > mods::kMaxModSingleFileBytes ||
                offset + chunk_len > total_sz || chunk_len > r.remaining()) {
                close_with_error(tr("Invalid mod chunk received from host", "Получен некорректный фрагмент мода от хоста"));
                kicked = true;
                break;
            }
            if (offset == 0) {
                current_file_rel_ = rel;
                current_file_idx_ = fi;
                current_file_total_ = total_files;
                current_file_buf_.assign(total_sz, 0);
            }
            if (chunk_len > 0 && current_file_buf_.size() == total_sz) {
                std::memcpy(current_file_buf_.data() + offset, payload.data() + r.pos(), chunk_len);
                mod_dl_bytes_done_ += chunk_len;
            }
            if (offset + chunk_len == total_sz) {
                mods::ModBundleFile mf;
                mf.rel_path = current_file_rel_;
                mf.bytes = std::move(current_file_buf_);
                current_bundle_.files.push_back(std::move(mf));
                current_file_buf_.clear();
                if (fi + 1 >= total_files) {
                    std::string err;
                    if (!mods::unpack_and_install_mod_bundle(mods_install_dir_, current_bundle_,
                                                             pending_mods_[mod_dl_index_].sha256, &err)) {
                        close_with_error(std::string(tr("Mod verification failed: ", "Ошибка проверки мода: ")) + err);
                        kicked = true;
                        break;
                    }
                    ++mod_dl_index_;
                    if (mod_dl_index_ < pending_mods_.size()) {
                        current_bundle_ = mods::ModBundle{};
                        current_bundle_.desc = pending_mods_[mod_dl_index_];
                        ByteWriter rw;
                        rw.str(pending_mods_[mod_dl_index_].id);
                        send_frame(MsgType::C2S_RequestModBundle, rw.data());
                    } else {
                        downloading_mods_ = false;
                        awaiting_mod_approval_ = false;
                        mods_installed_flag_ = true;
                        send_frame(MsgType::C2S_ModsReady, {});
                    }
                }
            }
        } else if (mt == MsgType::S2C_ModNetMsg) {
            std::string mod_id = r.str();
            std::string tag = r.str();
            std::string msg_payload = r.str();
            if (r.ok() && !mod_id.empty() && mod_id.size() <= 48 && mods::is_safe_mod_id(mod_id) &&
                !tag.empty() && tag.size() <= 48 && msg_payload.size() <= 8192 &&
                incoming_mod_msgs_.size() < 64) {
                incoming_mod_msgs_.push_back({kPeerHost, true, std::move(mod_id),
                                              std::move(tag), std::move(msg_payload)});
            }
        } else if (mt == MsgType::S2C_ModStateDelta) {
            apply_mod_state_delta(r, sim.state());
        } else if (mt == MsgType::S2C_Kicked) {
            std::string reason = r.str();
            close_with_error(reason.empty() ? "Хост исключил вас из комнаты" : reason);
            kicked = true;
            break;
        }
    }
    if (!kicked && (closed || invalid_frame || idle_timer_ >= kIdleTimeoutSec)) {
        close_with_error(idle_timer_ >= kIdleTimeoutSec ? "Таймаут ответа хоста (18с)" : "Соединение с хостом разорвано");
        return false;
    }
    if (kicked) return false;
    bool rx_world_frame = false;
    if (rx_buf_.size() >= 5) {
        uint32_t flen = 0;
        for (int i = 0; i < 4; ++i) flen |= (static_cast<uint32_t>(rx_buf_[i]) << (i * 8));
        auto ftype = static_cast<MsgType>(rx_buf_[4]);
        if ((ftype == MsgType::S2C_LobbyWorldData || ftype == MsgType::S2C_FullWorldReload) &&
            flen > 1 && flen <= kMaxFrameBytes) {
            rx_world_frame = true;
            syncing_map_ = true;
            map_rx_progress_ = clamp_val(static_cast<float>(rx_buf_.size() - 5) /
                                         static_cast<float>(flen - 1), 0.0f, 0.99f);
        }
    }
    if (syncing_map_) {
        sync_elapsed_ += dt;
        if (!rx_world_frame && sync_req_cd_ <= 0.0f && expected_world_hash_ != 0 &&
            expected_world_hash_ != local_world_hash_) {
            request_lobby_world();
        }
    }
    return start_received;
}

} // namespace ch::net
