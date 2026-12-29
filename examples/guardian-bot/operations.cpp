#include "operations.hpp"

#include <charconv>
#include <filesystem>
#include <ostream>

namespace guardian {
namespace {

namespace mod = imtg::moderation;
using Arguments = std::vector<std::string_view>;

bool number(std::string_view text, std::uint64_t& value)
{
    if (text.empty()) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

const char* status(mod::ChallengeStatus kind)
{
    using mod::ChallengeStatus;
    switch (kind) {
    case ChallengeStatus::UnknownOutcome: return "unknown";
    case ChallengeStatus::ReviewRequired: return "review";
    case ChallengeStatus::ReleasePlanned: return "restore-pending";
    case ChallengeStatus::UnbanPlanned: return "unban-pending";
    default: return "invalid";
    }
}

bool inspect(const Arguments& args, mod::VerificationRepository& repository, std::ostream& out)
{
    const auto scope = repository.scope();
    out << "bot=" << scope.bot.value << " chat=" << scope.chat.value << '\n';
    if (args[0] == "journal") {
        std::uint64_t cursor{};
        if (!number(args[3], cursor)) return false;
        const auto page = repository.journal(cursor, 64);
        if (!page) return false;
        for (const auto& event : page.value()) {
            const auto& id = event.challenge_id;
            if (id.size() > 25 || id.find_first_not_of("0123456789abcdef!#") != std::string::npos) return false;
            out << "seq=" << event.sequence << " time=" << event.time
                << " event=" << static_cast<unsigned>(event.event)
                << " actor=" << event.actor.value << " evidence=" << event.evidence
                << " user=" << event.user.value << " id=" << id
                << " operation=" << (event.operation ? operation(*event.operation) : "-") << '\n';
        }
    } else {
        const auto counters = repository.counters();
        const auto entries = repository.recovery();
        if (!counters || !entries) return false;
        const auto& c = counters.value();
        out << "unprotected=" << c.unprotected << " at_capacity=" << c.at_capacity
            << " rate_limited=" << c.rate_limited << " manual_reviews=" << c.manual_reviews
            << " answers_dropped=" << c.answers_dropped << " cleanups_dropped=" << c.cleanups_dropped << '\n';
        for (const auto& item : entries.value()) {
            const auto& r = item.challenge;
            out << "user=" << r.user.value << " id=" << r.id << " rev=" << r.revision
                << " work=" << item.work_revision << " token=" << item.token.value
                << " operation=" << operation(item.operation) << " status=" << status(r.status)
                << " last=" << (r.last_confirmed ? operation(*r.last_confirmed) : "-")
                << " source=" << r.source_update_id << " obsolete=" << r.obsolete
                << " restriction_until=" << r.restriction_until << " removal_until=" << r.removal_until
                << " removal_verified=" << r.removal_verified << '\n';
        }
    }
    return out.good();
}

bool resolve(const Arguments& args, mod::VerificationRepository& repository,
             const Lookup& lookup, std::int64_t now)
{
    // Filesystem/OS access is the authority. Match the deployment's operator
    // identity as an additional guard against accidental misattribution.
    const auto* allowed = lookup("GUARDIAN_OPERATOR_ID");
    const auto actor = numeric_user(args[3]);
    std::uint64_t reference{};
    if (!allowed || args[3] != allowed || !actor || !number(args[4], reference) || !reference) return false;
    mod::RecoveryAction action;
    if (args[11] == "obsolete") action = mod::RecoveryAction::VerifiedObsolete;
    else if (args[11] == "restriction") action = mod::RecoveryAction::VerifiedRestriction;
    else if (args[11] == "removal") action = mod::RecoveryAction::VerifiedRemoval;
    else return false;
    const auto entries = repository.recovery();
    if (!entries) return false;
    for (const auto& entry : entries.value()) {
        const auto& r = entry.challenge;
        if (args[5] != std::to_string(r.user.value) || args[6] != r.id
            || args[7] != std::to_string(r.revision) || args[8] != std::to_string(entry.work_revision)
            || args[9] != std::to_string(entry.token.value) || args[10] != operation(entry.operation)) continue;
        return static_cast<bool>(mod::NewcomerVerificationService::resolve(
            repository, entry, action, *actor, reference, now));
    }
    return false;
}

} // namespace

bool check_trial_store(imtg::IStorageBackend& backend, const Configuration& config, bool fresh)
{
    const auto& scope = config.initial.scope;
    const auto expected = std::to_string(scope.bot.value) + ":" + std::to_string(scope.chat.value)
        + ":" + std::to_string(static_cast<unsigned>(config.trial));
    auto work = imtg::UnitOfWork::begin(backend, fresh ? imtg::TransactionMode::ReadWrite
                                                       : imtg::TransactionMode::ReadOnly);
    if (!work) return false;
    auto& tx = *work.value().transaction();
    constexpr auto marker = "guardian-trial:1";
    if (fresh) {
        return tx.create_if_absent("event_journal", marker, expected)
            && work.value().commit().outcome == imtg::CommitOutcome::Committed;
    }
    const auto row = tx.read("event_journal", marker);
    return row && row.value() && row.value()->value == expected;
}

imtg::MdbxStorageConfig database_config(const std::string& path, std::optional<std::uint64_t> maximum)
{
    imtg::MdbxStorageConfig config;
    config.path = path;
    config.schema = {1, {{"event_journal", 1}, {"outbox", 1}}};
    if (maximum) config.geometry.emplace().size_upper = *maximum;
    return config;
}

bool offline(const Arguments& args, const Lookup& lookup, std::int64_t now, std::ostream& output)
{
    if (args.empty()) return false;
    const bool edit = args[0] == "resolve" && args.size() == 12;
    if (!edit && !(args[0] == "list" && args.size() == 3)
        && !(args[0] == "journal" && args.size() == 4)) return false;
    const auto* location = lookup("GUARDIAN_DATABASE");
    if (!location || !*location) return false;
    const std::string path(location);
    const auto* chat = lookup("GUARDIAN_CHAT_ID");
    const auto bot = numeric_user(args[1]);
    if (!chat || !bot || args[2] != chat || args[2].empty() || args[2].front() != '-') return false;
    const auto group = numeric_user(args[2].substr(1));
    if (!group || !std::filesystem::is_regular_file(path) || !std::filesystem::file_size(path)) return false;
    const mod::Scope scope{{bot->value}, {-static_cast<std::int64_t>(group->value)}};

    auto config = database_config(path);
    config.read_only = true;
    // Confirm an existing Guardian scope before even opening a writable environment.
    for (;;) {
        auto database = imtg::MdbxStorageBackend::open(config);
        if (!database || !database.value()->validate_schema(config.schema)) return false;
        mod::VerificationRepository repository(*database.value(), scope);
        const auto policy = repository.policy();
        if (!policy || !policy.value()) return false;
        if (!edit || !config.read_only) {
            const bool ok = edit ? resolve(args, repository, lookup, now) : inspect(args, repository, output);
            return database.value()->close() && ok;
        }
        if (!database.value()->close()) return false;
        config.read_only = false;
    }
}

} // namespace guardian
