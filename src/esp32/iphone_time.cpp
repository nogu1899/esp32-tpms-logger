#include "iphone_time.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEUtils.h>

#include <cstddef>
#include <cstdint>

namespace {

constexpr char DEVICE_NAME[] =
    "TPMS Logger";

constexpr char CTS_SERVICE_UUID[] =
    "1805";

constexpr char CURRENT_TIME_UUID[] =
    "2A2B";

constexpr char GATT_SERVICE_UUID[] =
    "1801";

constexpr char SERVICE_CHANGED_UUID[] =
    "2A05";

constexpr uint32_t CONNECT_TIMEOUT_MS =
    60000;

constexpr uint32_t CTS_DISCOVERY_RETRY_MS =
    700;

NimBLEServer *server =
    nullptr;

NimBLEAdvertising *advertising =
    nullptr;

NimBLEClient *iphoneClient =
    nullptr;

volatile bool connectedEvent =
    false;

volatile bool disconnectedEvent =
    false;

volatile bool authenticationEvent =
    false;

volatile bool authenticationOk =
    false;

volatile bool serviceChangedEvent =
    false;

bool intentionalDisconnect =
    false;

bool securityRequested =
    false;

bool serviceChangedSubscribed =
    false;

bool currentTimeSubscribed =
    false;

IPhoneTimeState state =
    IPhoneTimeState::Idle;

uint32_t startedAt =
    0;

uint32_t lastCtsAttemptAt =
    0;

std::tm latestTime{};

bool timeReady =
    false;


void setState(
    IPhoneTimeState newState)
{
    state =
        newState;
}


bool validDateTime(
    int year,
    int month,
    int day,
    int hour,
    int minute,
    int second)
{
    return
        year >= 2000 &&
        year <= 2099 &&
        month >= 1 &&
        month <= 12 &&
        day >= 1 &&
        day <= 31 &&
        hour >= 0 &&
        hour <= 23 &&
        minute >= 0 &&
        minute <= 59 &&
        second >= 0 &&
        second <= 59;
}


bool parseCurrentTime(
    const NimBLEAttValue &value,
    std::tm &result)
{
    // Current Time (0x2A2B) begins with Date Time:
    // year LE16, month, day, hour, minute, second.
    // CTS specifies this as the iPhone's LOCAL date/time.
    if (value.size() < 7) {
        return false;
    }

    const uint8_t *data =
        value.data();

    const int year =
        static_cast<int>(data[0]) |
        (
            static_cast<int>(data[1])
            << 8
        );

    const int month =
        data[2];

    const int day =
        data[3];

    const int hour =
        data[4];

    const int minute =
        data[5];

    const int second =
        data[6];

    if (!validDateTime(
            year,
            month,
            day,
            hour,
            minute,
            second)) {

        return false;
    }

    result =
        std::tm{};

    result.tm_year =
        year - 1900;

    result.tm_mon =
        month - 1;

    result.tm_mday =
        day;

    result.tm_hour =
        hour;

    result.tm_min =
        minute;

    result.tm_sec =
        second;

    if (value.size() >= 8 &&
        data[7] >= 1 &&
        data[7] <= 7) {

        // Bluetooth Monday=1 ... Sunday=7,
        // std::tm Sunday=0 ... Saturday=6.
        result.tm_wday =
            data[7] % 7;
    }

    result.tm_isdst =
        -1;

    return true;
}


void serviceChangedNotifyCallback(
    NimBLERemoteCharacteristic *characteristic,
    uint8_t *data,
    std::size_t length,
    bool isNotify)
{
    (void)characteristic;
    (void)data;
    (void)length;
    (void)isNotify;

    serviceChangedEvent =
        true;
}


void subscribeServiceChanged()
{
    if (serviceChangedSubscribed ||
        iphoneClient == nullptr ||
        !iphoneClient->isConnected()) {

        return;
    }

    NimBLERemoteService *gattService =
        iphoneClient->getService(
            GATT_SERVICE_UUID
        );

    if (gattService == nullptr) {
        return;
    }

    NimBLERemoteCharacteristic *changed =
        gattService->getCharacteristic(
            SERVICE_CHANGED_UUID
        );

    if (changed == nullptr ||
        !changed->canIndicate()) {

        return;
    }

    serviceChangedSubscribed =
        changed->subscribe(
            false,
            serviceChangedNotifyCallback
        );
}


void currentTimeNotifyCallback(
    NimBLERemoteCharacteristic *characteristic,
    uint8_t *data,
    std::size_t length,
    bool isNotify)
{
    (void)characteristic;
    (void)data;
    (void)isNotify;

    Serial.printf(
        "[IPHONE] CTS Current Time notification, len=%u\n",
        static_cast<unsigned>(
            length
        )
    );
}


bool subscribeCurrentTime(
    NimBLERemoteCharacteristic *currentTime)
{
    if (currentTimeSubscribed) {
        return true;
    }

    if (currentTime == nullptr ||
        !currentTime->canNotify()) {

        Serial.println(
            "[IPHONE] CTS Current Time does not support notify"
        );

        return false;
    }

    currentTimeSubscribed =
        currentTime->subscribe(
            true,
            currentTimeNotifyCallback
        );

    Serial.printf(
        "[IPHONE] CTS notify subscription=%s\n",
        currentTimeSubscribed
            ? "OK"
            : "FAILED"
    );

    return currentTimeSubscribed;
}


bool tryReadIPhoneTime()
{
    if (iphoneClient == nullptr ||
        !iphoneClient->isConnected()) {

        return false;
    }

    NimBLERemoteService *cts =
        iphoneClient->getService(
            CTS_SERVICE_UUID
        );

    if (cts == nullptr) {
        return false;
    }

    NimBLERemoteCharacteristic *currentTime =
        cts->getCharacteristic(
            CURRENT_TIME_UUID
        );

    if (currentTime == nullptr ||
        !currentTime->canRead()) {

        setState(
            IPhoneTimeState::ReadError
        );

        return false;
    }

    setState(
        IPhoneTimeState::ReadingTime
    );

    const NimBLEAttValue value =
        currentTime->readValue();

    std::tm parsed{};

    if (!parseCurrentTime(
            value,
            parsed)) {

        setState(
            IPhoneTimeState::ReadError
        );

        return false;
    }

    latestTime =
        parsed;

    // Keep using CTS after the one-shot read.
    //
    // Apple's accessory guidance says iOS keeps the BLE link to a
    // paired accessory while it uses one of the iOS-provided services.
    // Staying subscribed to Current Time gives iOS an active CTS use.
    subscribeCurrentTime(
        currentTime
    );

    Serial.printf(
        "[IPHONE] CTS read OK %04d-%02d-%02d %02d:%02d:%02d, bonds=%d\n",
        parsed.tm_year + 1900,
        parsed.tm_mon + 1,
        parsed.tm_mday,
        parsed.tm_hour,
        parsed.tm_min,
        parsed.tm_sec,
        NimBLEDevice::getNumBonds()
    );

    timeReady =
        true;

    setState(
        IPhoneTimeState::Success
    );

    return true;
}


class IPhoneServerCallbacks :
    public NimBLEServerCallbacks
{
    void onConnect(
        NimBLEServer *pServer,
        NimBLEConnInfo &connInfo) override
    {
        iphoneClient =
            pServer->getClient(
                connInfo
            );

        Serial.printf(
            "[IPHONE] connected peer=%s encrypted=%s bonded=%s bonds=%d\n",
            connInfo.getAddress()
                .toString()
                .c_str(),
            connInfo.isEncrypted()
                ? "yes"
                : "no",
            connInfo.isBonded()
                ? "yes"
                : "no",
            NimBLEDevice::getNumBonds()
        );

        connectedEvent =
            true;
    }


    void onDisconnect(
        NimBLEServer *pServer,
        NimBLEConnInfo &connInfo,
        int reason) override
    {
        (void)pServer;

        Serial.printf(
            "[IPHONE] disconnected peer=%s reason=%d bonds=%d\n",
            connInfo.getAddress()
                .toString()
                .c_str(),
            reason,
            NimBLEDevice::getNumBonds()
        );

        disconnectedEvent =
            true;
    }


    void onAuthenticationComplete(
        NimBLEConnInfo &connInfo) override
    {
        authenticationOk =
            connInfo.isEncrypted();

        Serial.printf(
            "[IPHONE] auth complete encrypted=%s authenticated=%s bonded=%s bonds=%d\n",
            connInfo.isEncrypted()
                ? "yes"
                : "no",
            connInfo.isAuthenticated()
                ? "yes"
                : "no",
            connInfo.isBonded()
                ? "yes"
                : "no",
            NimBLEDevice::getNumBonds()
        );

        authenticationEvent =
            true;
    }
};

IPhoneServerCallbacks
    serverCallbacks;


bool configureAdvertising()
{
    if (advertising == nullptr) {
        return false;
    }

    // Start from a completely clean advertising object.
    if (!advertising->reset()) {
        Serial.println(
            "[IPHONE] advertising reset failed"
        );

        return false;
    }

    // Make the mode explicit.  This should already be the default
    // when the peripheral role is enabled, but being explicit makes
    // this test easier to diagnose.
    if (!advertising->setConnectableMode(
            BLE_GAP_CONN_MODE_UND)) {

        Serial.println(
            "[IPHONE] setConnectableMode failed"
        );

        return false;
    }

    if (!advertising->setDiscoverableMode(
            BLE_GAP_DISC_MODE_GEN)) {

        Serial.println(
            "[IPHONE] setDiscoverableMode failed"
        );

        return false;
    }


    // --------------------------------------------------
    // Primary advertisement
    // --------------------------------------------------
    //
    // Keep the primary packet short and simple:
    //   Flags
    //   CTS Service Solicitation (0x1805)
    //   Device Information Service (0x180A)
    //
    // The device name is deliberately placed in the scan response.
    //
    NimBLEAdvertisementData advData{};

    advData.setFlags(
        BLE_HS_ADV_F_DISC_GEN
    );

    // AD type 0x14 = List of 16-bit Service Solicitation UUIDs.
    // UUID 0x1805 is little-endian in the advertising payload.
    const uint8_t ctsSolicitation[] = {
        0x03,
        0x14,
        0x05,
        0x18
    };

    if (!advData.addData(
            ctsSolicitation,
            sizeof(ctsSolicitation))) {

        Serial.println(
            "[IPHONE] CTS solicitation add failed"
        );

        return false;
    }

    // --------------------------------------------------
    // Scan response
    // --------------------------------------------------
    //
    // NimBLE-Arduino 2.x does not enable scan responses by default.
    // Put the complete name here so nRF Connect should display
    // "TPMS Logger" after its active scan receives the response.
    //
    NimBLEAdvertisementData scanData{};

    if (!scanData.setName(
            DEVICE_NAME,
            true)) {

        Serial.println(
            "[IPHONE] scan-response name failed"
        );

        return false;
    }

    advertising->enableScanResponse(
        true
    );

    if (!advertising->setAdvertisementData(
            advData)) {

        Serial.println(
            "[IPHONE] setAdvertisementData failed"
        );

        return false;
    }

    if (!advertising->setScanResponseData(
            scanData)) {

        Serial.println(
            "[IPHONE] setScanResponseData failed"
        );

        return false;
    }

    Serial.println(
        "[IPHONE] advertising configured"
    );

    return true;
}

} // namespace


