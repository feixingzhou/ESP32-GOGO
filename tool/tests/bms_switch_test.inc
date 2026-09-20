AppSnapshot snapshot;
uint32_t bms_notice_until_ms,ui_status_revision;
uint8_t bms_page;
enum button_event_t {BUTTON_EVENT_SHORT,BUTTON_EVENT_DOUBLE,BUTTON_EVENT_LONG};
int saves=0,renders=0;bool fail_save=false,home=false;
std::string notice;
void go_home(){home=true;}
void render_current(){++renders;app_snapshot_update(snapshot);}
void app_ui_show_message(const char*,const char* message){notice=message;}
esp_err_t app_storage_apply_patch(const Settings& base,const Settings& edit) {
    ++saves;if(fail_save)return ESP_FAIL;
    auto merged=merge_settings(base,edit,app_settings_copy());
    app_settings_request_update(merged,false);return ESP_OK;
}
// PRODUCTION_BUTTON
void apply_pending() {
    Settings value;bool radio=false;
    if(app_settings_take_pending(value,radio)) {
        snapshot.settings=value;
        const auto id=value.bms_selected;
        bms_ble_set_target(value.bms_names[id],value.bms_addresses[id],bms_excluded_mac(value));
    }
    control(nullptr);
    if(connection_handle!=BLE_HS_CONN_HANDLE_NONE && host_generation!=generation) {
        ble_gap_event event={};event.type=BLE_GAP_EVENT_DISCONNECT;
        event.disconnect.conn.conn_handle=connection_handle;
        gap_event(&event,session_context());control(nullptr);
    }
}
void advertise(const ble_addr_t& address) {
    static const uint8_t name[]="JK_BMS";
    ble_gap_event event={};event.type=BLE_GAP_EVENT_DISC;
    event.disc={name,sizeof(name)-1,address};gap_event(&event,session_context());
}
void join_peer() {
    fake::connecting=false;
    ble_gap_event event={};event.type=BLE_GAP_EVENT_CONNECT;event.connect.conn_handle=7;
    gap_event(&event,session_context());write_handle=1;cccd_handle=2;
    ble_gatt_error okay={0};subscription_written(7,&okay,nullptr,session_context());
    device_info_received=true;
}
int main() {
    const ble_addr_t a={{6,5,4,3,2,1}},b={{12,11,10,9,8,7}};
    assert(bms_ble_init("JK_BMS")==ESP_OK);on_sync();app_snapshot_update(snapshot);
    bms_ble_start();control(nullptr);
    const auto initial_generation=generation.load();
    button_bms_module(BUTTON_EVENT_LONG);
    assert(snapshot.settings.bms_selected==0&&saves==0&&generation==initial_generation);
    assert(!notice.empty()&&bms_notice_until_ms==now_ms()+2000);
    advertise(a);join_peer();
    button_bms_module(BUTTON_EVENT_LONG); // No web configuration, BMS 2 empty.
    assert(snapshot.settings.bms_selected==1);
    assert(!std::strcmp(snapshot.settings.bms_addresses[0],"01:02:03:04:05:06"));
    assert(!std::strcmp(snapshot.settings.bms_names[1],"JK_BMS"));
    auto changed_generation=generation.load();apply_pending();
    assert(generation==changed_generation); // Saved update cannot switch back/restart twice.
    advertise(a);assert(!fake::connecting);
    advertise(b);assert(fake::connecting&&!std::memcmp(fake::connected_peer.val,b.val,6));
    join_peer();button_bms_module(BUTTON_EVENT_LONG);apply_pending();
    assert(snapshot.settings.bms_selected==0);
    assert(!std::strcmp(snapshot.settings.bms_addresses[1],"07:08:09:0A:0B:0C"));
    advertise(b);assert(!fake::connecting);advertise(a);assert(fake::connecting);
    join_peer();
    fail_save=true;auto before=generation.load();button_bms_module(BUTTON_EVENT_LONG);
    assert(snapshot.settings.bms_selected==0&&generation==before&&connected);
    assert(notice=="配置保存失败");fail_save=false;
    button_bms_module(BUTTON_EVENT_SHORT);assert(bms_page==1&&!bms_notice_until_ms);
    button_bms_module(BUTTON_EVENT_DOUBLE);assert(home);
    Settings duplicate=snapshot.settings;
    std::strcpy(duplicate.bms_addresses[1],duplicate.bms_addresses[0]);
    assert(prepare_bms_switch(duplicate,a.val)==BmsSwitchResult::SAME_DEVICE);
    cleanup_init_resources();
    std::puts("BMS switch: actual long-press handler, no web setup, same-name distinct peers, pending settings, save failure and original gestures passed");
}
