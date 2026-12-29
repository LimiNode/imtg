#include "imtg/reconciliation/outbox.hpp"
#include "test_support.hpp"
#include "due_fixture.hpp"

#include <chrono>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <utility>

namespace {

using namespace imtg;
using namespace std::chrono_literals;

static_assert(delivery_eligibility(OutboxEffectState::ClaimedBeforeDispatch, true, true)
              == DeliveryEligibility::Wait);
static_assert(delivery_eligibility(OutboxEffectState::ClaimedBeforeDispatch, true, false)
              == DeliveryEligibility::Claim);
static_assert(delivery_eligibility(OutboxEffectState::DispatchAdmitted, false, false)
              == DeliveryEligibility::Quarantine);
static_assert(delivery_eligibility(OutboxEffectState::UnknownOutcome, true, false)
              == DeliveryEligibility::Wait);

UnitOfWork begin(IStorageBackend& backend, TransactionMode mode = TransactionMode::ReadWrite)
{
    auto result = UnitOfWork::begin(backend, mode);
    CHECK(result);
    return std::move(result).value();
}

ConversationKey conversation()
{
    return ConversationKey{BotId{7}, ChatId{42}, Chat{}};
}

std::string target()
{
    const auto encoded = make_logical_target_identity(conversation(), "body");
    CHECK(encoded);
    return encoded.value();
}

std::string dispatch_owner(std::string_view effect_id, ClaimToken token)
{
    std::string encoded{"DT1"};
    for (unsigned i = 0; i != 8; ++i)
        encoded.push_back(static_cast<char>((effect_id.size() >> (8 * i)) & 0xff));
    encoded.append(effect_id);
    for (unsigned i = 0; i != 8; ++i)
        encoded.push_back(static_cast<char>((token.value >> (8 * i)) & 0xff));
    return encoded;
}

std::uint64_t next_test_update_id = 1;

OutboxEffect make_effect(std::string id, StorageRevision desired,
                         std::string payload = "payload",
                         ConversationKey owner = conversation())
{
    (void)id;
    const auto update = UpdateIdentity{owner.bot_id, next_test_update_id++};
    const RenderIntentId render_intent =
        RenderIntentRepository::make_id(owner, desired, update);
    const auto target_result = make_logical_target_identity(owner, "body");
    CHECK(target_result);
    const auto target_identity = target_result.value();
    ReconciliationInput input{
        render_intent, target_identity, EffectKind::Edit, "body", desired, 0,
        RenderPolicy::OnChange, 1, std::move(payload)};
    input.conversation = owner;
    input.session_revision = desired;
    input.desired_generation = 1;
    input.desired_generation_row_revision = 1;
    input.applied_target_revision = 0;
    input.context = ReconciliationContext{
        render_intent, owner, desired, desired, 1, 1, target_identity,
        EffectKind::Edit, "body", 0, 0, RenderPolicy::OnChange,
        ClaimToken{1}, 1};
    ReconciliationPlanner planner;
    const auto plan = planner.build(input);
    CHECK(plan && !plan.value().no_op);
    return plan.value().effect;
}

void ensure_delivery_context(InMemoryStorageBackend& backend, const OutboxEffect& effect)
{
    const auto parsed = decode_logical_target_identity(effect.slot.target_identity);
    CHECK(parsed);
    const auto key = parsed.value().conversation;
    const auto session_key = key.encode();
    SessionRecord record;
    record.conversation = key;
    record.state = FsmStateId{"state", 1};
    record.screen = ScreenIdentity{"screen", 1};
    const auto encoded = encode_session_record(record);
    CHECK(encoded);

    auto read = begin(backend, TransactionMode::ReadOnly);
    const auto existing = read.transaction()->read("sessions", session_key);
    CHECK(existing);
    const auto read_commit = read.commit();
    CHECK(read_commit.outcome == CommitOutcome::Committed);
    if (!existing.value()) {
        auto create = begin(backend);
        CHECK(create.transaction()->create_if_absent("sessions", session_key, encoded.value()));
        CHECK(create.commit().outcome == CommitOutcome::Committed);
    }
    auto current = begin(backend, TransactionMode::ReadOnly);
    auto row = current.transaction()->read("sessions", session_key);
    CHECK(row);
    auto current_commit = current.commit();
    CHECK(current_commit.outcome == CommitOutcome::Committed);
    StorageRevision revision = row.value() ? row.value()->revision : 0;
    while (revision < effect.desired_revision) {
        auto advance = begin(backend);
        const auto written = advance.transaction()->write("sessions", session_key,
                                                          encoded.value(), revision);
        CHECK(written);
        CHECK(advance.commit().outcome == CommitOutcome::Committed);
        revision = written.value();
    }

    const auto origin_marker = effect.slot.render_intent_id.value.rfind("|u=");
    CHECK(origin_marker != std::string::npos);
    const auto origin_id = std::stoull(effect.slot.render_intent_id.value.substr(origin_marker + 3));
    RenderIntentRepository intents;
    auto intent_work = begin(backend);
    const RenderIntent origin_intent{
        effect.slot.render_intent_id, key, effect.desired_revision, "screen",
        UpdateIdentity{key.bot_id, origin_id}};
    const auto appended = intents.append(origin_intent, *intent_work.transaction());
    CHECK(appended);
    CHECK(intent_work.commit().outcome == CommitOutcome::Committed);
}

void insert_effect(InMemoryStorageBackend& backend, const OutboxEffect& effect)
{
    ensure_delivery_context(backend, effect);
    OutboxRepository repository;
    auto work = begin(backend);
    CHECK(repository.create_or_validate(effect, *work.transaction()));
    CHECK(work.commit().outcome == CommitOutcome::Committed);
}

OutboxEffect read_effect(InMemoryStorageBackend& backend, const OutboxEffectId& id)
{
    OutboxRepository repository;
    auto work = begin(backend, TransactionMode::ReadOnly);
    const auto effect = repository.load(id, *work.transaction());
    CHECK(effect && effect.value());
    CHECK(work.commit().outcome == CommitOutcome::Committed);
    return *effect.value();
}

OutboxEffect claim_one(InMemoryStorageBackend& backend, OutboxRepository& repository,
                       ClockTime now = ClockTime{});
OutboxEffect admit(InMemoryStorageBackend& backend, OutboxRepository& repository,
                   const OutboxEffect& claim, ClockTime now = ClockTime{});

void test_competing_claims_and_lease_fencing()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    const auto effect = make_effect("claim-race", 1);
    insert_effect(backend, effect);

