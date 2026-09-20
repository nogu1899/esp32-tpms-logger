#pragma once

#include <cstddef>

enum class RaceBoxState
{
    Idle,
    Scanning,
    Connecting,
    Connected,
    FindingService,
    FindingTx,
    Subscribing,
    WaitingNmea,

    NotFound,
    ScanStartError,
    ConnectError,
    ServiceError,
    TxCharacteristicError,
    SubscribeError,
    Disconnected,
    InitError
};

bool raceboxBleBegin();
void raceboxBleLoop();

void raceboxBleStartScan();

// RTC同期完了後など、RaceBoxとのBLE接続を明示的に切断する。
// true  = disconnect要求を受け付けた / 既に未接続
// false = disconnect要求に失敗
bool raceboxBleDisconnect();

RaceBoxState raceboxBleGetState();

const char *raceboxBleStateText(
    RaceBoxState state
);

// 完全なRMCセンテンスを1文取得する。
// BLE notificationの境界とは無関係に、
// \r/\n まで組み立てた文だけを返す。
bool raceboxBleConsumeRmcSentence(
    char *buffer,
    std::size_t bufferSize
);
