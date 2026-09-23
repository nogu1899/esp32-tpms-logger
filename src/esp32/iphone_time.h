#pragma once

#include <ctime>

enum class IPhoneTimeState
{
    Idle,
    Advertising,
    Connected,
    Pairing,
    WaitingCts,
    ReadingTime,
    Success,

    Timeout,
    SecurityError,
    ReadError,
    Disconnected,
    InitError
};

bool iphoneTimeBegin();
bool iphoneTimeStart();
void iphoneTimeLoop();
void iphoneTimeStop();

bool iphoneTimeIsBusy();

IPhoneTimeState iphoneTimeGetState();

const char *iphoneTimeStateText(
    IPhoneTimeState state
);

bool iphoneTimeConsumeDateTime(
    std::tm &timeInfo
);
