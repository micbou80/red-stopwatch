#pragma once

#include <Arduino.h>

namespace wifiPicker {
void open(bool savedNetwork);
void close();
bool active();
bool acceptsTouch();
bool joining();
void redraw();
bool update(bool next, bool select, bool back);
void tap(int x, int y, bool canJoin);
const String& selected();
}
