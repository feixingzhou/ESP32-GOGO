#include "nas_monitor.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network.h"
namespace {
SemaphoreHandle_t mutex; TaskHandle_t task_handle; esp_websocket_client_handle_t client;
Settings settings; NasState state; std::atomic_bool active; std::atomic_uint32_t revision;
constexpr const char* TAG = "nas";
constexpr size_t kMaxSampleBytes = 2048;
char sample_buffer[kMaxSampleBytes];
size_t sample_received;
bool sample_open;
bool configured(const Settings& s) { return s.nas_url[0] && s.nas_username[0] && s.nas_password[0]; }
void normalize_uri(const char (&source)[160], char (&destination)[224]) {
  const char* prefix = "wss://";
  const char* remainder = source;
  if (std::strncmp(source, "wss://", 6) == 0 || std::strncmp(source, "ws://", 5) == 0) {
    strlcpy(destination, source, sizeof(destination));
  } else if (std::strncmp(source, "https://", 8) == 0) {
    remainder = source + 8;
    strlcpy(destination, prefix, sizeof(destination));
    strlcat(destination, remainder, sizeof(destination));
  } else if (std::strncmp(source, "http://", 7) == 0) {
    prefix = "ws://";
    remainder = source + 7;
    strlcpy(destination, prefix, sizeof(destination));
    strlcat(destination, remainder, sizeof(destination));
  } else {
    strlcpy(destination, prefix, sizeof(destination));
    strlcat(destination, source, sizeof(destination));
    strlcat(destination, "/api/v1/stream", sizeof(destination));
  }
  if (std::strchr(destination + (std::strncmp(destination, "wss://", 6) == 0 ? 6 : 5), '/') == nullptr) {
    std::strncat(destination, "/api/v1/stream", sizeof(destination) - std::strlen(destination) - 1);
  }
}
void publish(const NasState& s) { xSemaphoreTake(mutex, portMAX_DELAY); state=s; xSemaphoreGive(mutex); revision++; }
void parse_sample(const char* payload, size_t length) {
  NasState next=nas_monitor_state_copy();
  cJSON* root=cJSON_ParseWithLength(payload,length); if (!root) { ESP_LOGW(TAG,"invalid sample JSON (%u bytes)",static_cast<unsigned>(length)); return; }
  auto number=[root](const char* k,float& out){ cJSON* v=cJSON_GetObjectItemCaseSensitive(root,k); if(!cJSON_IsNumber(v))return false; out=v->valuedouble; return true; };
  auto unsigned_number=[root](const char* k,auto& out){ cJSON* v=cJSON_GetObjectItemCaseSensitive(root,k); if(!cJSON_IsNumber(v)||v->valuedouble<0)return false; out=static_cast<std::remove_reference_t<decltype(out)>>(v->valuedouble); return true; };
  number("cpu",next.cpu_percent);
  number("mem",next.memory_percent);
  number("cpu_temp",next.cpu_temperature_c);
  if (!unsigned_number("cpu_mhz", next.cpu_frequency_mhz)) unsigned_number("cpu_freq_mhz", next.cpu_frequency_mhz);
  unsigned_number("mem_total_bytes", next.memory_total_bytes);
  if (!unsigned_number("mem_available_bytes", next.memory_available_bytes)) unsigned_number("mem_free_bytes", next.memory_available_bytes);
  unsigned_number("fan_rpm", next.fan_rpm);
  cJSON* lan=cJSON_GetObjectItemCaseSensitive(root,"lan1");
  cJSON* rx=lan?cJSON_GetObjectItemCaseSensitive(lan,"rx_bps"):nullptr;
  cJSON* tx=lan?cJSON_GetObjectItemCaseSensitive(lan,"tx_bps"):nullptr;
  if(cJSON_IsNumber(rx)) next.lan_rx_bps=rx->valuedouble;
  if(cJSON_IsNumber(tx)) next.lan_tx_bps=tx->valuedouble;
  cJSON* disks=cJSON_GetObjectItemCaseSensitive(root,"disks");
  if(cJSON_IsArray(disks)) for(size_t i=0;i<APP_NAS_DISK_COUNT;++i){cJSON* disk=cJSON_GetArrayItem(disks,i);cJSON* used=disk?cJSON_GetObjectItemCaseSensitive(disk,"used_pct"):nullptr;cJSON* online=disk?cJSON_GetObjectItemCaseSensitive(disk,"online"):nullptr;cJSON* name=disk?cJSON_GetObjectItemCaseSensitive(disk,"name"):nullptr;next.disk_online[i]=cJSON_IsTrue(online);if(cJSON_IsNumber(used))next.disk_used_percent[i]=used->valuedouble;if(disk){auto disk_number=[disk](const char* k,uint64_t& out){cJSON* v=cJSON_GetObjectItemCaseSensitive(disk,k);if(!cJSON_IsNumber(v)||v->valuedouble<0)return false;out=static_cast<uint64_t>(v->valuedouble);return true;};if(!disk_number("total_bytes",next.disk_total_bytes[i]))disk_number("size_bytes",next.disk_total_bytes[i]);if(!disk_number("available_bytes",next.disk_available_bytes[i]))disk_number("free_bytes",next.disk_available_bytes[i]);if(cJSON_IsString(name)&&name->valuestring)strlcpy(next.disk_name[i],name->valuestring,sizeof(next.disk_name[i]));}}
  next.valid=true; cJSON_Delete(root); publish(next);
}
void event(void*, esp_event_base_t, int32_t id, void* raw) {
  NasState next=nas_monitor_state_copy();
  if (id==WEBSOCKET_EVENT_CONNECTED) { sample_received=0; sample_open=false; next.connected=true; publish(next); return; }
  if (id==WEBSOCKET_EVENT_DISCONNECTED) { sample_received=0; sample_open=false; next.connected=false; publish(next); return; }
  if (id!=WEBSOCKET_EVENT_DATA || !raw) return;
  auto* d=static_cast<esp_websocket_event_data_t*>(raw);
  if (!d->data_ptr || d->data_len<=0 || d->payload_len<=0 || d->payload_len>static_cast<int>(kMaxSampleBytes) || d->payload_offset<0) { sample_received=0; sample_open=false; return; }
  // payload_offset resets to zero for a WebSocket continuation frame.  Keep
  // the current message open until its FIN frame arrives; otherwise a 512 B
  // first frame and its small continuation would be parsed as two JSON texts.
  if (!sample_open) { sample_received=0; sample_open=true; }
  if (sample_received+static_cast<size_t>(d->data_len)>kMaxSampleBytes) { ESP_LOGW(TAG,"sample too large"); sample_received=0; sample_open=false; return; }
  std::memcpy(sample_buffer+sample_received,d->data_ptr,d->data_len);
  sample_received+=d->data_len;
  const bool end_of_frame=static_cast<size_t>(d->payload_offset)+d->data_len>=static_cast<size_t>(d->payload_len);
  if (!d->fin || !end_of_frame) return;
  parse_sample(sample_buffer,sample_received);
  sample_received=0; sample_open=false;
}
void drop() { if(client){esp_websocket_client_stop(client);esp_websocket_client_destroy(client);client=nullptr;} }
void worker(void*) { uint32_t last=0; for(;;){Settings s; xSemaphoreTake(mutex,portMAX_DELAY);s=settings;xSemaphoreGive(mutex); bool wanted=active&&configured(s)&&network_sta_connected()&&network_sta_dns_ready(); if(!wanted){drop();NasState n=nas_monitor_state_copy();n.connected=false;n.configured=configured(s);publish(n);ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(1000));continue;} if(!client){char uri[224];normalize_uri(s.nas_url,uri);esp_websocket_client_config_t c={};c.uri=uri;c.username=s.nas_username;c.password=s.nas_password;c.crt_bundle_attach=esp_crt_bundle_attach;c.ping_interval_sec=60;c.network_timeout_ms=12000;c.reconnect_timeout_ms=10000;client=esp_websocket_client_init(&c);if(client){esp_websocket_register_events(client,WEBSOCKET_EVENT_ANY,event,nullptr);esp_websocket_client_start(client);}} uint32_t now=xTaskGetTickCount()*portTICK_PERIOD_MS;if(client&&esp_websocket_client_is_connected(client)&&now-last>=60000){static constexpr char beat[]="{\"type\":\"heartbeat\"}";esp_websocket_client_send_text(client,beat,sizeof(beat)-1,pdMS_TO_TICKS(1000));last=now;}ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(250));} }
}
esp_err_t nas_monitor_init(const Settings& initial){mutex=xSemaphoreCreateMutex();if(!mutex)return ESP_ERR_NO_MEM;settings=initial;state.configured=configured(settings);return xTaskCreateWithCaps(worker,"nas",6144,nullptr,4,&task_handle,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)==pdPASS?ESP_OK:ESP_ERR_NO_MEM;}
void nas_monitor_set_settings(const Settings& s){xSemaphoreTake(mutex,portMAX_DELAY);settings=s;xSemaphoreGive(mutex);if(task_handle)xTaskNotifyGive(task_handle);}
void nas_monitor_set_active(bool value){active=value;if(task_handle)xTaskNotifyGive(task_handle);}
NasState nas_monitor_state_copy(){NasState c;if(!mutex)return c;xSemaphoreTake(mutex,portMAX_DELAY);c=state;xSemaphoreGive(mutex);return c;}
uint32_t nas_monitor_state_revision(){return revision.load();}