bool iphoneTimeBegin()
{
    if (!NimBLEDevice::setDeviceName(
            DEVICE_NAME)) {

        setState(
            IPhoneTimeState::InitError
        );

        return false;
    }

    NimBLEDevice::setSecurityAuth(
        true,   // bonding
        false,  // MITM
        true    // secure connections
    );

    NimBLEDevice::setSecurityIOCap(
        BLE_HS_IO_NO_INPUT_OUTPUT
    );

    server =
        NimBLEDevice::createServer();

    if (server == nullptr) {

        setState(
            IPhoneTimeState::InitError
        );

        return false;
    }

    server->setCallbacks(
        &serverCallbacks,
        false
    );

    server->advertiseOnDisconnect(
        false
    );

    // Device Information Service recommended by Apple.
    NimBLEService *deviceInfo =
        server->createService(
            "180A"
        );

    if (deviceInfo != nullptr) {

        NimBLECharacteristic *manufacturer =
            deviceInfo->createCharacteristic(
                "2A29",
                NIMBLE_PROPERTY::READ
            );

        NimBLECharacteristic *model =
            deviceInfo->createCharacteristic(
                "2A24",
                NIMBLE_PROPERTY::READ
            );

        NimBLECharacteristic *firmware =
            deviceInfo->createCharacteristic(
                "2A26",
                NIMBLE_PROPERTY::READ
            );

        NimBLECharacteristic *software =
            deviceInfo->createCharacteristic(
                "2A28",
                NIMBLE_PROPERTY::READ
            );

        if (manufacturer != nullptr) {
            manufacturer->setValue(
                "DIY"
            );
        }

        if (model != nullptr) {
            model->setValue(
                "ESP32 TPMS Logger"
            );
        }

        if (firmware != nullptr) {
            firmware->setValue(
                "1.0"
            );
        }

        if (software != nullptr) {
            software->setValue(
                "1.0"
            );
        }
    }

    if (!server->start()) {

        setState(
            IPhoneTimeState::InitError
        );

        return false;
    }

    advertising =
        server->getAdvertising();

    if (!configureAdvertising()) {

        setState(
            IPhoneTimeState::InitError
        );

        return false;
    }

    Serial.println(
        "[IPHONE] BLE peripheral ready"
    );

    Serial.printf(
        "[IPHONE] stored bonds=%d\n",
        NimBLEDevice::getNumBonds()
    );

    for (int i = 0;
         i < NimBLEDevice::getNumBonds();
         ++i) {

        const NimBLEAddress bondedAddress =
            NimBLEDevice::getBondedAddress(
                i
            );

        Serial.printf(
            "[IPHONE] bonded peer=%s\n",
            bondedAddress
                .toString()
                .c_str()
        );
    }

    setState(
        IPhoneTimeState::Idle
    );

    return true;
}


