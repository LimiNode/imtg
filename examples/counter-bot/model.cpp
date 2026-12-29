#include "model.hpp"
#include "checked.hpp"

namespace counter {
using example::checked;

imtg::Fsm navigation()
{
    imtg::Fsm fsm;
    const imtg::FsmStateId home{"counter", 1}, menu{"menu", 1};
    for (auto from : {home, menu}) {
        checked(fsm.add_transition(from, {"start", 1}, home));
    }
    for (auto key : {"i", "d", "r"}) {
        checked(fsm.add_transition(home, {key, 1}, home));
    }
    checked(fsm.add_transition(home, {"m", 1}, menu));
    checked(fsm.add_transition(menu, {"l", 1}, menu));
    checked(fsm.add_transition(menu, {"h", 1}, home));
    return fsm;
}

void apply(Model& state, Operation operation)
{
    switch (operation) {
    case Operation::Up: if (state.value < 999999) ++state.value; break;
    case Operation::Down: if (state.value > -999999) --state.value; break;
    case Operation::Reset: state.value = 0; break;
    case Operation::Language: state.russian = !state.russian; break;
    case Operation::Menu:
    case Operation::Home: break;
    }
}

imtg::UiTree render(imtg::ActionRegistry& registry, const imtg::ActionHandle<Control>& action,
                    const imtg::SessionRecord& session, Model state)
{
    imtg::UiBuilder ui(&registry);
    const auto button = [&ui, &action, &session](const char* id, const char* text, Operation op) {
        const imtg::UserId owner{static_cast<std::uint64_t>(session.conversation.chat_id.value)};
        checked(ui.button(id, text, action, Control{owner, session.revision, op}));
    };
    const bool ru = state.russian;
    {
        auto root = checked(ui.begin(session.screen.name));
        if (session.screen.name == "counter") {
            checked(ui.text("value", (ru ? "Счётчик: " : "Counter: ") + std::to_string(state.value)));
            {
                auto row = checked(ui.row("step"));
                button("minus", "−", Operation::Down);
                button("plus", "+", Operation::Up);
            }
            auto row = checked(ui.row("options"));
            button("reset", ru ? "Сброс" : "Reset", Operation::Reset);
            button("menu", ru ? "Меню" : "Menu", Operation::Menu);
        } else {
            example::require(session.screen.name == "menu");
            checked(ui.heading("title", ru ? "Настройки" : "Settings"));
            auto row = checked(ui.row("actions"));
            button("language", ru ? "English" : "Русский", Operation::Language);
            button("back", ru ? "К счётчику" : "Back", Operation::Home);
        }
    }
    return checked(ui.finish());
}

} // namespace counter
