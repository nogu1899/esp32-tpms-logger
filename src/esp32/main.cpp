#include <Arduino.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include "TCA9554.h"

#define GFX_BL 6

#define SPI_MISO 2
#define SPI_MOSI 1
#define SPI_SCLK 5

#define LCD_CS  -1
#define LCD_DC   3
#define LCD_RST -1

#define LCD_HOR_RES 320
#define LCD_VER_RES 480

#define I2C_SDA 8
#define I2C_SCL 7

TCA9554 TCA(0x20);

Arduino_DataBus *bus =
    new Arduino_ESP32SPI(
        LCD_DC,
        LCD_CS,
        SPI_SCLK,
        SPI_MOSI,
        SPI_MISO
    );

Arduino_GFX *gfx =
    new Arduino_ST7796(
        bus,
        LCD_RST,
        0,
        true,
        LCD_HOR_RES,
        LCD_VER_RES
    );

void lcd_reset()
{
    TCA.write1(1, 1);
    delay(10);

    TCA.write1(1, 0);
    delay(10);

    TCA.write1(1, 1);
    delay(200);
}

void setup()
{
    Serial.begin(115200);
    delay(1000);

    Serial.println("LCD TEST START");

    Wire.begin(I2C_SDA, I2C_SCL);

    if (!TCA.begin()) {
        Serial.println("TCA9554 ERROR");
    } else {
        Serial.println("TCA9554 OK");
    }

    TCA.pinMode1(1, OUTPUT);

    lcd_reset();

    Serial.println("LCD reset done");

    if (!gfx->begin()) {
        Serial.println("gfx begin FAILED");
        while (1) {
            delay(1000);
        }
    }

    Serial.println("gfx begin OK");

    // バックライトON
    pinMode(GFX_BL, OUTPUT);
    digitalWrite(GFX_BL, HIGH);

    Serial.println("Backlight ON");

    // 赤
    Serial.println("RED");
    gfx->fillScreen(gfx->color565(255, 0, 0));
    delay(2000);

    // 緑
    Serial.println("GREEN");
    gfx->fillScreen(gfx->color565(0, 255, 0));
    delay(2000);

    // 青
    Serial.println("BLUE");
    gfx->fillScreen(gfx->color565(0, 0, 255));
    delay(2000);

    // 白
    Serial.println("WHITE");
    gfx->fillScreen(gfx->color565(255, 255, 255));
    delay(2000);

    // 黒
    Serial.println("BLACK");
    gfx->fillScreen(gfx->color565(0, 0, 0));

    // テキスト
    gfx->setCursor(30, 50);
    gfx->setTextSize(3);
    gfx->setTextColor(gfx->color565(255, 255, 255));
    gfx->println("ESP32 LCD OK");

    Serial.println("LCD TEST DONE");
}

void loop()
{
}