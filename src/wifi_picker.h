#pragma once

#include <Arduino.h>

namespace wifiPicker {
void open(bool savedNetwork);
void close();
bool active();
bool acceptsTouch();
bool joining();
void redraw();
bool update(bool next, bool select, bool back, bool canJoin);
void tap(int startX, int startY, int endX, int endY, bool canJoin);
const String& selected();
}
