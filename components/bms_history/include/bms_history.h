#pragma once

#include <cstdint>

#include "app_types.h"
#include "esp_err.h"

struct BmsHistoryStatus {
    bool configured = false;
    bool upload_window = false;
    bool uploading = false;
    bool last_upload_failed = false;
    uint32_t stored_records = 0;
    uint32_t pending_records = 0;
    uint32_t dropped_records = 0;
    int last_http_status = 0;
};

esp_err_t bms_history_init(const Settings& settings);
void bms_history_set_settings(const Settings& settings);

// Called once for every newly parsed JK status frame while the instrument app
// is active. Core fields are recorded for every frame; per-cell voltages are
// recorded at most once per 3 seconds per BMS, using reception monotonic time.
// This only queues data; flash I/O and cadence decisions run on the worker.
bool bms_history_record(const BmsData& data, const uint8_t address[6],
                        uint64_t timestamp_us, uint64_t received_monotonic_us);

// Upload windows are owned by pages that have requested STA connectivity.
// No upload is attempted while the BMS instrument is active.
void bms_history_begin_upload_window();
void bms_history_end_upload_window();
bool bms_history_should_keep_network();

// Wait for queued records to reach flash before entering deep sleep.
bool bms_history_flush(uint32_t timeout_ms);
BmsHistoryStatus bms_history_status();
