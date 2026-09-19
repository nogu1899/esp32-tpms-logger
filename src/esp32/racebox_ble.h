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
    BleDataReceived,
    NmeaReceived,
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
const char *raceboxBleStateText(RaceBoxState state);

// 新しいNMEAヘッダを1回だけ取得。
// 例: "$GPRMC"
bool raceboxBleConsumeNmeaHeader(
    char *buffer,
    std::size_t bufferSize
);
