#include "app_shell.h"

void AppShell::begin(const AppDescriptor* apps, std::size_t count) {
    apps_ = apps;
    app_count_ = count;
    current_ = AppId::CLOCK;
    selected_ = 0;
    launcher_visible_ = false;
    launcher_deadline_ = 0;
    if (apps_ && app_count_ && !apps_[selected_].enabled) select_next_enabled();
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
    return apps_[selected_];
}

const AppDescriptor& AppShell::enabled_at(uint8_t enabled_index) const {
    uint8_t current = 0;
    for (std::size_t index = 0; index < app_count_; ++index) {
        if (!apps_[index].enabled) continue;
        if (current == enabled_index) return apps_[index];
        ++current;
    }
    return selected();
}

uint8_t AppShell::selected_enabled_index() const {
    uint8_t result = 0;
    for (uint8_t index = 0; index < selected_; ++index) {
        if (apps_[index].enabled) ++result;
    }
    return result;
}

uint8_t AppShell::enabled_count() const {
    uint8_t result = 0;
    for (std::size_t index = 0; index < app_count_; ++index) {
        if (apps_[index].enabled) ++result;
    }
    return result;
}

void AppShell::select_next_enabled() {
    if (!apps_ || app_count_ == 0) return;
    for (std::size_t step = 1; step <= app_count_; ++step) {
        const std::size_t candidate = (selected_ + step) % app_count_;
        if (apps_[candidate].enabled) {
            selected_ = candidate;
            return;
        }
    }
}
