#pragma once

#include "mods/mod_manager.hpp"
#include "net/protocol.hpp"
#include "simulation/simulation.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ch::net {

#ifdef _WIN32
using SocketHandle = uintptr_t;
constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(~uintptr_t(0));
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
#endif

inline bool is_valid_socket(SocketHandle s) {
    return s != kInvalidSocket;
}

// Returns preferred LAN IPv4 (prioritizing virtual LAN 10.99.x.y, then private LAN IPv4, fallback 127.0.0.1).
std::string detect_preferred_lan_ip();

struct DiscoveredHost {
    std::string ip;
    uint16_t port = kDefaultTcpPort;
    std::string host_name;
    int player_count = 1;
    int max_players = 6;
    float age = 0.0f;
    bool game_started = false;
    bool allow_midgame_join = true;
    bool password_protected = false;
};

struct IncomingModNetMsg {
    uint32_t sender_peer_id = 0;
    bool sender_is_host = false;
    std::string mod_id;
    std::string tag;
    std::string payload;
};

struct ClientSlot {
    SocketHandle fd = kInvalidSocket;
    uint32_t peer_id = 0;
    std::string player_name;
    NationId nation_id = 0;
    bool is_ready = false;
    bool is_spectator = false;
    bool awaiting_hello = true;
    bool awaiting_mods = false;
    bool world_synced = false;
    uint64_t synced_world_hash = 0;
    bool needs_snapshot = false;
    bool closing = false;
    bool shutdown_sent = false;
    float close_timer = 0.0f;
    float idle_timer = 0.0f;
    float full_reload_cd = 0.0f;
    float cmd_tokens = 40.0f;
    float diplo_tokens = 5.0f;
    float mod_msg_tokens = 20.0f;
    float mod_msg_bytes_budget = 65536.0f;
    uint32_t last_replicated_rev = 0;
    uint32_t last_tile_nation_data_rev = 0;
    bool needs_full_mod_sync = true;
    std::vector<uint8_t> rx_buf;
    std::vector<uint8_t> tx_buf;
};

enum class ConnStatus : uint8_t {
    Idle = 0,
    Connecting = 1,
    Connected = 2,
    Error = 3
};

class LanHost {
public:
    LanHost() = default;
    ~LanHost();

    bool start(uint16_t tcp_port = kDefaultTcpPort, const std::string& host_name = "CollapseHex Host",
               uint16_t udp_discovery_port = kDiscoveryUdpPort);
    void stop();
    bool is_running() const { return is_valid_socket(listen_fd_); }
    uint16_t port() const { return tcp_port_; }
    int connected_clients() const;
    const std::string& last_error() const { return last_error_; }

    void set_allow_midgame_join(bool allow) { allow_midgame_join_ = allow; }
    bool allow_midgame_join() const { return allow_midgame_join_; }
    void set_password(const std::string& password);
    bool is_password_protected() const { return !password_hash_.empty(); }
    void set_required_mods(const std::vector<mods::ModDescriptor>& descs);
    const std::vector<mods::ModDescriptor>& required_mods() const { return required_mods_; }
    void set_snapshot_hz(float hz);

    void set_room_name(const std::string& name) { host_name_ = name.empty() ? "CollapseHex Room" : name.substr(0, 48); }
    const std::string& room_name() const { return host_name_; }
    void set_host_nation(NationId id) { host_nation_ = id; }
    NationId host_nation() const { return host_nation_; }
    void set_host_ready(bool r) { host_ready_ = r; }
    bool host_ready() const { return host_ready_; }
    void set_host_spectator(bool s) { host_spectator_ = s; if (s) host_ready_ = false; }
    bool host_spectator() const { return host_spectator_; }
    void set_host_status(const std::string& st) { host_status_ = st; }
    const std::string& host_status() const { return host_status_; }

    void set_custom_scenario(bool custom, const std::string& name) {
        is_custom_scenario_ = custom;
        scenario_name_ = name;
    }
    bool is_custom_scenario() const { return is_custom_scenario_; }
    bool is_nation_taken_by_client(NationId nid) const;
    void sync_nation_controllers(Simulation& sim) const;
    void reassign_clients_after_regen(Simulation& sim);
    bool hand_disconnected_nation_to_ai(Simulation& sim, NationId nid);

