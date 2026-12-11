#pragma once

// Token-bucket pacing for video UDP sends.
//
// The B5's Ethernet driver does not use byte queue limits, so a burst of
// video packets fills the NIC's transmit ring and later audio packets wait
// behind it however they are prioritised in the qdisc. Sending video a
// little below line rate keeps that ring nearly empty. A small burst
// allowance avoids sleeping for every packet.

#include <stdint.h>
#include <stdlib.h>
#include <time.h>

struct pacer {
    uint64_t next_ns;   // when the next byte may leave
    double ns_per_byte; // 0 disables pacing
    uint64_t burst_ns;  // credit carried while idle
    uint64_t slept_ns;  // statistics
};

// Ethernet preamble, header, FCS and gap plus IPv4 and UDP headers.
enum { PACER_PACKET_OVERHEAD = 38 + 20 + 8 };

static inline uint64_t pacer_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

// TVSTREAM_PACE_MBPS overrides the default wire rate; 0 disables pacing.
static inline void pacer_init(struct pacer *p, double default_mbps)
{
    const char *value = getenv("TVSTREAM_PACE_MBPS");
    const double mbps = value && *value ? atof(value) : default_mbps;
    p->next_ns = 0;
    p->ns_per_byte = mbps > 0 ? 8000.0 / mbps : 0;
    p->burst_ns = 1000000; // about 11 KB at 92 Mbps
    p->slept_ns = 0;
}

// Call before sending a datagram with the given UDP payload size.
static inline void pacer_wait(struct pacer *p, size_t payload)
{
    if (p->ns_per_byte <= 0)
        return;
    uint64_t now = pacer_now_ns();
    if (p->next_ns + p->burst_ns < now)
        p->next_ns = now - p->burst_ns;
    if (p->next_ns > now) {
        const struct timespec until = {
            .tv_sec = (time_t)(p->next_ns / 1000000000u),
            .tv_nsec = (long)(p->next_ns % 1000000000u),
        };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL);
        p->slept_ns += p->next_ns - now;
    }
    p->next_ns += (uint64_t)((double)(payload + PACER_PACKET_OVERHEAD) * p->ns_per_byte);
}
