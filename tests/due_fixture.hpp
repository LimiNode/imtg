#pragma once

#include <imtg/reconciliation.hpp>
#include "test_support.hpp"

#include <chrono>
#include <string>

namespace due_test {

using namespace imtg;
using namespace std::chrono_literals;

inline StorageSchema schema(std::uint64_t epoch = 7)
{
    StorageSchema value{1, {}};
    const auto selected = OutboxRepository::due_index(epoch);
    CHECK(selected);
    value.outbox_due = selected.value();
    return value;
}

inline UnitOfWork begin(IStorageBackend& backend, TransactionMode mode = TransactionMode::ReadWrite)
{
    auto work = UnitOfWork::begin(backend, mode);
    CHECK(work);
    return std::move(work).value();
}

inline void commit(UnitOfWork& work)
{
    CHECK(work.commit().outcome == CommitOutcome::Committed);
}

inline ConversationKey owner()
{
    return {BotId{37}, ChatId{-12}, Chat{}};
}

inline RenderIntent intent()
{
    const UpdateIdentity update{owner().bot_id, 91};
    return {RenderIntentRepository::make_id(owner(), 1, update), owner(), 1, "due", update};
}

inline void seed_context(IStorageBackend& backend)
{
    SessionRecord session;
    session.conversation = owner();
    session.state = {"start", 1};
    session.screen = {"main", 1};
    auto work = begin(backend);
    const auto encoded = encode_session_record(session);
    CHECK(encoded);
    CHECK(work.transaction()->create_if_absent("sessions", owner().encode(), encoded.value()));
    CHECK(RenderIntentRepository{}.append(intent(), *work.transaction()));
    commit(work);
}

inline OutboxEffect effect(std::string position, ClockTime deadline = {},
                           std::string payload = "data")
{
    const auto target = make_logical_target_identity(owner(), "body");
    CHECK(target);
    ReconciliationInput input{intent().id, target.value(), EffectKind::Edit, position,
                               1, 0, RenderPolicy::OnChange, 1, std::move(payload)};
    input.conversation = owner();
    input.session_revision = 1;
    input.desired_generation = 1;
    input.desired_generation_row_revision = 1;
    input.context = ReconciliationContext{intent().id, owner(), 1, 1, 1, 1, target.value(),
        EffectKind::Edit, position, 0, 0, RenderPolicy::OnChange, ClaimToken{1}, 1};
    const auto plan = ReconciliationPlanner{}.build(input);
    CHECK(plan && !plan.value().no_op);
    auto result = plan.value().effect;
    result.next_eligible_at = deadline;
    return result;
}

inline StorageBytes bytes(const OutboxEffect& value)
{
    auto encoded = encode_outbox_effect(value);
    CHECK(encoded);
    return std::move(encoded).value();
}

inline StorageBytes key(const OutboxEffect& value)
{
    auto result = schema().outbox_due.project(value.id.value, bytes(value));
    CHECK(result && result.value());
    return *result.value();
}

inline StorageRevision create(ITransaction& tx, const OutboxEffect& value)
{
    const auto row = tx.create_if_absent("outbox_effects", value.id.value, bytes(value));
    CHECK(row);
    return row.value();
}

inline StorageRevision change(ITransaction& tx, const OutboxEffect& value, StorageRevision previous)
{
    const auto row = tx.write("outbox_effects", value.id.value, bytes(value), previous);
    CHECK(row);
    return row.value();
}

inline std::vector<StorageScanEntry> hints(ITransaction& tx)
{
    auto result = tx.scan("outbox_due", {}, 4096);
    CHECK(result);
    return std::move(result).value();
}

} // namespace due_test