    bool kick_client(uint32_t peer_id, Simulation& sim, bool game_started, const WorldGenConfig& world_cfg,
                     const std::string& reason = "Хост исключил вас из комнаты");
    bool set_client_spectator(uint32_t peer_id, bool spec, Simulation& sim, bool game_started,
                              const WorldGenConfig& world_cfg);
    bool cycle_client_nation(uint32_t peer_id, Simulation& sim, bool game_started,
                             const WorldGenConfig& world_cfg);
    std::vector<LobbyParticipant> build_participants() const;

    // Call each frame: accepts clients, processes incoming commands onto authoritative Simulation,
    // sends UDP discovery beacon and state snapshots.
    void tick(float dt, Simulation& sim, bool game_started, const WorldGenConfig& world_cfg);

    void broadcast_start(Simulation& sim, const WorldGenConfig& world_cfg);
    void broadcast_lobby(const Simulation& sim, bool game_started, const WorldGenConfig& world_cfg);
    void broadcast_lobby_world(const Simulation& sim);
    void broadcast_full_reload(const Simulation& sim);
    void send_mod_msg_broadcast(const std::string& mod_id, const std::string& tag, const std::string& payload);
    void send_mod_msg_to(uint32_t peer_id, const std::string& mod_id, const std::string& tag, const std::string& payload);
    std::vector<IncomingModNetMsg> drain_incoming_mod_msgs();
    std::unordered_map<uint32_t, NationId> collect_peer_nations() const;

private:
    SocketHandle listen_fd_ = kInvalidSocket;
    SocketHandle udp_fd_ = kInvalidSocket;
    uint16_t tcp_port_ = kDefaultTcpPort;
    uint16_t udp_port_ = kDiscoveryUdpPort;
    std::string host_name_ = "CollapseHex Host";
    std::string host_status_ = "Configuring game";
    std::string last_error_;
    NationId host_nation_ = 1;
    bool host_ready_ = false;
    bool host_spectator_ = false;
    bool is_custom_scenario_ = false;
    bool allow_midgame_join_ = true;
    std::string password_hash_;
    std::vector<mods::ModDescriptor> required_mods_;
    float snapshot_interval_sec_ = 0.10f;
    std::string scenario_name_;
    uint32_t next_peer_id_ = 2;
    uint32_t world_revision_ = 1;
    float beacon_timer_ = 0.0f;
    float snapshot_timer_ = 0.0f;
    float dirty_snapshot_cd_ = 0.0f;
    bool snapshot_dirty_ = false;
    std::vector<ClientSlot> clients_;
    std::vector<IncomingModNetMsg> incoming_mod_msgs_;

    void accept_new_clients(Simulation& sim, bool game_started, const WorldGenConfig& world_cfg);
    void finalize_client_join(ClientSlot& c, Simulation& sim, bool game_started, const WorldGenConfig& world_cfg);
    void send_mod_manifest_to(ClientSlot& c, const std::vector<mods::ModDescriptor>& missing);
    void send_mod_bundle_to(ClientSlot& c, const std::string& mod_id);
    void send_lobby_to(ClientSlot& c, const Simulation& sim, bool game_started, const WorldGenConfig& world_cfg);
    void send_lobby_world_to(ClientSlot& c, const Simulation& sim);
    void send_full_reload_to(ClientSlot& c, const Simulation& sim);
    void send_beacon(int num_nations, bool game_started);
    NationId pick_unclaimed_nation(const Simulation& sim, uint32_t skip_peer_id, bool prefer_disconnected = false) const;
};

class LanClient {
public:
    LanClient() = default;
    ~LanClient();

    void start_discovery(uint16_t udp_discovery_port = kDiscoveryUdpPort);
    void stop_discovery();

    bool connect_to(const std::string& ip, uint16_t port = kDefaultTcpPort,
                    const std::string& player_name = "Player",
                    const std::string& password = "",
                    const std::vector<std::pair<std::string, std::string>>& local_mod_digests = {});
    void set_mods_install_dir(const std::string& dir) { mods_install_dir_ = dir; }
    bool has_pending_mod_prompt() const { return awaiting_mod_approval_; }
    const std::vector<mods::ModDescriptor>& pending_host_mods() const { return pending_mods_; }
    bool is_downloading_mods() const { return downloading_mods_; }
    float mod_download_progress() const;
    bool consume_mods_installed_flag();
    void request_mod_downloads();
    void disconnect();
    bool is_connected() const { return is_valid_socket(fd_) && conn_status_ == ConnStatus::Connected; }
    bool is_connecting() const { return is_valid_socket(fd_) && conn_status_ == ConnStatus::Connecting; }
    ConnStatus conn_status() const { return conn_status_; }
    int rtt_ms() const { return rtt_ms_; }
    float connect_elapsed() const { return connect_elapsed_; }
    void clear_error() { last_error_.clear(); if (!is_valid_socket(fd_)) conn_status_ = ConnStatus::Idle; }

