#pragma once

#include <imtg/reconciliation/outbox.hpp>
#include <imtg/storage/mdbx_storage.hpp>

#include "test_support.hpp"

#include <chrono>
#include <memory>
#include <string>

// Exercise the same TX1/TX2/dispatch chain with a persistent owner or
// with intentional reopen boundaries after admission and acknowledgement.
template<typename Begin, typename Reopen>
void mdbx_repository_workload(const std::unique_ptr<imtg::MdbxStorageBackend>& backend,
                              Begin begin_work, Reopen reopen)
{
    const imtg::ConversationKey conversation{imtg::BotId{7}, imtg::ChatId{42}, imtg::Chat{}};
    const imtg::UpdateIdentity update{conversation.bot_id, 19};
    const imtg::ClockTime now{std::chrono::seconds(100)};
    imtg::SessionRepository sessions;
    imtg::ProcessedUpdateRepository processed;
    imtg::RenderIntentRepository intents;
    imtg::RenderIntentClaimRepository claims;
    imtg::DesiredGenerationRepository generations;
    imtg::OutboxRepository outbox;
    imtg::AppliedTargetRepository applied;
    imtg::Fsm fsm;
    CHECK(fsm.add_transition({"start", 1}, {"begin", 1}, {"ready", 1}));
    imtg::SessionRecord initial;
    initial.conversation = conversation;
    initial.state = {"start", 1};
    initial.screen = {"start", 1};
    initial.created_at = now;
    initial.last_transition_at = now;
    {
        imtg::AtomicUpdateProcessor processor(*backend, sessions, processed, intents);
        const auto failed = processor.process(update, conversation, fsm,
            imtg::FsmEvent{{"missing", 1}}, now, initial);
        CHECK(failed.outcome == imtg::UpdateProcessOutcome::Failed);
        auto read = begin_work(*backend, imtg::TransactionMode::ReadOnly);
        const auto absent_session = sessions.load(conversation, *read.transaction());
        const auto absent_marker = read.transaction()->read("processed_updates", update.encode());
        const auto absent_intents = read.transaction()->scan("render_intents", {}, 10);
        CHECK(absent_session && !absent_session.value());
        CHECK(absent_marker && !absent_marker.value());
        CHECK(absent_intents && absent_intents.value().empty());
        CHECK(read.commit().outcome == imtg::CommitOutcome::Committed);
    }
    imtg::UpdateProcessResult tx1;
    {
        imtg::AtomicUpdateProcessor processor(*backend, sessions, processed, intents);
        tx1 = processor.process(update, conversation, fsm,
            imtg::FsmEvent{{"begin", 1}}, now, initial);
        CHECK(tx1.outcome == imtg::UpdateProcessOutcome::Committed);
        CHECK(tx1.session && tx1.render_intent);
        CHECK(processor.process(update, conversation, fsm,
            imtg::FsmEvent{{"begin", 1}}, now).outcome == imtg::UpdateProcessOutcome::Duplicate);
    }
    imtg::RenderIntentClaim intent_claim;
    imtg::DesiredGeneration generation;
    {
        auto work = begin_work(*backend);
        const auto marker = generations.ensure(conversation.encode(), *work.transaction());
        const auto claimed = claims.claim_render_intents(
            1, now, std::chrono::hours(1), {}, *work.transaction());
        CHECK(marker && claimed && claimed.value().claims.size() == 1);
        generation = marker.value();
        intent_claim = claimed.value().claims.front();
        CHECK(intent_claim.id == *tx1.render_intent);
        CHECK(work.commit().outcome == imtg::CommitOutcome::Committed);
    }
    const auto target = imtg::make_logical_target_identity(conversation, "body");
    CHECK(target);
    imtg::ReconciliationInput input{*tx1.render_intent, target.value(), imtg::EffectKind::Edit,
        "body", tx1.session->revision, 0, imtg::RenderPolicy::OnChange, 1, "ready payload"};
    input.conversation = conversation;
    input.session_revision = tx1.session->revision;
    input.desired_generation = generation.value;
    input.desired_generation_row_revision = generation.row_revision;
    input.context = imtg::ReconciliationContext{
        *tx1.render_intent, conversation, tx1.session->revision, tx1.session->revision,
        generation.value, generation.row_revision, target.value(), imtg::EffectKind::Edit,
        "body", 0, 0, imtg::RenderPolicy::OnChange,
        intent_claim.claim_token, intent_claim.row_revision};
    const auto plan = imtg::ReconciliationPlanner{}.build(input);
    CHECK(plan && !plan.value().no_op);
    {
        imtg::AtomicReconciliation publisher(*backend, claims, outbox);
        auto work = begin_work(*backend);
        CHECK(publisher.stage(plan.value(), *tx1.render_intent, intent_claim.claim_token,
                              intent_claim.row_revision, now, *work.transaction()));
        work.rollback();
        auto read = begin_work(*backend, imtg::TransactionMode::ReadOnly);
        const auto absent = outbox.load(plan.value().effect.id, *read.transaction());
        const auto unchanged = claims.inspect(*tx1.render_intent, now, *read.transaction());
        CHECK(absent && !absent.value());
        CHECK(unchanged && unchanged.value()
              && unchanged.value()->state == imtg::RenderIntentLifecycleState::Claimed
              && unchanged.value()->row_revision == intent_claim.row_revision);
        CHECK(read.commit().outcome == imtg::CommitOutcome::Committed);
        const auto published = publisher.publish(plan.value(), *tx1.render_intent,
            intent_claim.claim_token, intent_claim.row_revision, now);
        CHECK(published.outcome == imtg::ReconciliationOutcome::Planned && published.effect);
    }
    imtg::OutboxEffect admitted;
    {
        auto work = begin_work(*backend);
        const auto claimed = outbox.claim_outbox_effects(
            1, now, std::chrono::hours(1), {}, *work.transaction());
        CHECK(claimed && claimed.value().effects.size() == 1);
        const auto claim = claimed.value().effects.front();
        CHECK(work.commit().outcome == imtg::CommitOutcome::Committed);
        auto admission = begin_work(*backend);
        const auto result = outbox.mark_dispatch_admitted(claim.id, claim.claim_token,
            claim.revision, now, *admission.transaction());
        CHECK(result);
        admitted = result.value();
        CHECK(admission.commit().outcome == imtg::CommitOutcome::Committed);
    }
    reopen();
    {
        auto read = begin_work(*backend);
        const auto session = sessions.load(conversation, *read.transaction());
        const auto intent = intents.load(*tx1.render_intent, *read.transaction());
        const auto claim = claims.inspect(*tx1.render_intent, now, *read.transaction());
        const auto marker = generations.load(conversation.encode(), *read.transaction());
        const auto effect = outbox.load(admitted.id, *read.transaction());
        const auto owner = read.transaction()->read("outbox_dispatch_targets", target.value());
        CHECK(session && session.value() && session.value()->state.name == "ready"
              && session.value()->revision == tx1.session->revision);
        CHECK(intent && intent.value() && intent.value()->id == *tx1.render_intent);
        CHECK(claim && claim.value() && claim.value()->state == imtg::RenderIntentLifecycleState::Planned
              && claim.value()->claim_token == intent_claim.claim_token);
        CHECK(marker && marker.value().value == generation.value
              && marker.value().row_revision == generation.row_revision);
        CHECK(effect && effect.value() && effect.value()->state == imtg::OutboxEffectState::DispatchAdmitted
              && effect.value()->payload == "ready payload"
              && effect.value()->revision == admitted.revision);
        CHECK(owner && owner.value() && owner.value()->value.substr(0, 3) == "DT1");
        CHECK(owner.value()->value.find(admitted.id.value) != std::string::npos);
        const auto duplicate = processed.record_if_new(update, *read.transaction());
        CHECK(duplicate && !duplicate.value());
        const auto acknowledged = outbox.acknowledge_success(admitted.id, admitted.claim_token,
            admitted.revision, now, "telegram-message-42", applied, *read.transaction());
        CHECK(acknowledged && acknowledged.value().state == imtg::OutboxEffectState::Succeeded);
        CHECK(read.commit().outcome == imtg::CommitOutcome::Committed);
    }
    reopen();
    {
        auto read = begin_work(*backend, imtg::TransactionMode::ReadOnly);
        const auto effect = outbox.load(admitted.id, *read.transaction());
        const auto confirmed = applied.load(target.value(), *read.transaction());
        const auto owner = read.transaction()->read("outbox_dispatch_targets", target.value());
        CHECK(effect && effect.value() && effect.value()->state == imtg::OutboxEffectState::Succeeded);
        CHECK(confirmed && confirmed.value()
              && confirmed.value()->confirmed_applied_revision == tx1.session->revision
              && confirmed.value()->physical_identity == "telegram-message-42"
              && confirmed.value()->last_confirmed_effect == admitted.id);
        CHECK(owner && owner.value() && owner.value()->revision == 2);
        CHECK(owner.value()->value == std::string("DT1") + std::string(16, '\0'));
        CHECK(read.commit().outcome == imtg::CommitOutcome::Committed);
    }
}
