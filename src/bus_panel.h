// The panel, taking its turn on the bus. The radio and the card sit on the same wires and
// take inw_spi's transaction for each thing they say. The panel didn't, except in the task
// that sends the pictures: an animation, or its own sleep command, went out in the middle of
// whatever another task had going. On the T-Deck a long write to the card broke off that way every time
// (2026-12-22), and a radio listening in on the panel's pixels can take them for orders.
// Here, at the one place all of it passes through, so nobody has to think of it.
// Taken once by the outermost startWrite(): nothing between startWrite() and endWrite() may
// use the radio or the card, and nobody holding inw_spi may draw.
#pragma once
#include <SPI.h>
#include <LovyanGFX.hpp>

extern SPIClass inw_spi;

class BusPanel : public lgfx::Panel_ST7796 {
public:
  void beginTransaction() override {
    inw_spi.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    lgfx::Panel_ST7796::beginTransaction();
  }
  void endTransaction() override {
    lgfx::Panel_ST7796::endTransaction();
    inw_spi.endTransaction();
  }
};
