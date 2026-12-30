#include "simulation/diplomacy.hpp"
#include "simulation/game_state.hpp"
#include "simulation/logistics.hpp"
#include "simulation/pathfinding.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <queue>

namespace ch {

namespace {

std::string nation_name_safe(const GameState& state, NationId id) {
    if (const auto* n = state.find_nation(id)) return n->name;
    return "Страна #" + std::to_string(id);
}

float nation_power(const GameState& state, NationId id) {
    const Nation* n = state.find_nation(id);
    if (!n) return 1.0f;
    return std::max(1.0f, n->tile_count * 4.0f + n->total_light * 1.0f + n->total_heavy * 2.5f + n->total_metal_rate * 2.0f);
}

int count_shared_border_edges(const GameState& state, NationId a, NationId b, int* out_border_divs = nullptr) {
    int edges = 0;
    int divs = 0;
    for (const auto& t : state.tiles) {
        if (t.biome == Biome::Water || t.owner != a) continue;
        bool touches_b = false;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && nb < static_cast<TileId>(state.tiles.size()) &&
                state.tiles[nb].biome != Biome::Water && state.tiles[nb].owner == b) {
                ++edges;
                touches_b = true;
            }
        }
        if (out_border_divs && touches_b) {
            for (const auto& d : state.divisions) {
                if (!d.embarked && d.owner == a && d.tile == t.id) ++divs;
            }
        }
    }
    if (out_border_divs) {
        for (const auto& t : state.tiles) {
            if (t.biome == Biome::Water || t.owner != b) continue;
            bool touches_a = false;
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && nb < static_cast<TileId>(state.tiles.size()) &&
                    state.tiles[nb].biome != Biome::Water && state.tiles[nb].owner == a) {
                    touches_a = true;
                    break;
                }
            }
            if (touches_a) {
                for (const auto& d : state.divisions) {
                    if (!d.embarked && d.owner == b && d.tile == t.id) ++divs;
                }
            }
        }
        *out_border_divs = divs;
    }
    return edges;
}

} // namespace

void DiplomacyState::init_for_nations(const std::vector<Nation>& nations) {
    pairs.clear();
    proposals.clear();
    obligations.clear();
    war_alerts.clear();
    recent_events.clear();
    next_proposal_id = 1;
    next_obligation_id = 1;
    next_war_alert_id = 1;
    for (size_t i = 0; i < nations.size(); ++i) {
        for (size_t j = i + 1; j < nations.size(); ++j) {
            DiploPair dp;
            dp.a = std::min(nations[i].id, nations[j].id);
            dp.b = std::max(nations[i].id, nations[j].id);
            dp.status = DiploStatus::Neutral;
            dp.relation = 0.0f;
            pairs.push_back(dp);
        }
    }
}

DiploPair* DiplomacyState::get_pair(NationId a, NationId b) {
    if (a == b || a == kNeutralNation || b == kNeutralNation) return nullptr;
    NationId lo = std::min(a, b), hi = std::max(a, b);
    for (auto& p : pairs) {
        if (p.a == lo && p.b == hi) return &p;
    }
    DiploPair dp;
    dp.a = lo;
    dp.b = hi;
    pairs.push_back(dp);
    return &pairs.back();
}

const DiploPair* DiplomacyState::get_pair(NationId a, NationId b) const {
    if (a == b || a == kNeutralNation || b == kNeutralNation) return nullptr;
    NationId lo = std::min(a, b), hi = std::max(a, b);
    for (const auto& p : pairs) {
        if (p.a == lo && p.b == hi) return &p;
    }
    return nullptr;
}

DiploStatus DiplomacyState::status(NationId a, NationId b) const {
    if (a == b) return DiploStatus::Ally;
    if (a == kNeutralNation || b == kNeutralNation) return DiploStatus::Neutral;
    const auto* p = get_pair(a, b);
    return p ? p->status : DiploStatus::Neutral;
}

float DiplomacyState::relation(NationId a, NationId b) const {
    if (a == b) return 100.0f;
    const auto* p = get_pair(a, b);
    return p ? p->relation : 0.0f;
}

bool DiplomacyState::are_at_war(NationId a, NationId b) const {
    if (a == b || a == kNeutralNation || b == kNeutralNation) return false;
    return status(a, b) == DiploStatus::War;
}

bool DiplomacyState::are_allied(NationId a, NationId b) const {
    if (a == kNeutralNation || b == kNeutralNation) return false;
    if (a == b) return true;
    return status(a, b) == DiploStatus::Ally;
}

bool DiplomacyState::has_access(NationId mover, NationId host) const {
    if (mover == host) return true;
    if (host == kNeutralNation) return true;
    const auto* p = get_pair(mover, host);
    if (!p) return false;
    if (p->status == DiploStatus::Ally) return true;
    return (mover == p->a) ? p->access_a_to_b : p->access_b_to_a;
}

bool DiplomacyState::supplies_ally(NationId host, NationId guest) const {
    if (host == guest || host == kNeutralNation || guest == kNeutralNation) return false;
    const auto* p = get_pair(host, guest);
    if (!p || p->status != DiploStatus::Ally) return false;
    return (host == p->a) ? p->supply_ally_a_to_b : p->supply_ally_b_to_a;
}

void DiplomacyState::set_supply_ally(NationId host, NationId guest, bool enabled) {
    auto* p = get_pair(host, guest);
    if (!p) return;
    if (host == p->a) p->supply_ally_a_to_b = enabled && (p->status == DiploStatus::Ally);
    else p->supply_ally_b_to_a = enabled && (p->status == DiploStatus::Ally);
}

bool DiplomacyState::can_enter_territory(NationId mover, NationId owner) const {
    if (owner == kNeutralNation || mover == owner) return true;
    const auto* p = get_pair(mover, owner);
    if (!p) return false;
    if (p->status == DiploStatus::War || p->status == DiploStatus::Ally) return true;
    return (mover == p->a) ? p->access_a_to_b : p->access_b_to_a;
}

bool DiplomacyState::can_declare_war(NationId a, NationId b) const {
    if (a == b || a == kNeutralNation || b == kNeutralNation) return false;
    const auto* p = get_pair(a, b);
    if (!p) return true;
    if (p->status == DiploStatus::War) return false;
    if (p->nap_timer > 0.1f) return false;
    return true;
}

float DiplomacyState::nap_remaining(NationId a, NationId b) const {
    const auto* p = get_pair(a, b);
    return p ? p->nap_timer : 0.0f;
}

float DiplomacyState::proposal_cooldown_remaining(NationId a, NationId b) const {
    const auto* p = get_pair(a, b);
    return p ? p->proposal_cooldown : 0.0f;
}

float DiplomacyState::nap_cooldown_remaining(NationId a, NationId b) const {
    const auto* p = get_pair(a, b);
    return p ? p->nap_cooldown : 0.0f;
}

bool DiplomacyState::can_propose_nap(NationId a, NationId b, std::string* out_reason) const {
    if (a == b || a == kNeutralNation || b == kNeutralNation) {
        if (out_reason) *out_reason = "Недопустимая цель";
        return false;
    }
    const auto* p = get_pair(a, b);
    if (!p) return true;
    if (p->status == DiploStatus::War) {
        if (out_reason) *out_reason = "Идёт война";
        return false;
    }
    if (p->nap_timer > kNapRenewalWindow) {
        if (out_reason) *out_reason = "Пакт активен (продление при <= 90с)";
        return false;
    }
    if (p->nap_cooldown > 0.1f) {
        if (out_reason) *out_reason = "Перезарядка пакта: " + std::to_string(static_cast<int>(std::ceil(p->nap_cooldown))) + "с";
        return false;
    }
    return true;
}