bool iphoneTimeStart()
{
    if (server == nullptr ||
        advertising == nullptr) {

        setState(
            IPhoneTimeState::InitError
        );

        return false;
    }


    // Fresh request state.
    connectedEvent =
        false;

    disconnectedEvent =
        false;

    authenticationEvent =
        false;

    authenticationOk =
        false;

    serviceChangedEvent =
        false;

    intentionalDisconnect =
        false;

    timeReady =
        false;

    startedAt =
        millis();

    lastCtsAttemptAt =
        0;


    // --------------------------------------------------
    // Fast path:
    // iPhone is already connected from the first pairing.
    // Do NOT disconnect it. Reuse the same BLE link.
    // --------------------------------------------------
    if (iphoneClient != nullptr &&
        iphoneClient->isConnected()) {

        advertising->stop();

        const NimBLEConnInfo info =
            iphoneClient->getConnInfo();

        Serial.printf(
            "[IPHONE] reusing existing connection, encrypted=%s bonded=%s\n",
            info.isEncrypted()
                ? "yes"
                : "no",
            info.isBonded()
                ? "yes"
                : "no"
        );

        if (info.isEncrypted()) {

            securityRequested =
                true;

            authenticationOk =
                true;

            setState(
                IPhoneTimeState::WaitingCts
            );

        } else {

            securityRequested =
                false;

            serviceChangedSubscribed =
                false;

            setState(
                IPhoneTimeState::Connected
            );
        }

        return true;
    }


    // --------------------------------------------------
    // No current link:
    // advertise and wait for the paired iPhone to connect.
    // This is also the first-pairing path.
    // --------------------------------------------------
    iphoneClient =
        nullptr;

    securityRequested =
        false;

    serviceChangedSubscribed =
        false;

    currentTimeSubscribed =
        false;

    Serial.printf(
        "[IPHONE] no active connection; advertising (bonds=%d)\n",
        NimBLEDevice::getNumBonds()
    );

    Serial.println(
        "[IPHONE] starting advertising..."
    );

    if (!advertising->start()) {

        Serial.println(
            "[IPHONE] advertising start FAILED"
        );

        setState(
            IPhoneTimeState::InitError
        );

        return false;
    }

    Serial.printf(
        "[IPHONE] advertising=%s, name=%s\n",
        advertising->isAdvertising()
            ? "ON"
            : "OFF",
        DEVICE_NAME
    );

    setState(
        IPhoneTimeState::Advertising
    );

    return true;
}

