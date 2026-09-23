#include "nmea_parser.h"

#include <cctype>
#include <cstdint>
#include <cstring>

namespace {

bool isLeapYear(int year)
{
    return
        (year % 4 == 0 &&
         year % 100 != 0)
        ||
        (year % 400 == 0);
}

int daysInMonth(
    int year,
    int month)
{
    static const int days[] = {
        31, 28, 31, 30,
        31, 30, 31, 31,
        30, 31, 30, 31
    };

    if (month < 1 ||
        month > 12) {

        return 0;
    }

    if (month == 2 &&
        isLeapYear(year)) {

        return 29;
    }

    return days[month - 1];
}

bool isValidDate(
    int year,
    int month,
    int day)
{
    if (year < 2000 ||
        year > 2099) {

        return false;
    }

    const int dim =
        daysInMonth(
            year,
            month
        );

    return
        dim > 0 &&
        day >= 1 &&
        day <= dim;
}

bool parseTwoDigits(
    const char *text,
    int &value)
{
    if (text == nullptr ||
        !std::isdigit(
            static_cast<unsigned char>(text[0])
        ) ||
        !std::isdigit(
            static_cast<unsigned char>(text[1])
        )) {

        return false;
    }

    value =
        (text[0] - '0') * 10 +
        (text[1] - '0');

    return true;
}

bool isRmcHeader(
    const char *sentence)
{
    if (sentence == nullptr) {
        return false;
    }

    // "$" + 2-character talker ID + "RMC"
    return
        sentence[0] == '$' &&
        sentence[1] != '\0' &&
        sentence[2] != '\0' &&
        sentence[3] == 'R' &&
        sentence[4] == 'M' &&
        sentence[5] == 'C' &&
        sentence[6] == ',';
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }

    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }

    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }

    return -1;
}

bool checksumIsValid(
    const char *sentence)
{
    const char *star =
        std::strchr(
            sentence,
            '*'
        );

    // A sentence without checksum is accepted as before.
    if (star == nullptr) {
        return true;
    }

    if (star[1] == '\0' ||
        star[2] == '\0') {

        return false;
    }

    const int high =
        hexValue(star[1]);

    const int low =
        hexValue(star[2]);

    if (high < 0 ||
        low < 0) {

        return false;
    }

    uint8_t calculated = 0;

    for (const char *p = sentence + 1;
         p < star;
         ++p) {

        calculated ^=
            static_cast<uint8_t>(*p);
    }

    const uint8_t expected =
        static_cast<uint8_t>(
            (high << 4) | low
        );

    return
        calculated == expected;
}

// Keep empty CSV fields while retrieving a field by index.
bool getField(
    const char *sentence,
    int targetIndex,
    char *output,
    std::size_t outputSize)
{
    if (sentence == nullptr ||
        output == nullptr ||
        outputSize == 0 ||
        targetIndex < 0) {

        return false;
    }

    int fieldIndex = 0;

    const char *fieldStart =
        sentence;

    const char *p =
        sentence;

    while (true) {

        const bool endOfField =
            *p == ',' ||
            *p == '*' ||
            *p == '\r' ||
            *p == '\n' ||
            *p == '\0';

        if (endOfField) {

            if (fieldIndex ==
                targetIndex) {

                const std::size_t length =
                    static_cast<std::size_t>(
                        p - fieldStart
                    );

                if (length >=
                    outputSize) {

                    return false;
                }

                std::memcpy(
                    output,
                    fieldStart,
                    length
                );

                output[length] =
                    '\0';

                return true;
            }

            if (*p != ',') {
                return false;
            }

            ++fieldIndex;

            fieldStart =
                p + 1;
        }

        if (*p == '\0') {
            return false;
        }

        ++p;
    }
}

