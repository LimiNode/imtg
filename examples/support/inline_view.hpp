#ifndef IMTG_EXAMPLES_INLINE_VIEW_HPP
#define IMTG_EXAMPLES_INLINE_VIEW_HPP

#include "checked.hpp"

#include <imtg/telegram.hpp>
#include <imtg/ui.hpp>

#include <string>

namespace example {

// A deliberately small projection for typed, application-built trees only.
// The existing Telegram adapter owns DTO validation and serialization.
struct InlineView {
    std::string text;
    imtg::telegram::data::InlineKeyboardMarkup keyboard;

    // Immutable reconciliation bytes, not a second wire format. Include the
    // observed physical target and row boundaries as well as action tokens.
    std::string canonical(std::int64_t message) const
    {
        std::string bytes = "IV1:" + std::to_string(message) + ":";
        const auto append = [&bytes](const std::string& field) {
            bytes += std::to_string(field.size()) + ":" + field;
        };
        append(text);
        for (const auto& row : keyboard.inline_keyboard) {
            bytes += std::to_string(row.size()) + ":";
            for (const auto& button : row) {
                append(button.text);
                append(button.callback_data);
            }
        }
        return bytes;
    }
};

inline InlineView project(const imtg::UiTree& tree, const imtg::ITokenCodec& tokens)
{
    using imtg::NodeKind;
    const auto& nodes = tree.nodes();
    require(!nodes.empty() && nodes.front().kind == NodeKind::Root);
    InlineView view;
    std::size_t next = 1;
    for (auto index : nodes.front().children) {
        require(index == next++);
        const auto& item = nodes.at(index);
        if (item.kind == NodeKind::Text || item.kind == NodeKind::Heading) {
            require(item.children.empty() && !item.text.empty());
            if (!view.text.empty()) view.text += '\n';
            view.text += item.text;
            continue;
        }
        require(item.kind == NodeKind::Row && !item.children.empty());
        auto& row = view.keyboard.inline_keyboard.emplace_back();
        for (auto child : item.children) {
            require(child == next++);
            const auto& button = nodes.at(child);
            require(button.kind == NodeKind::Button && button.children.empty()
                    && button.button && button.button->validated);
            const auto& binding = *button.button;
            auto token = checked(tokens.encode({{binding.action_id}, binding.payload_version,
                                                 binding.payload, {}}));
            require(!token.empty() && token.size() <= 64);
            row.push_back({button.text, std::move(token)});
        }
    }
    require(next == nodes.size() && !view.text.empty());
    return view;
}

} // namespace example

#endif
