#pragma once

#include <cstdint>

// Deterministic host stand-in for esp_random(); the Random-order tests pin
// behavior without a seed control.
inline uint32_t esp_random() { return 42u; }
