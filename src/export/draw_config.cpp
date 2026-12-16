// Port of utils/src/export/config.rs.
#include "koipy/export/draw.hpp"
#include "koipy/localization/pack.hpp"
#include "koipy/version.hpp"

namespace koipy::exporter {

DrawConfig::DrawConfig() : app_version(koipy::VERSION) {}

std::string DrawConfig::clock_emoji() const { return clock_emoji_override ? *clock_emoji_override : clock_emoji_now(); }

std::string DrawConfig::tz_name() const { return tz_override ? *tz_override : local_tz_name(); }

DrawConfig& DrawConfig::set_image_cfg(config::ImageCfg cfg) {
    xline_c = cfg.color ? cfg.color->xline.value : std::string();
    yline_c = cfg.color ? cfg.color->yline.value : std::string();
    image = std::move(cfg);
    return *this;
}

bool DrawConfig::is_unsafe_backend() const {
    if (!slavereq.slaves.empty()) {
        for (const auto& s : slavereq.slaves)
            if (s.is_unsafe()) return true;
        return false;
    }
    // Skip transport warnings for incomplete backend settings.
    if (slavereq.slave && slavereq.slave_ready) return slavereq.slave->is_unsafe();
    return false;
}

ExportLang ExportLang::from_pack(const localization::LanguagePack& pack) {
    ExportLang lang;
#define KOIPY_X(name, def)                                                    \
    if (const std::string* packed = pack.get("Export-" #name)) \
        lang.name = *packed;
    KOIPY_EXPORT_LANG_FIELDS(KOIPY_X)
#undef KOIPY_X
    return lang;
}

}  // namespace koipy::exporter
