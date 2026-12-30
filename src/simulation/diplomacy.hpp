#pragma once

#include "core/i18n.hpp"
#include "core/serialize.hpp"
#include "core/types.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace ch {

struct GameState;
struct Nation;

enum class DiploStatus : uint8_t {
    Neutral = 0,
    Ally = 1,
    War = 2
};

enum class ProposalType : uint8_t {
    MilitaryAccessOneWay = 1,
    MilitaryAccessMutual = 2,
    NonAggressionPact = 3,
    PeaceTreaty = 4,
    Alliance = 5,
    CallToArms = 6,
    UltimatumTribute = 7,
    UltimatumAccess = 8,
    TerritoryOffer = 9,
    TerritoryRequest = 10,
    UltimatumTerritory = 11
};

inline bool is_territory_proposal(ProposalType t) {
    return t == ProposalType::TerritoryOffer ||
           t == ProposalType::TerritoryRequest ||
           t == ProposalType::UltimatumTerritory;
}

inline bool is_ultimatum_proposal(ProposalType t) {
    return t == ProposalType::UltimatumTribute ||
           t == ProposalType::UltimatumAccess ||
           t == ProposalType::UltimatumTerritory;
}

enum class AiEvalResult : uint8_t {
    Accept = 0,
    Decline = 1,
    CounterOffer = 2
};

struct DiploPair {
    NationId a = 0; // always a < b
    NationId b = 0;
    DiploStatus status = DiploStatus::Neutral;
    float relation = 0.0f;          // -100..+100
    bool access_a_to_b = false;       // nation a may enter nation b's territory
    bool access_b_to_a = false;       // nation b may enter nation a's territory
    bool supply_ally_a_to_b = false;  // nation a pays upkeep/movement energy for allied b troops inside a
    bool supply_ally_b_to_a = false;  // nation b pays upkeep/movement energy for allied a troops inside b
    float nap_timer = 0.0f;         // seconds left on Non-Aggression Pact / Truce
    float war_start_time = 0.0f;
    float trust = 0.0f;             // 0..35 earned over sustained peace/cooperation
    float grievance = 0.0f;         // -100..0 lingering resentment from war/nukes/betrayal
    float tribute_opinion = 0.0f;   // 0..25 capped diminishing-returns tribute bonus
    float nap_cooldown = 0.0f;      // seconds before another NAP proposal is allowed
    float proposal_cooldown = 0.0f; // seconds after a declined proposal
    float border_friction = 0.0f;   // -30..0 dynamic friction along shared borders
};

struct RelationBreakdown {
    float treaties = 0.0f;
    float shared_enemies = 0.0f;
    float border_friction = 0.0f;
    float threat_infamy = 0.0f;
    float trust = 0.0f;
    float tribute = 0.0f;
    float grievance = 0.0f;
    float target_total = 0.0f;
};

struct DiploProposal {
    uint32_t id = 0;
    NationId from = 0;
    NationId to = 0;
    ProposalType type = ProposalType::PeaceTreaty;
    NationId third_nation = 0;      // for CallToArms
    float metal = 0.0f;             // tribute/offer/demand
    float energy = 0.0f;
    float duration = kNapDuration;  // for NAP
    float expires_in = 45.0f;       // seconds before auto-expiry
    bool is_counter = false;
    std::string summary;
    std::vector<TileId> tiles;      // involved tiles for territorial proposals
};

inline const char* diplo_status_name(DiploStatus s) {
    switch (s) {
        case DiploStatus::Neutral: return tr("Neutral", "Нейтр.");
        case DiploStatus::Ally:    return tr("Ally", "Союз");
        case DiploStatus::War:     return tr("War", "Война");
    }
    return tr("Neutral", "Нейтр.");
}

inline const char* proposal_type_name(ProposalType t) {
    switch (t) {
        case ProposalType::MilitaryAccessOneWay: return tr("Military Access (One-Way)", "Право прохода (в одну сторону)");
        case ProposalType::MilitaryAccessMutual: return tr("Mutual Military Access", "Взаимный проход войск");
        case ProposalType::NonAggressionPact:    return tr("Non-Aggression Pact", "Пакт о ненападении");
        case ProposalType::PeaceTreaty:          return tr("Peace Treaty", "Мирный договор");
        case ProposalType::Alliance:             return tr("Military Alliance", "Военный союз");
        case ProposalType::CallToArms:           return tr("Call to Arms", "Призыв к войне");
        case ProposalType::UltimatumTribute:     return tr("Ultimatum (Tribute)", "Ультиматум (дань)");
        case ProposalType::UltimatumAccess:      return tr("Ultimatum (Access)", "Ультиматум (проход)");
        case ProposalType::TerritoryOffer:       return tr("Territory Offer", "Передача территорий");
        case ProposalType::TerritoryRequest:     return tr("Territory Request", "Запрос территорий");
        case ProposalType::UltimatumTerritory:   return tr("Ultimatum (Territory)", "Ультиматум (территории)");
    }
    return tr("Proposal", "Предложение");
}

