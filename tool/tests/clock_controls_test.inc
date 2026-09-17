#include "ble_fake_sdk.h"
#include "app_shell.h"
AppShell app_shell;
bool weather_rain_visible;
int renders,entered;
enum button_event_t {BUTTON_EVENT_SHORT,BUTTON_EVENT_DOUBLE,BUTTON_EVENT_LONG};
uint32_t now_ms(){return fake::now;}
void request_clock_wifi_refresh(uint32_t){}
void render_current(){++renders;}
void enter_selected_app(){++entered;app_shell.enter(app_shell.selected().id);}
// PRODUCTION_BUTTON
int main() {
    const AppDescriptor apps[]={{AppId::BMS,"BMS",true},{AppId::SETTINGS,"Settings",true}};
    app_shell.begin(apps,2);
    button_clock_module(BUTTON_EVENT_LONG);
    assert(weather_rain_visible&&entered==0&&!app_shell.launcher_visible());
    button_clock_module(BUTTON_EVENT_LONG);assert(weather_rain_visible&&entered==0);
    button_clock_module(BUTTON_EVENT_DOUBLE);assert(!weather_rain_visible);
    button_clock_module(BUTTON_EVENT_SHORT);assert(app_shell.launcher_visible());
    button_clock_module(BUTTON_EVENT_SHORT);assert(app_shell.selected().id==AppId::SETTINGS);
    button_clock_module(BUTTON_EVENT_LONG);
    assert(entered==1&&app_shell.current()==AppId::SETTINGS&&!weather_rain_visible);
    app_shell.go_home();button_clock_module(BUTTON_EVENT_SHORT);
    button_clock_module(BUTTON_EVENT_DOUBLE);assert(!app_shell.launcher_visible()&&!weather_rain_visible);
    std::puts("Clock controls: hold enters rain, double exits rain, launcher hold opens app passed");
}