void iphoneTimeLoop()
{
    // Process disconnect even after Success / error.
    if (disconnectedEvent) {

        disconnectedEvent =
            false;

        iphoneClient =
            nullptr;

        securityRequested =
            false;

        serviceChangedSubscribed =
            false;

        currentTimeSubscribed =
            false;

        if (!intentionalDisconnect &&
            state !=
                IPhoneTimeState::Success) {

            setState(
                IPhoneTimeState::Disconnected
            );
        }

        intentionalDisconnect =
            false;
    }

    if (!iphoneTimeIsBusy()) {
        return;
    }

    const uint32_t now =
        millis();

    if (now -
        startedAt >=
        CONNECT_TIMEOUT_MS) {

        iphoneTimeStop();

        setState(
            IPhoneTimeState::Timeout
        );

        return;
    }

    if (connectedEvent) {

        connectedEvent =
            false;

        setState(
            IPhoneTimeState::Connected
        );

        if (advertising != nullptr) {
            advertising->stop();
        }
    }

    if (authenticationEvent) {

        authenticationEvent =
            false;

        if (!authenticationOk) {

            iphoneTimeStop();

            setState(
                IPhoneTimeState::SecurityError
            );

            return;
        }

        setState(
            IPhoneTimeState::WaitingCts
        );
    }

    if (iphoneClient == nullptr ||
        !iphoneClient->isConnected()) {

        return;
    }

    if (!securityRequested) {

        const NimBLEConnInfo info =
            iphoneClient->getConnInfo();

        if (info.isEncrypted()) {

            authenticationOk =
                true;

            setState(
                IPhoneTimeState::WaitingCts
            );

        } else {

            setState(
                IPhoneTimeState::Pairing
            );

            securityRequested =
                true;

            Serial.println(
                "[IPHONE] requesting security synchronously..."
            );

            // Use the synchronous form temporarily so we can see
            // the exact NimBLE pairing/security failure code.
            const bool secured =
                iphoneClient->secureConnection(
                    false
                );

            const int securityRc =
                iphoneClient->getLastError();

            Serial.printf(
                "[IPHONE] secureConnection result=%s rc=%d (0x%X) %s\n",
                secured
                    ? "OK"
                    : "FAILED",
                securityRc,
                static_cast<unsigned>(
                    securityRc
                ),
                NimBLEUtils::returnCodeToString(
                    securityRc
                )
            );

            const NimBLEConnInfo afterSecurity =
                iphoneClient->getConnInfo();

            Serial.printf(
                "[IPHONE] after security encrypted=%s authenticated=%s bonded=%s bonds=%d\n",
                afterSecurity.isEncrypted()
                    ? "yes"
                    : "no",
                afterSecurity.isAuthenticated()
                    ? "yes"
                    : "no",
                afterSecurity.isBonded()
                    ? "yes"
                    : "no",
                NimBLEDevice::getNumBonds()
            );

            if (!secured ||
                !afterSecurity.isEncrypted()) {

                iphoneTimeStop();

                setState(
                    IPhoneTimeState::SecurityError
                );

                return;
            }

            authenticationOk =
                true;

            setState(
                IPhoneTimeState::WaitingCts
            );
        }
    }

    if (state !=
            IPhoneTimeState::WaitingCts &&
        state !=
            IPhoneTimeState::Pairing) {

        return;
    }

    const NimBLEConnInfo info =
        iphoneClient->getConnInfo();

    if (!info.isEncrypted()) {
        return;
    }

    setState(
        IPhoneTimeState::WaitingCts
    );

    // Apple notes that CTS may not be available immediately after
    // connection. Listen for GATT Service Changed when possible.
    subscribeServiceChanged();

    if (serviceChangedEvent) {

        serviceChangedEvent =
            false;

        iphoneClient->deleteServices();

        serviceChangedSubscribed =
            false;

        currentTimeSubscribed =
            false;

        lastCtsAttemptAt =
            0;
    }

    if (now -
        lastCtsAttemptAt <
        CTS_DISCOVERY_RETRY_MS) {

        return;
    }

    lastCtsAttemptAt =
        now;

    tryReadIPhoneTime();
}


