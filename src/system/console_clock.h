#pragma once
// The console's clock and system configuration (DESIGN.txt section 3, "system configuration"). In play the clock is
// the host's local time in the settings' time zone; headless runs keep a fixed time so that two runs are identical.
// The game binds no clock call (knowledge/iop_services.md S-CDVD-API: no sceCdReadClock), so the one consumer is the
// time a memory card entry carries (sceMcStDateTime); the OSD configuration words are answered from the same settings.

#include "common/bytes.h"

namespace p3fes::system {

struct DateTime {
    u16 year = 2007;
    u8 month = 1, day = 1, hour = 0, minute = 0, second = 0;
    bool operator==(const DateTime&) const = default;
};

// UTC seconds since 1970 as a calendar time `offset_minutes` east of UTC (proleptic Gregorian, no leap seconds).
DateTime date_time_from_unix(s64 unix_seconds, int offset_minutes);
s64 unix_from_date_time(const DateTime& time, int offset_minutes);
s64 host_unix_seconds();

// The 8 bytes of sceMcStDateTime: reserved, second, minute, hour, day, month, year (16 bits).
void encode_mc_time(const DateTime& t, u8 out[8]);
DateTime decode_mc_time(const u8 in[8]);

// libcdvd's sceCdCLOCK: stat, second, minute, hour, pad, day, month, year, each BCD (year is the last two digits).
void encode_cd_clock(const DateTime& t, u8 out[8]);

// What the console's OSD configuration says (kernel.cpp lays ConfigParam out; ConfigParam2 is UNVERIFIED, see
// knowledge/kernel_semantics.md): the time notation and date notation of the settings.
u32 osd_config2_word(bool clock_24h, u32 date_format, bool daylight_saving);

} // namespace p3fes::system
