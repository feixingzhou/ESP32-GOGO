"""Compile production code against bounded host doubles (Linux/WSL).

No radio, network, real Flash or credentials are accessed. SDK includes are
substituted; production function bodies are not rewritten. Run from any cwd.
"""
from pathlib import Path
import argparse
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("--ble-only", action="store_true", help="Run protocol, BLE and instrument-related host tests only")
args = parser.parse_args()

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build-16m" / "review-regression"
BUILD.mkdir(parents=True, exist_ok=True)


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def stripped(path):
    return "\n".join(line for line in read(path).splitlines()
                     if not line.startswith(("#include", "#pragma once")))


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def run(name, source, extra=()):
    path = BUILD / (name + ".cpp")
    path.write_text(source, encoding="utf-8")
    includes = [ROOT / "tool/tests", BUILD, ROOT / "components/app_core/include",
                ROOT / "components/bms_protocol/include", ROOT / "components/bms_ble/include",
                ROOT / "components/bms_history/include", ROOT / "managed_components/espressif__cjson/cJSON"]
    output = BUILD / name
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-parameter", "-Wno-unused-variable", "-Wno-unused-function",
                    "-Wno-misleading-indentation", "-fsanitize=address,undefined", "-g", "-pthread",
                    *["-I" + str(p) for p in includes], str(path), *map(str, extra), "-o", str(output)], check=True)
    subprocess.run([str(output)], check=True, timeout=40)


(BUILD / "esp_log.h").write_text("#pragma once\n#define ESP_LOGW(...) ((void)0)\n")
(BUILD / "esp_err.h").write_text("#pragma once\nusing esp_err_t=int;\n")
protocol = ROOT / "components/bms_protocol/jk_protocol.cpp"
run("protocol", r'''
#include "jk_protocol.h"
#include <cassert>
#include <cstdio>
void u16(uint8_t* f,int p,unsigned v){f[p]=v;f[p+1]=v>>8;}
void checksum(uint8_t* f){f[299]=0;for(int i=0;i<299;++i)f[299]+=f[i];}
int main(){
 uint8_t f[300]={0x55,0xaa,0xeb,0x90,2};
 for(int i=0;i<16;++i)u16(f,6+2*i,3300);
 f[54]=0xff;f[55]=0xff;u16(f,118,51400);f[141]=80;u16(f,8,1900);checksum(f);
 BmsData d;assert(jk_parse_frame(f,300,d,JkFrameLayout::LEGACY_24S));
 assert(d.cell_count==16 && d.cell_voltage[1]<1.901f && d.cell_diff_mv>1399);
 u16(f,8,0);checksum(f);assert(jk_parse_frame(f,300,d,JkFrameLayout::LEGACY_24S));
 assert(d.cell_count==16 && d.cell_voltage[1]==0 && d.cell_diff_mv>3299);
 f[299]^=1;assert(!jk_parse_frame(f,300,d));assert(!jk_parse_frame(f,299,d));
 // R05 deliberately remains unchanged: 32-slot expansion is not implemented.
 std::puts("Protocol: low/zero cells retained; physical indices and validation passed");
}
''', [protocol])

run("ble_recovery", '#include "ble_fake_sdk.h"\n#include "jk_protocol.h"\n#include "bms_ble.h"\n' +
    stripped("components/bms_ble/bms_ble.cpp") + read("tool/tests/ble_recovery_test.inc"), [protocol])

