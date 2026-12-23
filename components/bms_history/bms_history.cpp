#include "bms_history.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>

#include "esp_crt_bundle.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_partition.h"
#include "esp_flash.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network.h"
#include "nvs.h"

namespace {
constexpr const char* TAG = "bms_history";
constexpr const char* kPartitionLabel = "bmslog";
constexpr const char* kNvsNamespace = "bmslog";
#if CONFIG_ESPTOOLPY_FLASHSIZE_16MB
constexpr uint32_t kPartitionBytes = 6 * 1024 * 1024;
constexpr const char* kUploadCursorKey = "uplSeq6";
#else
constexpr uint32_t kPartitionBytes = 2 * 1024 * 1024;
constexpr const char* kUploadCursorKey = "uplSeq2";
#endif
constexpr uint32_t kSectorBytes = 4096;
constexpr uint32_t kSectorMagic = 0x474F4732;  // GOG2: microsecond records
constexpr uint32_t kMixedSectorMagic = 0x474F4733; // GOG3: core + cell-voltage records
constexpr uint8_t kCellRecordFlag = 0x80;
constexpr uint64_t kCellRecordIntervalUs = 3000000ULL;
constexpr uint32_t kLegacySectorMagic = 0x474F4748;
constexpr uint32_t kLegacyPartitionAddress = 0x390000;
constexpr uint32_t kLegacyPartitionBytes = 512 * 1024;
constexpr uint32_t kEarliestValidEpoch = 1704067200;  // 2024-01-01 UTC
// Limit both storage slots and serialized bytes. Voltage groups are larger
// than core points, so uploads stop at a complete point within the byte budget.
constexpr size_t kUploadBatchRecords = 256;
constexpr size_t kUploadBodyBytes = 48 * 1024;
// PSRAM is available on the production board.  If it is temporarily
// unavailable, retain the old, internal-RAM-safe upload size rather than
// turning a recovery upload into an allocation failure.
constexpr size_t kFallbackUploadBatchRecords = 64;
constexpr size_t kFallbackUploadBodyBytes = 16 * 1024;
constexpr uint32_t kConnectRetryDelayMs = 5000;
constexpr uint32_t kUploadProgressLogRecords = 512;
constexpr uint32_t kUploadPersistEveryBatches = 8;
// HTTPS certificate verification and the HTTP client execute on this worker's
// call stack.  Keep headroom beyond the recorder's normal flash-only workload.
constexpr uint32_t kHistoryTaskStackBytes = 12 * 1024;
// Slot 1 is reserved for old records only. New samples always carry a BMS
// identity captured at reception. Legacy records migrate before recording.
constexpr uint8_t kLegacyDeviceSlot = 1;
constexpr uint8_t kFirstBmsDeviceSlot = 2;
constexpr size_t kBmsIdentityCount = 32;

#pragma pack(push, 1)
struct SectorHeader {
    uint32_t magic;
    uint32_t generation;
    uint16_t crc;
    uint8_t reserved[6];
};

struct HistoryRecord {
    uint64_t timestamp;
    uint16_t voltage_centi_v;
    int16_t power_w;
    uint8_t soc;
    int16_t battery_temp_1_deci_c;
    int16_t battery_temp_2_deci_c;
    int16_t mos_temp_deci_c;
    uint16_t cell_diff_mv;
    uint8_t flags;
    uint16_t crc;
};
// A voltage group uses the same 24-byte slots as existing history. The head
// is committed last, so interrupted groups never appear as complete samples.
struct CellRecordHead {
    uint64_t timestamp;
    uint16_t voltage_mv[6];
    uint8_t count;
    uint8_t flags; // kCellRecordFlag | BMS identity slot
    uint16_t crc;
};
struct CellRecordTail {
    uint16_t voltage_mv[10];
    uint8_t first_cell;
    uint8_t flags; // zero: cannot be mistaken for a core or head record
    uint16_t crc;
};
#pragma pack(pop)

static_assert(sizeof(SectorHeader) == 16);
static_assert(sizeof(HistoryRecord) == 24);
static_assert(sizeof(CellRecordHead) == sizeof(HistoryRecord));
static_assert(sizeof(CellRecordTail) == sizeof(HistoryRecord));
static_assert(offsetof(CellRecordHead, flags) == offsetof(HistoryRecord, flags));
static_assert(offsetof(CellRecordTail, flags) == offsetof(HistoryRecord, flags));
constexpr uint32_t kRecordsPerSector =
    (kSectorBytes - sizeof(SectorHeader)) / sizeof(HistoryRecord);
constexpr uint32_t kSectorCount = kPartitionBytes / kSectorBytes;
constexpr uint32_t kRecordCapacity = kRecordsPerSector * kSectorCount;
static_assert(sizeof(SectorHeader) + kRecordsPerSector * sizeof(HistoryRecord) ==
              kSectorBytes);

const esp_partition_t* partition;
nvs_handle_t history_nvs_handle;
QueueHandle_t record_queue;
TaskHandle_t history_worker;
StaticSemaphore_t settings_lock_storage;
SemaphoreHandle_t settings_lock;
Settings upload_settings;
char device_id[24] = "gogo_unknown";

struct BmsIdentity {
    uint8_t slot;
    uint8_t address[6];
};

struct BmsIdentityRegistry {
    uint8_t count;
    BmsIdentity identities[kBmsIdentityCount];
};

BmsIdentityRegistry bms_identities = {};
struct PendingRecord {
    HistoryRecord record;
    uint8_t address[6];
    uint8_t cell_count;
    uint16_t cell_voltage_mv[APP_MAX_CELLS];
    uint64_t received_monotonic_us;
};
uint64_t last_record_timestamp;
// Only the history worker accesses these. Independent cadence for each BMS;
// wall-clock corrections and queue-drain timing cannot change the interval.
uint64_t last_cell_record_us[kFirstBmsDeviceSlot + kBmsIdentityCount] = {};
bool have_cell_record[kFirstBmsDeviceSlot + kBmsIdentityCount] = {};

std::atomic_uint32_t next_sequence;
std::atomic_uint32_t oldest_sequence;
std::atomic_uint32_t upload_cursor;
std::atomic_uint32_t dropped_records;
std::atomic_bool upload_window;
std::atomic_bool upload_failed;
std::atomic_bool uploading;
std::atomic_bool record_busy;
std::atomic_uint32_t inflight_records;
std::atomic_int last_http_status;
std::atomic_uint32_t next_connect_retry_ms;

uint16_t crc16(const void* bytes, size_t length) {
    const auto* data = static_cast<const uint8_t*>(bytes);
    uint16_t crc = 0xFFFF;
    for (size_t index = 0; index < length; ++index) {
        crc ^= static_cast<uint16_t>(data[index]) << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                                 : static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

bool identity_registry_is_valid(const BmsIdentityRegistry& registry) {
    if (registry.count > kBmsIdentityCount) return false;
    for (uint8_t index = 0; index < registry.count; ++index) {
        const BmsIdentity& identity = registry.identities[index];
        if (identity.slot < kFirstBmsDeviceSlot ||
            identity.slot >= kFirstBmsDeviceSlot + kBmsIdentityCount) return false;
        for (uint8_t other = 0; other < index; ++other) {
            if (identity.slot == registry.identities[other].slot) return false;
        }
    }
    return true;
}

void load_bms_identities() {
    BmsIdentityRegistry loaded = {};
    size_t size = sizeof(loaded);
    const esp_err_t result = nvs_get_blob(history_nvs_handle, "bmsIds", &loaded,
                                          &size);
    if (result == ESP_OK && size == sizeof(loaded) &&
        identity_registry_is_valid(loaded)) {
        bms_identities = loaded;
        return;
    }
    if (result != ESP_ERR_NVS_NOT_FOUND && result != ESP_OK)
        ESP_LOGW(TAG, "load BMS identities: %s", esp_err_to_name(result));
    bms_identities = {};
}

bool save_bms_identities() {
    const esp_err_t result = nvs_set_blob(history_nvs_handle, "bmsIds",
                                          &bms_identities,
                                          sizeof(bms_identities));
    if (result != ESP_OK || nvs_commit(history_nvs_handle) != ESP_OK) {
        ESP_LOGW(TAG, "save BMS identities failed");
        return false;
    }
    return true;
}

uint8_t bms_slot_for_peer(const uint8_t address[6]) {
    if (std::all_of(address, address + 6, [](uint8_t b) { return b == 0; })) return 0;
    for (uint8_t index = 0; index < bms_identities.count; ++index) {
        if (std::memcmp(bms_identities.identities[index].address, address,
                        6) == 0)
            return bms_identities.identities[index].slot;
    }
    if (bms_identities.count >= kBmsIdentityCount) {
        ESP_LOGW(TAG, "BMS identity registry full; sample cannot be attributed");
        return 0;
    }
    BmsIdentity& identity = bms_identities.identities[bms_identities.count];
    identity.slot = static_cast<uint8_t>(kFirstBmsDeviceSlot + bms_identities.count);
    std::memcpy(identity.address, address, 6);
    ++bms_identities.count;
    if (!save_bms_identities()) {
        --bms_identities.count;
        return 0;
    }
    ESP_LOGI(TAG, "registered BMS identity slot=%u", identity.slot);
    return identity.slot;
}

const char* influx_device_tag(uint8_t slot, char (&tag)[24]) {
    if (slot >= kFirstBmsDeviceSlot) {
        for (uint8_t index = 0; index < bms_identities.count; ++index) {
            const BmsIdentity& identity = bms_identities.identities[index];
            if (identity.slot != slot) continue;
            std::snprintf(tag, sizeof(tag), "jk_bms_%02x%02x%02x%02x%02x%02x",
                          identity.address[5], identity.address[4],
                          identity.address[3], identity.address[2],
                          identity.address[1], identity.address[0]);
            return tag;
        }
    }
    return slot == kLegacyDeviceSlot ? device_id : nullptr;
}

bool valid_header(const SectorHeader& header, uint32_t sector_index) {
    return (header.magic == kSectorMagic || header.magic == kMixedSectorMagic) &&
           header.generation % kSectorCount == sector_index &&
           header.crc == crc16(&header, offsetof(SectorHeader, crc));
}

bool valid_record(const HistoryRecord& record) {
    return record.timestamp >= static_cast<uint64_t>(kEarliestValidEpoch) * 1000000ULL && record.soc <= 100 &&
           record.flags != 0 && !(record.flags & kCellRecordFlag) &&
           record.crc == crc16(&record, offsetof(HistoryRecord, crc));
}

bool valid_cell_head(const CellRecordHead& record) {
    const uint8_t slot = record.flags & ~kCellRecordFlag;
    return (record.flags & kCellRecordFlag) && slot >= kFirstBmsDeviceSlot &&
           slot < kFirstBmsDeviceSlot + kBmsIdentityCount && record.count &&
           record.count <= APP_MAX_CELLS &&
           record.timestamp >= static_cast<uint64_t>(kEarliestValidEpoch) * 1000000ULL &&
           record.crc == crc16(&record, offsetof(CellRecordHead, crc));
}

uint32_t cell_record_slots(uint8_t count) {
    return 1 + (count > 6 ? (count - 6 + 9) / 10 : 0);
}

bool erased_record(const HistoryRecord& record) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&record);
    return std::all_of(bytes, bytes + sizeof(record),
                       [](uint8_t byte) { return byte == 0xFF; });
}

uint32_t sector_offset(uint32_t sector_index) {
    return sector_index * kSectorBytes;
}

uint32_t record_offset(uint32_t sequence) {
    const uint32_t generation = sequence / kRecordsPerSector;
    const uint32_t index = sequence % kRecordsPerSector;
    return sector_offset(generation % kSectorCount) + sizeof(SectorHeader) +
           index * sizeof(HistoryRecord);
}

esp_err_t save_upload_state() {
    esp_err_t result = nvs_set_u32(history_nvs_handle, kUploadCursorKey, upload_cursor.load());
    if (result == ESP_OK) {
        result = nvs_set_u32(history_nvs_handle, "dropped", dropped_records.load());
    }
    if (result == ESP_OK) result = nvs_commit(history_nvs_handle);
    return result;
}

bool read_record(uint32_t sequence, HistoryRecord& record);

esp_err_t scan_partition() {
    bool found = false;
    uint32_t minimum_generation = UINT32_MAX;
    uint32_t maximum_generation = 0;
    for (uint32_t sector = 0; sector < kSectorCount; ++sector) {
        SectorHeader header = {};
        ESP_RETURN_ON_ERROR(
            esp_partition_read(partition, sector_offset(sector), &header,
                               sizeof(header)),
            TAG, "read sector header");
        if (!valid_header(header, sector)) continue;
        found = true;
        minimum_generation = std::min(minimum_generation, header.generation);
        maximum_generation = std::max(maximum_generation, header.generation);
    }

    if (!found) {
        next_sequence = 0;
        oldest_sequence = 0;
        return ESP_OK;
    }

    uint32_t consumed_count = 0;
    last_record_timestamp = 0;
    for (uint32_t index = 0; index < kRecordsPerSector; ++index) {
        HistoryRecord record = {};
        const uint32_t sequence = maximum_generation * kRecordsPerSector +
                                  index;
        ESP_RETURN_ON_ERROR(
            esp_partition_read(partition, record_offset(sequence), &record,
                               sizeof(record)),
            TAG, "read latest record");
        if (erased_record(record)) continue;
        consumed_count = index + 1;
        CellRecordHead head;
        std::memcpy(&head, &record, sizeof(head));
        if (!valid_record(record) && !valid_cell_head(head) && record.flags != 0) {
            ESP_LOGW(TAG, "skipping interrupted/corrupt record at sequence %" PRIu32,
                     sequence);
        }
        else if (valid_record(record) || valid_cell_head(head))
            last_record_timestamp = std::max(last_record_timestamp, record.timestamp);
    }
    next_sequence = maximum_generation * kRecordsPerSector + consumed_count;
    oldest_sequence = minimum_generation * kRecordsPerSector;
    // A reset may leave the newest sector empty or with only a torn record.
    // Restore the monotonic clock from the preceding valid record in that case.
    for (uint32_t sequence = next_sequence; !last_record_timestamp && sequence > oldest_sequence;) {
        HistoryRecord record = {};
        --sequence;
        if (read_record(sequence, record)) last_record_timestamp = record.timestamp;
    }
    return ESP_OK;
}

void adjust_upload_cursor_for_overwrite(uint32_t new_oldest) {
    uint32_t cursor = upload_cursor.load();
    if (cursor >= new_oldest) return;
    dropped_records.fetch_add(new_oldest - cursor);
    upload_cursor = new_oldest;
    const esp_err_t result = save_upload_state();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "save overwrite cursor: %s", esp_err_to_name(result));
    }
}