RelationBreakdown DiplomacyState::compute_breakdown(const GameState& state, NationId viewer, NationId other) const {
    RelationBreakdown bd;
    const auto* p = get_pair(viewer, other);
    if (!p) return bd;

    if (p->status == DiploStatus::War) bd.treaties -= 40.0f;
    else if (p->status == DiploStatus::Ally) {
        bd.treaties += 25.0f;
        if (p->supply_ally_a_to_b || p->supply_ally_b_to_a) bd.treaties += 5.0f;
    }
    if (p->nap_timer > 0.1f) bd.treaties += 10.0f;
    if (p->access_a_to_b && p->access_b_to_a) bd.treaties += 6.0f;
    else if (p->access_a_to_b || p->access_b_to_a) bd.treaties += 3.0f;

    int shared_cnt = 0;
    for (const auto& n : state.nations) {
        if (n.id == viewer || n.id == other || !n.alive) continue;
        if (are_at_war(viewer, n.id) && are_at_war(other, n.id)) ++shared_cnt;
    }
    bd.shared_enemies = std::min(36.0f, shared_cnt * 18.0f);

    bd.border_friction = (p->status == DiploStatus::Ally) ? 0.0f : p->border_friction;
    float v_inf = 0.0f;
    if (const auto* vn = state.find_nation(viewer)) v_inf = vn->infamy;
    bool borders = (p->border_friction < -0.1f);
    bd.threat_infamy = clamp_val(-v_inf * (borders ? 0.55f : 0.35f), -45.0f, 0.0f);

    bd.trust = p->trust;
    bd.tribute = p->tribute_opinion;
    bd.grievance = p->grievance;
    bd.target_total = clamp_val(bd.treaties + bd.shared_enemies + bd.border_friction +
                                bd.threat_infamy + bd.trust + bd.tribute + bd.grievance,
                                -100.0f, 100.0f);
    return bd;
}

void DiplomacyState::adjust_relation(NationId a, NationId b, float delta) {
    if (auto* p = get_pair(a, b)) {
        p->relation = clamp_val(p->relation + delta, -100.0f, 100.0f);
        if (delta > 0.0f) {
            p->trust = clamp_val(p->trust + delta * 0.35f, 0.0f, 35.0f);
        } else if (delta < 0.0f) {
            p->grievance = clamp_val(p->grievance + delta * 0.50f, -100.0f, 0.0f);
        }
    }
}

float DiplomacyState::add_tribute_opinion(NationId a, NationId b, float raw_boost) {
    auto* p = get_pair(a, b);
    if (!p || raw_boost <= 0.0f) return 0.0f;
    float headroom = std::max(0.0f, kMaxTributeOpinion - p->tribute_opinion);
    float actual = std::min(headroom, raw_boost * (0.25f + 0.75f * (headroom / kMaxTributeOpinion)));
    p->tribute_opinion = clamp_val(p->tribute_opinion + actual, 0.0f, kMaxTributeOpinion);
    p->relation = clamp_val(p->relation + actual, -100.0f, 100.0f);
    return actual;
}

void DiplomacyState::push_event(const std::string& msg) {
    recent_events.push_back(msg);
    if (recent_events.size() > 16) {
        recent_events.erase(recent_events.begin());
    }
}

bool DiplomacyState::declare_war(GameState& state, NationId attacker, NationId target) {
    if (!can_declare_war(attacker, target)) return false;
    auto* p = get_pair(attacker, target);
    if (!p) return false;
    bool was_ally = (p->status == DiploStatus::Ally);
    p->status = DiploStatus::War;
    p->access_a_to_b = false;
    p->access_b_to_a = false;
    p->supply_ally_a_to_b = false;
    p->supply_ally_b_to_a = false;
    p->nap_timer = 0.0f;
    p->nap_cooldown = 0.0f;
    p->proposal_cooldown = 0.0f;
    p->war_start_time = state.sim_time;
    p->trust = 0.0f;
    p->grievance = clamp_val(p->grievance - (was_ally ? 65.0f : 32.0f), -100.0f, 0.0f);
    p->relation = clamp_val(p->relation - (was_ally ? 65.0f : 35.0f), -100.0f, 100.0f);
    if (auto* att = state.find_nation(attacker)) {
        att->infamy = clamp_val(att->infamy + (was_ally ? 26.0f : 10.0f), 0.0f, 100.0f);
    }

    if (was_ally) {
        // Breaking an alliance to attack hurts reputation globally
        for (const auto& n : state.nations) {
            if (n.id != attacker && n.id != target) adjust_relation(attacker, n.id, -18.0f);
        }
        recompute_supply_zones(state);
    }
    std::string msg = nation_name_safe(state, attacker) + " объявила войну " + nation_name_safe(state, target);
    push_event(msg);
    state.push_history(HistoryCategory::War, attacker, msg);
    war_alerts.push_back({next_war_alert_id++, attacker, target, 45.0f, 45.0f});
    if (war_alerts.size() > 16) {
        war_alerts.erase(war_alerts.begin());
    }
    return true;
}

bool DiplomacyState::make_peace(GameState& state, NationId a, NationId b, float truce_sec) {
    auto* p = get_pair(a, b);
    if (!p || p->status != DiploStatus::War) return false;
    p->status = DiploStatus::Neutral;
    p->nap_timer = std::max(p->nap_timer, truce_sec);
    p->nap_cooldown = kNapCooldown;
    p->grievance = std::min(0.0f, p->grievance + 10.0f);
    p->relation = clamp_val(p->relation + 15.0f, -100.0f, 100.0f);
    std::string msg = "Мир: " + nation_name_safe(state, a) + " <-> " + nation_name_safe(state, b);
    push_event(msg);
    state.push_history(HistoryCategory::Diplomacy, a, msg);
    return true;
}

bool DiplomacyState::set_alliance(GameState& state, NationId a, NationId b, bool active) {
    auto* p = get_pair(a, b);
    if (!p) return false;
    if (active) {
        if (p->status == DiploStatus::War) return false;
        p->status = DiploStatus::Ally;
        p->access_a_to_b = true;
        p->access_b_to_a = true;
        p->trust = clamp_val(p->trust + 8.0f, 0.0f, 35.0f);
        p->relation = clamp_val(p->relation + 25.0f, -100.0f, 100.0f);
        std::string msg = "Союз: " + nation_name_safe(state, a) + " + " + nation_name_safe(state, b);
        push_event(msg);
        state.push_history(HistoryCategory::Diplomacy, a, msg);
    } else if (p->status == DiploStatus::Ally) {
        p->status = DiploStatus::Neutral;
        p->access_a_to_b = false;
        p->access_b_to_a = false;
        p->supply_ally_a_to_b = false;
        p->supply_ally_b_to_a = false;
        p->trust *= 0.3f;
        p->grievance = std::max(-100.0f, p->grievance - 20.0f);
        p->nap_cooldown = 30.0f;
        p->relation = clamp_val(p->relation - 20.0f, -100.0f, 100.0f);
        std::string msg = "Союз расторгнут: " + nation_name_safe(state, a) + " / " + nation_name_safe(state, b);
        push_event(msg);
        state.push_history(HistoryCategory::Diplomacy, a, msg);
    }
    recompute_supply_zones(state);
    return true;
}

void DiplomacyState::set_access(NationId a, NationId b, bool a_to_b, bool b_to_a) {
    auto* p = get_pair(a, b);
    if (!p) return;
    if (a == p->a) {
        p->access_a_to_b = a_to_b;
        p->access_b_to_a = b_to_a;
    } else {
        p->access_a_to_b = b_to_a;
        p->access_b_to_a = a_to_b;
    }
}

void DiplomacyState::set_nap(NationId a, NationId b, float duration_sec) {
    auto* p = get_pair(a, b);
    if (!p || p->status == DiploStatus::War) return;
    bool is_new = (p->nap_timer <= 0.1f && duration_sec > 0.1f);
    p->nap_timer = std::max(p->nap_timer, duration_sec);
    if (duration_sec > 0.1f) {
        p->nap_cooldown = kNapCooldown;
    }
    // Only a genuinely new pact gives a tiny one-time trust bump; renewals grant 0 instant farm bonus!
    if (is_new) {
        p->trust = clamp_val(p->trust + 4.0f, 0.0f, 35.0f);
        p->relation = clamp_val(p->relation + 4.0f, -100.0f, 100.0f);
    }
}

void DiplomacyState::on_nuke_used(GameState& state, NationId attacker, NationId victim) {
    if (auto* att = state.find_nation(attacker)) {
        att->infamy = clamp_val(att->infamy + 40.0f, 0.0f, 100.0f);
    }
    for (const auto& n : state.nations) {
        if (n.id == attacker) continue;
        if (n.id == victim) adjust_relation(attacker, n.id, -60.0f);
        else adjust_relation(attacker, n.id, -35.0f);
    }
    std::string msg = nation_name_safe(state, attacker) + " применила ЯО! Репутация резко упала.";
    push_event(msg);
    state.push_history(HistoryCategory::War, attacker, msg);
}