enum class TransferChannel : uint8_t {
    None = 0,
    LandConnected = 1,
    CargoAir = 2,
    CargoSea = 3
};

struct ResourceObligation {
    uint32_t id = 0;
    NationId from = 0;
    NationId to = 0;
    float metal = 0.0f;
    float energy = 0.0f;
    float time_remaining = 180.0f;
    float total_time = 180.0f;
    bool from_ultimatum = true;
    std::string label;
};

struct WarAlert {
    uint32_t id = 0;
    NationId aggressor = kNeutralNation;
    NationId defender = kNeutralNation;
    float time_remaining = 45.0f;
    float total_time = 45.0f;
};

struct DiplomacyState {
    std::vector<DiploPair> pairs;
    std::vector<DiploProposal> proposals;
    uint32_t next_proposal_id = 1;
    std::vector<ResourceObligation> obligations;
    uint32_t next_obligation_id = 1;
    std::vector<WarAlert> war_alerts;
    uint32_t next_war_alert_id = 1;
    std::vector<std::string> recent_events;

    void init_for_nations(const std::vector<Nation>& nations);

    DiploPair* get_pair(NationId a, NationId b);
    const DiploPair* get_pair(NationId a, NationId b) const;

    DiploStatus status(NationId a, NationId b) const;
    float relation(NationId a, NationId b) const;
    bool are_at_war(NationId a, NationId b) const;
    bool are_allied(NationId a, NationId b) const;
    bool has_access(NationId mover, NationId host) const;
    bool supplies_ally(NationId host, NationId guest) const;
    void set_supply_ally(NationId host, NationId guest, bool enabled);
    bool can_enter_territory(NationId mover, NationId owner) const;
    bool can_declare_war(NationId a, NationId b) const;
    float nap_remaining(NationId a, NationId b) const;
    bool can_propose_nap(NationId a, NationId b, std::string* out_reason = nullptr) const;
    float proposal_cooldown_remaining(NationId a, NationId b) const;
    float nap_cooldown_remaining(NationId a, NationId b) const;
    RelationBreakdown compute_breakdown(const GameState& state, NationId viewer, NationId other) const;

    void adjust_relation(NationId a, NationId b, float delta);
    float add_tribute_opinion(NationId a, NationId b, float raw_boost);
    void push_event(const std::string& msg);

    bool declare_war(GameState& state, NationId attacker, NationId target);
    bool make_peace(GameState& state, NationId a, NationId b, float truce_sec = 120.0f);
    bool set_alliance(GameState& state, NationId a, NationId b, bool active);
    void set_access(NationId a, NationId b, bool a_to_b, bool b_to_a);
    void set_nap(NationId a, NationId b, float duration_sec);

    void on_nuke_used(GameState& state, NationId attacker, NationId victim);

    void tick(GameState& state, float dt);

    std::string build_summary(const GameState& state, const DiploProposal& p) const;
    uint32_t add_proposal(GameState& state, DiploProposal p);
    uint32_t add_obligation(GameState& state, NationId from, NationId to,
                            float metal, float energy, float deadline_sec, bool from_ultimatum);

    // Evaluates a proposal targeted at an AI nation (may accept, decline, or push a counter-offer to sender)
    AiEvalResult evaluate_ai_proposal(GameState& state, const DiploProposal& p);

    // Applies an accepted proposal (transfers tribute, territory, sets treaties, calls to arms, updates relations)
    bool apply_accepted_proposal(GameState& state, const DiploProposal& p);

    void write_to(ByteWriter& w) const;
    bool read_from(ByteReader& r);
};

int transfer_territory_tiles(GameState& state, NationId giver, NationId receiver,
                             const std::vector<TileId>& tiles);

TransferChannel find_resource_transfer_channel(const GameState& state, NationId from, NationId to,
                                               TileId* out_src_tile = nullptr, TileId* out_dst_tile = nullptr);
const char* transfer_channel_name(TransferChannel ch);
bool execute_diplomatic_transfer(GameState& state, NationId from, NationId to,
                                 float metal, float energy,
                                 TransferChannel* out_ch = nullptr,
                                 float* out_m_sent = nullptr, float* out_e_sent = nullptr);

} // namespace ch