esp_err_t prepare_sector(uint32_t generation) {
    const uint32_t sector = generation % kSectorCount;
    ESP_RETURN_ON_ERROR(
        esp_partition_erase_range(partition, sector_offset(sector),
                                  kSectorBytes),
        TAG, "erase history sector");
    SectorHeader header = {};
    header.magic = kMixedSectorMagic;
    header.generation = generation;
    std::memset(header.reserved, 0xFF, sizeof(header.reserved));
    header.crc = crc16(&header, offsetof(SectorHeader, crc));
    ESP_RETURN_ON_ERROR(
        esp_partition_write(partition, sector_offset(sector), &header,
                            sizeof(header)),
        TAG, "write history sector header");

    const uint32_t oldest_generation =
        generation >= kSectorCount - 1 ? generation - (kSectorCount - 1) : 0;
    const uint32_t new_oldest = oldest_generation * kRecordsPerSector;
    oldest_sequence = std::max(oldest_sequence.load(), new_oldest);
    adjust_upload_cursor_for_overwrite(oldest_sequence.load());
    return ESP_OK;
}

esp_err_t prepare_record_space(uint32_t slots) {
    uint32_t sequence = next_sequence.load();
    uint32_t index = sequence % kRecordsPerSector;
    if (index) {
        SectorHeader header = {};
        ESP_RETURN_ON_ERROR(esp_partition_read(partition, sector_offset((sequence / kRecordsPerSector) % kSectorCount),
                                              &header, sizeof(header)), TAG, "read active sector");
        if (!valid_header(header, (sequence / kRecordsPerSector) % kSectorCount) ||
            header.generation != sequence / kRecordsPerSector) return ESP_ERR_INVALID_STATE;
        // Preserve the old sector and its cursor; start mixed records in a new
        // sector. Unused slots are padding, not lost samples.
        if (header.magic == kSectorMagic || index + slots > kRecordsPerSector) {
            sequence += kRecordsPerSector - index;
            next_sequence = sequence;
            index = 0;
        }
    }
    if (index == 0) {
        ESP_RETURN_ON_ERROR(prepare_sector(sequence / kRecordsPerSector), TAG,
                            "prepare history sector");
    }
    return ESP_OK;
}

