#pragma once

#include <cstddef>

// 受信バッファ内から "$GPRMC" / "$GNRMC" 等の
// NMEAセンテンス識別子を取り出す。
// 見つかった場合 true。
bool nmeaFindHeader(
    const char *data,
    std::size_t length,
    char *result,
    std::size_t resultSize
);
