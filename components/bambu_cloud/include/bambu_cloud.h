#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

enum class BambuConnection : uint8_t { UNCONFIGURED, WIFI, CONNECTING, WAITING, LIVE, OFFLINE, AUTH_ERROR };
enum class BambuAction : uint8_t { SEND_CODE, VERIFY, TOKEN, DEVICES, SELECT, CLEAR };

constexpr size_t BAMBU_TOKEN_MAX = 2048;
constexpr size_t BAMBU_DEVICE_MAX = 6;
constexpr int BAMBU_THUMBNAIL_SIZE = 84;

struct BambuDevice {
    char serial[32] = {};
    char name[64] = {};
    char model[24] = {};
    bool online = false;
};

struct BambuPortalState {
    bool china = true;
    bool signed_in = false;
    bool busy = false;
    bool awaiting_code = false;
    bool sms_code = false;
    const char* message = "";
    char serial[32] = {};
    BambuDevice devices[BAMBU_DEVICE_MAX]{};
    uint8_t device_count = 0;
};

struct BambuState {
    BambuConnection connection = BambuConnection::UNCONFIGURED;
    char printer[64] = {};
    char job[96] = {};
    char job_id[32] = {};
    char cloud_task[32] = {};
    char phase[20] = {};
    char material[4][16]{};
    char external_material[16] = {};
    uint32_t color[4]{};
    int tray_remaining[4]{-1, -1, -1, -1};
    uint32_t external_color = 0;
    uint32_t thumbnail_revision = 0;
    int64_t completion_time = 0;
    int percent = -1;
    int minutes = -1;
    int layer = -1;
    int layers = -1;
    float nozzle = -1;
    float nozzle_target = -1;
    float bed = -1;
    float bed_target = -1;
    int fan = -1;
    int speed_level = -1;
    int wifi_dbm = 0;
    int stage = -1;
    int cloud_plate = 0;
    int active_tray = -1;
    uint32_t print_error = 0;
    uint32_t hms_code = 0;
    int hms_count = 0;
    bool fan_pwm_seen = false;
    bool has_ams = false;
};

esp_err_t bambu_cloud_init();
void bambu_cloud_set_active(bool active);
void bambu_cloud_refresh();
BambuState bambu_cloud_state();
bool bambu_cloud_copy_thumbnail(uint32_t revision, uint16_t* pixels, size_t count);
const char* bambu_cloud_thumbnail_status();
uint32_t bambu_cloud_revision();
bool bambu_cloud_transport_idle();
BambuPortalState bambu_cloud_portal();
esp_err_t bambu_cloud_submit(BambuAction action, bool china, const char* argument);