esp_err_t append_record(HistoryRecord& record) {
    ESP_RETURN_ON_ERROR(prepare_record_space(1), TAG, "prepare core record");
    const uint32_t sequence = next_sequence.load();
    record.timestamp = std::max(record.timestamp, last_record_timestamp + 1);
    record.crc = crc16(&record, offsetof(HistoryRecord, crc));
    const esp_err_t result = esp_partition_write(partition, record_offset(sequence),
                                                &record, sizeof(record));
    // NOR writes can fail after programming some bits. Never reuse this slot.
    next_sequence = sequence + 1;
    last_record_timestamp = record.timestamp;
    ESP_RETURN_ON_ERROR(result, TAG, "append history record");
    return ESP_OK;
}

bool read_slot(uint32_t sequence, void* record, bool require_mixed = false, esp_err_t* read_error = nullptr) {
    const uint32_t generation = sequence / kRecordsPerSector;
    const uint32_t sector = generation % kSectorCount;
    SectorHeader header = {};
    esp_err_t result = esp_partition_read(partition, sector_offset(sector), &header, sizeof(header));
    if (read_error) *read_error = result;
    if (result != ESP_OK || !valid_header(header, sector) || header.generation != generation ||
        (require_mixed && header.magic != kMixedSectorMagic)) {
        return false;
    }
    result = esp_partition_read(partition, record_offset(sequence), record, sizeof(HistoryRecord));
    if (read_error) *read_error = result;
    return result == ESP_OK;
}

bool read_record(uint32_t sequence, HistoryRecord& record) {
    return read_slot(sequence, &record) && valid_record(record);
}

