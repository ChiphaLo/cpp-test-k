// Port of bot/src/command/impls/langcmd.rs.
#include "koipy/bot/command.hpp"
#include "koipy/bot/languages.hpp"
#include "koipy/bot/state.hpp"

namespace koipy::bot::handlers {

std::vector<Action> lang(const MessageContext&, AppState& state) {
    auto config = state.config();
    std::string current_text = state.language()->text("current_lang", {config->translation.lang});
    Keyboard buttons;
    for (const auto& [code, path] : available_languages(*config, language_base_dir(state)))
        buttons.push_back({InlineButton::localized(code, std::string(api::LANG_SELECT) + code)});
    return {keyboard("请选择语言/Please select a language: \n\n" + current_text, std::move(buttons))};
}

}  // namespace koipy::bot::handlers