    auto left = begin(backend);
    auto right = begin(backend);
    const auto left_page = repository.claim_outbox_effects(1, ClockTime{}, 1h, {},
                                                            *left.transaction());
    const auto right_page = repository.claim_outbox_effects(1, ClockTime{}, 1h, {},
                                                             *right.transaction());
    CHECK(left_page && right_page && left_page.value().effects.size() == 1
          && right_page.value().effects.size() == 1);
    const auto left_claim = left_page.value().effects.front();
    const auto right_claim = right_page.value().effects.front();
    CHECK(left_claim.claim_token.value == 1 && right_claim.claim_token.value == 1);
    CHECK(left.commit().outcome == CommitOutcome::Committed);
    CHECK(right.commit().outcome == CommitOutcome::RejectedConflict);

    auto renew = begin(backend);
    const auto renewed = repository.renew_outbox_effect(
        effect.id, left_claim.claim_token, left_claim.revision, ClockTime{},
        ClockTime{2h}, *renew.transaction());
    CHECK(renewed && renew.commit().outcome == CommitOutcome::Committed);

    auto shortened = begin(backend);
    const auto rejected_shortening = repository.renew_outbox_effect(
        effect.id, left_claim.claim_token, renewed.value().revision, ClockTime{},
        ClockTime{90min}, *shortened.transaction());
    CHECK(!rejected_shortening && rejected_shortening.error().code == ErrorCode::InvalidArgument);
    CHECK(shortened.transaction()->state() == TransactionState::RolledBack);

    auto expired = begin(backend);
    const auto stale = repository.renew_outbox_effect(
        effect.id, left_claim.claim_token, renewed.value().revision,
        ClockTime{3h}, ClockTime{4h}, *expired.transaction());
    CHECK(!stale && stale.error().code == ErrorCode::StorageStaleClaim);
    CHECK(expired.transaction()->state() == TransactionState::RolledBack);

    auto reclaim = begin(backend);
    const auto reclaimed = repository.claim_outbox_effects(
        1, ClockTime{3h}, 1h, {}, *reclaim.transaction());
    CHECK(reclaimed && reclaimed.value().effects.size() == 1
          && reclaimed.value().effects.front().claim_token.value == 2);
    CHECK(reclaim.commit().outcome == CommitOutcome::Committed);

    auto stale_ack = begin(backend);
    const auto old_admission = repository.mark_dispatch_admitted(
        effect.id, left_claim.claim_token, renewed.value().revision,
        ClockTime{3h}, *stale_ack.transaction());
    CHECK(!old_admission && old_admission.error().code == ErrorCode::StorageStaleClaim);
    CHECK(stale_ack.transaction()->state() == TransactionState::RolledBack);
}

void test_dispatch_boundary_and_unknown_recovery()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    const auto effect = make_effect("dispatch-boundary", 1);
    insert_effect(backend, effect);

    auto claim_work = begin(backend);
    const auto claimed = repository.claim_outbox_effects(
        1, ClockTime{}, 1h, {}, *claim_work.transaction());
    CHECK(claimed && claimed.value().effects.size() == 1);
    const auto claim = claimed.value().effects.front();
    CHECK(claim_work.commit().outcome == CommitOutcome::Committed);

    auto admission_work = begin(backend);
    const auto admitted = repository.mark_dispatch_admitted(
        effect.id, claim.claim_token, claim.revision, ClockTime{},
        *admission_work.transaction());
    CHECK(admitted && admitted.value().state == OutboxEffectState::DispatchAdmitted);
    CHECK(admission_work.commit().outcome == CommitOutcome::Committed);

    // A worker crash after the durable marker must not make the effect claimable.
    auto recovery_work = begin(backend);
    const auto recovery = repository.claim_outbox_effects(
        1, ClockTime{2h}, 1h, {}, *recovery_work.transaction());
    CHECK(recovery && recovery.value().effects.empty());
    CHECK(recovery_work.commit().outcome == CommitOutcome::Committed);
    const auto unknown = read_effect(backend, effect.id);
    CHECK(unknown.state == OutboxEffectState::UnknownOutcome);

    auto blind_retry = begin(backend);
    const auto rejected = repository.retry_unknown_effect(
        effect.id, unknown.claim_token, unknown.revision, ClockTime{2h}, false,
        ClockTime{2h}, *blind_retry.transaction());
    CHECK(!rejected && rejected.error().code == ErrorCode::InvalidState);
    CHECK(blind_retry.transaction()->state() == TransactionState::RolledBack);

    auto safe_retry = begin(backend);
    const auto requeued = repository.retry_unknown_effect(
        effect.id, unknown.claim_token, unknown.revision, ClockTime{2h}, true,
        ClockTime{3h}, *safe_retry.transaction());
    CHECK(requeued && requeued.value().state == OutboxEffectState::RetryableFailure);
    CHECK(safe_retry.commit().outcome == CommitOutcome::Committed);

    auto retry_claim = begin(backend);
    const auto not_yet = repository.claim_outbox_effects(
        1, ClockTime{2h}, 1h, {}, *retry_claim.transaction());
    CHECK(not_yet && not_yet.value().effects.empty());
    CHECK(retry_claim.commit().outcome == CommitOutcome::Committed);
    auto eligible_claim = begin(backend);
    const auto eligible = repository.claim_outbox_effects(
        1, ClockTime{3h}, 1h, {}, *eligible_claim.transaction());
    CHECK(eligible && eligible.value().effects.size() == 1);
    const auto eligible_effect = eligible.value().effects.front();
    CHECK(eligible_claim.commit().outcome == CommitOutcome::Committed);

    auto rejected_work = begin(backend);
    const auto retryable = repository.record_retryable_failure(
        effect.id, eligible_effect.claim_token, eligible_effect.revision,
        ClockTime{3h}, ClockTime{4h}, *rejected_work.transaction());
    CHECK(retryable && retryable.value().state == OutboxEffectState::RetryableFailure);
    CHECK(rejected_work.commit().outcome == CommitOutcome::Committed);

    // A lost commit acknowledgement is resolved by reading the authoritative row.
    auto ambiguous_claim_work = begin(backend);
    const auto ambiguous_claim = repository.claim_outbox_effects(
        1, ClockTime{4h}, 1h, {}, *ambiguous_claim_work.transaction());
    CHECK(ambiguous_claim && ambiguous_claim.value().effects.size() == 1);
    const auto ambiguous_effect = ambiguous_claim.value().effects.front();
    CHECK(ambiguous_claim_work.commit().outcome == CommitOutcome::Committed);
    auto ambiguous_transition = begin(backend);
    const auto admitted_again = repository.mark_dispatch_admitted(
        effect.id, ambiguous_effect.claim_token, ambiguous_effect.revision,
        ClockTime{4h}, *ambiguous_transition.transaction());
    CHECK(admitted_again);
    InMemoryFailureInjection injection;
    injection.unknown_after_publish = true;
    backend.set_failure_injection(injection);
    const auto unknown_commit = ambiguous_transition.commit();
    CHECK(unknown_commit.outcome == CommitOutcome::Unknown);
    const auto authoritative = read_effect(backend, effect.id);
    CHECK(authoritative.state == OutboxEffectState::DispatchAdmitted);
}