esp_err_t append_cell_record(const PendingRecord& pending) {
    const uint32_t slots = cell_record_slots(pending.cell_count);
    ESP_RETURN_ON_ERROR(prepare_record_space(slots), TAG, "prepare voltage group");
    const uint32_t sequence = next_sequence.load();
    next_sequence = sequence + slots; // Reserve even if a NOR write fails.
    for (uint32_t part = 1; part < slots; ++part) {
        CellRecordTail tail = {};
        tail.first_cell = 6 + (part - 1) * 10;
        const size_t count = std::min<size_t>(10, pending.cell_count - tail.first_cell);
        std::memcpy(tail.voltage_mv, pending.cell_voltage_mv + tail.first_cell, count * sizeof(uint16_t));
        tail.crc = crc16(&tail, offsetof(CellRecordTail, crc));
        ESP_RETURN_ON_ERROR(esp_partition_write(partition, record_offset(sequence + part), &tail, sizeof(tail)),
                            TAG, "append voltage tail");
    }
    CellRecordHead head = {};
    head.timestamp = pending.record.timestamp;
    head.count = pending.cell_count;
    head.flags = pending.record.flags | kCellRecordFlag;
    std::memcpy(head.voltage_mv, pending.cell_voltage_mv, std::min<size_t>(6, head.count) * sizeof(uint16_t));
    head.crc = crc16(&head, offsetof(CellRecordHead, crc));
    return esp_partition_write(partition, record_offset(sequence), &head, sizeof(head));
}

bool read_cell_record(uint32_t sequence, CellRecordHead& head, uint16_t (&voltage_mv)[APP_MAX_CELLS],
                      esp_err_t* read_error = nullptr) {
    if (!read_slot(sequence, &head, true, read_error) || !valid_cell_head(head)) return false;
    const uint32_t slots = cell_record_slots(head.count);
    if (sequence % kRecordsPerSector + slots > kRecordsPerSector || sequence + slots > next_sequence.load()) return false;
    std::copy_n(head.voltage_mv, std::min<size_t>(6, head.count), voltage_mv);
    for (uint32_t part = 1; part < slots; ++part) {
        CellRecordTail tail = {};
        if (!read_slot(sequence + part, &tail, true, read_error) || tail.flags != 0 ||
            tail.first_cell != 6 + (part - 1) * 10 ||
            tail.crc != crc16(&tail, offsetof(CellRecordTail, crc))) return false;
        std::copy_n(tail.voltage_mv, std::min<size_t>(10, head.count - tail.first_cell), voltage_mv + tail.first_cell);
    }
    return true;
}

esp_err_t append_pending_record(PendingRecord& pending) {
    const uint8_t slot = bms_slot_for_peer(pending.address);
    if (!slot) return ESP_ERR_INVALID_STATE;
    pending.record.flags = slot;
    ESP_RETURN_ON_ERROR(append_record(pending.record), TAG, "append core record");
    if (!pending.cell_count || (have_cell_record[slot] &&
        pending.received_monotonic_us - last_cell_record_us[slot] < kCellRecordIntervalUs)) return ESP_OK;
    ESP_RETURN_ON_ERROR(append_cell_record(pending), TAG, "append voltage group");
    last_cell_record_us[slot] = pending.received_monotonic_us;
    have_cell_record[slot] = true;
    return ESP_OK;
}

bool upload_is_configured(const Settings& settings) {
    const bool has_http_scheme = std::strncmp(settings.influx_url, "http://", 7) == 0 ||
                                 std::strncmp(settings.influx_url, "https://", 8) == 0;
    // The web page normalizes a bare host to HTTPS. Keep accepting it here so
    // settings saved by older firmware can still be uploaded.
    const bool is_bare_host = settings.influx_url[0] != '\0' &&
                              std::strstr(settings.influx_url, "://") == nullptr;
    return settings.history_upload_enabled && settings.influx_url[0] &&
           settings.influx_org[0] && settings.influx_bucket[0] &&
           settings.influx_token[0] && (has_http_scheme || is_bare_host);
}

void log_upload_configuration(const Settings& settings) {
    const bool has_http_scheme = std::strncmp(settings.influx_url, "http://", 7) == 0 ||
                                 std::strncmp(settings.influx_url, "https://", 8) == 0;
    const bool is_bare_host = settings.influx_url[0] != '\0' &&
                              std::strstr(settings.influx_url, "://") == nullptr;
    ESP_LOGI(TAG,
             "InfluxDB config: enabled=%d url=%d valid_url=%d auto_http=%d org=%d bucket=%d token=%d",
             settings.history_upload_enabled, settings.influx_url[0] != '\0',
             has_http_scheme || is_bare_host, is_bare_host,
             settings.influx_org[0] != '\0', settings.influx_bucket[0] != '\0',
             settings.influx_token[0] != '\0');
}

Settings copy_upload_settings() {
    Settings copy;
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    copy = upload_settings;
    xSemaphoreGive(settings_lock);
    return copy;
}

bool url_encode(const char* input, char* output, size_t output_size) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    size_t used = 0;
    for (const auto* cursor = reinterpret_cast<const uint8_t*>(input); *cursor;
         ++cursor) {
        const bool safe = (*cursor >= 'a' && *cursor <= 'z') ||
                          (*cursor >= 'A' && *cursor <= 'Z') ||
                          (*cursor >= '0' && *cursor <= '9') ||
                          *cursor == '-' || *cursor == '_' || *cursor == '.' ||
                          *cursor == '~';
        const size_t needed = safe ? 1 : 3;
        if (used + needed + 1 > output_size) return false;
        if (safe) {
            output[used++] = static_cast<char>(*cursor);
        } else {
            output[used++] = '%';
            output[used++] = kHex[*cursor >> 4];
            output[used++] = kHex[*cursor & 0x0F];
        }
    }
    output[used] = '\0';
    return true;
}

bool build_write_url(const Settings& settings, char* output,
                     size_t output_size) {
    char org[3 * sizeof(settings.influx_org)] = {};
    char bucket[3 * sizeof(settings.influx_bucket)] = {};
    if (!url_encode(settings.influx_org, org, sizeof(org)) ||
        !url_encode(settings.influx_bucket, bucket, sizeof(bucket))) {
        return false;
    }
    size_t base_length = std::strlen(settings.influx_url);
    while (base_length && settings.influx_url[base_length - 1] == '/') {
        --base_length;
    }
    const bool has_http_scheme = std::strncmp(settings.influx_url, "http://", 7) == 0 ||
                                 std::strncmp(settings.influx_url, "https://", 8) == 0;
    const int written = std::snprintf(
        output, output_size,
        "%s%.*s/api/v2/write?org=%s&bucket=%s&precision=us",
        has_http_scheme ? "" : "https://", static_cast<int>(base_length),
        settings.influx_url, org, bucket);
    return written > 0 && static_cast<size_t>(written) < output_size;
}

