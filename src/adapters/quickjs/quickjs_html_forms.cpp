#include "quickjs_internal.hpp"
#include "gravity/core/spec_constants.h"
#include "gravity/url/url.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::qjs {

namespace {

/* WHATWG HTML §2.3.5 / §4.10 named specification constants (zero magic numbers). */
constexpr double kMsPerSecond = 1000.0;
constexpr double kMsPerMinute = 60000.0;
constexpr double kMsPerHour = 3600000.0;
constexpr double kMsPerDay = 86400000.0;
constexpr double kMsPerWeek = 604800000.0;
constexpr double kWeekEpochBaseMs = -259200000.0; /* WHATWG §4.10.5.1.10: 1969-12-29T00:00:00Z */
constexpr int64_t kEpochYear = 1970;
constexpr int64_t kMinCalendarYear = 1;
constexpr int64_t kMaxCalendarYear = 275760;
constexpr double kMinCalendarEpochDays = -719528.0; /* Bounds for year 0001..275760 (float-cast-overflow safe) */
constexpr double kMaxCalendarEpochDays = 100720000.0;
constexpr double kMinCalendarEpochMonths = -24000.0;
constexpr double kMaxCalendarEpochMonths = 3300000.0;
constexpr int kMonthsPerYear = 12;
constexpr int kDaysPerWeek = 7;
constexpr int kHoursPerDay = 24;
constexpr int kMinutesPerHour = 60;
constexpr int kSecondsPerMinute = 60;
constexpr int kMsPerSecondInt = 1000;
constexpr int kMaxIsoWeeksShort = 52;
constexpr int kMaxIsoWeeksLong = 53;
constexpr int kIsoThursdayDow = 4;
constexpr int kIsoWednesdayDow = 3;
constexpr int kMinYearDigits = 4;
constexpr size_t kHexColorLen = 7U;
constexpr size_t kMaxFracDigits = 3U;
constexpr double kRangeDefaultMin = 0.0;
constexpr double kRangeDefaultMax = 100.0;
constexpr double kRangeMidDivisor = 2.0;
constexpr double kDefaultStepOne = 1.0;
constexpr double kDefaultStepSecondsPerMin = 60.0;
constexpr double kStepEpsilonRatio = 1e-9;
constexpr double kMaxDecimalScaleFactor = 1e12;
constexpr int kMaxDecimalScaleDigits = 12;
constexpr size_t kMaxEmailLabelLen = 63U;
constexpr unsigned char kNonAsciiByteMin = 0x80U;
/* Thompson NFA linear-time full-match bounds for HTML §4.10.5.3.6 pattern validation (ReDoS-immune). */
constexpr size_t kMaxNfaStates = 2048U;
constexpr int kMaxNfaParseDepth = 64;
constexpr size_t kMaxNfaQuantRepeat = 256U;
constexpr size_t kAsciiTableSize = 128U;
constexpr unsigned char kAsciiMaxByte = 0x7FU;
constexpr size_t kNonCapturingGroupPrefixLen = 2U;
constexpr int kPatternLinearArity = 2;
constexpr int32_t kPatternLinearFallback = -1;
constexpr size_t kOuterHtmlStackInitCap = 32U;

/* Howard Hinnant proleptic Gregorian calendar constants (exact O(1) civil <-> epoch day). */
constexpr int64_t kGregorianEpochShiftDays = 719468;
constexpr int64_t kDaysPer400Years = 146097;
constexpr int64_t kDaysPer100Years = 36524;
constexpr int64_t kDaysPer4Years = 1460;
constexpr int64_t kDaysPerYear = 365;
constexpr int64_t kYearsPerEra = 400;
constexpr int64_t kMarchOffsetMonths = 3;
constexpr int64_t kMonthTableA = 153;
constexpr int64_t kMonthTableB = 2;
constexpr int64_t kMonthTableDiv = 5;
constexpr int64_t kEpochDayOfWeekOffset = 4; /* 1970-01-01 is Thursday (4, Mon=1..Sun=7) */
constexpr int64_t kYearsPerCentury = 100;
constexpr int64_t kYearsPerLeapCycle = 4;
constexpr size_t kMaxYearDigits = 9U;
constexpr size_t kDateMonthDaySuffixLen = 6U;
constexpr size_t kDateMonthDayDashOff = 3U;
constexpr size_t kDateDayFieldOff = 4U;
constexpr size_t kMonthSuffixLen = 3U;
constexpr size_t kWeekSuffixLen = 4U;
constexpr size_t kTimeMinOff = 3U;
constexpr size_t kTimeMinLen = 5U;
constexpr size_t kTimeSecLen = 8U;
constexpr size_t kTimeSecOff = 6U;
constexpr size_t kTimeFracOff = 9U;
constexpr int kIsoWeekJan4Day = 4;
constexpr size_t kShortFmtBufCap = 4U;
constexpr int64_t kMsPerDecisecond = 100;
constexpr int64_t kDecimalBase = 10;
constexpr int kDecimalBaseInt = 10;
constexpr uint64_t kDecimalBaseU64 = 10U;
constexpr double kDecimalBaseF64 = 10.0;
constexpr int64_t kMaxDecimalDigit = 9;
constexpr int kDecimalPrecisionDigits = 15;
constexpr size_t kMaxExponentDigits = 6U;
constexpr int kMaxSafeDec10Shift = 18;
constexpr size_t kHexColorBufCap = 8U;
constexpr unsigned kHexNibbleMask = 0xFU;
constexpr unsigned kHexNibbleShift = 4U;
constexpr uint8_t kOpaqueAlpha = 255U;
constexpr size_t kFormsPostBootReserveBytes = 72000U;
/* W3C CSS Color 4 §10.2 / §10.3 Display-P3 linear <-> sRGB linear matrix & transfer constants. */
constexpr double kP3ToSrgb00 = 1.2249401762805588;
constexpr double kP3ToSrgb01 = -0.2249401762805588;
constexpr double kP3ToSrgb10 = -0.0420569547096881;
constexpr double kP3ToSrgb11 = 1.0420569547096881;
constexpr double kP3ToSrgb20 = -0.0196375545903344;
constexpr double kP3ToSrgb21 = -0.0786360455506324;
constexpr double kP3ToSrgb22 = 1.0982736001409668;
constexpr double kSrgbInvThreshold = 0.04045;
constexpr double kSrgbInvSlope = 12.92;
constexpr double kSrgbInvOffset = 0.055;
constexpr double kSrgbInvScale = 1.055;
constexpr double kSrgbInvGamma = 2.4;
constexpr double kSrgbFwdThreshold = 0.0031308;
constexpr double kSrgbFwdScale = 1.055;
constexpr double kSrgbFwdOffset = 0.055;
constexpr double kSrgbFwdInvGamma = 1.0 / 2.4;
constexpr double kRgbChannelMaxF64 = 255.0;
constexpr double kPercentDivisor = 100.0;
constexpr size_t kDisplayP3FuncPrefixLen = 6U; /* "color(" */
constexpr size_t kMinColorSpaceArgs = 4U;      /* space r g b */
constexpr size_t kAlphaColorSpaceArgs = 6U;    /* space r g b / a */
constexpr uint8_t kSystemButtonBorderGray = 118U; /* Light-mode ButtonBorder / ActiveBorder (#767676) */

bool is_ascii_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

bool is_ascii_alpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ascii_alnum(char c) noexcept {
    return is_ascii_alpha(c) || is_ascii_digit(c);
}

bool is_html_ascii_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r';
}

std::string strip_newlines_str(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        if (c != '\r' && c != '\n') out.push_back(c);
    }
    return out;
}

std::string trim_html_ws(std::string_view sv) {
    size_t b = 0U;
    size_t e = sv.size();
    while (b < e && is_html_ascii_ws(sv[b])) ++b;
    while (e > b && is_html_ascii_ws(sv[e - 1U])) --e;
    return std::string(sv.substr(b, e - b));
}

bool is_leap_year(int64_t y) noexcept {
    return (y % kYearsPerLeapCycle == 0) &&
           ((y % kYearsPerCentury != 0) || (y % kYearsPerEra == 0));
}

int days_in_month(int64_t y, int m) noexcept {
    static constexpr int kDays[kMonthsPerYear] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (m < 1 || m > kMonthsPerYear) return 0;
    if (m == 2 && is_leap_year(y)) return kDays[1] + 1;
    return kDays[m - 1];
}

int64_t days_from_civil(int64_t y, int m, int d) noexcept {
    y -= (m <= 2) ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - (kYearsPerEra - 1)) / kYearsPerEra;
    const int64_t yoe = y - era * kYearsPerEra;
    const int64_t mp = m + (m > 2 ? -kMarchOffsetMonths : (kMonthsPerYear - kMarchOffsetMonths));
    const int64_t doy = (kMonthTableA * mp + kMonthTableB) / kMonthTableDiv + d - 1;
    const int64_t doe = yoe * kDaysPerYear + yoe / kYearsPerLeapCycle - yoe / kYearsPerCentury + doy;
    return era * kDaysPer400Years + doe - kGregorianEpochShiftDays;
}

void civil_from_days(int64_t z, int64_t& out_y, int& out_m, int& out_d) noexcept {
    z += kGregorianEpochShiftDays;
    const int64_t era = (z >= 0 ? z : z - (kDaysPer400Years - 1)) / kDaysPer400Years;
    const int64_t doe = z - era * kDaysPer400Years;
    const int64_t yoe = (doe - doe / kDaysPer4Years + doe / kDaysPer100Years - doe / (kDaysPer400Years - 1)) / kDaysPerYear;
    const int64_t y = yoe + era * kYearsPerEra;
    const int64_t doy = doe - (kDaysPerYear * yoe + yoe / kYearsPerLeapCycle - yoe / kYearsPerCentury);
    const int64_t mp = (kMonthTableDiv * doy + kMonthTableB) / kMonthTableA;
    const int d = static_cast<int>(doy - (kMonthTableA * mp + kMonthTableB) / kMonthTableDiv + 1);
    const int m = static_cast<int>(mp + (mp < (kMonthsPerYear - kMarchOffsetMonths + 1) ? kMarchOffsetMonths : -(kMonthsPerYear - kMarchOffsetMonths)));
    out_y = y + (m <= 2 ? 1 : 0);
    out_m = m;
    out_d = d;
}

/* ISO 8601 day-of-week: Monday = 1 .. Sunday = 7. */
int iso_day_of_week(int64_t epoch_days) noexcept {
    int64_t dow = (epoch_days + kEpochDayOfWeekOffset) % kDaysPerWeek;
    if (dow <= 0) dow += kDaysPerWeek;
    return static_cast<int>(dow);
}

int iso_weeks_in_year(int64_t y) noexcept {
    const int jan1_dow = iso_day_of_week(days_from_civil(y, 1, 1));
    if (jan1_dow == kIsoThursdayDow || (is_leap_year(y) && jan1_dow == kIsoWednesdayDow)) {
        return kMaxIsoWeeksLong;
    }
    return kMaxIsoWeeksShort;
}

int64_t iso_week1_monday_days(int64_t y) noexcept {
    const int64_t jan4 = days_from_civil(y, 1, kIsoWeekJan4Day);
    const int dow = iso_day_of_week(jan4);
    return jan4 - static_cast<int64_t>(dow - 1);
}

bool parse_uint_range(std::string_view sv, size_t min_digits, size_t max_digits, int64_t& out) noexcept {
    if (sv.size() < min_digits || sv.size() > max_digits) return false;
    int64_t v = 0;
    for (const char c : sv) {
        if (!is_ascii_digit(c)) return false;
        if (v > (std::numeric_limits<int64_t>::max() - kMaxDecimalDigit) / kDecimalBase) return false;
        v = v * kDecimalBase + static_cast<int64_t>(c - '0');
    }
    out = v;
    return true;
}

std::string pad_year(int64_t y) {
    std::string s = std::to_string(y);
    while (s.size() < static_cast<size_t>(kMinYearDigits)) s.insert(s.begin(), '0');
    return s;
}

std::string pad2(int v) {
    char buf[kShortFmtBufCap]{};
    buf[0] = static_cast<char>('0' + (v / kDecimalBaseInt) % kDecimalBaseInt);
    buf[1] = static_cast<char>('0' + (v % kDecimalBaseInt));
    return std::string(buf, 2U);
}

/* WHATWG HTML §2.3.4.3 valid floating-point number (strict, no leading '+' or whitespace). */
bool parse_valid_html_float(std::string_view sv, double& out) noexcept {
    if (sv.empty()) return false;
    size_t i = 0U;
    if (sv[i] == '-') {
        ++i;
        if (i >= sv.size()) return false;
    }
    bool has_int = false;
    while (i < sv.size() && is_ascii_digit(sv[i])) {
        has_int = true;
        ++i;
    }
    bool has_frac = false;
    if (i < sv.size() && sv[i] == '.') {
        ++i;
        while (i < sv.size() && is_ascii_digit(sv[i])) {
            has_frac = true;
            ++i;
        }
        if (!has_frac) return false;
    }
    if (!has_int && !has_frac) return false;
    if (i < sv.size() && (sv[i] == 'e' || sv[i] == 'E')) {
        ++i;
        if (i < sv.size() && (sv[i] == '+' || sv[i] == '-')) ++i;
        bool has_exp = false;
        while (i < sv.size() && is_ascii_digit(sv[i])) {
            has_exp = true;
            ++i;
        }
        if (!has_exp) return false;
    }
    if (i != sv.size()) return false;
    const std::string copy(sv);
    char* ep = nullptr;
    const double val = std::strtod(copy.c_str(), &ep);
    if (ep != copy.c_str() + copy.size() || !std::isfinite(val)) return false;
    out = (val == 0.0) ? 0.0 : val;
    return true;
}

/* WHATWG HTML §2.3.4.3 rules for parsing floating-point number values (allows leading whitespace & '+'). */
bool parse_html_float_lenient(std::string_view sv, double& out) noexcept {
    size_t i = 0U;
    while (i < sv.size() && is_html_ascii_ws(sv[i])) ++i;
    if (i >= sv.size()) return false;
    bool neg = false;
    if (sv[i] == '-') {
        neg = true;
        ++i;
    } else if (sv[i] == '+') {
        ++i;
    }
    if (i >= sv.size() || (!is_ascii_digit(sv[i]) && sv[i] != '.')) return false;
    const size_t num_start = i;
    bool has_digit = false;
    while (i < sv.size() && is_ascii_digit(sv[i])) {
        has_digit = true;
        ++i;
    }
    if (i < sv.size() && sv[i] == '.') {
        ++i;
        while (i < sv.size() && is_ascii_digit(sv[i])) {
            has_digit = true;
            ++i;
        }
    }
    if (!has_digit) return false;
    const size_t before_exp = i;
    if (i < sv.size() && (sv[i] == 'e' || sv[i] == 'E')) {
        size_t j = i + 1U;
        if (j < sv.size() && (sv[j] == '+' || sv[j] == '-')) ++j;
        bool has_exp = false;
        while (j < sv.size() && is_ascii_digit(sv[j])) {
            has_exp = true;
            ++j;
        }
        i = has_exp ? j : before_exp;
    }
    std::string token;
    if (neg) token.push_back('-');
    token.append(sv.substr(num_start, i - num_start));
    char* ep = nullptr;
    const double val = std::strtod(token.c_str(), &ep);
    if (ep == token.c_str() || !std::isfinite(val)) return false;
    out = (val == 0.0) ? 0.0 : val;
    return true;
}

/* WHATWG HTML §2.3.5.2 valid date string: YYYY-MM-DD (year >= 0001). */
bool parse_date_string(std::string_view sv, int64_t& out_y, int& out_m, int& out_d) noexcept {
    const size_t d1 = sv.find('-');
    if (d1 == std::string_view::npos || d1 < static_cast<size_t>(kMinYearDigits)) return false;
    if (sv.size() != d1 + kDateMonthDaySuffixLen || sv[d1 + kDateMonthDayDashOff] != '-') return false;
    int64_t y = 0, m = 0, d = 0;
    if (!parse_uint_range(sv.substr(0U, d1), static_cast<size_t>(kMinYearDigits), kMaxYearDigits, y)) return false;
    if (!parse_uint_range(sv.substr(d1 + 1U, 2U), 2U, 2U, m)) return false;
    if (!parse_uint_range(sv.substr(d1 + kDateDayFieldOff, 2U), 2U, 2U, d)) return false;
    if (y < kMinCalendarYear || m < 1 || m > kMonthsPerYear) return false;
    if (d < 1 || d > days_in_month(y, static_cast<int>(m))) return false;
    out_y = y;
    out_m = static_cast<int>(m);
    out_d = static_cast<int>(d);
    return true;
}

bool parse_month_string(std::string_view sv, int64_t& out_y, int& out_m) noexcept {
    const size_t d1 = sv.find('-');
    if (d1 == std::string_view::npos || d1 < static_cast<size_t>(kMinYearDigits)) return false;
    if (sv.size() != d1 + kMonthSuffixLen) return false;
    int64_t y = 0, m = 0;
    if (!parse_uint_range(sv.substr(0U, d1), static_cast<size_t>(kMinYearDigits), kMaxYearDigits, y)) return false;
    if (!parse_uint_range(sv.substr(d1 + 1U, 2U), 2U, 2U, m)) return false;
    if (y < kMinCalendarYear || m < 1 || m > kMonthsPerYear) return false;
    out_y = y;
    out_m = static_cast<int>(m);
    return true;
}

bool parse_week_string(std::string_view sv, int64_t& out_y, int& out_w) noexcept {
    const size_t d1 = sv.find('-');
    if (d1 == std::string_view::npos || d1 < static_cast<size_t>(kMinYearDigits)) return false;
    if (sv.size() != d1 + kWeekSuffixLen || sv[d1 + 1U] != 'W') return false;
    int64_t y = 0, w = 0;
    if (!parse_uint_range(sv.substr(0U, d1), static_cast<size_t>(kMinYearDigits), kMaxYearDigits, y)) return false;
    if (!parse_uint_range(sv.substr(d1 + 2U, 2U), 2U, 2U, w)) return false;
    if (y < kMinCalendarYear || w < 1 || w > iso_weeks_in_year(y)) return false;
    out_y = y;
    out_w = static_cast<int>(w);
    return true;
}

bool parse_time_string(std::string_view sv, int& out_h, int& out_mi, int& out_s, int& out_ms) noexcept {
    if (sv.size() < kTimeMinLen || sv[2U] != ':') return false;
    int64_t hh = 0, mm = 0, ss = 0;
    if (!parse_uint_range(sv.substr(0U, 2U), 2U, 2U, hh)) return false;
    if (!parse_uint_range(sv.substr(kTimeMinOff, 2U), 2U, 2U, mm)) return false;
    if (hh < 0 || hh >= kHoursPerDay || mm < 0 || mm >= kMinutesPerHour) return false;
    int ms = 0;
    if (sv.size() > kTimeMinLen) {
        if (sv.size() < kTimeSecLen || sv[kTimeMinLen] != ':') return false;
        if (!parse_uint_range(sv.substr(kTimeSecOff, 2U), 2U, 2U, ss)) return false;
        if (ss < 0 || ss >= kSecondsPerMinute) return false;
        if (sv.size() > kTimeSecLen) {
            if (sv[kTimeSecLen] != '.') return false;
            const std::string_view frac = sv.substr(kTimeFracOff);
            if (frac.empty() || frac.size() > kMaxFracDigits) return false;
            int64_t fv = 0;
            if (!parse_uint_range(frac, 1U, kMaxFracDigits, fv)) return false;
            if (frac.size() == 1U) fv *= kMsPerDecisecond;
            else if (frac.size() == 2U) fv *= kDecimalBase;
            ms = static_cast<int>(fv);
        }
    }
    out_h = static_cast<int>(hh);
    out_mi = static_cast<int>(mm);
    out_s = static_cast<int>(ss);
    out_ms = ms;
    return true;
}

std::string format_time_parts(int h, int mi, int s, int ms, bool minimal_seconds) {
    std::string out = pad2(h) + ":" + pad2(mi);
    if (!minimal_seconds || s != 0 || ms != 0) {
        out += ":" + pad2(s);
        if (ms != 0) {
            char fbuf[kShortFmtBufCap]{};
            fbuf[0] = static_cast<char>('0' + (ms / kMsPerDecisecond) % kDecimalBase);
            fbuf[1] = static_cast<char>('0' + (ms / kDecimalBase) % kDecimalBase);
            fbuf[2] = static_cast<char>('0' + (ms % kDecimalBase));
            size_t flen = kMaxFracDigits;
            while (flen > 1U && fbuf[flen - 1U] == '0') --flen;
            out.push_back('.');
            out.append(fbuf, flen);
        }
    }
    return out;
}

bool parse_datetime_local_string(std::string_view sv,
                                 int64_t& out_y,
                                 int& out_mo,
                                 int& out_d,
                                 int& out_h,
                                 int& out_mi,
                                 int& out_s,
                                 int& out_ms) noexcept {
    size_t sep = sv.find('T');
    if (sep == std::string_view::npos) sep = sv.find(' ');
    if (sep == std::string_view::npos) return false;
    return parse_date_string(sv.substr(0U, sep), out_y, out_mo, out_d) &&
           parse_time_string(sv.substr(sep + 1U), out_h, out_mi, out_s, out_ms);
}

std::string format_date_from_ms(double ms) {
    if (!std::isfinite(ms)) return {};
    const double days_d = std::floor(ms / kMsPerDay);
    if (days_d < kMinCalendarEpochDays || days_d > kMaxCalendarEpochDays) return {};
    const int64_t days = static_cast<int64_t>(days_d);
    int64_t y = 0;
    int m = 0, d = 0;
    civil_from_days(days, y, m, d);
    if (y < kMinCalendarYear || y > kMaxCalendarYear) return {};
    return pad_year(y) + "-" + pad2(m) + "-" + pad2(d);
}

std::string format_month_from_num(double months_val) {
    if (!std::isfinite(months_val)) return {};
    const double trunc_m = std::trunc(months_val);
    if (trunc_m < kMinCalendarEpochMonths || trunc_m > kMaxCalendarEpochMonths) return {};
    const int64_t total = static_cast<int64_t>(trunc_m);
    int64_t y = kEpochYear + (total >= 0 ? total / kMonthsPerYear : (total - (kMonthsPerYear - 1)) / kMonthsPerYear);
    int64_t m0 = total - (y - kEpochYear) * kMonthsPerYear;
    if (m0 < 0) { m0 += kMonthsPerYear; --y; }
    if (y < kMinCalendarYear || y > kMaxCalendarYear) return {};
    return pad_year(y) + "-" + pad2(static_cast<int>(m0 + 1));
}

std::string format_week_from_ms(double ms) {
    if (!std::isfinite(ms)) return {};
    const double days_d = std::floor(ms / kMsPerDay);
    if (days_d < kMinCalendarEpochDays || days_d > kMaxCalendarEpochDays) return {};
    const int64_t days = static_cast<int64_t>(days_d);
    int64_t y = 0;
    int m = 0, d = 0;
    civil_from_days(days, y, m, d);
    if (y < kMinCalendarYear || y > kMaxCalendarYear) return {};
    const int64_t thu = days + static_cast<int64_t>(kIsoThursdayDow - iso_day_of_week(days));
    int64_t iso_y = 0;
    int tm = 0, td = 0;
    civil_from_days(thu, iso_y, tm, td);
    if (iso_y < kMinCalendarYear || iso_y > kMaxCalendarYear) return {};
    const int64_t w1_mon = iso_week1_monday_days(iso_y);
    const int week_num = static_cast<int>((days - w1_mon) / kDaysPerWeek) + 1;
    if (week_num < 1 || week_num > iso_weeks_in_year(iso_y)) return {};
    return pad_year(iso_y) + "-W" + pad2(week_num);
}

std::string format_time_from_ms(double ms) {
    if (!std::isfinite(ms)) return {};
    double rem = std::fmod(std::floor(ms), kMsPerDay);
    if (rem < 0.0) rem += kMsPerDay;
    const int64_t total_ms = static_cast<int64_t>(rem);
    const int h = static_cast<int>((total_ms / static_cast<int64_t>(kMsPerHour)) % kHoursPerDay);
    const int mi = static_cast<int>((total_ms / static_cast<int64_t>(kMsPerMinute)) % kMinutesPerHour);
    const int s = static_cast<int>((total_ms / kMsPerSecondInt) % kSecondsPerMinute);
    const int frac_ms = static_cast<int>(total_ms % kMsPerSecondInt);
    return format_time_parts(h, mi, s, frac_ms, true);
}

std::string format_datetime_local_from_ms(double ms) {
    if (!std::isfinite(ms)) return {};
    const double days_d = std::floor(ms / kMsPerDay);
    if (days_d < kMinCalendarEpochDays || days_d > kMaxCalendarEpochDays) return {};
    const int64_t days = static_cast<int64_t>(days_d);
    const double time_ms = ms - static_cast<double>(days) * kMsPerDay;
    const std::string dpart = format_date_from_ms(static_cast<double>(days) * kMsPerDay);
    if (dpart.empty()) return {};
    return dpart + "T" + format_time_from_ms(time_ms);
}

std::string format_number_js(double v) {
    if (!std::isfinite(v)) return {};
    if (v == 0.0) return "0";
    std::ostringstream oss;
    oss.precision(kDecimalPrecisionDigits);
    oss << v;
    std::string s = oss.str();
    /* Normalize scientific notation exponent like e+05 -> e+5 if needed */
    const size_t epos = s.find('e');
    if (epos != std::string::npos && epos + 2U < s.size()) {
        size_t z = epos + 2U;
        while (z + 1U < s.size() && s[z] == '0') s.erase(z, 1U);
    }
    return s;
}

bool input_val_to_number(std::string_view tp, std::string_view val, double& out) noexcept {
    if (val.empty()) return false;
    if (tp == "number" || tp == "range") {
        return parse_valid_html_float(val, out);
    }
    if (tp == "date") {
        int64_t y = 0; int m = 0, d = 0;
        if (!parse_date_string(val, y, m, d)) return false;
        out = static_cast<double>(days_from_civil(y, m, d)) * kMsPerDay;
        return true;
    }
    if (tp == "month") {
        int64_t y = 0; int m = 0;
        if (!parse_month_string(val, y, m)) return false;
        out = static_cast<double>((y - kEpochYear) * kMonthsPerYear + (m - 1));
        return true;
    }
    if (tp == "week") {
        int64_t y = 0; int w = 0;
        if (!parse_week_string(val, y, w)) return false;
        const int64_t mon_days = iso_week1_monday_days(y) + static_cast<int64_t>(w - 1) * kDaysPerWeek;
        out = static_cast<double>(mon_days) * kMsPerDay;
        return true;
    }
    if (tp == "time") {
        int h = 0, mi = 0, s = 0, ms = 0;
        if (!parse_time_string(val, h, mi, s, ms)) return false;
        out = static_cast<double>(h) * kMsPerHour + static_cast<double>(mi) * kMsPerMinute +
              static_cast<double>(s) * kMsPerSecond + static_cast<double>(ms);
        return true;
    }
    if (tp == "datetime-local") {
        int64_t y = 0; int mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
        if (!parse_datetime_local_string(val, y, mo, d, h, mi, s, ms)) return false;
        out = static_cast<double>(days_from_civil(y, mo, d)) * kMsPerDay +
              static_cast<double>(h) * kMsPerHour + static_cast<double>(mi) * kMsPerMinute +
              static_cast<double>(s) * kMsPerSecond + static_cast<double>(ms);
        return true;
    }
    return false;
}

std::string number_to_input_val(std::string_view tp, double num) {
    if (!std::isfinite(num)) return {};
    if (tp == "number" || tp == "range") return format_number_js(num);
    if (tp == "date") return format_date_from_ms(num);
    if (tp == "month") return format_month_from_num(num);
    if (tp == "week") return format_week_from_ms(num);
    if (tp == "time") return format_time_from_ms(num);
    if (tp == "datetime-local") return format_datetime_local_from_ms(num);
    return {};
}

double step_scale_factor(std::string_view tp) noexcept {
    if (tp == "date") return kMsPerDay;
    if (tp == "week") return kMsPerWeek;
    if (tp == "time" || tp == "datetime-local") return kMsPerSecond;
    return kDefaultStepOne;
}

double default_step_for_type(std::string_view tp) noexcept {
    if (tp == "time" || tp == "datetime-local") return kDefaultStepSecondsPerMin;
    return kDefaultStepOne;
}

double default_step_base_for_type(std::string_view tp) noexcept {
    if (tp == "week") return kWeekEpochBaseMs;
    return 0.0;
}

/* WHATWG HTML §4.10.5.3.10 allowed value step: returns false if step == "any" or type does not support step. */
bool compute_allowed_value_step(std::string_view tp, std::string_view step_attr, bool has_step, double& out_step) noexcept {
    if (tp != "number" && tp != "range" && tp != "date" && tp != "month" &&
        tp != "week" && tp != "time" && tp != "datetime-local") {
        return false;
    }
    const double scale = step_scale_factor(tp);
    const double def_step = default_step_for_type(tp);
    if (!has_step) {
        out_step = def_step * scale;
        return true;
    }
    if (ascii_lower_str(step_attr) == "any") return false;
    double parsed = 0.0;
    if (!parse_html_float_lenient(step_attr, parsed) || parsed <= 0.0) {
        out_step = def_step * scale;
        return true;
    }
    double cand = parsed * scale;
    if (tp == "date" || tp == "month" || tp == "week") {
        cand = std::floor(parsed + 0.5) * scale;
        if (cand < scale) cand = scale;
    }
    out_step = cand;
    return true;
}

double compute_step_base(std::string_view tp,
                         std::string_view min_attr,
                         bool has_min,
                         std::string_view default_val_attr,
                         bool has_default_val) noexcept {
    double v = 0.0;
    if (has_min && input_val_to_number(tp, min_attr, v)) return v;
    if (has_default_val && input_val_to_number(tp, default_val_attr, v)) return v;
    return default_step_base_for_type(tp);
}

/* Exact decimal parsing (mantissa, exp10) for IEEE-754-drift-free stepMismatch checks. */
struct ExactDecimal {
    bool neg = false;
    uint64_t mantissa = 0U;
    int exp10 = 0;
};

bool parse_exact_decimal(std::string_view sv, ExactDecimal& out) noexcept {
    size_t i = 0U;
    while (i < sv.size() && is_html_ascii_ws(sv[i])) ++i;
    size_t e = sv.size();
    while (e > i && is_html_ascii_ws(sv[e - 1U])) --e;
    sv = sv.substr(i, e - i);
    if (sv.empty()) return false;
    i = 0U;
    bool neg = false;
    if (sv[i] == '-') { neg = true; ++i; }
    else if (sv[i] == '+') { ++i; }
    if (i >= sv.size()) return false;

    uint64_t mant = 0U;
    int exp10 = 0;
    bool seen_dot = false;
    bool has_digit = false;
    constexpr uint64_t kMantMaxSafe = 1800000000000000000ULL; /* < UINT64_MAX / 10 */
    while (i < sv.size() && sv[i] != 'e' && sv[i] != 'E') {
        if (sv[i] == '.') {
            if (seen_dot) return false;
            seen_dot = true;
            ++i;
            continue;
        }
        if (!is_ascii_digit(sv[i])) return false;
        has_digit = true;
        const uint64_t d = static_cast<uint64_t>(sv[i] - '0');
        if (mant == 0U && d == 0U) {
            if (seen_dot) --exp10;
        } else if (mant < kMantMaxSafe) {
            mant = mant * kDecimalBaseU64 + d;
            if (seen_dot) --exp10;
        } else {
            return false; /* Precision overflow: fall back to double */
        }
        ++i;
    }
    if (!has_digit) return false;
    if (i < sv.size() && (sv[i] == 'e' || sv[i] == 'E')) {
        ++i;
        bool eneg = false;
        if (i < sv.size() && sv[i] == '-') { eneg = true; ++i; }
        else if (i < sv.size() && sv[i] == '+') { ++i; }
        int64_t ev = 0;
        if (!parse_uint_range(sv.substr(i), 1U, kMaxExponentDigits, ev)) return false;
        exp10 += eneg ? -static_cast<int>(ev) : static_cast<int>(ev);
    }
    if (mant == 0U) { neg = false; exp10 = 0; }
    else {
        while (mant % kDecimalBaseU64 == 0U) { mant /= kDecimalBaseU64; ++exp10; }
    }
    out = ExactDecimal{neg, mant, exp10};
    return true;
}

/* Exact divisibility test for decimal strings: (val - base) mod step == 0 using arbitrary-power mod arithmetic. */
bool try_exact_decimal_step_aligned(std::string_view val_sv,
                                    std::string_view base_sv,
                                    std::string_view step_sv,
                                    bool& out_aligned) noexcept {
    ExactDecimal dv{}, db{}, ds{};
    if (!parse_exact_decimal(val_sv, dv) || !parse_exact_decimal(step_sv, ds) || ds.mantissa == 0U) {
        return false;
    }
    if (base_sv.empty()) {
        db = ExactDecimal{false, 0U, 0};
    } else if (!parse_exact_decimal(base_sv, db)) {
        return false;
    }
    auto pow10_mod = [](int p, uint64_t mod) noexcept -> uint64_t {
        if (mod <= 1U) return 0U;
        uint64_t res = 1U % mod;
        uint64_t base10 = kDecimalBaseU64 % mod;
        int e = p;
        while (e > 0) {
            if ((e & 1) != 0) {
                /* Overflow-safe modular multiplication via Russian peasant doubling */
                uint64_t prod = 0U, a = res, b = base10;
                while (b > 0U) {
                    if ((b & 1U) != 0U) {
                        prod = (prod >= mod - a) ? (prod - (mod - a)) : (prod + a);
                    }
                    a = (a >= mod - a) ? (a - (mod - a)) : (a + a);
                    b >>= 1U;
                }
                res = prod;
            }
            uint64_t sq = 0U, a = base10, b = base10;
            while (b > 0U) {
                if ((b & 1U) != 0U) {
                    sq = (sq >= mod - a) ? (sq - (mod - a)) : (sq + a);
                }
                a = (a >= mod - a) ? (a - (mod - a)) : (a + a);
                b >>= 1U;
            }
            base10 = sq;
            e >>= 1;
        }
        return res;
    };
    auto mul_mod = [](uint64_t a, uint64_t b, uint64_t mod) noexcept -> uint64_t {
        if (mod <= 1U) return 0U;
        a %= mod;
        uint64_t prod = 0U;
        while (b > 0U) {
            if ((b & 1U) != 0U) prod = (prod >= mod - a) ? (prod - (mod - a)) : (prod + a);
            a = (a >= mod - a) ? (a - (mod - a)) : (a + a);
            b >>= 1U;
        }
        return prod;
    };
    const int min_e = std::min({dv.exp10, db.exp10, ds.exp10});
    /* Factor out powers of 10 from step vs (val - base) by working modulo ds.mantissa * 10^(ds.exp10 - min_e).
       First check if (ds.exp10 > min_e): if so, val and base must have matching low digits modulo 10^(ds.exp10 - min_e),
       and only if ds.exp10 - min_e <= 18 do we multiply directly; if dv.exp10 < ds.exp10 or db.exp10 < ds.exp10
       with huge exponent gap and non-zero low digit, it cannot be divisible. */
    const int s_shift = ds.exp10 - min_e;
    if (s_shift > kMaxSafeDec10Shift) {
        if (dv.exp10 == min_e && db.exp10 != min_e) { out_aligned = false; return true; }
        if (db.exp10 == min_e && dv.exp10 != min_e) { out_aligned = false; return true; }
        return false;
    }
    uint64_t mod = ds.mantissa;
    for (int k = 0; k < s_shift; ++k) {
        if (mod > std::numeric_limits<uint64_t>::max() / kDecimalBaseU64) return false;
        mod *= kDecimalBaseU64;
    }
    if (mod == 0U) return false;
    const uint64_t rv_mag = mul_mod(dv.mantissa, pow10_mod(dv.exp10 - min_e, mod), mod);
    const uint64_t rb_mag = mul_mod(db.mantissa, pow10_mod(db.exp10 - min_e, mod), mod);
    const uint64_t rv = (dv.neg && rv_mag != 0U) ? (mod - rv_mag) : rv_mag;
    const uint64_t rb = (db.neg && rb_mag != 0U) ? (mod - rb_mag) : rb_mag;
    out_aligned = (rv == rb);
    return true;
}

/* Decimal-aware remainder check avoiding IEEE-754 drift (e.g. 0.3 vs step 0.1). */
bool is_step_aligned(double value, double base, double step) noexcept {
    if (!std::isfinite(value) || !std::isfinite(base) || !std::isfinite(step) || step <= 0.0) return true;
    const double diff = value - base;
    /* Find decimal scale making step near-integer when step < 1. */
    double scale = 1.0;
    for (int p = 0; p < kMaxDecimalScaleDigits; ++p) {
        const double scaled_step = step * scale;
        if (std::fabs(scaled_step - std::round(scaled_step)) <= kStepEpsilonRatio * std::max(1.0, scaled_step)) {
            break;
        }
        if (scale >= kMaxDecimalScaleFactor) break;
        scale *= kDecimalBaseF64;
    }
    const double s_diff = diff * scale;
    const double s_step = step * scale;
    const double q = std::round(s_diff / s_step);
    const double residual = std::fabs(s_diff - q * s_step);
    const double tol = kStepEpsilonRatio * std::max({1.0, std::fabs(s_diff), std::fabs(s_step)});
    return residual <= tol;
}

bool is_valid_single_email(std::string_view sv) noexcept {
    if (sv.empty()) return false;
    const size_t at = sv.find('@');
    if (at == std::string_view::npos || at == 0U || at + 1U >= sv.size()) return false;
    const std::string_view local = sv.substr(0U, at);
    const std::string_view domain = sv.substr(at + 1U);
    if (domain.find('@') != std::string_view::npos) return false;
    static constexpr std::string_view kLocalSpecial = ".!#$%&'*+/=?^_`{|}~-";
    for (const char c : local) {
        if (!is_ascii_alnum(c) && kLocalSpecial.find(c) == std::string_view::npos) return false;
    }
    size_t pos = 0U;
    while (pos <= domain.size()) {
        size_t dot = domain.find('.', pos);
        if (dot == std::string_view::npos) dot = domain.size();
        const std::string_view lbl = domain.substr(pos, dot - pos);
        if (lbl.empty() || lbl.size() > kMaxEmailLabelLen) return false;
        if (!is_ascii_alnum(lbl.front()) || !is_ascii_alnum(lbl.back())) return false;
        for (const char c : lbl) {
            if (!is_ascii_alnum(c) && c != '-') return false;
        }
        if (dot == domain.size()) break;
        pos = dot + 1U;
    }
    return true;
}

bool is_valid_html_email(std::string_view sv, bool multiple) noexcept {
    if (sv.empty()) return true;
    if (!multiple) return is_valid_single_email(sv);
    size_t pos = 0U;
    while (pos <= sv.size()) {
        size_t comma = sv.find(',', pos);
        if (comma == std::string_view::npos) comma = sv.size();
        const std::string tok = trim_html_ws(sv.substr(pos, comma - pos));
        if (!is_valid_single_email(tok)) return false;
        if (comma == sv.size()) break;
        pos = comma + 1U;
    }
    return true;
}

