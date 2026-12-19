// Port of bot/src/query/guest_view.rs: the inline selection screens a guest
// walks through (backends, sort order, test items) before a task starts.
#pragma once

#include <optional>
#include <string>
#include <utility>

#include "koipy/bot/keyboard.hpp"
#include "koipy/bot/selector.hpp"
#include "koipy/bot/task_types.hpp"
#include "koipy/config/model.hpp"

namespace koipy::localization {
class LanguagePack;
}

namespace koipy::bot {

struct GuestView {
    std::string text;
    std::optional<Keyboard> buttons;
    bool operator==(const GuestView&) const = default;
};

// command/impls/guest.rs next_guest_stage.
GuestStage next_guest_stage(const TaskRequest& request);

std::pair<GuestStage, GuestView> guest_initial_view(const TaskRequest& request, SelectionCache& selection,
                                                    const config::KoiConfig& config,
                                                    const localization::LanguagePack& lang);
GuestView guest_stage_view(GuestStage stage, const TaskRequest& request, SelectionCache& selection,
                           const config::KoiConfig& config, const localization::LanguagePack& lang);

}  // namespace koipy::bot
