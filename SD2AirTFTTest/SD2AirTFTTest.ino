/*
 * SD2AirTFTTest - 用原厂同款 TFT_eSPI 驱动, 背光修正为低电平点亮
 * 依次: 红 5s -> 绿 5s -> 蓝 5s -> 白底黑字 5s, 然后循环
 */
#include <Arduino.h>
#include <TFT_eSPI.h>
#include <SPI.h>

#define BL_PIN 5

TFT_eSPI tft = TFT_eSPI();

void setup()
{
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.println("[TFT] boot");
  Serial.flush();

  pinMode(BL_PIN, OUTPUT);
  digitalWrite(BL_PIN, LOW);        // active LOW: backlight ON
  Serial.println("[TFT] backlight ON (GPIO5 LOW)");
  Serial.flush();

  tft.init();
  Serial.println("[TFT] tft.init() done");
  tft.setRotation(0);
  tft.invertDisplay(1);
  Serial.flush();
}

void loop()
{
  Serial.println("[TFT] RED");
  Serial.flush();
  tft.fillScreen(0xF800);
  delay(5000);

  Serial.println("[TFT] GREEN");
  Serial.flush();
  tft.fillScreen(0x07E0);
  delay(5000);

  Serial.println("[TFT] BLUE");
  Serial.flush();
  tft.fillScreen(0x001F);
  delay(5000);

  Serial.println("[TFT] WHITE + text");
  Serial.flush();
  tft.fillScreen(0xFFFF);
  tft.setTextColor(0x0000, 0xFFFF);
  tft.drawString("SD2Air TFT OK", 20, 90, 4);
  tft.drawString("TFT_eSPI 2.3.58", 20, 140, 2);
  delay(5000);
}
