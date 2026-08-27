#include "app_shell.h"

namespace {
constexpr AppDescriptor kApps[] = {
    {AppId::BMS, "仪表", true},
    {AppId::SETTINGS, "设置", true},
    {AppId::GALLERY, "相册", true},
    {AppId::NAS, "NAS", true},
    {AppId::CAMERA, "相机", true},
};
}

const AppDescriptor* app_descriptors(std::size_t& count) {
    count = sizeof(kApps) / sizeof(kApps[0]);
    return kApps;
}

void AppShell::begin() {
    current_ = AppId::CLOCK;
    selected_ = 0;
    launcher_visible_ = false;
    launcher_deadline_ = 0;
    if (!kApps[selected_].enabled) select_next_enabled();
}

void AppShell::enter(AppId app) {
    current_ = app;
    hide_launcher();
}

void AppShell::go_home() {
    current_ = AppId::CLOCK;
    hide_launcher();
}

void AppShell::show_or_select_next(uint32_t now_ms) {
    if (launcher_visible_) select_next_enabled();
    else launcher_visible_ = true;
    launcher_deadline_ = now_ms + kLauncherTimeoutMs;
}

void AppShell::hide_launcher() {
    launcher_visible_ = false;
    launcher_deadline_ = 0;
}

bool AppShell::update(uint32_t now_ms) {
    if (!launcher_visible_ || static_cast<int32_t>(now_ms - launcher_deadline_) < 0) {
        return false;
    }
    hide_launcher();
    return true;
}

const AppDescriptor& AppShell::selected() const {
    return kApps[selected_];
}

uint8_t AppShell::selected_enabled_index() const {
    uint8_t result = 0;
    for (uint8_t index = 0; index < selected_; ++index) {
        if (kApps[index].enabled) ++result;
    }
    return result;
}

uint8_t AppShell::enabled_count() const {
    uint8_t result = 0;
    for (const auto& app : kApps) {
        if (app.enabled) ++result;
    }
    return result;
}

void AppShell::select_next_enabled() {
    const uint8_t count = sizeof(kApps) / sizeof(kApps[0]);
    for (uint8_t step = 1; step <= count; ++step) {
        const uint8_t candidate = (selected_ + step) % count;
        if (kApps[candidate].enabled) {
            selected_ = candidate;
            return;
        }
    }
}