std::string DiplomacyState::build_summary(const GameState& state, const DiploProposal& p) const {
    char buf[192];
    std::string fn = nation_name_safe(state, p.from);
    switch (p.type) {
        case ProposalType::MilitaryAccessOneWay:
            std::snprintf(buf, sizeof(buf), "%s просит право прохода", fn.c_str());
            break;
        case ProposalType::MilitaryAccessMutual:
            std::snprintf(buf, sizeof(buf), "%s: взаимный проход войск", fn.c_str());
            break;
        case ProposalType::NonAggressionPact:
            std::snprintf(buf, sizeof(buf), "%s: пакт на %.0fс", fn.c_str(), p.duration);
            break;
        case ProposalType::PeaceTreaty:
            if (p.metal > 0.5f) {
                std::snprintf(buf, sizeof(buf), "%s: мир (%s %.0fМ)",
                              fn.c_str(), p.is_counter ? "требует" : "предлагает", p.metal);
            } else {
                std::snprintf(buf, sizeof(buf), "%s предлагает мирный договор", fn.c_str());
            }
            break;
        case ProposalType::Alliance:
            std::snprintf(buf, sizeof(buf), "%s предлагает военный союз", fn.c_str());
            break;
        case ProposalType::CallToArms:
            std::snprintf(buf, sizeof(buf), "%s зовёт в войну vs %s",
                          fn.c_str(), nation_name_safe(state, p.third_nation).c_str());
            break;
        case ProposalType::UltimatumTribute:
            std::snprintf(buf, sizeof(buf), tr("ULTIMATUM %s: %.0fM or war!", "УЛЬТИМАТУМ %s: %.0fМ или война!"), fn.c_str(), p.metal);
            break;
        case ProposalType::UltimatumAccess:
            std::snprintf(buf, sizeof(buf), tr("ULTIMATUM %s: access or war!", "УЛЬТИМАТУМ %s: проход или война!"), fn.c_str());
            break;
        case ProposalType::TerritoryOffer:
            std::snprintf(buf, sizeof(buf), tr("%s offers %zu hexes", "%s предлагает %zu гекс."), fn.c_str(), p.tiles.size());
            break;
        case ProposalType::TerritoryRequest:
            std::snprintf(buf, sizeof(buf), tr("%s asks for %zu hexes", "%s просит %zu гекс."), fn.c_str(), p.tiles.size());
            break;
        case ProposalType::UltimatumTerritory:
            std::snprintf(buf, sizeof(buf), tr("ULTIMATUM %s: %zu hexes or war!", "УЛЬТИМАТУМ %s: %zu гекс. или война!"), fn.c_str(), p.tiles.size());
            break;
    }
    return buf;
}

uint32_t DiplomacyState::add_proposal(GameState& state, DiploProposal p) {
    // Deduplicate and cap territorial tile lists
    if (!p.tiles.empty()) {
        std::vector<TileId> uniq;
        uniq.reserve(std::min<size_t>(p.tiles.size(), 128));
        for (TileId tid : p.tiles) {
            if (uniq.size() >= 128) break;
            if (std::find(uniq.begin(), uniq.end(), tid) == uniq.end()) uniq.push_back(tid);
        }
        p.tiles = std::move(uniq);
    }
    // Avoid flooding duplicate proposals of same type between same pair
    for (auto& existing : proposals) {
        if (existing.from == p.from && existing.to == p.to && existing.type == p.type) {
            existing.metal = p.metal;
            existing.energy = p.energy;
            existing.duration = p.duration;
            existing.third_nation = p.third_nation;
            existing.is_counter = p.is_counter;
            existing.tiles = p.tiles;
            existing.expires_in = 45.0f;
            existing.summary = build_summary(state, existing);
            return existing.id;
        }
    }
    if (proposals.size() >= 64) return 0;
    p.id = next_proposal_id++;
    if (p.expires_in <= 0.0f) p.expires_in = 45.0f;
    p.summary = build_summary(state, p);
    proposals.push_back(p);
    return p.id;
}

int transfer_territory_tiles(GameState& state, NationId giver, NationId receiver,
                             const std::vector<TileId>& tiles) {
    if (giver == receiver || giver == kNeutralNation || receiver == kNeutralNation) return 0;
    const Nation* recv_n = state.find_nation(receiver);
    if (!recv_n) return 0;

    std::vector<TileId> valid;
    valid.reserve(tiles.size());
    for (TileId tid : tiles) {
        if (tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) continue;
        TileState& t = state.tiles[tid];
        if (t.biome == Biome::Water || t.owner != giver) continue;
        if (std::find(valid.begin(), valid.end(), tid) == valid.end()) valid.push_back(tid);
    }
    if (valid.empty()) return 0;

    for (TileId tid : valid) {
        TileState& t = state.tiles[tid];
        t.owner = receiver;
        t.capturing_nation = kNeutralNation;
        t.capture_progress = 0.0f;
        t.capture_contributions.clear();
        t.stabilization_timer = 0.0f;
        for (auto& sl : t.slots) {
            sl.queue_count = 0;
            sl.prod_timer = 0.0f;
            sl.auto_produce = false;
        }
    }

    auto is_transferred = [&](TileId tid) {
        return std::find(valid.begin(), valid.end(), tid) != valid.end();
    };

    auto find_fallback_slot = [&](NationId owner, BuildingType bt, const Vec3& ref, TileId& out_t, int& out_s) -> bool {
        out_t = kInvalidTile;
        out_s = -1;
        float best_d = 1e9f;
        for (const auto& t2 : state.tiles) {
            if (t2.owner != owner || t2.biome == Biome::Water) continue;
            if (bt == BuildingType::Seaport && !t2.is_coastal) continue;
            for (int s2 = 0; s2 < kMaxBuildingSlots; ++s2) {
                if (t2.slots[s2].type == bt && t2.slots[s2].operational) {
                    int used = (bt == BuildingType::Airport)
                        ? state.count_air_at_slot(t2.id, s2)
                        : state.count_naval_at_slot(t2.id, s2);
                    int cap = (bt == BuildingType::Airport) ? kHangarCapacity : kDockCapacity;
                    if (used < cap) {
                        float d = geodesic_dist(ref, t2.center);
                        if (d < best_d) { best_d = d; out_t = t2.id; out_s = s2; }
                    }
                }
            }
        }
        return out_t != kInvalidTile;
    };

    // Rebase or safely destroy aircraft homed at or routed to transferred tiles
    for (auto& air : state.air_units) {
        if (air.state == AirState::Destroyed || air.owner != giver) continue;
        if (is_transferred(air.dest_airport_tile)) {
            air.dest_airport_tile = kInvalidTile;
            air.route_tiles.clear();
            if (air.state == AirState::LogisticsActive) {
                air.state = AirState::Idle;
                air.flight_t = 0.0f;
            }
        }
        if (is_transferred(air.home_tile)) {
            Vec3 ref = (air.home_tile >= 0) ? state.tiles[air.home_tile].center : air.pos_sphere;
            TileId nt = kInvalidTile;
            int ns = -1;
            if (find_fallback_slot(giver, BuildingType::Airport, ref, nt, ns)) {
                air.home_tile = nt;
                air.home_slot = ns;
                air.dest_airport_tile = kInvalidTile;
                air.route_tiles.clear();
                if (air.state == AirState::LogisticsActive || air.state == AirState::Idle) {
                    air.state = AirState::Idle;
                    air.flight_t = 0.0f;
                    air.pos_sphere = state.tiles[nt].center;
                }
            } else {
                if (air.embarked_div_id != 0) {
                    if (auto* dv = state.find_division(air.embarked_div_id)) {
                        dv->light_count = 0.0f;
                        dv->heavy_count = 0.0f;
                        dv->embarked = false;
                    }
                    air.embarked_div_id = 0;
                }
                air.state = AirState::Destroyed;
            }
        }
    }
    state.air_units.erase(
        std::remove_if(state.air_units.begin(), state.air_units.end(),
                       [](const AirUnit& a) { return a.state == AirState::Destroyed; }),
        state.air_units.end());
    state.sanitize_divisions();

    // Rebase or detach ships homed at transferred ports
    for (auto& sh : state.naval_units) {
        if (sh.hp <= 0.0f || sh.owner != giver) continue;
        if (is_transferred(sh.logistics_dest_port)) {
            sh.logistics_active = false;
            sh.logistics_returning = false;
            sh.logistics_dest_port = kInvalidTile;
        }
        if (is_transferred(sh.home_tile)) {
            sh.logistics_active = false;
            sh.logistics_returning = false;
            sh.logistics_dest_port = kInvalidTile;
            Vec3 ref = (sh.home_tile >= 0) ? state.tiles[sh.home_tile].center : Vec3{0, 1, 0};
            TileId nt = kInvalidTile;
            int ns = -1;
            if (find_fallback_slot(giver, BuildingType::Seaport, ref, nt, ns)) {
                sh.home_tile = nt;
                sh.home_slot = ns;
            } else {
                sh.home_tile = kInvalidTile;
                sh.home_slot = -1;
            }
        }
    }

    // Relocate giver divisions if they no longer have entry rights on transferred hexes
    bool can_stay = state.diplomacy.can_enter_territory(giver, receiver);
    if (!can_stay) {
        for (auto& d : state.divisions) {
            if (d.embarked || d.owner != giver || !is_transferred(d.tile)) continue;
            TileId best_home = kInvalidTile;
            float best_d = 1e9f;
            Vec3 ref = state.tiles[d.tile].center;
            for (const auto& t2 : state.tiles) {
                if (t2.biome != Biome::Water && t2.owner == giver) {
                    float dd = geodesic_dist(ref, t2.center);
                    if (dd < best_d) { best_d = dd; best_home = t2.id; }
                }
            }
            if (best_home != kInvalidTile) {
                d.tile = best_home;
                d.next_tile = kInvalidTile;
                d.move_progress = 0.0f;
                d.path.clear();
                d.waypoints.clear();
                d.waiting_capture = false;
            } else {
                d.light_count = 0.0f;
                d.heavy_count = 0.0f;
            }
        }
        state.sanitize_divisions();
    }

    state.logistics_bridges.erase(
        std::remove_if(state.logistics_bridges.begin(), state.logistics_bridges.end(),
                       [&](const LogisticsBridge& br) {
                           return is_transferred(br.from_tile) || is_transferred(br.to_tile);
                       }),
        state.logistics_bridges.end());

    // Update capitals & alive state
    int giver_remaining = 0;
    TileId fallback_cap = kInvalidTile;
    for (const auto& t2 : state.tiles) {
        if (t2.biome != Biome::Water && t2.owner == giver) {
            ++giver_remaining;
            if (fallback_cap == kInvalidTile) fallback_cap = t2.id;
        }
    }
    if (auto* gn = state.find_nation(giver)) {
        gn->tile_count = giver_remaining;
        gn->alive = (giver_remaining > 0);
        if (gn->capital_tile < 0 || is_transferred(gn->capital_tile)) {
            gn->capital_tile = fallback_cap;
        }
    }
    if (auto* rn = state.find_nation(receiver)) {
        rn->alive = true;
        if (rn->capital_tile < 0) rn->capital_tile = valid.front();
    }

    recompute_supply_zones(state);
    return static_cast<int>(valid.size());
}