void test_unknown_success_resolution()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    AppliedTargetRepository applied;
    const auto effect = make_effect("late-success", 1);
    insert_effect(backend, effect);
    const auto claim = claim_one(backend, repository);
    const auto admitted = admit(backend, repository, claim);

    auto expire = begin(backend);
    const auto expired = repository.claim_outbox_effects(
        1, ClockTime{2h}, 1h, {}, *expire.transaction());
    CHECK(expired && expired.value().effects.empty());
    CHECK(expire.commit().outcome == CommitOutcome::Committed);
    const auto unknown = read_effect(backend, effect.id);
    CHECK(unknown.state == OutboxEffectState::UnknownOutcome);

    UnknownSuccessEvidence evidence{unknown.id, unknown.claim_token, unknown.revision, 0,
                                    unknown.slot.target_identity,
                                    std::string{"telegram:message:late"}};

    auto forge_owner = begin(backend);
    const auto owner_row = forge_owner.transaction()->read(
        "outbox_dispatch_targets", unknown.slot.target_identity);
    CHECK(owner_row && owner_row.value());
    CHECK(forge_owner.transaction()->write(
        "outbox_dispatch_targets", unknown.slot.target_identity,
        dispatch_owner("forged", ClaimToken{99}), owner_row.value()->revision));
    CHECK(forge_owner.commit().outcome == CommitOutcome::Committed);
    auto rejected_owner = begin(backend);
    const auto owner_result = repository.resolve_unknown_success(
        evidence, ClockTime{2h}, applied, *rejected_owner.transaction());
    CHECK(!owner_result && owner_result.error().code == ErrorCode::StorageConflict);
    CHECK(rejected_owner.transaction()->state() == TransactionState::RolledBack);

    auto restore_owner = begin(backend);
    const auto forged_row = restore_owner.transaction()->read(
        "outbox_dispatch_targets", unknown.slot.target_identity);
    CHECK(forged_row && forged_row.value());
    CHECK(restore_owner.transaction()->write(
        "outbox_dispatch_targets", unknown.slot.target_identity,
        dispatch_owner(unknown.id.value, unknown.claim_token), forged_row.value()->revision));
    CHECK(restore_owner.commit().outcome == CommitOutcome::Committed);

    auto recovery = begin(backend);
    const auto resolved = repository.resolve_unknown_success(
        evidence, ClockTime{2h}, applied, *recovery.transaction());
    CHECK(resolved && resolved.value().state == OutboxEffectState::Succeeded);
    CHECK(recovery.commit().outcome == CommitOutcome::Committed);

    auto verify = begin(backend, TransactionMode::ReadOnly);
    const auto target_state = applied.load(target(), *verify.transaction());
    CHECK(target_state && target_state.value()
          && target_state.value()->confirmed_applied_revision == 1
          && target_state.value()->last_confirmed_effect == std::optional<OutboxEffectId>{effect.id}
          && target_state.value()->physical_identity
          && *target_state.value()->physical_identity == "telegram:message:late");
    CHECK(verify.commit().outcome == CommitOutcome::Committed);

    // A repeated authoritative observation is idempotent with the new row revision.
    evidence.expected_revision = resolved.value().revision;
    evidence.expected_target_revision = target_state.value()->revision;
    auto duplicate = begin(backend);
    const auto duplicate_result = repository.resolve_unknown_success(
        evidence, ClockTime{2h}, applied, *duplicate.transaction());
    CHECK(duplicate_result && duplicate_result.value().state == OutboxEffectState::Succeeded);
    CHECK(duplicate.commit().outcome == CommitOutcome::Committed);

    // A stale token/revision can never resolve a later state.
    evidence.expected_revision = unknown.revision;
    auto stale = begin(backend);
    const auto stale_result = repository.resolve_unknown_success(
        evidence, ClockTime{2h}, applied, *stale.transaction());
    CHECK(!stale_result && stale_result.error().code == ErrorCode::StorageStaleClaim);
    CHECK(stale.transaction()->state() == TransactionState::RolledBack);
}

void test_acknowledgement_is_atomic_and_monotonic()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    AppliedTargetRepository applied;
    const auto newer = make_effect("ack-newer", 3, "newer");
    insert_effect(backend, newer);

    auto claim_work = begin(backend);
    const auto claimed = repository.claim_outbox_effects(
        1, ClockTime{}, 1h, {}, *claim_work.transaction());
    CHECK(claimed && claimed.value().effects.size() == 1);
    const auto claim = claimed.value().effects.front();
    CHECK(claim_work.commit().outcome == CommitOutcome::Committed);
    auto admission_work = begin(backend);
    const auto admitted = repository.mark_dispatch_admitted(
        newer.id, claim.claim_token, claim.revision, ClockTime{},
        *admission_work.transaction());
    CHECK(admitted && admission_work.commit().outcome == CommitOutcome::Committed);

    auto acknowledge_work = begin(backend);
    const auto succeeded = repository.acknowledge_success(
        newer.id, claim.claim_token, admitted.value().revision, ClockTime{},
        std::string{"telegram:message:9"}, applied, *acknowledge_work.transaction());
    CHECK(succeeded && succeeded.value().state == OutboxEffectState::Succeeded);
    CHECK(acknowledge_work.commit().outcome == CommitOutcome::Committed);

    auto target_work = begin(backend, TransactionMode::ReadOnly);
    const auto target_state = applied.load(target(), *target_work.transaction());
    CHECK(target_state && target_state.value()
          && target_state.value()->desired_revision == 3
          && target_state.value()->confirmed_applied_revision == 3
          && target_state.value()->physical_identity
          && *target_state.value()->physical_identity == "telegram:message:9");
    CHECK(target_work.commit().outcome == CommitOutcome::Committed);

    // Duplicate completion is idempotent for the same fenced row.
    auto duplicate_work = begin(backend);
    const auto duplicate = repository.acknowledge_success(
        newer.id, claim.claim_token, succeeded.value().revision, ClockTime{},
        std::nullopt, applied, *duplicate_work.transaction());
    CHECK(duplicate && duplicate.value().state == OutboxEffectState::Succeeded);
    CHECK(duplicate_work.commit().outcome == CommitOutcome::Committed);

    const auto older = make_effect("ack-older", 2, "older");
    insert_effect(backend, older);
    auto old_claim_work = begin(backend);
    const auto old_claim_page = repository.claim_outbox_effects(
        1, ClockTime{}, 1h, {}, *old_claim_work.transaction());
    CHECK(old_claim_page && old_claim_page.value().effects.empty());
    CHECK(old_claim_work.commit().outcome == CommitOutcome::Committed);
    CHECK(read_effect(backend, older.id).state == OutboxEffectState::Failed);

    auto deletion = make_effect("delete-confirmed-target", 4);
    deletion.slot.effect_kind = EffectKind::Delete;
    deletion.id = OutboxEffectId::from_slot(deletion.slot);
    insert_effect(backend, deletion);
    auto delete_claim_work = begin(backend);
    const auto delete_page = repository.claim_outbox_effects(1, ClockTime{}, 1h, {},
                                                            *delete_claim_work.transaction());
    CHECK(delete_page && delete_page.value().effects.size() == 1);
    const auto delete_claim = delete_page.value().effects.front();
    CHECK(delete_claim_work.commit().outcome == CommitOutcome::Committed);
    auto delete_marker_work = begin(backend);
    const auto delete_marker = repository.mark_dispatch_admitted(deletion.id, delete_claim.claim_token,
        delete_claim.revision, ClockTime{}, *delete_marker_work.transaction());
    CHECK(delete_marker && delete_marker_work.commit().outcome == CommitOutcome::Committed);
    auto delete_ack = begin(backend);
    CHECK(repository.acknowledge_success(deletion.id, delete_marker.value().claim_token,
        delete_marker.value().revision, ClockTime{}, std::nullopt, applied, *delete_ack.transaction()));
    CHECK(delete_ack.commit().outcome == CommitOutcome::Committed);
    auto deleted_target = begin(backend, TransactionMode::ReadOnly);
    const auto deleted = applied.load(target(), *deleted_target.transaction());
    CHECK(deleted && deleted.value() && !deleted.value()->physical_identity
          && deleted.value()->confirmed_applied_revision == 4);
}

