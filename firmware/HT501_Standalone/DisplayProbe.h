#pragma once
#include <Arduino.h>
#include <SPI.h>

// Diagnostic profile only. No display initialization, backlight drive, or
// controller-specific register writes. GPIO19 is the panel SDA-O/SDO input.
inline void probeMainDisplay() {
  constexpr uint8_t cs = 3, dc = 0, reset = 18;
  pinMode(cs, OUTPUT); digitalWrite(cs, HIGH);
  pinMode(dc, OUTPUT); digitalWrite(dc, HIGH);
  pinMode(reset, OUTPUT); digitalWrite(reset, HIGH);
  SPI.begin(4, 19, 5, cs);
  digitalWrite(reset, LOW); delay(20);
  digitalWrite(reset, HIGH); delay(150);
  Serial0.println("TFTPROBE begin SCK4 MOSI5 MISO19 CS3 DC0 RST18 BL=disconnected; no_panel_init=1");
  for (uint8_t command : {uint8_t(0xD3), uint8_t(0x04)}) {
    uint8_t reply[4]{};
    SPI.beginTransaction(SPISettings(100000, MSBFIRST, SPI_MODE0));
    digitalWrite(cs, LOW);
    digitalWrite(dc, LOW);
    SPI.transfer(command);
    digitalWrite(dc, HIGH);
    for (auto &byte : reply) byte = SPI.transfer(0);
    digitalWrite(cs, HIGH);
    SPI.endTransaction();
    Serial0.printf("TFTPROBE cmd=%02X raw=%02X %02X %02X %02X\r\n",
                   command, reply[0], reply[1], reply[2], reply[3]);
    if (command == 0xD3 && reply[1] == 0x00 && reply[2] == 0x77 && reply[3] == 0x96)
      Serial0.println("TFTPROBE RDID4_matches_ST7796_family=1");
  }
  Serial0.println("TFTPROBE end; zeros_or_FF_do_not_identify_controller; backlight_and_image_off=1");
}