void iphoneTimeStop()
{
    if (advertising != nullptr) {
        advertising->stop();
    }

    if (server != nullptr &&
        iphoneClient != nullptr &&
        iphoneClient->isConnected()) {

        intentionalDisconnect =
            true;

        server->disconnect(
            iphoneClient->getConnHandle()
        );
    }
}


bool iphoneTimeIsBusy()
{
    switch (state) {

        case IPhoneTimeState::Advertising:
        case IPhoneTimeState::Connected:
        case IPhoneTimeState::Pairing:
        case IPhoneTimeState::WaitingCts:
        case IPhoneTimeState::ReadingTime:
            return true;

        default:
            return false;
    }
}


IPhoneTimeState iphoneTimeGetState()
{
    return state;
}


const char *iphoneTimeStateText(
    IPhoneTimeState value)
{
    switch (value) {

        case IPhoneTimeState::Idle:
            return "Ready";

        case IPhoneTimeState::Advertising:
            return "iPhone: Connect";

        case IPhoneTimeState::Connected:
            return "iPhone Connected";

        case IPhoneTimeState::Pairing:
            return "iPhone: Pairing...";

        case IPhoneTimeState::WaitingCts:
            return "iPhone: Waiting CTS";

        case IPhoneTimeState::ReadingTime:
            return "iPhone: Reading time";

        case IPhoneTimeState::Success:
            return "iPhone time received";

        case IPhoneTimeState::Timeout:
            return "iPhone timeout";

        case IPhoneTimeState::SecurityError:
            return "iPhone pairing ERROR";

        case IPhoneTimeState::ReadError:
            return "iPhone time ERROR";

        case IPhoneTimeState::Disconnected:
            return "iPhone disconnected";

        case IPhoneTimeState::InitError:
            return "iPhone BLE ERROR";

        default:
            return "iPhone ERROR";
    }
}


bool iphoneTimeConsumeDateTime(
    std::tm &timeInfo)
{
    if (!timeReady) {
        return false;
    }

    timeReady =
        false;

    timeInfo =
        latestTime;

    return true;
}