OutboxEffect claim_one(InMemoryStorageBackend& backend, OutboxRepository& repository,
                       ClockTime now)
{
    auto work = begin(backend);
    const auto page = repository.claim_outbox_effects(1, now, 1h, {}, *work.transaction());
    CHECK(page && page.value().effects.size() == 1);
    CHECK(work.commit().outcome == CommitOutcome::Committed);
    return page.value().effects.front();
}

OutboxEffect admit(InMemoryStorageBackend& backend, OutboxRepository& repository,
                   const OutboxEffect& claim, ClockTime now)
{
    auto work = begin(backend);
    const auto admitted = repository.mark_dispatch_admitted(
        claim.id, claim.claim_token, claim.revision, now, *work.transaction());
    CHECK(admitted && work.commit().outcome == CommitOutcome::Committed);
    return admitted.value();
}

void test_target_ownership_and_late_completion()
{
    // Invariants 5/8: different effect IDs do not bypass target-level exclusion.
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    AppliedTargetRepository applied;
    // Two independent effects for the same revision still contend on the
    // target reservation; only a newer session revision is stale at admission.
    const auto older = make_effect("a-target-old", 1);
    const auto newer = make_effect("b-target-new", 1);
    insert_effect(backend, older);
    insert_effect(backend, newer);
    const auto old_claim = claim_one(backend, repository);
    const auto new_claim = claim_one(backend, repository);
    CHECK(old_claim.id == older.id && new_claim.id == newer.id);

    auto first = begin(backend);
    auto second = begin(backend);
    const auto first_marker = repository.mark_dispatch_admitted(
        older.id, old_claim.claim_token, old_claim.revision, ClockTime{}, *first.transaction());
    const auto second_marker = repository.mark_dispatch_admitted(
        newer.id, new_claim.claim_token, new_claim.revision, ClockTime{}, *second.transaction());
    CHECK(first_marker && second_marker);
    CHECK(first.commit().outcome == CommitOutcome::Committed);
    CHECK(second.commit().outcome == CommitOutcome::RejectedConflict);
    auto blocked = begin(backend);
    CHECK(!repository.mark_dispatch_admitted(newer.id, new_claim.claim_token,
        new_claim.revision, ClockTime{}, *blocked.transaction()));
    CHECK(blocked.transaction()->state() == TransactionState::RolledBack);

    auto recovery = begin(backend);
    const auto recovered = repository.claim_outbox_effects(1, ClockTime{2h}, 1h, {},
                                                           *recovery.transaction());
    CHECK(recovered && recovered.value().effects.size() == 1);
    const auto reclaimed_new = recovered.value().effects.front();
    CHECK(recovery.commit().outcome == CommitOutcome::Committed);
    const auto unknown_old = read_effect(backend, older.id);
    CHECK(unknown_old.state == OutboxEffectState::UnknownOutcome);
    auto still_blocked = begin(backend);
    CHECK(!repository.mark_dispatch_admitted(newer.id, reclaimed_new.claim_token,
        reclaimed_new.revision, ClockTime{2h}, *still_blocked.transaction()));

    auto resolution = begin(backend);
    const auto abandoned = repository.record_failed(
        older.id, unknown_old.claim_token, unknown_old.revision, ClockTime{2h},
        *resolution.transaction());
    CHECK(abandoned && resolution.commit().outcome == CommitOutcome::Committed);
    const auto admitted_new = admit(backend, repository, reclaimed_new, ClockTime{2h});
    auto completion = begin(backend);
    const auto succeeded = repository.acknowledge_success(
        newer.id, admitted_new.claim_token, admitted_new.revision, ClockTime{2h},
        std::string{"message:new"}, applied, *completion.transaction());
    CHECK(succeeded && completion.commit().outcome == CommitOutcome::Committed);
    auto late = begin(backend);
    const auto stale = repository.acknowledge_success(
        older.id, first_marker.value().claim_token, first_marker.value().revision,
        ClockTime{2h}, std::string{"message:old"}, applied, *late.transaction());
    CHECK(!stale && stale.error().code == ErrorCode::StorageStaleClaim);
    auto verify = begin(backend, TransactionMode::ReadOnly);
    const auto state = applied.load(target(), *verify.transaction());
    CHECK(state && state.value() && state.value()->confirmed_applied_revision == 1
          && state.value()->physical_identity == std::optional<std::string>{"message:new"});
}