std::string normalize_email_domain_idna(std::string_view single) {
    const size_t at = single.find('@');
    if (at == std::string_view::npos || at + 1U >= single.size()) return std::string(single);
    const std::string_view domain = single.substr(at + 1U);
    bool has_non_ascii = false;
    for (const char c : domain) {
        if (static_cast<unsigned char>(c) >= kNonAsciiByteMin) { has_non_ascii = true; break; }
    }
    if (!has_non_ascii) return std::string(single);
    GravityOwnedBuffer ascii_buf{};
    if (gravity_url_domain_to_ascii(domain.data(), domain.size(), nullptr, &ascii_buf) == GRAVITY_OK &&
        ascii_buf.data != nullptr && ascii_buf.length > 0U) {
        std::string out;
        out.reserve(at + 1U + ascii_buf.length);
        out.append(single.substr(0U, at + 1U));
        out.append(reinterpret_cast<const char*>(ascii_buf.data), ascii_buf.length);
        gravity_owned_buffer_free(&ascii_buf);
        return out;
    }
    gravity_owned_buffer_free(&ascii_buf);
    return std::string(single);
}

double srgb_to_linear_channel(double v) noexcept {
    const double av = std::fabs(v);
    const double lin = (av <= kSrgbInvThreshold)
                           ? (av / kSrgbInvSlope)
                           : std::pow((av + kSrgbInvOffset) / kSrgbInvScale, kSrgbInvGamma);
    return (v < 0.0) ? -lin : lin;
}

double linear_to_srgb_channel(double v) noexcept {
    const double clamped = std::clamp(v, 0.0, 1.0);
    if (clamped <= kSrgbFwdThreshold) return clamped * kSrgbInvSlope;
    return kSrgbFwdScale * std::pow(clamped, kSrgbFwdInvGamma) - kSrgbFwdOffset;
}

bool parse_color_channel_token(std::string_view tok, double& out_v) noexcept {
    if (tok.empty()) return false;
    bool is_pct = false;
    if (tok.back() == '%') {
        is_pct = true;
        tok.remove_suffix(1U);
    }
    if (tok.empty()) return false;
    std::string tmp(tok);
    char* end = nullptr;
    const double v = std::strtod(tmp.c_str(), &end);
    if (end != tmp.c_str() + tmp.size() || !std::isfinite(v)) return false;
    out_v = is_pct ? (v / kPercentDivisor) : v;
    return true;
}

/* HTML <input type=color> direct Display-P3 -> linear sRGB matrix + [0,1] clamp per CSS Color 4. */
bool try_parse_display_p3_clamped_srgb(std::string_view trimmed, GravityCssColor& out_c) noexcept {
    constexpr size_t kColorFuncMinTailLen = 2U; /* at least 1 inner char + ')' */
    constexpr size_t kColorSpaceTokIdx = 0U;
    constexpr size_t kColorRTokIdx = 1U;
    constexpr size_t kColorGTokIdx = 2U;
    constexpr size_t kColorBTokIdx = 3U;
    constexpr size_t kColorSlashTokIdx = 4U;
    constexpr size_t kColorAlphaTokIdx = 5U;
    if (trimmed.size() < kDisplayP3FuncPrefixLen + kColorFuncMinTailLen || trimmed.back() != ')') return false;
    const std::string low_pfx = ascii_lower_str(trimmed.substr(0U, kDisplayP3FuncPrefixLen));
    if (low_pfx != "color(") return false;
    const std::string_view inner = trimmed.substr(kDisplayP3FuncPrefixLen, trimmed.size() - kDisplayP3FuncPrefixLen - 1U);
    std::vector<std::string_view> toks;
    size_t i = 0U;
    while (i < inner.size()) {
        while (i < inner.size() && is_html_ascii_ws(inner[i])) ++i;
        if (i >= inner.size()) break;
        if (inner[i] == '/') {
            toks.push_back(inner.substr(i, 1U));
            ++i;
            continue;
        }
        const size_t st = i;
        while (i < inner.size() && !is_html_ascii_ws(inner[i]) && inner[i] != '/') ++i;
        toks.push_back(inner.substr(st, i - st));
    }
    if (toks.size() != kMinColorSpaceArgs && toks.size() != kAlphaColorSpaceArgs) return false;
    if (ascii_lower_str(toks[kColorSpaceTokIdx]) != "display-p3") return false;
    double pr = 0.0, pg = 0.0, pb = 0.0, pa = 1.0;
    if (!parse_color_channel_token(toks[kColorRTokIdx], pr) ||
        !parse_color_channel_token(toks[kColorGTokIdx], pg) ||
        !parse_color_channel_token(toks[kColorBTokIdx], pb)) {
        return false;
    }
    if (toks.size() == kAlphaColorSpaceArgs) {
        if (toks[kColorSlashTokIdx] != "/" || !parse_color_channel_token(toks[kColorAlphaTokIdx], pa)) return false;
        pa = std::clamp(pa, 0.0, 1.0);
    }
    const double lr = srgb_to_linear_channel(pr);
    const double lg = srgb_to_linear_channel(pg);
    const double lb = srgb_to_linear_channel(pb);
    const double sr_lin = kP3ToSrgb00 * lr + kP3ToSrgb01 * lg;
    const double sg_lin = kP3ToSrgb10 * lr + kP3ToSrgb11 * lg;
    const double sb_lin = kP3ToSrgb20 * lr + kP3ToSrgb21 * lg + kP3ToSrgb22 * lb;
    if (!std::isfinite(sr_lin) || !std::isfinite(sg_lin) || !std::isfinite(sb_lin) || !std::isfinite(pa)) {
        return false;
    }
    out_c.r = static_cast<uint8_t>(std::lround(linear_to_srgb_channel(sr_lin) * kRgbChannelMaxF64));
    out_c.g = static_cast<uint8_t>(std::lround(linear_to_srgb_channel(sg_lin) * kRgbChannelMaxF64));
    out_c.b = static_cast<uint8_t>(std::lround(linear_to_srgb_channel(sb_lin) * kRgbChannelMaxF64));
    out_c.a = static_cast<uint8_t>(std::lround(pa * kRgbChannelMaxF64));
    return true;
}

/* WHATWG HTML §4.10.5.1.14 / §4.10.5 value sanitization algorithm. */
std::string sanitize_input_value_native(std::string_view tp,
                                        std::string_view raw,
                                        std::string_view min_attr,
                                        bool has_min,
                                        std::string_view max_attr,
                                        bool has_max,
                                        std::string_view step_attr,
                                        bool has_step,
                                        bool has_multiple,
                                        bool has_alpha) {
    if (tp == "text" || tp == "search" || tp == "tel" || tp == "password") {
        return strip_newlines_str(raw);
    }
    if (tp == "url") {
        return trim_html_ws(strip_newlines_str(raw));
    }
    if (tp == "email") {
        const std::string stripped = strip_newlines_str(raw);
        if (!has_multiple) return normalize_email_domain_idna(trim_html_ws(stripped));
        std::string out;
        size_t pos = 0U;
        while (pos <= stripped.size()) {
            size_t comma = stripped.find(',', pos);
            if (comma == std::string::npos) comma = stripped.size();
            if (pos > 0U) out.push_back(',');
            out.append(normalize_email_domain_idna(trim_html_ws(std::string_view(stripped).substr(pos, comma - pos))));
            if (comma == stripped.size()) break;
            pos = comma + 1U;
        }
        return out;
    }
    if (tp == "color") {
        const std::string trimmed = trim_html_ws(raw);
        if (!trimmed.empty() && trimmed.find('\0') == std::string::npos &&
            trimmed.find(';') == std::string::npos) {
            const std::string low = ascii_lower_str(trimmed);
            const bool rejected_kw =
                (low == "currentcolor" || low == "inherit" || low == "initial" ||
                 low == "unset" || low == "revert" || (!has_alpha && low == "transparent"));
            if (!rejected_kw) {
                GravityCssColor c{};
                bool parsed_ok = false;
                if (low == "activeborder" || low == "buttonborder" || low == "inactiveborder") {
                    c = GravityCssColor{kSystemButtonBorderGray, kSystemButtonBorderGray, kSystemButtonBorderGray, kOpaqueAlpha};
                    parsed_ok = true;
                } else {
                    parsed_ok =
                        try_parse_display_p3_clamped_srgb(trimmed, c) ||
                        gravity_css_parse_color(trimmed.data(), trimmed.size(), &c);
                }
                if (parsed_ok && (has_alpha || c.a == kOpaqueAlpha)) {
                    if (has_alpha) {
                        if (low.find("from ") != std::string::npos) {
                            const double rf = static_cast<double>(c.r) / kRgbChannelMaxF64;
                            const double gf = static_cast<double>(c.g) / kRgbChannelMaxF64;
                            const double bf = static_cast<double>(c.b) / kRgbChannelMaxF64;
                            if (c.a == kOpaqueAlpha) {
                                return "color(srgb " + format_number_js(rf) + " " +
                                       format_number_js(gf) + " " + format_number_js(bf) + ")";
                            }
                            const double af = static_cast<double>(c.a) / kRgbChannelMaxF64;
                            return "color(srgb " + format_number_js(rf) + " " +
                                   format_number_js(gf) + " " + format_number_js(bf) + " / " +
                                   format_number_js(af) + ")";
                        }
                        if (c.a == kOpaqueAlpha) {
                            return "rgb(" + std::to_string(c.r) + ", " +
                                   std::to_string(c.g) + ", " + std::to_string(c.b) + ")";
                        }
                        const double af = static_cast<double>(c.a) / kRgbChannelMaxF64;
                        return "rgba(" + std::to_string(c.r) + ", " +
                               std::to_string(c.g) + ", " + std::to_string(c.b) + ", " +
                               format_number_js(af) + ")";
                    }
                    static constexpr char kHex[] = "0123456789abcdef";
                    char out[kHexColorBufCap]{'#',
                                kHex[(c.r >> kHexNibbleShift) & kHexNibbleMask], kHex[c.r & kHexNibbleMask],
                                kHex[(c.g >> kHexNibbleShift) & kHexNibbleMask], kHex[c.g & kHexNibbleMask],
                                kHex[(c.b >> kHexNibbleShift) & kHexNibbleMask], kHex[c.b & kHexNibbleMask],
                                '\0'};
                    return std::string(out, kHexColorLen);
                }
            }
        }
        return has_alpha ? "rgb(0, 0, 0)" : "#000000";
    }
    if (tp == "number") {
        double v = 0.0;
        return parse_valid_html_float(raw, v) ? std::string(raw) : std::string{};
    }
    if (tp == "range") {
        double mn = kRangeDefaultMin;
        double mx = kRangeDefaultMax;
        if (has_min) { double tmp = 0.0; if (parse_valid_html_float(min_attr, tmp)) mn = tmp; }
        if (has_max) { double tmp = 0.0; if (parse_valid_html_float(max_attr, tmp)) mx = tmp; }
        if (mx < mn) mx = mn;
        double val = 0.0;
        if (!parse_valid_html_float(raw, val)) {
            val = (mx < mn) ? mn : (mn + (mx - mn) / kRangeMidDivisor);
        }
        if (val < mn) val = mn;
        if (val > mx) val = mx;
        double step = 0.0;
        if (compute_allowed_value_step(tp, step_attr, has_step, step) && step > 0.0) {
            const double base = has_min ? mn : kRangeDefaultMin;
            const double n_steps = std::floor((val - base) / step + 0.5);
            double snapped = base + n_steps * step;
            if (snapped < mn) snapped += step;
            if (snapped > mx) snapped -= step;
            if (snapped >= mn && snapped <= mx) val = snapped;
        }
        return format_number_js(val);
    }
    if (tp == "date") {
        int64_t y = 0; int m = 0, d = 0;
        return parse_date_string(raw, y, m, d) ? std::string(raw) : std::string{};
    }
    if (tp == "month") {
        int64_t y = 0; int m = 0;
        return parse_month_string(raw, y, m) ? std::string(raw) : std::string{};
    }
    if (tp == "week") {
        int64_t y = 0; int w = 0;
        return parse_week_string(raw, y, w) ? std::string(raw) : std::string{};
    }
    if (tp == "time") {
        int h = 0, mi = 0, s = 0, ms = 0;
        if (!parse_time_string(raw, h, mi, s, ms)) return {};
        return std::string(raw);
    }
    if (tp == "datetime-local") {
        int64_t y = 0; int mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
        if (!parse_datetime_local_string(raw, y, mo, d, h, mi, s, ms)) return {};
        return pad_year(y) + "-" + pad2(mo) + "-" + pad2(d) + "T" + format_time_parts(h, mi, s, ms, true);
    }
    return std::string(raw);
}

/* WHATWG HTML §4.10.5.3.10 stepUp(n) / stepDown(n). Returns 0=ok, 1=InvalidStateError. */
int compute_step_up_down_native(std::string_view tp,
                                std::string_view cur_val,
                                std::string_view default_val,
                                bool has_default_val,
                                std::string_view min_attr,
                                bool has_min,
                                std::string_view max_attr,
                                bool has_max,
                                std::string_view step_attr,
                                bool has_step,
                                double n_arg,
                                bool is_up,
                                std::string& out_val) {
    double step = 0.0;
    if (!compute_allowed_value_step(tp, step_attr, has_step, step)) {
        return 1; /* InvalidStateError */
    }
    const double base = compute_step_base(tp, min_attr, has_min, default_val, has_default_val);
    bool has_min_num = false;
    bool has_max_num = false;
    double min_num = 0.0;
    double max_num = 0.0;
    if (has_min && input_val_to_number(tp, min_attr, min_num)) has_min_num = true;
    if (has_max && input_val_to_number(tp, max_attr, max_num)) has_max_num = true;
    if (tp == "range") {
        if (!has_min_num) { has_min_num = true; min_num = kRangeDefaultMin; }
        if (!has_max_num) { has_max_num = true; max_num = kRangeDefaultMax; }
    }
    if (has_min_num && has_max_num && min_num > max_num) {
        out_val = std::string(cur_val);
        return 0;
    }

    double cur_num = 0.0;
    const bool has_cur = input_val_to_number(tp, cur_val, cur_num);
    const double dir = is_up ? 1.0 : -1.0;
    const double signed_n = dir * std::trunc(n_arg);
    double value = 0.0;

    if (!has_cur) {
        double start = 0.0;
        if (tp == "date" || tp == "datetime-local" || tp == "week" || tp == "month") {
            start = base;
        } else {
            start = 0.0;
        }
        if (signed_n > 0.0) {
            if (has_min_num && start < min_num) value = min_num;
            else value = start + signed_n * step;
        } else if (signed_n < 0.0) {
            if (has_max_num && start > max_num) value = max_num;
            else value = start + signed_n * step;
        } else {
            value = start;
        }
    } else {
        const double delta = signed_n * step;
        /* WHATWG HTML §4.10.5.3.10 step 8: do not jump back into range if already past bound in stepping direction. */
        if (delta > 0.0 && has_max_num && cur_num >= max_num) {
            out_val = std::string(cur_val);
            return 0;
        }
        if (delta < 0.0 && has_min_num && cur_num <= min_num) {
            out_val = std::string(cur_val);
            return 0;
        }
        if (!is_step_aligned(cur_num, base, step)) {
            if (delta > 0.0) {
                const double extra = std::max(0.0, std::fabs(signed_n) - 1.0);
                value = base + (std::ceil((cur_num - base) / step) + extra) * step;
            } else if (delta < 0.0) {
                const double extra = std::max(0.0, std::fabs(signed_n) - 1.0);
                value = base + (std::floor((cur_num - base) / step) - extra) * step;
            } else {
                value = cur_num;
            }
        } else {
            value = cur_num + delta;
        }
        if (delta > 0.0 && has_min_num && value < min_num) value = min_num;
        if (delta < 0.0 && has_max_num && value > max_num) value = max_num;
    }

    if (has_min_num && value < min_num) {
        if (signed_n < 0.0) {
            const double steps_above = std::ceil((min_num - base) / step - kStepEpsilonRatio);
            const double snapped = base + steps_above * step;
            if (has_cur && snapped >= cur_num) { out_val = std::string(cur_val); return 0; }
            value = snapped;
        } else {
            const double steps_above = std::ceil((min_num - base) / step - kStepEpsilonRatio);
            value = base + steps_above * step;
        }
    }
    if (has_max_num && value > max_num) {
        if (signed_n > 0.0) {
            const double steps_below = std::floor((max_num - base) / step + kStepEpsilonRatio);
            const double snapped = base + steps_below * step;
            if (has_cur && snapped <= cur_num) { out_val = std::string(cur_val); return 0; }
            value = snapped;
        } else {
            const double steps_below = std::floor((max_num - base) / step + kStepEpsilonRatio);
            value = base + steps_below * step;
        }
    }
    if ((has_min_num && value < min_num) || (has_max_num && value > max_num)) {
        out_val = std::string(cur_val);
        return 0;
    }
    /* Clean decimal rounding when step is fractional to prevent 0.30000000000000004. */
    if (tp == "number" || tp == "range") {
        double scale = 1.0;
        for (int p = 0; p < kMaxDecimalScaleDigits; ++p) {
            const double ss = step * scale;
            if (std::fabs(ss - std::round(ss)) <= kStepEpsilonRatio * std::max(1.0, ss)) break;
            if (scale >= kMaxDecimalScaleFactor) break;
            scale *= kDecimalBaseF64;
        }
        if (scale > 1.0) value = std::round(value * scale) / scale;
    }
    if (tp == "time") {
        value = std::fmod(value, kMsPerDay);
        if (value < 0.0) value += kMsPerDay;
    }
    const std::string formatted = number_to_input_val(tp, value);
    out_val = formatted.empty() ? std::string(cur_val) : formatted;
    return 0;
}

/* WHATWG HTML §4.10.16 + OpenUI rangegroup disabled check including ancestor <fieldset>/<rangegroup> first-<legend> exemption. */
bool is_form_control_actually_disabled(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT ||
        gravity_dom_node_namespace(doc, node) != GRAVITY_NS_HTML) {
        return false;
    }
    const GravityAtom ln = gravity_dom_node_local_name(doc, node);
    const GravityStrSpan ntag = gravity_dom_node_tag_name(doc, node);
    const bool is_rangegroup =
        (ntag.data != nullptr && std::string_view(ntag.data, ntag.length) == "rangegroup");
    const bool can_disable =
        (ln == GRAVITY_ATOM_BUTTON || ln == GRAVITY_ATOM_INPUT || ln == GRAVITY_ATOM_SELECT ||
         ln == GRAVITY_ATOM_TEXTAREA || ln == GRAVITY_ATOM_FIELDSET ||
         ln == GRAVITY_ATOM_OPTGROUP || ln == GRAVITY_ATOM_OPTION || is_rangegroup);
    if (!can_disable) return false;
    GravityStrSpan sp{};
    if (elem_get_attr_ci(doc, node, "disabled", &sp)) return true;
    if (ln == GRAVITY_ATOM_OPTION || ln == GRAVITY_ATOM_OPTGROUP) {
        /* WHATWG HTML §4.10.10 / customizable-select: disabled if own disabled attr,
           single enclosing <optgroup disabled>, or disabled enclosing <select>. */
        GravityNodeId optgroup_anc = GRAVITY_NODE_INVALID;
        int optgroup_depth = (ln == GRAVITY_ATOM_OPTGROUP) ? 1 : 0;
        for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
             anc != GRAVITY_NODE_INVALID;
             anc = gravity_dom_node_parent(doc, anc)) {
            if (gravity_dom_node_kind(doc, anc) != GRAVITY_NODE_ELEMENT ||
                gravity_dom_node_namespace(doc, anc) != GRAVITY_NS_HTML) {
                continue;
            }
            const GravityAtom aln = gravity_dom_node_local_name(doc, anc);
            if (aln == GRAVITY_ATOM_SELECT) {
                if (optgroup_anc != GRAVITY_NODE_INVALID && elem_get_attr_ci(doc, optgroup_anc, "disabled", &sp)) {
                    return true;
                }
                return is_form_control_actually_disabled(doc, anc);
            }
            if (aln == GRAVITY_ATOM_OPTION || aln == GRAVITY_ATOM_HR) return false;
            const GravityStrSpan atag = gravity_dom_node_tag_name(doc, anc);
            if (atag.data != nullptr && std::string_view(atag.data, atag.length) == "datalist") {
                return false;
            }
            if (aln == GRAVITY_ATOM_OPTGROUP) {
                ++optgroup_depth;
                if (optgroup_depth == 1) optgroup_anc = anc;
                else return false; /* nested optgroup does not inherit disabledness */
            }
        }
        if (optgroup_anc != GRAVITY_NODE_INVALID && elem_get_attr_ci(doc, optgroup_anc, "disabled", &sp)) {
            return true;
        }
        return false;
    }
    if (ln == GRAVITY_ATOM_FIELDSET) return false;
    /* Check ancestor <fieldset disabled> or <rangegroup disabled>, exempting descendants of its first direct <legend>. */
    GravityNodeId child_on_path = node;
    for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
         anc != GRAVITY_NODE_INVALID;
         child_on_path = anc, anc = gravity_dom_node_parent(doc, anc)) {
        if (gravity_dom_node_kind(doc, anc) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, anc) == GRAVITY_NS_HTML) {
            const GravityAtom aln = gravity_dom_node_local_name(doc, anc);
            const GravityStrSpan atag = gravity_dom_node_tag_name(doc, anc);
            const bool anc_is_grp =
                (aln == GRAVITY_ATOM_FIELDSET ||
                 (atag.data != nullptr && std::string_view(atag.data, atag.length) == "rangegroup"));
            if (anc_is_grp && elem_get_attr_ci(doc, anc, "disabled", &sp)) {
                GravityNodeId first_legend = GRAVITY_NODE_INVALID;
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, anc);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
                        gravity_dom_node_namespace(doc, ch) == GRAVITY_NS_HTML) {
                        const GravityStrSpan ch_tag = gravity_dom_node_tag_name(doc, ch);
                        if (ch_tag.data != nullptr &&
                            std::string_view(ch_tag.data, ch_tag.length) == "legend") {
                            first_legend = ch;
                            break;
                        }
                    }
                }
                if (first_legend == GRAVITY_NODE_INVALID || child_on_path != first_legend) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool has_datalist_ancestor(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
         anc != GRAVITY_NODE_INVALID;
         anc = gravity_dom_node_parent(doc, anc)) {
        if (gravity_dom_node_kind(doc, anc) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, anc) == GRAVITY_NS_HTML) {
            const GravityStrSpan anc_tag = gravity_dom_node_tag_name(doc, anc);
            if (anc_tag.data != nullptr &&
                std::string_view(anc_tag.data, anc_tag.length) == "datalist") {
                return true;
            }
        }
    }
    return false;
}

/* WHATWG HTML §4.10.10 HTMLOptionElement.text: collect descendant text excluding HTML/SVG <script>. */
std::string collect_option_text_native(const GravityDocument* doc, GravityNodeId opt_node) {
    if (doc == nullptr || opt_node == GRAVITY_NODE_INVALID) return {};
    std::string raw;
    std::vector<GravityNodeId> stk;
    auto push_children_rev = [&](GravityNodeId parent) {
        std::vector<GravityNodeId> kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, parent);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            kids.push_back(ch);
        }
        for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
    };
    push_children_rev(opt_node);
    while (!stk.empty()) {
        const GravityNodeId cur = stk.back();
        stk.pop_back();
        const GravityNodeKind k = gravity_dom_node_kind(doc, cur);
        if (k == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, cur);
            if (sp.data != nullptr && sp.length > 0U) raw.append(sp.data, sp.length);
        } else if (k == GRAVITY_NODE_ELEMENT) {
            const GravityNamespace ns = gravity_dom_node_namespace(doc, cur);
            const GravityAtom ln = gravity_dom_node_local_name(doc, cur);
            if (ln == GRAVITY_ATOM_SCRIPT && (ns == GRAVITY_NS_HTML || ns == GRAVITY_NS_SVG)) {
                continue;
            }
            if (ln == GRAVITY_ATOM_IMG && ns == GRAVITY_NS_HTML) {
                continue;
            }
            push_children_rev(cur);
        }
    }
    /* Strip leading/trailing HTML ASCII whitespace and collapse internal runs to single U+0020. */
    std::string collapsed;
    collapsed.reserve(raw.size());
    bool in_ws = false;
    size_t i = 0U;
    while (i < raw.size() && is_html_ascii_ws(raw[i])) ++i;
    size_t end = raw.size();
    while (end > i && is_html_ascii_ws(raw[end - 1U])) --end;
    for (; i < end; ++i) {
        if (is_html_ascii_ws(raw[i])) {
            if (!in_ws) {
                collapsed.push_back(' ');
                in_ws = true;
            }
        } else {
            collapsed.push_back(raw[i]);
            in_ws = false;
        }
    }
    return collapsed;
}

JSValue js_elem_get_value(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    if (gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TEXTAREA) {
        const std::string t = collect_child_text_content(doc, node);
        return JS_NewStringLen(ctx, t.data(), t.size());
    }
    GravityStrSpan val{};
    if (elem_get_attr_ci(doc, node, "value", &val) && val.data != nullptr) {
        return JS_NewStringLen(ctx, val.data, val.length);
    }
    return JS_NewString(ctx, "");
}

JSValue js_elem_set_value(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        if (gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TEXTAREA) {
            gravity_dom_set_text_content(doc, node, s.data(), s.size());
        } else {
            elem_set_attr_ci(doc, node, "value", s);
        }
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_checked(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan sp{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, "checked", &sp));
}

JSValue js_elem_set_checked(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (JS_ToBool(ctx, argv[0]) > 0) elem_set_attr_ci(doc, node, "checked", "checked");
        else elem_remove_attr_ci(doc, node, "checked");
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_disabled(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan sp{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, "disabled", &sp));
}

JSValue js_elem_set_disabled(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (JS_ToBool(ctx, argv[0]) > 0) elem_set_attr_ci(doc, node, "disabled", "");
        else elem_remove_attr_ci(doc, node, "disabled");
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

static GravityNodeId find_form_owner_for_elem(const GravityDocument* doc,
                                              GravityNodeId node,
                                              bool allow_custom) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT ||
        gravity_dom_node_namespace(doc, node) != GRAVITY_NS_HTML) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityAtom ln = gravity_dom_node_local_name(doc, node);
    if (ln == GRAVITY_ATOM_OPTION) {
        int optgroup_depth = 0;
        for (GravityNodeId p = gravity_dom_node_parent(doc, node);
             p != GRAVITY_NODE_INVALID;
             p = gravity_dom_node_parent(doc, p)) {
            if (gravity_dom_node_kind(doc, p) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_namespace(doc, p) == GRAVITY_NS_HTML) {
                const GravityAtom pln = gravity_dom_node_local_name(doc, p);
                if (pln == GRAVITY_ATOM_SELECT) return find_form_owner_for_elem(doc, p, allow_custom);
                if (pln == GRAVITY_ATOM_OPTION || pln == GRAVITY_ATOM_HR) return GRAVITY_NODE_INVALID;
                if (pln == GRAVITY_ATOM_OPTGROUP) {
                    ++optgroup_depth;
                    if (optgroup_depth > 1) return GRAVITY_NODE_INVALID;
                }
                const GravityStrSpan ptag = gravity_dom_node_tag_name(doc, p);
                if (ptag.data != nullptr && std::string_view(ptag.data, ptag.length) == "datalist") {
                    return GRAVITY_NODE_INVALID;
                }
            }
        }
        return GRAVITY_NODE_INVALID;
    }
    const GravityStrSpan node_tag = gravity_dom_node_tag_name(doc, node);
    if (node_tag.data != nullptr && std::string_view(node_tag.data, node_tag.length) == "legend") {
        const GravityNodeId p = gravity_dom_node_parent(doc, node);
        if (p != GRAVITY_NODE_INVALID && gravity_dom_node_namespace(doc, p) == GRAVITY_NS_HTML) {
            const GravityAtom pln = gravity_dom_node_local_name(doc, p);
            const GravityStrSpan ptag = gravity_dom_node_tag_name(doc, p);
            if (pln == GRAVITY_ATOM_FIELDSET ||
                (ptag.data != nullptr && std::string_view(ptag.data, ptag.length) == "rangegroup")) {
                return find_form_owner_for_elem(doc, p, allow_custom);
            }
        }
        return GRAVITY_NODE_INVALID;
    }
    bool is_ctrl =
        (ln == GRAVITY_ATOM_BUTTON || ln == GRAVITY_ATOM_INPUT || ln == GRAVITY_ATOM_SELECT ||
         ln == GRAVITY_ATOM_TEXTAREA || ln == GRAVITY_ATOM_FIELDSET || ln == GRAVITY_ATOM_OBJECT ||
         ln == GRAVITY_ATOM_OUTPUT || ln == GRAVITY_ATOM_IMG ||
         (node_tag.data != nullptr && std::string_view(node_tag.data, node_tag.length) == "rangegroup"));
    if (!is_ctrl && allow_custom) {
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, node);
        if (tsp.data != nullptr &&
            std::string_view(tsp.data, tsp.length).find('-') != std::string_view::npos) {
            is_ctrl = true;
        }
    }
    if (!is_ctrl) return GRAVITY_NODE_INVALID;
    bool skip_parser_owner = false;
    GravityStrSpan fid{};
    if (ln != GRAVITY_ATOM_IMG && elem_get_attr_ci(doc, node, "form", &fid)) {
        const GravityNodeId tree_root = gravity_dom_tree_root(doc, node);
        const GravityNodeKind rk = gravity_dom_node_kind(doc, tree_root);
        bool connected = (rk == GRAVITY_NODE_DOCUMENT);
        if (rk == GRAVITY_NODE_SHADOW_ROOT) {
            GravityNodeId cur = tree_root;
            while (cur != GRAVITY_NODE_INVALID) {
                if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_DOCUMENT) { connected = true; break; }
                const GravityNodeId host = (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_SHADOW_ROOT)
                                               ? gravity_dom_shadow_host(doc, cur)
                                               : GRAVITY_NODE_INVALID;
                cur = (host != GRAVITY_NODE_INVALID) ? host : gravity_dom_node_parent(doc, cur);
            }
        }
        if (connected) {
            if (fid.data == nullptr || fid.length == 0U) return GRAVITY_NODE_INVALID;
            const std::string_view wanted_id(fid.data, fid.length);
            std::vector<GravityNodeId> stk{tree_root};
            while (!stk.empty()) {
                const GravityNodeId cand = stk.back();
                stk.pop_back();
                if (gravity_dom_node_kind(doc, cand) == GRAVITY_NODE_ELEMENT) {
                    GravityStrSpan cid{};
                    if (gravity_dom_element_get_attr(doc, cand, GRAVITY_ATOM_ATTR_ID, &cid) &&
                        cid.data != nullptr &&
                        std::string_view(cid.data, cid.length) == wanted_id) {
                        if (gravity_dom_node_namespace(doc, cand) == GRAVITY_NS_HTML &&
                            gravity_dom_node_local_name(doc, cand) == GRAVITY_ATOM_FORM) {
                            return cand;
                        }
                        return GRAVITY_NODE_INVALID;
                    }
                }
                std::vector<GravityNodeId> kids;
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, cand);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    kids.push_back(ch);
                }
                for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
            }
            return GRAVITY_NODE_INVALID;
        }
        /* Disconnected with form attr: do not keep non-ancestor parser form owner, fall through only to ancestor <form>. */
        skip_parser_owner = true;
    }
    if (!skip_parser_owner) {
        const GravityNodeId f = gravity_dom_form_owner(doc, node);
        if (f != GRAVITY_NODE_INVALID && gravity_dom_tree_root(doc, f) == gravity_dom_tree_root(doc, node)) {
            return f;
        }
    }
    for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
         anc != GRAVITY_NODE_INVALID;
         anc = gravity_dom_node_parent(doc, anc)) {
        if (gravity_dom_node_kind(doc, anc) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, anc) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(doc, anc) == GRAVITY_ATOM_FORM) {
            return anc;
        }
    }
    return GRAVITY_NODE_INVALID;
}

JSValue js_elem_get_form(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNodeId f = find_form_owner_for_elem(doc, node, false);
    return (f != GRAVITY_NODE_INVALID) ? make_doc_node_js(ctx, doc, rc, f) : JS_NULL;
}

/* WHATWG HTML §13.2.6.4.4 HTML fragment parsing algorithm:
   <script> elements created by fragment parsing (e.g. outerHTML) MUST be marked
   already-started so they never execute recursively upon insertion. */
JSValue js_elem_set_outer_html_spec(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &doc, &rc);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeId parent = gravity_dom_node_parent(doc, node);
    if (parent == GRAVITY_NODE_INVALID) {
        return throw_dom_exception(ctx, "NoModificationAllowedError", "Element has no parent");
    }
    const std::string html = js_to_std_string(ctx, argv[0]);
    GravityNodeId tmp = GRAVITY_NODE_INVALID;
    GravityHtmlParseOptions opts = gravity_html_default_options();
    if (gravity_html_parse_fragment_utf8(
            doc, parent, html.data(), html.size(), &opts, &tmp) == GRAVITY_OK &&
        tmp != GRAVITY_NODE_INVALID) {
        std::vector<GravityNodeId> inserted;
        std::vector<GravityNodeId> walk;
        walk.reserve(kOuterHtmlStackInitCap);
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, tmp); ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            inserted.push_back(ch);
            walk.push_back(ch);
        }
        /* Mark all fragment-parsed HTML <script> elements already-started BEFORE insertion. */
        while (!walk.empty()) {
            const GravityNodeId cur = walk.back();
            walk.pop_back();
            if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_namespace(doc, cur) == GRAVITY_NS_HTML &&
                gravity_dom_node_local_name(doc, cur) == GRAVITY_ATOM_SCRIPT) {
                gravity_dom_mark_script_started(doc, cur);
                if (vm != nullptr) {
                    vm->started_scripts.insert(doc_node_key(doc, cur));
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                walk.push_back(ch);
            }
        }
        (void)gravity_dom_replace_child(doc, parent, tmp, node);
        gravity_dom_mark_dirty(doc, parent, GRAVITY_DIRTY_ALL);
        if (!rc && vm != nullptr && is_node_connected_doc(doc, parent)) {
            std::vector<GravityNodeId> up_stk;
            up_stk.reserve(inserted.size());
            for (auto it = inserted.rbegin(); it != inserted.rend(); ++it) {
                up_stk.push_back(*it);
            }
            while (!up_stk.empty()) {
                const GravityNodeId cur = up_stk.back();
                up_stk.pop_back();
                if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) {
                    upgrade_node_if_custom(vm, doc, cur);
                }
                for (GravityNodeId ch = gravity_dom_node_last_child(doc, cur);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_prev_sibling(doc, ch)) {
                    up_stk.push_back(ch);
                }
            }
        }
    }
    return JS_UNDEFINED;
}

/* Ken Thompson (1968) linear-time O(|pattern| * |input|) NFA full-match engine for HTML
   <input pattern> validation: eliminates exponential backtracking (ReDoS) on regular patterns.
   Returns: 1 = match, 0 = no match, -1 = uses non-regular/Unicode-property JS feature (fallback). */
struct ThompsonNfa {
    enum class Kind : uint8_t { Match = 0, Split, Class, AnyNoNl, AnchorStart, AnchorEnd };
    struct State {
        Kind kind = Kind::Match;
        int32_t out1 = -1;
        int32_t out2 = -1;
        std::array<uint8_t, kAsciiTableSize> cls{};
    };
    struct Frag {
        int32_t start = -1;
        std::vector<int32_t*> patch;
    };

    std::string_view pat;
    size_t pos = 0U;
    std::vector<State> states;
    bool unsupported = false;

    int32_t add_state(Kind k) {
        if (states.size() >= kMaxNfaStates) {
            unsupported = true;
            return -1;
        }
        const auto id = static_cast<int32_t>(states.size());
        states.push_back(State{k, -1, -1, {}});
        return id;
    }

    static bool is_digit_byte(unsigned char c) noexcept { return c >= '0' && c <= '9'; }
    static bool is_word_byte(unsigned char c) noexcept {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    }
    static bool is_space_byte(unsigned char c) noexcept {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    }

    bool fill_escape_class(char esc, std::array<uint8_t, kAsciiTableSize>& cls) noexcept {
        if (esc == 'd' || esc == 'D' || esc == 'w' || esc == 'W' || esc == 's' || esc == 'S') {
            const bool neg = (esc == 'D' || esc == 'W' || esc == 'S');
            for (size_t i = 0U; i < kAsciiTableSize; ++i) {
                const auto u = static_cast<unsigned char>(i);
                bool hit = false;
                if (esc == 'd' || esc == 'D') hit = is_digit_byte(u);
                else if (esc == 'w' || esc == 'W') hit = is_word_byte(u);
                else hit = is_space_byte(u);
                if (neg ? !hit : hit) cls[i] = 1U;
            }
            return true;
        }
        if (esc == 'n') { cls[static_cast<unsigned char>('\n')] = 1U; return true; }
        if (esc == 'r') { cls[static_cast<unsigned char>('\r')] = 1U; return true; }
        if (esc == 't') { cls[static_cast<unsigned char>('\t')] = 1U; return true; }
        if (esc == 'f') { cls[static_cast<unsigned char>('\f')] = 1U; return true; }
        if (esc == 'v') { cls[static_cast<unsigned char>('\v')] = 1U; return true; }
        const auto u = static_cast<unsigned char>(esc);
        if (u > kAsciiMaxByte || (esc >= '1' && esc <= '9') ||
            esc == 'p' || esc == 'P' || esc == 'u' || esc == 'x' || esc == 'c' ||
            esc == 'k' || esc == 'b' || esc == 'B' || esc == 'q') {
            unsupported = true;
            return false;
        }
        cls[u] = 1U;
        return true;
    }

    struct Sub {
        int32_t start = -1;
        std::vector<std::pair<int32_t, bool>> outs; /* (state_idx, is_out2) */
    };

    void patch_outs(const Sub& f, int32_t target) noexcept {
        for (const auto& [idx, is2] : f.outs) {
            if (idx >= 0 && static_cast<size_t>(idx) < states.size()) {
                if (is2) states[static_cast<size_t>(idx)].out2 = target;
                else states[static_cast<size_t>(idx)].out1 = target;
            }
        }
    }

    Sub clone_sub(const Sub& src) {
        if (unsupported || src.start < 0) return {};
        std::unordered_map<int32_t, int32_t> remap;
        std::vector<int32_t> stk{src.start};
        while (!stk.empty()) {
            const int32_t cur = stk.back();
            stk.pop_back();
            if (cur < 0 || remap.count(cur)) continue;
            if (states.size() >= kMaxNfaStates) { unsupported = true; return {}; }
            const auto nid = static_cast<int32_t>(states.size());
            const State orig = states[static_cast<size_t>(cur)];
            states.push_back(orig);
            remap[cur] = nid;
            if (orig.out1 >= 0) stk.push_back(orig.out1);
            if (orig.out2 >= 0) stk.push_back(orig.out2);
        }
        for (const auto& [old_id, new_id] : remap) {
            auto& st = states[static_cast<size_t>(new_id)];
            if (st.out1 >= 0 && remap.count(st.out1)) st.out1 = remap[st.out1];
            if (st.out2 >= 0 && remap.count(st.out2)) st.out2 = remap[st.out2];
        }
        Sub out{};
        out.start = remap[src.start];
        for (const auto& [old_id, is2] : src.outs) {
            if (remap.count(old_id)) out.outs.push_back({remap[old_id], is2});
        }
        return out;
    }

