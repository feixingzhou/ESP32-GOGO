#pragma once
// Host-only SDK double. No radio or network access.
#include "app_types.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <sys/time.h>
using esp_err_t=int;
constexpr int ESP_OK=0,ESP_FAIL=-1,ESP_ERR_NO_MEM=1,ESP_ERR_INVALID_STATE=2,
    ESP_ERR_INVALID_SIZE=3,ESP_ERR_NOT_FOUND=4;
template<typename... Args> inline void fake_log(Args&&...) {}
#define ESP_LOGI(...) fake_log(__VA_ARGS__)
#define ESP_LOGW(...) fake_log(__VA_ARGS__)
#define ESP_LOGE(...) fake_log(__VA_ARGS__)
#define ESP_LOGD(...) fake_log(__VA_ARGS__)
#define ESP_RETURN_ON_ERROR(expr,...) do {auto rc=(expr);if(rc!=ESP_OK)return rc;}while(0)
constexpr int ESP_LOG_WARN=1,MALLOC_CAP_SPIRAM=1,MALLOC_CAP_8BIT=2;
inline void esp_log_level_set(const char*,int) {}
inline const char* esp_err_to_name(int) {return "fake";}
inline size_t strlcpy(char* out,const char* in,size_t n) {auto len=std::strlen(in);if(n){auto copy=std::min(len,n-1);std::memcpy(out,in,copy);out[copy]=0;}return len;}
using TaskHandle_t=void*;
using TickType_t=uint32_t;
using BaseType_t=int;
constexpr unsigned portMAX_DELAY=~0U;
constexpr int pdTRUE=1,pdPASS=1,portTICK_PERIOD_MS=1;
#define pdMS_TO_TICKS(x) (x)
using StaticSemaphore_t=std::mutex;
using SemaphoreHandle_t=std::mutex*;
inline SemaphoreHandle_t xSemaphoreCreateMutex() {return new std::mutex;}
inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* m) {return m;}
inline int xSemaphoreTake(SemaphoreHandle_t m,unsigned) {m->lock();return pdTRUE;}
inline void xSemaphoreGive(SemaphoreHandle_t m) {m->unlock();}
inline void vSemaphoreDelete(SemaphoreHandle_t m) {delete m;}
struct FakeQueue {size_t capacity,bytes;std::deque<std::vector<uint8_t>> items;unsigned caps=0;};
using QueueHandle_t=FakeQueue*;
namespace fake { inline bool fail_caps_queue=false; }
inline QueueHandle_t xQueueCreate(size_t n,size_t bytes) {return new FakeQueue{n,bytes,{}};}
inline QueueHandle_t xQueueCreateWithCaps(size_t n,size_t bytes,unsigned caps) {
 assert(caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
 if(fake::fail_caps_queue)return nullptr;
 return new FakeQueue{n,bytes,{},caps};
}
inline int xQueueSend(QueueHandle_t q,const void* p,unsigned) {if(q->items.size()==q->capacity)return 0;q->items.emplace_back(static_cast<const uint8_t*>(p),static_cast<const uint8_t*>(p)+q->bytes);return pdTRUE;}
inline int xQueueReceive(QueueHandle_t q,void* p,unsigned) {if(q->items.empty())return 0;std::memcpy(p,q->items.front().data(),q->bytes);q->items.pop_front();return pdTRUE;}
inline void xQueueReset(QueueHandle_t q) {q->items.clear();}
inline void vQueueDelete(QueueHandle_t q) {delete q;}
inline void vQueueDeleteWithCaps(QueueHandle_t q) {assert(q->caps);delete q;}
inline int xTaskCreateWithCaps(void(*)(void*),const char*,unsigned,void*,int,TaskHandle_t* out,unsigned) {if(out)*out=reinterpret_cast<void*>(1);return pdPASS;}
inline int xTaskCreate(void(*)(void*),const char*,unsigned,void*,int,TaskHandle_t* out) {if(out)*out=reinterpret_cast<void*>(1);return pdPASS;}
inline void vTaskDeleteWithCaps(void*) {}
namespace fake {inline uint32_t now=1000;inline int notifications=0,terminations=0,cancels=0,info_requests=0,status_requests=0;inline bool scanning=false,connecting=false;inline uint32_t last_connect_generation=0;}
namespace fake {inline int terminate_result=0,cancel_result=0;inline void(*clock_hook)()=nullptr;}
inline int64_t esp_timer_get_time() {const auto value=static_cast<int64_t>(fake::now)*1000;if(fake::clock_hook){auto hook=fake::clock_hook;fake::clock_hook=nullptr;hook();}return value;}
inline TickType_t xTaskGetTickCount() {return fake::now;}
inline void vTaskDelay(unsigned ms) {fake::now+=ms;}
inline void xTaskNotifyGive(TaskHandle_t) {++fake::notifications;}
inline unsigned ulTaskNotifyTake(int, TickType_t) {return 0;}
struct ble_npl_event {void(*callback)(ble_npl_event*);};
struct ble_npl_callout {};
inline void* nimble_port_get_dflt_eventq() {return nullptr;}
inline void ble_npl_event_init(ble_npl_event* e,void(*fn)(ble_npl_event*),void*) {e->callback=fn;}
inline void ble_npl_eventq_put(void*,ble_npl_event*) {}
inline void ble_npl_callout_init(ble_npl_callout*,void*,void(*)(ble_npl_event*),void*) {}
inline void ble_npl_callout_reset(ble_npl_callout*,unsigned) {}
inline unsigned ble_npl_time_ms_to_ticks32(unsigned n) {return n;}
inline int nimble_port_init() {return 0;}
inline void nimble_port_run() {}
inline void nimble_port_freertos_init(void(*)(void*)) {}
inline void nimble_port_freertos_deinit() {}
struct {void(*reset_cb)(int);void(*sync_cb)();} ble_hs_cfg;
inline void ble_hs_id_infer_auto(int,uint8_t* out) {*out=0;}
constexpr int BLE_HS_CONN_HANDLE_NONE=0xffff,BLE_HS_FOREVER=0,BLE_HS_EALREADY=10,BLE_HS_EDONE=11,BLE_HS_ENOTCONN=12,
    BLE_ERR_REM_USER_CONN_TERM=19,BLE_UUID_TYPE_16=16,BLE_GATT_DSC_CLT_CFG_UUID16=0x2902,
    BLE_GATT_CHR_PROP_WRITE=1,BLE_GATT_CHR_PROP_WRITE_NO_RSP=2,BLE_GATT_CHR_PROP_NOTIFY=4,BLE_UUID_STR_LEN=40;
enum {BLE_GAP_EVENT_DISC,BLE_GAP_EVENT_CONNECT,BLE_GAP_EVENT_DISCONNECT,BLE_GAP_EVENT_NOTIFY_RX};
struct ble_uuid_t {int type;uint16_t value;};
inline uint16_t ble_uuid_u16(const ble_uuid_t* u) {return u->value;}
inline const char* ble_uuid_to_str(const ble_uuid_t*,char*) {return "fake";}
struct ble_gatt_error {int status;};
struct ble_gatt_attr {};
struct ble_gatt_svc {struct {ble_uuid_t u;} uuid;uint16_t start_handle,end_handle;};
struct ble_gatt_chr {struct {ble_uuid_t u;} uuid;uint16_t val_handle;int properties;};
struct ble_gatt_dsc {struct {ble_uuid_t u;} uuid;uint16_t handle;};
struct ble_addr_t {uint8_t val[6];};
namespace fake { inline ble_addr_t connected_peer={{6,5,4,3,2,1}}; }
struct ble_gap_conn_desc {uint16_t conn_handle;ble_addr_t peer_id_addr,peer_ota_addr;};
struct ble_gap_disc_params {int passive,filter_duplicates,itvl,window;};
struct FakeMbuf {std::vector<uint8_t> bytes;};
#define OS_MBUF_PKTLEN(m) ((m)->bytes.size())
inline void os_mbuf_copydata(FakeMbuf* m,int,size_t n,void* out) {std::memcpy(out,m->bytes.data(),n);}
struct ble_gap_event {
 int type;
 struct {const uint8_t* data;uint8_t length_data;ble_addr_t addr;} disc;
 struct {int status;uint16_t conn_handle;} connect;
 struct {ble_gap_conn_desc conn;int reason;} disconnect;
 struct {uint16_t conn_handle;FakeMbuf* om;} notify_rx;
};
struct ble_hs_adv_fields {const uint8_t* name;size_t name_len;};
inline int ble_hs_adv_parse_fields(ble_hs_adv_fields* f,const uint8_t* p,size_t n) {f->name=p;f->name_len=n;return 0;}
inline int ble_gap_disc(uint8_t,int,ble_gap_disc_params*,int(*)(ble_gap_event*,void*),void*) {if(fake::scanning)return BLE_HS_EALREADY;fake::scanning=true;return 0;}
inline int ble_gap_disc_cancel() {fake::scanning=false;return 0;}
inline int ble_gap_conn_active() {return fake::connecting;}
inline int ble_gap_conn_cancel() {++fake::cancels;if(!fake::cancel_result)fake::connecting=false;return fake::cancel_result;}
inline int ble_gap_connect(uint8_t,const ble_addr_t* peer,int,void*,int(*)(ble_gap_event*,void*),void* ctx) {fake::connected_peer=*peer;fake::connecting=true;fake::last_connect_generation=reinterpret_cast<uintptr_t>(ctx);return 0;}
inline int ble_gap_terminate(uint16_t,int) {++fake::terminations;return fake::terminate_result;}
inline int ble_gap_conn_find(uint16_t,ble_gap_conn_desc* d) {d->peer_id_addr=fake::connected_peer;return 0;}
template<class F> int ble_gattc_disc_all_svcs(uint16_t,F,void*) {return 0;}
template<class F> int ble_gattc_disc_all_chrs(uint16_t,uint16_t,uint16_t,F,void*) {return 0;}
template<class F> int ble_gattc_disc_all_dscs(uint16_t,uint16_t,uint16_t,F,void*) {return 0;}
inline int count_request(const void* raw,size_t n) {if(n==20){auto p=static_cast<const uint8_t*>(raw);if(p[4]==0x97)++fake::info_requests;if(p[4]==0x96)++fake::status_requests;}return 0;}
template<class F> int ble_gattc_write_flat(uint16_t,uint16_t,const void* raw,size_t n,F,void*) {return count_request(raw,n);}
inline int ble_gattc_write_no_rsp_flat(uint16_t,uint16_t,const void* raw,size_t n) {return count_request(raw,n);}
