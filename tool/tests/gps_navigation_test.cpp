#include "gps_navigation.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using gps_detail::Navigation;
using gps_detail::SentenceResult;

std::string nmea(const std::string& body) {
    unsigned char sum = 0;
    for (char c : body) sum ^= c;
    char tail[8];
    std::snprintf(tail, sizeof(tail), "*%02X", sum);
    return "$" + body + tail;
}

SentenceResult feed(Navigation& nav, const std::string& body, uint32_t arrival) {
    const std::string line = nmea(body);
    std::vector<char> buffer(line.begin(), line.end());
    buffer.push_back(0);
    return nav.process(buffer.data(), arrival);
}

std::string rmc(const char* utc, const char* knots = "10.0", const char* status = "A",
                const char* mode = "A", const char* date = "030926") {
    return std::string("GNRMC,") + utc + "," + status +
        ",2236.40101,N,11349.73472,E," + knots + ",90.0," + date + ",,," + mode + ",V";
}

std::string utc(unsigned ms) {
    char value[24];
    std::snprintf(value, sizeof(value), "%02u%02u%02u.%03u", ms / 3600000,
                  (ms / 60000) % 60, (ms / 1000) % 60, ms % 1000);
    return value;
}

void close(float actual, float expected, float tolerance = 0.00001f) {
    if (std::fabs(actual - expected) > tolerance) {
        std::fprintf(stderr, "expected %.8f, got %.8f\n", expected, actual);
        assert(false);
    }
}

int main() {
    Navigation nav;
    // Exact RMC example from DX-GP22 NMEA pp.9-10: trailing navStatus V is normal.
    assert(feed(nav, "GNRMC,073028.600,A,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A,V", 0)
           == SentenceResult::UPDATED);
    assert(nav.state.valid && nav.state.speed_valid && nav.state.has_fix);
    close(nav.state.speed_kmh, 0);
    assert(std::fabs(nav.state.latitude - 22.6066835) < 1e-7);
    feed(nav, rmc("080000.000"), 100);
    assert(nav.state.speed_valid);
    feed(nav, rmc("080000.100", "10.0", "V"), 200);
    assert(!nav.state.valid && !nav.state.speed_valid && nav.state.has_fix);
    close(nav.state.speed_kmh, 0);
    for (const char* mode : {"E", "M", "N"}) {
        Navigation n;
        feed(n, rmc("080000.000", "10.0", "A", mode), 0);
        assert(!n.state.valid && !n.state.speed_valid);
    }
    for (const char* speed : {"", "NaN", "inf", "12oops", "-10", "200"}) {
        Navigation n;
        feed(n, rmc("080000.000", speed), 0);
        assert(n.state.valid && !n.state.speed_valid);
    }
    Navigation malformed;
    feed(malformed, "GNRMC,080000.000,A,2260.000,N,11349.73472,E,10,90,030926,,,A,V", 0);
    assert(!malformed.state.valid);
    feed(malformed, "GNRMC,080000.000,A,2236.401,Q,11349.73472,E,10,90,030926,,,A,V", 0);
    assert(!malformed.state.valid);
    feed(malformed, rmc("250000.000"), 0);
    assert(!malformed.state.valid);
    feed(malformed, rmc("080000.000", "10", "A", "A", "310226"), 0);
    assert(!malformed.state.valid);
    assert(!gps_detail::valid_sentence("$GNRMC*ZZ"));
    assert(!gps_detail::valid_sentence("$GNRMC*00junk"));
    auto broken = nmea(rmc("080000.000"));
    broken[2] = 'X';
    assert(!gps_detail::valid_sentence(broken.c_str()));

    // Real elapsed GNSS time gives identical trip distance with 1/2/5/10Hz and
    // irregular UART delivery. Constant 10 knots for 60 s = 0.308666... km.
    for (unsigned hz : {1, 2, 5, 10}) {
        Navigation n;
        for (unsigned i = 0; i <= 60 * hz; ++i) {
            const unsigned ms = i * 1000 / hz;
            feed(n, rmc(utc(ms).c_str()), 1000 + ms + (i % 3) * 30);
        }
        assert(n.state.speed_valid);
        close(n.state.trip_km, 18.52f / 60.0f);
    }
    Navigation burst;
    for (unsigned i = 0; i <= 600; ++i)
        feed(burst, rmc(utc(i * 100).c_str()), 1000 + (i / 5) * 500);
    close(burst.state.trip_km, 18.52f / 60.0f);

    Navigation duplicates;
    feed(duplicates, rmc("080000.000"), 0);
    assert(feed(duplicates, rmc("080000.000"), 1500) == SentenceResult::IGNORED);
    assert(feed(duplicates, rmc("075959.900"), 1600) == SentenceResult::IGNORED);
    assert(duplicates.rmc_epochs == 1);
    assert(duplicates.expire(1800));
    assert(!duplicates.state.speed_valid && !duplicates.state.valid);
    assert(!duplicates.expire(1900)); // Only a real expiration publishes a change.
    close(duplicates.state.trip_km, 0);

    Navigation midnight;
    feed(midnight, rmc("235959.900", "10", "A", "A", "311225"), 100);
    feed(midnight, rmc("000000.000", "10", "A", "A", "010126"), 220);
    close(midnight.state.trip_km, 18.52f * 0.1f / 3600);

    Navigation spikes;
    feed(spikes, rmc("080000.000"), 0);
    feed(spikes, rmc("080000.100"), 100);
    const float before = spikes.state.trip_km;
    feed(spikes, rmc("080000.200", "80"), 200);
    assert(!spikes.state.speed_valid && spikes.rejected_speeds == 1);
    feed(spikes, rmc("080000.300"), 300);
    assert(spikes.state.speed_valid);
    close(spikes.state.trip_km, before); // No integration across a rejected point.
    close(spikes.state.max_speed_kmh, 18.52f);
    feed(spikes, rmc("080000.400", "10", "V"), 400);
    feed(spikes, rmc("080100.000", "30"), 60100);
    close(spikes.state.trip_km, before); // No integration across lost fix.
    close(spikes.state.speed_kmh, 55.56f);
    spikes.reset_trip();
    feed(spikes, rmc("080100.100", "30"), 60200);
    close(spikes.state.trip_km, 0);

    Navigation stationary;
    for (unsigned i = 0; i < 50; ++i) feed(stationary, rmc(utc(i * 100).c_str(), "0.6"), i * 100);
    close(stationary.state.speed_kmh, 0);
    close(stationary.state.trip_km, 0);

    Navigation detail;
    feed(detail, "GNGGA,073028.600,2236.40101,N,11349.73472,E,1,19,0.8,14.2,M,-4.0,M,,", 0);
    assert(detail.state.details_valid && detail.state.satellites == 19);
    feed(detail, "GNGGA,073028.700,2236.40101,N,11349.73472,E,6,19,0.8,14.2,M,-4.0,M,,", 100);
    assert(!detail.state.details_valid);

    // Smoothing has the same time constant regardless of sampling frequency.
    for (unsigned hz : {1, 2, 5, 10}) {
        Navigation n;
        feed(n, rmc("000000.000", "10"), 0);
        for (unsigned i = 1; i <= hz; ++i)
            feed(n, rmc(utc(i * 1000 / hz).c_str(), "11"), i * 1000 / hz);
        close(n.state.speed_kmh, 20.372f - 1.852f * std::exp(-1.0f / 0.35f));
    }
    std::puts("GPS navigation regression checks passed");
}
