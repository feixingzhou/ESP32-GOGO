#include "gps_navigation.h"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace gps_detail {
namespace {
// Vehicle display policy, not accuracy specifications of the GNSS receiver.
constexpr float kMovingStartKmh = 2.0f;
constexpr float kMovingStopKmh = 0.8f;
constexpr float kMaximumSpeedKmh = 250.0f;
constexpr float kAccelerationKmhPerSecond = 55.0f;
constexpr float kOutlierAllowanceKmh = 8.0f;
constexpr float kFilterTimeConstantSeconds = 0.35f;

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool number(const char* text, double& value) {
    // Empty speed is unavailable, not zero. Reject NaN/Inf and partial parses.
    if (!text || !*text) return false;
    bool digit = false, dot = false;
    const char* p = text;
    if (*p == '-' || *p == '+') ++p;
    for (; *p; ++p) {
        if (*p >= '0' && *p <= '9') digit = true;
        else if (*p == '.' && !dot) dot = true;
        else return false;
    }
    if (!digit) return false;
    value = std::strtod(text, nullptr);
    return std::isfinite(value);
}

bool coordinate(const char* text, const char* hemisphere, bool latitude, double& out) {
    double raw = 0;
    if (!number(text, raw) || raw < 0 || std::strlen(hemisphere) != 1) return false;
    const char positive = latitude ? 'N' : 'E', negative = latitude ? 'S' : 'W';
    if (*hemisphere != positive && *hemisphere != negative) return false;
    const double degrees = std::floor(raw / 100.0);
    const double minutes = raw - degrees * 100.0;
    const double limit = latitude ? 90.0 : 180.0;
    if (minutes >= 60 || degrees > limit || (degrees == limit && minutes != 0)) return false;
    out = (degrees + minutes / 60.0) * (*hemisphere == negative ? -1 : 1);
    return true;
}

bool digits(const char* text, size_t count) {
    if (std::strlen(text) < count) return false;
    for (size_t i = 0; i < count; ++i) if (text[i] < '0' || text[i] > '9') return false;
    return true;
}

int pair(const char* p) { return (p[0] - '0') * 10 + p[1] - '0'; }

bool utc_milliseconds(const char* utc, int32_t& out) {
    if (!digits(utc, 6)) return false;
    const int hour = pair(utc), minute = pair(utc + 2), second = pair(utc + 4);
    if (hour > 23 || minute > 59 || second > 59) return false;
    int fraction = 0, scale = 100;
    if (utc[6]) {
        if (utc[6] != '.' || !utc[7]) return false;
        for (const char* p = utc + 7; *p; ++p) {
            if (*p < '0' || *p > '9') return false;
            fraction += (*p - '0') * scale;
            scale /= 10;
        }
    }
    out = ((hour * 60 + minute) * 60 + second) * 1000 + fraction;
    return true;
}

int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return static_cast<int64_t>(era) * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

bool epoch_milliseconds(const char* utc, const char* date, int64_t& out) {
    int32_t time_ms = 0;
    if (!utc_milliseconds(utc, time_ms) || std::strlen(date) != 6 || !digits(date, 6)) return false;
    const int day = pair(date), month = pair(date + 2), year2 = pair(date + 4);
    const int year = year2 >= 80 ? 1900 + year2 : 2000 + year2;
    constexpr int month_days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (month < 1 || month > 12 || day < 1) return false;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > month_days[month - 1] + (month == 2 && leap ? 1 : 0)) return false;
    out = days_from_civil(year, month, day) * 86400000LL + time_ms;
    return true;
}
}

bool valid_sentence(const char* sentence) {
    if (!sentence || sentence[0] != '$') return false;
    const char* star = std::strchr(sentence, '*');
    if (!star || std::strlen(star) != 3) return false;
    const int high = hex_digit(star[1]), low = hex_digit(star[2]);
    if (high < 0 || low < 0) return false;
    uint8_t sum = 0;
    for (const char* p = sentence + 1; p < star; ++p) sum ^= static_cast<uint8_t>(*p);
    return sum == (high * 16 + low);
}

Navigation::Navigation(const GpsState& previous) : state(previous) {
    // Retain the last known coordinates/trip, never the previous live fix.
    state.valid = false;
    state.details_valid = false;
    invalidate_speed();
}

void Navigation::invalidate_speed() {
    state.speed_valid = false;
    state.speed_kmh = 0;
    last_speed_epoch_ms_ = -1;
    filtered_kmh_ = 0;
    moving_ = false;
    integrate_next_ = false;
}

