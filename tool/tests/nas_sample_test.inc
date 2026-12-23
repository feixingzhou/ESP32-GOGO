#include "ble_fake_sdk.h"
#include "cJSON.h"
constexpr const char* TAG = "nas";
constexpr size_t kMaxSampleBytes=2048;
enum {WEBSOCKET_EVENT_CONNECTED,WEBSOCKET_EVENT_DISCONNECTED,WEBSOCKET_EVENT_CLOSED,
      WEBSOCKET_EVENT_FINISH,WEBSOCKET_EVENT_DATA};
struct NasEvent {int32_t id;uint32_t generation;int data_len,payload_len,payload_offset;uint8_t op_code;bool fin;char bytes[2048];};
NasState state;
Settings settings;
std::atomic_bool active;
std::atomic_uint32_t settings_generation{1};
StaticSemaphore_t lock;
SemaphoreHandle_t mutex=&lock;
TaskHandle_t task_handle=reinterpret_cast<void*>(1);
QueueHandle_t event_queue;
void worker(void*){}
uint32_t last_sample_ms;
char sample_buffer[2048];size_t sample_received;bool sample_open;
void publish(const NasState& n){state=n;}
NasState nas_monitor_state_copy(){return state;}
// PRODUCTION_FUNCTIONS
void parse(const char* s){parse_sample(s,std::strlen(s));}
int main(){
 Settings initial;
 fake::fail_caps_queue=true;assert(nas_monitor_init(initial)==ESP_ERR_NO_MEM&&!mutex);
 fake::fail_caps_queue=false;assert(nas_monitor_init(initial)==ESP_OK);
 assert(event_queue->caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
 parse(R"({"cpu":20,"mem":30,"disks":[{"online":true},{"online":true},{"online":true}]})");
 assert(state.valid&&state.disk_online[2]);
 parse(R"({"cpu":21,"mem":31,"disks":[{"online":true},{"online":true}]})");
 assert(!state.disk_online[2]);parse(R"({"cpu":22,"mem":32,"disks":[]})");assert(!state.disk_online[0]);
 parse(R"({"type":"heartbeat"})");assert(state.cpu_percent==22);
 parse(R"({"cpu":900,"mem":32})");assert(state.cpu_percent==22);
 parse(R"({"cpu":23,"mem":33,"mem_total_bytes":1e100})");assert(state.memory_total_bytes==0);
 const std::string text=R"({"cpu":24,"mem":34,"disks":[]})";
 NasEvent first={};first.id=WEBSOCKET_EVENT_DATA;first.op_code=1;first.fin=false;
 first.data_len=first.payload_len=10;std::memcpy(first.bytes,text.data(),10);consume_event(first);
 NasEvent ping={};ping.id=WEBSOCKET_EVENT_DATA;ping.op_code=9;consume_event(ping);
 NasEvent rest={};rest.id=WEBSOCKET_EVENT_DATA;rest.op_code=0;rest.fin=true;
 rest.data_len=rest.payload_len=text.size()-10;std::memcpy(rest.bytes,text.data()+10,rest.data_len);consume_event(rest);
 assert(state.cpu_percent==24);
 for (int reason : {WEBSOCKET_EVENT_DISCONNECTED, WEBSOCKET_EVENT_CLOSED, WEBSOCKET_EVENT_FINISH}) {
  NasEvent dropped={}; dropped.id=reason; consume_event(dropped);
  assert(!state.connected && !state.valid && !sample_open);
  NasEvent connected={}; connected.id=WEBSOCKET_EVENT_CONNECTED; consume_event(connected);
  assert(state.connected && !state.valid);
  parse(R"({"cpu":25,"mem":35})"); assert(state.connected && state.valid);
 }
 for(int i=0;i<50;++i)nas_monitor_set_active(false);assert(fake::notifications==0);
 nas_monitor_set_active(true);nas_monitor_set_active(true);assert(fake::notifications==1);
 Settings edit=settings;std::strcpy(edit.nas_url,"wss://example.invalid");
 nas_monitor_set_settings(edit);assert(settings_generation==2);nas_monitor_set_settings(edit);assert(settings_generation==2);
 vQueueDeleteWithCaps(event_queue);vSemaphoreDelete(mutex);
 std::puts("NAS: PSRAM queue/failure cleanup, complete snapshots, fragments/control frames, bounds and change-only notifications passed");
}