bool upload_batch() {
    const Settings settings = copy_upload_settings();
    if (!upload_is_configured(settings)) return false;

    uint32_t cursor = upload_cursor.load();
    const uint32_t oldest = oldest_sequence.load();
    const uint32_t end = next_sequence.load();
    if (cursor < oldest) {
        dropped_records.fetch_add(oldest - cursor);
        cursor = oldest;
        upload_cursor = cursor;
    }
    if (cursor >= end) return true;

    size_t body_bytes = kUploadBodyBytes;
    size_t batch_records = kUploadBatchRecords;
    auto* body = static_cast<char*>(
        heap_caps_malloc(body_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) {
        body_bytes = kFallbackUploadBodyBytes;
        batch_records = kFallbackUploadBatchRecords;
        body = static_cast<char*>(
            heap_caps_malloc(body_bytes, MALLOC_CAP_8BIT));
    }
    if (!body) return false;

    const uint32_t batch_limit = std::min<uint32_t>(
        end, cursor + static_cast<uint32_t>(batch_records));
    uint32_t batch_end = cursor;
    size_t used = 0;
    uint32_t corrupt = 0;
    while (batch_end < batch_limit) {
        const uint32_t sequence = batch_end;
        HistoryRecord record = {};
        esp_err_t read_error = ESP_OK;
        if (!read_slot(sequence, &record, false, &read_error)) {
            if (read_error != ESP_OK) {
                heap_caps_free(body);
                last_http_status = -1;
                return false; // A transient Flash read error must not acknowledge data.
            }
            ++corrupt;
            ++batch_end;
            continue;
        }
        if (erased_record(record)) { ++batch_end; continue; }
        CellRecordHead cells = {};
        uint16_t cell_voltage_mv[APP_MAX_CELLS] = {};
        const bool core = valid_record(record);
        if (!core && !read_cell_record(sequence, cells, cell_voltage_mv, &read_error)) {
            if (read_error != ESP_OK) {
                heap_caps_free(body);
                last_http_status = -1;
                return false;
            }
            ++corrupt;
            ++batch_end;
            continue;
        }
        const uint32_t slots = core ? 1 : cell_record_slots(cells.count);
        char bms_tag[24] = {};
        const char* identity = influx_device_tag(core ? record.flags : cells.flags & ~kCellRecordFlag, bms_tag);
        if (!identity) {
            heap_caps_free(body);
            last_http_status = -1;
            ESP_LOGE(TAG, "history identity unavailable; keeping pending records");
            return false;
        }
        char line[768];
        int written;
        if (core) {
            written = std::snprintf(
            line, sizeof(line),
            "gogo_bms,device=%s voltage_v=%.2f,power_w=%di,soc_percent=%ui,"
            "battery_temp_1_c=%.1f,battery_temp_2_c=%.1f,mos_temp_c=%.1f,"
            "cell_diff_mv=%ui %" PRIu64 "\n",
            identity,
            record.voltage_centi_v / 100.0f,
            static_cast<int>(record.power_w), static_cast<unsigned>(record.soc),
            record.battery_temp_1_deci_c / 10.0f,
            record.battery_temp_2_deci_c / 10.0f,
            record.mos_temp_deci_c / 10.0f,
            static_cast<unsigned>(record.cell_diff_mv), record.timestamp);
        } else {
            written = std::snprintf(line, sizeof(line), "gogo_bms_cells,device=%s cell_count=%ui", identity, cells.count);
            for (uint8_t cell = 0; cell < cells.count && written > 0 && static_cast<size_t>(written) < sizeof(line); ++cell) {
                // Unknown/non-finite inputs are absent, while a real zero stays zero.
                if (cell_voltage_mv[cell] == UINT16_MAX) continue;
                const int added = std::snprintf(line + written, sizeof(line) - written,
                    ",cell_%02u_v=%.3f", cell + 1, cell_voltage_mv[cell] / 1000.0);
                written = added > 0 ? written + added : -1;
            }
            if (written > 0 && static_cast<size_t>(written) < sizeof(line)) {
                const int added = std::snprintf(line + written, sizeof(line) - written, " %" PRIu64 "\n", cells.timestamp);
                written = added > 0 ? written + added : -1;
            }
        }
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(line)) {
            heap_caps_free(body);
            last_http_status = -1;
            return false;
        }
        // Stop at a complete point when the byte budget is reached. Never
        // acknowledge unformatted records, or split a voltage group at a batch boundary.
        if (used + static_cast<size_t>(written) >= body_bytes) break;
        std::memcpy(body + used, line, written);
        used += static_cast<size_t>(written);
        batch_end += slots;
    }

    bool success = used == 0;
    int status = 0;
    if (used) {
        char url[768] = {};
        char authorization[sizeof(settings.influx_token) + 7] = {};
        if (build_write_url(settings, url, sizeof(url))) {
            // The configured base URL is safe to log and lets field reports
            // distinguish a saved-value issue from DNS/route failures. Tokens
            // are deliberately never included in URLs or logs.
            ESP_LOGD(TAG, "InfluxDB upload base URL: %s", settings.influx_url);
            std::snprintf(authorization, sizeof(authorization), "Token %s",
                          settings.influx_token);
            esp_http_client_config_t config = {};
            config.url = url;
            config.timeout_ms = 12000;
            config.crt_bundle_attach = esp_crt_bundle_attach;
            config.buffer_size = 1024;
            const auto perform_upload = [&](esp_http_client_addr_type_t address_type,
                                            const char* address_label) {
                config.addr_type = address_type;
                esp_http_client_handle_t client = esp_http_client_init(&config);
                if (!client) return ESP_ERR_NO_MEM;
                esp_http_client_set_method(client, HTTP_METHOD_POST);
                esp_http_client_set_header(client, "Authorization",
                                           authorization);
                esp_http_client_set_header(client, "Content-Type",
                                           "text/plain; charset=utf-8");
                esp_http_client_set_post_field(client, body,
                                               static_cast<int>(used));
                const esp_err_t result = esp_http_client_perform(client);
                status = esp_http_client_get_status_code(client);
                esp_http_client_cleanup(client);
                if (result != ESP_OK || status != 204) {
                    ESP_LOGW(TAG,
                             "InfluxDB upload via %s failed: %s HTTP %d",
                             address_label, esp_err_to_name(result), status);
                }
                return result;
            };

            const esp_err_t result = perform_upload(HTTP_ADDR_TYPE_UNSPEC, "auto");
            success = result == ESP_OK && status == 204;
        }
    }
    heap_caps_free(body);
    last_http_status = status;
    if (!success) return false;

    if (corrupt) dropped_records.fetch_add(corrupt);
    upload_cursor = batch_end;
    // Cursor persistence is a checkpoint, not an acknowledgement protocol:
    // after an unexpected reset the server may receive at most a few batches
    // again, while NVS wear drops substantially during backlog recovery.
    const bool upload_complete = batch_end == end;
    const size_t checkpoint_slots = kUploadBatchRecords * kUploadPersistEveryBatches;
    const bool checkpoint = cursor / checkpoint_slots != batch_end / checkpoint_slots;
    if (upload_complete || checkpoint) {
        const esp_err_t save_result = save_upload_state();
        if (save_result != ESP_OK) {
            ESP_LOGW(TAG, "save upload cursor: %s", esp_err_to_name(save_result));
            return false;
        }
    }
    if (batch_end == end || cursor / kUploadProgressLogRecords !=
                            (batch_end - 1) / kUploadProgressLogRecords) {
        ESP_LOGI(TAG, "uploaded records %" PRIu32 "..%" PRIu32,
                 cursor, batch_end - 1);
    }
    return true;
}

