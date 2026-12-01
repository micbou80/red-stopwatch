#include "wifi_picker.h"
#include "orbit_live.h"
#include "ui_font.h"

#include <M5Unified.h>
#include <WiFi.h>
#include <esp_wifi.h>

namespace wifiPicker {
namespace {
constexpr int limit = 5;
struct Network {
    String ssid;
    int32_t signal;
};
Network networks[limit];
String chosen;
enum class Page { closed, preparing, results, password, review, joining, joined };
Page page = Page::closed;
bool reconnect = false;
bool configured = false;
bool scanFailed = false;
unsigned long scanAt = 0;
int count = 0;
int cursor = 0;

constexpr unsigned long joinTimeoutMs = 20000;
constexpr size_t maxPassword = 63;
char password[maxPassword + 1]{};
size_t passwordLength = 0;
bool showPassword = false;
enum Layout { lowerLayout, upperLayout, numbersLayout, symbolsLayout, layoutCount };
Layout layout = lowerLayout;
const char* group = nullptr;
const char* entryMessage = "";
const char* joinMessage = "";
unsigned long joinStartedAt = 0;

constexpr int groupCount = 9;
constexpr const char* groups[layoutCount][groupCount] = {
    {"abc", "def", "ghi", "jkl", "mno", "pqrs", "tuv", "wxyz", " "},
    {"ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ", " "},
    {"1", "2", "3", "4", "5", "6", "7", "8", "9"},
    {"!\"#$", "%&'(", ")*+,", "-./:", ";<=>", "?@[\\", "]^_`", "{|}~", " "}
};
constexpr const char* layoutNames[layoutCount] = {"abc", "ABC", "123", "Symbols"};

struct Key {
    int x;
    int y;
    int width;
    int height;
    bool contains(int px, int py) const {
        return px >= x && px < x + width && py >= y && py < y + height;
    }
    bool tapped(int startX, int startY, int endX, int endY) const {
        return contains(startX, startY) && contains(endX, endY);
    }
};

Key gridKey(int index) {
    return {M5.Display.width() / 2 - 148 + index % 3 * 100, 190 + index / 3 * 56, 96, 52};
}

Key layoutKey(int index) {
    return {M5.Display.width() / 2 - 166 + index * 84, 134, 80, 48};
}

Key passwordField() {
    return {M5.Display.width() / 2 - 151, 86, 302, 44};
}

Key joinKey() {
    return {M5.Display.width() / 2 - 144, 247, 288, 80};
}

void clearPassword() {
    memset(password, 0, sizeof(password));
    passwordLength = 0;
    showPassword = false;
}

String displayName(const String& ssid, int width) {
    String label;
    for (char byte : ssid) {
        const auto ch = static_cast<unsigned char>(byte);
        label += ch >= 32 && ch < 127 ? byte : '?';
    }
    auto& display = M5.Display;
    if (display.textWidth(label) <= width) return label;
    while (label.length() && display.textWidth(label + "...") > width) {
        label.remove(label.length() - 1);
    }
    return label + "...";
}

void drawPassword() {
    auto& display = M5.Display;
    const int center = display.width() / 2;
    const auto field = passwordField();
    const auto background = display.color565(22, 65, 81);
    char mask[maxPassword + 1];
    memset(mask, '*', passwordLength);
    mask[passwordLength] = '\0';
    const char* text = passwordLength ? (showPassword ? password : mask) :
                                       (group ? "Choose a character" : "Enter Wi-Fi password");
    display.startWrite();
    display.setFont(uiFont::label());
    display.setTextSize(1);
    display.fillRoundRect(field.x, field.y, field.width, field.height, 8, background);
    display.setTextDatum(middle_center);
    display.setTextColor(TFT_WHITE, background);
    while (*text && display.textWidth(text) > field.width - 16) ++text;
    display.drawString(text, center, field.y + (passwordLength ? 14 : field.height / 2));
    if (passwordLength) display.drawString(showPassword ? "Tap to hide" : "Tap to show", center, field.y + 32);
    display.setTextDatum(top_center);
    display.setTextColor(TFT_CYAN, TFT_BLACK);
    if (*entryMessage) display.drawString(entryMessage, center, 411);
    else display.drawString(group ? "Tap a character    B: Groups" : "A+B: Review    B: Back", center, 411);
    display.endWrite();
}

void drawKey(const Key& key, const char* label, uint16_t background) {
    auto& display = M5.Display;
    display.setTextDatum(middle_center);
    display.fillRoundRect(key.x, key.y, key.width, key.height, 8, background);
    display.setTextColor(TFT_WHITE, background);
    display.drawString(label, key.x + key.width / 2, key.y + key.height / 2);
}

void drawKeyboard() {
    auto& display = M5.Display;
    display.startWrite();
    display.setFont(uiFont::label());
    for (int i = 0; i < layoutCount; ++i) {
        drawKey(layoutKey(i), layoutNames[i], layout == i ? TFT_DARKCYAN : TFT_DARKGREY);
    }
    if (group) {
        display.setFont(uiFont::body("A"));
        for (size_t i = 0; group[i]; ++i) {
            const char label[] = {group[i], '\0'};
            drawKey(gridKey(i), label, TFT_DARKGREY);
        }
    } else {
        display.setFont(layout == symbolsLayout ? uiFont::label() : uiFont::title());
        for (int i = 0; i < groupCount; ++i) {
            const char* label = groups[layout][i];
            drawKey(gridKey(i), *label == ' ' ? "Space" : label, TFT_DARKGREY);
        }
    }
    display.setFont(uiFont::title());
    if (group) drawKey(gridKey(9), "Groups", TFT_DARKGREY);
    else if (layout == numbersLayout) drawKey(gridKey(9), "0", TFT_DARKGREY);
    drawKey(gridKey(10), "Del", TFT_DARKGREY);
    drawKey(gridKey(11), "Review", TFT_DARKCYAN);
    display.endWrite();
}

void draw() {
    auto& display = M5.Display;
    const int center = display.width() / 2;
    display.fillScreen(TFT_BLACK);
    display.setTextDatum(top_center);
    display.setTextSize(1);
    display.setFont(uiFont::label());
    display.setTextColor(TFT_CYAN, TFT_BLACK);

    if (page == Page::preparing) {
        display.drawString("Scanning for Wi-Fi...", center, 217);
        display.drawString("B: Back", center, 348);
        return;
    }
    if (page == Page::password || page == Page::review || page == Page::joining || page == Page::joined) {
        display.setFont(uiFont::title());
        display.setTextColor(TFT_WHITE, TFT_BLACK);
        if (page == Page::password) {
            display.drawString(displayName(chosen, 268), center, 55);
            drawPassword();
            drawKeyboard();
            return;
        }
        if (page == Page::review) {
            display.drawString(displayName(chosen, 336), center, 128);
            display.setFont(uiFont::label());
            if (*joinMessage) {
                display.setTextColor(TFT_ORANGE, TFT_BLACK);
                display.drawString(joinMessage, center, 178);
            }
            display.setTextColor(TFT_WHITE, TFT_BLACK);
            const String summary = passwordLength ? String(passwordLength) + " password characters" :
                                                    "No password (open network)";
            display.drawString(summary, center, 210);
            if (!passwordLength || passwordLength >= 8) {
                display.setFont(uiFont::body("Join Wi-Fi"));
                drawKey(joinKey(), "Join Wi-Fi", TFT_DARKCYAN);
            }
            display.setFont(uiFont::label());
            display.setTextDatum(top_center);
            display.setTextColor(TFT_CYAN, TFT_BLACK);
            display.drawString(passwordLength && passwordLength < 8 ? "B: Edit password" :
                               "A+B: Join    B: Edit password", center, 352);
            return;
        }
        display.drawString(page == Page::joining ? "Joining Wi-Fi..." : "Wi-Fi saved", center, 191);
        display.setFont(uiFont::label());
        display.drawString(displayName(chosen, 336), center, 230);
        if (page == Page::joined && !orbitLive::hasKey()) {
            display.drawString("Use USB setup to add the OpenAI key", center, 260);
        }
        display.setTextColor(TFT_CYAN, TFT_BLACK);
        display.drawString(page == Page::joining ? "B: Cancel" : "B: Back", center, 348);
        return;
    }
    if (!count) {
        display.drawString(scanFailed ? "Wi-Fi scan failed" : "No visible Wi-Fi networks", center, 217);
        display.drawString("A+B: Scan again     B: Back", center, 348);
        return;
    }
    for (int row = 0; row < count; ++row) {
        const int y = 106 + row * 40;
        const uint16_t background = row == cursor ? display.color565(22, 65, 81) : TFT_BLACK;
        display.fillRoundRect(center - 175, y, 350, 34, 8, background);
        display.setTextColor(TFT_WHITE, background);
        display.setTextDatum(middle_left);
        display.drawString(displayName(networks[row].ssid, 245), center - 159, y + 17);
        display.setTextDatum(middle_right);
        display.drawString(String(networks[row].signal) + " dBm", center + 159, y + 17);
    }
    display.setTextDatum(top_center);
    display.setTextColor(TFT_CYAN, TFT_BLACK);
    display.drawString("2.4 GHz  /  strongest first", center, 319);
    display.drawString("A: Next     B: Back     A+B: Select", center, 348);
}

void insert(const String& ssid, int32_t signal) {
    if (ssid.isEmpty()) return;
    for (int i = 0; i < count; ++i) {
        if (networks[i].ssid != ssid) continue;
        if (networks[i].signal >= signal) return;
        for (int j = i; j + 1 < count; ++j) networks[j] = networks[j + 1];
        --count;
        break;
    }
    int position = 0;
    while (position < count && networks[position].signal >= signal) ++position;
    if (position == limit) return;
    if (count < limit) ++count;
    for (int i = count - 1; i > position; --i) networks[i] = networks[i - 1];
    networks[position] = {ssid, signal};
}

void resumeConnection() {
    if (!reconnect) return;
    orbitLive::begin();
    reconnect = false;
}

void restoreAfterJoin() {
    if (!WiFi.mode(WIFI_OFF)) Serial.println("ORBIT WIFI RADIO STOP ERROR");
    WiFi.setAutoReconnect(true);
    orbitLive::begin();
}

void failJoin(const char* message, const char* reason) {
    Serial.printf("ORBIT WIFI JOIN ERROR %s\n", reason);
    restoreAfterJoin();
    showPassword = false;
    joinMessage = message;
    page = Page::review;
    draw();
}

void review() {
    showPassword = false;
    group = nullptr;
    joinMessage = passwordLength && passwordLength < 8 ? "Use at least 8 characters" : "";
    page = Page::review;
    draw();
}

void startJoin(bool canJoin) {
    if (passwordLength && passwordLength < 8) return;
    if (!canJoin) {
        joinMessage = "Device busy. Try again.";
        draw();
        return;
    }
    page = Page::joining;
    draw();
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    if (!WiFi.mode(WIFI_OFF) || !WiFi.mode(WIFI_STA) ||
        WiFi.begin(chosen.c_str(), password) == WL_CONNECT_FAILED) {
        failJoin("Could not start Wi-Fi", "START");
        return;
    }
    joinStartedAt = millis();
}

void updateJoin() {
    const auto status = WiFi.status();
    if (status == WL_CONNECTED && WiFi.SSID() == chosen) {
        if (!orbitLive::saveWifi(chosen.c_str(), password)) {
            failJoin("Could not save Wi-Fi", "SAVE");
            return;
        }
        clearPassword();
        WiFi.setAutoReconnect(true);
        configured = true;
        page = Page::joined;
        Serial.println("ORBIT WIFI SAVED");
        draw();
    } else if (status == WL_CONNECT_FAILED || millis() - joinStartedAt >= joinTimeoutMs) {
        failJoin("Could not join Wi-Fi. Check password.",
                 status == WL_CONNECT_FAILED ? "CONNECT" : "TIMEOUT");
    }
}

void finishScan(esp_err_t result) {
    scanFailed = result != ESP_OK;
    if (scanFailed) Serial.printf("ORBIT WIFI DRIVER %s\n", esp_err_to_name(result));
    resumeConnection();
    page = Page::results;
    Serial.printf("ORBIT WIFI SCAN %d\n", scanFailed ? -1 : count);
    draw();
}

esp_err_t scanRadio(wifi_scan_type_t type) {
    wifi_scan_config_t options{};
    options.scan_type = type;
    if (type == WIFI_SCAN_TYPE_PASSIVE) options.scan_time.passive = 220;
    else options.scan_time.active.max = 180;
    esp_err_t result = esp_wifi_scan_start(&options, true);
    uint16_t found = 0;
    if (result == ESP_OK) result = esp_wifi_scan_get_ap_num(&found);
    Serial.printf("ORBIT WIFI RADIO %s APs %u status %s\n",
                  type == WIFI_SCAN_TYPE_PASSIVE ? "passive" : "active",
                  found, esp_err_to_name(result));
    if (result == ESP_OK && found) {
        auto* records = static_cast<wifi_ap_record_t*>(
            heap_caps_calloc(found, sizeof(wifi_ap_record_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (records) {
            result = esp_wifi_scan_get_ap_records(&found, records);
            if (result == ESP_OK) {
                size_t named = 0;
                for (uint16_t i = 0; i < found; ++i) {
                    if (records[i].ssid[0]) {
                        ++named;
                        insert(reinterpret_cast<const char*>(records[i].ssid), records[i].rssi);
                    }
                }
                Serial.printf("ORBIT WIFI RECORDS %u named %u\n", found, static_cast<unsigned>(named));
            }
            free(records);
        } else {
            esp_wifi_clear_ap_list();
            result = ESP_ERR_NO_MEM;
        }
    }
    return result;
}

void scan() {
    const int found = WiFi.scanNetworks();
    Serial.printf("ORBIT WIFI ARDUINO %d\n", found);
    for (int i = 0; i < found && i < 256; ++i) insert(WiFi.SSID(i), WiFi.RSSI(i));
    WiFi.scanDelete();
    esp_err_t result = ESP_OK;
    if (!count) result = scanRadio(WIFI_SCAN_TYPE_ACTIVE);
    if (result == ESP_OK && !count) result = scanRadio(WIFI_SCAN_TYPE_PASSIVE);
    finishScan(result);
}
}

void open(bool savedNetwork) {
    if (page == Page::preparing || joining()) return;
    chosen = "";
    clearPassword();
    configured = savedNetwork;
    WiFi.persistent(false);
    reconnect = savedNetwork && WiFi.status() != WL_CONNECTED;
    if (reconnect) {
        WiFi.setAutoReconnect(false);
        // A pending join takes precedence over a scan on the ESP32. Reset
        // the station before scanning, then reload the saved network.
        WiFi.mode(WIFI_OFF);
    }
    const bool stationStarted = WiFi.mode(WIFI_STA);
    scanAt = millis() + 250;
    count = 0;
    cursor = 0;
    page = Page::preparing;
    if (stationStarted) draw();
    else finishScan(ESP_ERR_WIFI_NOT_STARTED);
}

void close() {
    if (joining()) restoreAfterJoin();
    resumeConnection();
    clearPassword();
    chosen = "";
    page = Page::closed;
}

bool active() { return page != Page::closed; }
bool acceptsTouch() { return page == Page::password || page == Page::review; }
bool joining() { return page == Page::joining; }
void redraw() { draw(); }

bool update(bool next, bool select, bool back, bool canJoin) {
    if (back) {
        if (joining()) {
            restoreAfterJoin();
            joinMessage = "Join canceled";
            page = Page::review;
            draw();
            return true;
        }
        if (page == Page::review || (page == Page::password && group)) {
            group = nullptr;
            entryMessage = "";
            page = Page::password;
            draw();
            return true;
        }
        if (page == Page::password) {
            clearPassword();
            chosen = "";
            page = Page::results;
            draw();
            return true;
        }
        close();
        return false;
    }
    if (page == Page::preparing && static_cast<long>(millis() - scanAt) >= 0) {
        scan();
    } else if (joining()) {
        updateJoin();
    } else if (page == Page::password && select) {
        review();
    } else if (page == Page::review && select) {
        startJoin(canJoin);
    } else if (page == Page::results && count && (next || select)) {
        if (select) {
            chosen = networks[cursor].ssid;
            layout = lowerLayout;
            group = nullptr;
            entryMessage = "";
            page = Page::password;
        } else {
            cursor = (cursor + 1) % count;
        }
        draw();
    } else if (page == Page::results && !count && select) {
        close();
        open(configured);
    }
    return true;
}

void tap(int startX, int startY, int endX, int endY, bool canJoin) {
    const auto hit = [&](const Key& key) { return key.tapped(startX, startY, endX, endY); };
    if (page == Page::review) {
        if (hit(joinKey())) startJoin(canJoin);
        return;
    }
    if (page != Page::password) return;
    if (hit(passwordField())) {
        if (passwordLength) {
            showPassword = !showPassword;
            draw();
        }
        return;
    }

    for (int i = 0; i < layoutCount; ++i) {
        if (hit(layoutKey(i))) {
            layout = static_cast<Layout>(i);
            group = nullptr;
            entryMessage = "";
            draw();
            return;
        }
    }
    char typed = '\0';
    entryMessage = "";
    if (hit(gridKey(9))) {
        if (group) group = nullptr;
        else if (layout == numbersLayout) typed = '0';
        else return;
    } else if (hit(gridKey(10))) {
        if (passwordLength) password[--passwordLength] = '\0';
    } else if (hit(gridKey(11))) {
        review();
        return;
    } else {
        const int count = group ? strlen(group) : groupCount;
        int i = 0;
        while (i < count && !hit(gridKey(i))) ++i;
        if (i == count) return;
        if (group) {
            typed = group[i];
            group = nullptr;
        } else if (!groups[layout][i][1]) {
            typed = groups[layout][i][0];
        } else {
            group = groups[layout][i];
        }
    }
    if (typed) {
        if (passwordLength < maxPassword) {
            password[passwordLength++] = typed;
            password[passwordLength] = '\0';
        } else entryMessage = "63-character limit";
    }
    if (!passwordLength) showPassword = false;
    draw();
}

const String& selected() { return chosen; }
}
