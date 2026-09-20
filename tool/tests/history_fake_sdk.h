#pragma once
#include "ble_fake_sdk.h"
constexpr int ESP_PARTITION_TYPE_DATA=1,ESP_PARTITION_SUBTYPE_ANY=0,ESP_MAC_WIFI_STA=0,
    NVS_READWRITE=0,ESP_ERR_NVS_NOT_FOUND=10;
using nvs_handle_t=int;
struct esp_partition_t {uint32_t address,size;};
namespace fake {
#if CONFIG_ESPTOOLPY_FLASHSIZE_16MB
inline esp_partition_t partition{0x410000,6*1024*1024};
#else
inline esp_partition_t partition{0x290000,2*1024*1024};
#endif
inline std::vector<uint8_t> flash(16*1024*1024,0xff);
inline std::map<std::string,std::vector<uint8_t>> nvs,committed;
inline int writes=0,fail_write=-1,http_status=204;
inline bool torn_write=false;
inline std::string post_body,write_url;
inline std::string fail_nvs_key;
inline bool fail_psram_alloc=false;
inline int fail_read_offset=-1;
inline std::vector<std::string> posts;
}
inline const esp_partition_t* esp_partition_find_first(int,int,const char*) {return &fake::partition;}
inline int esp_partition_read(const esp_partition_t* p,size_t offset,void* out,size_t n) {
 if(fake::fail_read_offset>=0&&offset==static_cast<size_t>(fake::fail_read_offset))return ESP_FAIL;
 if(offset+n>p->size)return ESP_FAIL;std::memcpy(out,fake::flash.data()+p->address+offset,n);return ESP_OK;
}
inline int esp_flash_read(void*,void* out,uint32_t address,uint32_t n) {
 if(address+n>fake::flash.size())return ESP_FAIL;
 std::memcpy(out,fake::flash.data()+address,n);return ESP_OK;
}
inline int esp_partition_erase_range(const esp_partition_t* p,size_t offset,size_t n) {
 if(offset+n>p->size||offset%4096||n%4096)return ESP_FAIL;
 std::fill(fake::flash.begin()+p->address+offset,fake::flash.begin()+p->address+offset+n,0xff);return ESP_OK;
}
inline int esp_partition_write(const esp_partition_t* p,size_t offset,const void* raw,size_t n) {
 if(offset+n>p->size)return ESP_FAIL;
 offset+=p->address;
 if(fake::writes++==fake::fail_write) {
  if(fake::torn_write) { auto in=static_cast<const uint8_t*>(raw); for(size_t i=0;i<n/2;++i)fake::flash[offset+i]&=in[i]; }
  return ESP_FAIL;
 }
 auto in=static_cast<const uint8_t*>(raw);
 for(size_t i=0;i<n;++i) {if((fake::flash[offset+i]&in[i])!=in[i])return ESP_FAIL;fake::flash[offset+i]&=in[i];}
 return ESP_OK;
}
inline int nvs_open(const char*,int,int* h) {*h=1;return ESP_OK;}
inline int nvs_get_blob(int,const char* key,void* out,size_t* n) {
 auto it=fake::nvs.find(key);if(it==fake::nvs.end())return ESP_ERR_NVS_NOT_FOUND;
 if(*n<it->second.size())return ESP_FAIL;*n=it->second.size();std::memcpy(out,it->second.data(),*n);return ESP_OK;
}
inline int nvs_set_blob(int,const char* key,const void* p,size_t n) {auto b=static_cast<const uint8_t*>(p);fake::nvs[key]={b,b+n};return ESP_OK;}
inline int nvs_get_u32(int h,const char* k,uint32_t* v) {size_t n=4;return nvs_get_blob(h,k,v,&n);}
inline int nvs_get_u8(int h,const char* k,uint8_t* v) {size_t n=1;return nvs_get_blob(h,k,v,&n);}
inline int nvs_set_u32(int h,const char* k,uint32_t v) {if(fake::fail_nvs_key==k)return ESP_FAIL;return nvs_set_blob(h,k,&v,4);}
inline int nvs_set_u8(int h,const char* k,uint8_t v) {return nvs_set_blob(h,k,&v,1);}
inline int nvs_commit(int) {fake::committed=fake::nvs;return ESP_OK;}
inline int esp_read_mac(uint8_t* mac,int) {std::memset(mac,1,6);return ESP_OK;}
inline void* heap_caps_malloc(size_t n,int caps) {return fake::fail_psram_alloc&&(caps&MALLOC_CAP_SPIRAM)?nullptr:std::malloc(n);}
inline void heap_caps_free(void* p) {std::free(p);}
inline bool network_sta_connected() {return true;}
constexpr auto esp_crt_bundle_attach=nullptr;
enum esp_http_client_addr_type_t {HTTP_ADDR_TYPE_UNSPEC};
constexpr int HTTP_METHOD_POST=1;
struct esp_http_client_config_t {const char* url;int timeout_ms;std::nullptr_t crt_bundle_attach;int buffer_size;esp_http_client_addr_type_t addr_type;};
using esp_http_client_handle_t=void*;
inline esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* c) {fake::write_url=c->url;return reinterpret_cast<void*>(1);}
inline void esp_http_client_set_method(void*,int) {}
inline void esp_http_client_set_header(void*,const char*,const char*) {}
inline void esp_http_client_set_post_field(void*,const char* p,int n) {fake::post_body.assign(p,n);}
inline int esp_http_client_perform(void*) {fake::posts.push_back(fake::post_body);return ESP_OK;}
inline int esp_http_client_get_status_code(void*) {return fake::http_status;}
inline void esp_http_client_cleanup(void*) {}
