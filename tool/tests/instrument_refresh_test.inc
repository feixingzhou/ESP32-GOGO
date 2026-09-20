#include "ble_fake_sdk.h"
#include "app_shell.h"
#include "bms_ble.h"
constexpr const char* TAG="test";
AppSnapshot snapshot;
AppShell app_shell;
uint32_t bms_notice_until_ms,last_render_ms,last_publish_ms;
uint32_t last_rendered_bms_revision,last_rendered_gps_revision,last_rendered_weather_revision;
uint32_t last_rendered_nas_revision,last_rendered_status_revision,ui_status_revision;
uint32_t last_render_failure_log_ms,last_bms_health_log_ms;
bool render_succeeds=true;
int attempts=0,publishes=0;
uint32_t now_ms(){return fake::now;}
void publish_snapshot(){++publishes;last_publish_ms=now_ms();}
struct Module {
    bool render(const AppSnapshot&){++attempts;return render_succeeds;}
} module;
Module& current_module(){return module;}
AppPage bms_page_id(){return snapshot.page;}
BmsBleDiagnostics bms_ble_diagnostics(){return {};}
// PRODUCTION_REFRESH
int main() {
    snapshot.page=AppPage::INSTRUMENT;snapshot.settings.gps_update_hz=10;
    snapshot.bms_revision=1;snapshot.gps_revision=1;
    update_bms_module(now_ms());assert(attempts==1&&last_rendered_bms_revision==1);
    for(int i=0;i<100;++i){fake::now+=20;update_bms_module(now_ms());}
    assert(attempts==1&&publishes>1); // Idle data does not force full redraws.
    render_succeeds=false;snapshot.bms_revision=2;
    for(int i=0;i<3;++i){fake::now+=200;update_bms_module(now_ms());}
    assert(attempts==4&&last_rendered_bms_revision==1);
    render_succeeds=true;update_bms_module(now_ms());
    assert(attempts==5&&last_rendered_bms_revision==2); // No new frame needed to retry.
    // Session invalidation must clear the UI even without further BMS samples.
    snapshot.bms={};snapshot.ble_connected=false;++snapshot.bms_revision;++ui_status_revision;
    update_bms_module(now_ms());assert(attempts==6&&last_rendered_status_revision==ui_status_revision);
    ++snapshot.gps_revision;fake::now+=100;update_bms_module(now_ms());assert(attempts==7);
    // On a BMS detail page GPS changes alone do not redraw the static content.
    snapshot.page=AppPage::BMS;++snapshot.gps_revision;
    fake::now+=100;update_bms_module(now_ms());assert(attempts==7);
    std::puts("Instrument refresh: idle suppression, failed-render retry, invalidation and independent GPS updates passed");
}
