#ifndef IMTG_COUNTER_APPLICATION_HPP
#define IMTG_COUNTER_APPLICATION_HPP

#include "bot.hpp"
#include "model.hpp"

#include <imtg/reconciliation.hpp>

namespace counter {

struct Snapshot {
    Model model;
    imtg::SessionRecord session;
    imtg::AppliedTargetState target;
    std::int64_t message{};
};

class Application {
public:
    Application(const example::Settings& config, const Tokens& tokens, imtg::IClock& clock,
                imtg::IStorageBackend& db, example::net::TelegramBotApi& api);

    imtg::ActionRegistry& actions() { return m_actions; }
    example::UpdateDecision accept(const example::data::Update& update);
    Snapshot snapshot(imtg::UserId owner) const;
    void plan();
    void deliver();
    bool settled() const;

private:
    Snapshot load(imtg::UserId owner, imtg::ITransaction& tx) const;

    const example::Settings& m_config;
    const Tokens& m_tokens;
    imtg::IClock& m_clock;
    imtg::IStorageBackend& m_db;
    example::net::TelegramBotApi& m_api;
    imtg::ActionRegistry m_actions;
    imtg::ActionHandle<Control> m_controls;
    imtg::Fsm m_fsm;
    imtg::RenderIntentClaimRepository m_claims{32, 128};
    imtg::OutboxRepository m_outbox{32, 128};
    imtg::AppliedTargetRepository m_applied;
};

} // namespace counter

#endif