void test_independent_same_revision_success()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    AppliedTargetRepository applied;
    const auto first = make_effect("always-first", 1, "first");
    const auto second = make_effect("always-second", 1, "second");
    insert_effect(backend, first);
    insert_effect(backend, second);
    const auto first_claim = claim_one(backend, repository);
    const auto second_claim = claim_one(backend, repository);
    const auto first_admitted = admit(backend, repository, first_claim);
    auto first_ack = begin(backend);
    CHECK(repository.acknowledge_success(first.id, first_admitted.claim_token,
                                         first_admitted.revision, ClockTime{},
                                         std::string{"message:first"}, applied,
                                         *first_ack.transaction()));
    CHECK(first_ack.commit().outcome == CommitOutcome::Committed);
    const auto second_admitted = admit(backend, repository, second_claim);
    auto second_ack = begin(backend);
    CHECK(repository.acknowledge_success(second.id, second_admitted.claim_token,
                                         second_admitted.revision, ClockTime{},
                                         std::string{"message:second"}, applied,
                                         *second_ack.transaction()));
    CHECK(second_ack.commit().outcome == CommitOutcome::Committed);
    auto verify = begin(backend, TransactionMode::ReadOnly);
    const auto state = applied.load(target(), *verify.transaction());
    CHECK(state && state.value()
          && state.value()->confirmed_applied_revision == 1
          && state.value()->last_confirmed_effect == std::optional<OutboxEffectId>{second.id}
          && state.value()->physical_identity == std::optional<std::string>{"message:second"});
}

// Storage errors at individual writes must invalidate the borrowed transaction.
class FailingWriteTransaction final : public ITransaction {
public:
    enum class Fault { ReturnBeforeWrite, ThrowAfterWrite };
    FailingWriteTransaction(ITransaction& delegate, unsigned fail_at,
                            Fault fault = Fault::ReturnBeforeWrite)
        : m_delegate(delegate), m_fail_at(fail_at), m_fault(fault) {}
    TransactionMode mode() const noexcept override { return m_delegate.mode(); }
    std::uint64_t outbox_due_epoch() const noexcept override { return m_delegate.outbox_due_epoch(); }
    Result<std::optional<StorageRecord>> read_outbox_candidate(std::string_view key) override
    { return m_delegate.read_outbox_candidate(key); }
    TransactionState state() const noexcept override { return m_delegate.state(); }
    Result<std::optional<StorageRecord>> read(std::string_view ns, std::string_view key) override
    { return m_delegate.read(ns, key); }
    Result<std::vector<StorageScanEntry>> scan(std::string_view ns, std::string_view cursor,
                                              std::size_t limit) override
    { return m_delegate.scan(ns, cursor, limit); }
    Result<StorageScanPage> scan_page(std::string_view ns, std::string_view cursor,
                                      std::size_t limit) override
    { return m_delegate.scan_page(ns, cursor, limit); }
    Result<StorageScanPage> scan_range_page(std::string_view ns, std::string_view cursor,
                                            std::string_view through, std::size_t limit) override
    { return m_delegate.scan_range_page(ns, cursor, through, limit); }
    Result<void> watch(std::string_view ns, std::string_view key, StorageRevision revision) override
    { return m_delegate.watch(ns, key, revision); }
    Result<StorageRevision> create_if_absent(std::string_view ns, std::string_view key,
                                            std::string_view value) override
    {
        return inject([&] { return m_delegate.create_if_absent(ns, key, value); });
    }
    Result<StorageRevision> write(std::string_view ns, std::string_view key,
                                 std::string_view value, StorageRevision revision) override
    {
        return inject([&] { return m_delegate.write(ns, key, value, revision); });
    }
    Result<void> erase(std::string_view ns, std::string_view key, StorageRevision revision) override
    { return m_delegate.erase(ns, key, revision); }
    CommitResult commit() override { return m_delegate.commit(); }
    void rollback() noexcept override { m_delegate.rollback(); }
private:
    template<class Write>
    Result<StorageRevision> inject(Write stage)
    {
        if (++m_writes != m_fail_at) return stage();
        if (m_fault == Fault::ReturnBeforeWrite)
            return Error{ErrorCode::StorageUnavailable, "injected write failure"};
        CHECK(stage());
        throw std::bad_alloc{};
    }

    ITransaction& m_delegate;
    unsigned m_fail_at;
    Fault m_fault;
    unsigned m_writes{};
};

void test_partial_staging_is_fail_closed(const StorageSchema& profile)
{
    for (unsigned fail_at = 1; fail_at <= 3; ++fail_at) {
        InMemoryStorageBackend backend(profile);
        OutboxRepository repository;
        AppliedTargetRepository applied;
        const auto effect = make_effect("partial-ack", 1);
        insert_effect(backend, effect);
        const auto claim = claim_one(backend, repository);
        // First reserve the target, then fail effect staging. No lock may leak.
        auto bad_marker = begin(backend);
        FailingWriteTransaction marker_tx(*bad_marker.transaction(), 2);
        CHECK(!repository.mark_dispatch_admitted(effect.id, claim.claim_token,
            claim.revision, ClockTime{}, marker_tx));
        CHECK(bad_marker.transaction()->state() == TransactionState::RolledBack);
        CHECK(bad_marker.commit().outcome == CommitOutcome::Failed);
        CHECK(read_effect(backend, effect.id).state == OutboxEffectState::ClaimedBeforeDispatch);
        const auto admitted = admit(backend, repository, claim);

        auto work = begin(backend);
        FailingWriteTransaction transaction(*work.transaction(), fail_at);
        CHECK(!repository.acknowledge_success(effect.id, admitted.claim_token,
            admitted.revision, ClockTime{}, std::string{"message:1"}, applied, transaction));
        CHECK(work.transaction()->state() == TransactionState::RolledBack);
        CHECK(work.commit().outcome == CommitOutcome::Failed);
        CHECK(read_effect(backend, effect.id).state == OutboxEffectState::DispatchAdmitted);
        auto verify = begin(backend, TransactionMode::ReadOnly);
        const auto state = applied.load(target(), *verify.transaction());
        CHECK(state && !state.value());
        if (profile.outbox_due.epoch()) {
            const auto index = due_test::hints(*verify.transaction());
            CHECK(index.size() == 1 && index[0].key == due_test::key(admitted));
            CHECK(index[0].record.revision == admitted.revision);
        }
    }
}