void history_task(void*) {
    bool was_connected = false;
    for (;;) {
        // An open window still polls connectivity and retry deadlines. Outside
        // the window, only a queued sample or a newly opened window wakes us.
        ulTaskNotifyTake(pdTRUE, upload_window ? pdMS_TO_TICKS(100) : portMAX_DELAY);
        PendingRecord pending = {};
        if (xQueueReceive(record_queue, &pending, 0) == pdTRUE) {
            do {
                record_busy = true;
                const esp_err_t queued_result = append_pending_record(pending);
                if (queued_result != ESP_OK) {
                    dropped_records.fetch_add(1);
                    ESP_LOGE(TAG, "append queued record: %s",
                             esp_err_to_name(queued_result));
                }
                record_busy = false;
                inflight_records.fetch_sub(1);
            } while (xQueueReceive(record_queue, &pending, 0) == pdTRUE);
        }

        const bool connected = network_sta_connected();
        if (connected && !was_connected && upload_window.load()) {
            upload_failed = false;
        }
        was_connected = connected;
        if (!upload_window.load() || !connected || upload_failed.load() ||
            upload_cursor.load() >= next_sequence.load()) {
            continue;
        }
        const uint32_t now_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
        const uint32_t retry_at_ms = next_connect_retry_ms.load();
        if (retry_at_ms && static_cast<int32_t>(now_ms - retry_at_ms) < 0) {
            continue;
        }
        const Settings settings = copy_upload_settings();
        if (!upload_is_configured(settings)) continue;
        uploading = true;
        const bool result = upload_batch();
        uploading = false;
        if (result) {
            next_connect_retry_ms = 0;
        } else if (last_http_status.load() == 0) {
            // A station can receive its IPv4 lease several seconds before its
            // global IPv6 address becomes usable. Keep this upload window open
            // and retry instead of discarding the remaining Wi-Fi time.
            next_connect_retry_ms = now_ms + kConnectRetryDelayMs;
            ESP_LOGI(TAG, "InfluxDB connection unavailable; retrying in %u s",
                     kConnectRetryDelayMs / 1000);
        } else {
            upload_failed = true;
        }
    }
}

// Convert the earlier 2 MiB GOG2 layout without overwriting its source.
// On 16MB, start at destination sector 128 (0x490000), after the old ring.
esp_err_t migrate_two_mib_history() {
    constexpr uint32_t source = 0x290000, source_bytes = 0x200000;
    constexpr uint32_t source_sectors = source_bytes / kSectorBytes;
    if (partition->address != 0x410000 || partition->size != 0x600000)
        return ESP_ERR_INVALID_SIZE;
    constexpr uint32_t first_generation = 128;
    uint32_t minimum = UINT32_MAX, maximum = 0;
    const auto valid_source_header = [](const SectorHeader& h, uint32_t index) {
        return h.magic == kSectorMagic && h.generation % source_sectors == index &&
            h.crc == crc16(&h, offsetof(SectorHeader, crc));
    };
    for (uint32_t index = 0; index < source_sectors; ++index) {
        SectorHeader header = {};
        ESP_RETURN_ON_ERROR(esp_flash_read(nullptr, &header, source + index * kSectorBytes,
            sizeof(header)), TAG, "read 2 MiB header");
        if (!valid_source_header(header, index)) continue;
        minimum = std::min(minimum, header.generation);
        maximum = std::max(maximum, header.generation);
    }
    uint32_t acknowledged = 0, old_cursor = 0, old_dropped = 0;
    nvs_get_u32(history_nvs_handle, "uplSeq2", &old_cursor);
    nvs_get_u32(history_nvs_handle, "dropped", &old_dropped);
    next_sequence = oldest_sequence = upload_cursor = 0;
    last_record_timestamp = 0;
    dropped_records = old_dropped;
    if (minimum != UINT32_MAX) {
        if (maximum - minimum >= source_sectors) return ESP_ERR_INVALID_STATE;
        next_sequence = first_generation * kRecordsPerSector;
        oldest_sequence = next_sequence.load();
        upload_cursor = next_sequence.load();
        acknowledged = next_sequence;
        auto buffer = std::unique_ptr<uint8_t, decltype(&std::free)>(
            static_cast<uint8_t*>(std::malloc(kSectorBytes)), &std::free);
        if (!buffer) return ESP_ERR_NO_MEM;
        for (uint32_t gen = minimum; gen <= maximum; ++gen) {
            ESP_RETURN_ON_ERROR(esp_flash_read(nullptr, buffer.get(),
                source + (gen % source_sectors) * kSectorBytes, kSectorBytes), TAG, "read 2 MiB sector");
            SectorHeader header;
            std::memcpy(&header, buffer.get(), sizeof(header));
            if (!valid_source_header(header, gen % source_sectors) || header.generation != gen) continue;
            for (uint32_t index = 0; index < kRecordsPerSector; ++index) {
                HistoryRecord record;
                std::memcpy(&record, buffer.get() + sizeof(header) + index * sizeof(record), sizeof(record));
                if (erased_record(record)) continue;
                if (!valid_record(record)) { ++dropped_records; continue; }
                ESP_RETURN_ON_ERROR(append_record(record), TAG, "migrate 2 MiB record");
                if (gen * kRecordsPerSector + index < old_cursor) ++acknowledged;
            }
        }
    }
    upload_cursor = acknowledged;
    return save_upload_state();
}

