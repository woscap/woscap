#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct htj2k_sender htj2k_sender;
htj2k_sender* htj2k_sender_start(const char* address, int port, int budget_mbps, int quality_ceiling);
void htj2k_sender_submit(htj2k_sender* sender, const uint8_t* y, const uint8_t* uv,
                         uint32_t sequence);
void htj2k_sender_stop(htj2k_sender* sender);

#ifdef __cplusplus
}
#endif