void test_exception_after_staging(const StorageSchema& profile)
{
    InMemoryStorageBackend backend(profile);
    OutboxRepository repository;
    AppliedTargetRepository applied;
    const auto effect = make_effect("unwind", 1);
    insert_effect(backend, effect);

    const auto check_unwind = [&](const OutboxEffect& before, unsigned writes, auto stage) {
        for (unsigned point = 1; point <= writes; ++point) {
            auto work = begin(backend);
            FailingWriteTransaction tx(*work.transaction(), point,
                                       FailingWriteTransaction::Fault::ThrowAfterWrite);
            bool propagated = false;
            try {
                stage(tx);
            } catch (const std::bad_alloc&) {
                propagated = true;
            }
            CHECK(propagated);
            CHECK(work.transaction()->state() == TransactionState::RolledBack);
            CHECK(work.commit().outcome == CommitOutcome::Failed);

            auto verify = begin(backend, TransactionMode::ReadOnly);
            const auto stored = repository.load(effect.id, *verify.transaction());
            CHECK(stored && stored.value() && stored.value()->state == before.state
                  && stored.value()->revision == before.revision);
            const auto state = applied.load(target(), *verify.transaction());
            CHECK(state && !state.value());
            const auto owner = verify.transaction()->read("outbox_dispatch_targets", target());
            CHECK(owner);
            if (before.state == OutboxEffectState::DispatchAdmitted) {
                CHECK(owner.value() && owner.value()->value ==
                      dispatch_owner(before.id.value, before.claim_token));
            } else {
                CHECK(!owner.value());
            }
            if (profile.outbox_due.epoch()) {
                const auto index = due_test::hints(*verify.transaction());
                CHECK(index.size() == 1 && index[0].key == due_test::key(before)
                      && index[0].record.revision == before.revision);
            }
        }
    };

    check_unwind(read_effect(backend, effect.id), 1, [&](ITransaction& tx) {
        (void)repository.claim_outbox_effects(1, ClockTime{}, 1h, {}, tx);
    });
    const auto claim = claim_one(backend, repository);
    check_unwind(claim, 2, [&](ITransaction& tx) {
        (void)repository.mark_dispatch_admitted(effect.id, claim.claim_token,
                                               claim.revision, ClockTime{}, tx);
    });
    const auto admitted = admit(backend, repository, claim);
    check_unwind(admitted, 3, [&](ITransaction& tx) {
        (void)repository.acknowledge_success(effect.id, admitted.claim_token, admitted.revision,
                                             ClockTime{}, std::string{"message:1"}, applied, tx);
    });
    check_unwind(admitted, 2, [&](ITransaction& tx) {
        (void)repository.record_retryable_failure(effect.id, admitted.claim_token,
                                                   admitted.revision, ClockTime{}, ClockTime{1h}, tx);
    });
}

InMemoryFailureInjection failure_at(unsigned point)
{
    InMemoryFailureInjection injection;
    injection.fail_before_publish = point == 0;
    injection.fail_write_set_preparation = point == 1;
    injection.unknown_before_publish = point == 2;
    injection.unknown_after_publish = point == 3;
    return injection;
}

void test_commit_failure_matrix_and_dispatch_gate(const StorageSchema& profile)
{
    // Invariants 5/8: no storage result except confirmed Committed admits I/O.
    for (unsigned phase = 0; phase != 3; ++phase) {
        for (unsigned point = 0; point != 4; ++point) {
            InMemoryStorageBackend backend(profile);
            OutboxRepository repository;
            AppliedTargetRepository applied;
            const auto effect = make_effect("commit-matrix", 1);
            insert_effect(backend, effect);
            OutboxEffect previous = read_effect(backend, effect.id);
            if (phase > 0) previous = claim_one(backend, repository);
            if (phase > 1) previous = admit(backend, repository, previous);
            auto work = begin(backend);
            if (point == 1) backend.set_failure_injection(failure_at(point));
            bool staged = false;
            if (phase == 0) {
                const auto page = repository.claim_outbox_effects(1, ClockTime{}, 1h, {},
                                                                  *work.transaction());
                staged = page && page.value().effects.size() == 1;
            } else if (phase == 1) {
                staged = static_cast<bool>(repository.mark_dispatch_admitted(effect.id, previous.claim_token,
                    previous.revision, ClockTime{}, *work.transaction()));
            } else {
                staged = static_cast<bool>(repository.acknowledge_success(effect.id, previous.claim_token,
                    previous.revision, ClockTime{}, std::string{"message:matrix"},
                    applied, *work.transaction()));
            }
            CHECK(staged == (point != 1));
            if (point == 1) CHECK(work.transaction()->state() == TransactionState::RolledBack);
            else backend.set_failure_injection(failure_at(point));
            const auto committed = work.commit();
            CHECK(committed.outcome == (point < 2 ? CommitOutcome::Failed : CommitOutcome::Unknown));
            unsigned fake_transport_calls = 0;
            if (phase == 1 && committed.outcome == CommitOutcome::Committed) ++fake_transport_calls;
            CHECK(fake_transport_calls == 0);
            const auto stored = read_effect(backend, effect.id);
            const auto published_state = phase == 0 ? OutboxEffectState::ClaimedBeforeDispatch
                : phase == 1 ? OutboxEffectState::DispatchAdmitted : OutboxEffectState::Succeeded;
            CHECK(stored.state == (point == 3 ? published_state : previous.state));
            auto verify = begin(backend, TransactionMode::ReadOnly);
            const auto target_state = applied.load(target(), *verify.transaction());
            CHECK(target_state);
            CHECK(target_state.value().has_value() == (phase == 2 && point == 3));
            if (profile.outbox_due.epoch()) {
                const auto index = due_test::hints(*verify.transaction());
                if (phase == 2 && point == 3) CHECK(index.empty());
                else {
                    CHECK(index.size() == 1 && index[0].key == due_test::key(stored));
                    CHECK(index[0].record.revision == stored.revision);
                }
            }
            if (target_state.value()) {
                CHECK(target_state.value()->confirmed_applied_revision == 1
                      && target_state.value()->last_confirmed_effect == std::optional<OutboxEffectId>{effect.id});
            }
            // Even a visible marker after Unknown is not permission to send.
            if (phase == 1 && point == 3) {
                auto recovery = begin(backend);
                const auto page = repository.claim_outbox_effects(1, ClockTime{2h}, 1h, {},
                                                                  *recovery.transaction());
                CHECK(page && page.value().effects.empty());
                CHECK(recovery.commit().outcome == CommitOutcome::Committed);
                CHECK(read_effect(backend, effect.id).state == OutboxEffectState::UnknownOutcome);
            }
        }
    }
    InMemoryStorageBackend backend(profile);
    OutboxRepository repository;
    insert_effect(backend, make_effect("confirmed-gate", 1));
    const auto claim = claim_one(backend, repository);
    auto marker = begin(backend);
    CHECK(repository.mark_dispatch_admitted(claim.id, claim.claim_token, claim.revision,
                                            ClockTime{}, *marker.transaction()));
    unsigned fake_transport_calls = 0;
    if (marker.commit().outcome == CommitOutcome::Committed) ++fake_transport_calls;
    CHECK(fake_transport_calls == 1);
    auto lost_response = begin(backend);
    const auto admitted = read_effect(backend, claim.id);
    CHECK(repository.record_unknown_outcome(admitted.id, admitted.claim_token, admitted.revision,
                                            ClockTime{}, *lost_response.transaction()));
    CHECK(lost_response.commit().outcome == CommitOutcome::Committed);
    auto rescan = begin(backend);
    const auto page = repository.claim_outbox_effects(1, ClockTime{}, 1h, {}, *rescan.transaction());
    CHECK(page && page.value().effects.empty() && fake_transport_calls == 1);
}