AiEvalResult DiplomacyState::evaluate_ai_proposal(GameState& state, const DiploProposal& p) {
    auto* dp = get_pair(p.from, p.to);
    float rel = dp ? dp->relation : 0.0f;
    float p_from = nation_power(state, p.from);
    float p_to = nation_power(state, p.to);
    float ratio = p_from / std::max(1.0f, p_to); // >1 means sender is stronger than AI
    float sender_infamy = 0.0f;
    if (const auto* fn = state.find_nation(p.from)) sender_infamy = fn->infamy;
    AiPersonality ai_pers = AiPersonality::Balanced;
    if (const auto* tn = state.find_nation(p.to)) ai_pers = tn->ai_personality;

    // Count shared enemies & AI active wars
    int shared_enemies = 0;
    int ai_wars = 0;
    for (const auto& n : state.nations) {
        if (n.id == p.to || !n.alive) continue;
        if (are_at_war(p.to, n.id)) {
            ++ai_wars;
            if (n.id != p.from && are_at_war(p.from, n.id)) ++shared_enemies;
        }
    }

    auto set_decline_cd = [&]() {
        if (dp) dp->proposal_cooldown = kDiploProposalCooldown;
    };

    switch (p.type) {
        case ProposalType::MilitaryAccessOneWay: {
            if (has_access(p.from, p.to)) return AiEvalResult::Decline;
            if (rel >= 12.0f || status(p.from, p.to) == DiploStatus::Ally) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            if (rel >= -10.0f && sender_infamy < 25.0f) {
                DiploProposal counter;
                counter.from = p.to;
                counter.to = p.from;
                counter.type = ProposalType::MilitaryAccessMutual;
                counter.is_counter = true;
                add_proposal(state, counter);
                return AiEvalResult::CounterOffer;
            }
            set_decline_cd();
            return AiEvalResult::Decline;
        }

        case ProposalType::MilitaryAccessMutual: {
            if (has_access(p.from, p.to) && has_access(p.to, p.from)) return AiEvalResult::Decline;
            if ((rel >= 5.0f && sender_infamy < 30.0f) || shared_enemies > 0) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            set_decline_cd();
            return AiEvalResult::Decline;
        }

        case ProposalType::NonAggressionPact: {
            if (!can_propose_nap(p.from, p.to)) return AiEvalResult::Decline;
            float score = -14.0f;
            if (ai_pers == AiPersonality::Aggressive) score -= 20.0f;
            else if (ai_pers == AiPersonality::Economist) score += 10.0f;
            else if (ai_pers == AiPersonality::Defensive) score += 16.0f;

            score += rel * 0.70f + shared_enemies * 20.0f - sender_infamy * 0.75f;
            if (state.difficulty == AiDifficulty::Hard) score -= 5.0f;
            else if (state.difficulty == AiDifficulty::Insane) score -= 9.0f;

            int shared_border = count_shared_border_edges(state, p.from, p.to);
            int ai_neutral = 0;
            for (const auto& t : state.tiles) {
                if (t.biome == Biome::Water || t.owner != p.to) continue;
                for (TileId nb : t.neighbors) {
                    if (nb >= 0 && nb < static_cast<TileId>(state.tiles.size()) &&
                        state.tiles[nb].biome != Biome::Water && state.tiles[nb].owner == kNeutralNation) {
                        ++ai_neutral;
                        break;
                    }
                }
            }
            if (ai_wars > 0) {
                score += 18.0f; // wants to secure a flank while fighting elsewhere
            } else if (shared_border > 0 && ratio < 0.88f && ai_neutral <= 2) {
                score -= 24.0f; // stronger neighbor plans expansion, won't sign a 480s NAP
            } else if (ratio > 1.30f && rel > -15.0f) {
                score += 14.0f; // weaker AI appreciates safety from a stronger neighbor
            }

            if (score >= 12.0f) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            if (dp) {
                dp->nap_cooldown = 35.0f;
                dp->proposal_cooldown = kDiploProposalCooldown;
            }
            return AiEvalResult::Decline;
        }

        case ProposalType::PeaceTreaty: {
            if (!are_at_war(p.from, p.to)) return AiEvalResult::Decline;
            // Willing to accept peace if losing, evenly matched with offer, or offered solid tribute
            const SupplyZone* src_z = state.richest_zone(p.from);
            float actual_metal = (src_z && std::isfinite(p.metal)) ? clamp_val(p.metal, 0.0f, std::max(0.0f, src_z->metal)) : 0.0f;
            float actual_energy = (src_z && std::isfinite(p.energy)) ? clamp_val(p.energy, 0.0f, std::max(0.0f, src_z->energy)) : 0.0f;
            float score = (ratio - 0.85f) * 60.0f + actual_metal * 0.45f + actual_energy * 0.30f + rel * 0.25f;
            if (score >= 12.0f) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            if (score >= -18.0f && actual_metal < 60.0f) {
                // Counter-offer demanding tribute for peace!
                DiploProposal counter;
                counter.from = p.to;
                counter.to = p.from;
                counter.type = ProposalType::PeaceTreaty;
                counter.metal = 65.0f;
                counter.is_counter = true;
                add_proposal(state, counter);
                return AiEvalResult::CounterOffer;
            }
            return AiEvalResult::Decline;
        }

        case ProposalType::Alliance: {
            if (are_at_war(p.from, p.to)) return AiEvalResult::Decline;
            float score = rel + shared_enemies * 32.0f - sender_infamy * 0.45f + (ratio >= 0.7f ? 10.0f : -10.0f);
            if (score >= 28.0f) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            set_decline_cd();
            return AiEvalResult::Decline;
        }

        case ProposalType::CallToArms: {
            if (!are_allied(p.from, p.to) || p.third_nation == kNeutralNation || p.third_nation == p.to) {
                return AiEvalResult::Decline;
            }
            if (rel >= 10.0f && can_declare_war(p.to, p.third_nation)) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            adjust_relation(p.from, p.to, -15.0f);
            return AiEvalResult::Decline;
        }

        case ProposalType::UltimatumTribute: {
            adjust_relation(p.from, p.to, -22.0f);
            if (ratio >= 1.45f) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            declare_war(state, p.from, p.to);
            return AiEvalResult::Decline;
        }

        case ProposalType::UltimatumAccess: {
            adjust_relation(p.from, p.to, -18.0f);
            if (ratio >= 1.35f) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            declare_war(state, p.from, p.to);
            return AiEvalResult::Decline;
        }

        case ProposalType::TerritoryOffer: {
            if (are_at_war(p.from, p.to) || rel < -20.0f) {
                return AiEvalResult::Decline;
            }
            int valid_cnt = 0;
            bool adj_to_ai = false;
            float upkeep_add = 0.0f;
            for (TileId tid : p.tiles) {
                if (tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) continue;
                const auto& t = state.tiles[tid];
                if (t.biome == Biome::Water || t.owner != p.from) continue;
                ++valid_cnt;
                for (TileId nb : t.neighbors) {
                    if (nb >= 0 && state.tiles[nb].owner == p.to) { adj_to_ai = true; break; }
                }
                for (const auto& sl : t.slots) {
                    if (sl.type != BuildingType::None && sl.operational) {
                        upkeep_add += state.get_building_energy_upkeep(sl.type);
                    }
                }
            }
            if (valid_cnt == 0) return AiEvalResult::Decline;
            const auto* rz = state.richest_zone(p.to);
            if (!adj_to_ai && upkeep_add > 12.0f && rz && rz->energy_efficiency < 0.80f) {
                return AiEvalResult::Decline;
            }
            apply_accepted_proposal(state, p);
            return AiEvalResult::Accept;
        }

        case ProposalType::TerritoryRequest: {
            // Very conservative AI: refuses peaceful land requests in >95% of cases.
            if (are_at_war(p.from, p.to)) return AiEvalResult::Decline;
            const Nation* ai_n = state.find_nation(p.to);
            if (!ai_n || ai_n->tile_count <= 2) return AiEvalResult::Decline;
            std::vector<TileId> valid;
            bool touches_strategic = false;
            bool all_isolated = true;
            for (TileId tid : p.tiles) {
                if (tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) continue;
                const auto& t = state.tiles[tid];
                if (t.biome == Biome::Water || t.owner != p.to) continue;
                valid.push_back(tid);
                if (tid == ai_n->capital_tile) touches_strategic = true;
                for (const auto& sl : t.slots) {
                    if (sl.type == BuildingType::Factory || sl.type == BuildingType::MilitaryFactory ||
                        sl.type == BuildingType::Airport || sl.type == BuildingType::Seaport ||
                        sl.type == BuildingType::MissileSilo) {
                        touches_strategic = true;
                    }
                }
                if (const auto* z = state.find_zone(t.zone_id)) {
                    if (!z->is_isolated) all_isolated = false;
                } else {
                    all_isolated = false;
                }
            }
            int ai_total = ai_n->tile_count;
            bool tiny = (!valid.empty() && valid.size() <= 2 &&
                         static_cast<int>(valid.size()) * 10 <= ai_total &&
                         static_cast<int>(valid.size()) < ai_total);
            bool ok = tiny && !touches_strategic &&
                      status(p.from, p.to) == DiploStatus::Ally &&
                      rel >= 80.0f && sender_infamy <= 10.0f &&
                      ai_pers != AiPersonality::Aggressive &&
                      (ratio >= 1.8f || all_isolated);
            if (ok) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            adjust_relation(p.from, p.to, -6.0f);
            set_decline_cd();
            return AiEvalResult::Decline;
        }

        case ProposalType::UltimatumTerritory: {
            // Very conservative AI: refuses territorial ultimatums (-> War) unless overwhelmingly outmatched.
            adjust_relation(p.from, p.to, -28.0f);
            if (dp) dp->grievance = clamp_val(dp->grievance - 20.0f, -100.0f, 0.0f);
            const Nation* ai_n = state.find_nation(p.to);
            if (!ai_n || ai_n->tile_count <= 1) {
                declare_war(state, p.from, p.to);
                return AiEvalResult::Decline;
            }
            int valid_cnt = 0;
            bool has_cap_or_silo = false;
            float strategic_val = 0.0f;
            for (TileId tid : p.tiles) {
                if (tid < 0 || tid >= static_cast<TileId>(state.tiles.size())) continue;
                const auto& t = state.tiles[tid];
                if (t.biome == Biome::Water || t.owner != p.to) continue;
                ++valid_cnt;
                strategic_val += 1.0f;
                if (tid == ai_n->capital_tile) has_cap_or_silo = true;
                for (const auto& sl : t.slots) {
                    if (sl.type == BuildingType::MissileSilo) has_cap_or_silo = true;
                    if (sl.type != BuildingType::None) strategic_val += 0.6f;
                }
            }
            int ai_total = ai_n->tile_count;
            int max_cede = std::max(2, static_cast<int>(std::floor(ai_total * 0.22f)));
            float needed_ratio = (ai_wars > 0) ? 2.0f : 2.8f;
            if (ai_pers == AiPersonality::Aggressive) needed_ratio = 4.0f;
            if (state.difficulty == AiDifficulty::Insane) needed_ratio = std::max(needed_ratio, 3.8f);
            bool capitulate = (valid_cnt > 0 && valid_cnt < ai_total &&
                               valid_cnt <= max_cede &&
                               !has_cap_or_silo &&
                               strategic_val <= ai_total * 0.45f &&
                               ratio >= needed_ratio);
            if (capitulate) {
                apply_accepted_proposal(state, p);
                return AiEvalResult::Accept;
            }
            declare_war(state, p.from, p.to);
            return AiEvalResult::Decline;
        }
    }
    return AiEvalResult::Decline;
}