bool parseTimeField(
    const char *field,
    int &hour,
    int &minute,
    int &second,
    uint16_t &millisecond)
{
    // hhmmss or hhmmss.sss...
    if (field == nullptr ||
        std::strlen(field) < 6) {

        return false;
    }

    if (!parseTwoDigits(
            field,
            hour) ||
        !parseTwoDigits(
            field + 2,
            minute) ||
        !parseTwoDigits(
            field + 4,
            second)) {

        return false;
    }

    if (hour > 23 ||
        minute > 59 ||
        second > 59) {

        return false;
    }

    millisecond = 0;

    const char *fraction =
        field + 6;

    if (*fraction == '\0') {
        return true;
    }

    if (*fraction != '.') {
        return false;
    }

    ++fraction;

    // If a decimal point exists, require at least one digit and validate
    // every remaining character. Only the first three digits are needed;
    // missing digits are padded with zeroes.
    if (*fraction == '\0') {
        return false;
    }

    int digits = 0;
    uint16_t value = 0;

    for (const char *p = fraction;
         *p != '\0';
         ++p) {

        if (!std::isdigit(
                static_cast<unsigned char>(*p)
            )) {

            return false;
        }

        if (digits < 3) {
            value =
                static_cast<uint16_t>(
                    value * 10 +
                    (*p - '0')
                );
        }

        ++digits;
    }

    if (digits == 1) {
        value *= 100;
    } else if (digits == 2) {
        value *= 10;
    }

    millisecond = value;

    return true;
}

bool parseDateField(
    const char *field,
    int &year,
    int &month,
    int &day)
{
    // ddmmyy
    if (field == nullptr ||
        std::strlen(field) != 6) {

        return false;
    }

    int twoDigitYear = 0;

    if (!parseTwoDigits(
            field,
            day) ||
        !parseTwoDigits(
            field + 2,
            month) ||
        !parseTwoDigits(
            field + 4,
            twoDigitYear)) {

        return false;
    }

    year =
        2000 + twoDigitYear;

    return
        isValidDate(
            year,
            month,
            day
        );
}

} // namespace

bool nmeaParseRmc(
    const char *sentence,
    NmeaRmcData &result)
{
    result =
        NmeaRmcData{};

    if (!isRmcHeader(
            sentence)) {

        return false;
    }

    if (!checksumIsValid(
            sentence)) {

        return false;
    }

    char timeField[20];
    char statusField[4];
    char dateField[12];

    if (!getField(
            sentence,
            1,
            timeField,
            sizeof(timeField)) ||
        !getField(
            sentence,
            2,
            statusField,
            sizeof(statusField)) ||
        !getField(
            sentence,
            9,
            dateField,
            sizeof(dateField))) {

        return false;
    }

    int hour = 0;
    int minute = 0;
    int second = 0;
    uint16_t millisecond = 0;

    int year = 0;
    int month = 0;
    int day = 0;

    if (!parseTimeField(
            timeField,
            hour,
            minute,
            second,
            millisecond)) {

        return false;
    }

    if (!parseDateField(
            dateField,
            year,
            month,
            day)) {

        return false;
    }

    if (statusField[0] != 'A' &&
        statusField[0] != 'V') {

        return false;
    }

    result.utc.tm_year =
        year - 1900;

    result.utc.tm_mon =
        month - 1;

    result.utc.tm_mday =
        day;

    result.utc.tm_hour =
        hour;

    result.utc.tm_min =
        minute;

    result.utc.tm_sec =
        second;

    result.utc.tm_isdst =
        0;

    result.millisecond =
        millisecond;

    result.navigationValid =
        statusField[0] == 'A';

    return true;
}

bool nmeaAddHours(
    const std::tm &source,
    int offsetHours,
    std::tm &result)
{
    result =
        source;

    int year =
        result.tm_year + 1900;

    int month =
        result.tm_mon + 1;

    int day =
        result.tm_mday;

    int hour =
        result.tm_hour + offsetHours;

    if (!isValidDate(
            year,
            month,
            day)) {

        return false;
    }

    while (hour >= 24) {

        hour -= 24;
        ++day;

        const int dim =
            daysInMonth(
                year,
                month
            );

        if (day > dim) {

            day = 1;
            ++month;

            if (month > 12) {

                month = 1;
                ++year;

                if (year > 2099) {
                    return false;
                }
            }
        }
    }

    while (hour < 0) {

        hour += 24;
        --day;

        if (day < 1) {

            --month;

            if (month < 1) {

                month = 12;
                --year;

                if (year < 2000) {
                    return false;
                }
            }

            day =
                daysInMonth(
                    year,
                    month
                );
        }
    }

    result.tm_year =
        year - 1900;

    result.tm_mon =
        month - 1;

    result.tm_mday =
        day;

    result.tm_hour =
        hour;

    result.tm_isdst =
        0;

    return true;
}
