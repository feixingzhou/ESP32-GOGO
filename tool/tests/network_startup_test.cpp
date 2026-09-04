#include "network_fake_sdk.h"
#include "network_under_test.inc"

Settings settings() {
    Settings s;
    s.wifi_profile_count=2; // Exercise scan-based retries as well as STA_START.
    std::strcpy(s.wifi_profiles[0].ssid,"test-network");
    std::strcpy(s.wifi_profiles[1].ssid,"test-backup");
    return s;
}

void reset(bool early=true) {
    fake::drain();
    if(initialized) network_stop();
    fake::early_start=early;
    fake::fail_config=false;
    fake::profile=false;
    fake::mode=WIFI_MODE_NULL;
    fake::connects=0;fake::configs=0;fake::premature=0;fake::scans=0;fake::disconnects=0;
    assert(network_init(settings())==ESP_OK);
    assert(network_apply(settings())==ESP_OK);
    assert(fake::mode==WIFI_MODE_AP && fake::connects==0);
}

int main() {
    reset();
    // STA_START and an already queued retry arrive inside set_mode, before
    // set_config. Both must wait, then coalesce with the explicit connection.
    assert(network_set_sta_active(true,NetworkStaPowerSave::MIN_MODEM)==ESP_OK);
    fake::drain();
    assert(fake::configs==1 && fake::connects==1 && fake::premature==0 && fake::scans==0);
    assert(fake::mode==WIFI_MODE_APSTA);
    assert(network_set_sta_active(true,NetworkStaPowerSave::NONE)==ESP_OK);
    assert(fake::configs==1 && fake::connects==1);

    reset(false);
    assert(network_set_sta_active(true,NetworkStaPowerSave::MIN_MODEM)==ESP_OK);
    event_handler(nullptr,WIFI_EVENT,WIFI_EVENT_STA_START,nullptr); // late event
    reconnect_timer_callback(nullptr);
    assert(fake::connects==1 && fake::scans==0);
    // L2 is connected, but DHCP is still pending: no second association/scan.
    event_handler(nullptr,WIFI_EVENT,WIFI_EVENT_STA_CONNECTED,nullptr);
    event_handler(nullptr,WIFI_EVENT,WIFI_EVENT_STA_START,nullptr);
    reconnect_timer_callback(nullptr);
    assert(fake::connects==1 && fake::scans==0);

    reset();
    fake::fail_config=true;
    assert(network_set_sta_active(true,NetworkStaPowerSave::MIN_MODEM)==ESP_FAIL);
    fake::drain();
    assert(fake::connects==0 && !fake::retry_armed);
    assert(!sta_enabled && !sta_requested && !sta_profile_ready);
    assert(fake::started && fake::mode==WIFI_MODE_AP); // Configuration AP survives.
    reconnect_timer_callback(nullptr);
    assert(fake::connects==0 && fake::scans==0);
    fake::fail_config=false;
    assert(network_set_sta_active(true,NetworkStaPowerSave::MIN_MODEM)==ESP_OK);
    fake::drain();
    assert(fake::connects==1 && fake::premature==0);

    // Updating credentials while already connecting first stops association.
    auto changed=settings();
    std::strcpy(changed.wifi_profiles[0].ssid,"replacement-network");
    assert(network_apply(changed)==ESP_OK);
    assert(fake::disconnects==1 && fake::connects==2 && fake::premature==0);
    assert(network_set_sta_active(false,NetworkStaPowerSave::MIN_MODEM)==ESP_OK);
    event_handler(nullptr,WIFI_EVENT,WIFI_EVENT_STA_START,nullptr);
    reconnect_timer_callback(nullptr);
    assert(fake::mode==WIFI_MODE_AP && fake::connects==2 && fake::scans==0);

    // Starting STA with no AP also configures before the radio starts.
    reset();
    auto standalone=settings();standalone.wifi_ap_enabled=false;
    assert(network_apply(standalone)==ESP_OK);
    assert(!fake::started);
    assert(network_set_sta_active(true,NetworkStaPowerSave::MIN_MODEM)==ESP_OK);
    fake::drain();
    assert(fake::mode==WIFI_MODE_STA && fake::connects==1 && fake::premature==0);
    std::puts("Network startup interleaving checks passed");
}