run("ble", '#include "ble_fake_sdk.h"\n#include "jk_protocol.h"\n#include "bms_ble.h"\n' +
    stripped("components/bms_ble/bms_ble.cpp") + r'''
int samples=0;
void sink(const BmsData&,const uint8_t address[6],uint64_t,uint64_t monotonic){assert(address[0]==6);assert(monotonic==1234567);++samples;}
void finish_disconnect(){
 if(connection_handle!=BLE_HS_CONN_HANDLE_NONE && host_generation!=generation){
  ble_gap_event disconnected={};disconnected.type=BLE_GAP_EVENT_DISCONNECT;
  disconnected.disconnect.conn.conn_handle=connection_handle;
  gap_event(&disconnected,session_context());control(nullptr);
 }
}
void join(){
 finish_disconnect();
 fake::connecting=false;
 ble_gap_event e={};e.type=BLE_GAP_EVENT_CONNECT;e.connect.conn_handle=7;
 gap_event(&e,session_context());write_handle=1;cccd_handle=2;
 ble_gatt_error okay={0};subscription_written(7,&okay,nullptr,session_context());
 parser_generation=host_generation;reset_receive_state();
 sample_context.address[0]=6;sample_context.timestamp_us=1800000000000000ULL;
 sample_context.monotonic_us=1234567;
}
void checksum(uint8_t* f){f[299]=0;for(int i=0;i<299;++i)f[299]+=f[i];}
int main(){
 fake::fail_caps_queue=true;assert(bms_ble_init("JK_BMS")==ESP_ERR_NO_MEM&&!data_mutex);
 fake::fail_caps_queue=false;
 assert(bms_ble_init("JK_BMS")==ESP_OK);bms_ble_set_sample_sink(sink);on_sync();
 assert(notification_queue->caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
 auto idle_revision=data_revision.load();control(nullptr);control(nullptr);assert(data_revision==idle_revision);
 bms_ble_start();control(nullptr);join();
 for(int i=0;i<4;++i){control(nullptr);fake::now+=3000;}
 assert(fake::info_requests==3 && !bms_ble_connected());control(nullptr);
 assert(fake::terminations>0);
 join();
 control(nullptr);
 uint8_t info[300]={0x55,0xaa,0xeb,0x90,3};info[30]='1';info[31]='4';checksum(info);
 // A delayed info reply must still leave a full first-status timeout window.
 fake::now+=8500;
 consume_notification(info,300);assert(device_info_received);
 control(nullptr);assert(fake::status_requests==1);
 fake::now+=2000;control(nullptr);assert(connected && fake::status_requests==1);
 fake::now+=2000;control(nullptr);assert(connected && fake::status_requests==1);
 uint8_t status[300]={0x55,0xaa,0xeb,0x90,2};status[6]=0xe4;status[7]=0x0c;
 status[70]=1;status[150]=0xe4;status[151]=0x0c;status[173]=80;checksum(status);
 consume_notification(status,150);consume_notification(status+150,150);consume_notification(status,300);
 assert(samples==2);BmsData d;uint32_t rev=0;assert(bms_ble_data_copy(d,&rev) && rev==data_revision);
 // A healthy one-Hz stream needs no repeated 0x96 writes or reconnections.
 const int healthy_terms=fake::terminations,healthy_info=fake::info_requests;
 for(int i=0;i<60;++i){
  fake::now+=1000;consume_notification(status,300);
  consume_notification(info,300); // Duplicate info must not restart streaming.
  bms_ble_start();control(nullptr);
 }
 assert(samples==62 && fake::status_requests==1 && fake::info_requests==healthy_info);
 assert(connected && fake::terminations==healthy_terms);
 fake::now+=12001;control(nullptr);assert(!connected);control(nullptr);
 // Recovery starts the new session once, even when its first status never arrives.
 join();consume_notification(info,300);control(nullptr);assert(fake::status_requests==2);
 for(int i=0;i<47;++i){fake::now+=250;control(nullptr);assert(connected);}
 assert(fake::status_requests==2);
 fake::now+=250;control(nullptr);assert(!connected);control(nullptr);
 bms_ble_set_target("JK_BMS","01:02:03:04:05:06");control(nullptr);
 finish_disconnect();
 assert(target_has_address && target_address[0]==6);
 join();consume_notification(info,300);control(nullptr);assert(fake::status_requests==3);
 bms_ble_stop();control(nullptr);finish_disconnect();
 fake::connecting=true;void* old=session_context();bms_ble_stop();control(nullptr);assert(fake::cancels>0);
 ble_gap_event late={};late.type=BLE_GAP_EVENT_CONNECT;late.connect.conn_handle=8;
 int terms=fake::terminations;gap_event(&late,old);control(nullptr);assert(fake::terminations==terms+1);
 ble_gatt_error okay={0};subscription_written(8,&okay,nullptr,old);assert(!connected);
 consume_notification(status,300);assert(samples==62);
 cleanup_init_resources();
 std::puts("BLE: single stream start, healthy stream, first-frame/stream timeouts, retry, late connection, target switch and per-frame sink passed");
}
''', [protocol])

web = read("components/web/web_server.cpp")
switch_prefix, switch_tests = read("tool/tests/bms_switch_test.inc").split("// PRODUCTION_BUTTON\n")
main_source = read("main/main.cpp")
refresh_prefix, refresh_tests = read("tool/tests/instrument_refresh_test.inc").split("// PRODUCTION_REFRESH\n")
run("instrument_refresh", refresh_prefix + function(main_source, "void render_current() {") +
    function(main_source, "void render_or_publish(uint32_t current_ms, bool refresh_due) {") +
    function(main_source, "void update_bms_module(uint32_t current_ms) {") +
    refresh_tests, [ROOT / "components/app_core/app_shell.cpp"])
