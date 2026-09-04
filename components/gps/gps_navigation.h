#pragma once

#include "app_types.h"

// Pure NMEA/navigation logic, independent of the UART and FreeRTOS task.
namespace gps_detail {
constexpr uint32_t kFreshMs = 1800;
enum class SentenceResult { INVALID, IGNORED, UPDATED };

bool valid_sentence(const char* sentence);

class Navigation {
public:
    explicit Navigation(const GpsState& previous = {});
    SentenceResult process(char* sentence, uint32_t received_ms);
    bool expire(uint32_t now_ms);
    void reset_trip();

    GpsState state;
    uint32_t rmc_epochs = 0;
    uint32_t rejected_speeds = 0;
    int64_t epoch_ms() const { return last_rmc_epoch_ms_; }

private:
    void invalidate_speed();
    void update_speed(float raw_kmh, int64_t epoch_ms, uint32_t received_ms);
    uint32_t last_rmc_ms_ = 0;
    uint32_t last_gga_ms_ = 0;
    uint32_t last_speed_ms_ = 0;
    int64_t last_rmc_epoch_ms_ = -1;
    int64_t last_speed_epoch_ms_ = -1;
    int32_t last_gga_utc_ms_ = -1;
    float last_raw_kmh_ = 0;
    float last_trip_kmh_ = 0;
    float filtered_kmh_ = 0;
    bool moving_ = false;
    bool integrate_next_ = false;
};
}
