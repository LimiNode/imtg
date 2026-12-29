#include "Application.hpp"
#include "database.hpp"
#include "inline_view.hpp"

#include <algorithm>
#include <chrono>

namespace counter {
using namespace imtg;
using namespace std::chrono_literals;
using example::begin;
using example::checked;
using example::commit;
using example::require;
namespace data = example::data;

namespace {

UserId owner_of(const ConversationKey& key, const example::Settings& config)
{
    const auto owner = std::get<UserInChat>(key.session_scope).user_id;
    require(key.bot_id == config.bot && key.chat_id.value == static_cast<std::int64_t>(owner.value)
            && std::find(config.users.begin(), config.users.end(), owner) != config.users.end());
    return owner;
}

} // namespace

void Application::plan()
{
    std::string cursor;
    do {
        auto work = begin(m_db);
        auto& tx = *work.transaction();
        const auto page = checked(m_claims.claim_render_intents(1, m_clock.now(), 30s, cursor, tx));
        cursor = page.continuation.value_or("");
        if (page.claims.empty()) {
            commit(work);
            continue;
        }
        const auto& claim = page.claims.front();
        const auto intent = checked(RenderIntentRepository{}.load(claim.id, tx));
        require(intent.has_value());
        const auto& key = intent->conversation;
        const auto state = load(owner_of(key, m_config), tx);
        const auto marker = checked(DesiredGenerationRepository{}.load(key.encode(), tx));
        commit(work);

        const auto revision = state.session.revision;
        const auto& target = state.target;
        require(intent->session_revision == revision);
        const auto kind = state.message ? EffectKind::Edit : EffectKind::Send;
        const auto view = example::project(render(m_actions, m_controls, state.session, state.model), m_tokens);
        ReconciliationInput input{claim.id, target.target_identity, kind, "body", revision,
            target.confirmed_applied_revision, RenderPolicy::OnChange, 1, view.canonical(state.message),
            key, revision, marker.value, marker.row_revision, target.revision};
        input.context = ReconciliationContext{claim.id, key, revision, revision, marker.value,
            marker.row_revision, target.target_identity, kind, "body", target.revision,
            target.confirmed_applied_revision, input.render_policy, claim.claim_token, claim.row_revision};
        const auto plan = checked(ReconciliationPlanner{}.build(input));
        AtomicReconciliation tx2(m_db, m_claims, m_outbox);
        const auto result = tx2.publish(plan, claim.id, claim.claim_token, claim.row_revision, m_clock.now());
        if (result.outcome == ReconciliationOutcome::Unknown) {
            require(checked(tx2.inspect_unknown(plan, claim.id, m_clock.now())).outcome
                    == ReconciliationRecoveryOutcome::Published);
        } else {
            require(result.outcome == ReconciliationOutcome::Planned
                    || result.outcome == ReconciliationOutcome::AlreadyApplied);
        }
        return;
    } while (!cursor.empty() && !example::stopping());
}

void Application::deliver()
{
    std::string cursor;
    do {
        auto work = begin(m_db);
        const auto page = checked(m_outbox.claim_outbox_effects(1, m_clock.now(), 30s,
                                                                 cursor, *work.transaction()));
        cursor = page.continuation.value_or("");
        commit(work);
        if (page.effects.empty()) continue;

        const auto& effect = page.effects.front();
        const auto target = checked(decode_logical_target_identity(effect.slot.target_identity));
        const auto& key = target.conversation;
        const auto state = snapshot(owner_of(key, m_config));
        const auto view = example::project(render(m_actions, m_controls, state.session, state.model), m_tokens);
        // Restore only the exact immutable TX2 payload, including destination,
        // revision-bound controls and row layout, even on a different process.
        require(effect.slot.target_identity == state.target.target_identity
                && effect.desired_revision == state.session.revision
                && effect.slot.render_intent_id == RenderIntentRepository::make_id(key, state.session.revision)
                && effect.slot.effect_kind == (state.message ? EffectKind::Edit : EffectKind::Send)
                && effect.slot.effect_position == "body" && effect.payload_version == 1
                && effect.payload == view.canonical(state.message));

        auto marker = begin(m_db);
        const auto admitted = checked(m_outbox.mark_dispatch_admitted(effect.id, effect.claim_token,
            effect.revision, m_clock.now(), *marker.transaction()));
        commit(marker);
        const auto response = state.message
            ? m_api.execute(data::EditMessageText{key.chat_id, state.message, view.text, view.keyboard})
            : m_api.execute(data::SendMessage{key.chat_id, view.text, view.keyboard});

        auto ack = begin(m_db);
        const auto now = m_clock.now();
        const auto& id = admitted.id;
        const auto token = admitted.claim_token;
        const auto revision = admitted.revision;
        if (response.succeeded() && response.message_id) {
            checked(m_outbox.acknowledge_success(id, token, revision, now,
                std::to_string(response.message_id->value), m_applied, *ack.transaction()));
        } else if (const auto delay = example::retry_delay(response, admitted.attempt_count)) {
            checked(m_outbox.record_retryable_failure(id, token, revision, now, now + *delay,
                                                       *ack.transaction()));
        } else if (response.outcome == example::net::TelegramOutcome::ClientError
                   || response.outcome == example::net::TelegramOutcome::InvalidRequest) {
            checked(m_outbox.record_failed(id, token, revision, now, *ack.transaction()));
        } else {
            checked(m_outbox.record_unknown_outcome(id, token, revision, now, *ack.transaction()));
        }
        commit(ack);
        return;
    } while (!cursor.empty() && !example::stopping());
}

} // namespace counter
