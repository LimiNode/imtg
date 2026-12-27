#include <imtg/actions.hpp>
#include <imtg/core.hpp>
#include <imtg/runtime.hpp>
#include <imtg/reconciliation.hpp>
#include <imtg/storage.hpp>
#include <imtg/sessions.hpp>
#include <imtg/ui.hpp>

static bool check_profile(const imtg::StorageSchema& schema)
{
    imtg::InMemoryStorageBackend backend(schema);
    auto unit = imtg::UnitOfWork::begin(backend, imtg::TransactionMode::ReadWrite);
    if (!unit || unit.value().transaction()->outbox_due_epoch() != schema.outbox_due.epoch()) return false;
    if (schema.outbox_due.epoch()) {
        const auto audit = schema.outbox_due.verify_page(*unit.value().transaction(), 1);
        if (!audit || audit.value().issue != imtg::OutboxIndexIssue::None) return false;
    }
    imtg::OutboxRepository outbox;
    const auto page = outbox.claim_outbox_effects(
        1, imtg::ClockTime{}, std::chrono::seconds(1), {}, *unit.value().transaction());
    return page && page.value().effects.empty()
        && unit.value().commit().outcome == imtg::CommitOutcome::Committed;
}

int main()
{
    const imtg::BotId bot{1};
    imtg::StorageSchema schema{1, {}};
    if (bot.value != 1 || !check_profile(schema)) return 1;
    const auto index = imtg::OutboxRepository::due_index(7);
    if (!index) return 1;
    schema.outbox_due = index.value();
    return check_profile(schema) ? 0 : 1;
}
