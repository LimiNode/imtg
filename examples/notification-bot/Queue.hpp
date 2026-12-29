#ifndef IMTG_NOTIFICATION_QUEUE_HPP
#define IMTG_NOTIFICATION_QUEUE_HPP

#include "bot.hpp"

#include <imtg/storage.hpp>
#include <imtg/storage/delivery.hpp>

#include <string_view>

namespace notification {

struct Event {
    std::string id;
    imtg::UserId recipient;
    std::uint64_t due{};
    std::string text;
};

struct Notice {
    Event event;
    imtg::OutboxEffectState state = imtg::OutboxEffectState::Pending;
    std::uint32_t attempts{};
    std::uint64_t next{};
    std::int64_t message{};
    imtg::StorageRevision revision{};
};

std::uint64_t number(std::string_view text);
const char* name(imtg::OutboxEffectState state);

// A single owner, one page per turn, no session or UI intent.
class Queue {
public:
    Queue(const example::Settings& config, imtg::IStorageBackend& db, const imtg::IClock& clock)
        : m_config(config), m_db(db), m_clock(clock) {}

    bool enqueue(const Event& event);
    Notice inspect(std::string_view id) const;
    std::optional<Notice> claim();
    void admit(Notice& claimed);
    std::optional<imtg::OutboxEffectState> turn(example::net::TelegramBotApi& api);

private:
    std::uint64_t now() const;
    void validate(const Event& event) const;

    const example::Settings& m_config;
    imtg::IStorageBackend& m_db;
    const imtg::IClock& m_clock;
    std::string m_cursor;
};

} // namespace notification

#endif