// Legacy source stays intact until conversion and its cursor are committed.
// Read by physical address: the source is outside the new 16MB partition.
esp_err_t migrate_legacy_history() {
    uint8_t version = 0;
    nvs_get_u8(history_nvs_handle, "fmtVer", &version);
    if (version == 2) {
        uint32_t source_address = 0x290000; // GOG2 before layout markers existed.
        nvs_get_u32(history_nvs_handle, "fmtAddr", &source_address);
        if (source_address == partition->address) return ESP_OK;
        if (source_address != 0x290000) return ESP_ERR_INVALID_STATE;
        ESP_RETURN_ON_ERROR(migrate_two_mib_history(), TAG, "expand 2 MiB history");
        ESP_RETURN_ON_ERROR(nvs_set_u32(history_nvs_handle, "fmtAddr", partition->address), TAG, "set history layout");
        return nvs_commit(history_nvs_handle);
    }
    constexpr uint32_t legacy_sectors = kLegacyPartitionBytes / kSectorBytes;
    constexpr uint32_t legacy_records = (kSectorBytes - sizeof(SectorHeader)) / 20;
    constexpr uint32_t converted_bytes =
        ((legacy_sectors * legacy_records + kRecordsPerSector - 1) / kRecordsPerSector) * kSectorBytes;
    const bool destination_before_source = partition->address + converted_bytes <= kLegacyPartitionAddress;
    const bool destination_after_source = partition->address >= kLegacyPartitionAddress + kLegacyPartitionBytes;
    if (!destination_before_source && !destination_after_source) return ESP_ERR_INVALID_SIZE;
    uint32_t minimum = UINT32_MAX, maximum = 0;
    const auto legacy_header = [](const SectorHeader& h, uint32_t index) {
        return h.magic == kLegacySectorMagic && h.generation % legacy_sectors == index &&
            h.crc == crc16(&h, offsetof(SectorHeader, crc));
    };
    for (uint32_t i = 0; i < legacy_sectors; ++i) {
        SectorHeader header = {};
        ESP_RETURN_ON_ERROR(esp_flash_read(nullptr, &header, kLegacyPartitionAddress + i * kSectorBytes,
            sizeof(header)), TAG, "read legacy header");
        if (!legacy_header(header, i)) continue;
        minimum = std::min(minimum, header.generation);
        maximum = std::max(maximum, header.generation);
    }
    if (minimum != UINT32_MAX) {
        if (maximum - minimum >= legacy_sectors) return ESP_ERR_INVALID_STATE;
        auto buffer = std::unique_ptr<uint8_t, decltype(&std::free)>(
            static_cast<uint8_t*>(std::malloc(kSectorBytes)), &std::free);
        if (!buffer) return ESP_ERR_NO_MEM;
        uint32_t old_cursor = minimum * legacy_records;
        uint32_t old_dropped = 0, acknowledged = 0;
        nvs_get_u32(history_nvs_handle, "uplSeq", &old_cursor);
        nvs_get_u32(history_nvs_handle, "dropped", &old_dropped);
        next_sequence = oldest_sequence = upload_cursor = 0;
        dropped_records = old_dropped;
        last_record_timestamp = 0;
        for (uint32_t gen = minimum; gen <= maximum; ++gen) {
            ESP_RETURN_ON_ERROR(esp_flash_read(nullptr, buffer.get(),
                kLegacyPartitionAddress + (gen % legacy_sectors) * kSectorBytes, kSectorBytes),
                TAG, "read legacy sector");
            SectorHeader header;
            std::memcpy(&header, buffer.get(), sizeof(header));
            if (!legacy_header(header, gen % legacy_sectors) || header.generation != gen) continue;
            for (uint32_t index = 0; index < legacy_records; ++index) {
                const uint8_t* raw = buffer.get() + sizeof(SectorHeader) + index * 20;
                if (std::all_of(raw, raw + 20, [](uint8_t b) { return b == 0xff; })) break;
                uint32_t seconds;
                uint16_t expected_crc;
                std::memcpy(&seconds, raw, 4);
                std::memcpy(&expected_crc, raw + 18, 2);
                if (seconds < kEarliestValidEpoch || raw[8] > 100 || !raw[17] ||
                    expected_crc != crc16(raw, 18)) { ++dropped_records; continue; }
                HistoryRecord record = {};
                record.timestamp = static_cast<uint64_t>(seconds) * 1000000ULL;
                std::memcpy(&record.voltage_centi_v, raw + 4, 16);
                ESP_RETURN_ON_ERROR(append_record(record), TAG, "migrate record");
                if (gen * legacy_records + index < old_cursor) ++acknowledged;
            }
        }
        upload_cursor = acknowledged;
        ESP_RETURN_ON_ERROR(save_upload_state(), TAG, "save migrated cursor");
        ESP_LOGI(TAG, "legacy history migrated: stored=%lu acknowledged=%lu",
            static_cast<unsigned long>(next_sequence.load()), static_cast<unsigned long>(acknowledged));
    }
    ESP_RETURN_ON_ERROR(nvs_set_u32(history_nvs_handle, "fmtAddr", partition->address), TAG, "set history layout");
    ESP_RETURN_ON_ERROR(nvs_set_u8(history_nvs_handle, "fmtVer", 2), TAG, "set history format");
    return nvs_commit(history_nvs_handle);
}
}  // namespace

