#pragma once
#include <cstring>
#include "app_types.h"

// Merge whole fields, including whole arrays: never byte-merge a string.
inline void apply_settings_patch(Settings& merged, const Settings& base, const Settings& edit) {
#define MERGE(field) do { if (std::memcmp(&base.field, &edit.field, sizeof(base.field))) std::memcpy(&merged.field, &edit.field, sizeof(edit.field)); } while (0)
    MERGE(sleep_sec);
    MERGE(screen_sleep_sec);
    MERGE(bms_name);
    MERGE(bms_names);
    MERGE(bms_addresses);
    MERGE(bms_selected);
    MERGE(brightness);
    MERGE(display_orientation);
    MERGE(gps_update_hz);
    MERGE(admin_username);
    MERGE(wifi_admin_password);
    MERGE(wifi_ap_password);
    MERGE(wifi_profiles);
    MERGE(wifi_profile_count);
    MERGE(wifi_last_success_index);
    MERGE(wifi_enabled);
    MERGE(wifi_ap_enabled);
    MERGE(slideshow_sec);
    MERGE(location_valid);
    MERGE(latitude);
    MERGE(longitude);
    MERGE(district);
    MERGE(weather_cache_valid);
    MERGE(weather_district);
    MERGE(weather_temperature_c);
    MERGE(weather_apparent_c);
    MERGE(weather_humidity);
    MERGE(weather_code);
    MERGE(weather_updated_epoch);
    MERGE(weather_hourly_count);
    MERGE(weather_hourly_c);
    MERGE(weather_hourly_humidity);
    MERGE(weather_hourly_precipitation_probability);
    MERGE(weather_hourly_precipitation_mm);
    MERGE(weather_wind_speed_kmh);
    MERGE(weather_wind_gust_kmh);
    MERGE(weather_surface_pressure_hpa);
    MERGE(weather_visibility_km);
    MERGE(weather_us_aqi);
    MERGE(weather_wind_direction_deg);
    MERGE(weather_cloud_cover);
    MERGE(nas_url);
    MERGE(nas_username);
    MERGE(nas_password);
    MERGE(camera_enabled);
    MERGE(camera_resolution);
    MERGE(camera_mirror);
    MERGE(camera_flip);
    MERGE(history_upload_enabled);
    MERGE(influx_url);
    MERGE(influx_org);
    MERGE(influx_bucket);
    MERGE(influx_token);
#undef MERGE
}

inline Settings merge_settings(const Settings& base, const Settings& edit, const Settings& current) {
    Settings merged = current;
    apply_settings_patch(merged, base, edit);
    return merged;
}