bool DiplomacyState::apply_accepted_proposal(GameState& state, const DiploProposal& p) {
    auto* dp = get_pair(p.from, p.to);
    if (!dp) return false;
    switch (p.type) {
        case ProposalType::MilitaryAccessOneWay: {
            bool changed = false;
            if (p.from == dp->a) { changed = !dp->access_a_to_b; dp->access_a_to_b = true; }
            else { changed = !dp->access_b_to_a; dp->access_b_to_a = true; }
            if (changed) {
                adjust_relation(p.from, p.to, 4.0f);
                push_event("Проход открыт: " + nation_name_safe(state, p.from) + " -> " + nation_name_safe(state, p.to));
            }
            return true;
        }

        case ProposalType::MilitaryAccessMutual: {
            bool changed = (!dp->access_a_to_b || !dp->access_b_to_a);
            dp->access_a_to_b = true;
            dp->access_b_to_a = true;
            if (changed) {
                adjust_relation(p.from, p.to, 6.0f);
                push_event("Взаимный проход: " + nation_name_safe(state, p.from) + " <-> " + nation_name_safe(state, p.to));
            }
            return true;
        }

        case ProposalType::NonAggressionPact: {
            float def_nap = clamp_val(state.rules.nap_duration_sec, 60.0f, 900.0f);
            float max_nap = std::max(900.0f, def_nap);
            float dur = (p.duration > 1.0f) ? clamp_val(p.duration, 60.0f, max_nap) : def_nap;
            bool renewing = (dp->nap_timer > 0.1f);
            set_nap(p.from, p.to, dur);
            std::string msg = (renewing ? "Пакт продлён: " : "Пакт заключён: ") +
                              nation_name_safe(state, p.from) + " <-> " + nation_name_safe(state, p.to) +
                              " (" + std::to_string(static_cast<int>(dur)) + "с)";
            push_event(msg);
            state.push_history(HistoryCategory::Diplomacy, p.from, msg);
            return true;
        }

        case ProposalType::PeaceTreaty: {
            bool ok = make_peace(state, p.from, p.to, 120.0f);
            if (p.metal > 0.0f || p.energy > 0.0f) {
                NationId payer = p.is_counter ? p.to : p.from;
                NationId payee = p.is_counter ? p.from : p.to;
                TileId st_t = kInvalidTile, dt_t = kInvalidTile;
                TransferChannel ch = find_resource_transfer_channel(state, payer, payee, &st_t, &dt_t);
                SupplyZone* sz = (st_t >= 0 && state.tiles[static_cast<size_t>(st_t)].biome != Biome::Water)
                    ? state.find_zone(state.tiles[static_cast<size_t>(st_t)].zone_id)
                    : state.richest_zone(payer);
                if (!sz) sz = state.richest_zone(payer);
                bool has_funds = sz && sz->metal + 0.01f >= p.metal && sz->energy + 0.01f >= p.energy;
                if (ch != TransferChannel::None && has_funds) {
                    execute_diplomatic_transfer(state, payer, payee, p.metal, p.energy);
                } else {
                    add_obligation(state, payer, payee, p.metal, p.energy, 180.0f, false);
                }
            }
            return ok;
        }

        case ProposalType::Alliance:
            return set_alliance(state, p.from, p.to, true);

        case ProposalType::CallToArms:
            adjust_relation(p.from, p.to, 12.0f);
            return declare_war(state, p.to, p.third_nation);

        case ProposalType::UltimatumTribute: {
            TileId st_t = kInvalidTile, dt_t = kInvalidTile;
            TransferChannel ch = find_resource_transfer_channel(state, p.to, p.from, &st_t, &dt_t);
            SupplyZone* sz = (st_t >= 0 && state.tiles[static_cast<size_t>(st_t)].biome != Biome::Water)
                ? state.find_zone(state.tiles[static_cast<size_t>(st_t)].zone_id)
                : state.richest_zone(p.to);
            if (!sz) sz = state.richest_zone(p.to);
            bool has_funds = sz && sz->metal + 0.01f >= p.metal && sz->energy + 0.01f >= p.energy;
            if (ch != TransferChannel::None && has_funds) {
                execute_diplomatic_transfer(state, p.to, p.from, p.metal, p.energy);
                dp->nap_timer = std::max(dp->nap_timer, 60.0f);
                std::string msg = nation_name_safe(state, p.to) + tr(" paid ultimatum tribute to ", " выплатила дань по ультиматуму ") +
                                  nation_name_safe(state, p.from) + " (" + transfer_channel_name(ch) + ")";
                push_event(msg);
                state.push_history(HistoryCategory::Diplomacy, p.from, msg);
            } else {
                add_obligation(state, p.to, p.from, p.metal, p.energy, 180.0f, true);
                dp->nap_timer = std::max(dp->nap_timer, 15.0f);
                std::string msg = nation_name_safe(state, p.to) +
                                  tr(" accepted ultimatum deadline (180s) to deliver to ", " приняла ультиматум (180с на доставку) для ") +
                                  nation_name_safe(state, p.from);
                push_event(msg);
                state.push_history(HistoryCategory::Diplomacy, p.from, msg);
            }
            return true;
        }

        case ProposalType::UltimatumAccess:
            if (p.from == dp->a) dp->access_a_to_b = true;
            else dp->access_b_to_a = true;
            push_event(nation_name_safe(state, p.to) + " открыла проход " + nation_name_safe(state, p.from));
            return true;

        case ProposalType::TerritoryOffer: {
            int moved = transfer_territory_tiles(state, p.from, p.to, p.tiles);
            if (moved <= 0) return false;
            adjust_relation(p.from, p.to, clamp_val(6.0f + moved * 3.0f, 6.0f, 24.0f));
            std::string msg = nation_name_safe(state, p.from) + tr(" ceded ", " передала ") +
                              std::to_string(moved) + tr(" hexes to ", " гекс. -> ") + nation_name_safe(state, p.to);
            push_event(msg);
            state.push_history(HistoryCategory::Diplomacy, p.from, msg);
            return true;
        }

        case ProposalType::TerritoryRequest: {
            int moved = transfer_territory_tiles(state, p.to, p.from, p.tiles);
            if (moved <= 0) return false;
            adjust_relation(p.from, p.to, -4.0f);
            std::string msg = nation_name_safe(state, p.to) + tr(" transferred ", " уступила ") +
                              std::to_string(moved) + tr(" hexes to ", " гекс. -> ") + nation_name_safe(state, p.from);
            push_event(msg);
            state.push_history(HistoryCategory::Diplomacy, p.from, msg);
            return true;
        }

        case ProposalType::UltimatumTerritory: {
            int moved = transfer_territory_tiles(state, p.to, p.from, p.tiles);
            if (moved <= 0) return false;
            set_nap(p.from, p.to, 90.0f);
            if (auto* att = state.find_nation(p.from)) {
                att->infamy = clamp_val(att->infamy + 8.0f + moved * 2.5f, 0.0f, 100.0f);
            }
            adjust_relation(p.from, p.to, -22.0f);
            std::string msg = nation_name_safe(state, p.to) + tr(" yielded ", " отдала по ультиматуму ") +
                              std::to_string(moved) + tr(" hexes to ", " гекс. -> ") + nation_name_safe(state, p.from);
            push_event(msg);
            state.push_history(HistoryCategory::Diplomacy, p.from, msg);
            return true;
        }
    }
    return false;
}