esp_err_t bms_history_init(const Settings& settings) {
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                         ESP_PARTITION_SUBTYPE_ANY,
                                         kPartitionLabel);
    if (!partition || partition->size != kPartitionBytes) {
        ESP_LOGE(TAG, "missing %lu MiB '%s' partition; full partition-table flash required",
            static_cast<unsigned long>(kPartitionBytes / (1024 * 1024)), kPartitionLabel);
        return ESP_ERR_NOT_FOUND;
    }
    settings_lock = xSemaphoreCreateMutexStatic(&settings_lock_storage);
    if (!settings_lock) return ESP_ERR_NO_MEM;
    upload_settings = settings;
    log_upload_configuration(upload_settings);
    ESP_RETURN_ON_ERROR(nvs_open(kNvsNamespace, NVS_READWRITE, &history_nvs_handle), TAG,
                        "open history metadata");
    load_bms_identities();
    ESP_RETURN_ON_ERROR(migrate_legacy_history(), TAG, "migrate legacy history");
    ESP_RETURN_ON_ERROR(scan_partition(), TAG, "scan history partition");

    uint32_t cursor = oldest_sequence.load();
    uint32_t dropped = 0;
    nvs_get_u32(history_nvs_handle, kUploadCursorKey, &cursor);
    nvs_get_u32(history_nvs_handle, "dropped", &dropped);
    const uint32_t oldest = oldest_sequence.load();
    const uint32_t next = next_sequence.load();
    if (cursor < oldest) {
        dropped += oldest - cursor;
        cursor = oldest;
    } else if (cursor > next) {
        cursor = oldest;
    }
    upload_cursor = cursor;
    dropped_records = dropped;
    ESP_RETURN_ON_ERROR(save_upload_state(), TAG, "save initial history state");

    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        std::snprintf(device_id, sizeof(device_id), "gogo_%02x%02x%02x%02x%02x%02x",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    record_queue = xQueueCreateWithCaps(64, sizeof(PendingRecord), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!record_queue) return ESP_ERR_NO_MEM;
    if (xTaskCreate(history_task, "bms_history", kHistoryTaskStackBytes,
                    nullptr, 5, &history_worker) !=
        pdPASS) {
        vQueueDeleteWithCaps(record_queue);
        record_queue = nullptr;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG,
             "history ready: capacity=%" PRIu32 " stored=%" PRIu32
             " pending=%" PRIu32,
             kRecordCapacity, next - oldest, next - cursor);
    return ESP_OK;
}

void bms_history_set_settings(const Settings& settings) {
    if (!settings_lock) return;
    xSemaphoreTake(settings_lock, portMAX_DELAY);
    upload_settings = settings;
    xSemaphoreGive(settings_lock);
    log_upload_configuration(settings);
    upload_failed = false;
}

bool bms_history_record(const BmsData& data, const uint8_t address[6],
                        uint64_t timestamp_us, uint64_t received_monotonic_us) {
    if (!record_queue || !data.valid) return false;
    if (!address || timestamp_us < static_cast<uint64_t>(kEarliestValidEpoch) * 1000000ULL) {
        ++dropped_records;
        return false;
    }
    PendingRecord pending = {};
    HistoryRecord& record = pending.record;
    record.timestamp = timestamp_us;
    pending.received_monotonic_us = received_monotonic_us;
    std::memcpy(pending.address, address, 6);
    pending.cell_count = std::min<size_t>(data.cell_count, APP_MAX_CELLS);
    for (size_t cell = 0; cell < pending.cell_count; ++cell) {
        const float voltage = data.cell_voltage[cell];
        pending.cell_voltage_mv[cell] = std::isfinite(voltage) && voltage >= 0.0f && voltage < 65.535f
            ? static_cast<uint16_t>(std::lround(voltage * 1000.0f)) : UINT16_MAX;
    }
    record.voltage_centi_v = static_cast<uint16_t>(std::clamp<long>(
        std::lround(data.total_voltage * 100.0f), 0, UINT16_MAX));
    record.power_w = static_cast<int16_t>(std::clamp<long>(
        std::lround(data.power), INT16_MIN, INT16_MAX));
    record.soc = data.soc;
    record.battery_temp_1_deci_c = static_cast<int16_t>(std::clamp<long>(
        std::lround(data.temperature_c[0] * 10.0f), INT16_MIN, INT16_MAX));
    record.battery_temp_2_deci_c = static_cast<int16_t>(std::clamp<long>(
        std::lround(data.temperature_c[1] * 10.0f), INT16_MIN, INT16_MAX));
    record.mos_temp_deci_c = static_cast<int16_t>(std::clamp<long>(
        std::lround(data.temperature_c[2] * 10.0f), INT16_MIN, INT16_MAX));
    record.cell_diff_mv = static_cast<uint16_t>(std::clamp<long>(
        std::lround(data.cell_diff_mv), 0, UINT16_MAX));
    inflight_records.fetch_add(1);
    if (xQueueSend(record_queue, &pending, 0) == pdTRUE) {
        xTaskNotifyGive(history_worker);
        return true;
    }
    inflight_records.fetch_sub(1);
    dropped_records.fetch_add(1);
    ESP_LOGW(TAG, "record queue full; sample dropped");
    return false;
}

void bms_history_begin_upload_window() {
    upload_failed = false;
    next_connect_retry_ms = 0;
    upload_window = true;
    if (history_worker) xTaskNotifyGive(history_worker);
}

void bms_history_end_upload_window() {
    upload_window = false;
    next_connect_retry_ms = 0;
}

bool bms_history_should_keep_network() {
    if (!upload_window.load() || upload_failed.load() ||
        upload_cursor.load() >= next_sequence.load()) {
        return false;
    }
    return upload_is_configured(copy_upload_settings());
}

bool bms_history_flush(uint32_t timeout_ms) {
    if (!record_queue) return true;
    const TickType_t started = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    while (inflight_records.load() || record_busy.load()) {
        if (xTaskGetTickCount() - started >= timeout) return false;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return true;
}

BmsHistoryStatus bms_history_status() {
    BmsHistoryStatus status;
    status.configured = settings_lock &&
                        upload_is_configured(copy_upload_settings());
    status.upload_window = upload_window.load();
    status.uploading = uploading.load();
    status.last_upload_failed = upload_failed.load();
    const uint32_t next = next_sequence.load();
    const uint32_t oldest = oldest_sequence.load();
    const uint32_t cursor = std::max(upload_cursor.load(), oldest);
    status.stored_records = next >= oldest ? next - oldest : 0;
    status.pending_records = next >= cursor ? next - cursor : 0;
    status.dropped_records = dropped_records.load();
    status.last_http_status = last_http_status.load();
    return status;
}