    Sub parse_char_class() {
        ++pos; /* consume '[' */
        bool neg = false;
        if (pos < pat.size() && pat[pos] == '^') { neg = true; ++pos; }
        std::array<uint8_t, kAsciiTableSize> cls{};
        while (pos < pat.size() && pat[pos] != ']') {
            if (pat[pos] == '[' || (pos + 1U < pat.size() &&
                ((pat[pos] == '-' && pat[pos + 1U] == '-') || (pat[pos] == '&' && pat[pos + 1U] == '&')))) {
                unsupported = true;
                return {};
            }
            int32_t single_ch = -1;
            if (pat[pos] == '\\') {
                ++pos;
                if (pos >= pat.size()) { unsupported = true; return {}; }
                const char e = pat[pos++];
                if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
                    if (!fill_escape_class(e, cls)) return {};
                    continue;
                }
                std::array<uint8_t, kAsciiTableSize> tmp{};
                if (!fill_escape_class(e, tmp)) return {};
                for (size_t i = 0U; i < kAsciiTableSize; ++i) {
                    if (tmp[i]) { single_ch = static_cast<int32_t>(i); break; }
                }
            } else {
                const auto u = static_cast<unsigned char>(pat[pos++]);
                if (u > kAsciiMaxByte) { unsupported = true; return {}; }
                single_ch = static_cast<int32_t>(u);
            }
            if (single_ch < 0) { unsupported = true; return {}; }
            if (pos + 1U < pat.size() && pat[pos] == '-' && pat[pos + 1U] != ']') {
                ++pos;
                int32_t end_ch = -1;
                if (pat[pos] == '\\') {
                    ++pos;
                    if (pos >= pat.size()) { unsupported = true; return {}; }
                    std::array<uint8_t, kAsciiTableSize> tmp{};
                    if (!fill_escape_class(pat[pos++], tmp)) return {};
                    for (size_t i = 0U; i < kAsciiTableSize; ++i) {
                        if (tmp[i]) { end_ch = static_cast<int32_t>(i); break; }
                    }
                } else {
                    const auto u = static_cast<unsigned char>(pat[pos++]);
                    if (u > kAsciiMaxByte) { unsupported = true; return {}; }
                    end_ch = static_cast<int32_t>(u);
                }
                if (end_ch < single_ch) { unsupported = true; return {}; }
                for (int32_t c = single_ch; c <= end_ch; ++c) cls[static_cast<size_t>(c)] = 1U;
            } else {
                cls[static_cast<size_t>(single_ch)] = 1U;
            }
        }
        if (pos >= pat.size() || pat[pos] != ']') { unsupported = true; return {}; }
        ++pos;
        if (neg) {
            for (size_t i = 0U; i < kAsciiTableSize; ++i) cls[i] = cls[i] ? 0U : 1U;
        }
        const int32_t sid = add_state(Kind::Class);
        if (sid < 0) return {};
        states[static_cast<size_t>(sid)].cls = cls;
        return Sub{sid, {{sid, false}}};
    }

    Sub parse_atom(int depth) {
        if (unsupported || depth > kMaxNfaParseDepth || pos >= pat.size()) {
            unsupported = true;
            return {};
        }
        const char ch = pat[pos];
        if (ch == '(') {
            ++pos;
            if (pos < pat.size() && pat[pos] == '?') {
                if (pos + 1U < pat.size() && pat[pos + 1U] == ':') {
                    pos += kNonCapturingGroupPrefixLen;
                } else {
                    unsupported = true;
                    return {};
                }
            }
            Sub inner = parse_alt(depth + 1);
            if (unsupported || pos >= pat.size() || pat[pos] != ')') {
                unsupported = true;
                return {};
            }
            ++pos;
            return inner;
        }
        if (ch == '[') return parse_char_class();
        if (ch == '.') {
            ++pos;
            const int32_t sid = add_state(Kind::AnyNoNl);
            return (sid >= 0) ? Sub{sid, {{sid, false}}} : Sub{};
        }
        if (ch == '^') {
            ++pos;
            const int32_t sid = add_state(Kind::AnchorStart);
            return (sid >= 0) ? Sub{sid, {{sid, false}}} : Sub{};
        }
        if (ch == '$') {
            ++pos;
            const int32_t sid = add_state(Kind::AnchorEnd);
            return (sid >= 0) ? Sub{sid, {{sid, false}}} : Sub{};
        }
        if (ch == '\\') {
            ++pos;
            if (pos >= pat.size()) { unsupported = true; return {}; }
            std::array<uint8_t, kAsciiTableSize> cls{};
            if (!fill_escape_class(pat[pos++], cls)) return {};
            const int32_t sid = add_state(Kind::Class);
            if (sid < 0) return {};
            states[static_cast<size_t>(sid)].cls = cls;
            return Sub{sid, {{sid, false}}};
        }
        const auto u = static_cast<unsigned char>(ch);
        if (u > kAsciiMaxByte || ch == '*' || ch == '+' || ch == '?' || ch == '{') {
            unsupported = true;
            return {};
        }
        ++pos;
        const int32_t sid = add_state(Kind::Class);
        if (sid < 0) return {};
        states[static_cast<size_t>(sid)].cls[u] = 1U;
        return Sub{sid, {{sid, false}}};
    }

    Sub parse_rep(int depth) {
        Sub f = parse_atom(depth);
        if (unsupported || f.start < 0) return f;
        while (pos < pat.size()) {
            const char q = pat[pos];
            if (q == '*' || q == '+' || q == '?') {
                ++pos;
                if (pos < pat.size() && pat[pos] == '?') ++pos;
                const int32_t sp = add_state(Kind::Split);
                if (sp < 0) return {};
                if (q == '*') {
                    states[static_cast<size_t>(sp)].out1 = f.start;
                    patch_outs(f, sp);
                    f = Sub{sp, {{sp, true}}};
                } else if (q == '+') {
                    states[static_cast<size_t>(sp)].out1 = f.start;
                    patch_outs(f, sp);
                    f = Sub{f.start, {{sp, true}}};
                } else {
                    states[static_cast<size_t>(sp)].out1 = f.start;
                    f.outs.push_back({sp, true});
                    f.start = sp;
                }
            } else if (q == '{') {
                size_t p = pos + 1U;
                size_t min_r = 0U, max_r = 0U;
                bool has_min = false, has_comma = false, has_max = false;
                while (p < pat.size() && is_digit_byte(static_cast<unsigned char>(pat[p]))) {
                    has_min = true;
                    min_r = min_r * static_cast<size_t>(kDecimalBaseU64) + static_cast<size_t>(pat[p++] - '0');
                    if (min_r > kMaxNfaQuantRepeat) { unsupported = true; return {}; }
                }
                if (p < pat.size() && pat[p] == ',') {
                    has_comma = true;
                    ++p;
                    while (p < pat.size() && is_digit_byte(static_cast<unsigned char>(pat[p]))) {
                        has_max = true;
                        max_r = max_r * static_cast<size_t>(kDecimalBaseU64) + static_cast<size_t>(pat[p++] - '0');
                        if (max_r > kMaxNfaQuantRepeat) { unsupported = true; return {}; }
                    }
                }
                if (!has_min || p >= pat.size() || pat[p] != '}') { unsupported = true; return {}; }
                pos = p + 1U;
                if (pos < pat.size() && pat[pos] == '?') ++pos;
                if (!has_comma) max_r = min_r;
                if (has_max && max_r < min_r) { unsupported = true; return {}; }
                Sub orig = f;
                Sub acc{};
                auto append_sub = [&](Sub rhs) {
                    if (acc.start < 0) acc = std::move(rhs);
                    else { patch_outs(acc, rhs.start); acc.outs = std::move(rhs.outs); }
                };
                for (size_t i = 0U; i < min_r; ++i) {
                    Sub cp = (i == 0U && !has_comma && min_r == 1U) ? orig : clone_sub(orig);
                    if (unsupported) return {};
                    append_sub(std::move(cp));
                }
                if (has_comma && !has_max) {
                    Sub tail = clone_sub(orig);
                    const int32_t sp = add_state(Kind::Split);
                    if (unsupported || sp < 0) return {};
                    states[static_cast<size_t>(sp)].out1 = tail.start;
                    patch_outs(tail, sp);
                    append_sub(Sub{sp, {{sp, true}}});
                } else if (has_max) {
                    for (size_t i = min_r; i < max_r; ++i) {
                        Sub opt = clone_sub(orig);
                        const int32_t sp = add_state(Kind::Split);
                        if (unsupported || sp < 0) return {};
                        states[static_cast<size_t>(sp)].out1 = opt.start;
                        opt.outs.push_back({sp, true});
                        opt.start = sp;
                        append_sub(std::move(opt));
                    }
                }
                if (acc.start < 0) {
                    const int32_t sp = add_state(Kind::Split);
                    if (sp < 0) return {};
                    acc = Sub{sp, {{sp, false}}};
                }
                f = std::move(acc);
            } else {
                break;
            }
        }
        return f;
    }

    Sub parse_seq(int depth) {
        Sub acc{};
        while (pos < pat.size() && pat[pos] != '|' && pat[pos] != ')') {
            Sub item = parse_rep(depth);
            if (unsupported || item.start < 0) return {};
            if (acc.start < 0) {
                acc = std::move(item);
            } else {
                patch_outs(acc, item.start);
                acc.outs = std::move(item.outs);
            }
        }
        if (acc.start < 0) {
            const int32_t sp = add_state(Kind::Split);
            if (sp < 0) return {};
            acc = Sub{sp, {{sp, false}}};
        }
        return acc;
    }

    Sub parse_alt(int depth) {
        if (depth > kMaxNfaParseDepth) { unsupported = true; return {}; }
        Sub lhs = parse_seq(depth);
        if (unsupported) return {};
        while (pos < pat.size() && pat[pos] == '|') {
            ++pos;
            Sub rhs = parse_seq(depth);
            if (unsupported) return {};
            const int32_t sp = add_state(Kind::Split);
            if (sp < 0) return {};
            states[static_cast<size_t>(sp)].out1 = lhs.start;
            states[static_cast<size_t>(sp)].out2 = rhs.start;
            lhs.start = sp;
            lhs.outs.insert(lhs.outs.end(), rhs.outs.begin(), rhs.outs.end());
        }
        return lhs;
    }

    int run(std::string_view input) {
        for (const char ch : input) {
            if (static_cast<unsigned char>(ch) > kAsciiMaxByte) return -1;
        }
        Sub root = parse_alt(0);
        if (unsupported || pos != pat.size() || root.start < 0) return -1;
        const int32_t m_id = add_state(Kind::Match);
        if (unsupported || m_id < 0) return -1;
        patch_outs(root, m_id);

        std::vector<uint32_t> vis(states.size(), 0U);
        uint32_t gen = 0U;
        std::vector<int32_t> curr;
        std::vector<int32_t> next;
        std::vector<int32_t> eps_stk;

        auto add_closure = [&](std::vector<int32_t>& dst, int32_t sid, size_t str_pos) {
            eps_stk.clear();
            eps_stk.push_back(sid);
            while (!eps_stk.empty()) {
                const int32_t s = eps_stk.back();
                eps_stk.pop_back();
                if (s < 0 || static_cast<size_t>(s) >= states.size()) continue;
                if (vis[static_cast<size_t>(s)] == gen) continue;
                vis[static_cast<size_t>(s)] = gen;
                const State& st = states[static_cast<size_t>(s)];
                if (st.kind == Kind::Split) {
                    if (st.out2 >= 0) eps_stk.push_back(st.out2);
                    if (st.out1 >= 0) eps_stk.push_back(st.out1);
                } else if (st.kind == Kind::AnchorStart) {
                    if (str_pos == 0U && st.out1 >= 0) eps_stk.push_back(st.out1);
                } else if (st.kind == Kind::AnchorEnd) {
                    if (str_pos == input.size() && st.out1 >= 0) eps_stk.push_back(st.out1);
                } else {
                    dst.push_back(s);
                }
            }
        };

        ++gen;
        add_closure(curr, root.start, 0U);
        for (size_t i = 0U; i < input.size() && !curr.empty(); ++i) {
            const auto u = static_cast<unsigned char>(input[i]);
            next.clear();
            ++gen;
            for (const int32_t s : curr) {
                const State& st = states[static_cast<size_t>(s)];
                bool ok = false;
                if (st.kind == Kind::Class) ok = (st.cls[u] != 0U);
                else if (st.kind == Kind::AnyNoNl) ok = (u != '\n' && u != '\r');
                if (ok && st.out1 >= 0) add_closure(next, st.out1, i + 1U);
            }
            curr.swap(next);
        }
        for (const int32_t s : curr) {
            if (states[static_cast<size_t>(s)].kind == Kind::Match) return 1;
        }
        return 0;
    }
};

int try_match_pattern_linear(std::string_view pat, std::string_view input) {
    ThompsonNfa nfa{};
    nfa.pat = pat;
    return nfa.run(input);
}

} /* namespace */

void register_html_forms_bindings(QuickJsVmState*,
                                  JSContext* ctx,
                                  JSValue global,
                                  JSValue el_proto) {
    def_prop(ctx, el_proto, "value", &js_elem_get_value, &js_elem_set_value);
    def_prop(ctx, el_proto, "checked", &js_elem_get_checked, &js_elem_set_checked);
    def_prop(ctx, el_proto, "disabled", &js_elem_get_disabled, &js_elem_set_disabled);
    {
        /* Preserve Element.prototype.outerHTML getter while installing WHATWG §13.2.6.4.4
           already-started fragment <script> setter. */
        JSAtom oh_atom = JS_NewAtom(ctx, "outerHTML");
        JSPropertyDescriptor desc{};
        const int has_oh = JS_GetOwnProperty(ctx, &desc, el_proto, oh_atom);
        JSValue getter = (has_oh > 0 && (desc.flags & JS_PROP_GETSET) != 0)
                             ? JS_DupValue(ctx, desc.getter)
                             : JS_UNDEFINED;
        if (has_oh > 0) {
            JS_FreeValue(ctx, desc.value);
            JS_FreeValue(ctx, desc.getter);
            JS_FreeValue(ctx, desc.setter);
        }
        JS_DefinePropertyGetSet(
            ctx, el_proto, oh_atom, getter,
            JS_NewCFunction(ctx, &js_elem_set_outer_html_spec, "outerHTML", 1),
            JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, oh_atom);
    }

    auto native_sync_checked = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            const bool dirty = !(JS_IsNull(av[1]) || JS_IsUndefined(av[1]));
            const bool chk = dirty && (JS_ToBool(c, av[1]) > 0);
            gravity_dom_set_checked_override(doc, nid, dirty, chk);
        }
        return JS_UNDEFINED;
    };

    auto native_sync_indet = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            gravity_dom_set_indeterminate(doc, nid, JS_ToBool(c, av[1]) > 0);
        }
        return JS_UNDEFINED;
    };

    auto native_get_form_owner = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NULL;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        std::shared_ptr<DetachedDocRc> rc;
        const GravityNodeId node = (v != nullptr) ? resolve_doc_node(v, av[0], &doc, &rc) : GRAVITY_NODE_INVALID;
        if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
        const GravityNodeId f = find_form_owner_for_elem(doc, node, true);
        return (f != GRAVITY_NODE_INVALID) ? make_doc_node_js(c, doc, rc, f) : JS_NULL;
    };

    auto native_is_disabled = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_FALSE;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId node = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        return JS_NewBool(c, is_form_control_actually_disabled(doc, node));
    };

    auto native_in_datalist = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_FALSE;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId node = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        return JS_NewBool(c, has_datalist_ancestor(doc, node));
    };

    auto native_option_text = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NewString(c, "");
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId node = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        const std::string t = collect_option_text_native(doc, node);
        return JS_NewStringLen(c, t.data(), t.size());
    };

    auto native_sanitize_input = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_NewString(c, "");
        const std::string tp = js_to_std_string(c, av[0]);
        const std::string raw = js_to_std_string(c, av[1]);
        const bool has_min = (ac >= 3 && !JS_IsNull(av[2]) && !JS_IsUndefined(av[2]));
        const std::string min_a = has_min ? js_to_std_string(c, av[2]) : std::string{};
        const bool has_max = (ac >= 4 && !JS_IsNull(av[3]) && !JS_IsUndefined(av[3]));
        const std::string max_a = has_max ? js_to_std_string(c, av[3]) : std::string{};
        const bool has_step = (ac >= 5 && !JS_IsNull(av[4]) && !JS_IsUndefined(av[4]));
        const std::string step_a = has_step ? js_to_std_string(c, av[4]) : std::string{};
        const bool has_mult = (ac >= 6 && JS_ToBool(c, av[5]) > 0);
        const bool has_alpha = (ac >= 7 && JS_ToBool(c, av[6]) > 0);
        const std::string out = sanitize_input_value_native(
            tp, raw, min_a, has_min, max_a, has_max, step_a, has_step, has_mult, has_alpha);
        return JS_NewStringLen(c, out.data(), out.size());
    };

    auto native_val_to_num = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_NewFloat64(c, std::numeric_limits<double>::quiet_NaN());
        const std::string tp = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        double num = 0.0;
        if (!input_val_to_number(tp, val, num)) {
            return JS_NewFloat64(c, std::numeric_limits<double>::quiet_NaN());
        }
        return JS_NewFloat64(c, num);
    };

    auto native_num_to_val = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_NewString(c, "");
        const std::string tp = js_to_std_string(c, av[0]);
        double num = 0.0;
        if (JS_ToFloat64(c, &num, av[1]) != 0 || !std::isfinite(num)) return JS_NewString(c, "");
        const std::string out = number_to_input_val(tp, num);
        return JS_NewStringLen(c, out.data(), out.size());
    };

    auto native_val_to_date_ms = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_NewFloat64(c, std::numeric_limits<double>::quiet_NaN());
        const std::string tp = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        if (tp == "month") {
            int64_t y = 0; int m = 0;
            if (!parse_month_string(val, y, m)) {
                return JS_NewFloat64(c, std::numeric_limits<double>::quiet_NaN());
            }
            return JS_NewFloat64(c, static_cast<double>(days_from_civil(y, m, 1)) * kMsPerDay);
        }
        double num = 0.0;
        if ((tp == "date" || tp == "week" || tp == "time") && input_val_to_number(tp, val, num)) {
            return JS_NewFloat64(c, num);
        }
        return JS_NewFloat64(c, std::numeric_limits<double>::quiet_NaN());
    };

    auto native_date_ms_to_val = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_NewString(c, "");
        const std::string tp = js_to_std_string(c, av[0]);
        double ms = 0.0;
        if (JS_ToFloat64(c, &ms, av[1]) != 0 || !std::isfinite(ms)) return JS_NewString(c, "");
        std::string out;
        if (tp == "date") out = format_date_from_ms(ms);
        else if (tp == "month") {
            const double days_d = std::floor(ms / kMsPerDay);
            if (days_d >= kMinCalendarEpochDays && days_d <= kMaxCalendarEpochDays) {
                const int64_t days = static_cast<int64_t>(days_d);
                int64_t y = 0; int m = 0, d = 0;
                civil_from_days(days, y, m, d);
                if (y >= kMinCalendarYear && y <= kMaxCalendarYear) out = pad_year(y) + "-" + pad2(m);
            }
        } else if (tp == "week") out = format_week_from_ms(ms);
        else if (tp == "time") out = format_time_from_ms(ms);
        return JS_NewStringLen(c, out.data(), out.size());
    };

    auto native_step_mismatch = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 5) return JS_FALSE;
        const std::string tp = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        double vnum = 0.0;
        if (!input_val_to_number(tp, val, vnum)) return JS_FALSE;
        const bool has_min = !JS_IsNull(av[2]) && !JS_IsUndefined(av[2]);
        const std::string min_a = has_min ? js_to_std_string(c, av[2]) : std::string{};
        const bool has_def = !JS_IsNull(av[3]) && !JS_IsUndefined(av[3]);
        const std::string def_a = has_def ? js_to_std_string(c, av[3]) : std::string{};
        const bool has_step = !JS_IsNull(av[4]) && !JS_IsUndefined(av[4]);
        const std::string step_a = has_step ? js_to_std_string(c, av[4]) : std::string{};
        double step = 0.0;
        if (!compute_allowed_value_step(tp, step_a, has_step, step)) return JS_FALSE;
        if (tp == "number" || tp == "range") {
            const std::string_view step_str =
                (has_step && parse_html_float_lenient(step_a, vnum) && vnum > 0.0) ? std::string_view(step_a)
                                                                                   : std::string_view("1");
            double tmp_v = 0.0;
            std::string_view base_str;
            if (has_min && parse_valid_html_float(min_a, tmp_v)) base_str = min_a;
            else if (has_def && parse_valid_html_float(def_a, tmp_v)) base_str = def_a;
            bool exact_ok = false;
            if (try_exact_decimal_step_aligned(val, base_str, step_str, exact_ok)) {
                return JS_NewBool(c, !exact_ok);
            }
            (void)input_val_to_number(tp, val, vnum);
        }
        const double base = compute_step_base(tp, min_a, has_min, def_a, has_def);
        return JS_NewBool(c, !is_step_aligned(vnum, base, step));
    };

    auto native_step_up_down = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 8) return throw_dom_exception(c, "InvalidStateError", "Invalid stepUp/stepDown call");
        const std::string tp = js_to_std_string(c, av[0]);
        const std::string cur = js_to_std_string(c, av[1]);
        const bool has_def = !JS_IsNull(av[2]) && !JS_IsUndefined(av[2]);
        const std::string def_a = has_def ? js_to_std_string(c, av[2]) : std::string{};
        const bool has_min = !JS_IsNull(av[3]) && !JS_IsUndefined(av[3]);
        const std::string min_a = has_min ? js_to_std_string(c, av[3]) : std::string{};
        const bool has_max = !JS_IsNull(av[4]) && !JS_IsUndefined(av[4]);
        const std::string max_a = has_max ? js_to_std_string(c, av[4]) : std::string{};
        const bool has_step = !JS_IsNull(av[5]) && !JS_IsUndefined(av[5]);
        const std::string step_a = has_step ? js_to_std_string(c, av[5]) : std::string{};
        double n_arg = 1.0;
        if (JS_ToFloat64(c, &n_arg, av[6]) != 0 || !std::isfinite(n_arg)) n_arg = 0.0;
        const bool is_up = JS_ToBool(c, av[7]) > 0;
        std::string out_val;
        const int rc = compute_step_up_down_native(
            tp, cur, def_a, has_def, min_a, has_min, max_a, has_max, step_a, has_step, n_arg, is_up, out_val);
        if (rc != 0) {
            return throw_dom_exception(c, "InvalidStateError", "This form control does not support stepping");
        }
        return JS_NewStringLen(c, out_val.data(), out_val.size());
    };

    auto native_valid_email = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_TRUE;
        const std::string sv = js_to_std_string(c, av[0]);
        const bool mult = (ac >= 2 && JS_ToBool(c, av[1]) > 0);
        return JS_NewBool(c, is_valid_html_email(sv, mult));
    };

    auto native_parse_html_float = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NewFloat64(c, std::numeric_limits<double>::quiet_NaN());
        const std::string sv = js_to_std_string(c, av[0]);
        const bool lenient = (ac >= 2 && JS_ToBool(c, av[1]) > 0);
        double out = 0.0;
        const bool ok = lenient ? parse_html_float_lenient(sv, out) : parse_valid_html_float(sv, out);
        return JS_NewFloat64(c, ok ? out : std::numeric_limits<double>::quiet_NaN());
    };

    auto native_form_clear_owner = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        const bool direct_move = (ac >= 2 && JS_ToBool(c, av[1]) > 0);
        auto is_ancestor_of = [](const GravityDocument* d, GravityNodeId anc, GravityNodeId desc) noexcept -> bool {
            for (GravityNodeId cur = gravity_dom_node_parent(d, desc);
                 cur != GRAVITY_NODE_INVALID;
                 cur = gravity_dom_node_parent(d, cur)) {
                if (cur == anc) return true;
            }
            return false;
        };
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID) {
            const GravityNodeId cur_root = gravity_dom_tree_root(doc, nid);
            if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML &&
                gravity_dom_node_local_name(doc, nid) == GRAVITY_ATOM_FORM) {
                /* Disassociate any element whose parser-assigned form owner is this form
                   when separated by tree root or when this form itself was moved/removed leaving non-descendants behind. */
                const size_t ncount = gravity_document_node_count(doc);
                for (size_t i = 0U; i < ncount; ++i) {
                    const GravityNodeId cand = static_cast<GravityNodeId>(i);
                    if (gravity_dom_form_owner(doc, cand) == nid &&
                        (gravity_dom_tree_root(doc, cand) != cur_root ||
                         (direct_move && !is_ancestor_of(doc, nid, cand)))) {
                        (void)gravity_dom_set_form_owner(doc, cand, GRAVITY_NODE_INVALID);
                    }
                }
            } else {
                const GravityNodeId f = gravity_dom_form_owner(doc, nid);
                if (f != GRAVITY_NODE_INVALID &&
                    (gravity_dom_tree_root(doc, f) != cur_root ||
                     (direct_move && !is_ancestor_of(doc, f, nid)))) {
                    (void)gravity_dom_set_form_owner(doc, nid, GRAVITY_NODE_INVALID);
                }
            }
        }
        return JS_UNDEFINED;
    };

    auto native_subtree_has_form_tag = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_FALSE;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId root = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_FALSE;
        auto is_form_tree_elem = [&](GravityNodeId nid) -> bool {
            if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT ||
                gravity_dom_node_namespace(doc, nid) != GRAVITY_NS_HTML) {
                return false;
            }
            const GravityAtom ln = gravity_dom_node_local_name(doc, nid);
            if (ln == GRAVITY_ATOM_FORM || ln == GRAVITY_ATOM_INPUT || ln == GRAVITY_ATOM_BUTTON ||
                ln == GRAVITY_ATOM_SELECT || ln == GRAVITY_ATOM_TEXTAREA || ln == GRAVITY_ATOM_FIELDSET ||
                ln == GRAVITY_ATOM_OBJECT || ln == GRAVITY_ATOM_OUTPUT || ln == GRAVITY_ATOM_IMG ||
                ln == GRAVITY_ATOM_OPTION || ln == GRAVITY_ATOM_OPTGROUP) {
                return true;
            }
            const GravityStrSpan sp = gravity_dom_node_tag_name(doc, nid);
            if (sp.data != nullptr) {
                const std::string_view sv(sp.data, sp.length);
                if (sv == "rangegroup" || sv == "selectedcontent") return true;
            }
            return false;
        };
        if (is_form_tree_elem(root)) return JS_TRUE;
        const GravityNodeId fc = gravity_dom_node_first_child(doc, root);
        if (fc == GRAVITY_NODE_INVALID) return JS_FALSE;
        constexpr size_t kFormWalkInitCap = 32U;
        std::vector<GravityNodeId> stk;
        stk.reserve(kFormWalkInitCap);
        for (GravityNodeId ch = fc; ch != GRAVITY_NODE_INVALID; ch = gravity_dom_node_next_sibling(doc, ch)) {
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) stk.push_back(ch);
        }
        while (!stk.empty()) {
            const GravityNodeId cur = stk.back();
            stk.pop_back();
            if (is_form_tree_elem(cur)) return JS_TRUE;
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) stk.push_back(ch);
            }
        }
        return JS_FALSE;
    };

    auto native_test_pattern_linear = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < kPatternLinearArity) return JS_NewInt32(c, kPatternLinearFallback);
        const std::string pat = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        return JS_NewInt32(c, try_match_pattern_linear(pat, val));
    };

    JS_SetPropertyStr(ctx, global, "_gravitySubtreeHasFormTag", JS_NewCFunction(ctx, native_subtree_has_form_tag, "_gravitySubtreeHasFormTag", 1));
    JS_SetPropertyStr(ctx, global, "_gravityTestPatternLinear", JS_NewCFunction(ctx, native_test_pattern_linear, "_gravityTestPatternLinear", kPatternLinearArity));
    JS_SetPropertyStr(ctx, global, "_gravityGetFormOwner", JS_NewCFunction(ctx, native_get_form_owner, "_gravityGetFormOwner", 1));
    JS_SetPropertyStr(ctx, global, "_gravityElemFormGetter", JS_NewCFunction(ctx, &js_elem_get_form, "_gravityElemFormGetter", 0));
    JS_SetPropertyStr(ctx, global, "_gravitySyncChecked", JS_NewCFunction(ctx, native_sync_checked, "_gravitySyncChecked", 2));
    JS_SetPropertyStr(ctx, global, "_gravitySyncIndet", JS_NewCFunction(ctx, native_sync_indet, "_gravitySyncIndet", 2));
    JS_SetPropertyStr(ctx, global, "_gravityFormIsDisabled", JS_NewCFunction(ctx, native_is_disabled, "_gravityFormIsDisabled", 1));
    JS_SetPropertyStr(ctx, global, "_gravityFormInDatalist", JS_NewCFunction(ctx, native_in_datalist, "_gravityFormInDatalist", 1));
    JS_SetPropertyStr(ctx, global, "_gravityOptionText", JS_NewCFunction(ctx, native_option_text, "_gravityOptionText", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySanitizeInput", JS_NewCFunction(ctx, native_sanitize_input, "_gravitySanitizeInput", 7));
    JS_SetPropertyStr(ctx, global, "_gravityInputValToNum", JS_NewCFunction(ctx, native_val_to_num, "_gravityInputValToNum", 2));
    JS_SetPropertyStr(ctx, global, "_gravityInputNumToVal", JS_NewCFunction(ctx, native_num_to_val, "_gravityInputNumToVal", 2));
    JS_SetPropertyStr(ctx, global, "_gravityInputValToDateMs", JS_NewCFunction(ctx, native_val_to_date_ms, "_gravityInputValToDateMs", 2));
    JS_SetPropertyStr(ctx, global, "_gravityInputDateMsToVal", JS_NewCFunction(ctx, native_date_ms_to_val, "_gravityInputDateMsToVal", 2));
    JS_SetPropertyStr(ctx, global, "_gravityInputStepMismatch", JS_NewCFunction(ctx, native_step_mismatch, "_gravityInputStepMismatch", 5));
    JS_SetPropertyStr(ctx, global, "_gravityInputStepUpDown", JS_NewCFunction(ctx, native_step_up_down, "_gravityInputStepUpDown", 8));
    JS_SetPropertyStr(ctx, global, "_gravityValidEmail", JS_NewCFunction(ctx, native_valid_email, "_gravityValidEmail", 2));
    JS_SetPropertyStr(ctx, global, "_gravityParseHtmlFloat", JS_NewCFunction(ctx, native_parse_html_float, "_gravityParseHtmlFloat", 2));
    JS_SetPropertyStr(ctx, global, "_gravityFormClearOwner", JS_NewCFunction(ctx, native_form_clear_owner, "_gravityFormClearOwner", 2));
    JS_SetPropertyStr(ctx, global, "_gravityFormDefInputSize", JS_NewInt32(ctx, GRAVITY_HTML_FORM_DEFAULT_INPUT_SIZE));
    JS_SetPropertyStr(ctx, global, "_gravityFormDefTaCols", JS_NewInt32(ctx, GRAVITY_HTML_FORM_DEFAULT_TEXTAREA_COLS));
    JS_SetPropertyStr(ctx, global, "_gravityFormDefTaRows", JS_NewInt32(ctx, GRAVITY_HTML_FORM_DEFAULT_TEXTAREA_ROWS));
}

/* FormData (enhanced in post-boot with full WHATWG §4.10.21.4 entry list algorithm) */
void append_html_forms_boot_formdata_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  class FormData {\n"
        "    constructor(form, submitter){\n"
        "      this._e = [];\n"
        "      if (form !== undefined) {\n"
        "        if (globalThis._gravityBuildFormData) globalThis._gravityBuildFormData(this, form, submitter);\n"
        "      }\n"
        "    }\n"
        "    append(k, v, fn){\n"
        "      if (arguments.length < 2) throw new TypeError('FormData.append requires at least 2 arguments');\n"
        "      const key = globalThis._gravityToUsv ? globalThis._gravityToUsv(String(k)) : String(k);\n"
        "      if (globalThis.Blob && v instanceof globalThis.Blob) {\n"
        "        const f = (globalThis.File && v instanceof globalThis.File && fn === undefined) ? v : (globalThis.File ? new globalThis.File([v], fn !== undefined ? String(fn) : 'blob', { type: v.type || '' }) : v);\n"
        "        this._e.push([key, f]);\n"
        "      } else {\n"
        "        const val = globalThis._gravityToUsv ? globalThis._gravityToUsv(String(v)) : String(v);\n"
        "        this._e.push([key, val]);\n"
        "      }\n"
        "    }\n"
        "    set(k, v, fn){\n"
        "      if (arguments.length < 2) throw new TypeError('FormData.set requires at least 2 arguments');\n"
        "      const key = globalThis._gravityToUsv ? globalThis._gravityToUsv(String(k)) : String(k);\n"
        "      let val;\n"
        "      if (globalThis.Blob && v instanceof globalThis.Blob) {\n"
        "        val = (globalThis.File && v instanceof globalThis.File && fn === undefined) ? v : (globalThis.File ? new globalThis.File([v], fn !== undefined ? String(fn) : 'blob', { type: v.type || '' }) : v);\n"
        "      } else {\n"
        "        val = globalThis._gravityToUsv ? globalThis._gravityToUsv(String(v)) : String(v);\n"
        "      }\n"
        "      const idx = this._e.findIndex(x => x[0] === key);\n"
        "      this._e = this._e.filter(x => x[0] !== key);\n"
        "      if (idx >= 0) this._e.splice(idx, 0, [key, val]); else this._e.push([key, val]);\n"
        "    }\n"
        "    get(k){ const s = String(k); const f = this._e.find(x => x[0] === s); return f ? f[1] : null; }\n"
        "    getAll(k){ const s = String(k); return this._e.filter(x => x[0] === s).map(x => x[1]); }\n"
        "    has(k){ const s = String(k); return this._e.some(x => x[0] === s); }\n"
        "    delete(k){ const s = String(k); this._e = this._e.filter(x => x[0] !== s); }\n"
        "    keys(){ return this._e.map(x => x[0])[Symbol.iterator](); }\n"
        "    values(){ return this._e.map(x => x[1])[Symbol.iterator](); }\n"
        "    entries(){ return this._e[Symbol.iterator](); }\n"
        "    forEach(cb, ta){ for (const [k, v] of this._e) cb.call(ta, v, k, this); }\n"
        "    [Symbol.iterator](){ return this._e[Symbol.iterator](); }\n"
        "  }\n";
    out.append(kChunk);
}

/* Kept minimal in traversal boot; full spec-compliant implementation installed cleanly in install_html_forms_post_boot. */
void append_html_forms_boot_select_option_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLSelectElement) {\n"
        "    globalThis.HTMLSelectElement.prototype.showPicker = function(){ if(globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(this, true); };\n"
        "  }\n";
    out.append(kChunk);
}

void append_html_forms_boot_form_input_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  globalThis._gravityFormsEpRef = ep;\n";
    out.append(kChunk);
}

