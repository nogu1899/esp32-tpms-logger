#pragma once

#include <ctime>

// ==================================================
// RMC
// ==================================================

struct NmeaRmcData
{
    std::tm utc{};
    bool navigationValid = false;
};

// 完全なNMEA RMCセンテンスを解析する。
// 対応例:
//   $GPRMC,...
//   $GNRMC,...
//   $GLRMC,...
//
// talker IDは限定せず、sentence typeがRMCなら受け付ける。
//
// true:
//   文法、日時、チェックサム(存在する場合)が正常。
//   navigationValid に A/V が入る。
//
// false:
//   RMCではない、形式不正、日時不正、checksum不正。
bool nmeaParseRmc(
    const char *sentence,
    NmeaRmcData &result
);

// UTCのtmを、指定時間オフセットのローカル時刻へ変換。
// 月末、年末、うるう年の繰り上がりに対応。
bool nmeaAddHours(
    const std::tm &source,
    int offsetHours,
    std::tm &result
);