void DiplomacyState::tick(GameState& state, float dt) {
    // Decay global infamy (threat / aggressive expansion + nuke stigma)
    for (auto& n : state.nations) {
        if (!n.alive || n.infamy <= 0.0f) continue;
        bool at_war_any = false;
        for (const auto& o : state.nations) {
            if (o.alive && o.id != n.id && are_at_war(n.id, o.id)) { at_war_any = true; break; }
        }
        float decay = at_war_any ? 0.015f : 0.07f;
        n.infamy = std::max(0.0f, n.infamy - decay * dt);
    }

    for (auto& p : pairs) {
        if (p.nap_timer > 0.0f) p.nap_timer = std::max(0.0f, p.nap_timer - dt);
        if (p.nap_cooldown > 0.0f) p.nap_cooldown = std::max(0.0f, p.nap_cooldown - dt);
        if (p.proposal_cooldown > 0.0f) p.proposal_cooldown = std::max(0.0f, p.proposal_cooldown - dt);

        const Nation* na = state.find_nation(p.a);
        const Nation* nb = state.find_nation(p.b);
        if (!na || !nb || !na->alive || !nb->alive) continue;

        int bdivs = 0;
        int edges = count_shared_border_edges(state, p.a, p.b, &bdivs);
        p.border_friction = (p.status == DiploStatus::Ally)
                          ? 0.0f
                          : clamp_val(-(edges * 2.4f + bdivs * 1.6f), -30.0f, 0.0f);

        p.tribute_opinion = std::max(0.0f, p.tribute_opinion - 0.045f * dt);
        if (p.status != DiploStatus::War) {
            p.grievance = std::min(0.0f, p.grievance + 0.035f * dt);
        }

        int shared_cnt = 0;
        for (const auto& n : state.nations) {
            if (n.id == p.a || n.id == p.b || !n.alive) continue;
            if (are_at_war(p.a, n.id) && are_at_war(p.b, n.id)) ++shared_cnt;
        }
        bool mutual_acc = (p.access_a_to_b && p.access_b_to_a);
        if (p.status == DiploStatus::Ally) {
            p.trust += 0.08f * dt;
            if (p.supply_ally_a_to_b || p.supply_ally_b_to_a) p.trust += 0.02f * dt;
        }
        else if (p.nap_timer > 0.1f) p.trust += 0.035f * dt;
        else if (shared_cnt > 0) p.trust += 0.04f * dt;
        else if (mutual_acc) p.trust += 0.02f * dt;
        else p.trust -= 0.012f * dt;
        p.trust = clamp_val(p.trust, 0.0f, 35.0f);

        float treaties = 0.0f;
        if (p.status == DiploStatus::War) treaties -= 40.0f;
        else if (p.status == DiploStatus::Ally) {
            treaties += 25.0f;
            if (p.supply_ally_a_to_b || p.supply_ally_b_to_a) treaties += 5.0f;
        }
        if (p.nap_timer > 0.1f) treaties += 10.0f;
        if (mutual_acc) treaties += 6.0f;
        else if (p.access_a_to_b || p.access_b_to_a) treaties += 3.0f;

        float shared_enemies = std::min(36.0f, shared_cnt * 18.0f);
        float max_inf = std::max(na->infamy, nb->infamy);
        float threat_inf = clamp_val(-max_inf * (edges > 0 ? 0.55f : 0.35f), -45.0f, 0.0f);
        float target = clamp_val(treaties + shared_enemies + p.border_friction + threat_inf +
                                 p.trust + p.tribute_opinion + p.grievance,
                                 -100.0f, 100.0f);

        float max_step = 1.5f * dt;
        float diff = target - p.relation;
        if (std::abs(diff) <= max_step) p.relation = target;
        else p.relation += (diff > 0.0f ? max_step : -max_step);
        p.relation = clamp_val(p.relation, -100.0f, 100.0f);
    }

    // Expire pending proposals (expired Ultimatum triggers War!)
    std::vector<std::pair<NationId, NationId>> expired_ultimatums;
    for (auto& pr : proposals) {
        pr.expires_in -= dt;
        if (pr.expires_in <= 0.0f && is_ultimatum_proposal(pr.type)) {
            expired_ultimatums.push_back({pr.from, pr.to});
        }
    }
    proposals.erase(
        std::remove_if(proposals.begin(), proposals.end(),
                       [](const DiploProposal& pr) { return pr.expires_in <= 0.0f; }),
        proposals.end());
    for (auto [att, def] : expired_ultimatums) {
        declare_war(state, att, def);
    }

    // Tick and prune war declaration alerts
    for (auto& wa : war_alerts) {
        wa.time_remaining = std::max(0.0f, wa.time_remaining - dt);
    }
    war_alerts.erase(
        std::remove_if(war_alerts.begin(), war_alerts.end(),
                       [&](const WarAlert& wa) {
                           if (wa.time_remaining <= 0.0f) return true;
                           const Nation* na = state.find_nation(wa.aggressor);
                           const Nation* nd = state.find_nation(wa.defender);
                           if (!na || !nd || !na->alive || !nd->alive) return true;
                           return !are_at_war(wa.aggressor, wa.defender);
                       }),
        war_alerts.end());

    // Tick active resource delivery obligations (auto-fulfill once channel + funds exist, else breach!)
    std::vector<ResourceObligation> breached;
    for (size_t i = 0; i < obligations.size(); ) {
        auto& ob = obligations[i];
        const Nation* nf = state.find_nation(ob.from);
        const Nation* nt = state.find_nation(ob.to);
        if (!nf || !nt || !nf->alive || !nt->alive || are_at_war(ob.from, ob.to)) {
            obligations.erase(obligations.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ob.time_remaining = std::max(0.0f, ob.time_remaining - dt);

        TileId st_t = kInvalidTile, dt_t = kInvalidTile;
        TransferChannel ch = find_resource_transfer_channel(state, ob.from, ob.to, &st_t, &dt_t);
        SupplyZone* sz = (st_t >= 0 && state.tiles[static_cast<size_t>(st_t)].biome != Biome::Water)
            ? state.find_zone(state.tiles[static_cast<size_t>(st_t)].zone_id)
            : state.richest_zone(ob.from);
        if (!sz) sz = state.richest_zone(ob.from);
        bool has_funds = sz && sz->metal + 0.01f >= ob.metal && sz->energy + 0.01f >= ob.energy;

        if (ch != TransferChannel::None && has_funds) {
            float m_sent = 0.0f, e_sent = 0.0f;
            execute_diplomatic_transfer(state, ob.from, ob.to, ob.metal, ob.energy, &ch, &m_sent, &e_sent);
            if (ob.from_ultimatum) {
                if (auto* dp = get_pair(ob.from, ob.to)) dp->nap_timer = std::max(dp->nap_timer, 60.0f);
            }
            char msg[192];
            std::snprintf(msg, sizeof(msg), tr("%s delivered %.0fM %.0fE to %s (%s)", "%s доставила %.0fМ %.0fЭ -> %s (%s)"),
                          nf->name.c_str(), m_sent, e_sent, nt->name.c_str(), transfer_channel_name(ch));
            push_event(msg);
            state.push_history(HistoryCategory::Diplomacy, ob.from, msg);
            obligations.erase(obligations.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        if (ob.time_remaining <= 0.0f) {
            breached.push_back(ob);
            obligations.erase(obligations.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
    for (const auto& ob : breached) {
        if (auto* dp = get_pair(ob.from, ob.to)) {
            dp->nap_timer = 0.0f;
            dp->grievance = clamp_val(dp->grievance - 30.0f, -100.0f, 0.0f);
        }
        adjust_relation(ob.from, ob.to, -30.0f);
        std::string msg = nation_name_safe(state, ob.from) +
                          tr(" missed delivery deadline to ", " сорвала срок доставки для ") +
                          nation_name_safe(state, ob.to) + "!";
        push_event(msg);
        state.push_history(HistoryCategory::Diplomacy, ob.to, msg);
        if (ob.from_ultimatum) {
            declare_war(state, ob.to, ob.from);
        }
    }
}

uint32_t DiplomacyState::add_obligation(GameState& state, NationId from, NationId to,
                                        float metal, float energy, float deadline_sec, bool from_ultimatum) {
    if (from == to || from == kNeutralNation || to == kNeutralNation) return 0;
    float dur = clamp_val(deadline_sec, 10.0f, 900.0f);
    for (auto& existing : obligations) {
        if (existing.from == from && existing.to == to && existing.from_ultimatum == from_ultimatum) {
            existing.metal = std::max(0.0f, metal);
            existing.energy = std::max(0.0f, energy);
            existing.total_time = dur;
            existing.time_remaining = dur;
            return existing.id;
        }
    }
    if (obligations.size() >= 64) return 0;
    ResourceObligation ob;
    ob.id = next_obligation_id++;
    ob.from = from;
    ob.to = to;
    ob.metal = std::max(0.0f, metal);
    ob.energy = std::max(0.0f, energy);
    ob.total_time = dur;
    ob.time_remaining = dur;
    ob.from_ultimatum = from_ultimatum;
    char lb[160];
    std::snprintf(lb, sizeof(lb), from_ultimatum
                  ? tr("Ultimatum: %.0fM %.0fE to %s", "Ультиматум: %.0fМ %.0fЭ -> %s")
                  : tr("Indemnity: %.0fM %.0fE to %s", "Выплата: %.0fМ %.0fЭ -> %s"),
                  ob.metal, ob.energy, nation_name_safe(state, to).c_str());
    ob.label = lb;
    obligations.push_back(std::move(ob));
    return obligations.back().id;
}

const char* transfer_channel_name(TransferChannel ch) {
    switch (ch) {
        case TransferChannel::LandConnected: return tr("Land Border", "Сухопутная связь");
        case TransferChannel::CargoAir:      return tr("Cargo Plane", "Груз. авиация");
        case TransferChannel::CargoSea:      return tr("Cargo Ship", "Груз. флот");
        default:                             return tr("None", "Нет канала");
    }
}

TransferChannel find_resource_transfer_channel(const GameState& state, NationId from, NationId to,
                                               TileId* out_src_tile, TileId* out_dst_tile) {
    if (from == to || from == kNeutralNation || to == kNeutralNation) return TransferChannel::None;
    const auto n_tiles = static_cast<TileId>(state.tiles.size());
    if (n_tiles <= 0) return TransferChannel::None;

    // 1. Land connection (through own tiles, destination tiles, or nations allowing transit access)
    std::vector<uint8_t> visited(static_cast<size_t>(n_tiles), 0);
    std::vector<TileId> origin_tile(static_cast<size_t>(n_tiles), kInvalidTile);
    std::queue<TileId> q;
    for (const auto& t : state.tiles) {
        if (t.biome != Biome::Water && t.owner == from) {
            visited[static_cast<size_t>(t.id)] = 1;
            origin_tile[static_cast<size_t>(t.id)] = t.id;
            q.push(t.id);
        }
    }
    while (!q.empty()) {
        TileId cur = q.front();
        q.pop();
        for (TileId nb : state.tiles[static_cast<size_t>(cur)].neighbors) {
            if (nb < 0 || nb >= n_tiles || visited[static_cast<size_t>(nb)]) continue;
            const auto& nt = state.tiles[static_cast<size_t>(nb)];
            if (nt.biome == Biome::Water || nt.owner == kNeutralNation) continue;
            if (nt.owner == to) {
                if (out_src_tile) *out_src_tile = origin_tile[static_cast<size_t>(cur)];
                if (out_dst_tile) *out_dst_tile = nb;
                return TransferChannel::LandConnected;
            }
            if (nt.owner == from || state.diplomacy.can_enter_territory(from, nt.owner)) {
                visited[static_cast<size_t>(nb)] = 1;
                origin_tile[static_cast<size_t>(nb)] = origin_tile[static_cast<size_t>(cur)];
                q.push(nb);
            }
        }
    }

    // 2. Cargo Plane homed at an operational Airport of `from`
    TileId to_land = kInvalidTile;
    if (const auto* tn = state.find_nation(to)) {
        if (tn->capital_tile >= 0 && tn->capital_tile < n_tiles &&
            state.tiles[static_cast<size_t>(tn->capital_tile)].owner == to &&
            state.tiles[static_cast<size_t>(tn->capital_tile)].biome != Biome::Water) {
            to_land = tn->capital_tile;
        }
    }
    if (to_land == kInvalidTile) {
        for (const auto& t : state.tiles) {
            if (t.biome != Biome::Water && t.owner == to) { to_land = t.id; break; }
        }
    }
    if (to_land != kInvalidTile) {
        for (const auto& a : state.air_units) {
            if (a.owner != from || a.type != AirUnitType::CargoPlane || a.state == AirState::Destroyed) continue;
            if (a.home_tile >= 0 && a.home_tile < n_tiles &&
                state.tiles[static_cast<size_t>(a.home_tile)].owner == from &&
                state.tiles[static_cast<size_t>(a.home_tile)].has_operational(BuildingType::Airport)) {
                if (out_src_tile) *out_src_tile = a.home_tile;
                if (out_dst_tile) *out_dst_tile = to_land;
                return TransferChannel::CargoAir;
            }
        }
    }

    // 3. Cargo Ship on Water reachable to any coastal Water hex adjacent to `to`
    std::vector<std::pair<TileId, TileId>> target_coasts; // (water_tile, land_tile)
    for (const auto& t : state.tiles) {
        if (t.biome == Biome::Water || t.owner != to || !t.is_coastal) continue;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && nb < n_tiles && state.tiles[static_cast<size_t>(nb)].biome == Biome::Water) {
                target_coasts.emplace_back(nb, t.id);
                break;
            }
        }
    }
    if (!target_coasts.empty()) {
        for (const auto& sh : state.naval_units) {
            if (sh.owner != from || sh.type != NavalUnitType::CargoShip || sh.hp <= 0.0f) continue;
            if (sh.current_tile < 0 || sh.current_tile >= n_tiles ||
                state.tiles[static_cast<size_t>(sh.current_tile)].biome != Biome::Water) continue;
            for (const auto& [wt, lt] : target_coasts) {
                if (sh.current_tile == wt || !find_naval_path(state, sh.current_tile, wt).empty()) {
                    if (out_src_tile) *out_src_tile = sh.current_tile;
                    if (out_dst_tile) *out_dst_tile = lt;
                    return TransferChannel::CargoSea;
                }
            }
        }
    }
    return TransferChannel::None;
}

bool execute_diplomatic_transfer(GameState& state, NationId from, NationId to,
                                 float metal, float energy,
                                 TransferChannel* out_ch,
                                 float* out_m_sent, float* out_e_sent) {
    if (!std::isfinite(metal)) metal = 0.0f;
    if (!std::isfinite(energy)) energy = 0.0f;
    if (metal <= 0.0f && energy <= 0.0f) return false;
    TileId src_t = kInvalidTile, dst_t = kInvalidTile;
    TransferChannel ch = find_resource_transfer_channel(state, from, to, &src_t, &dst_t);
    if (ch == TransferChannel::None) return false;
    if (out_ch) *out_ch = ch;

    SupplyZone* src_z = (src_t >= 0 && state.tiles[static_cast<size_t>(src_t)].biome != Biome::Water)
        ? state.find_zone(state.tiles[static_cast<size_t>(src_t)].zone_id)
        : state.find_adjacent_owned_zone(src_t, from);
    if (!src_z) src_z = state.richest_zone(from);
    SupplyZone* dst_z = (dst_t >= 0 && state.tiles[static_cast<size_t>(dst_t)].biome != Biome::Water)
        ? state.find_zone(state.tiles[static_cast<size_t>(dst_t)].zone_id)
        : state.richest_zone(to);
    if (!dst_z) dst_z = state.richest_zone(to);
    if (!src_z || !dst_z) return false;

    float m_sent = 0.0f, e_sent = 0.0f;
    if (metal > 0.0f) {
        float m_room = std::max(dst_z->metal, dst_z->metal_cap) - dst_z->metal;
        m_sent = clamp_val(metal, 0.0f, std::min(src_z->metal, std::max(0.0f, m_room)));
        if (m_sent <= 0.01f && src_z->metal > 0.01f) {
            m_sent = std::min(src_z->metal, metal); // Allow tribute even if receiver depot full
        }
        src_z->metal -= m_sent;
        dst_z->metal += m_sent;
    }
    if (energy > 0.0f) {
        float e_room = std::max(0.0f, dst_z->energy_cap - dst_z->energy);
        e_sent = clamp_val(energy, 0.0f, std::min(src_z->energy, e_room));
        src_z->energy -= e_sent;
        dst_z->energy += e_sent;
    }
    if (m_sent < 0.01f && e_sent < 0.01f) return false;

    if (out_m_sent) *out_m_sent = m_sent;
    if (out_e_sent) *out_e_sent = e_sent;
    if ((ch == TransferChannel::CargoAir || ch == TransferChannel::CargoSea) &&
        src_t >= 0 && dst_t >= 0) {
        Color4 vc = (ch == TransferChannel::CargoAir) ? Color4::from_hex(0x0284C7) : Color4::from_hex(0x059669);
        state.push_vfx(VfxType::SupplyDrop,
                       state.tiles[static_cast<size_t>(src_t)].center,
                       state.tiles[static_cast<size_t>(dst_t)].center, vc, 1.3f);
    }
    return true;
}

void DiplomacyState::write_to(ByteWriter& w) const {
    w.u32(next_proposal_id);
    w.u16(static_cast<uint16_t>(pairs.size()));
    for (const auto& p : pairs) {
        w.u16(p.a);
        w.u16(p.b);
        w.u8(static_cast<uint8_t>(p.status));
        w.f32(p.relation);
        w.u8((p.access_a_to_b ? 1 : 0) | (p.access_b_to_a ? 2 : 0) |
             (p.supply_ally_a_to_b ? 4 : 0) | (p.supply_ally_b_to_a ? 8 : 0));
        w.f32(p.nap_timer);
        w.f32(p.war_start_time);
    }
    w.u16(static_cast<uint16_t>(proposals.size()));
    for (const auto& pr : proposals) {
        w.u32(pr.id);
        w.u16(pr.from);
        w.u16(pr.to);
        w.u8(static_cast<uint8_t>(pr.type));
        w.u16(pr.third_nation);
        w.f32(pr.metal);
        w.f32(pr.energy);
        w.f32(pr.duration);
        w.f32(pr.expires_in);
        w.u8(pr.is_counter ? 1 : 0);
        w.str(pr.summary);
    }
}

bool DiplomacyState::read_from(ByteReader& r) {
    next_proposal_id = r.u32();
    uint16_t pc = r.u16();
    pairs.resize(pc);
    for (uint16_t i = 0; i < pc; ++i) {
        auto& p = pairs[i];
        p.a = r.u16();
        p.b = r.u16();
        p.status = static_cast<DiploStatus>(r.u8());
        p.relation = r.f32();
        uint8_t f = r.u8();
        p.access_a_to_b = (f & 1) != 0;
        p.access_b_to_a = (f & 2) != 0;
        p.supply_ally_a_to_b = (f & 4) != 0;
        p.supply_ally_b_to_a = (f & 8) != 0;
        p.nap_timer = r.f32();
        p.war_start_time = r.f32();
    }
    uint16_t prc = r.u16();
    proposals.resize(prc);
    for (uint16_t i = 0; i < prc; ++i) {
        auto& pr = proposals[i];
        pr.id = r.u32();
        pr.from = r.u16();
        pr.to = r.u16();
        pr.type = static_cast<ProposalType>(r.u8());
        pr.third_nation = r.u16();
        pr.metal = r.f32();
        pr.energy = r.f32();
        pr.duration = r.f32();
        pr.expires_in = r.f32();
        pr.is_counter = (r.u8() != 0);
        pr.summary = r.str();
    }
    return r.ok();
}

int count_shared_border_edges(const GameState& state, NationId a, NationId b, int* out_border_divs = nullptr) {
    int edges = 0;
    int divs = 0;
    for (const auto& t : state.tiles) {
        if (t.biome == Biome::Water || t.owner != a) continue;
        bool touches_b = false;
        for (TileId nb : t.neighbors) {
            if (nb >= 0 && nb < static_cast<TileId>(state.tiles.size()) &&
                state.tiles[nb].biome != Biome::Water && state.tiles[nb].owner == b) {
                ++edges;
                touches_b = true;
            }
        }
        if (out_border_divs && touches_b) {
            for (const auto& d : state.divisions) {
                if (!d.embarked && d.owner == a && d.tile == t.id) ++divs;
            }
        }
    }
    if (out_border_divs) {
        for (const auto& t : state.tiles) {
            if (t.biome == Biome::Water || t.owner != b) continue;
            bool touches_a = false;
            for (TileId nb : t.neighbors) {
                if (nb >= 0 && nb < static_cast<TileId>(state.tiles.size()) &&
                    state.tiles[nb].biome != Biome::Water && state.tiles[nb].owner == a) {
                    touches_a = true;
                    break;
                }
            }
            if (touches_a) {
                for (const auto& d : state.divisions) {
                    if (!d.embarked && d.owner == b && d.tile == t.id) ++divs;
                }
            }
        }
        *out_border_divs = divs;
    }
    return edges;
}

} // namespace ch
