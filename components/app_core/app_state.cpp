#include "app_types.h"

#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {
StaticSemaphore_t lock_storage;
SemaphoreHandle_t lock = nullptr;
portMUX_TYPE lock_init_guard = portMUX_INITIALIZER_UNLOCKED;
AppSnapshot state;
Settings committed_settings;
bool settings_initialized;
Settings pending_settings;
bool settings_pending;
bool pending_network_changed;

void ensure_lock() {
    if (lock != nullptr) return;
    portENTER_CRITICAL(&lock_init_guard);
    if (lock == nullptr) lock = xSemaphoreCreateMutexStatic(&lock_storage);
    portEXIT_CRITICAL(&lock_init_guard);
}
}

AppSnapshot app_snapshot_copy() {
    ensure_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    AppSnapshot copy = state;
    xSemaphoreGive(lock);
    return copy;
}

Settings app_settings_copy() {
    ensure_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    Settings copy = committed_settings;
    xSemaphoreGive(lock);
    return copy;
}

void app_snapshot_update(const AppSnapshot& snapshot) {
    ensure_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!settings_initialized) {
        committed_settings = snapshot.settings;
        settings_initialized = true;
    }
    state = snapshot;
    state.settings = committed_settings;
    xSemaphoreGive(lock);
}

void app_settings_request_update(const Settings& settings, bool network_changed) {
    ensure_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    pending_settings = settings;
    committed_settings = settings;
    state.settings = settings;
    settings_initialized = true;
    settings_pending = true;
    pending_network_changed = pending_network_changed || network_changed;
    xSemaphoreGive(lock);
}

bool app_settings_take_pending(Settings& settings, bool& network_changed) {
    ensure_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool available = settings_pending;
    if (available) {
        settings = pending_settings;
        settings_pending = false;
        network_changed = pending_network_changed;
        pending_network_changed = false;
    }
    xSemaphoreGive(lock);
    return available;
}