void test_target_revision_watch_and_scope_isolation()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository;
    AppliedTargetRepository applied;
    insert_effect(backend, make_effect("target-watch", 1));
    const auto claim = claim_one(backend, repository);
    auto marker = begin(backend);
    CHECK(repository.mark_dispatch_admitted(claim.id, claim.claim_token, claim.revision,
                                            ClockTime{}, *marker.transaction()));
    auto newer_target = begin(backend);
    CHECK(applied.save(AppliedTargetState{target(), {}, 2, 0, {}, 0}, 0,
                        *newer_target.transaction()));
    CHECK(newer_target.commit().outcome == CommitOutcome::Committed);
    CHECK(marker.commit().outcome == CommitOutcome::RejectedConflict);
    auto stale = begin(backend);
    const auto rejected = repository.mark_dispatch_admitted(claim.id, claim.claim_token,
        claim.revision, ClockTime{}, *stale.transaction());
    CHECK(!rejected && rejected.error().code == ErrorCode::StorageStaleClaim);

    InMemoryStorageBackend late_backend;
    insert_effect(late_backend, make_effect("late-desired-revision", 1));
    const auto late_claim = claim_one(late_backend, repository);
    const auto late_marker = admit(late_backend, repository, late_claim);
    auto advance = begin(late_backend);
    CHECK(applied.save(AppliedTargetState{target(), {}, 2, 0, {}, 0}, 0, *advance.transaction()));
    CHECK(advance.commit().outcome == CommitOutcome::Committed);
    auto late_ack = begin(late_backend);
    const auto obsolete_ack = repository.acknowledge_success(late_marker.id, late_marker.claim_token,
        late_marker.revision, ClockTime{}, std::string{"message:old"}, applied, *late_ack.transaction());
    CHECK(!obsolete_ack && obsolete_ack.error().code == ErrorCode::StorageStaleClaim);
    CHECK(late_ack.transaction()->state() == TransactionState::RolledBack);
    CHECK(read_effect(late_backend, late_marker.id).state == OutboxEffectState::DispatchAdmitted);

    InMemoryStorageBackend separate;
    const ConversationKey owners[] = {
        ConversationKey{BotId{7}, ChatId{42}, Chat{}},
        ConversationKey{BotId{8}, ChatId{42}, Chat{}},
        ConversationKey{BotId{7}, ChatId{43}, Chat{}}};
    for (const auto& owner : owners) {
        auto effect = make_effect("same-logical-slot", 1, "payload", owner);
        insert_effect(separate, effect);
    }
    auto claims = begin(separate);
    const auto page = repository.claim_outbox_effects(3, ClockTime{}, 1h, {}, *claims.transaction());
    CHECK(page && page.value().effects.size() == 3);
    CHECK(claims.commit().outcome == CommitOutcome::Committed);
    for (const auto& item : page.value().effects) {
        const auto admitted = admit(separate, repository, item);
        CHECK(admitted.state == OutboxEffectState::DispatchAdmitted);
    }
}

void test_retry_budget_overflow_and_legacy_codec()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository(1, 2, 1);
    const auto effect = make_effect("budget", 1);
    insert_effect(backend, effect);
    const auto claim = claim_one(backend, repository);
    auto failure = begin(backend);
    const auto exhausted = repository.record_retryable_failure(effect.id, claim.claim_token,
        claim.revision, ClockTime{}, ClockTime{}, *failure.transaction());
    CHECK(exhausted && exhausted.value().state == OutboxEffectState::Failed);
    CHECK(failure.commit().outcome == CommitOutcome::Committed);

    auto overflow = make_effect("token-overflow", 1);
    overflow.claim_token = ClaimToken{std::numeric_limits<std::uint64_t>::max()};
    const auto encoded = encode_outbox_effect(overflow);
    CHECK(encoded);
    auto raw = begin(backend);
    CHECK(raw.transaction()->create_if_absent("outbox_effects", overflow.id.value, encoded.value()));
    CHECK(raw.commit().outcome == CommitOutcome::Committed);
    auto overflow_claim = begin(backend);
    const auto rejected = repository.claim_outbox_effects(1, ClockTime{}, 1h, {},
                                                          *overflow_claim.transaction());
    CHECK(!rejected && rejected.error().code == ErrorCode::StorageRevisionExhausted);
    CHECK(overflow_claim.transaction()->state() == TransactionState::RolledBack);

    InMemoryStorageBackend count_backend;
    auto count = make_effect("attempt-overflow", 1);
    count.attempt_count = std::numeric_limits<std::uint32_t>::max();
    count.state = OutboxEffectState::RetryableFailure;
    count.claim_token = ClaimToken{1};
    const auto count_bytes = encode_outbox_effect(count);
    CHECK(count_bytes);
    auto count_raw = begin(count_backend);
    CHECK(count_raw.transaction()->create_if_absent("outbox_effects", count.id.value, count_bytes.value()));
    CHECK(count_raw.commit().outcome == CommitOutcome::Committed);
    auto count_scan = begin(count_backend);
    const auto count_page = repository.claim_outbox_effects(1, ClockTime{}, 1h, {}, *count_scan.transaction());
    CHECK(count_page && count_page.value().effects.empty());
    CHECK(count_scan.commit().outcome == CommitOutcome::Committed);
    CHECK(read_effect(count_backend, count.id).attempt_count == std::numeric_limits<std::uint32_t>::max());
    CHECK(read_effect(count_backend, count.id).state == OutboxEffectState::Failed);

    const auto current = encode_outbox_effect(effect);
    CHECK(current && current.value().substr(0, 3) == "OE2");
    auto legacy = current.value();
    legacy.replace(0, 3, "OE1");
    legacy.pop_back();
    const auto decoded = decode_outbox_effect(legacy);
    CHECK(decoded && decoded.value().id == effect.id && !decoded.value().superseded_by);
    auto malformed = current.value();
    malformed.back() = '\x02';
    CHECK(!decode_outbox_effect(malformed));

    auto invalid = begin(backend);
    CHECK(!repository.claim_outbox_effects(0, ClockTime{}, 1h, {}, *invalid.transaction()));
    CHECK(invalid.transaction()->state() == TransactionState::RolledBack);
}

