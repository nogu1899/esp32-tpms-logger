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