    void send_select_nation(NationId nid, const std::string& name, const Color4& color);
    void send_set_ready(bool ready);
    void send_set_spectator(bool spectator);
    void send_command(const GameCommand& cmd);
    void request_lobby_world();
    void send_world_synced(uint64_t hash);
    void send_mod_msg_to_host(const std::string& mod_id, const std::string& tag, const std::string& payload);
    std::vector<IncomingModNetMsg> drain_incoming_mod_msgs();

    // Polls discovery beacons & incoming TCP messages.
    // Returns true if a start-game packet was received this tick.
    bool tick(float dt, Simulation& sim, bool& out_snapshot_applied, bool& out_lobby_updated, bool& out_full_reload);

    const std::vector<DiscoveredHost>& discovered_hosts() const { return discovered_; }
    const LobbyState& lobby_state() const { return lobby_; }
    NationId assigned_nation() const { return assigned_nation_; }
    uint32_t assigned_peer_id() const { return assigned_peer_id_; }
    bool is_spectator() const { return is_spectator_; }
    bool is_ready() const { return is_ready_; }
    bool last_reload_was_lobby() const { return last_reload_was_lobby_; }
    bool is_syncing_map() const { return syncing_map_; }
    float map_sync_progress() const { return map_rx_progress_; }
    float map_sync_elapsed() const { return sync_elapsed_; }
    uint64_t local_world_hash() const { return local_world_hash_; }
    const std::string& last_error() const { return last_error_; }

private:
    SocketHandle fd_ = kInvalidSocket;
    SocketHandle udp_fd_ = kInvalidSocket;
    std::vector<uint8_t> rx_buf_;
    std::vector<uint8_t> tx_buf_;
    std::vector<DiscoveredHost> discovered_;
    LobbyState lobby_;
    NationId assigned_nation_ = 0;
    uint32_t assigned_peer_id_ = 0;
    bool is_spectator_ = false;
    bool is_ready_ = false;
    bool last_reload_was_lobby_ = false;
    ConnStatus conn_status_ = ConnStatus::Idle;
    std::string last_error_;
    std::string pending_player_name_;
    std::string pending_password_hash_;
    std::vector<std::pair<std::string, std::string>> local_mod_digests_;
    std::string mods_install_dir_ = "mods";
    std::vector<mods::ModDescriptor> pending_mods_;
    bool awaiting_mod_approval_ = false;
    bool downloading_mods_ = false;
    bool mods_installed_flag_ = false;
    size_t mod_dl_index_ = 0;
    uint64_t mod_dl_bytes_total_ = 0;
    uint64_t mod_dl_bytes_done_ = 0;
    mods::ModBundle current_bundle_;
    std::vector<uint8_t> current_file_buf_;
    std::string current_file_rel_;
    uint16_t current_file_idx_ = 0;
    uint16_t current_file_total_ = 0;
    float connect_elapsed_ = 0.0f;
    float ping_timer_ = 0.0f;
    float idle_timer_ = 0.0f;
    uint32_t ping_seq_ = 1;
    uint32_t awaiting_ping_seq_ = 0;
    float awaiting_ping_elapsed_ = 0.0f;
    int rtt_ms_ = -1;
    float resync_req_cd_ = 0.0f;
    bool syncing_map_ = false;
    float sync_elapsed_ = 0.0f;
    float sync_req_cd_ = 0.0f;
    uint64_t local_world_hash_ = 0;
    uint64_t expected_world_hash_ = 0;
    float map_rx_progress_ = 0.0f;
    std::vector<IncomingModNetMsg> incoming_mod_msgs_;

    void send_frame(MsgType type, const std::vector<uint8_t>& payload);
    void send_hello();
    void send_ping();
    void request_full_state();
    void poll_udp(float dt);
    void close_with_error(const std::string& msg);
};

} // namespace ch::net
