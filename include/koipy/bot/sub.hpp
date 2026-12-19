// Port of bot/src/command/impls/sub.rs: /subinfo and /checkslave(s).
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "koipy/bot/command.hpp"
#include "koipy/bot/job.hpp"
#include "koipy/config/model.hpp"
#include "koipy/types/ipcheck.hpp"

namespace koipy::bot {

// `?output=`, trimmed and lowercased; "image" when missing.
std::string check_output_type(const Value& options);
// MiaoSpeed backends matching the ids and the include/exclude patterns on the
// comment. Throws koipy::Error for a bad pattern.
std::vector<config::ParsedSlave> resolve_ws_slaves(const config::SlaveConfig& config, std::string_view include,
                                                   std::string_view exclude, std::string_view slave_ids);
std::string health_summary(const localization::LanguagePack& lang, const std::vector<types::NetworkMetrics>& metrics);
std::string build_health_text_report(const localization::LanguagePack& lang,
                                     const std::vector<types::NetworkMetrics>& metrics);
// Probes the backends (blocking; run it on a worker thread), records the
// round in the health cache and returns the report as actions: a Reply, a
// SendDocument (json) or a SendImage (falls back to a Reply).
std::vector<Action> run_check_with_progress(const TaskJobEnv& env, const action::CheckSlaves& job,
                                            const std::function<void(std::string)>& progress);
// The /subinfo fetch (blocking): the replies after "subinfo3".
std::vector<std::string> fetch_subinfo_replies(const config::KoiConfig& config, const localization::LanguagePack& lang,
                                               const std::string& url, const std::string& header);

}  // namespace koipy::bot
