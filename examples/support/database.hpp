#ifndef IMTG_EXAMPLES_DATABASE_HPP
#define IMTG_EXAMPLES_DATABASE_HPP

#include "bot.hpp"
#include "checked.hpp"

#include <imtg/storage/mdbx_storage.hpp>

#include <filesystem>
#include <memory>
#include <string_view>

namespace example {

inline imtg::UnitOfWork begin(imtg::IStorageBackend& db,
                             imtg::TransactionMode mode = imtg::TransactionMode::ReadWrite)
{
    return checked(imtg::UnitOfWork::begin(db, mode));
}

inline void commit(imtg::UnitOfWork& work)
{
    // Do not assume failure or success on Unknown. Stop for inspection.
    require(work.commit().outcome == imtg::CommitOutcome::Committed);
}

// One private file per trial. Never adopt an unmarked database. The stable
// application identity includes the trial's original recipient allowlist.
inline std::unique_ptr<imtg::MdbxStorageBackend> open_store(
    const char* path, const Settings& settings, std::string application)
{
    require(path && *path && std::filesystem::u8path(path).is_absolute());
    const bool fresh = !std::filesystem::exists(std::filesystem::u8path(path));
    imtg::MdbxStorageConfig config;
    config.path = path;
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    if (application == "counter:1") {
        config.schema.namespace_versions = {{"sessions", 1}, {"processed_updates", 1},
            {"render_intents", 1}, {"render_intent_claims", 1}, {"render_intent_generations", 1},
            {"outbox_effects", 1}, {"outbox_dispatch_targets", 1}, {"applied_targets", 1},
            {"event_journal", 1}};
    }
    auto db = checked(imtg::MdbxStorageBackend::open(config));
    checked(db->validate_schema(config.schema));
    application += ":" + std::to_string(settings.bot.value);
    for (auto user : settings.users) application += ":" + std::to_string(user.value);
    auto work = begin(*db);
    auto& tx = *work.transaction();
    const auto row = checked(tx.read("event_journal", "example:1"));
    if (!row && fresh) {
        checked(tx.create_if_absent("event_journal", "example:1", application));
    } else {
        require(row && row->value == application);
    }
    commit(work);
    return db;
}

} // namespace example

#endif
