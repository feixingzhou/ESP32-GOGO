void join_for_recovery() {
    fake::connecting=false;fake::scanning=false;
    ble_gap_event event={};event.type=BLE_GAP_EVENT_CONNECT;event.connect.conn_handle=7;
    gap_event(&event,session_context());write_handle=1;cccd_handle=2;
    ble_gatt_error okay={0};subscription_written(7,&okay,nullptr,session_context());
    device_info_received=true;control(nullptr);
}
void disconnect_for_recovery(void* context) {
    ble_gap_event event={};event.type=BLE_GAP_EVENT_DISCONNECT;
    event.disconnect.conn.conn_handle=7;gap_event(&event,context);
}
int main() {
    assert(bms_ble_init("JK_BMS")==ESP_OK);on_sync();bms_ble_start();control(nullptr);
    join_for_recovery();
    // Simulate parser publication between the watchdog's clock read and its
    // status timestamp read. Fresh data must never look UINT32_MAX ms old.
    last_status_ms=fake::now;
    fake::clock_hook=[](){++fake::now;last_status_ms=fake::now;};
    control(nullptr);assert(connected);
    // A short interval crossing the 32-bit millisecond wrap is also fresh.
    last_status_ms=UINT32_MAX-100;fake::now=50;control(nullptr);assert(connected);
    void* old=session_context();
    fake::now+=12000;control(nullptr);assert(!connected);
    fake::terminate_result=ESP_FAIL;control(nullptr);
    assert(connection_handle==7 && host_generation!=generation && !fake::scanning);
    const auto attempts=fake::terminations;
    fake::now+=1000;fake::terminate_result=0;control(nullptr);
    assert(fake::terminations>attempts && connection_handle==7 && !fake::scanning);
    // Even successful submission must wait for the asynchronous disconnect.
    fake::now+=1000;fake::terminate_result=BLE_HS_EALREADY;control(nullptr);
    assert(connection_handle==7 && !fake::scanning);
    disconnect_for_recovery(old);control(nullptr);
    assert(connection_handle==BLE_HS_CONN_HANDLE_NONE && fake::scanning);
    fake::terminate_result=0;join_for_recovery();assert(connected);
    // A delayed event for a previous generation cannot invalidate a reused handle.
    disconnect_for_recovery(old);assert(connected && connection_handle==7);
    // If the stack already lost the link, ENOTCONN permits recovery without an event.
    bms_ble_stop();fake::terminate_result=BLE_HS_ENOTCONN;control(nullptr);
    assert(connection_handle==BLE_HS_CONN_HANDLE_NONE && host_generation==generation);
    // Failed connection cancellation must still be retried while the app is stopped.
    bms_ble_start();control(nullptr);fake::connecting=true;
    bms_ble_stop();fake::cancel_result=ESP_FAIL;control(nullptr);
    assert(host_generation!=generation && fake::connecting);
    fake::now+=1000;fake::cancel_result=0;control(nullptr);
    assert(host_generation==generation && !fake::connecting && !fake::scanning);
    cleanup_init_resources();
    std::puts("BLE recovery: concurrent timestamp, wraparound, failed/asynchronous disconnect, reused handle and stop cancellation passed");
}