void test_retry_failure_and_supersession(const StorageSchema& profile)
{
    InMemoryStorageBackend backend(profile);
    OutboxRepository repository;
    AppliedTargetRepository applied;
    const auto old_effect = make_effect("supersede-old", 1, "old");
    const auto new_effect = make_effect("supersede-new", 2, "new");
    insert_effect(backend, old_effect);
    insert_effect(backend, new_effect);

    auto claim_work = begin(backend);
    const auto page = repository.claim_outbox_effects(
        2, ClockTime{}, 1h, {}, *claim_work.transaction());
    CHECK(page && page.value().effects.size() == 2);
    OutboxEffect old_claim;
    OutboxEffect new_claim;
    for (const auto& item : page.value().effects) {
        if (item.id == old_effect.id) old_claim = item;
        if (item.id == new_effect.id) new_claim = item;
    }
    CHECK(old_claim.id == old_effect.id && new_claim.id == new_effect.id);
    CHECK(claim_work.commit().outcome == CommitOutcome::Committed);

    auto supersede_work = begin(backend);
    const auto superseded = repository.supersede_effect(
        old_effect.id, old_claim.claim_token, old_claim.revision, ClockTime{},
        new_effect.id, *supersede_work.transaction());
    CHECK(superseded && superseded.value().state == OutboxEffectState::Superseded
          && superseded.value().superseded_by
          && *superseded.value().superseded_by == new_effect.id);
    CHECK(supersede_work.commit().outcome == CommitOutcome::Committed);
    if (profile.outbox_due.epoch()) {
        auto read = begin(backend, TransactionMode::ReadOnly);
        const auto remaining = due_test::hints(*read.transaction());
        CHECK(remaining.size() == 1 && remaining[0].key == due_test::key(new_claim));
    }

    const auto admitted_new = admit(backend, repository, new_claim);
    auto failed_work = begin(backend);
    const auto failed = repository.record_failed(
        new_effect.id, admitted_new.claim_token, admitted_new.revision, ClockTime{},
        *failed_work.transaction());
    CHECK(failed && failed.value().state == OutboxEffectState::Failed);
    CHECK(failed_work.commit().outcome == CommitOutcome::Committed);

    const auto old_state = read_effect(backend, old_effect.id);
    const auto new_state = read_effect(backend, new_effect.id);
    CHECK(old_state.state == OutboxEffectState::Superseded
          && new_state.state == OutboxEffectState::Failed);

    // A terminally superseded old callback cannot overwrite a newer confirmed
    // effect, even when the newer effect has already advanced applied state.
    insert_effect(backend, make_effect("supersede-confirmed", 3, "confirmed"));
    const auto confirmed_claim = claim_one(backend, repository, ClockTime{1h});
    const auto confirmed_admitted = admit(backend, repository, confirmed_claim, ClockTime{1h});
    auto confirmed_work = begin(backend);
    CHECK(repository.acknowledge_success(
        confirmed_admitted.id, confirmed_admitted.claim_token, confirmed_admitted.revision,
        ClockTime{1h}, std::string{"message:confirmed"}, applied,
        *confirmed_work.transaction()));
    CHECK(confirmed_work.commit().outcome == CommitOutcome::Committed);
    auto late_work = begin(backend);
    const auto late = repository.acknowledge_success(
        old_effect.id, old_claim.claim_token, old_claim.revision, ClockTime{2h},
        std::string{"message:old"}, applied, *late_work.transaction());
    CHECK(!late && late.error().code == ErrorCode::StorageStaleClaim);
    CHECK(late_work.transaction()->state() == TransactionState::RolledBack);

    const auto retry_effect = make_effect("definite-admission-rejection", 3);
    insert_effect(backend, retry_effect);
    const auto retry_claim = claim_one(backend, repository);
    const auto retry_admitted = admit(backend, repository, retry_claim);
    auto rejection = begin(backend);
    const auto retryable = repository.record_retryable_failure(
        retry_admitted.id, retry_admitted.claim_token, retry_admitted.revision,
        ClockTime{}, ClockTime{1h}, *rejection.transaction());
    CHECK(retryable && retryable.value().state == OutboxEffectState::RetryableFailure);
    CHECK(rejection.commit().outcome == CommitOutcome::Committed);
    const auto re_claim = claim_one(backend, repository, ClockTime{1h});
    CHECK(admit(backend, repository, re_claim, ClockTime{1h}).state == OutboxEffectState::DispatchAdmitted);
}

void test_bounded_scan_and_pending_shutdown_recovery()
{
    InMemoryStorageBackend backend;
    OutboxRepository repository(1, 1);
    insert_effect(backend, make_effect("bounded-a", 1, "a"));
    insert_effect(backend, make_effect("bounded-b", 1, "b"));

    auto first = begin(backend);
    const auto first_page = repository.claim_outbox_effects(
        1, ClockTime{}, 1h, {}, *first.transaction());
    CHECK(first_page && first_page.value().effects.size() == 1
          && first_page.value().examined == 1 && first_page.value().continuation);
    const auto continuation = *first_page.value().continuation;
    CHECK(first.commit().outcome == CommitOutcome::Committed);

    auto second = begin(backend);
    const auto second_page = repository.claim_outbox_effects(
        1, ClockTime{}, 1h, continuation, *second.transaction());
    CHECK(second_page && second_page.value().effects.size() == 1);
    CHECK(second.commit().outcome == CommitOutcome::Committed);

    // A pending effect remains recoverable when a worker stops before claiming it.
    const auto pending = make_effect("shutdown-pending", 1, "pending");
    insert_effect(backend, pending);
    CHECK(read_effect(backend, pending.id).state == OutboxEffectState::Pending);
}

} // namespace

int main()
{
    test_competing_claims_and_lease_fencing();
    test_dispatch_boundary_and_unknown_recovery();
    test_unknown_success_resolution();
    test_acknowledgement_is_atomic_and_monotonic();
    test_retry_failure_and_supersession(imtg::StorageSchema{1, {}});
    test_bounded_scan_and_pending_shutdown_recovery();
    test_target_ownership_and_late_completion();
    test_independent_same_revision_success();
    test_partial_staging_is_fail_closed(imtg::StorageSchema{1, {}});
    test_exception_after_staging(imtg::StorageSchema{1, {}});
    test_commit_failure_matrix_and_dispatch_gate(imtg::StorageSchema{1, {}});
    test_target_revision_watch_and_scope_isolation();
    test_retry_budget_overflow_and_legacy_codec();
    const auto indexed = due_test::schema();
    test_retry_failure_and_supersession(indexed);
    test_partial_staging_is_fail_closed(indexed);
    test_exception_after_staging(indexed);
    test_commit_failure_matrix_and_dispatch_gate(indexed);
    return 0;
}
