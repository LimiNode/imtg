#ifndef IMTG_COUNTER_MODEL_HPP
#define IMTG_COUNTER_MODEL_HPP

#include "controls.hpp"
#include <imtg/sessions.hpp>
#include <imtg/ui.hpp>

namespace counter {

// The FSM owns navigation. The model owns data, never encoded in a state ID.
struct Model {
    int value{};
    bool russian{};
};

imtg::Fsm navigation();
void apply(Model& state, Operation operation);
imtg::UiTree render(imtg::ActionRegistry& registry, const imtg::ActionHandle<Control>& action,
                    const imtg::SessionRecord& session, Model state);

} // namespace counter

#endif
