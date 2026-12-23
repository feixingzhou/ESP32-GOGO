#pragma once

#include <cstdint>

#include "esp_err.h"

esp_err_t gallery_enter(uint16_t interval_seconds);
void gallery_exit();
void gallery_next();
void gallery_rescan();
void gallery_relayout();
void gallery_update(uint32_t now_ms);