void Navigation::update_speed(float raw, int64_t epoch, uint32_t received_ms) {
    if (last_speed_epoch_ms_ >= 0 && received_ms - last_speed_ms_ >= kFreshMs) invalidate_speed();
    const int64_t dt_ms = last_speed_epoch_ms_ < 0 ? 0 : epoch - last_speed_epoch_ms_;
    const bool contiguous = last_speed_epoch_ms_ >= 0 && dt_ms > 0 && dt_ms < kFreshMs;
    const bool plausible = std::isfinite(raw) && raw >= 0 && raw <= kMaximumSpeedKmh &&
        (!contiguous || std::fabs(raw - last_raw_kmh_) <=
            kOutlierAllowanceKmh + kAccelerationKmhPerSecond * dt_ms / 1000.0f);
    if (!plausible) {
        ++rejected_speeds;
        state.speed_valid = false;
        state.speed_kmh = 0;
        integrate_next_ = false;
        return;
    }
    if (!contiguous) { moving_ = false; integrate_next_ = false; }
    moving_ = raw >= (moving_ ? kMovingStopKmh : kMovingStartKmh);
    const float trip_speed = moving_ ? raw : 0.0f;
    const float alpha = contiguous
        ? 1.0f - std::exp(-dt_ms / (1000.0f * kFilterTimeConstantSeconds)) : 1.0f;
    filtered_kmh_ = moving_ ? filtered_kmh_ + alpha * (raw - filtered_kmh_) : 0.0f;
    if (contiguous && integrate_next_) {
        // Integrate validated ground speed at GNSS time, not screen refresh or
        // UART arrival time. Display smoothing must not change total distance.
        state.trip_km += (last_trip_kmh_ + trip_speed) * 0.5f * dt_ms / 3600000.0f;
    }
    state.speed_valid = true;
    state.speed_kmh = filtered_kmh_;
    // A lone first/reacquired sample cannot set a trip maximum.
    if (contiguous && integrate_next_ && filtered_kmh_ > state.max_speed_kmh)
        state.max_speed_kmh = filtered_kmh_;
    last_raw_kmh_ = raw;
    last_trip_kmh_ = trip_speed;
    last_speed_epoch_ms_ = epoch;
    last_speed_ms_ = received_ms;
    integrate_next_ = true;
}

SentenceResult Navigation::process(char* sentence, uint32_t received_ms) {
    if (!valid_sentence(sentence)) return SentenceResult::INVALID;
    *std::strchr(sentence, '*') = '\0';
    char* fields[24] = {sentence};
    size_t count = 1;
    for (char* p = sentence; *p && count < 24; ++p) {
        if (*p == ',') { *p = '\0'; fields[count++] = p + 1; }
    }
    if (std::strlen(fields[0]) != 6) return SentenceResult::IGNORED;
    const char* type = fields[0] + 3; // Accept GN, GP, BD and GL talkers.
    if (std::strcmp(type, "GGA") == 0 && count > 9) {
        double satellites = 0, hdop = 0, altitude = 0;
        int32_t utc = 0;
        // FS=6 is dead reckoning, not a measured fix (DX-GP22 NMEA p.5).
        const bool measured = std::strcmp(fields[6], "1") == 0;
        if (!measured || !utc_milliseconds(fields[1], utc)) {
            state.details_valid = false;
            return SentenceResult::UPDATED;
        }
        if (utc == last_gga_utc_ms_) return SentenceResult::IGNORED;
        last_gga_utc_ms_ = utc;
        last_gga_ms_ = received_ms;
        state.details_valid = number(fields[7], satellites) && satellites >= 0 && satellites <= 255 &&
            number(fields[8], hdop) && hdop >= 0.5 && hdop <= 99.9 &&
            number(fields[9], altitude) && altitude >= -9999.9 && altitude <= 99999.9;
        if (state.details_valid) {
            state.satellites = static_cast<uint8_t>(satellites);
            state.hdop_x10 = static_cast<uint16_t>(hdop * 10 + 0.5);
            state.altitude_m = altitude;
        }
        return SentenceResult::UPDATED;
    }
    if (std::strcmp(type, "RMC") != 0 || count <= 9) return SentenceResult::IGNORED;
    int64_t epoch = 0;
    const bool valid_time = epoch_milliseconds(fields[1], fields[9], epoch);
    const bool measured_mode = count <= 12 || !fields[12][0] ||
        std::strcmp(fields[12], "A") == 0 || std::strcmp(fields[12], "D") == 0;
    double latitude = 0, longitude = 0;
    const bool fix = std::strcmp(fields[2], "A") == 0 && measured_mode && valid_time &&
        coordinate(fields[3], fields[4], true, latitude) &&
        coordinate(fields[5], fields[6], false, longitude);
    // navStatus (field 13) is normally V on this module; it is not status (2).
    if (!fix) {
        state.valid = false;
        invalidate_speed();
    }
    if (!valid_time) return SentenceResult::UPDATED;
    if (epoch <= last_rmc_epoch_ms_) return fix ? SentenceResult::IGNORED : SentenceResult::UPDATED;
    last_rmc_epoch_ms_ = epoch;
    last_rmc_ms_ = received_ms;
    ++rmc_epochs;
    if (!fix) return SentenceResult::UPDATED;
    state.valid = true;
    state.has_fix = true; // Explicitly a last-known-location cache for weather.
    state.latitude = latitude;
    state.longitude = longitude;
    double knots = 0, heading = 0;
    if (number(fields[7], knots)) update_speed(static_cast<float>(knots * 1.852), epoch, received_ms);
    else invalidate_speed();
    if (number(fields[8], heading) && heading >= 0 && heading <= 360)
        state.heading_deg = heading;
    return SentenceResult::UPDATED;
}

bool Navigation::expire(uint32_t now_ms) {
    bool changed = false;
    if (state.valid && now_ms - last_rmc_ms_ >= kFreshMs) {
        state.valid = false;
        invalidate_speed();
        changed = true;
    }
    if (state.speed_valid && now_ms - last_speed_ms_ >= kFreshMs) {
        invalidate_speed();
        changed = true;
    }
    if (state.details_valid && now_ms - last_gga_ms_ >= kFreshMs) {
        state.details_valid = false;
        changed = true;
    }
    return changed;
}

void Navigation::reset_trip() {
    state.trip_km = 0;
    state.max_speed_kmh = 0;
    integrate_next_ = false;
}
}
