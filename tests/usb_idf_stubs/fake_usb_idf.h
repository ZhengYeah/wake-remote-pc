#pragma once
#include <array>
#include <vector>
#include "tinyusb.h"

namespace fake_idf {
using Report = std::array<uint8_t, 8>;
extern bool mounted, suspended, endpointReady, acceptReports, acceptWake, autoComplete;
extern bool acceptDisconnect;
extern uint32_t now, remoteCalls, installCalls;
extern uint32_t disconnectCalls;
extern tinyusb_config_t configuration;
extern std::vector<Report> reports;
void event(tinyusb_event_id_t event, bool armed = false);
void complete();
void fail();
void lateComplete(const Report& report);
}  // namespace fake_idf
