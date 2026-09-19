#include "nmea_parser.h"

bool nmeaFindHeader(
    const char *data,
    std::size_t length,
    char *result,
    std::size_t resultSize)
{
    if (data == nullptr ||
        result == nullptr ||
        resultSize < 3) {

        return false;
    }

    for (std::size_t i = 0;
         i < length;
         ++i) {

        if (data[i] != '$') {
            continue;
        }

        std::size_t out = 0;

        for (std::size_t j = i;
             j < length &&
             out < resultSize - 1;
             ++j) {

            const char c = data[j];

            if (c == ',' ||
                c == '\r' ||
                c == '\n') {

                break;
            }

            if (c < 32 ||
                c > 126) {

                break;
            }

            result[out++] = c;
        }

        result[out] = '\0';

        // "$GPRMC" 等を想定
        if (out >= 6) {
            return true;
        }
    }

    return false;
}
