#include "system/console_clock.h"

#include <algorithm>
#include <chrono>

namespace p3fes::system {

namespace {

// Howard Hinnant's civil-date algorithms (public domain), days since 1970-01-01.
s64 days_from_civil(s64 y, unsigned m, unsigned d) {
    y -= m <= 2;
    const s64 era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<s64>(doe) - 719468;
}

void civil_from_days(s64 z, s64& y, unsigned& m, unsigned& d) {
    z += 719468;
    const s64 era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = static_cast<s64>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
}

u8 bcd(unsigned v) { return static_cast<u8>(((v / 10) << 4) | (v % 10)); }

} // namespace

DateTime date_time_from_unix(s64 unix_seconds, int offset_minutes) {
    const s64 offset = static_cast<s64>(offset_minutes) * 60;
    const s64 first = days_from_civil(0, 1, 1) * 86400;
    const s64 last = days_from_civil(65536, 1, 1) * 86400 - 1;
    const s64 local = std::clamp(unix_seconds, first - offset, last - offset) + offset;
    s64 days = local / 86400;
    s64 rest = local % 86400;
    if (rest < 0) rest += 86400, --days;
    s64 y;
    unsigned m, d;
    civil_from_days(days, y, m, d);
    DateTime t;
    t.year = static_cast<u16>(y);
    t.month = static_cast<u8>(m), t.day = static_cast<u8>(d);
    t.hour = static_cast<u8>(rest / 3600), t.minute = static_cast<u8>(rest % 3600 / 60),
    t.second = static_cast<u8>(rest % 60);
    return t;
}

s64 unix_from_date_time(const DateTime& t, int offset_minutes) {
    return days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second -
           static_cast<s64>(offset_minutes) * 60;
}

s64 host_unix_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void encode_mc_time(const DateTime& t, u8 out[8]) {
    out[0] = 0, out[1] = t.second, out[2] = t.minute, out[3] = t.hour, out[4] = t.day, out[5] = t.month;
    out[6] = static_cast<u8>(t.year & 0xFF), out[7] = static_cast<u8>(t.year >> 8);
}

DateTime decode_mc_time(const u8 in[8]) {
    DateTime t;
    t.second = in[1], t.minute = in[2], t.hour = in[3], t.day = in[4], t.month = in[5];
    t.year = static_cast<u16>(in[6] | in[7] << 8);
    return t;
}

void encode_cd_clock(const DateTime& t, u8 out[8]) {
    out[0] = 0, out[1] = bcd(t.second), out[2] = bcd(t.minute), out[3] = bcd(t.hour), out[4] = 0;
    out[5] = bcd(t.day), out[6] = bcd(t.month), out[7] = bcd(t.year % 100);
}

u32 osd_config2_word(bool clock_24h, u32 date_format, bool daylight_saving) {
    // Config2Param byte 1, bits 4-7 (PS2SDK osd_config.h).
    return (daylight_saving ? 1u << 12 : 0u) | (clock_24h ? 0u : 1u << 13) | ((date_format & 3u) << 14);
}

} // namespace p3fes::system