void install_html_forms_post_boot(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr) return;
    std::string js;
    js.reserve(kFormsPostBootReserveBytes);

    /* Chunk 0: File, FileList, DataTransfer, SubmitEvent, FormDataEvent, ValidityState, RadioNodeList, HTMLFormControlsCollection, HTMLOptionsCollection */
    static constexpr std::string_view kPost0 =
        "(function(){\n"
        "  const ep = globalThis._gravityFormsEpRef || (globalThis.Element && globalThis.Element.prototype);\n"
        "  if (!ep) return;\n"
        "  const _toUsv = s => {\n"
        "    let out = '';\n"
        "    for (let i = 0; i < s.length; i++) {\n"
        "      const cu = s.charCodeAt(i);\n"
        "      if (cu >= 0xD800 && cu <= 0xDBFF) {\n"
        "        if (i + 1 < s.length) { const lo = s.charCodeAt(i + 1); if (lo >= 0xDC00 && lo <= 0xDFFF) { out += s[i] + s[i + 1]; i++; continue; } }\n"
        "        out += '\\uFFFD';\n"
        "      } else if (cu >= 0xDC00 && cu <= 0xDFFF) { out += '\\uFFFD'; }\n"
        "      else { out += s[i]; }\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  globalThis._gravityToUsv = _toUsv;\n"
        "  const _normCrlf = s => String(s).replace(/\\r\\n|\\r|\\n/g, '\\r\\n');\n"
        "  const _normLf = s => String(s).replace(/\\r\\n|\\r/g, '\\n');\n"
        "  const _isIdxProp = p => typeof p === 'string' && /^(0|[1-9]\\d*)$/.test(p) && Number(p) < 4294967295;\n"
        "  if (!globalThis.File) {\n"
        "    const BaseBlob = globalThis.Blob || class Blob { constructor(p=[], o={}){ this._parts=p; this.type=String(o&&o.type||'').toLowerCase(); this.size=0; } text(){ return Promise.resolve(''); } arrayBuffer(){ return Promise.resolve(new ArrayBuffer(0)); } };\n"
        "    class File extends BaseBlob {\n"
        "      constructor(bits, name, opts={}){\n"
        "        if (arguments.length < 2) throw new TypeError('File requires 2 arguments');\n"
        "        super(bits, opts);\n"
        "        this.name = String(name).replace(/\\//g, ':');\n"
        "        this.lastModified = (opts && opts.lastModified !== undefined) ? Number(opts.lastModified) : Date.now();\n"
        "        this.webkitRelativePath = '';\n"
        "      }\n"
        "    }\n"
        "    Object.defineProperty(File.prototype, Symbol.toStringTag, { value: 'File', configurable: true });\n"
        "    globalThis.File = File;\n"
        "  }\n"
        "  class FileList {\n"
        "    constructor(items){ if (items !== _flToken) throw new TypeError('Illegal constructor'); }\n"
        "    item(i){ const idx = Number(i) >>> 0; return idx < this.length ? this[idx] : null; }\n"
        "    [Symbol.iterator](){ let i = 0; const self = this; return { next(){ return i < self.length ? { value: self[i++], done: false } : { value: undefined, done: true }; } }; }\n"
        "  }\n"
        "  const _flToken = Symbol('FileList');\n"
        "  Object.defineProperty(FileList.prototype, Symbol.toStringTag, { value: 'FileList', configurable: true });\n"
        "  const _makeFileList = arr => {\n"
        "    const fl = Object.create(FileList.prototype);\n"
        "    const list = Array.isArray(arr) ? arr.slice() : [];\n"
        "    for (let i = 0; i < list.length; i++) Object.defineProperty(fl, i, { value: list[i], enumerable: true, configurable: true });\n"
        "    Object.defineProperty(fl, 'length', { value: list.length, enumerable: false, configurable: true });\n"
        "    return fl;\n"
        "  };\n"
        "  globalThis.FileList = FileList;\n"
        "  if (!globalThis.DataTransfer) {\n"
        "    class DataTransferItemList {\n"
        "      constructor(dt){ this._dt = dt; }\n"
        "      get length(){ return this._dt._items.length; }\n"
        "      add(data, type){\n"
        "        if (globalThis.File && data instanceof globalThis.File) { this._dt._items.push({ kind: 'file', type: data.type || '', _file: data }); return this._dt._items[this._dt._items.length - 1]; }\n"
        "        this._dt._items.push({ kind: 'string', type: String(type || ''), _data: String(data) });\n"
        "        return this._dt._items[this._dt._items.length - 1];\n"
        "      }\n"
        "      remove(i){ this._dt._items.splice(i >>> 0, 1); }\n"
        "      clear(){ this._dt._items.length = 0; }\n"
        "    }\n"
        "    class DataTransfer {\n"
        "      constructor(){\n"
        "        this._items = []; this.items = new DataTransferItemList(this); this.dropEffect = 'none'; this.effectAllowed = 'uninitialized';\n"
        "        const dt = this;\n"
        "        const getFiles = () => dt._items.filter(x => x.kind === 'file').map(x => x._file);\n"
        "        const base = Object.create(FileList.prototype);\n"
        "        this._fileList = new Proxy(base, {\n"
        "          get(t, p, r){\n"
        "            if (p === 'length') return getFiles().length;\n"
        "            if (p === 'item') return function(i){ const a = getFiles(); const idx = Number(i) >>> 0; return idx < a.length ? a[idx] : null; };\n"
        "            if (p === Symbol.iterator) return function*(){ yield* getFiles(); };\n"
        "            if (_isIdxProp(p)) { const a = getFiles(); const i = Number(p); return i < a.length ? a[i] : undefined; }\n"
        "            return Reflect.get(t, p, r);\n"
        "          },\n"
        "          has(t, p){ if (p === 'length' || p === 'item') return true; if (_isIdxProp(p)) return Number(p) < getFiles().length; return p in t; },\n"
        "          ownKeys(t){ const a = getFiles(); const ks = []; for (let i = 0; i < a.length; i++) ks.push(String(i)); for (const k of Reflect.ownKeys(t)) if (!ks.includes(k)) ks.push(k); return ks; },\n"
        "          getOwnPropertyDescriptor(t, p){ if (_isIdxProp(p)) { const a = getFiles(); const i = Number(p); if (i < a.length) return { enumerable: true, configurable: true, writable: false, value: a[i] }; } return Reflect.getOwnPropertyDescriptor(t, p); }\n"
        "        });\n"
        "      }\n"
        "      get files(){ return this._fileList; }\n"
        "      get types(){ return this._items.map(x => x.kind === 'file' ? 'Files' : x.type); }\n"
        "      setData(fmt, d){ this.items.add(String(d), String(fmt)); }\n"
        "      getData(fmt){ const f = this._items.find(x => x.kind === 'string' && x.type === String(fmt)); return f ? f._data : ''; }\n"
        "      clearData(){ this._items = this._items.filter(x => x.kind === 'file'); }\n"
        "    }\n"
        "    globalThis.DataTransfer = DataTransfer;\n"
        "  }\n"
        "  if (!globalThis.SubmitEvent) {\n"
        "    class SubmitEvent extends globalThis.Event {\n"
        "      constructor(type, init={}){\n"
        "        super(type, init);\n"
        "        const s = (init && init.submitter !== undefined) ? init.submitter : null;\n"
        "        if (s !== null && !(s instanceof globalThis.HTMLElement)) throw new TypeError('submitter must be HTMLElement or null');\n"
        "        this.submitter = s;\n"
        "      }\n"
        "    }\n"
        "    globalThis.SubmitEvent = SubmitEvent;\n"
        "  }\n"
        "  if (!globalThis.FormDataEvent) {\n"
        "    class FormDataEvent extends globalThis.Event {\n"
        "      constructor(type, init){\n"
        "        if (!init || !(init.formData instanceof globalThis.FormData)) throw new TypeError('FormDataEvent requires formData');\n"
        "        super(type, init);\n"
        "        this.formData = init.formData;\n"
        "      }\n"
        "    }\n"
        "    globalThis.FormDataEvent = FormDataEvent;\n"
        "  }\n"
        "  const _vsToken = Symbol('ValidityState');\n"
        "  const _vsEl = new WeakMap();\n"
        "  class ValidityState {\n"
        "    constructor(tok, el){ if (tok !== _vsToken) throw new TypeError('Illegal constructor'); _vsEl.set(this, el); }\n"
        "    get valueMissing(){ return !!_evalValidity(_vsEl.get(this)).valueMissing; }\n"
        "    get typeMismatch(){ return !!_evalValidity(_vsEl.get(this)).typeMismatch; }\n"
        "    get patternMismatch(){ return !!_evalValidity(_vsEl.get(this)).patternMismatch; }\n"
        "    get tooLong(){ return !!_evalValidity(_vsEl.get(this)).tooLong; }\n"
        "    get tooShort(){ return !!_evalValidity(_vsEl.get(this)).tooShort; }\n"
        "    get rangeUnderflow(){ return !!_evalValidity(_vsEl.get(this)).rangeUnderflow; }\n"
        "    get rangeOverflow(){ return !!_evalValidity(_vsEl.get(this)).rangeOverflow; }\n"
        "    get stepMismatch(){ return !!_evalValidity(_vsEl.get(this)).stepMismatch; }\n"
        "    get badInput(){ return !!_evalValidity(_vsEl.get(this)).badInput; }\n"
        "    get customError(){ return !!_evalValidity(_vsEl.get(this)).customError; }\n"
        "    get valid(){ const r = _evalValidity(_vsEl.get(this)); return !(r.valueMissing||r.typeMismatch||r.patternMismatch||r.tooLong||r.tooShort||r.rangeUnderflow||r.rangeOverflow||r.stepMismatch||r.badInput||r.customError); }\n"
        "  }\n"
        "  Object.defineProperty(ValidityState.prototype, Symbol.toStringTag, { value: 'ValidityState', configurable: true });\n"
        "  globalThis.ValidityState = ValidityState;\n"
        "  const _validityCache = new WeakMap();\n"
        "  const _getValidity = el => { let v = _validityCache.get(el); if (!v) { v = new ValidityState(_vsToken, el); _validityCache.set(el, v); } return v; };\n";
    js.append(kPost0);

    /* Chunk 1: Collections (RadioNodeList, HTMLFormControlsCollection, HTMLOptionsCollection), live NodeList helper, document.forms */
    static constexpr std::string_view kPost1 =
        "  const _rnlFetch = new WeakMap();\n"
        "  class RadioNodeList extends globalThis.NodeList {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    get value(){\n"
        "      const f = _rnlFetch.get(this); if (!f) return '';\n"
        "      const list = f();\n"
        "      for (const el of list) {\n"
        "        if (el.localName === 'input' && el.type === 'radio' && el.checked) {\n"
        "          return el.hasAttributeNS(null, 'value') ? el.getAttributeNS(null, 'value') : 'on';\n"
        "        }\n"
        "      }\n"
        "      return '';\n"
        "    }\n"
        "    set value(v){\n"
        "      const f = _rnlFetch.get(this); if (!f) return;\n"
        "      const s = String(v);\n"
        "      for (const el of f()) {\n"
        "        if (el.localName === 'input' && el.type === 'radio') {\n"
        "          const ev = el.hasAttributeNS(null, 'value') ? el.getAttributeNS(null, 'value') : 'on';\n"
        "          if (ev === s) { el.checked = true; return; }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "  Object.defineProperty(RadioNodeList.prototype, Symbol.toStringTag, { value: 'RadioNodeList', configurable: true });\n"
        "  globalThis.RadioNodeList = RadioNodeList;\n"
        "  const _makeLiveNodeList = (fetcher, proto = globalThis.NodeList.prototype) => {\n"
        "    const tgt = Object.create(proto);\n"
        "    const px = new Proxy(tgt, {\n"
        "      get(t, p, r){\n"
        "        if (p === 'length') return fetcher().length;\n"
        "        if (p === 'item') return function(i){ const a = fetcher(); const idx = Number(i) >>> 0; return idx < a.length ? a[idx] : null; };\n"
        "        if (p === Symbol.iterator || p === 'values') return function*(){ const a = fetcher(); for (let i = 0; i < a.length; i++) yield a[i]; };\n"
        "        if (p === 'keys') return function*(){ const a = fetcher(); for (let i = 0; i < a.length; i++) yield i; };\n"
        "        if (p === 'entries') return function*(){ const a = fetcher(); for (let i = 0; i < a.length; i++) yield [i, a[i]]; };\n"
        "        if (p === 'forEach') return function(cb, ta){ const a = fetcher(); for (let i = 0; i < a.length; i++) cb.call(ta, a[i], i, px); };\n"
        "        if (_isIdxProp(p)) { const a = fetcher(); const i = Number(p); return i < a.length ? a[i] : undefined; }\n"
        "        return Reflect.get(t, p, r);\n"
        "      },\n"
        "      has(t, p){ if (p === 'length' || p === 'item') return true; if (_isIdxProp(p)) return Number(p) < fetcher().length; return p in t; },\n"
        "      ownKeys(t){ const a = fetcher(); const ks = []; for (let i = 0; i < a.length; i++) ks.push(String(i)); for (const k of Reflect.ownKeys(t)) if (!ks.includes(k)) ks.push(k); return ks; },\n"
        "      getOwnPropertyDescriptor(t, p){ if (_isIdxProp(p)) { const a = fetcher(); const i = Number(p); if (i < a.length) return { enumerable: true, configurable: true, writable: false, value: a[i] }; } return Reflect.getOwnPropertyDescriptor(t, p); }\n"
        "    });\n"
        "    if (proto === RadioNodeList.prototype) _rnlFetch.set(px, fetcher);\n"
        "    return px;\n"
        "  };\n"
        "  const _fcFetch = new WeakMap();\n"
        "  const _fcRnlCache = new WeakMap();\n"
        "  class HTMLFormControlsCollection extends globalThis.HTMLCollection {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    namedItem(name){\n"
        "      const f = _fcFetch.get(this); if (!f) throw new TypeError('Illegal invocation');\n"
        "      const n = String(name); if (!n) return null;\n"
        "      const matches = f().filter(e => e.getAttributeNS(null, 'id') === n || e.getAttributeNS(null, 'name') === n);\n"
        "      if (matches.length === 0) return null;\n"
        "      if (matches.length === 1) return matches[0];\n"
        "      let cm = _fcRnlCache.get(this); if (!cm) { cm = new Map(); _fcRnlCache.set(this, cm); }\n"
        "      let rnl = cm.get(n);\n"
        "      if (!rnl) { rnl = _makeLiveNodeList(() => f().filter(e => e.getAttributeNS(null, 'id') === n || e.getAttributeNS(null, 'name') === n), RadioNodeList.prototype); cm.set(n, rnl); }\n"
        "      return rnl;\n"
        "    }\n"
        "  }\n"
        "  Object.defineProperty(HTMLFormControlsCollection.prototype, Symbol.toStringTag, { value: 'HTMLFormControlsCollection', configurable: true });\n"
        "  globalThis.HTMLFormControlsCollection = HTMLFormControlsCollection;\n"
        "  const _makeFormControlsColl = fetcher => {\n"
        "    const tgt = Object.create(HTMLFormControlsCollection.prototype);\n"
        "    const px = new Proxy(tgt, {\n"
        "      get(t, p, r){\n"
        "        if (p === 'length') return fetcher().length;\n"
        "        if (p === 'item') return function(i){ const a = fetcher(); const idx = Number(i) >>> 0; return idx < a.length ? a[idx] : null; };\n"
        "        if (p === 'namedItem') return HTMLFormControlsCollection.prototype.namedItem;\n"
        "        if (p === Symbol.iterator) return function*(){ yield* fetcher(); };\n"
        "        if (_isIdxProp(p)) { const a = fetcher(); const i = Number(p); return i < a.length ? a[i] : undefined; }\n"
        "        if (typeof p === 'string' && !(p in t)) { const m = HTMLFormControlsCollection.prototype.namedItem.call(px, p); if (m !== null) return m; }\n"
        "        return Reflect.get(t, p, r);\n"
        "      },\n"
        "      has(t, p){ if (p === 'length' || p === 'item' || p === 'namedItem') return true; if (_isIdxProp(p)) return Number(p) < fetcher().length; if (typeof p === 'string' && HTMLFormControlsCollection.prototype.namedItem.call(px, p) !== null) return true; return p in t; },\n"
        "      ownKeys(t){ const a = fetcher(); const ks = []; for (let i = 0; i < a.length; i++) ks.push(String(i)); for (const e of a){ const id=e.getAttributeNS(null,'id'); if(id&&!ks.includes(id)) ks.push(id); const nm=e.getAttributeNS(null,'name'); if(nm&&!ks.includes(nm)) ks.push(nm); } for (const k of Reflect.ownKeys(t)) if (!ks.includes(k)) ks.push(k); return ks; },\n"
        "      getOwnPropertyDescriptor(t, p){ const a = fetcher(); if (_isIdxProp(p)) { const i = Number(p); if (i < a.length) return { enumerable: true, configurable: true, writable: false, value: a[i] }; } if (typeof p === 'string' && !(p in t)) { const m = HTMLFormControlsCollection.prototype.namedItem.call(px, p); if (m !== null) return { enumerable: false, configurable: true, writable: false, value: m }; } return Reflect.getOwnPropertyDescriptor(t, p); }\n"
        "    });\n"
        "    _fcFetch.set(px, fetcher);\n"
        "    return px;\n"
        "  };\n"
        "  const _ocOwner = new WeakMap();\n"
        "  class HTMLOptionsCollection extends globalThis.HTMLCollection {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    get length(){ const s = _ocOwner.get(this); return s ? _selectOpts(s).length : 0; }\n"
        "    set length(v){ const s = _ocOwner.get(this); if (s) _setSelectLength(s, v); }\n"
        "    get selectedIndex(){ const s = _ocOwner.get(this); return s ? s.selectedIndex : -1; }\n"
        "    set selectedIndex(v){ const s = _ocOwner.get(this); if (s) s.selectedIndex = v; }\n"
        "    add(el, before=null){ const s = _ocOwner.get(this); if (!s) throw new TypeError('Illegal invocation'); _selectAdd(s, el, before); }\n"
        "    remove(idx){ const s = _ocOwner.get(this); if (!s) throw new TypeError('Illegal invocation'); _selectRemove(s, idx); }\n"
        "    item(i){ const s = _ocOwner.get(this); if (!s) throw new TypeError('Illegal invocation'); const a = _selectOpts(s); const idx = Number(i) >>> 0; return idx < a.length ? a[idx] : null; }\n"
        "    namedItem(name){ const s = _ocOwner.get(this); if (!s) throw new TypeError('Illegal invocation'); const n = String(name); if (!n) return null; for (const o of _selectOpts(s)) { if (o.getAttributeNS(null,'id') === n || o.getAttributeNS(null,'name') === n) return o; } return null; }\n"
        "  }\n"
        "  Object.defineProperty(HTMLOptionsCollection.prototype, Symbol.toStringTag, { value: 'HTMLOptionsCollection', configurable: true });\n"
        "  globalThis.HTMLOptionsCollection = HTMLOptionsCollection;\n"
        "  const _makeOptionsColl = sel => {\n"
        "    const tgt = Object.create(HTMLOptionsCollection.prototype);\n"
        "    const px = new Proxy(tgt, {\n"
        "      get(t, p, r){\n"
        "        if (p === Symbol.iterator) return function*(){ yield* _selectOpts(sel); };\n"
        "        if (_isIdxProp(p)) { const a = _selectOpts(sel); const i = Number(p); return i < a.length ? a[i] : undefined; }\n"
        "        if (typeof p === 'string' && !(p in t)) { const m = HTMLOptionsCollection.prototype.namedItem.call(px, p); if (m !== null) return m; }\n"
        "        return Reflect.get(t, p, px);\n"
        "      },\n"
        "      set(t, p, v, r){\n"
        "        if (_isIdxProp(p)) { _setSelectIndexed(sel, Number(p), v); return true; }\n"
        "        return Reflect.set(t, p, v, px);\n"
        "      },\n"
        "      has(t, p){ if (_isIdxProp(p)) return Number(p) < _selectOpts(sel).length; if (typeof p === 'string' && !(p in t) && HTMLOptionsCollection.prototype.namedItem.call(px, p) !== null) return true; return p in t; },\n"
        "      ownKeys(t){ const a = _selectOpts(sel); const ks = []; for (let i = 0; i < a.length; i++) ks.push(String(i)); for (const o of a){ const id=o.getAttributeNS(null,'id'); if(id&&!ks.includes(id)) ks.push(id); const nm=o.getAttributeNS(null,'name'); if(nm&&!ks.includes(nm)) ks.push(nm); } for (const k of Reflect.ownKeys(t)) if (!ks.includes(k)) ks.push(k); return ks; },\n"
        "      getOwnPropertyDescriptor(t, p){ const a = _selectOpts(sel); if (_isIdxProp(p)) { const i = Number(p); if (i < a.length) return { enumerable: true, configurable: true, writable: true, value: a[i] }; } if (typeof p === 'string' && !(p in t)) { const m = HTMLOptionsCollection.prototype.namedItem.call(px, p); if (m !== null) return { enumerable: false, configurable: true, writable: false, value: m }; } return Reflect.getOwnPropertyDescriptor(t, p); }\n"
        "    });\n"
        "    _ocOwner.set(px, sel);\n"
        "    return px;\n"
        "  };\n"
        "  const _makeSimpleHtmlColl = fetcher => {\n"
        "    const tgt = Object.create(globalThis.HTMLCollection.prototype);\n"
        "    const named = n => { if (!n) return null; const a = fetcher(); for (const e of a) if (e.getAttributeNS(null,'id') === n) return e; for (const e of a) if (e.getAttributeNS(null,'name') === n) return e; return null; };\n"
        "    return new Proxy(tgt, {\n"
        "      get(t, p, r){\n"
        "        if (p === 'length') return fetcher().length;\n"
        "        if (p === 'item') return function(i){ const a = fetcher(); const idx = Number(i) >>> 0; return idx < a.length ? a[idx] : null; };\n"
        "        if (p === 'namedItem') return function(n){ return named(String(n)); };\n"
        "        if (p === Symbol.iterator) return function*(){ yield* fetcher(); };\n"
        "        if (_isIdxProp(p)) { const a = fetcher(); const i = Number(p); return i < a.length ? a[i] : undefined; }\n"
        "        if (typeof p === 'string' && !(p in t)) { const m = named(p); if (m !== null) return m; }\n"
        "        return Reflect.get(t, p, r);\n"
        "      },\n"
        "      has(t, p){ if (p==='length'||p==='item'||p==='namedItem') return true; if (_isIdxProp(p)) return Number(p) < fetcher().length; if (typeof p === 'string' && named(p) !== null) return true; return p in t; }\n"
        "    });\n"
        "  };\n"
        "  const _docFormsCache = new WeakMap();\n"
        "  const _installDocForms = proto => {\n"
        "    if (!proto) return;\n"
        "    Object.defineProperty(proto, 'forms', {\n"
        "      get(){ let c = _docFormsCache.get(this); if (!c) { const d = this; c = _makeSimpleHtmlColl(() => d.querySelectorAll ? Array.from(d.querySelectorAll('form')).filter(e => e.namespaceURI === 'http://www.w3.org/1999/xhtml') : []); _docFormsCache.set(this, c); } return c; },\n"
        "      configurable: true\n"
        "    });\n"
        "  };\n"
        "  _installDocForms(globalThis.Document && globalThis.Document.prototype);\n"
        "  _installDocForms(globalThis.document);\n";
    js.append(kPost1);

    /* Chunk 2: Input state, value modes, type-change algorithm, sanitization, valueAsNumber/Date, stepUp/Down, selection, files */
    static constexpr std::string_view kPost2 =
        "  const _KNOWN_INPUT_TYPES = new Set(['hidden','text','search','tel','url','email','password','date','month','week','time','datetime-local','number','range','color','checkbox','radio','file','submit','image','reset','button']);\n"
        "  const _VALUE_MODE_VALUE = new Set(['text','search','tel','url','email','password','date','month','week','time','datetime-local','number','range','color']);\n"
        "  const _VALUE_MODE_DEFAULT_ON = new Set(['checkbox','radio']);\n"
        "  const _SELECTION_TYPES = new Set(['text','search','url','tel','password']);\n"
        "  const _NUMERIC_TYPES = new Set(['date','month','week','time','datetime-local','number','range']);\n"
        "  const _DATE_TYPES = new Set(['date','month','week','time']);\n"
        "  const _BARRED_INPUT_TYPES = new Set(['hidden','reset','button']);\n"
        "  const _PATTERN_TYPES = new Set(['text','search','tel','url','email','password']);\n"
        "  const _LEN_TYPES = new Set(['text','search','tel','url','email','password']);\n"
        "  const _REQUIRED_INPUT_TYPES = new Set(['text','search','url','tel','email','password','date','month','week','time','datetime-local','number','checkbox','radio','file']);\n"
        "  const _customMsg = new WeakMap();\n"
        "  const _inputState = new WeakMap();\n"
        "  const _taState = new WeakMap();\n"
        "  const _optState = new WeakMap();\n"
        "  const _selCache = new WeakMap();\n"
        "  const _formElemsCache = new WeakMap();\n"
        "  const _fsElemsCache = new WeakMap();\n"
        "  const _labelsCache = new WeakMap();\n"
        "  const _dlOptsCache = new WeakMap();\n"
        "  const _asciiLower = s => String(s || '').replace(/[A-Z]/g, c => String.fromCharCode(c.charCodeAt(0) + 32));\n"
        "  const _normInputType = raw => { const s = _asciiLower(raw); return _KNOWN_INPUT_TYPES.has(s) ? s : 'text'; };\n"
        "  const _AC_NORMAL = new Set(['name','honorific-prefix','given-name','additional-name','family-name','honorific-suffix','nickname','username','new-password','current-password','one-time-code','organization-title','organization','street-address','address-line1','address-line2','address-line3','address-level4','address-level3','address-level2','address-level1','country','country-name','postal-code','cc-name','cc-given-name','cc-additional-name','cc-family-name','cc-number','cc-exp','cc-exp-month','cc-exp-year','cc-csc','cc-type','transaction-currency','transaction-amount','language','bday','bday-day','bday-month','bday-year','sex','url','photo']);\n"
        "  const _AC_CONTACT = new Set(['tel','tel-country-code','tel-national','tel-area-code','tel-local','tel-local-prefix','tel-local-suffix','tel-extension','email','impp']);\n"
        "  const _AC_CONTACT_TYPE = new Set(['home','work','mobile','fax','pager']);\n"
        "  const _parseAutofill = (raw, isAnchor=false) => {\n"
        "    if (raw === null || raw === undefined) return '';\n"
        "    const toks = String(raw).trim().split(/[ \\t\\n\\f\\r]+/).filter(Boolean).map(_asciiLower);\n"
        "    if (toks.length === 0) return '';\n"
        "    if (toks.length === 1 && (toks[0] === 'on' || toks[0] === 'off')) return isAnchor ? '' : toks[0];\n"
        "    let idx = toks.length - 1;\n"
        "    let cred = '';\n"
        "    if (toks[idx] === 'webauthn') { cred = 'webauthn'; idx--; }\n"
        "    if (idx < 0) return cred;\n"
        "    const field = toks[idx];\n"
        "    let isContact = false;\n"
        "    if (_AC_CONTACT.has(field)) isContact = true;\n"
        "    else if (!_AC_NORMAL.has(field)) return '';\n"
        "    idx--;\n"
        "    const out = [field];\n"
        "    if (cred) out.push(cred);\n"
        "    if (isContact && idx >= 0 && _AC_CONTACT_TYPE.has(toks[idx])) { out.unshift(toks[idx]); idx--; }\n"
        "    if (idx >= 0 && (toks[idx] === 'shipping' || toks[idx] === 'billing')) { out.unshift(toks[idx]); idx--; }\n"
        "    if (idx >= 0 && toks[idx].startsWith('section-') && toks[idx].length > 8) { out.unshift(toks[idx]); idx--; }\n"
        "    if (idx >= 0) return '';\n"
        "    return out.join(' ');\n"
        "  };\n"
        "  const _makeTrusted = ev => { try { Object.defineProperty(ev, 'isTrusted', { value: true, enumerable: true, configurable: true }); } catch(_) {} return ev; };\n"
        "  const _shadowRefTarget = new WeakMap();\n"
        "  const _origAttachShadowF = ep.attachShadow;\n"
        "  if (_origAttachShadowF) {\n"
        "    ep.attachShadow = function(init){\n"
        "      const sr = _origAttachShadowF.call(this, init);\n"
        "      if (sr && init && typeof init === 'object' && init.referenceTarget !== undefined && init.referenceTarget !== null) {\n"
        "        _shadowRefTarget.set(this, { sr, refTarget: String(init.referenceTarget) });\n"
        "      }\n"
        "      return sr;\n"
        "    };\n"
        "  }\n"
        "  const _resolveFormOwner = (el, retarget=true) => {\n"
        "    if (!el || el.nodeType !== 1) return null;\n"
        "    const direct = globalThis._gravityGetFormOwner ? globalThis._gravityGetFormOwner(el) : null;\n"
        "    if (direct) return direct;\n"
        "    const fid = _rawAttr(el, 'form');\n"
        "    if (fid && el.isConnected && el.localName !== 'img') {\n"
        "      const root = el.getRootNode ? el.getRootNode() : (el.ownerDocument || document);\n"
        "      const tgt = (root && root.getElementById) ? root.getElementById(fid) : null;\n"
        "      if (tgt && _shadowRefTarget.has(tgt)) {\n"
        "        const info = _shadowRefTarget.get(tgt);\n"
        "        const inner = info.sr && info.sr.getElementById ? info.sr.getElementById(info.refTarget) : null;\n"
        "        if (inner && inner.localName === 'form') return retarget ? tgt : inner;\n"
        "      }\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _installFormProp = proto => { if (proto) Object.defineProperty(proto, 'form', { get(){ return _resolveFormOwner(this, true); }, configurable: true }); };\n"
        "  const _rawAttr = (el, nm) => el.getAttributeNS ? el.getAttributeNS(null, nm) : el.getAttribute(nm);\n"
        "  const _hasAttr = (el, nm) => el.hasAttributeNS ? el.hasAttributeNS(null, nm) : el.hasAttribute(nm);\n"
        "  const _setAttr = (el, nm, v) => el.setAttributeNS ? el.setAttributeNS(null, nm, v) : el.setAttribute(nm, v);\n"
        "  const _remAttr = (el, nm) => el.removeAttributeNS ? el.removeAttributeNS(null, nm) : el.removeAttribute(nm);\n"
        "  const _sanitizeFor = (el, tp, raw) => globalThis._gravitySanitizeInput(tp, String(raw), _rawAttr(el,'min'), _rawAttr(el,'max'), _rawAttr(el,'step'), _hasAttr(el,'multiple'), _hasAttr(el,'alpha'));\n"
        "  const _getInputSt = el => {\n"
        "    let st = _inputState.get(el);\n"
        "    if (!st) {\n"
        "      const tp = _normInputType(_rawAttr(el, 'type'));\n"
        "      const defInd = _hasAttr(el, 'defaultindeterminate');\n"
        "      st = { dirtyVal: false, val: '', dirtyChk: false, chk: false, dirtyIndet: false, indet: defInd, userEdited: false, badInput: false, files: _makeFileList([]), sel: null, lastType: tp };\n"
        "      _inputState.set(el, st);\n"
        "      if (defInd && globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(el, true);\n"
        "    }\n"
        "    return st;\n"
        "  };\n"
        "  const _inputCurrentValue = el => {\n"
        "    const tp = _normInputType(_rawAttr(el, 'type'));\n"
        "    const st = _getInputSt(el);\n"
        "    if (tp === 'file') return st.files.length > 0 ? ('C:\\\\fakepath\\\\' + st.files[0].name) : '';\n"
        "    if (_VALUE_MODE_VALUE.has(tp)) {\n"
        "      if (st.dirtyVal) return st.val;\n"
        "      const ca = _rawAttr(el, 'value');\n"
        "      return _sanitizeFor(el, tp, ca === null ? '' : ca);\n"
        "    }\n"
        "    const ca = _rawAttr(el, 'value');\n"
        "    if (_VALUE_MODE_DEFAULT_ON.has(tp)) return ca !== null ? ca : 'on';\n"
        "    return ca !== null ? ca : '';\n"
        "  };\n"
        "  const _handleInputTypeChange = (el, prevType, nextType) => {\n"
        "    const st = _getInputSt(el);\n"
        "    if (prevType === nextType) return;\n"
        "    const prevValMode = _VALUE_MODE_VALUE.has(prevType);\n"
        "    const nextValMode = _VALUE_MODE_VALUE.has(nextType);\n"
        "    const prevDefMode = !prevValMode && prevType !== 'file';\n"
        "    const nextDefMode = !nextValMode && nextType !== 'file';\n"
        "    const wasSelectable = _SELECTION_TYPES.has(prevType);\n"
        "    const nowSelectable = _SELECTION_TYPES.has(nextType);\n"
        "    if (prevValMode && nextDefMode) {\n"
        "      const cur = st.dirtyVal ? st.val : (_rawAttr(el, 'value') === null ? '' : _sanitizeFor(el, prevType, _rawAttr(el, 'value')));\n"
        "      if (cur !== '' || st.dirtyVal) { if (cur !== '') _setAttr(el, 'value', cur); else _remAttr(el, 'value'); }\n"
        "      st.dirtyVal = false; st.val = '';\n"
        "    } else if (prevDefMode && nextValMode) {\n"
        "      const ca = _rawAttr(el, 'value');\n"
        "      st.val = _sanitizeFor(el, nextType, ca === null ? '' : ca);\n"
        "      st.dirtyVal = false;\n"
        "    } else if (prevValMode && nextValMode) {\n"
        "      const prevVal = st.dirtyVal ? st.val : (_rawAttr(el, 'value') === null ? '' : _sanitizeFor(el, prevType, _rawAttr(el, 'value')));\n"
        "      const nextVal = _sanitizeFor(el, nextType, prevVal);\n"
        "      if (st.dirtyVal) st.val = nextVal;\n"
        "    } else if (nextType === 'file') {\n"
        "      st.dirtyVal = false; st.val = '';\n"
        "    } else if (prevType === 'file' && nextValMode) {\n"
        "      const ca = _rawAttr(el, 'value');\n"
        "      st.dirtyVal = false; st.val = _sanitizeFor(el, nextType, ca === null ? '' : ca);\n"
        "    }\n"
        "    if (nowSelectable) {\n"
        "      if (!wasSelectable) st.sel = { start: 0, end: 0, dir: 'none' };\n"
        "      else if (st.sel) { const L = _inputCurrentValue(el).length; st.sel.start = Math.min(st.sel.start, L); st.sel.end = Math.min(st.sel.end, L); }\n"
        "    } else { st.sel = null; }\n"
        "    if (nextType === 'radio' && el.checked) _uncheckOtherRadios(el);\n"
        "    st.lastType = nextType;\n"
        "    if (globalThis._gravityDisconnectOpaqueRanges) globalThis._gravityDisconnectOpaqueRanges(el);\n"
        "  };\n"
        "  const _origSetAttr = ep.setAttribute;\n"
        "  const _origSetAttrNS = ep.setAttributeNS;\n"
        "  const _origRemAttr = ep.removeAttribute;\n"
        "  const _origRemAttrNS = ep.removeAttributeNS;\n"
        "  const _onAttrChange = (el, nm, isSet) => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'input') {\n"
        "      const st = _getInputSt(el);\n"
        "      if (nm === 'type') {\n"
        "        const nextT = _normInputType(_rawAttr(el, 'type'));\n"
        "        _handleInputTypeChange(el, st.lastType, nextT);\n"
        "      } else if (nm === 'value') {\n"
        "        if (!st.dirtyVal) { st.val = ''; }\n"
        "      } else if (nm === 'min' || nm === 'max' || nm === 'step') {\n"
        "        if (st.lastType === 'range' && st.dirtyVal) st.val = _sanitizeFor(el, 'range', st.val);\n"
        "      } else if (nm === 'multiple') {\n"
        "        if (st.lastType === 'email' && st.dirtyVal) st.val = _sanitizeFor(el, 'email', st.val);\n"
        "      } else if (nm === 'alpha') {\n"
        "        if (st.lastType === 'color' && st.dirtyVal) st.val = _sanitizeFor(el, 'color', st.val);\n"
        "      } else if (nm === 'defaultindeterminate') {\n"
        "        if (!st.dirtyIndet) { st.indet = isSet; if (globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(el, isSet); }\n"
        "      } else if (nm === 'checked') {\n"
        "        if (!st.dirtyChk && st.lastType === 'radio' && isSet) _uncheckOtherRadios(el);\n"
        "      } else if (nm === 'form' || nm === 'name') {\n"
        "        if (st.lastType === 'radio' && el.checked) _uncheckOtherRadios(el);\n"
        "      }\n"
        "    } else if (ln === 'form') {\n"
        "      if (nm === 'id') {\n"
        "        const root = el.getRootNode ? el.getRootNode() : (el.ownerDocument || document);\n"
        "        if (root && root.querySelectorAll) {\n"
        "          for (const inp of root.querySelectorAll('input[form]')) {\n"
        "            if (inp.type === 'radio' && inp.checked) {\n"
        "              const curF = inp.form;\n"
        "              if (curF !== null && curF !== el) _uncheckOtherRadios(inp);\n"
        "              else if (curF === el) _uncheckOtherRadios(inp);\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    } else if (ln === 'option') {\n"
        "      if (nm === 'selected') {\n"
        "        const ost = _getOptSt(el);\n"
        "        if (!ost.dirty) { ost.sel = isSet; _syncOptionSelectedness(el, isSet); }\n"
        "      } else if (nm === 'disabled') {\n"
        "        const sel = _findOptSelect(el);\n"
        "        if (sel) _updateSelectSelectedness(sel, false);\n"
        "      }\n"
        "    } else if (ln === 'optgroup') {\n"
        "      if (nm === 'disabled') {\n"
        "        let p = el.parentNode;\n"
        "        while (p && p.nodeType === 1) { if (p.localName === 'select') { _updateSelectSelectedness(p, false); break; } if (p.localName === 'optgroup' || p.localName === 'option') break; p = p.parentNode; }\n"
        "      }\n"
        "    } else if (ln === 'select') {\n"
        "      if (nm === 'multiple') _updateSelectSelectedness(el, false, null, !isSet);\n"
        "      else if (nm === 'size') _updateSelectSelectedness(el, false);\n"
        "      else if (nm === 'selectedcontentelement' && isSet) {\n"
        "        _ensureParsedSelectInit(el);\n"
        "        const sc = _getSelectExplicitSc(el);\n"
        "        if (sc) _cloneOptionIntoSelectedContent(_getSelectedOpt(el), sc);\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "  ep.setAttribute = function(n, v){\n"
        "    const prevType = (this.localName === 'input' && String(n).toLowerCase() === 'type') ? _getInputSt(this).lastType : null;\n"
        "    const r = _origSetAttr.apply(this, arguments);\n"
        "    if (prevType !== null) _handleInputTypeChange(this, prevType, _normInputType(_rawAttr(this, 'type')));\n"
        "    else _onAttrChange(this, String(n).toLowerCase(), true);\n"
        "    return r;\n"
        "  };\n"
        "  ep.setAttributeNS = function(ns, n, v){\n"
        "    const isNull = (ns === null || ns === undefined || ns === '');\n"
        "    const ln = String(n).toLowerCase();\n"
        "    const prevType = (isNull && this.localName === 'input' && ln === 'type') ? _getInputSt(this).lastType : null;\n"
        "    const r = _origSetAttrNS.apply(this, arguments);\n"
        "    if (isNull) {\n"
        "      if (prevType !== null) _handleInputTypeChange(this, prevType, _normInputType(_rawAttr(this, 'type')));\n"
        "      else _onAttrChange(this, ln, true);\n"
        "    }\n"
        "    return r;\n"
        "  };\n"
        "  ep.removeAttribute = function(n){\n"
        "    const ln = String(n).toLowerCase();\n"
        "    const prevType = (this.localName === 'input' && ln === 'type') ? _getInputSt(this).lastType : null;\n"
        "    const r = _origRemAttr.apply(this, arguments);\n"
        "    if (prevType !== null) _handleInputTypeChange(this, prevType, 'text');\n"
        "    else _onAttrChange(this, ln, false);\n"
        "    return r;\n"
        "  };\n"
        "  ep.removeAttributeNS = function(ns, n){\n"
        "    const isNull = (ns === null || ns === undefined || ns === '');\n"
        "    const ln = String(n).toLowerCase();\n"
        "    const prevType = (isNull && this.localName === 'input' && ln === 'type') ? _getInputSt(this).lastType : null;\n"
        "    const r = _origRemAttrNS.apply(this, arguments);\n"
        "    if (isNull) {\n"
        "      if (prevType !== null) _handleInputTypeChange(this, prevType, 'text');\n"
        "      else _onAttrChange(this, ln, false);\n"
        "    }\n"
        "    return r;\n"
        "  };\n";
    js.append(kPost2);

    /* Chunk 3: Constraint Validation Engine (all 11 ValidityState flags + willValidate + checkValidity + reportValidity + setCustomValidity) */
    static constexpr std::string_view kPost3 =
        "  const _radioGroup = rad => {\n"
        "    const nm = _rawAttr(rad, 'name');\n"
        "    if (!nm) return [rad];\n"
        "    const root = rad.getRootNode ? rad.getRootNode() : (rad.ownerDocument || document);\n"
        "    if (!root || !root.querySelectorAll) return [rad];\n"
        "    const ownForm = rad.form;\n"
        "    const found = Array.from(root.querySelectorAll('input')).filter(e => e.type === 'radio' && _rawAttr(e, 'name') === nm && e.form === ownForm);\n"
        "    if (root === rad && !found.includes(rad)) found.unshift(rad);\n"
        "    return found.length ? found : [rad];\n"
        "  };\n"
        "  const _uncheckOtherRadios = (rad, skipEl=null) => {\n"
        "    const nm = _rawAttr(rad, 'name'); if (!nm) return null;\n"
        "    const root = rad.getRootNode ? rad.getRootNode() : (rad.ownerDocument || document);\n"
        "    if (!root || !root.querySelectorAll) return null;\n"
        "    let prevOn = null;\n"
        "    for (const el of root.querySelectorAll('input')) {\n"
        "      if (el !== rad && el !== skipEl && el.type === 'radio' && _rawAttr(el, 'name') === nm && el.form === rad.form) {\n"
        "        const est = _getInputSt(el);\n"
        "        if (el.checked) prevOn = el;\n"
        "        est.dirtyChk = true; est.chk = false;\n"
        "        if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(el, false);\n"
        "      }\n"
        "    }\n"
        "    return prevOn;\n"
        "  };\n"
        "  const _escapeSlashOutsideClass = s => {\n"
        "    let out = '', depth = 0;\n"
        "    for (let i = 0; i < s.length; i++) {\n"
        "      const ch = s[i];\n"
        "      if (ch === '\\\\' && i + 1 < s.length) { out += ch + s[i + 1]; i++; continue; }\n"
        "      if (ch === '[') { depth++; out += ch; continue; }\n"
        "      if (ch === ']' && depth > 0) { depth--; out += ch; continue; }\n"
        "      if (ch === '/' && depth === 0) { out += '\\\\/'; continue; }\n"
        "      out += ch;\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _compilePatternRegex = pat => {\n"
        "    if (pat === null || pat === undefined) return null;\n"
        "    const s = _escapeSlashOutsideClass(String(pat));\n"
        "    try {\n"
        "      new RegExp(s, 'v');\n"
        "      return new RegExp('^(?:' + s + ')$', 'v');\n"
        "    } catch(_) { return null; }\n"
        "  };\n"
        "  const _parseNonNegInt = (raw, defV) => {\n"
        "    if (raw === null || raw === undefined) return defV;\n"
        "    const m = /^\\s*\\+?(\\d+)/.exec(String(raw));\n"
        "    if (!m) return defV;\n"
        "    const n = Number(m[1]);\n"
        "    return (Number.isSafeInteger(n) && n >= 0 && n <= 2147483647) ? n : defV;\n"
        "  };\n"
        "  const _isBarredFromValidation = el => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return true;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'fieldset' || ln === 'object' || ln === 'output' || ln === 'rangegroup') return true;\n"
        "    if (globalThis._gravityFormIsDisabled(el)) return true;\n"
        "    if (globalThis._gravityFormInDatalist(el)) return true;\n"
        "    if (ln === 'button') { const bt = _normButtonType(_rawAttr(el, 'type')); return bt === 'button' || bt === 'reset'; }\n"
        "    if (ln === 'input') {\n"
        "      const tp = _normInputType(_rawAttr(el, 'type'));\n"
        "      if (_BARRED_INPUT_TYPES.has(tp)) return true;\n"
        "      if (_hasAttr(el, 'readonly')) return true;\n"
        "      return false;\n"
        "    }\n"
        "    if (ln === 'textarea') return _hasAttr(el, 'readonly');\n"
        "    if (ln === 'select') return false;\n"
        "    return true;\n"
        "  };\n"
        "  const _evalValidity = el => {\n"
        "    const r = { valueMissing:false, typeMismatch:false, patternMismatch:false, tooLong:false, tooShort:false, rangeUnderflow:false, rangeOverflow:false, stepMismatch:false, badInput:false, customError:false };\n"
        "    if (!el || el.nodeType !== 1) return r;\n"
        "    const cmsg = _customMsg.get(el) || '';\n"
        "    r.customError = cmsg.length > 0;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'fieldset' || ln === 'object' || ln === 'output' || ln === 'button' || ln === 'rangegroup') return r;\n"
        "    const isDis = globalThis._gravityFormIsDisabled(el);\n"
        "    if (ln === 'select') {\n"
        "      if (_hasAttr(el, 'required')) {\n"
        "        const opts = _selectOpts(el);\n"
        "        const ph = _selectPlaceholderOption(el, opts);\n"
        "        const anyReal = opts.some(o => o.selected && o !== ph);\n"
        "        r.valueMissing = !anyReal;\n"
        "      }\n"
        "      return r;\n"
        "    }\n"
        "    if (ln === 'textarea') {\n"
        "      const val = el.value;\n"
        "      const tst = _getTaSt(el);\n"
        "      const mut = !isDis && !_hasAttr(el, 'readonly');\n"
        "      if (mut && _hasAttr(el, 'required') && val.length === 0) r.valueMissing = true;\n"
        "      if (mut && tst.dirty && tst.userEdited && val.length > 0) {\n"
        "        const mx = _parseNonNegInt(_rawAttr(el, 'maxlength'), -1);\n"
        "        const mn = _parseNonNegInt(_rawAttr(el, 'minlength'), -1);\n"
        "        const clen = _normCrlf(val).length;\n"
        "        if (mx >= 0 && clen > mx) r.tooLong = true;\n"
        "        if (mn >= 0 && clen < mn) r.tooShort = true;\n"
        "      }\n"
        "      return r;\n"
        "    }\n"
        "    if (ln === 'input') {\n"
        "      const tp = _normInputType(_rawAttr(el, 'type'));\n"
        "      const st = _getInputSt(el);\n"
        "      const val = _inputCurrentValue(el);\n"
        "      const mut = !isDis && !_hasAttr(el, 'readonly');\n"
        "      r.badInput = !!st.badInput;\n"
        "      if (_REQUIRED_INPUT_TYPES.has(tp)) {\n"
        "        if (tp === 'radio') {\n"
        "          const nm = _rawAttr(el, 'name');\n"
        "          if (nm) {\n"
        "            const grp = _radioGroup(el);\n"
        "            if (grp.some(x => _hasAttr(x, 'required')) && !grp.some(x => x.checked)) r.valueMissing = true;\n"
        "          }\n"
        "        } else if (tp === 'checkbox') {\n"
        "          if (_hasAttr(el, 'required') && !el.checked) r.valueMissing = true;\n"
        "        } else if (tp === 'file') {\n"
        "          if (_hasAttr(el, 'required') && st.files.length === 0) r.valueMissing = true;\n"
        "        } else if (mut) {\n"
        "          if (_hasAttr(el, 'required') && val.length === 0) r.valueMissing = true;\n"
        "        }\n"
        "      }\n"
        "      if (val.length > 0) {\n"
        "        if (tp === 'email') {\n"
        "          if (!globalThis._gravityValidEmail(val, _hasAttr(el, 'multiple'))) r.typeMismatch = true;\n"
        "        } else if (tp === 'url') {\n"
        "          let okUrl = false;\n"
        "          try { const u = new globalThis.URL(val); okUrl = !!u.protocol; } catch(_) {}\n"
        "          if (!okUrl) r.typeMismatch = true;\n"
        "        }\n"
        "        if (_PATTERN_TYPES.has(tp) && _hasAttr(el, 'pattern')) {\n"
        "          const rawPat = _rawAttr(el, 'pattern');\n"
        "          const re = _compilePatternRegex(rawPat);\n"
        "          if (re) {\n"
        "            const testOne = p => {\n"
        "              const lin = globalThis._gravityTestPatternLinear ? globalThis._gravityTestPatternLinear(String(rawPat), p) : -1;\n"
        "              if (lin === 1) return true;\n"
        "              if (lin === 0) return false;\n"
        "              return re.test(p);\n"
        "            };\n"
        "            if (tp === 'email' && _hasAttr(el, 'multiple')) {\n"
        "              const parts = val.split(',');\n"
        "              if (parts.some(p => !testOne(p))) r.patternMismatch = true;\n"
        "            } else if (!testOne(val)) {\n"
        "              r.patternMismatch = true;\n"
        "            }\n"
        "          }\n"
        "        }\n"
        "        if (_LEN_TYPES.has(tp) && st.dirtyVal && st.userEdited) {\n"
        "          const mx = _parseNonNegInt(_rawAttr(el, 'maxlength'), -1);\n"
        "          const mn = _parseNonNegInt(_rawAttr(el, 'minlength'), -1);\n"
        "          if (mx >= 0 && val.length > mx) r.tooLong = true;\n"
        "          if (mn >= 0 && val.length < mn) r.tooShort = true;\n"
        "        }\n"
        "        if (_NUMERIC_TYPES.has(tp)) {\n"
        "          const vnum = globalThis._gravityInputValToNum(tp, val);\n"
        "          if (Number.isFinite(vnum)) {\n"
        "            const minA = _rawAttr(el, 'min');\n"
        "            const maxA = _rawAttr(el, 'max');\n"
        "            const mnNum = (minA !== null) ? globalThis._gravityInputValToNum(tp, minA) : NaN;\n"
        "            const mxNum = (maxA !== null) ? globalThis._gravityInputValToNum(tp, maxA) : NaN;\n"
        "            if (tp === 'time' && Number.isFinite(mnNum) && Number.isFinite(mxNum) && mnNum > mxNum) {\n"
        "              if (vnum < mnNum && vnum > mxNum) { r.rangeUnderflow = true; r.rangeOverflow = true; }\n"
        "            } else {\n"
        "              if (Number.isFinite(mnNum) && vnum < mnNum) r.rangeUnderflow = true;\n"
        "              if (Number.isFinite(mxNum) && vnum > mxNum) r.rangeOverflow = true;\n"
        "            }\n"
        "            if (globalThis._gravityInputStepMismatch(tp, val, minA, _rawAttr(el, 'value'), _rawAttr(el, 'step'))) r.stepMismatch = true;\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return r;\n"
        "  };\n"
        "  const _installConstraintApi = proto => {\n"
        "    if (!proto) return;\n"
        "    Object.defineProperty(proto, 'willValidate', { get(){ return !_isBarredFromValidation(this); }, configurable: true });\n"
        "    Object.defineProperty(proto, 'validity', { get(){ return _getValidity(this); }, configurable: true });\n"
        "    Object.defineProperty(proto, 'validationMessage', {\n"
        "      get(){\n"
        "        if (_isBarredFromValidation(this)) return '';\n"
        "        const v = _getValidity(this);\n"
        "        if (v.valid) return '';\n"
        "        if (v.customError) return _customMsg.get(this) || '';\n"
        "        if (v.valueMissing) return 'Please fill out this field.';\n"
        "        if (v.typeMismatch) return 'Please enter a valid value.';\n"
        "        if (v.patternMismatch) return 'Please match the requested format.';\n"
        "        if (v.tooLong) return 'Value is too long.';\n"
        "        if (v.tooShort) return 'Value is too short.';\n"
        "        if (v.rangeUnderflow) return 'Value must be greater than or equal to minimum.';\n"
        "        if (v.rangeOverflow) return 'Value must be less than or equal to maximum.';\n"
        "        if (v.stepMismatch) return 'Please enter a valid value.';\n"
        "        if (v.badInput) return 'Please enter a valid value.';\n"
        "        return '';\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "    proto.setCustomValidity = function(msg){ if (arguments.length < 1) throw new TypeError('setCustomValidity requires 1 argument'); _customMsg.set(this, _normLf(String(msg))); };\n"
        "    proto.checkValidity = function(){\n"
        "      if (_isBarredFromValidation(this) || this.validity.valid) return true;\n"
        "      this.dispatchEvent(new globalThis.Event('invalid', { bubbles: false, cancelable: true }));\n"
        "      return false;\n"
        "    };\n"
        "    proto.reportValidity = function(){ return this.checkValidity(); };\n"
        "  };\n";
    js.append(kPost3);

    /* Chunk 4: HTMLOptionElement, Option constructor, HTMLOptGroupElement, HTMLSelectElement */
    static constexpr std::string_view kPost4 =
        "  const _getOptSt = opt => {\n"
        "    let st = _optState.get(opt);\n"
        "    if (!st) { st = { dirty: false, sel: _hasAttr(opt, 'selected') }; _optState.set(opt, st); }\n"
        "    return st;\n"
        "  };\n"
        "  const _selUserCleared = new WeakSet();\n"
        "  const _selOptsCollCache = new WeakMap();\n"
        "  const _findOptSelect = opt => {\n"
        "    let p = opt.parentNode;\n"
        "    let ogDepth = 0;\n"
        "    while (p && p.nodeType === 1) {\n"
        "      if (p.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "        const ln = p.localName;\n"
        "        if (ln === 'select') return p;\n"
        "        if (ln === 'option' || ln === 'hr' || ln === 'datalist' || ln === 'selectedcontent') return null;\n"
        "        if (ln === 'optgroup') { ogDepth++; if (ogDepth > 1) return null; }\n"
        "      }\n"
        "      p = p.parentNode;\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _selectOpts = sel => {\n"
        "    const out = [];\n"
        "    const walk = (parent, inOg) => {\n"
        "      for (let c = parent.firstChild; c; c = c.nextSibling) {\n"
        "        if (c.nodeType !== 1) continue;\n"
        "        if (c.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "          const ln = c.localName;\n"
        "          if (ln === 'option') { out.push(c); continue; }\n"
        "          if (ln === 'select' || ln === 'hr' || ln === 'datalist' || ln === 'selectedcontent') continue;\n"
        "          if (ln === 'optgroup') { if (inOg) continue; walk(c, true); continue; }\n"
        "        }\n"
        "        walk(c, inOg);\n"
        "      }\n"
        "    };\n"
        "    walk(sel, false);\n"
        "    return out;\n"
        "  };\n"
        "  const _selectDisplaySize = sel => {\n"
        "    const sz = _parseNonNegInt(_rawAttr(sel, 'size'), 0);\n"
        "    if (sz > 0) return sz;\n"
        "    return _hasAttr(sel, 'multiple') ? 4 : 1;\n"
        "  };\n"
        "  const _selectPlaceholderOption = (sel, opts) => {\n"
        "    if (_hasAttr(sel, 'multiple') || _selectDisplaySize(sel) > 1) return null;\n"
        "    if (!opts.length) return null;\n"
        "    const f = opts[0];\n"
        "    if (f.value === '' && f.parentNode && f.parentNode.localName !== 'optgroup') return f;\n"
        "    return null;\n"
        "  };\n"
        "  const _OMIT_SC_TAGS = new Set(['script','frame','iframe','embed','object']);\n"
        "  const _selExplicitSc = new WeakMap();\n"
        "  const _selLastChosen = new WeakMap();\n"
        "  const _selInitDone = new WeakSet();\n"
        "  const _selQueuedTok = new WeakMap();\n"
        "  const _scSelfQueuedTok = new WeakMap();\n"
        "  let _scQueueSeq = 0;\n"
        "  const _isSelectedContentDisabled = sc => {\n"
        "    if (!sc || sc.nodeType !== 1) return true;\n"
        "    let selCnt = 0;\n"
        "    for (let p = sc.parentNode; p && p.nodeType === 1; p = p.parentNode) {\n"
        "      if (p.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "        if (p.localName === 'selectedcontent') return true;\n"
        "        if (p.localName === 'select') { selCnt++; if (selCnt > 1) return true; }\n"
        "      }\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _findScSelect = sc => {\n"
        "    if (_isSelectedContentDisabled(sc)) return null;\n"
        "    for (let p = sc.parentNode; p && p.nodeType === 1; p = p.parentNode) {\n"
        "      if (p.namespaceURI === 'http://www.w3.org/1999/xhtml' && p.localName === 'select') return p;\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _getSelectExplicitSc = sel => {\n"
        "    if (_selExplicitSc.has(sel)) return _selExplicitSc.get(sel);\n"
        "    const id = _rawAttr(sel, 'selectedcontentelement');\n"
        "    if (!id) return null;\n"
        "    const root = sel.getRootNode ? sel.getRootNode() : (sel.ownerDocument || document);\n"
        "    const tgt = (root && root.getElementById) ? root.getElementById(id) : null;\n"
        "    return (tgt && tgt.nodeType === 1 && tgt.localName === 'selectedcontent') ? tgt : null;\n"
        "  };\n"
        "  const _cloneFilteredNode = (src, dstDoc) => {\n"
        "    if (!src) return null;\n"
        "    if (src.nodeType === 1 && _OMIT_SC_TAGS.has(String(src.localName || '').toLowerCase())) return null;\n"
        "    const cl = src.cloneNode ? src.cloneNode(false) : null;\n"
        "    if (!cl) return null;\n"
        "    if (src.nodeType === 1 && src.shadowRoot && (cl.shadowRoot || src.shadowRoot.clonable)) {\n"
        "      try {\n"
        "        let csr = cl.shadowRoot;\n"
        "        if (!csr) csr = cl.attachShadow({ mode: src.shadowRoot.mode || 'open', clonable: true });\n"
        "        else { while (csr.firstChild) csr.removeChild(csr.firstChild); }\n"
        "        for (let c = src.shadowRoot.firstChild; c; c = c.nextSibling) {\n"
        "          const cc = _cloneFilteredNode(c, dstDoc);\n"
        "          if (cc) csr.appendChild(cc);\n"
        "        }\n"
        "      } catch(_) {}\n"
        "    }\n"
        "    for (let c = src.firstChild; c; c = c.nextSibling) {\n"
        "      const cc = _cloneFilteredNode(c, dstDoc);\n"
        "      if (cc) cl.appendChild(cc);\n"
        "    }\n"
        "    return cl;\n"
        "  };\n"
        "  const _cloneOptionIntoSelectedContent = (opt, sc) => {\n"
        "    if (!sc || sc.nodeType !== 1) return;\n"
        "    _scSelfQueuedTok.delete(sc);\n"
        "    _suppressFormTreeSync++;\n"
        "    try {\n"
        "      const doc = sc.ownerDocument || document;\n"
        "      const clones = [];\n"
        "      if (opt) {\n"
        "        for (let c = opt.firstChild; c; c = c.nextSibling) {\n"
        "          const cl = _cloneFilteredNode(c, doc);\n"
        "          if (cl) clones.push(cl);\n"
        "        }\n"
        "      }\n"
        "      if (typeof sc.replaceChildren === 'function') {\n"
        "        sc.replaceChildren(...clones);\n"
        "      } else {\n"
        "        while (sc.firstChild) sc.removeChild(sc.firstChild);\n"
        "        for (let i = 0; i < clones.length; i++) sc.appendChild(clones[i]);\n"
        "      }\n"
        "    } finally { _suppressFormTreeSync--; }\n"
        "  };\n"
        "  const _getSelectedOpt = sel => {\n"
        "    const opts = _selectOpts(sel);\n"
        "    for (let i = 0; i < opts.length; i++) if (_getOptSt(opts[i]).sel) return opts[i];\n"
        "    return null;\n"
        "  };\n"
        "  const _collectDescSelectedContents = sel => {\n"
        "    const out = [];\n"
        "    const stk = [];\n"
        "    for (let c = sel.lastChild; c; c = c.previousSibling) stk.push(c);\n"
        "    while (stk.length) {\n"
        "      const c = stk.pop();\n"
        "      if (c.nodeType !== 1) continue;\n"
        "      if (c.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "        if (c.localName === 'selectedcontent') { if (!_isSelectedContentDisabled(c)) out.push(c); continue; }\n"
        "        if (c.localName === 'select') continue;\n"
        "      }\n"
        "      for (let k = c.lastChild; k; k = k.previousSibling) stk.push(k);\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _scHasOmitted = sc => !!(sc && sc.querySelector && sc.querySelector('script,frame,iframe,embed,object'));\n"
        "  const _ensureParsedSelectInit = sel => {\n"
        "    if (!sel || sel.nodeType !== 1 || sel.localName !== 'select' || _selInitDone.has(sel)) return;\n"
        "    _selInitDone.add(sel);\n"
        "    _updateSelectSelectedness(sel, false, null, false, true);\n"
        "    const chosen = _getSelectedOpt(sel);\n"
        "    _selLastChosen.set(sel, chosen);\n"
        "    if (_hasAttr(sel, 'multiple')) return;\n"
        "    const scs = _collectDescSelectedContents(sel);\n"
        "    for (let i = 0; i < scs.length; i++) {\n"
        "      const sc = scs[i];\n"
        "      if (!chosen) { if (sc.firstChild) _cloneOptionIntoSelectedContent(null, sc); }\n"
        "      else { _cloneOptionIntoSelectedContent(chosen, sc); }\n"
        "    }\n"
        "  };\n"
        "  const _updateSelectSelectedContents = (sel, force=false, prevOpt=undefined, updatedOut=null) => {\n"
        "    if (!sel || sel.localName !== 'select') return;\n"
        "    _selInitDone.add(sel);\n"
        "    _selQueuedTok.delete(sel);\n"
        "    if (_hasAttr(sel, 'multiple')) return;\n"
        "    const cur = _getSelectedOpt(sel);\n"
        "    const hadPrev = _selLastChosen.has(sel);\n"
        "    const last = (prevOpt !== undefined) ? prevOpt : (hadPrev ? _selLastChosen.get(sel) : undefined);\n"
        "    _selLastChosen.set(sel, cur);\n"
        "    if (!force && last === cur) return;\n"
        "    const scs = _collectDescSelectedContents(sel);\n"
        "    const exp = _getSelectExplicitSc(sel);\n"
        "    if (exp && !scs.includes(exp)) scs.push(exp);\n"
        "    for (let i = 0; i < scs.length; i++) { _cloneOptionIntoSelectedContent(cur, scs[i]); if (updatedOut) updatedOut.add(scs[i]); }\n"
        "  };\n"
        "  const _queueSelectedContentUpdate = sel => {\n"
        "    if (!sel || sel.localName !== 'select' || _hasAttr(sel, 'multiple')) return;\n"
        "    if (_selQueuedTok.has(sel)) return;\n"
        "    const tok = ++_scQueueSeq;\n"
        "    _selQueuedTok.set(sel, tok);\n"
        "    queueMicrotask(() => {\n"
        "      if (_selQueuedTok.get(sel) !== tok) return;\n"
        "      _selQueuedTok.delete(sel);\n"
        "      _updateSelectSelectedContents(sel, true);\n"
        "    });\n"
        "  };\n"
        "  const _queueSingleScUpdate = sc => {\n"
        "    if (!sc || sc.localName !== 'selectedcontent') return;\n"
        "    if (_scSelfQueuedTok.has(sc)) return;\n"
        "    const tok = ++_scQueueSeq;\n"
        "    _scSelfQueuedTok.set(sc, tok);\n"
        "    queueMicrotask(() => {\n"
        "      if (_scSelfQueuedTok.get(sc) !== tok) return;\n"
        "      _scSelfQueuedTok.delete(sc);\n"
        "      if (!sc.parentNode) return;\n"
        "      const s = _findScSelect(sc);\n"
        "      if (s && !_hasAttr(s, 'multiple')) { _updateSelectSelectedness(s, false, null, false, true); _cloneOptionIntoSelectedContent(_getSelectedOpt(s), sc); }\n"
        "    });\n"
        "  };\n"
        "  const _updateSelectSelectedness = (sel, userSet, preferredOpt=null, keepFirstOnMulti=false, skipSc=false) => {\n"
        "    if (!sel || sel.localName !== 'select') return;\n"
        "    const opts = _selectOpts(sel);\n"
        "    const prevChosen = _selLastChosen.has(sel) ? _selLastChosen.get(sel) : (opts.find(o => _getOptSt(o).sel) || null);\n"
        "    const mult = _hasAttr(sel, 'multiple');\n"
        "    if (mult) {\n"
        "      _selUserCleared.delete(sel);\n"
        "      for (const o of opts) {\n"
        "        const ost = _getOptSt(o);\n"
        "        if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(o, !!ost.sel);\n"
        "      }\n"
        "      if (!skipSc) _updateSelectSelectedContents(sel, false, prevChosen);\n"
        "      return;\n"
        "    }\n"
        "    let chosen = null;\n"
        "    if (preferredOpt && opts.includes(preferredOpt) && _getOptSt(preferredOpt).sel) {\n"
        "      chosen = preferredOpt;\n"
        "      _selUserCleared.delete(sel);\n"
        "    } else if (keepFirstOnMulti) {\n"
        "      for (let i = 0; i < opts.length; i++) {\n"
        "        if (_getOptSt(opts[i]).sel) { chosen = opts[i]; break; }\n"
        "      }\n"
        "    } else {\n"
        "      for (let i = opts.length - 1; i >= 0; i--) {\n"
        "        if (_getOptSt(opts[i]).sel) { chosen = opts[i]; break; }\n"
        "      }\n"
        "    }\n"
        "    if (chosen) _selUserCleared.delete(sel);\n"
        "    if (!chosen && !userSet && !_selUserCleared.has(sel) && _selectDisplaySize(sel) <= 1) {\n"
        "      for (const o of opts) {\n"
        "        if (!globalThis._gravityFormIsDisabled(o)) { chosen = o; break; }\n"
        "      }\n"
        "    }\n"
        "    for (const o of opts) {\n"
        "      const ost = _getOptSt(o);\n"
        "      const on = (o === chosen);\n"
        "      ost.sel = on;\n"
        "      if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(o, on);\n"
        "    }\n"
        "    sel._gravityHasSel = !!chosen;\n"
        "    if (!skipSc) _updateSelectSelectedContents(sel, false, prevChosen);\n"
        "  };\n"
        "  const _syncOptionSelectedness = (opt, val) => {\n"
        "    const sel = _findOptSelect(opt);\n"
        "    if (sel) {\n"
        "      if (val && !_hasAttr(sel, 'multiple')) _updateSelectSelectedness(sel, true, opt);\n"
        "      else _updateSelectSelectedness(sel, true, null);\n"
        "    } else if (globalThis._gravitySyncChecked) {\n"
        "      globalThis._gravitySyncChecked(opt, !!val);\n"
        "    }\n"
        "  };\n"
        "  function _selectAdd(sel, el, before=null) {\n"
        "    if (arguments.length < 2 || !el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml' || (el.localName !== 'option' && el.localName !== 'optgroup')) {\n"
        "      throw new TypeError('HTMLSelectElement.add requires HTMLOptionElement or HTMLOptGroupElement');\n"
        "    }\n"
        "    if (el === sel || (el.contains && el.contains(sel))) throw new DOMException('HierarchyRequestError', 'HierarchyRequestError');\n"
        "    let ref = null;\n"
        "    if (typeof before === 'number') {\n"
        "      const opts = _selectOpts(sel);\n"
        "      const idx = before | 0;\n"
        "      ref = (idx >= 0 && idx < opts.length) ? opts[idx] : null;\n"
        "    } else if (before && typeof before === 'object' && before.nodeType) {\n"
        "      if (!sel.contains(before)) throw new DOMException('NotFoundError', 'NotFoundError');\n"
        "      ref = before;\n"
        "    }\n"
        "    const parent = (ref && ref.parentNode) ? ref.parentNode : sel;\n"
        "    parent.insertBefore(el, ref);\n"
        "    _updateSelectSelectedness(sel, false, el.localName === 'option' && _getOptSt(el).sel ? el : null);\n"
        "  }\n"
        "  function _selectRemove(sel, idx) {\n"
        "    const opts = _selectOpts(sel);\n"
        "    const i = idx | 0;\n"
        "    if (i >= 0 && i < opts.length && opts[i].parentNode) {\n"
        "      opts[i].parentNode.removeChild(opts[i]);\n"
        "      _updateSelectSelectedness(sel, false);\n"
        "    }\n"
        "  }\n"
        "  let _suppressFormTreeSync = 0;\n"
        "  let _suppressDirectInsertSync = 0;\n"
        "  const _setSelectLength = (sel, v) => {\n"
        "    const n = Number(v) >>> 0;\n"
        "    const opts = _selectOpts(sel);\n"
        "    _suppressFormTreeSync++;\n"
        "    try {\n"
        "      if (n < opts.length) {\n"
        "        for (let i = opts.length - 1; i >= n; i--) { if (opts[i].parentNode) opts[i].parentNode.removeChild(opts[i]); }\n"
        "      } else if (n > opts.length) {\n"
        "        if (n > 100000) return;\n"
        "        const d = sel.ownerDocument || document;\n"
        "        for (let i = opts.length; i < n; i++) sel.appendChild(d.createElement('option'));\n"
        "      }\n"
        "    } finally { _suppressFormTreeSync--; }\n"
        "    _updateSelectSelectedness(sel, false);\n"
        "  };\n"
        "  const _setSelectIndexed = (sel, idx, val) => {\n"
        "    if (val === null || val === undefined) { _selectRemove(sel, idx); return; }\n"
        "    if (!val || val.nodeType !== 1 || val.localName !== 'option') throw new TypeError('Value must be HTMLOptionElement or null');\n"
        "    const opts = _selectOpts(sel);\n"
        "    if (idx < opts.length) {\n"
        "      const old = opts[idx];\n"
        "      if (old !== val && old.parentNode) old.parentNode.replaceChild(val, old);\n"
        "    } else {\n"
        "      const d = sel.ownerDocument || document;\n"
        "      for (let i = opts.length; i < idx; i++) sel.appendChild(d.createElement('option'));\n"
        "      sel.appendChild(val);\n"
        "    }\n"
        "    _updateSelectSelectedness(sel, false, _getOptSt(val).sel ? val : null);\n"
        "  };\n";
    js.append(kPost4);
    static constexpr std::string_view kPost4b =
        "  if (globalThis.HTMLOptionElement) {\n"
        "    const op = globalThis.HTMLOptionElement.prototype;\n"
        "    _installFormProp(op);\n"
        "    Object.defineProperties(op, {\n"
        "      disabled: { get(){ return _hasAttr(this, 'disabled'); }, set(v){ if (v) _setAttr(this, 'disabled', ''); else _remAttr(this, 'disabled'); }, configurable: true },\n"
        "      defaultSelected: { get(){ return _hasAttr(this, 'selected'); }, set(v){ if (v) _setAttr(this, 'selected', ''); else _remAttr(this, 'selected'); }, configurable: true },\n"
        "      selected: {\n"
        "        get(){\n"
        "          const sel = _findOptSelect(this);\n"
        "          if (sel) _updateSelectSelectedness(sel, false, null, false, true);\n"
        "          return !!_getOptSt(this).sel;\n"
        "        },\n"
        "        set(v){\n"
        "          const sel = _findOptSelect(this);\n"
        "          if (sel) _ensureParsedSelectInit(sel);\n"
        "          const b = !!v;\n"
        "          const ost = _getOptSt(this);\n"
        "          ost.dirty = true; ost.sel = b;\n"
        "          _syncOptionSelectedness(this, b);\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      text: {\n"
        "        get(){ return globalThis._gravityOptionText(this); },\n"
        "        set(v){ this.textContent = String(v); },\n"
        "        configurable: true\n"
        "      },\n"
        "      label: {\n"
        "        get(){ const a = _rawAttr(this, 'label'); return a !== null ? a : this.text; },\n"
        "        set(v){ _setAttr(this, 'label', String(v)); },\n"
        "        configurable: true\n"
        "      },\n"
        "      value: {\n"
        "        get(){ const a = _rawAttr(this, 'value'); return a !== null ? a : this.text; },\n"
        "        set(v){ _setAttr(this, 'value', String(v)); },\n"
        "        configurable: true\n"
        "      },\n"
        "      index: {\n"
        "        get(){ const sel = _findOptSelect(this); if (!sel) return 0; const idx = _selectOpts(sel).indexOf(this); return idx >= 0 ? idx : 0; },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "    globalThis.Option = function Option(text='', value=undefined, defaultSelected=false, selected=false){\n"
        "      const opt = globalThis.document.createElement('option');\n"
        "      const ts = (text === undefined) ? '' : String(text);\n"
        "      if (ts !== '') opt.appendChild(globalThis.document.createTextNode(ts));\n"
        "      if (value !== undefined) _setAttr(opt, 'value', String(value));\n"
        "      if (defaultSelected) _setAttr(opt, 'selected', '');\n"
        "      const ost = _getOptSt(opt);\n"
        "      ost.dirty = false; ost.sel = !!selected;\n"
        "      return opt;\n"
        "    };\n"
        "    globalThis.Option.prototype = globalThis.HTMLOptionElement.prototype;\n"
        "  }\n"
        "  if (globalThis.HTMLOptGroupElement) {\n"
        "    const ogp = globalThis.HTMLOptGroupElement.prototype;\n"
        "    Object.defineProperties(ogp, {\n"
        "      disabled: { get(){ return _hasAttr(this, 'disabled'); }, set(v){ if (v) _setAttr(this, 'disabled', ''); else _remAttr(this, 'disabled'); }, configurable: true },\n"
        "      label: { get(){ return _rawAttr(this, 'label') || ''; }, set(v){ _setAttr(this, 'label', String(v)); }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  if (globalThis.HTMLSelectElement) {\n"
        "    const sp = globalThis.HTMLSelectElement.prototype;\n"
        "    _installFormProp(sp);\n"
        "    _installConstraintApi(sp);\n"
        "    Object.defineProperties(sp, {\n"
        "      options: { get(){ let c = _selCache.get(this); if (!c) { c = _makeOptionsColl(this); _selCache.set(this, c); } return c; }, configurable: true },\n"
        "      length: { get(){ return _selectOpts(this).length; }, set(v){ _setSelectLength(this, v); }, configurable: true },\n"
        "      multiple: { get(){ return _hasAttr(this, 'multiple'); }, set(v){ if (v) _setAttr(this, 'multiple', ''); else _remAttr(this, 'multiple'); }, configurable: true },\n"
        "      size: { get(){ return _parseNonNegInt(_rawAttr(this, 'size'), 0); }, set(v){ const n = Number(v) >>> 0; _setAttr(this, 'size', String(n <= 2147483647 ? n : 0)); }, configurable: true },\n"
        "      type: { get(){ return _hasAttr(this, 'multiple') ? 'select-multiple' : 'select-one'; }, configurable: true },\n"
        "      required: { get(){ return _hasAttr(this, 'required'); }, set(v){ if (v) _setAttr(this, 'required', ''); else _remAttr(this, 'required'); }, configurable: true },\n"
        "      autocomplete: { get(){ return _parseAutofill(_rawAttr(this, 'autocomplete')); }, set(v){ _setAttr(this, 'autocomplete', String(v)); }, configurable: true },\n"
        "      selectedContentElement: {\n"
        "        get(){ return _getSelectExplicitSc(this); },\n"
        "        set(v){\n"
        "          if (v === null || v === undefined) { _selExplicitSc.delete(this); _remAttr(this, 'selectedcontentelement'); return; }\n"
        "          if (v.nodeType !== 1) throw new TypeError('selectedContentElement must be an Element or null');\n"
        "          _ensureParsedSelectInit(this);\n"
        "          _selExplicitSc.set(this, v);\n"
        "          if (v.localName === 'selectedcontent') _cloneOptionIntoSelectedContent(_getSelectedOpt(this), v);\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      selectedIndex: {\n"
        "        get(){ _updateSelectSelectedness(this, false, null, false, true); const opts = _selectOpts(this); for (let i = 0; i < opts.length; i++) if (_getOptSt(opts[i]).sel) return i; return -1; },\n"
        "        set(v){\n"
        "          const i = v | 0;\n"
        "          const opts = _selectOpts(this);\n"
        "          const prevChosen = opts.find(o => _getOptSt(o).sel) || null;\n"
        "          if (i < 0 || i >= opts.length) { _selUserCleared.add(this); this._gravityHasSel = false; } else { _selUserCleared.delete(this); this._gravityHasSel = true; }\n"
        "          for (let k = 0; k < opts.length; k++) {\n"
        "            const ost = _getOptSt(opts[k]);\n"
        "            ost.dirty = true; ost.sel = (k === i);\n"
        "            if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(opts[k], k === i);\n"
        "          }\n"
        "          _updateSelectSelectedContents(this, true, prevChosen);\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      selectedOptions: {\n"
        "        get(){ let c = _selOptsCollCache.get(this); if (!c) { const self = this; c = _makeSimpleHtmlColl(() => { _updateSelectSelectedness(self, false, null, false, true); return _selectOpts(self).filter(o => _getOptSt(o).sel); }); _selOptsCollCache.set(this, c); } return c; },\n"
        "        configurable: true\n"
        "      },\n"
        "      value: {\n"
        "        get(){ _updateSelectSelectedness(this, false, null, false, true); const opts = _selectOpts(this); const f = opts.find(o => _getOptSt(o).sel); return f ? f.value : ''; },\n"
        "        set(v){\n"
        "          const s = String(v);\n"
        "          const opts = _selectOpts(this);\n"
        "          const prevChosen = opts.find(o => _getOptSt(o).sel) || null;\n"
        "          let matched = false;\n"
        "          for (const o of opts) {\n"
        "            const ost = _getOptSt(o);\n"
        "            const hit = (!matched && o.value === s);\n"
        "            if (hit) matched = true;\n"
        "            ost.dirty = true; ost.sel = hit;\n"
        "            if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(o, hit);\n"
        "          }\n"
        "          if (!matched) { _selUserCleared.add(this); this._gravityHasSel = false; } else { _selUserCleared.delete(this); this._gravityHasSel = true; }\n"
        "          _updateSelectSelectedContents(this, true, prevChosen);\n"
        "        },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "    sp.item = function(i){ return this.options.item(i); };\n"
        "    sp.namedItem = function(n){ return this.options.namedItem(n); };\n"
        "    sp.add = function(el, before=null){ _selectAdd(this, el, before); };\n"
        "    sp.remove = function(idx){ if (arguments.length === 0) { if (this.parentNode) this.parentNode.removeChild(this); return; } _selectRemove(this, idx); };\n"
        "    sp[Symbol.iterator] = function*(){ yield* _selectOpts(this); };\n"
        "    let _inSelProxy = false;\n"
        "    const _selProxyProto = new Proxy(globalThis.HTMLElement.prototype, {\n"
        "      get(t, p, r){\n"
        "        if (!_inSelProxy && _isIdxProp(p) && r && Reflect.get(t, 'localName', r) === 'select') {\n"
        "          _inSelProxy = true;\n"
        "          try { const a = _selectOpts(r); const i = Number(p); return i < a.length ? a[i] : undefined; } finally { _inSelProxy = false; }\n"
        "        }\n"
        "        return Reflect.get(t, p, r);\n"
        "      },\n"
        "      set(t, p, v, r){\n"
        "        if (!_inSelProxy && _isIdxProp(p) && r && Reflect.get(t, 'localName', r) === 'select') {\n"
        "          _inSelProxy = true;\n"
        "          try { _setSelectIndexed(r, Number(p), v); return true; } finally { _inSelProxy = false; }\n"
        "        }\n"
        "        return Reflect.set(t, p, v, r);\n"
        "      },\n"
        "      has(t, p){ return p in t; }\n"
        "    });\n"
        "    Object.setPrototypeOf(sp, _selProxyProto);\n"
        "  }\n";
    js.append(kPost4b);

    /* Chunk 5a: URL reflection, labelable helpers, HTMLInputElement */
    static constexpr std::string_view kPost5 =
        "  const _resolveUrlAttr = (el, attr, emptyUsesDoc=false) => {\n"
        "    const raw = _rawAttr(el, attr);\n"
        "    const base = (el.ownerDocument && el.ownerDocument.baseURI) || (globalThis.document && globalThis.document.baseURI) || (globalThis.location && globalThis.location.href) || '';\n"
        "    if (raw === null || raw === '') {\n"
        "      if (emptyUsesDoc) return (el.ownerDocument && el.ownerDocument.URL) || base;\n"
        "      return '';\n"
        "    }\n"
        "    try { return new globalThis.URL(raw, base).href; } catch(_) { return raw; }\n"
        "  };\n"
        "  const _normButtonType = raw => { const s = _asciiLower(raw); return (s === 'reset' || s === 'button') ? s : 'submit'; };\n"
        "  const _normMethod = (raw, defV) => { const s = _asciiLower(raw); return (s === 'post' || s === 'dialog' || s === 'get') ? s : defV; };\n"
        "  const _normEnctype = (raw, defV) => { const s = _asciiLower(raw); return (s === 'multipart/form-data' || s === 'text/plain' || s === 'application/x-www-form-urlencoded') ? s : defV; };\n"
        "  const _isLabelable = el => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return false;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'input') return _normInputType(_rawAttr(el, 'type')) !== 'hidden';\n"
        "    return ln === 'button' || ln === 'meter' || ln === 'output' || ln === 'progress' || ln === 'select' || ln === 'textarea';\n"
        "  };\n"
        "  const _labelControl = lbl => {\n"
        "    if (!lbl || lbl.localName !== 'label') return null;\n"
        "    const fid = _rawAttr(lbl, 'for');\n"
        "    if (fid !== null) {\n"
        "      if (fid === '') return null;\n"
        "      const root = lbl.getRootNode ? lbl.getRootNode() : (lbl.ownerDocument || document);\n"
        "      if (!root) return null;\n"
        "      let tgt = null;\n"
        "      if (root.getElementById) tgt = root.getElementById(fid);\n"
        "      else {\n"
        "        if (root.nodeType === 1 && _rawAttr(root, 'id') === fid) tgt = root;\n"
        "        else if (root.querySelector) tgt = root.querySelector('[id=\"' + fid.replace(/\"/g, '\\\\\"') + '\"]');\n"
        "      }\n"
        "      return (tgt && _isLabelable(tgt)) ? tgt : null;\n"
        "    }\n"
        "    const stk = [];\n"
        "    for (let c = lbl.lastChild; c; c = c.previousSibling) stk.push(c);\n"
        "    while (stk.length) {\n"
        "      const cur = stk.pop();\n"
        "      if (cur.nodeType !== 1) continue;\n"
        "      if (_isLabelable(cur)) return cur;\n"
        "      for (let c = cur.lastChild; c; c = c.previousSibling) stk.push(c);\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _getLabelsFor = el => {\n"
        "    if (!_isLabelable(el)) return null;\n"
        "    let c = _labelsCache.get(el);\n"
        "    if (!c) {\n"
        "      c = _makeLiveNodeList(() => {\n"
        "        const root = el.getRootNode ? el.getRootNode() : (el.ownerDocument || document);\n"
        "        if (!root) return [];\n"
        "        const res = root.querySelectorAll ? Array.from(root.querySelectorAll('label')).filter(l => _labelControl(l) === el) : [];\n"
        "        if (root.nodeType === 1 && root.localName === 'label' && _labelControl(root) === el) res.unshift(root);\n"
        "        return res;\n"
        "      });\n"
        "      _labelsCache.set(el, c);\n"
        "    }\n"
        "    return c;\n"
        "  };\n"
        "  const _installLabelsProp = proto => {\n"
        "    if (!proto) return;\n"
        "    Object.defineProperty(proto, 'labels', { get(){ return _getLabelsFor(this); }, configurable: true });\n"
        "  };\n"
        "  if (globalThis.HTMLSelectElement) _installLabelsProp(globalThis.HTMLSelectElement.prototype);\n"
        "  const _installFormOverrideAttrs = proto => {\n"
        "    if (!proto) return;\n"
        "    Object.defineProperties(proto, {\n"
        "      formAction: { get(){ return _resolveUrlAttr(this, 'formaction', true); }, set(v){ _setAttr(this, 'formaction', String(v)); }, configurable: true },\n"
        "      formEnctype: { get(){ const a = _rawAttr(this, 'formenctype'); return a === null ? '' : _normEnctype(a, 'application/x-www-form-urlencoded'); }, set(v){ _setAttr(this, 'formenctype', String(v)); }, configurable: true },\n"
        "      formMethod: { get(){ const a = _rawAttr(this, 'formmethod'); return a === null ? '' : _normMethod(a, 'get'); }, set(v){ _setAttr(this, 'formmethod', String(v)); }, configurable: true },\n"
        "      formNoValidate: { get(){ return _hasAttr(this, 'formnovalidate'); }, set(v){ if (v) _setAttr(this, 'formnovalidate', ''); else _remAttr(this, 'formnovalidate'); }, configurable: true },\n"
        "      formTarget: { get(){ return _rawAttr(this, 'formtarget') || ''; }, set(v){ _setAttr(this, 'formtarget', String(v)); }, configurable: true }\n"
        "    });\n"
        "  };\n"
        "  const _pendingSelectEls = [];\n"
        "  let _selectFlushScheduled = false;\n"
        "  const _queueSelectEv = el => {\n"
        "    if (el._gravitySelQueued) return;\n"
        "    el._gravitySelQueued = true;\n"
        "    _pendingSelectEls.push(el);\n"
        "    if (!_selectFlushScheduled) {\n"
        "      _selectFlushScheduled = true;\n"
        "      globalThis.setTimeout(() => {\n"
        "        _selectFlushScheduled = false;\n"
        "        const batch = _pendingSelectEls.splice(0, _pendingSelectEls.length);\n"
        "        for (let i = 0; i < batch.length; i++) {\n"
        "          const item = batch[i];\n"
        "          item._gravitySelQueued = false;\n"
        "          item.dispatchEvent(_makeTrusted(new globalThis.Event('select', { bubbles: true })));\n"
        "        }\n"
        "      }, 0);\n"
        "    }\n"
        "  };\n"
        "  if (globalThis.HTMLInputElement) {\n"
        "    const ip = globalThis.HTMLInputElement.prototype;\n"
        "    _installFormProp(ip);\n"
        "    _installConstraintApi(ip);\n"
        "    _installLabelsProp(ip);\n"
        "    _installFormOverrideAttrs(ip);\n"
        "    const _ensureSel = el => {\n"
        "      const tp = _normInputType(_rawAttr(el, 'type'));\n"
        "      if (!_SELECTION_TYPES.has(tp)) return null;\n"
        "      const st = _getInputSt(el);\n"
        "      const L = _inputCurrentValue(el).length;\n"
        "      if (!st.sel) st.sel = { start: 0, end: 0, dir: 'none' };\n"
        "      st.sel.start = Math.min(st.sel.start, L);\n"
        "      st.sel.end = Math.min(st.sel.end, L);\n"
        "      return st.sel;\n"
        "    };\n"
        "    const _reqSel = el => {\n"
        "      const s = _ensureSel(el);\n"
        "      if (!s) throw new DOMException('Selection does not apply to this input type', 'InvalidStateError');\n"
        "      return s;\n"
        "    };\n"
        "    Object.defineProperties(ip, {\n"
        "      type: { get(){ return _normInputType(_rawAttr(this, 'type')); }, set(v){ _setAttr(this, 'type', String(v)); }, configurable: true },\n"
        "      name: { get(){ return _rawAttr(this, 'name') || ''; }, set(v){ _setAttr(this, 'name', String(v)); }, configurable: true },\n"
        "      defaultValue: { get(){ return _rawAttr(this, 'value') || ''; }, set(v){ _setAttr(this, 'value', String(v)); }, configurable: true },\n"
        "      defaultChecked: { get(){ return _hasAttr(this, 'checked'); }, set(v){ if (v) _setAttr(this, 'checked', ''); else _remAttr(this, 'checked'); }, configurable: true },\n"
        "      defaultIndeterminate: { get(){ return _hasAttr(this, 'defaultindeterminate'); }, set(v){ if (v) _setAttr(this, 'defaultindeterminate', ''); else _remAttr(this, 'defaultindeterminate'); }, configurable: true },\n"
        "      alpha: { get(){ return _hasAttr(this, 'alpha'); }, set(v){ if (v) _setAttr(this, 'alpha', ''); else _remAttr(this, 'alpha'); }, configurable: true },\n"
        "      value: {\n"
        "        get(){ return _inputCurrentValue(this); },\n"
        "        set(v){\n"
        "          const tp = _normInputType(_rawAttr(this, 'type'));\n"
        "          const st = _getInputSt(this);\n"
        "          const ns = String(v === null ? '' : v);\n"
        "          if (tp === 'file') {\n"
        "            if (ns !== '') throw new DOMException('This input element accepts a filename, which may only be programmatically set to the empty string.', 'InvalidStateError');\n"
        "            st.files = _makeFileList([]); return;\n"
        "          }\n"
        "          if (!_VALUE_MODE_VALUE.has(tp)) { _setAttr(this, 'value', ns); return; }\n"
        "          const prev = _inputCurrentValue(this);\n"
        "          const san = _sanitizeFor(this, tp, ns);\n"
        "          st.dirtyVal = true; st.userEdited = false; st.badInput = false; st.val = san;\n"
        "          if (prev !== san) {\n"
        "            if (_SELECTION_TYPES.has(tp)) st.sel = { start: san.length, end: san.length, dir: 'none' };\n"
        "            if (globalThis._gravityHasOpaqueRanges) globalThis._gravityUpdateOpaqueRanges(this, 0, prev.length, san.length);\n"
        "            if (globalThis._gravityApplyInputFilter) globalThis._gravityApplyInputFilter(this, san);\n"
        "          }\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      checked: {\n"
        "        get(){ const st = _getInputSt(this); return st.dirtyChk ? !!st.chk : _hasAttr(this, 'checked'); },\n"
        "        set(v){ const b = !!v; const st = _getInputSt(this); st.dirtyChk = true; st.chk = b; if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(this, b); if (b && this.type === 'radio') _uncheckOtherRadios(this); },\n"
        "        configurable: true\n"
        "      },\n"
        "      indeterminate: {\n"
        "        get(){ const st = _getInputSt(this); return st.dirtyIndet ? !!st.indet : _hasAttr(this, 'defaultindeterminate'); },\n"
        "        set(v){ const b = !!v; const st = _getInputSt(this); st.dirtyIndet = true; st.indet = b; if (globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(this, b); },\n"
        "        configurable: true\n"
        "      },\n"
        "      files: {\n"
        "        get(){ return this.type === 'file' ? _getInputSt(this).files : null; },\n"
        "        set(v){\n"
        "          if (v !== null && !(v instanceof FileList)) throw new TypeError('Failed to set the files property on HTMLInputElement: Failed to convert value to FileList.');\n"
        "          if (this.type === 'file' && v !== null) _getInputSt(this).files = v;\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n";
    js.append(kPost5);
    static constexpr std::string_view kPost5b =
        "      valueAsNumber: {\n"
        "        get(){ const tp = this.type; if (!_NUMERIC_TYPES.has(tp)) return NaN; return globalThis._gravityInputValToNum(tp, this.value); },\n"
        "        set(v){\n"
        "          const n = Number(v);\n"
        "          if (!Number.isNaN(n) && !Number.isFinite(n)) throw new TypeError('The provided double value is non-finite.');\n"
        "          const tp = this.type;\n"
        "          if (!_NUMERIC_TYPES.has(tp)) throw new DOMException('valueAsNumber not supported for this input type', 'InvalidStateError');\n"
        "          if (Number.isNaN(n)) { this.value = ''; return; }\n"
        "          this.value = (tp === 'number') ? String(n) : globalThis._gravityInputNumToVal(tp, n);\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      valueAsDate: {\n"
        "        get(){ const tp = this.type; if (!_DATE_TYPES.has(tp)) return null; const ms = globalThis._gravityInputValToDateMs(tp, this.value); return Number.isFinite(ms) ? new Date(ms) : null; },\n"
        "        set(v){\n"
        "          const tp = this.type;\n"
        "          if (!_DATE_TYPES.has(tp)) throw new DOMException('valueAsDate not supported for this input type', 'InvalidStateError');\n"
        "          if (v === null) { this.value = ''; return; }\n"
        "          if (!(v instanceof Date)) throw new TypeError('valueAsDate requires Date or null');\n"
        "          const ms = v.getTime();\n"
        "          this.value = Number.isFinite(ms) ? globalThis._gravityInputDateMsToVal(tp, ms) : '';\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      selectionStart: { get(){ const s = _ensureSel(this); return s ? s.start : null; }, set(v){ const s = _reqSel(this); const n = Number(v) >>> 0; this.setSelectionRange(n, Math.max(n, s.end), s.dir); }, configurable: true },\n"
        "      selectionEnd: { get(){ const s = _ensureSel(this); return s ? s.end : null; }, set(v){ const s = _reqSel(this); const n = Number(v) >>> 0; this.setSelectionRange(Math.min(s.start, n), n, s.dir); }, configurable: true },\n"
        "      selectionDirection: { get(){ const s = _ensureSel(this); return s ? s.dir : null; }, set(v){ const s = _reqSel(this); const d = String(v); s.dir = (d === 'forward' || d === 'backward' || d === 'none') ? d : 'none'; }, configurable: true },\n"
        "      maxLength: { get(){ return _parseNonNegInt(_rawAttr(this, 'maxlength'), -1); }, set(v){ const n = v | 0; if (n < 0) throw new DOMException('maxLength cannot be negative', 'IndexSizeError'); _setAttr(this, 'maxlength', String(n)); }, configurable: true },\n"
        "      minLength: { get(){ return _parseNonNegInt(_rawAttr(this, 'minlength'), -1); }, set(v){ const n = v | 0; if (n < 0) throw new DOMException('minLength cannot be negative', 'IndexSizeError'); _setAttr(this, 'minlength', String(n)); }, configurable: true },\n"
        "      size: { get(){ const n = _parseNonNegInt(_rawAttr(this, 'size'), 0); return n > 0 ? n : globalThis._gravityFormDefInputSize; }, set(v){ const n = v | 0; if (n <= 0) throw new DOMException('size must be > 0', 'IndexSizeError'); _setAttr(this, 'size', String(n)); }, configurable: true },\n"
        "      multiple: { get(){ return _hasAttr(this, 'multiple'); }, set(v){ if (v) _setAttr(this, 'multiple', ''); else _remAttr(this, 'multiple'); }, configurable: true },\n"
        "      required: { get(){ return _hasAttr(this, 'required'); }, set(v){ if (v) _setAttr(this, 'required', ''); else _remAttr(this, 'required'); }, configurable: true },\n"
        "      readOnly: { get(){ return _hasAttr(this, 'readonly'); }, set(v){ if (v) _setAttr(this, 'readonly', ''); else _remAttr(this, 'readonly'); }, configurable: true },\n"
        "      list: { get(){ const id = _rawAttr(this, 'list'); if (!id) return null; const r = this.getRootNode ? this.getRootNode() : document; const t = r && r.getElementById ? r.getElementById(id) : null; return (t && t.localName === 'datalist') ? t : null; }, configurable: true },\n"
        "      scrollLeft: {\n"
        "        get(){ const st = _getInputSt(this); return st.scrollL || 0; },\n"
        "        set(v){\n"
        "          const st = _getInputSt(this);\n"
        "          let n = Number(v);\n"
        "          if (!Number.isFinite(n) || n <= 0) { st.scrollL = 0; return; }\n"
        "          if (!_SELECTION_TYPES.has(this.type)) { st.scrollL = 0; return; }\n"
        "          const val = _inputCurrentValue(this);\n"
        "          const fs = (globalThis.getComputedStyle ? parseFloat(globalThis.getComputedStyle(this).fontSize) : 0) || 16;\n"
        "          const rect = this.getBoundingClientRect ? this.getBoundingClientRect() : null;\n"
        "          const cw = (rect && rect.width > 0) ? rect.width : 150;\n"
        "          const maxSl = Math.max(0, Math.round(val.length * fs * 0.6 - cw));\n"
        "          st.scrollL = Math.min(n, maxSl);\n"
        "        },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "    for (const [prop, attr] of [['min','min'],['max','max'],['step','step'],['pattern','pattern'],['placeholder','placeholder'],['accept','accept'],['alt','alt'],['dirName','dirname']]) {\n"
        "      Object.defineProperty(ip, prop, { get(){ return _rawAttr(this, attr) || ''; }, set(v){ _setAttr(this, attr, String(v)); }, configurable: true });\n"
        "    }\n"
        "    Object.defineProperty(ip, 'autocomplete', { get(){ return _parseAutofill(_rawAttr(this, 'autocomplete'), this.type === 'hidden'); }, set(v){ _setAttr(this, 'autocomplete', String(v)); }, configurable: true });\n"
        "    for (const dm of ['width','height']) {\n"
        "      Object.defineProperty(ip, dm, { get(){ if (this.type !== 'image') return 0; return _parseNonNegInt(_rawAttr(this, dm), 0); }, set(v){ const u = Number(v) >>> 0; _setAttr(this, dm, String(u <= 2147483647 ? u : 0)); }, configurable: true });\n"
        "    }\n"
        "    Object.defineProperty(ip, 'src', { get(){ return _resolveUrlAttr(this, 'src', false); }, set(v){ _setAttr(this, 'src', String(v)); }, configurable: true });\n"
        "    ip.stepUp = function(n=1){ const nv = globalThis._gravityInputStepUpDown(this.type, this.value, _rawAttr(this,'value'), _rawAttr(this,'min'), _rawAttr(this,'max'), _rawAttr(this,'step'), Number(n), true); this.value = nv; };\n"
        "    ip.stepDown = function(n=1){ const nv = globalThis._gravityInputStepUpDown(this.type, this.value, _rawAttr(this,'value'), _rawAttr(this,'min'), _rawAttr(this,'max'), _rawAttr(this,'step'), Number(n), false); this.value = nv; };\n"
        "    ip.setSelectionRange = function(start, end, dir='none'){\n"
        "      const s = _reqSel(this);\n"
        "      const L = _inputCurrentValue(this).length;\n"
        "      let st = Math.min(L, Number(start) >>> 0), en = Math.min(L, Number(end) >>> 0);\n"
        "      if (st > en) st = en;\n"
        "      const d = String(dir || 'none');\n"
        "      s.start = st; s.end = en; s.dir = (d === 'forward' || d === 'backward' || d === 'none') ? d : 'none';\n"
        "    };\n"
        "    ip.select = function(){\n"
        "      const tp = this.type;\n"
        "      if (_SELECTION_TYPES.has(tp)) {\n"
        "        const L = _inputCurrentValue(this).length;\n"
        "        this.setSelectionRange(0, L, 'none');\n"
        "        _queueSelectEv(this);\n"
        "      }\n"
        "    };\n"
        "    ip.setRangeText = function(rep, start, end, selMode='preserve'){\n"
        "      if (arguments.length < 1 || arguments.length === 2) throw new TypeError('Invalid arguments to setRangeText');\n"
        "      const s = _reqSel(this);\n"
        "      const oldVal = _inputCurrentValue(this), len = oldVal.length;\n"
        "      const rs = String(rep == null ? '' : rep);\n"
        "      let st = (arguments.length < 2) ? s.start : (Number(start) >>> 0);\n"
        "      let en = (arguments.length < 3) ? s.end : (Number(end) >>> 0);\n"
        "      if (st > en) throw new DOMException('IndexSizeError', 'IndexSizeError');\n"
        "      if (st > len) st = len; if (en > len) en = len;\n"
        "      const oldStart = s.start, oldEnd = s.end;\n"
        "      const nextRaw = oldVal.slice(0, st) + rs + oldVal.slice(en);\n"
        "      const san = _sanitizeFor(this, this.type, nextRaw);\n"
        "      const ist = _getInputSt(this); ist.dirtyVal = true; ist.val = san;\n"
        "      if (globalThis._gravityHasOpaqueRanges) globalThis._gravityUpdateOpaqueRanges(this, st, en - st, rs.length);\n"
        "      const m = String(selMode || 'preserve');\n"
        "      if (m === 'select') this.setSelectionRange(st, st + rs.length);\n"
        "      else if (m === 'start') this.setSelectionRange(st, st);\n"
        "      else if (m === 'end') this.setSelectionRange(st + rs.length, st + rs.length);\n"
        "      else if (m === 'preserve') {\n"
        "        const delta = rs.length - (en - st);\n"
        "        let ns = oldStart, ne = oldEnd;\n"
        "        if (ns > en) ns += delta; else if (ns > st) ns = st;\n"
        "        if (ne > en) ne += delta; else if (ne > st) ne = st + rs.length;\n"
        "        this.setSelectionRange(ns, ne, s.dir);\n"
        "      } else throw new TypeError('Invalid selectionMode');\n"
        "    };\n"
        "    ip.createValueRange = function(start, end){\n"
        "      if (arguments.length < 2) throw new TypeError('createValueRange requires 2 arguments');\n"
        "      if (!_SELECTION_TYPES.has(this.type)) throw new DOMException('NotSupportedError', 'NotSupportedError');\n"
        "      const len = _inputCurrentValue(this).length;\n"
        "      const s = Number(start) >>> 0, e = Number(end) >>> 0;\n"
        "      if (s > len || e > len) throw new DOMException('IndexSizeError', 'IndexSizeError');\n"
        "      return globalThis._gravityRegisterOpaque(this, s, s > e ? s : e);\n"
        "    };\n"
        "  }\n";
    js.append(kPost5b);

    /* Chunk 6a: HTMLTextAreaElement, HTMLButtonElement, HTMLFieldSetElement */
    static constexpr std::string_view kPost6 =
        "  const _getTaSt = el => {\n"
        "    let st = _taState.get(el);\n"
        "    if (!st) { st = { dirty: false, raw: '', userEdited: false, sel: null }; _taState.set(el, st); }\n"
        "    return st;\n"
        "  };\n"
        "  const _childTextContent = el => { let s = ''; for (let c = el.firstChild; c; c = c.nextSibling) if (c.nodeType === 3) s += (c.data || ''); return s; };\n"
        "  const _taApiVal = el => {\n"
        "    const st = _getTaSt(el);\n"
        "    const raw = st.dirty ? st.raw : _childTextContent(el);\n"
        "    return _normLf(raw);\n"
        "  };\n"
        "  if (globalThis.HTMLTextAreaElement) {\n"
        "    const tp = globalThis.HTMLTextAreaElement.prototype;\n"
        "    _installFormProp(tp);\n"
        "    _installConstraintApi(tp);\n"
        "    _installLabelsProp(tp);\n"
        "    const _taSel = el => {\n"
        "      const st = _getTaSt(el);\n"
        "      const curV = _taApiVal(el), L = curV.length;\n"
        "      if (!st.sel) st.sel = { start: 0, end: 0, dir: 'none' };\n"
        "      if (!st.dirty && st.lastCleanVal !== undefined && st.lastCleanVal !== curV) {\n"
        "        st.sel.start = 0; st.sel.end = 0; st.sel.dir = 'none';\n"
        "      }\n"
        "      st.lastCleanVal = curV;\n"
        "      st.sel.start = Math.min(st.sel.start, L); st.sel.end = Math.min(st.sel.end, L);\n"
        "      return st.sel;\n"
        "    };\n"
        "    Object.defineProperties(tp, {\n"
        "      type: { get(){ return 'textarea'; }, configurable: true },\n"
        "      defaultValue: { get(){ return _childTextContent(this); }, set(v){ this.textContent = String(v); }, configurable: true },\n"
        "      value: {\n"
        "        get(){ return _taApiVal(this); },\n"
        "        set(v){\n"
        "          const prev = _taApiVal(this);\n"
        "          const ns = String(v === null ? '' : v);\n"
        "          const st = _getTaSt(this);\n"
        "          st.dirty = true; st.userEdited = false; st.raw = ns;\n"
        "          const api = _normLf(ns);\n"
        "          if (prev !== api) {\n"
        "            st.sel = { start: api.length, end: api.length, dir: 'none' };\n"
        "            if (globalThis._gravityHasOpaqueRanges) globalThis._gravityUpdateOpaqueRanges(this, 0, prev.length, api.length);\n"
        "          }\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      textLength: { get(){ return _taApiVal(this).length; }, configurable: true },\n"
        "      cols: { get(){ const n = _parseNonNegInt(_rawAttr(this, 'cols'), 0); return n > 0 ? n : globalThis._gravityFormDefTaCols; }, set(v){ const n = Number(v) >>> 0; _setAttr(this, 'cols', String(n > 0 && n <= 2147483647 ? n : globalThis._gravityFormDefTaCols)); }, configurable: true },\n"
        "      rows: { get(){ const n = _parseNonNegInt(_rawAttr(this, 'rows'), 0); return n > 0 ? n : globalThis._gravityFormDefTaRows; }, set(v){ const n = Number(v) >>> 0; _setAttr(this, 'rows', String(n > 0 && n <= 2147483647 ? n : globalThis._gravityFormDefTaRows)); }, configurable: true },\n"
        "      maxLength: { get(){ return _parseNonNegInt(_rawAttr(this, 'maxlength'), -1); }, set(v){ const n = v | 0; if (n < 0) throw new DOMException('maxLength cannot be negative', 'IndexSizeError'); _setAttr(this, 'maxlength', String(n)); }, configurable: true },\n"
        "      minLength: { get(){ return _parseNonNegInt(_rawAttr(this, 'minlength'), -1); }, set(v){ const n = v | 0; if (n < 0) throw new DOMException('minLength cannot be negative', 'IndexSizeError'); _setAttr(this, 'minlength', String(n)); }, configurable: true },\n"
        "      wrap: { get(){ return _rawAttr(this, 'wrap') || ''; }, set(v){ _setAttr(this, 'wrap', String(v)); }, configurable: true },\n"
        "      dirName: { get(){ return _rawAttr(this, 'dirname') || ''; }, set(v){ _setAttr(this, 'dirname', String(v)); }, configurable: true },\n"
        "      autocomplete: { get(){ return _parseAutofill(_rawAttr(this, 'autocomplete')); }, set(v){ _setAttr(this, 'autocomplete', String(v)); }, configurable: true },\n"
        "      required: { get(){ return _hasAttr(this, 'required'); }, set(v){ if (v) _setAttr(this, 'required', ''); else _remAttr(this, 'required'); }, configurable: true },\n"
        "      readOnly: { get(){ return _hasAttr(this, 'readonly'); }, set(v){ if (v) _setAttr(this, 'readonly', ''); else _remAttr(this, 'readonly'); }, configurable: true },\n"
        "      placeholder: { get(){ return _rawAttr(this, 'placeholder') || ''; }, set(v){ _setAttr(this, 'placeholder', String(v)); }, configurable: true },\n"
        "      selectionStart: { get(){ return _taSel(this).start; }, set(v){ const s = _taSel(this); const n = Number(v) >>> 0; this.setSelectionRange(n, Math.max(n, s.end), s.dir); }, configurable: true },\n"
        "      selectionEnd: { get(){ return _taSel(this).end; }, set(v){ const s = _taSel(this); const n = Number(v) >>> 0; this.setSelectionRange(Math.min(s.start, n), n, s.dir); }, configurable: true },\n"
        "      selectionDirection: { get(){ return _taSel(this).dir; }, set(v){ const s = _taSel(this); const d = String(v); s.dir = (d === 'forward' || d === 'backward' || d === 'none') ? d : 'none'; }, configurable: true }\n"
        "    });\n"
        "    tp.setSelectionRange = function(start, end, dir='none'){\n"
        "      const s = _taSel(this); const L = _taApiVal(this).length;\n"
        "      let st = Math.min(L, Number(start) >>> 0), en = Math.min(L, Number(end) >>> 0);\n"
        "      if (st > en) st = en; const d = String(dir || 'none');\n"
        "      s.start = st; s.end = en; s.dir = (d === 'forward' || d === 'backward' || d === 'none') ? d : 'none';\n"
        "    };\n"
        "    tp.select = function(){ const s = _taSel(this); const prevS = s.start, prevE = s.end; const L = _taApiVal(this).length; this.setSelectionRange(0, L, 'none'); if (prevS !== 0 || prevE !== L) _queueSelectEv(this); };\n"
        "    tp.setRangeText = function(rep, start, end, selMode='preserve'){\n"
        "      if (arguments.length < 1 || arguments.length === 2) throw new TypeError('Invalid arguments to setRangeText');\n"
        "      const s = _taSel(this); const oldVal = _taApiVal(this), len = oldVal.length;\n"
        "      const rs = String(rep == null ? '' : rep);\n"
        "      let st = (arguments.length < 2) ? s.start : (Number(start) >>> 0);\n"
        "      let en = (arguments.length < 3) ? s.end : (Number(end) >>> 0);\n"
        "      if (st > en) throw new DOMException('IndexSizeError', 'IndexSizeError');\n"
        "      if (st > len) st = len; if (en > len) en = len;\n"
        "      const oldStart = s.start, oldEnd = s.end;\n"
        "      const nextVal = oldVal.slice(0, st) + rs + oldVal.slice(en);\n"
        "      const tst = _getTaSt(this); tst.dirty = true; tst.raw = nextVal;\n"
        "      if (globalThis._gravityHasOpaqueRanges) globalThis._gravityUpdateOpaqueRanges(this, st, en - st, rs.length);\n"
        "      const m = String(selMode || 'preserve');\n"
        "      if (m === 'select') this.setSelectionRange(st, st + rs.length);\n"
        "      else if (m === 'start') this.setSelectionRange(st, st);\n"
        "      else if (m === 'end') this.setSelectionRange(st + rs.length, st + rs.length);\n"
        "      else if (m === 'preserve') {\n"
        "        const delta = rs.length - (en - st);\n"
        "        let ns = oldStart, ne = oldEnd;\n"
        "        if (ns > en) ns += delta; else if (ns > st) ns = st;\n"
        "        if (ne > en) ne += delta; else if (ne > st) ne = st + rs.length;\n"
        "        this.setSelectionRange(ns, ne, s.dir);\n"
        "      } else throw new TypeError('Invalid selectionMode');\n"
        "    };\n"
        "    tp.createValueRange = function(start, end){\n"
        "      if (arguments.length < 2) throw new TypeError('createValueRange requires 2 arguments');\n"
        "      const len = _taApiVal(this).length;\n"
        "      const s = Number(start) >>> 0, e = Number(end) >>> 0;\n"
        "      if (s > len || e > len) throw new DOMException('IndexSizeError', 'IndexSizeError');\n"
        "      return globalThis._gravityRegisterOpaque(this, s, s > e ? s : e);\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.HTMLButtonElement) {\n"
        "    const bp = globalThis.HTMLButtonElement.prototype;\n"
        "    _installFormProp(bp);\n"
        "    _installConstraintApi(bp);\n"
        "    _installLabelsProp(bp);\n"
        "    _installFormOverrideAttrs(bp);\n"
        "    Object.defineProperties(bp, {\n"
        "      type: { get(){ const a = _rawAttr(this, 'type'); const s = _asciiLower(a); if (s === 'submit' || s === 'reset' || s === 'button') return s; if (_hasAttr(this, 'commandfor') || _hasAttr(this, 'command') || (this.parentElement && this.parentElement.localName === 'select')) return 'button'; return 'submit'; }, set(v){ _setAttr(this, 'type', String(v)); }, configurable: true },\n"
        "      command: { get(){ return _rawAttr(this, 'command') || ''; }, set(v){ _setAttr(this, 'command', String(v)); }, configurable: true },\n"
        "      commandfor: { get(){ return _rawAttr(this, 'commandfor') || ''; }, set(v){ _setAttr(this, 'commandfor', String(v)); }, configurable: true },\n"
        "      commandForElement: { get(){ const id = _rawAttr(this, 'commandfor'); if (!id) return null; const r = this.getRootNode ? this.getRootNode() : document; return (r && r.getElementById) ? r.getElementById(id) : null; }, set(v){ if (v === null || v === undefined) _remAttr(this, 'commandfor'); else if (v && v.id) _setAttr(this, 'commandfor', v.id); }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  if (globalThis.HTMLFieldSetElement) {\n"
        "    const fsp = globalThis.HTMLFieldSetElement.prototype;\n"
        "    _installFormProp(fsp);\n"
        "    _installConstraintApi(fsp);\n"
        "    Object.defineProperties(fsp, {\n"
        "      type: { get(){ return 'fieldset'; }, configurable: true },\n"
        "      elements: {\n"
        "        get(){\n"
        "          let c = _fsElemsCache.get(this);\n"
        "          if (!c) {\n"
        "            const fs = this;\n"
        "            c = _makeSimpleHtmlColl(() => Array.from(fs.querySelectorAll('button,fieldset,input,object,output,select,textarea')).filter(e => e.namespaceURI === 'http://www.w3.org/1999/xhtml' && !(e.localName === 'input' && e.type === 'image')));\n"
        "            _fsElemsCache.set(this, c);\n"
        "          }\n"
        "          return c;\n"
        "        },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "  }\n";
    js.append(kPost6);
    static constexpr std::string_view kPost6b =
        "  if (globalThis.HTMLLegendElement) { _installFormProp(globalThis.HTMLLegendElement.prototype); }\n"
        "  if (globalThis.HTMLLabelElement) {\n"
        "    const lp = globalThis.HTMLLabelElement.prototype;\n"
        "    Object.defineProperties(lp, {\n"
        "      htmlFor: { get(){ return _rawAttr(this, 'for') || ''; }, set(v){ _setAttr(this, 'for', String(v)); }, configurable: true },\n"
        "      control: { get(){ return _labelControl(this); }, configurable: true },\n"
        "      form: { get(){ const c = _labelControl(this); return (c && 'form' in c) ? c.form : null; }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  if (globalThis.HTMLObjectElement) { _installFormProp(globalThis.HTMLObjectElement.prototype); _installConstraintApi(globalThis.HTMLObjectElement.prototype); }\n"
        "  if (globalThis.HTMLOutputElement) {\n"
        "    const outp = globalThis.HTMLOutputElement.prototype;\n"
        "    _installFormProp(outp);\n"
        "    _installConstraintApi(outp);\n"
        "    _installLabelsProp(outp);\n"
        "    const _outDef = new WeakMap();\n"
        "    const _outForCache = new WeakMap();\n"
        "    const _makeHtmlForList = el => {\n"
        "      const toks = () => { const raw = _rawAttr(el, 'for') || ''; const out = []; for (const t of raw.trim().split(/[ \\t\\n\\f\\r]+/)) if (t && !out.includes(t)) out.push(t); return out; };\n"
        "      const write = arr => _setAttr(el, 'for', arr.join(' '));\n"
        "      const base = (globalThis.DOMTokenList && globalThis.DOMTokenList.prototype) ? Object.create(globalThis.DOMTokenList.prototype) : {};\n"
        "      const api = {\n"
        "        get value(){ return _rawAttr(el, 'for') || ''; },\n"
        "        set value(v){ _setAttr(el, 'for', String(v)); },\n"
        "        get length(){ return toks().length; },\n"
        "        item(i){ const a = toks(); const idx = Number(i) >>> 0; return idx < a.length ? a[idx] : null; },\n"
        "        contains(t){ return toks().includes(String(t)); },\n"
        "        add(...args){ const a = toks(); for (const x of args) { const s = String(x); if (!a.includes(s)) a.push(s); } write(a); },\n"
        "        remove(...args){ const rm = new Set(args.map(String)); write(toks().filter(x => !rm.has(x))); },\n"
        "        toggle(t, force){ const s = String(t); const a = toks(); const has = a.includes(s); if (force === true) { if (!has) { a.push(s); write(a); } return true; } if (force === false) { if (has) write(a.filter(x => x !== s)); return false; } if (has) { write(a.filter(x => x !== s)); return false; } a.push(s); write(a); return true; },\n"
        "        replace(o, n){ const a = toks(); const i = a.indexOf(String(o)); if (i < 0) return false; a[i] = String(n); write(a); return true; },\n"
        "        toString(){ return _rawAttr(el, 'for') || ''; },\n"
        "        [Symbol.iterator](){ return toks()[Symbol.iterator](); }\n"
        "      };\n"
        "      return new Proxy(Object.assign(base, api), { get(t, p, r){ if (_isIdxProp(p)) { const a = toks(); const i = Number(p); return i < a.length ? a[i] : undefined; } return Reflect.get(t, p, t); }, set(t, p, v, r){ return Reflect.set(t, p, v, t); } });\n"
        "    };\n"
        "    Object.defineProperties(outp, {\n"
        "      type: { get(){ return 'output'; }, configurable: true },\n"
        "      htmlFor: { get(){ let l = _outForCache.get(this); if (!l) { l = globalThis._gravityMakeDtl ? globalThis._gravityMakeDtl(this, 'for', null) : _makeHtmlForList(this); _outForCache.set(this, l); } return l; }, set(v){ this.htmlFor.value = String(v); }, configurable: true },\n"
        "      defaultValue: {\n"
        "        get(){ return _outDef.has(this) ? _outDef.get(this) : (this.textContent || ''); },\n"
        "        set(v){ const s = String(v); if (_outDef.has(this)) _outDef.set(this, s); else this.textContent = s; },\n"
        "        configurable: true\n"
        "      },\n"
        "      value: {\n"
        "        get(){ return this.textContent || ''; },\n"
        "        set(v){ if (!_outDef.has(this)) _outDef.set(this, this.textContent || ''); this.textContent = String(v); },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "    globalThis._gravityResetOutput = o => { const dv = _outDef.has(o) ? _outDef.get(o) : (o.textContent || ''); _outDef.delete(o); o.textContent = dv; };\n"
        "  }\n"
        "  if (globalThis.HTMLMeterElement) {\n"
        "    const mp = globalThis.HTMLMeterElement.prototype;\n"
        "    _installLabelsProp(mp);\n"
        "    const _pf = (el, a, defV) => { const r = _rawAttr(el, a); if (r === null) return defV; const n = globalThis._gravityParseHtmlFloat(r, true); return Number.isFinite(n) ? n : defV; };\n"
        "    const _setFinite = (el, a, v) => { const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite float'); _setAttr(el, a, String(n)); };\n"
        "    Object.defineProperties(mp, {\n"
        "      min: { get(){ return _pf(this, 'min', 0); }, set(v){ _setFinite(this, 'min', v); }, configurable: true },\n"
        "      max: { get(){ const mn = this.min; const mx = _pf(this, 'max', 1); return Math.max(mn, mx); }, set(v){ _setFinite(this, 'max', v); }, configurable: true },\n"
        "      value: { get(){ const mn = this.min, mx = this.max; const v = _pf(this, 'value', 0); return Math.min(mx, Math.max(mn, v)); }, set(v){ _setFinite(this, 'value', v); }, configurable: true },\n"
        "      low: { get(){ const mn = this.min, mx = this.max; const lo = _pf(this, 'low', mn); return Math.min(mx, Math.max(mn, lo)); }, set(v){ _setFinite(this, 'low', v); }, configurable: true },\n"
        "      high: { get(){ const mn = this.min, mx = this.max, lo = this.low; const hi = _pf(this, 'high', mx); return Math.min(mx, Math.max(lo, hi)); }, set(v){ _setFinite(this, 'high', v); }, configurable: true },\n"
        "      optimum: { get(){ const mn = this.min, mx = this.max; const op = _pf(this, 'optimum', (mn + mx) / 2); return Math.min(mx, Math.max(mn, op)); }, set(v){ _setFinite(this, 'optimum', v); }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  if (globalThis.HTMLProgressElement) {\n"
        "    const pp = globalThis.HTMLProgressElement.prototype;\n"
        "    _installLabelsProp(pp);\n"
        "    const _pfPos = (el, a, defV) => { const r = _rawAttr(el, a); if (r === null) return defV; const n = globalThis._gravityParseHtmlFloat(r, true); return (Number.isFinite(n) && n > 0) ? n : defV; };\n"
        "    const _pfNonNeg = (el, a, defV) => { const r = _rawAttr(el, a); if (r === null) return defV; const n = globalThis._gravityParseHtmlFloat(r, true); return (Number.isFinite(n) && n >= 0) ? n : defV; };\n"
        "    Object.defineProperties(pp, {\n"
        "      max: { get(){ return _pfPos(this, 'max', 1); }, set(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite float'); if (n > 0) _setAttr(this, 'max', String(n)); }, configurable: true },\n"
        "      value: { get(){ if (!_hasAttr(this, 'value')) return 0; const mx = this.max; return Math.min(mx, _pfNonNeg(this, 'value', 0)); }, set(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite float'); _setAttr(this, 'value', String(n < 0 ? 0 : n)); }, configurable: true },\n"
        "      position: { get(){ if (!_hasAttr(this, 'value')) return -1; const mx = this.max; return mx > 0 ? this.value / mx : 0; }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  if (!globalThis.HTMLRangeGroupElement && globalThis.HTMLElement) {\n"
        "    class HTMLRangeGroupElement extends globalThis.HTMLElement {}\n"
        "    const rgp = HTMLRangeGroupElement.prototype;\n"
        "    _installFormProp(rgp);\n"
        "    _installConstraintApi(rgp);\n"
        "    Object.defineProperties(rgp, {\n"
        "      type: { get(){ return 'rangegroup'; }, configurable: true },\n"
        "      disabled: { get(){ return _hasAttr(this, 'disabled'); }, set(v){ if (v) _setAttr(this, 'disabled', ''); else _remAttr(this, 'disabled'); }, configurable: true },\n"
        "      name: { get(){ return _rawAttr(this, 'name') || ''; }, set(v){ _setAttr(this, 'name', String(v)); }, configurable: true },\n"
        "      min: { get(){ return _rawAttr(this, 'min') || ''; }, set(v){ _setAttr(this, 'min', String(v)); }, configurable: true },\n"
        "      max: { get(){ return _rawAttr(this, 'max') || ''; }, set(v){ _setAttr(this, 'max', String(v)); }, configurable: true },\n"
        "      stepBetween: { get(){ return _rawAttr(this, 'stepbetween') || ''; }, set(v){ _setAttr(this, 'stepbetween', String(v)); }, configurable: true }\n"
        "    });\n"
        "    Object.defineProperty(rgp, Symbol.toStringTag, { value: 'HTMLRangeGroupElement', configurable: true });\n"
        "    globalThis.HTMLRangeGroupElement = HTMLRangeGroupElement;\n"
        "  }\n"
        "  if (!globalThis.HTMLSelectedContentElement && globalThis.HTMLElement) {\n"
        "    class HTMLSelectedContentElement extends globalThis.HTMLElement {}\n"
        "    Object.defineProperty(HTMLSelectedContentElement.prototype, Symbol.toStringTag, { value: 'HTMLSelectedContentElement', configurable: true });\n"
        "    globalThis.HTMLSelectedContentElement = HTMLSelectedContentElement;\n"
        "  }\n"
        "  const _upgradeFormCustomTag = root => {\n"
        "    if (!root) return;\n"
        "    const upOne = el => {\n"
        "      if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return;\n"
        "      if (el.localName === 'rangegroup' && globalThis.HTMLRangeGroupElement && Object.getPrototypeOf(el) !== globalThis.HTMLRangeGroupElement.prototype) Object.setPrototypeOf(el, globalThis.HTMLRangeGroupElement.prototype);\n"
        "      else if (el.localName === 'selectedcontent' && globalThis.HTMLSelectedContentElement && Object.getPrototypeOf(el) !== globalThis.HTMLSelectedContentElement.prototype) Object.setPrototypeOf(el, globalThis.HTMLSelectedContentElement.prototype);\n"
        "    };\n"
        "    upOne(root);\n"
        "    if (root.querySelectorAll) {\n"
        "      for (const el of root.querySelectorAll('rangegroup,selectedcontent')) upOne(el);\n"
        "    }\n"
        "  };\n"
        "  if (globalThis.HTMLDataListElement) {\n"
        "    Object.defineProperty(globalThis.HTMLDataListElement.prototype, 'options', {\n"
        "      get(){ let c = _dlOptsCache.get(this); if (!c) { const d = this; c = _makeSimpleHtmlColl(() => Array.from(d.querySelectorAll('option'))); _dlOptsCache.set(this, c); } return c; },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n";
    js.append(kPost6b);

    /* Chunk 7a: Form listed elements, FormData builder */
    static constexpr std::string_view kPost7 =
        "  const _collectFormListed = form => {\n"
        "    const sel = 'button,fieldset,input,object,output,select,textarea,rangegroup';\n"
        "    const root = form.getRootNode ? form.getRootNode() : (form.ownerDocument || globalThis.document);\n"
        "    const out = [];\n"
        "    if (root && root.querySelectorAll) {\n"
        "      for (const e of root.querySelectorAll(sel)) {\n"
        "        if (e.namespaceURI === 'http://www.w3.org/1999/xhtml' && _resolveFormOwner(e, false) === form) out.push(e);\n"
        "      }\n"
        "    }\n"
        "    if (root && root.host && _shadowRefTarget.has(root.host)) {\n"
        "      const info = _shadowRefTarget.get(root.host);\n"
        "      if (info && info.refTarget === _rawAttr(form, 'id')) {\n"
        "        const hRoot = root.host.getRootNode ? root.host.getRootNode() : (root.host.ownerDocument || globalThis.document);\n"
        "        if (hRoot && hRoot !== root && hRoot.querySelectorAll) {\n"
        "          for (const e of hRoot.querySelectorAll(sel)) {\n"
        "            if (e.namespaceURI === 'http://www.w3.org/1999/xhtml' && _resolveFormOwner(e, false) === form && !out.includes(e)) out.push(e);\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return out;\n"
        "  };\n"
        "  const _collectFormElements = form => _collectFormListed(form).filter(e => !(e.localName === 'input' && e.type === 'image'));\n"
        "  const _collectFormNamedAll = form => {\n"
        "    const root = form.getRootNode ? form.getRootNode() : (form.ownerDocument || globalThis.document);\n"
        "    if (!root || !root.querySelectorAll) return [];\n"
        "    return Array.from(root.querySelectorAll('button,fieldset,input,object,output,select,textarea,rangegroup,img')).filter(e => e.namespaceURI === 'http://www.w3.org/1999/xhtml' && !(e.localName === 'input' && e.type === 'image') && _resolveFormOwner(e, false) === form);\n"
        "  };\n"
        "  const _isSubmitButton = el => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return false;\n"
        "    if (el.localName === 'button') return _normButtonType(_rawAttr(el, 'type')) === 'submit';\n"
        "    if (el.localName === 'input') { const t = _normInputType(_rawAttr(el, 'type')); return t === 'submit' || t === 'image'; }\n"
        "    return false;\n"
        "  };\n"
        "  const _constructingEntryList = new WeakSet();\n"
        "  globalThis._gravityBuildFormData = (fd, form, submitter) => {\n"
        "    if (!form || form.nodeType !== 1 || form.namespaceURI !== 'http://www.w3.org/1999/xhtml' || form.localName !== 'form') throw new TypeError('FormData form must be HTMLFormElement');\n"
        "    if (submitter !== undefined && submitter !== null) {\n"
        "      if (!_isSubmitButton(submitter)) throw new TypeError('The specified element is not a submit button.');\n"
        "      if (submitter.form !== form) throw new DOMException('The specified element is not owned by this form element.', 'NotFoundError');\n"
        "    }\n"
        "    if (_constructingEntryList.has(form)) return;\n"
        "    _constructingEntryList.add(form);\n"
        "    try {\n"
        "      const controls = _collectFormListed(form);\n"
        "      for (const el of controls) {\n"
        "        const ln = el.localName;\n"
        "        if (ln === 'fieldset' || ln === 'output' || ln === 'object' || ln === 'rangegroup') continue;\n"
        "        if (globalThis._gravityFormIsDisabled(el) || globalThis._gravityFormInDatalist(el)) continue;\n"
        "        if (_isSubmitButton(el) && el !== submitter) continue;\n"
        "        if (ln === 'button' && el !== submitter) continue;\n"
        "        if (ln === 'input' && (el.type === 'reset' || el.type === 'button') && el !== submitter) continue;\n"
        "        if (ln === 'input' && (el.type === 'checkbox' || el.type === 'radio') && !el.checked) continue;\n"
        "        const nm = _rawAttr(el, 'name') || '';\n"
        "        if (ln === 'input' && el.type === 'image') {\n"
        "          const px = nm ? (nm + '.x') : 'x', py = nm ? (nm + '.y') : 'y';\n"
        "          fd.append(px, '0'); fd.append(py, '0'); continue;\n"
        "        }\n"
        "        if (nm === '') continue;\n"
        "        if (ln === 'select') {\n"
        "          for (const opt of _selectOpts(el)) {\n"
        "            if (opt.selected && !globalThis._gravityFormIsDisabled(opt)) fd.append(nm, opt.value);\n"
        "          }\n"
        "        } else if (ln === 'input' && el.type === 'file') {\n"
        "          const fs = el.files;\n"
        "          if (fs && fs.length > 0) { for (let i = 0; i < fs.length; i++) fd.append(nm, fs[i]); }\n"
        "          else { fd.append(nm, new globalThis.File([], '', { type: 'application/octet-stream' })); }\n"
        "        } else if (ln === 'input' && el.type === 'hidden' && _asciiLower(nm) === '_charset_') {\n"
        "          fd.append(nm, 'UTF-8');\n"
        "        } else if (ln === 'textarea') {\n"
        "          fd.append(nm, _normCrlf(el.value || ''));\n"
        "        } else {\n"
        "          const v = (ln === 'input' && (el.type === 'checkbox' || el.type === 'radio')) ? (_rawAttr(el, 'value') !== null ? _rawAttr(el, 'value') : 'on') : (el.value || '');\n"
        "          fd.append(nm, v);\n"
        "        }\n"
        "        const dirn = _rawAttr(el, 'dirname');\n"
        "        if (dirn && (ln === 'textarea' || (ln === 'input' && (el.type === 'text' || el.type === 'search' || el.type === 'tel' || el.type === 'url' || el.type === 'email' || el.type === 'password' || el.type === 'submit' || el.type === 'reset' || el.type === 'button' || el.type === 'hidden')))) {\n"
        "          let dirVal = 'ltr';\n"
        "          for (let cur = el; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
        "            const da = _asciiLower(_rawAttr(cur, 'dir'));\n"
        "            if (da === 'rtl' || da === 'ltr') { dirVal = da; break; }\n"
        "          }\n"
        "          fd.append(dirn, dirVal);\n"
        "        }\n"
        "      }\n"
        "      form.dispatchEvent(new globalThis.FormDataEvent('formdata', { bubbles: true, formData: fd }));\n"
        "    } finally {\n"
        "      _constructingEntryList.delete(form);\n"
        "    }\n"
        "  };\n"
        "  if (globalThis.HTMLFormElement) {\n"
        "    const fp = globalThis.HTMLFormElement.prototype;\n"
        "    const _formPastNames = new WeakMap();\n"
        "    const _formRnlCache = new WeakMap();\n"
        "    const _formNamedLookup = (form, name) => {\n"
        "      const n = String(name); if (!n) return undefined;\n"
        "      const listed = _collectFormNamedAll(form).filter(e => e.getAttributeNS(null,'id') === n || e.getAttributeNS(null,'name') === n);\n"
        "      const nonImg = listed.filter(e => e.localName !== 'img');\n"
        "      const res = nonImg.length > 0 ? nonImg : listed;\n"
        "      if (res.length === 1) {\n"
        "        let pm = _formPastNames.get(form); if (!pm) { pm = new Map(); _formPastNames.set(form, pm); }\n"
        "        pm.set(n, res[0]);\n"
        "        return res[0];\n"
        "      }\n"
        "      if (res.length > 1) {\n"
        "        let cm = _formRnlCache.get(form); if (!cm) { cm = new Map(); _formRnlCache.set(form, cm); }\n"
        "        let rnl = cm.get(n);\n"
        "        if (!rnl) { rnl = _makeLiveNodeList(() => { const l = _collectFormNamedAll(form).filter(e => e.getAttributeNS(null,'id') === n || e.getAttributeNS(null,'name') === n); const ni = l.filter(e => e.localName !== 'img'); return ni.length > 0 ? ni : l; }, RadioNodeList.prototype); cm.set(n, rnl); }\n"
        "        return rnl;\n"
        "      }\n"
        "      const pm = _formPastNames.get(form);\n"
        "      if (pm && pm.has(n)) { const p = pm.get(n); if (p && _resolveFormOwner(p, false) === form) return p; pm.delete(n); }\n"
        "      return undefined;\n"
        "    };\n"
        "    Object.defineProperties(fp, {\n"
        "      elements: { get(){ let c = _formElemsCache.get(this); if (!c) { const f = this; c = _makeFormControlsColl(() => _collectFormElements(f)); _formElemsCache.set(this, c); } return c; }, configurable: true },\n"
        "      length: { get(){ return _collectFormElements(this).length; }, configurable: true },\n"
        "      action: { get(){ return _resolveUrlAttr(this, 'action', true); }, set(v){ _setAttr(this, 'action', String(v)); }, configurable: true },\n"
        "      method: { get(){ return _normMethod(_rawAttr(this, 'method'), 'get'); }, set(v){ _setAttr(this, 'method', String(v)); }, configurable: true },\n"
        "      enctype: { get(){ return _normEnctype(_rawAttr(this, 'enctype'), 'application/x-www-form-urlencoded'); }, set(v){ _setAttr(this, 'enctype', String(v)); }, configurable: true },\n"
        "      encoding: { get(){ return this.enctype; }, set(v){ this.enctype = v; }, configurable: true },\n"
        "      target: { get(){ return _rawAttr(this, 'target') || ''; }, set(v){ _setAttr(this, 'target', String(v)); }, configurable: true },\n"
        "      noValidate: { get(){ return _hasAttr(this, 'novalidate'); }, set(v){ if (v) _setAttr(this, 'novalidate', ''); else _remAttr(this, 'novalidate'); }, configurable: true },\n"
        "      autocomplete: { get(){ const a = String(_rawAttr(this, 'autocomplete') || '').toLowerCase(); return a === 'off' ? 'off' : 'on'; }, set(v){ _setAttr(this, 'autocomplete', String(v)); }, configurable: true },\n"
        "      acceptCharset: { get(){ return _rawAttr(this, 'accept-charset') || ''; }, set(v){ _setAttr(this, 'accept-charset', String(v)); }, configurable: true }\n"
        "    });\n";
    js.append(kPost7);
    static constexpr std::string_view kPost7b =
        "    fp.checkValidity = function(){\n"
        "      const controls = _collectFormListed(this);\n"
        "      const invalids = [];\n"
        "      for (const el of controls) {\n"
        "        if (!_isBarredFromValidation(el) && el.validity && !el.validity.valid) invalids.push(el);\n"
        "      }\n"
        "      let ok = true;\n"
        "      for (const el of invalids) {\n"
        "        const ev = new globalThis.Event('invalid', { bubbles: false, cancelable: true });\n"
        "        el.dispatchEvent(ev);\n"
        "        ok = false;\n"
        "      }\n"
        "      return ok;\n"
        "    };\n"
        "    fp.reportValidity = function(){ return this.checkValidity(); };\n"
        "    fp.reset = function(){\n"
        "      const docWin = (this.ownerDocument && this.ownerDocument.defaultView) || globalThis;\n"
        "      const EvCtor = (docWin && docWin.Event) || globalThis.Event;\n"
        "      const ev = _makeTrusted(new EvCtor('reset', { bubbles: true, cancelable: true }));\n"
        "      if (!this.dispatchEvent(ev)) return;\n"
        "      for (const el of _collectFormListed(this)) {\n"
        "        if (globalThis._gravitySetUserInteracted) globalThis._gravitySetUserInteracted(el, false);\n"
        "        if (el.localName === 'input') {\n"
        "          const st = _getInputSt(el);\n"
        "          st.dirtyVal = false; st.val = ''; st.userEdited = false; st.badInput = false;\n"
        "          st.dirtyChk = false; st.chk = _hasAttr(el, 'checked'); st.files = _makeFileList([]);\n"
        "          st.dirtyIndet = false; st.indet = _hasAttr(el, 'defaultindeterminate');\n"
        "          if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(el, null);\n"
        "          if (globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(el, st.indet);\n"
        "        } else if (el.localName === 'textarea') {\n"
        "          const st = _getTaSt(el); st.dirty = false; st.raw = ''; st.userEdited = false;\n"
        "        } else if (el.localName === 'select') {\n"
        "          _selUserCleared.delete(el);\n"
        "          for (const opt of _selectOpts(el)) { const ost = _getOptSt(opt); ost.dirty = false; ost.sel = _hasAttr(opt, 'selected'); }\n"
        "          _updateSelectSelectedness(el, false);\n"
        "        } else if (el.localName === 'output' && globalThis._gravityResetOutput) {\n"
        "          globalThis._gravityResetOutput(el);\n"
        "        }\n"
        "      }\n"
        "    };\n"
        "    fp.submit = function(){\n"
        "      if (!this.isConnected) return;\n"
        "      try { new globalThis.FormData(this); } catch(_) {}\n"
        "      const d = this.ownerDocument;\n"
        "      const win = d && d.defaultView;\n"
        "      const frameEl = win && win._gravityFrameEl;\n"
        "      if (frameEl && d !== globalThis.document) {\n"
        "        const rawAct = _rawAttr(this, 'action') || '';\n"
        "        const targetUrl = rawAct ? _resolveUrlAttr(this, 'action', true) : (d.URL || 'about:blank');\n"
        "        globalThis.setTimeout(() => {\n"
        "          if (!frameEl.isConnected) return;\n"
        "          try { if (win.location && win.location.assign) win.location.assign(targetUrl); } catch(_) {}\n"
        "        }, 0);\n"
        "      }\n"
        "    };\n"
        "    const _firingSubmit = new WeakSet();\n"
        "    fp.requestSubmit = function(submitter=undefined){\n"
        "      if (submitter !== undefined && submitter !== null) {\n"
        "        if (!_isSubmitButton(submitter)) throw new TypeError('The specified element is not a submit button.');\n"
        "        if (submitter.form !== this) throw new DOMException('The specified element is not owned by this form element.', 'NotFoundError');\n"
        "      }\n"
        "      if (!this.isConnected) return;\n"
        "      if (_firingSubmit.has(this)) return;\n"
        "      const sub = (submitter === undefined) ? null : submitter;\n"
        "      for (const el of _collectFormListed(this)) { if (globalThis._gravitySetUserInteracted) globalThis._gravitySetUserInteracted(el, true); }\n"
        "      const skipVal = this.noValidate || (sub && sub.formNoValidate);\n"
        "      _firingSubmit.add(this);\n"
        "      try {\n"
        "        if (!skipVal && !this.reportValidity()) return;\n"
        "        const ev = _makeTrusted(new globalThis.SubmitEvent('submit', { bubbles: true, cancelable: true, submitter: sub }));\n"
        "        if (this.dispatchEvent(ev)) { try { new globalThis.FormData(this, sub); } catch(_) {} }\n"
        "      } finally { _firingSubmit.delete(this); }\n"
        "    };\n"
        "    fp[Symbol.iterator] = function*(){ yield* _collectFormElements(this); };\n"
        "    const _formBaseMethods = Object.create(globalThis.HTMLElement.prototype);\n"
        "    for (const k of Reflect.ownKeys(fp)) {\n"
        "      if (k === 'constructor') continue;\n"
        "      Object.defineProperty(_formBaseMethods, k, Object.getOwnPropertyDescriptor(fp, k));\n"
        "      delete fp[k];\n"
        "    }\n"
        "    let _inFormProxy = false;\n"
        "    const _formProxyProto = new Proxy(_formBaseMethods, {\n"
        "      get(t, p, r){\n"
        "        if (!_inFormProxy && r && r !== fp && r !== _formProxyProto && r !== _formBaseMethods) {\n"
        "          if (typeof p === 'string' && Reflect.get(globalThis.HTMLElement.prototype, 'localName', r) === 'form') {\n"
        "            _inFormProxy = true;\n"
        "            try {\n"
        "              if (_isIdxProp(p)) { const a = _collectFormElements(r); const i = Number(p); return i < a.length ? a[i] : undefined; }\n"
        "              const m = _formNamedLookup(r, p); if (m !== undefined) return m;\n"
        "            } finally { _inFormProxy = false; }\n"
        "          }\n"
        "        }\n"
        "        return Reflect.get(t, p, r);\n"
        "      },\n"
        "      set(t, p, v, r){\n"
        "        if (!_inFormProxy && r && r !== fp && r !== _formProxyProto && r !== _formBaseMethods && typeof p === 'string' && Reflect.get(globalThis.HTMLElement.prototype, 'localName', r) === 'form') {\n"
        "          _inFormProxy = true;\n"
        "          try {\n"
        "            if (_isIdxProp(p)) { const a = _collectFormElements(r); if (Number(p) < a.length) return false; }\n"
        "            else if (_formNamedLookup(r, p) !== undefined) return false;\n"
        "          } finally { _inFormProxy = false; }\n"
        "        }\n"
        "        return Reflect.set(t, p, v, r);\n"
        "      },\n"
        "      has(t, p){ return p in t; }\n"
        "    });\n"
        "    Object.setPrototypeOf(fp, _formProxyProto);\n"
        "    const _origGopn = Object.getOwnPropertyNames;\n"
        "    const _origGopd = Object.getOwnPropertyDescriptor;\n"
        "    const _origDefProp = Object.defineProperty;\n"
        "    const _isFormInst = o => { try { return !!o && typeof o === 'object' && o !== fp && o !== _formProxyProto && o !== _formBaseMethods && (o instanceof globalThis.HTMLFormElement) && Reflect.get(globalThis.HTMLElement.prototype, 'localName', o) === 'form'; } catch(_) { return false; } };\n"
        "    Object.defineProperty = function(o, p, d){\n"
        "      if (!_inFormProxy && typeof p === 'string' && _isFormInst(o) && _origGopd(o, p) === undefined) {\n"
        "        _inFormProxy = true;\n"
        "        let blocked = false;\n"
        "        try {\n"
        "          if (_isIdxProp(p)) blocked = Number(p) < _collectFormElements(o).length;\n"
        "          else blocked = _formNamedLookup(o, p) !== undefined;\n"
        "        } finally { _inFormProxy = false; }\n"
        "        if (blocked) throw new TypeError('Cannot redefine named/indexed property on HTMLFormElement');\n"
        "      }\n"
        "      return _origDefProp.call(Object, o, p, d);\n"
        "    };\n"
        "    Object.getOwnPropertyNames = function(o){\n"
        "      const base = _origGopn(o);\n"
        "      if (!_inFormProxy && _isFormInst(o)) {\n"
        "        _inFormProxy = true;\n"
        "        try {\n"
        "          const n = _collectFormElements(o).length;\n"
        "          const ks = []; for (let i = 0; i < n; i++) ks.push(String(i));\n"
        "          for (const k of base) if (!ks.includes(k)) ks.push(k);\n"
        "          return ks;\n"
        "        } finally { _inFormProxy = false; }\n"
        "      }\n"
        "      return base;\n"
        "    };\n"
        "    Object.getOwnPropertyDescriptor = function(o, p){\n"
        "      const d = _origGopd(o, p);\n"
        "      const ps = (typeof p === 'symbol') ? null : String(p);\n"
        "      if (d !== undefined || _inFormProxy || ps === null || !_isFormInst(o)) return d;\n"
        "      _inFormProxy = true;\n"
        "      try {\n"
        "        if (_isIdxProp(ps)) { const a = _collectFormElements(o); const i = Number(ps); if (i < a.length) return { value: a[i], writable: false, enumerable: true, configurable: true }; }\n"
        "        const m = _formNamedLookup(o, ps);\n"
        "        if (m !== undefined) return { value: m, writable: false, enumerable: false, configurable: true };\n"
        "      } finally { _inFormProxy = false; }\n"
        "      return undefined;\n"
        "    };\n"
        "    globalThis._gravityFormBaseMethods = _formBaseMethods;\n"
        "    globalThis._gravityFormRequestSubmit = (f, sub) => _formBaseMethods.requestSubmit.call(f, sub);\n"
        "    globalThis._gravityFormReset = f => _formBaseMethods.reset.call(f);\n"
        "  }\n";
    js.append(kPost7b);

    /* Chunk 8a: Cloning steps (HTML §4.10.5/10/11), activation dispatch */
    static constexpr std::string_view kPost8 =
        "  const _copyFormCloneState = (src, dst, deep) => {\n"
        "    if (!src || !dst || src.nodeType !== 1 || dst.nodeType !== 1) return;\n"
        "    if (src.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "      if (src.localName === 'rangegroup' || src.localName === 'selectedcontent') _upgradeFormCustomTag(dst);\n"
        "      if (src.localName === 'input') {\n"
        "        const s = _getInputSt(src), d = _getInputSt(dst);\n"
        "        d.dirtyVal = s.dirtyVal; d.val = s.val; d.dirtyChk = s.dirtyChk; d.chk = s.chk; d.dirtyIndet = s.dirtyIndet; d.indet = s.indet;\n"
        "        if (d.dirtyChk && globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(dst, d.chk);\n"
        "        if (globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(dst, d.dirtyIndet ? !!d.indet : _hasAttr(dst, 'defaultindeterminate'));\n"
        "      } else if (src.localName === 'textarea') {\n"
        "        const s = _getTaSt(src), d = _getTaSt(dst);\n"
        "        d.dirty = s.dirty; d.raw = s.raw;\n"
        "      } else if (src.localName === 'option') {\n"
        "        const s = _getOptSt(src), d = _getOptSt(dst);\n"
        "        d.dirty = s.dirty; d.sel = s.sel;\n"
        "      }\n"
        "    }\n"
        "    if (deep) {\n"
        "      let sc = src.firstChild, dc = dst.firstChild;\n"
        "      while (sc && dc) { _copyFormCloneState(sc, dc, true); sc = sc.nextSibling; dc = dc.nextSibling; }\n"
        "    }\n"
        "  };\n"
        "  const _origCloneNode = globalThis.Node && globalThis.Node.prototype.cloneNode;\n"
        "  if (_origCloneNode) {\n"
        "    const _wrappedClone = function(deep=false){ const cl = _origCloneNode.call(this, !!deep); _copyFormCloneState(this, cl, !!deep); return cl; };\n"
        "    globalThis.Node.prototype.cloneNode = _wrappedClone;\n"
        "    ep.cloneNode = _wrappedClone;\n"
        "  }\n"
        "  const _wrapImport = proto => {\n"
        "    if (!proto || !proto.importNode) return;\n"
        "    const o = proto.importNode;\n"
        "    proto.importNode = function(n, deep=false){ const cl = o.call(this, n, !!deep); _copyFormCloneState(n, cl, !!deep); return cl; };\n"
        "  };\n"
        "  _wrapImport(globalThis.Document && globalThis.Document.prototype);\n"
        "  _wrapImport(globalThis.document);\n"
        "  const _isInteractiveEl = el => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return false;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'a' && _hasAttr(el, 'href')) return true;\n"
        "    if (ln === 'button' || ln === 'select' || ln === 'textarea' || ln === 'details' || ln === 'embed' || ln === 'iframe' || ln === 'label') return true;\n"
        "    if (ln === 'input' && _normInputType(_rawAttr(el, 'type')) !== 'hidden') return true;\n"
        "    if ((ln === 'audio' || ln === 'video') && _hasAttr(el, 'controls')) return true;\n"
        "    if (ln === 'img' && _hasAttr(el, 'usemap')) return true;\n"
        "    return false;\n"
        "  };\n"
        "  const _isActTarget = el => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return false;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'input') return el.type !== 'hidden';\n"
        "    if (ln === 'button' || ln === 'option' || ln === 'label') return true;\n"
        "    if ((ln === 'a' || ln === 'area') && _hasAttr(el, 'href')) return true;\n"
        "    if (ln === 'summary' && el.parentNode && el.parentNode.localName === 'details') return true;\n"
        "    return false;\n"
        "  };\n"
        "  const _syncInlineOnPath = (node, evType) => {\n"
        "    const prop = 'on' + evType; let c = node;\n"
        "    while (c) {\n"
        "      if (c.nodeType === 1 && (c.namespaceURI === 'http://www.w3.org/1999/xhtml' || c.namespaceURI === 'http://www.w3.org/2000/svg')) {\n"
        "        const attrV = _rawAttr(c, prop);\n"
        "        if (attrV !== null && (c[prop] === null || c[prop] === undefined)) { try { c[prop] = new Function('event', 'with(this.ownerDocument||document){with(this){' + attrV + '}}'); } catch(_) {} }\n"
        "      }\n"
        "      c = c.parentNode;\n"
        "    }\n"
        "  };\n"
        "  const _origDisp = ep.dispatchEvent;\n"
        "  const _invokePopoverTarget = (ctrl, tgt, actName) => {\n"
        "    if (!tgt || !_hasAttr(tgt, 'popover')) return false;\n"
        "    const a = _asciiLower(actName || _rawAttr(ctrl, 'popovertargetaction') || 'toggle');\n"
        "    if (a === 'show') { if (typeof tgt.showPopover === 'function') tgt.showPopover(); else if (globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(tgt, true); return true; }\n"
        "    if (a === 'hide') { if (typeof tgt.hidePopover === 'function') tgt.hidePopover(); else if (globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(tgt, false); return true; }\n"
        "    if (typeof tgt.togglePopover === 'function') tgt.togglePopover();\n"
        "    else if (globalThis._gravitySetPopoverOpen) globalThis._gravitySetPopoverOpen(tgt, !(tgt.matches && tgt.matches(':popover-open')));\n"
        "    return true;\n"
        "  };\n"
        "  const _runActivationDispatch = (target, ev, baseDisp) => {\n"
        "    if (ev && ev.type) _syncInlineOnPath(target, ev.type);\n"
        "    if (!(ev instanceof globalThis.MouseEvent) || ev.type !== 'click') return baseDisp.call(target, ev);\n"
        "    const path = [];\n"
        "    let cur = target;\n"
        "    while (cur) {\n"
        "      if (cur.nodeType === 1) path.push(cur);\n"
        "      if (!ev.bubbles) break;\n"
        "      cur = cur.parentNode || (ev.composed ? cur.host : null);\n"
        "    }\n"
        "    let preInput = null, kind = '', oldChk = false, oldIndet = false, dis = false, prevRad = null;\n"
        "    for (let i = 0; i < path.length; i++) {\n"
        "      const el = path[i];\n"
        "      if (el.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "        if (el.localName === 'input') {\n"
        "          const tp = el.type;\n"
        "          if (tp === 'checkbox' || tp === 'radio') {\n"
        "            preInput = el; kind = tp; dis = globalThis._gravityFormIsDisabled(el); oldChk = !!el.checked; oldIndet = !!el.indeterminate;\n"
        "            if (tp === 'checkbox') { el.checked = !oldChk; el.indeterminate = false; }\n"
        "            else { prevRad = _uncheckOtherRadios(el); const st = _getInputSt(el); st.dirtyChk = true; st.chk = true; if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(el, true); }\n"
        "            break;\n"
        "          }\n"
        "          if (tp === 'submit' || tp === 'image' || tp === 'reset') break;\n"
        "        } else if (el.localName === 'button') {\n"
        "          const btp = el.type;\n"
        "          if ((btp === 'submit' || btp === 'reset') && el.form) break;\n"
        "        } else if ((el.localName === 'a' || el.localName === 'area') && _hasAttr(el, 'href')) {\n"
        "          break;\n"
        "        } else if (el.localName === 'summary' && el.parentNode && el.parentNode.localName === 'details') {\n"
        "          break;\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    const ok = baseDisp.call(target, ev);\n"
        "    const canceled = ev.defaultPrevented || !ok;\n"
        "    if (preInput && kind) {\n"
        "      if (canceled) {\n"
        "        if (kind === 'radio') {\n"
        "          const st = _getInputSt(preInput); st.dirtyChk = true; st.chk = oldChk; if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(preInput, oldChk);\n"
        "          if (prevRad) { const pst = _getInputSt(prevRad); pst.dirtyChk = true; pst.chk = true; if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(prevRad, true); }\n"
        "        } else { const st = _getInputSt(preInput); st.dirtyChk = true; st.chk = oldChk; st.dirtyIndet = true; st.indet = oldIndet; if (globalThis._gravitySyncChecked) globalThis._gravitySyncChecked(preInput, oldChk); if (globalThis._gravitySyncIndet) globalThis._gravitySyncIndet(preInput, oldIndet); }\n"
        "      } else if (!dis && preInput.isConnected) {\n"
        "        if (!(kind === 'radio' && oldChk)) {\n"
        "          preInput.dispatchEvent(_makeTrusted(new globalThis.Event('input', { bubbles: true, composed: true })));\n"
        "          preInput.dispatchEvent(_makeTrusted(new globalThis.Event('change', { bubbles: true })));\n"
        "        }\n"
        "      }\n"
        "      return ok;\n"
        "    }\n"
        "    if (canceled) return ok;\n"
        "    let sawInteractive = false;\n"
        "    for (let i = 0; i < path.length; i++) {\n"
        "      const act = path[i];\n"
        "      if (!act || act.nodeType !== 1 || act.namespaceURI !== 'http://www.w3.org/1999/xhtml' || !act.isConnected) continue;\n"
        "      const aln = act.localName;\n"
        "      if (aln === 'label' && !sawInteractive) {\n"
        "        const ctl = _labelControl(act);\n"
        "        if (ctl && ctl !== target && !(ctl.contains && ctl.contains(target))) {\n"
        "          if (!globalThis._gravityFormIsDisabled(ctl)) ctl.click();\n"
        "          break;\n"
        "        }\n"
        "      } else if ((aln === 'input' || aln === 'button') && !globalThis._gravityFormIsDisabled(act)) {\n"
        "        if (aln === 'input') {\n"
        "          const itp = act.type;\n"
        "          if ((itp === 'submit' || itp === 'image') && act.form) { globalThis._gravityFormRequestSubmit(act.form, act); break; }\n"
        "          if (itp === 'reset' && act.form) { globalThis._gravityFormReset(act.form); break; }\n"
        "        } else if (aln === 'button') {\n"
        "          const btp = act.type;\n"
        "          if (btp === 'submit' && act.form) { globalThis._gravityFormRequestSubmit(act.form, act); break; }\n"
        "          if (btp === 'reset' && act.form) { globalThis._gravityFormReset(act.form); break; }\n"
        "          const cmdFor = _rawAttr(act, 'commandfor');\n"
        "          const cmd = _rawAttr(act, 'command');\n"
        "          if (cmdFor && cmd) {\n"
        "            const root = act.getRootNode ? act.getRootNode() : (act.ownerDocument || document);\n"
        "            const tgt = (root && root.getElementById) ? root.getElementById(cmdFor) : null;\n"
        "            if (tgt) {\n"
        "              const lc = _asciiLower(cmd);\n"
        "              if (lc === 'show-popover') _invokePopoverTarget(act, tgt, 'show');\n"
        "              else if (lc === 'hide-popover') _invokePopoverTarget(act, tgt, 'hide');\n"
        "              else if (lc === 'toggle-popover') _invokePopoverTarget(act, tgt, 'toggle');\n"
        "              else if (cmd.startsWith('--')) {\n"
        "                const Ctor = globalThis.CommandEvent || globalThis.Event;\n"
        "                const cev = new Ctor('command', { bubbles: false, cancelable: true, source: act, command: cmd });\n"
        "                tgt.dispatchEvent(cev);\n"
        "              }\n"
        "            }\n"
        "            sawInteractive = true;\n"
        "            continue;\n"
        "          }\n"
        "        }\n"
        "        const ptId = _rawAttr(act, 'popovertarget');\n"
        "        if (ptId) {\n"
        "          const root = act.getRootNode ? act.getRootNode() : (act.ownerDocument || document);\n"
        "          const tgt = (root && root.getElementById) ? root.getElementById(ptId) : null;\n"
        "          if (tgt) _invokePopoverTarget(act, tgt, null);\n"
        "          sawInteractive = true;\n"
        "          continue;\n"
        "        }\n"
        "      } else if ((aln === 'a' || aln === 'area') && _hasAttr(act, 'href')) {\n"
        "        const hr = _rawAttr(act, 'href') || '';\n"
        "        if (hr.startsWith('#')) { const oldU = globalThis.location.href; globalThis.location.hash = hr; if (globalThis._gravitySetTargetFrag) globalThis._gravitySetTargetFrag(hr); globalThis.dispatchEvent(new globalThis.HashChangeEvent('hashchange', { oldURL: oldU, newURL: globalThis.location.href, bubbles: true })); }\n"
        "        break;\n"
        "      } else if (aln === 'summary' && act.parentNode && act.parentNode.localName === 'details') {\n"
        "        const det = act.parentNode;\n"
        "        if (_hasAttr(det, 'open')) _remAttr(det, 'open'); else _setAttr(det, 'open', '');\n"
        "        det.dispatchEvent(new globalThis.Event('toggle', { bubbles: false }));\n"
        "        break;\n"
        "      }\n"
        "      if (_isInteractiveEl(act)) sawInteractive = true;\n"
        "    }\n"
        "    return ok;\n"
        "  };\n";
    js.append(kPost8);
    static constexpr std::string_view kPost8b =
        "  ep.dispatchEvent = function(ev){ return _runActivationDispatch(this, ev, _origDisp); };\n"
        "  if (globalThis.Node) globalThis.Node.prototype.dispatchEvent = ep.dispatchEvent;\n"
        "  ep.click = function(){\n"
        "    if (this._clickBusy) return;\n"
        "    if (globalThis._gravityFormIsDisabled(this)) return;\n"
        "    this._clickBusy = true;\n"
        "    try {\n"
        "      const ev = new globalThis.MouseEvent('click', { bubbles: true, cancelable: true, composed: true, view: globalThis });\n"
        "      this.dispatchEvent(ev);\n"
        "    } finally { this._clickBusy = false; }\n"
        "  };\n"
        "  const _evHandlerStore = new WeakMap();\n"
        "  for (const evNm of ['reset','submit','invalid','formdata','select','input','change','beforefilter']) {\n"
        "    const prop = 'on' + evNm;\n"
        "    const targetProto = (globalThis.HTMLElement && globalThis.HTMLElement.prototype) || ep;\n"
        "    if (!Object.getOwnPropertyDescriptor(targetProto, prop)) {\n"
        "      Object.defineProperty(targetProto, prop, {\n"
        "        get(){ const m = _evHandlerStore.get(this); return (m && m[prop]) ? m[prop].fn : null; },\n"
        "        set(v){\n"
        "          let m = _evHandlerStore.get(this); if (!m) { m = {}; _evHandlerStore.set(this, m); }\n"
        "          if (m[prop]) { this.removeEventListener(evNm, m[prop].wrap); delete m[prop]; }\n"
        "          if (typeof v === 'function') {\n"
        "            const wrap = function(e){ const r = v.call(this, e); if (r === false) e.preventDefault(); };\n"
        "            m[prop] = { fn: v, wrap };\n"
        "            this.addEventListener(evNm, wrap);\n"
        "          }\n"
        "        },\n"
        "        configurable: true, enumerable: true\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  const _evalCssValidState = el => {\n"
        "    if (!el || el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return 0;\n"
        "    const ln = el.localName;\n"
        "    if (ln === 'form' || ln === 'fieldset') {\n"
        "      const list = (ln === 'form') ? _collectFormListed(el) : Array.from(el.querySelectorAll('input,select,textarea,button'));\n"
        "      for (const c of list) { if (!_isBarredFromValidation(c) && c.validity && !c.validity.valid) return -1; }\n"
        "      return 1;\n"
        "    }\n"
        "    if (ln === 'input' || ln === 'select' || ln === 'textarea' || ln === 'button') {\n"
        "      if (_isBarredFromValidation(el)) return 0;\n"
        "      return (el.validity && el.validity.valid) ? 1 : -1;\n"
        "    }\n"
        "    return 0;\n"
        "  };\n"
        "  const _filteredOpts = new WeakSet();\n"
        "  globalThis._gravityApplyInputFilter = (inp, val) => {\n"
        "    if (!inp || inp.localName !== 'input') return;\n"
        "    const listId = _rawAttr(inp, 'list');\n"
        "    const filtId = _rawAttr(inp, 'filter');\n"
        "    if (!listId && !filtId) return;\n"
        "    const root = inp.getRootNode ? inp.getRootNode() : (inp.ownerDocument || document);\n"
        "    const tgt = (root && root.getElementById) ? root.getElementById(listId || filtId) : null;\n"
        "    if (!tgt || (tgt.localName !== 'datalist' && tgt.localName !== 'select')) return;\n"
        "    const bev = new globalThis.Event('beforefilter', { bubbles: false, cancelable: true });\n"
        "    if (!inp.dispatchEvent(bev)) return;\n"
        "    const q = _asciiLower(String(val || ''));\n"
        "    const opts = tgt.querySelectorAll ? tgt.querySelectorAll('option') : [];\n"
        "    for (let i = 0; i < opts.length; i++) {\n"
        "      const o = opts[i];\n"
        "      const txt = _asciiLower(o.textContent || o.value || '');\n"
        "      if (q.length > 0 && !txt.includes(q)) _filteredOpts.add(o);\n"
        "      else _filteredOpts.delete(o);\n"
        "    }\n"
        "  };\n"
        "  const _origMatches = ep.matches;\n"
        "  if (_origMatches) {\n"
        "    ep.matches = function(sel){\n"
        "      if (arguments.length < 1) throw new TypeError('Failed to execute matches: 1 argument required, but only 0 present.');\n"
        "      const s = String(sel || '').trim();\n"
        "      if (s === ':valid') return _evalCssValidState(this) === 1;\n"
        "      if (s === ':invalid') return _evalCssValidState(this) === -1;\n"
        "      if (s === ':user-valid') return !!(globalThis._gravityIsUserInteracted && globalThis._gravityIsUserInteracted(this)) && _evalCssValidState(this) === 1;\n"
        "      if (s === ':user-invalid') return !!(globalThis._gravityIsUserInteracted && globalThis._gravityIsUserInteracted(this)) && _evalCssValidState(this) === -1;\n"
        "      if (s === ':filtered') return _filteredOpts.has(this);\n"
        "      if (s === ':not(:filtered)') return !_filteredOpts.has(this);\n"
        "      if (s === 'option:not(:filtered)') return this.localName === 'option' && !_filteredOpts.has(this);\n"
        "      if ((s === ':disabled' || s === ':enabled') && globalThis._gravityIsFaceEl && globalThis._gravityIsFaceEl(this)) {\n"
        "        const d = globalThis._gravityIsFaceDisabled(this);\n"
        "        return s === ':disabled' ? d : !d;\n"
        "      }\n"
        "      return _origMatches.apply(this, arguments);\n"
        "    };\n"
        "  }\n"
        "  const _FORM_TREE_TAGS = new Set(['form','input','button','select','textarea','fieldset','object','output','img','option','optgroup','rangegroup','selectedcontent']);\n"
        "  const _syncFormNodesBatch = (nodes, removed, oldParent, directMove, isMoveBefore=false, oldScSelMap=null) => {\n"
        "    if (!nodes || !nodes.length || _suppressFormTreeSync > 0) return;\n"
        "    const _hasFT = globalThis._gravitySubtreeHasFormTag;\n"
        "    if (_hasFT) {\n"
        "      let anyF = false;\n"
        "      for (let i = 0; i < nodes.length; i++) { const n = nodes[i]; if (n && _hasFT(n)) { anyF = true; break; } }\n"
        "      if (!anyF) return;\n"
        "    }\n"
        "    const touchedSelects = new Set();\n"
        "    const removedOptSelects = new Set();\n"
        "    const insertedSelectedBySel = new Map();\n"
        "    const insertedRadios = [];\n"
        "    const insertedScs = [];\n"
        "    const movedScs = [];\n"
        "    const prevChosenBySel = new Map();\n"
        "    const noteSelect = s => {\n"
        "      if (s && !touchedSelects.has(s)) {\n"
        "        touchedSelects.add(s);\n"
        "        if (_selLastChosen.has(s)) prevChosenBySel.set(s, _selLastChosen.get(s));\n"
        "        else prevChosenBySel.set(s, _getSelectedOpt(s));\n"
        "      }\n"
        "    };\n"
        "    const checkSelectAnc = start => {\n"
        "      for (let p = start; p && p.nodeType === 1; p = p.parentNode) {\n"
        "        if (p.namespaceURI === 'http://www.w3.org/1999/xhtml' && p.localName === 'select') { noteSelect(p); removedOptSelects.add(p); break; }\n"
        "      }\n"
        "    };\n"
        "    const stk = [];\n"
        "    for (let i = nodes.length - 1; i >= 0; i--) {\n"
        "      const n = nodes[i];\n"
        "      if (!n) continue;\n"
        "      const nt = n.nodeType;\n"
        "      if (nt !== 1 && nt !== 11) continue;\n"
        "      if (nt === 1 && !n.firstChild && !_FORM_TREE_TAGS.has(n.localName)) continue;\n"
        "      if (!removed && !isMoveBefore && nt === 1 && !n.firstChild && n.namespaceURI === 'http://www.w3.org/1999/xhtml' && n.localName === 'option') {\n"
        "        const p = n.parentNode;\n"
        "        if (p && p.nodeType === 1 && p.localName === 'select' && p._gravityHasSel && !_getOptSt(n).sel && !_selQueuedTok.has(p)) continue;\n"
        "      }\n"
        "      stk.push([n, true]);\n"
        "    }\n"
        "    while (stk.length) {\n"
        "      const item = stk.pop();\n"
        "      const cur = item[0], isRoot = item[1];\n"
        "      if (cur.nodeType === 1 && cur.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "        const ln = cur.localName;\n"
        "        if (ln === 'rangegroup' || ln === 'selectedcontent') _upgradeFormCustomTag(cur);\n"
        "        if (ln === 'form' || ln === 'input' || ln === 'button' || ln === 'select' || ln === 'textarea' || ln === 'fieldset' || ln === 'object' || ln === 'output' || ln === 'img' || ln === 'rangegroup') {\n"
        "          if (globalThis._gravityFormClearOwner) globalThis._gravityFormClearOwner(cur, !!(directMove && isRoot));\n"
        "        }\n"
        "        if (!removed && ln === 'input') {\n"
        "          if (_hasAttr(cur, 'defaultindeterminate')) _getInputSt(cur);\n"
        "          if (cur.type === 'radio' && cur.checked && (cur.isConnected || _resolveFormOwner(cur, false) !== null)) insertedRadios.push(cur);\n"
        "        }\n"
        "        if (ln === 'option') {\n"
        "          if (removed) checkSelectAnc(oldParent);\n"
        "          else {\n"
        "            const s = _findOptSelect(cur);\n"
        "            if (s) { noteSelect(s); if (_getOptSt(cur).sel) insertedSelectedBySel.set(s, cur); }\n"
        "          }\n"
        "        } else if (ln === 'selectedcontent' && !removed) {\n"
        "          if (isMoveBefore) {\n"
        "            const curS = _findScSelect(cur);\n"
        "            const prevS = oldScSelMap ? oldScSelMap.get(cur) : undefined;\n"
        "            if (curS && (!oldScSelMap || prevS !== curS)) movedScs.push(cur);\n"
        "          } else insertedScs.push(cur);\n"
        "        }\n"
        "      }\n"
        "      for (let c = cur.lastChild; c; c = c.previousSibling) {\n"
        "        if (c.nodeType === 1) stk.push([c, false]);\n"
        "      }\n"
        "    }\n"
        "    for (let i = insertedRadios.length - 1; i >= 0; i--) {\n"
        "      const r = insertedRadios[i];\n"
        "      if (r.checked) _uncheckOtherRadios(r);\n"
        "    }\n"
        "    const updatedScs = new Set();\n"
        "    for (const sel of touchedSelects) {\n"
        "      _selUserCleared.delete(sel);\n"
        "      const pref = insertedSelectedBySel.get(sel) || null;\n"
        "      const prevCh = prevChosenBySel.get(sel) || null;\n"
        "      const hadQueued = _selQueuedTok.has(sel);\n"
        "      const deferSc = isMoveBefore || removedOptSelects.has(sel) || (!removed && !sel.isConnected);\n"
        "      _updateSelectSelectedness(sel, false, pref, false, true);\n"
        "      if (!deferSc) _updateSelectSelectedContents(sel, hadQueued, prevCh, updatedScs);\n"
        "      else if (isMoveBefore || removedOptSelects.has(sel)) {\n"
        "        const curCh = _getSelectedOpt(sel);\n"
        "        if (curCh !== prevCh) _queueSelectedContentUpdate(sel);\n"
        "      }\n"
        "    }\n"
        "    for (const sc of insertedScs) {\n"
        "      if (updatedScs.has(sc) || !sc.parentNode || !sc.isConnected) continue;\n"
        "      const s = _findScSelect(sc);\n"
        "      if (s && !_hasAttr(s, 'multiple')) {\n"
        "        if (_selQueuedTok.has(s)) {\n"
        "          _updateSelectSelectedContents(s, true, undefined, updatedScs);\n"
        "        } else {\n"
        "          _updateSelectSelectedness(s, false, null, false, true);\n"
        "          _cloneOptionIntoSelectedContent(_getSelectedOpt(s), sc);\n"
        "          updatedScs.add(sc);\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    if (movedScs.length) {\n"
        "      for (const sc of movedScs) {\n"
        "        const s = _findScSelect(sc);\n"
        "        if (s && !_hasAttr(s, 'multiple')) _queueSelectedContentUpdate(s);\n"
        "      }\n"
        "    }\n"
        "  };\n";
    js.append(kPost8b);
    static constexpr std::string_view kPost8b_p2 =
        "  const _snapNodes = arg => {\n"
        "    if (!arg) return [];\n"
        "    if (arg.nodeType === 11) { const a = []; for (let c = arg.firstChild; c; c = c.nextSibling) if (c.nodeType === 1) a.push(c); return a; }\n"
        "    return arg.nodeType === 1 ? [arg] : [];\n"
        "  };\n"
        "  const _hookFormTree = obj => {\n"
        "    if (!obj) return;\n"
        "    const oAC = obj.appendChild, oIB = obj.insertBefore, oRC = obj.removeChild, oRm = obj.remove, oMB = obj.moveBefore;\n"
        "    if (oAC) obj.appendChild = function(n){\n"
        "      if (_suppressDirectInsertSync > 0 || (n && n.nodeType === 1 && globalThis._gravitySubtreeHasFormTag && !globalThis._gravitySubtreeHasFormTag(n))) return oAC.apply(this, arguments);\n"
        "      const ns = _snapNodes(n);\n"
        "      const r = oAC.apply(this, arguments);\n"
        "      if (ns.length) _syncFormNodesBatch(ns, false, null, true, false);\n"
        "      return r;\n"
        "    };\n"
        "    if (oIB) obj.insertBefore = function(n, ref){\n"
        "      if (_suppressDirectInsertSync > 0 || (n && n.nodeType === 1 && globalThis._gravitySubtreeHasFormTag && !globalThis._gravitySubtreeHasFormTag(n))) return oIB.apply(this, arguments);\n"
        "      const ns = _snapNodes(n);\n"
        "      const r = oIB.apply(this, arguments);\n"
        "      if (ns.length) _syncFormNodesBatch(ns, false, null, true, false);\n"
        "      return r;\n"
        "    };\n"
        "    if (oMB) obj.moveBefore = function(n, ref){\n"
        "      const op = n && n.parentNode;\n"
        "      const ns = _snapNodes(n);\n"
        "      const oldScSelMap = new Map();\n"
        "      for (let i = 0; i < ns.length; i++) {\n"
        "        const nd = ns[i];\n"
        "        if (nd.localName === 'selectedcontent') oldScSelMap.set(nd, _findScSelect(nd));\n"
        "        if (nd.querySelectorAll) { for (const sc of nd.querySelectorAll('selectedcontent')) oldScSelMap.set(sc, _findScSelect(sc)); }\n"
        "      }\n"
        "      const r = oMB.apply(this, arguments);\n"
        "      const hasF = !(n && n.nodeType === 1 && globalThis._gravitySubtreeHasFormTag && !globalThis._gravitySubtreeHasFormTag(n));\n"
        "      if (hasF) {\n"
        "        if (op && op !== this && ns.length) _syncFormNodesBatch(ns, true, op, false, true, oldScSelMap);\n"
        "        if (ns.length) _syncFormNodesBatch(ns, false, null, false, true, oldScSelMap);\n"
        "      }\n"
        "      if (globalThis._gravitySyncFacesAfterMove) globalThis._gravitySyncFacesAfterMove(op, this, ns);\n"
        "      return r;\n"
        "    };\n"
        "    const _snapRadioOwners = n => {\n"
        "      if (!n || n.nodeType !== 1) return null;\n"
        "      if (globalThis._gravitySubtreeHasFormTag && !globalThis._gravitySubtreeHasFormTag(n)) return null;\n"
        "      let list = null;\n"
        "      const rec = el => { if (el.namespaceURI === 'http://www.w3.org/1999/xhtml' && el.localName === 'input' && el.type === 'radio' && el.checked) { if (!list) list = []; list.push([el, _resolveFormOwner(el, false)]); } };\n"
        "      rec(n);\n"
        "      if (n.firstChild && n.querySelectorAll) { const inps = n.querySelectorAll('input'); for (let i = 0; i < inps.length; i++) rec(inps[i]); }\n"
        "      return list;\n"
        "    };\n"
        "    const _resyncRadioOwners = rSnap => {\n"
        "      if (!rSnap) return;\n"
        "      for (let i = rSnap.length - 1; i >= 0; i--) {\n"
        "        const rad = rSnap[i][0], prevF = rSnap[i][1];\n"
        "        if (rad.checked && _resolveFormOwner(rad, false) !== prevF) _uncheckOtherRadios(rad);\n"
        "      }\n"
        "    };\n"
        "    if (oRC) obj.removeChild = function(n){ if (n && n.nodeType === 1 && globalThis._gravitySubtreeHasFormTag && !globalThis._gravitySubtreeHasFormTag(n)) return oRC.apply(this, arguments); const op = n && n.parentNode; const rSnap = _snapRadioOwners(n); const r = oRC.apply(this, arguments); if (n && n.nodeType === 1) { _syncFormNodesBatch([n], true, op, true, false); _resyncRadioOwners(rSnap); } return r; };\n"
        "    if (oRm) obj.remove = function(){ if (this.nodeType === 1 && globalThis._gravitySubtreeHasFormTag && !globalThis._gravitySubtreeHasFormTag(this)) return oRm.apply(this, arguments); const op = this.parentNode; const rSnap = _snapRadioOwners(this); const r = oRm.apply(this, arguments); if (this.nodeType === 1) { _syncFormNodesBatch([this], true, op, true, false); _resyncRadioOwners(rSnap); } return r; };\n"
        "    for (const mName of ['append','prepend','replaceChildren','after','before','replaceWith']) {\n"
        "      const origM = obj[mName];\n"
        "      if (!origM) continue;\n"
        "      obj[mName] = function(...args){\n"
        "        const ns = [];\n"
        "        for (let i = 0; i < args.length; i++) { const s = _snapNodes(args[i]); for (let j = 0; j < s.length; j++) ns.push(s[j]); }\n"
        "        _suppressDirectInsertSync++;\n"
        "        let r;\n"
        "        try { r = origM.apply(this, args); } finally { _suppressDirectInsertSync--; }\n"
        "        if (ns.length) _syncFormNodesBatch(ns, false, null, true, false);\n"
        "        return r;\n"
        "      };\n"
        "    }\n"
        "  };\n"
        "  _hookFormTree(ep);\n";
    js.append(kPost8b_p2);
    static constexpr std::string_view kPost8c =
        "  const _findPropOwner = (start, prop) => {\n"
        "    for (let p = start; p; p = Object.getPrototypeOf(p)) {\n"
        "      const d = Object.getOwnPropertyDescriptor(p, prop);\n"
        "      if (d) return [p, d];\n"
        "    }\n"
        "    return [null, null];\n"
        "  };\n"
        "  const [_ihProto, _ihDesc] = _findPropOwner((globalThis.HTMLElement && globalThis.HTMLElement.prototype) || ep, 'innerHTML');\n"
        "  if (_ihProto && _ihDesc && _ihDesc.set) {\n"
        "    Object.defineProperty(_ihProto, 'innerHTML', {\n"
        "      get: _ihDesc.get,\n"
        "      set(v){\n"
        "        _ihDesc.set.call(this, v);\n"
        "        const kids = []; for (let c = this.firstChild; c; c = c.nextSibling) if (c.nodeType === 1) kids.push(c);\n"
        "        if (kids.length) _syncFormNodesBatch(kids, false, null, false, false);\n"
        "        if (globalThis._gravitySyncFaceSubtree) globalThis._gravitySyncFaceSubtree(this);\n"
        "      },\n"
        "      configurable: true, enumerable: true\n"
        "    });\n"
        "  }\n"
        "  const [_idProto, _idDesc] = _findPropOwner((globalThis.HTMLElement && globalThis.HTMLElement.prototype) || ep, 'id');\n"
        "  if (_idProto && _idDesc && _idDesc.set) {\n"
        "    Object.defineProperty(_idProto, 'id', {\n"
        "      get: _idDesc.get,\n"
        "      set(v){\n"
        "        _idDesc.set.call(this, v);\n"
        "        _onAttrChange(this, 'id', true);\n"
        "      },\n"
        "      configurable: true, enumerable: true\n"
        "    });\n"
        "  }\n"
        "  const _touchQueriedFormNode = el => {\n"
        "    const ln = el.localName;\n"
        "    if (ln !== 'rangegroup' && ln !== 'select' && ln !== 'selectedcontent') return;\n"
        "    if (el.nodeType !== 1 || el.namespaceURI !== 'http://www.w3.org/1999/xhtml') return;\n"
        "    if (ln === 'rangegroup') _upgradeFormCustomTag(el);\n"
        "    else if (ln === 'select') _ensureParsedSelectInit(el);\n"
        "    else if (ln === 'selectedcontent') { _upgradeFormCustomTag(el); const s = _findScSelect(el); if (s) _ensureParsedSelectInit(s); }\n"
        "  };\n"
        "  if (globalThis.__gSvg) {\n"
        "    globalThis.__gSvg._onQueryNode = _touchQueriedFormNode;\n"
        "  } else {\n"
        "    const _wrapQueryForm = obj => {\n"
        "      if (!obj) return;\n"
        "      const isDoc = (obj === globalThis.document), own = Object.prototype.hasOwnProperty;\n"
        "      if (obj.querySelector && (!isDoc || own.call(obj, 'querySelector'))) { const o = obj.querySelector; obj.querySelector = function(s){ if (arguments.length < 1) throw new TypeError('Failed to execute querySelector: 1 argument required, but only 0 present.'); const r = o.apply(this, arguments); if (r) _touchQueriedFormNode(r); return r; }; }\n"
        "      if (obj.querySelectorAll && (!isDoc || own.call(obj, 'querySelectorAll'))) { const o = obj.querySelectorAll; obj.querySelectorAll = function(s){ if (arguments.length < 1) throw new TypeError('Failed to execute querySelectorAll: 1 argument required, but only 0 present.'); const r = o.apply(this, arguments); if (r && r.length) { for (let i = 0, n = r.length; i < n; i++) _touchQueriedFormNode(r[i]); } return r; }; }\n"
        "      if (obj.getElementById && (!isDoc || own.call(obj, 'getElementById'))) { const o = obj.getElementById; obj.getElementById = function(id){ if (arguments.length < 1) throw new TypeError('Failed to execute getElementById: 1 argument required, but only 0 present.'); const r = o.apply(this, arguments); if (r) _touchQueriedFormNode(r); return r; }; }\n"
        "    };\n"
        "    _wrapQueryForm(ep);\n"
        "    _wrapQueryForm(globalThis.Document && globalThis.Document.prototype);\n"
        "    _wrapQueryForm(globalThis.DocumentFragment && globalThis.DocumentFragment.prototype);\n"
        "    _wrapQueryForm(globalThis.document);\n"
        "  }\n"
        "  const _wrapFormCreateEl = d => {\n"
        "    if (!d || !d.createElement) return;\n"
        "    if (d === globalThis.document && !Object.prototype.hasOwnProperty.call(d, 'createElement')) return;\n"
        "    const orig = d.createElement;\n"
        "    d.createElement = function(tag, opts){\n"
        "      const el = orig.apply(this, arguments);\n"
        "      if (el && el.nodeType === 1 && el.namespaceURI === 'http://www.w3.org/1999/xhtml') {\n"
        "        const ln = el.localName;\n"
        "        if (ln === 'rangegroup' || ln === 'selectedcontent') _upgradeFormCustomTag(el);\n"
        "      }\n"
        "      return el;\n"
        "    };\n"
        "  };\n"
        "  _wrapFormCreateEl(globalThis.Document && globalThis.Document.prototype);\n"
        "  _wrapFormCreateEl(globalThis.document);\n"
        "  const _origFocusF = ep.focus;\n"
        "  if (_origFocusF) {\n"
        "    ep.focus = function(){\n"
        "      if (!this || !this.isConnected) return;\n"
        "      if (globalThis._gravityFormIsDisabled && globalThis._gravityFormIsDisabled(this)) return;\n"
        "      if (this.namespaceURI === 'http://www.w3.org/1999/xhtml' && this.localName === 'label') {\n"
        "        const ti = _rawAttr(this, 'tabindex');\n"
        "        const hasValidTi = (ti !== null && /^\\s*[+-]?\\d+/.test(ti));\n"
        "        let isHidden = false;\n"
        "        if (hasValidTi && globalThis.getComputedStyle) {\n"
        "          try { isHidden = (globalThis.getComputedStyle(this).display === 'none'); } catch(_) {}\n"
        "        }\n"
        "        if (!hasValidTi || isHidden) {\n"
        "          const ctl = _labelControl(this);\n"
        "          if (ctl && ctl !== this && ctl.focus) { ctl.focus(); return; }\n"
        "          return;\n"
        "        }\n"
        "      }\n"
        "      if (this.namespaceURI === 'http://www.w3.org/1999/xhtml' && this.localName === 'input') {\n"
        "        const dl = this.list;\n"
        "        if (dl && dl.localName === 'datalist' && globalThis._gravitySetPopoverOpen) {\n"
        "          let isBase = false;\n"
        "          if (globalThis.getComputedStyle) {\n"
        "            try { const ap = _asciiLower(globalThis.getComputedStyle(this).getPropertyValue('appearance') || ''); if (ap === 'base' || ap === 'base-select') isBase = true; } catch(_) {}\n"
        "          }\n"
        "          if (!isBase && this.ownerDocument && this.ownerDocument.querySelectorAll) {\n"
        "            for (const st of this.ownerDocument.querySelectorAll('style')) {\n"
        "              if (/appearance\\s*:\\s*base/i.test(st.textContent || '')) { isBase = true; break; }\n"
        "            }\n"
        "          }\n"
        "          if (isBase) globalThis._gravitySetPopoverOpen(dl, true);\n"
        "        }\n"
        "      }\n"
        "      return _origFocusF.apply(this, arguments);\n"
        "    };\n"
        "  }\n"
        "  if (!globalThis.BroadcastChannel) {\n"
        "    const _bcReg = new Map();\n"
        "    class BroadcastChannel extends globalThis.EventTarget {\n"
        "      constructor(name){\n"
        "        if (arguments.length < 1) throw new TypeError('BroadcastChannel requires name');\n"
        "        super();\n"
        "        this.name = String(name);\n"
        "        this._closed = false;\n"
        "        this.onmessage = null;\n"
        "        this.onmessageerror = null;\n"
        "        let set = _bcReg.get(this.name); if (!set) { set = new Set(); _bcReg.set(this.name, set); }\n"
        "        set.add(this);\n"
        "      }\n"
        "      postMessage(msg){\n"
        "        if (this._closed) throw new DOMException('Channel is closed', 'InvalidStateError');\n"
        "        const peers = _bcReg.get(this.name); if (!peers) return;\n"
        "        for (const peer of Array.from(peers)) {\n"
        "          if (peer === this || peer._closed) continue;\n"
        "          queueMicrotask(() => {\n"
        "            if (peer._closed) return;\n"
        "            const ev = new globalThis.MessageEvent('message', { data: msg, origin: (globalThis.location && globalThis.location.origin) || '' });\n"
        "            if (typeof peer.onmessage === 'function') peer.onmessage(ev);\n"
        "            peer.dispatchEvent(ev);\n"
        "          });\n"
        "        }\n"
        "      }\n"
        "      close(){ this._closed = true; const peers = _bcReg.get(this.name); if (peers) peers.delete(this); }\n"
        "    }\n"
        "    globalThis.BroadcastChannel = BroadcastChannel;\n"
        "  }\n"
        "  if (globalThis.document && globalThis.document.querySelectorAll) {\n"
        "    _upgradeFormCustomTag(globalThis.document);\n"
        "    for (const inp of globalThis.document.querySelectorAll('input[defaultindeterminate]')) _getInputSt(inp);\n"
        "    for (const sel of globalThis.document.querySelectorAll('select')) {\n"
        "      if (sel.querySelector('selectedcontent')) {\n"
        "        _updateSelectSelectedness(sel, false, null, false, true);\n"
        "        _updateSelectSelectedContents(sel, true);\n"
        "      }\n"
        "    }\n"
        "  }\n";
    js.append(kPost8c);

    /* Chunk 8d: Special form pseudo-class queries (:valid/:invalid/:filtered), execCommand, and Form-Associated Custom Elements */
    static constexpr std::string_view kPost8d =
        "  const _wrapSpecialFormQueries = obj => {\n"
        "    if (!obj) return;\n"
        "    const isDoc = (obj === globalThis.document), own = Object.prototype.hasOwnProperty;\n"
        "    const _collectAllEls = root => {\n"
        "      const out = []; const stk = [];\n"
        "      for (let c = root.lastChild; c; c = c.previousSibling) if (c.nodeType === 1) stk.push(c);\n"
        "      while (stk.length) {\n"
        "        const cur = stk.pop(); out.push(cur);\n"
        "        for (let c = cur.lastChild; c; c = c.previousSibling) if (c.nodeType === 1) stk.push(c);\n"
        "      }\n"
        "      return out;\n"
        "    };\n"
        "    const _matchSpecialSel = (el, s) => {\n"
        "      if (s === ':valid') return _evalCssValidState(el) === 1;\n"
        "      if (s === ':invalid') return _evalCssValidState(el) === -1;\n"
        "      if (s === ':user-valid') return !!(globalThis._gravityIsUserInteracted && globalThis._gravityIsUserInteracted(el)) && _evalCssValidState(el) === 1;\n"
        "      if (s === ':user-invalid') return !!(globalThis._gravityIsUserInteracted && globalThis._gravityIsUserInteracted(el)) && _evalCssValidState(el) === -1;\n"
        "      if (s === ':filtered') return _filteredOpts.has(el);\n"
        "      if (s === 'option:not(:filtered)') return el.localName === 'option' && !_filteredOpts.has(el);\n"
        "      if (s === ':not(:filtered)') return !_filteredOpts.has(el);\n"
        "      return null;\n"
        "    };\n"
        "    if (obj.querySelectorAll && (!isDoc || own.call(obj, 'querySelectorAll'))) {\n"
        "      const oQsa = obj.querySelectorAll;\n"
        "      obj.querySelectorAll = function(sel){\n"
        "        const s = String(sel || '').trim();\n"
        "        if (s === ':valid' || s === ':invalid' || s === ':user-valid' || s === ':user-invalid' || s === ':filtered' || s === ':not(:filtered)' || s === 'option:not(:filtered)') {\n"
        "          const all = _collectAllEls(this);\n"
        "          const hit = [];\n"
        "          for (let i = 0; i < all.length; i++) if (_matchSpecialSel(all[i], s)) hit.push(all[i]);\n"
        "          return hit;\n"
        "        }\n"
        "        return oQsa.apply(this, arguments);\n"
        "      };\n"
        "    }\n"
        "    if (obj.querySelector && (!isDoc || own.call(obj, 'querySelector'))) {\n"
        "      const oQs = obj.querySelector;\n"
        "      obj.querySelector = function(sel){\n"
        "        const s = String(sel || '').trim();\n"
        "        if (s === ':valid' || s === ':invalid' || s === ':user-valid' || s === ':user-invalid' || s === ':filtered' || s === ':not(:filtered)' || s === 'option:not(:filtered)') {\n"
        "          const all = _collectAllEls(this);\n"
        "          for (let i = 0; i < all.length; i++) if (_matchSpecialSel(all[i], s)) return all[i];\n"
        "          return null;\n"
        "        }\n"
        "        return oQs.apply(this, arguments);\n"
        "      };\n"
        "    }\n"
        "  };\n"
        "  _wrapSpecialFormQueries(ep);\n"
        "  _wrapSpecialFormQueries(globalThis.Document && globalThis.Document.prototype);\n"
        "  _wrapSpecialFormQueries(globalThis.DocumentFragment && globalThis.DocumentFragment.prototype);\n"
        "  _wrapSpecialFormQueries(globalThis.document);\n"
        "  const _installExecCommand = target => {\n"
        "    if (!target || typeof target.execCommand === 'function') return;\n"
        "    target.execCommand = function(cmd, showUi=false, value=''){\n"
        "      const lc = _asciiLower(String(cmd || ''));\n"
        "      if (lc !== 'inserttext' && lc !== 'inserthtml') return false;\n"
        "      const ae = this.activeElement;\n"
        "      if (!ae || ae.nodeType !== 1 || (ae.localName !== 'input' && ae.localName !== 'textarea')) return false;\n"
        "      let txt = String(value == null ? '' : value);\n"
        "      if (lc === 'inserthtml') txt = txt.replace(/<[^>]*>/g, '');\n"
        "      const cur = ae.value || '';\n"
        "      const ss = (typeof ae.selectionStart === 'number') ? ae.selectionStart : cur.length;\n"
        "      const se = (typeof ae.selectionEnd === 'number') ? ae.selectionEnd : cur.length;\n"
        "      const mx = ae.maxLength;\n"
        "      if (typeof mx === 'number' && mx >= 0) {\n"
        "        const avail = Math.max(0, mx - (cur.length - (se - ss)));\n"
        "        if (txt.length > avail) {\n"
        "          let cut = avail;\n"
        "          if (cut > 0 && cut < txt.length) {\n"
        "            const hi = txt.charCodeAt(cut - 1), lo = txt.charCodeAt(cut);\n"
        "            if (hi >= 0xD800 && hi <= 0xDBFF && lo >= 0xDC00 && lo <= 0xDFFF) cut--;\n"
        "          }\n"
        "          txt = txt.slice(0, cut);\n"
        "        }\n"
        "      }\n"
        "      const next = cur.slice(0, ss) + txt + cur.slice(se);\n"
        "      ae.value = next;\n"
        "      if (ae.localName === 'input') { const ist = _getInputSt(ae); ist.userEdited = true; }\n"
        "      else { const tst = _getTaSt(ae); tst.userEdited = true; }\n"
        "      if (typeof ae.setSelectionRange === 'function') { const p = ss + txt.length; try { ae.setSelectionRange(p, p); } catch(_) {} }\n"
        "      return true;\n"
        "    };\n"
        "  };\n"
        "  _installExecCommand(globalThis.Document && globalThis.Document.prototype);\n"
        "  _installExecCommand(globalThis.document);\n"
        "  /* WHATWG HTML §4.13.2 Form-Associated Custom Elements (attachInternals + formDisabledCallback) */\n"
        "  const _faceInternals = new WeakMap();\n"
        "  const _faceFormVal = new WeakMap();\n"
        "  const _faceLastDis = new WeakMap();\n"
        "  const _isFaceEl = el => !!(el && el.nodeType === 1 && el.constructor && el.constructor.formAssociated === true);\n"
        "  const _isFaceDisabled = el => {\n"
        "    if (!_isFaceEl(el)) return false;\n"
        "    if (_hasAttr(el, 'disabled')) return true;\n"
        "    let childOnPath = el;\n"
        "    for (let anc = el.parentNode; anc && anc.nodeType === 1; childOnPath = anc, anc = anc.parentNode) {\n"
        "      if (anc.namespaceURI === 'http://www.w3.org/1999/xhtml' && (anc.localName === 'fieldset' || anc.localName === 'rangegroup') && _hasAttr(anc, 'disabled')) {\n"
        "        let firstLeg = null;\n"
        "        for (let ch = anc.firstChild; ch; ch = ch.nextSibling) {\n"
        "          if (ch.nodeType === 1 && ch.namespaceURI === 'http://www.w3.org/1999/xhtml' && ch.localName === 'legend') { firstLeg = ch; break; }\n"
        "        }\n"
        "        if (!firstLeg || childOnPath !== firstLeg) return true;\n"
        "      }\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  globalThis._gravityIsFaceEl = _isFaceEl;\n"
        "  globalThis._gravityIsFaceDisabled = _isFaceDisabled;\n"
        "  const _updateOneFaceDisabled = el => {\n"
        "    if (!_isFaceEl(el)) return;\n"
        "    const now = _isFaceDisabled(el);\n"
        "    const prev = _faceLastDis.has(el) ? _faceLastDis.get(el) : false;\n"
        "    if (now !== prev) {\n"
        "      _faceLastDis.set(el, now);\n"
        "      if (typeof el.formDisabledCallback === 'function') el.formDisabledCallback(now);\n"
        "    }\n"
        "  };\n"
        "  const _syncFaceSubtree = root => {\n"
        "    if (!root || root.nodeType !== 1) return;\n"
        "    const stk = [root];\n"
        "    while (stk.length) {\n"
        "      const cur = stk.pop();\n"
        "      if (_isFaceEl(cur)) _updateOneFaceDisabled(cur);\n"
        "      for (let c = cur.lastChild; c; c = c.previousSibling) if (c.nodeType === 1) stk.push(c);\n"
        "    }\n"
        "  };\n"
        "  globalThis._gravitySyncFaceSubtree = _syncFaceSubtree;\n"
        "  globalThis._gravitySyncFacesAfterMove = (op, np, ns) => {\n"
        "    const seen = new Set();\n"
        "    const addR = r => { if (r && r.nodeType === 1 && !seen.has(r)) { seen.add(r); _syncFaceSubtree(r); } };\n"
        "    if (ns) for (let i = 0; i < ns.length; i++) addR(ns[i]);\n"
        "    if (op && (op.localName === 'fieldset' || op.localName === 'rangegroup')) addR(op);\n"
        "    if (np && (np.localName === 'fieldset' || np.localName === 'rangegroup')) addR(np);\n"
        "  };\n"
        "  if (globalThis.HTMLElement && globalThis.HTMLElement.prototype) {\n"
        "    const _origAttachInternals = globalThis.HTMLElement.prototype.attachInternals;\n"
        "    const _enhanceInternals = (el, ei) => {\n"
        "      if (!ei || typeof ei !== 'object') return ei;\n"
        "      if (typeof ei.setFormValue !== 'function') {\n"
        "        ei.setFormValue = function(val, state){\n"
        "          if (!_isFaceEl(el)) throw new DOMException('Not form-associated', 'NotSupportedError');\n"
        "          _faceFormVal.set(el, (val === null || val === undefined) ? null : val);\n"
        "        };\n"
        "      }\n"
        "      if (!('form' in ei)) Object.defineProperty(ei, 'form', { get(){ return _isFaceEl(el) ? _resolveFormOwner(el, false) : null; }, configurable: true });\n"
        "      if (!('willValidate' in ei)) Object.defineProperty(ei, 'willValidate', { get(){ return false; }, configurable: true });\n"
        "      if (!('validationMessage' in ei)) Object.defineProperty(ei, 'validationMessage', { get(){ return ''; }, configurable: true });\n"
        "      if (typeof ei.checkValidity !== 'function') ei.checkValidity = function(){ return true; };\n"
        "      if (typeof ei.reportValidity !== 'function') ei.reportValidity = function(){ return true; };\n"
        "      return ei;\n"
        "    };\n"
        "    globalThis.HTMLElement.prototype.attachInternals = function(){\n"
        "      if (_faceInternals.has(this)) throw new DOMException('ElementInternals already attached', 'NotSupportedError');\n"
        "      const ei = _origAttachInternals ? _origAttachInternals.call(this) : { get shadowRoot(){ return this._el.shadowRoot || null; }, _el: this };\n"
        "      _enhanceInternals(this, ei);\n"
        "      _faceInternals.set(this, ei);\n"
        "      return ei;\n"
        "    };\n"
        "  }\n"
        "  const _origBuildFd = globalThis._gravityBuildFormData;\n"
        "  if (_origBuildFd) {\n"
        "    globalThis._gravityBuildFormData = (fd, form, submitter) => {\n"
        "      _origBuildFd(fd, form, submitter);\n"
        "      const root = form.getRootNode ? form.getRootNode() : (form.ownerDocument || document);\n"
        "      if (!root) return;\n"
        "      const stk = [];\n"
        "      for (let c = root.lastChild; c; c = c.previousSibling) if (c.nodeType === 1) stk.push(c);\n"
        "      while (stk.length) {\n"
        "        const cur = stk.pop();\n"
        "        if (_isFaceEl(cur) && !_isFaceDisabled(cur) && _resolveFormOwner(cur, false) === form) {\n"
        "          const nm = _rawAttr(cur, 'name') || '';\n"
        "          const fv = _faceFormVal.has(cur) ? _faceFormVal.get(cur) : null;\n"
        "          if (nm && fv !== null) fd.append(nm, fv);\n"
        "        }\n"
        "        for (let c = cur.lastChild; c; c = c.previousSibling) if (c.nodeType === 1) stk.push(c);\n"
        "      }\n"
        "    };\n"
        "  }\n"
        "  for (const proto of [globalThis.HTMLFieldSetElement && globalThis.HTMLFieldSetElement.prototype, globalThis.HTMLRangeGroupElement && globalThis.HTMLRangeGroupElement.prototype]) {\n"
        "    if (!proto) continue;\n"
        "    const dDesc = _findPropOwner(proto, 'disabled')[1];\n"
        "    if (dDesc && dDesc.set) {\n"
        "      Object.defineProperty(proto, 'disabled', {\n"
        "        get: dDesc.get,\n"
        "        set(v){ dDesc.set.call(this, v); _syncFaceSubtree(this); },\n"
        "        configurable: true\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  for (const mName of ['appendChild','insertBefore','removeChild','append','prepend','replaceChildren','after','before','replaceWith']) {\n"
        "    const oM = ep[mName];\n"
        "    if (!oM) continue;\n"
        "    ep[mName] = function(...args){\n"
        "      const prevP = (mName === 'removeChild' && args[0]) ? this : null;\n"
        "      const r = oM.apply(this, args);\n"
        "      if (this && (this.localName === 'fieldset' || this.localName === 'rangegroup')) _syncFaceSubtree(this);\n"
        "      if (prevP && (prevP.localName === 'fieldset' || prevP.localName === 'rangegroup')) _syncFaceSubtree(prevP);\n"
        "      for (let i = 0; i < args.length; i++) { const a = args[i]; if (a && a.nodeType === 1) _syncFaceSubtree(a); }\n"
        "      if (this && this.parentNode && (this.parentNode.localName === 'fieldset' || this.parentNode.localName === 'rangegroup')) _syncFaceSubtree(this.parentNode);\n"
        "      return r;\n"
        "    };\n"
        "  }\n"
        "  if (ep.remove) {\n"
        "    const oRmF = ep.remove;\n"
        "    ep.remove = function(){\n"
        "      const p = this.parentNode;\n"
        "      const r = oRmF.apply(this, arguments);\n"
        "      _syncFaceSubtree(this);\n"
        "      if (p && (p.localName === 'fieldset' || p.localName === 'rangegroup')) _syncFaceSubtree(p);\n"
        "      return r;\n"
        "    };\n"
        "  }\n"
        "  if (typeof globalThis.getComputedStyle === 'function') {\n"
        "    const _origFormGcs = globalThis.getComputedStyle;\n"
        "    globalThis.getComputedStyle = function(el, pseudo){\n"
        "      const cs = _origFormGcs.apply(this, arguments);\n"
        "      if (!pseudo && el && el.nodeType === 1 && el.namespaceURI === 'http://www.w3.org/1999/xhtml' && el.localName === 'option' && el.parentElement && el.parentElement.localName === 'select') {\n"
        "        const rawD = el.style && el.style.getPropertyValue ? _asciiLower(el.style.getPropertyValue('display').trim()) : '';\n"
        "        if (rawD === 'inherit') {\n"
        "          return new Proxy(cs, {\n"
        "            get(t, k, r){\n"
        "              if (k === 'display') return 'contents';\n"
        "              if (k === 'getPropertyValue') return p => _asciiLower(String(p || '').trim()) === 'display' ? 'contents' : t.getPropertyValue(p);\n"
        "              const v = Reflect.get(t, k, t);\n"
        "              return typeof v === 'function' ? v.bind(t) : v;\n"
        "            }\n"
        "          });\n"
        "        }\n"
        "      }\n"
        "      return cs;\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.HTMLTextAreaElement && globalThis.HTMLTextAreaElement.prototype) {\n"
        "    const _taProto = globalThis.HTMLTextAreaElement.prototype;\n"
        "    const _origTaGbcr = _taProto.getBoundingClientRect || (ep && ep.getBoundingClientRect);\n"
        "    if (_origTaGbcr) {\n"
        "      _taProto.getBoundingClientRect = function(){\n"
        "        const r = _origTaGbcr.call(this);\n"
        "        if (!this.isConnected || !_hasAttr(this, 'rows')) return r;\n"
        "        const inlineH = this.style && this.style.getPropertyValue ? this.style.getPropertyValue('height').trim() : '';\n"
        "        if (inlineH && _asciiLower(inlineH) !== 'auto') return r;\n"
        "        const cs = globalThis.getComputedStyle ? globalThis.getComputedStyle(this) : null;\n"
        "        const lh = cs ? parseFloat(cs.lineHeight) : NaN;\n"
        "        const rows = _parseNonNegInt(_rawAttr(this, 'rows'), 0);\n"
        "        if (Number.isFinite(lh) && lh > 0 && rows > 0) {\n"
        "          const pt = (cs && parseFloat(cs.paddingTop)) || 0, pb = (cs && parseFloat(cs.paddingBottom)) || 0;\n"
        "          const bt = (cs && parseFloat(cs.borderTopWidth)) || 0, bb = (cs && parseFloat(cs.borderBottomWidth)) || 0;\n"
        "          const h = rows * lh + pt + pb + bt + bb;\n"
        "          const lx = r.left || 0, ty = r.top || 0, w = r.width || 0;\n"
        "          return { left: lx, top: ty, x: lx, y: ty, width: w, height: h, right: lx + w, bottom: ty + h };\n"
        "        }\n"
        "        return r;\n"
        "      };\n"
        "    }\n"
        "  }\n"
        "})();\n";
    js.append(kPost8d);

    eval_boot_script(vm, js, "<gravity-html-forms-post-boot>");
}

} /* namespace gravity::qjs */
