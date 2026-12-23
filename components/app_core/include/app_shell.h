#pragma once

#include <cstddef>
#include <cstdint>

enum class AppId : uint8_t {
    CLOCK,
    BMS,
    SETTINGS,
    GALLERY,
    NAS,
    CAMERA,
    BAMBU,
};

struct AppDescriptor {
    AppId id;
    const char* name;
    bool enabled;
};

class AppShell {
public:
    void begin(const AppDescriptor* apps, std::size_t count);
    AppId current() const { return current_; }

    void enter(AppId app);
    void go_home();
    void show_or_select_next(uint32_t now_ms);
    void hide_launcher();
    bool update(uint32_t now_ms);

    bool launcher_visible() const { return launcher_visible_; }
    const AppDescriptor& selected() const;
    const AppDescriptor& enabled_at(uint8_t enabled_index) const;
    uint8_t selected_enabled_index() const;
    uint8_t enabled_count() const;

private:
    static constexpr uint32_t kLauncherTimeoutMs = 4500;
    AppId current_ = AppId::CLOCK;
    uint8_t selected_ = 0;
    bool launcher_visible_ = false;
    uint32_t launcher_deadline_ = 0;
    const AppDescriptor* apps_ = nullptr;
    std::size_t app_count_ = 0;

    void select_next_enabled();
};
