#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// config_store.cpp only needs a growable string for JSON serialization.
// ArduinoJson uses its real std::string writer in this native build.
using String = std::string;