clock_prefix, clock_tests = read("tool/tests/clock_controls_test.inc").split("// PRODUCTION_BUTTON\n")
clock_start = main_source.index("void button_clock_module(button_event_t event) {")
clock_button = main_source[clock_start:main_source.index("\n}", clock_start)+2]
run("clock_controls", clock_prefix + clock_button + clock_tests, [ROOT / "components/app_core/app_shell.cpp"])
button_start = main_source.index("void button_bms_module(button_event_t event) {")
button_source = main_source[button_start:main_source.index("\n}", button_start)+2]
run("bms_switch", '#include "ble_fake_sdk.h"\n#include "jk_protocol.h"\n#include "bms_ble.h"\n#include "bms_selection.h"\n#include "settings_patch.h"\n' +
    stripped("components/bms_ble/bms_ble.cpp") + '\nusing portMUX_TYPE=int;\n#define portMUX_INITIALIZER_UNLOCKED 0\n#define portENTER_CRITICAL(x) ((void)0)\n#define portEXIT_CRITICAL(x) ((void)0)\n' +
    stripped("components/app_core/app_state.cpp") + switch_prefix + button_source + switch_tests, [protocol])
if args.ble_only:
    raise SystemExit(0)
run("auth_settings", r'''
#include "ble_fake_sdk.h"
#include "settings_patch.h"
using portMUX_TYPE=int;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)0)
#define portEXIT_CRITICAL(x) ((void)0)
''' + stripped("components/app_core/app_state.cpp") + r'''
struct httpd_req_t{};bool allow=false;int denied=0,sent=0;
constexpr int HTTPD_RESP_USE_STRLEN=-1;const char* kWebIndex="page";
bool authorized(httpd_req_t*){return allow;}
void httpd_resp_set_status(httpd_req_t*,const char*){}
void httpd_resp_set_type(httpd_req_t*,const char*){}
void httpd_resp_set_hdr(httpd_req_t*,const char*,const char*){}
int httpd_resp_sendstr(httpd_req_t*,const char*){++denied;return ESP_OK;}
int httpd_resp_send(httpd_req_t*,const char*,int){++sent;return ESP_OK;}
''' + function(web, "bool require_basic_auth(") + "\n" + function(web, "esp_err_t index_handler(") + r'''
int main(){
 httpd_req_t r;index_handler(&r);assert(denied==1&&sent==0);allow=true;index_handler(&r);assert(sent==1);
 AppSnapshot snap;app_snapshot_update(snap);Settings base=app_settings_copy(),a=base,b=base;
 a.wifi_enabled=false;b.bms_selected=1;
 app_settings_request_update(a,true);
 Settings merged=merge_settings(base,b,app_settings_copy());app_settings_request_update(merged,false);
 app_snapshot_update(snap);assert(app_settings_copy().bms_selected==1&&!app_settings_copy().wifi_enabled);
 Settings pending;bool radio=false;assert(app_settings_take_pending(pending,radio)&&radio);
 app_snapshot_update(snap);assert(app_settings_copy().bms_selected==1);
 std::puts("Auth/settings: denial stops processing; pending edits and radio flag survive stale publication");
}
''')

history_test = read("tool/tests/history_migration_test.inc")
run("history", '#include "history_fake_sdk.h"\n#include "bms_history.h"\n' +
    stripped("components/bms_history/bms_history.cpp") + history_test)
history_16m = '#define CONFIG_ESPTOOLPY_FLASHSIZE_16MB 1\n#include "history_fake_sdk.h"\n#include "bms_history.h"\n' + stripped("components/bms_history/bms_history.cpp")
run("history_16m", history_16m + history_test)
run("history_expand", history_16m + read("tool/tests/history_expand_test.inc"))

nas = read("components/nas_monitor/nas_monitor.cpp")
nas_test = read("tool/tests/nas_sample_test.inc")
prefix, tests = nas_test.split("// PRODUCTION_FUNCTIONS\n")
run("nas", prefix + "\n".join(function(nas, name) for name in (
    "bool configured(", "esp_err_t nas_monitor_init(", "void parse_sample(", "void consume_event(", "void nas_monitor_set_active(", "void nas_monitor_set_settings(")) + tests,
    [ROOT / "managed_components/espressif__cjson/cJSON/cJSON.c"])
