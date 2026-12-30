#include <stdint.h>

#include "io.h"

#define CMOS_INDEX 0x70
#define CMOS_DATA  0x71
#define RTC_SECOND 0x00
#define RTC_MINUTE 0x02
#define RTC_HOUR   0x04
#define RTC_DAY    0x07
#define RTC_MONTH  0x08
#define RTC_YEAR   0x09
#define RTC_A      0x0a
#define RTC_B      0x0b
#define RTC_UIP    0x80 // update in progress
#define RTC_BINARY 0x04
#define RTC_24H    0x02
#define RTC_PM     0x80 // in the hour, of a 12-hour clock

static uint8_t cmos_read(uint8_t reg) {
    outb(CMOS_INDEX, reg);
    return inb(CMOS_DATA);
}

struct rtc_time {
    uint8_t second, minute, hour, day, month, year;
};

static struct rtc_time rtc_read_once() {
    while (cmos_read(RTC_A) & RTC_UIP) {
    }
    return (struct rtc_time){
        .second = cmos_read(RTC_SECOND),
        .minute = cmos_read(RTC_MINUTE),
        .hour = cmos_read(RTC_HOUR),
        .day = cmos_read(RTC_DAY),
        .month = cmos_read(RTC_MONTH),
        .year = cmos_read(RTC_YEAR),
    };
}

static bool is_same_time(const struct rtc_time *a, const struct rtc_time *b) {
    return a->second == b->second && a->minute == b->minute &&
           a->hour == b->hour && a->day == b->day && a->month == b->month &&
           a->year == b->year;
}

static uint8_t bcd_to_binary(uint8_t value) {
    return (value & 0x0f) + (value >> 4) * 10;
}

// Days before a date since 1970, for the proleptic Gregorian calendar.
static int64_t count_days_since_1970(int year, int month, int day) {
    year -= month <= 2;
    int64_t era = (year >= 0 ? year : year - 399) / 400;
    int year_of_era = year - era * 400;
    int day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int day_of_era =
        year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + day_of_era - 719468;
}

// Seconds since the epoch; the RTC keeps UTC, and years in 2000-2099.
uint64_t rtc_read() {
    // Read until two in a row are the same: no update fell in between
    struct rtc_time time = rtc_read_once(), previous;
    do {
        previous = time;
        time = rtc_read_once();
    } while (!is_same_time(&time, &previous));

    // Turn BCD and 12-hour into plain numbers
    uint8_t format = cmos_read(RTC_B);
    bool is_pm = time.hour & RTC_PM;
    time.hour &= ~RTC_PM;
    if (!(format & RTC_BINARY)) {
        time.second = bcd_to_binary(time.second);
        time.minute = bcd_to_binary(time.minute);
        time.hour = bcd_to_binary(time.hour);
        time.day = bcd_to_binary(time.day);
        time.month = bcd_to_binary(time.month);
        time.year = bcd_to_binary(time.year);
    }
    if (!(format & RTC_24H)) {
        time.hour = time.hour % 12 + (is_pm ? 12 : 0);
    }

    // Count the seconds since 1970
    int64_t days =
        count_days_since_1970(2000 + time.year, time.month, time.day);
    return days * 86400 + time.hour * 3600 + time.minute * 60 + time.second;
}
