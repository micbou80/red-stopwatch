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
enum class Page { closed, preparing, results, password, joining, joined };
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
bool uppercase = false;
bool symbols = false;
const char* entryMessage = "B: Back";
unsigned long joinStartedAt = 0;

constexpr const char* keyRows[][4] = {
    {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"},
    {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"},
    {"!\"#$%&'()*", "+,-./:;<=>", "?@[\\]^_`{|", "}~"}
};
constexpr int keyHeight = 40;
constexpr int controlY = 350;
constexpr int controlPitch = 64;
constexpr int fieldY = 108;
constexpr int fieldHeight = 42;
constexpr int fieldWidth = 326;
constexpr int revealY = fieldY + fieldHeight + 1;
constexpr int revealHeight = 21;

struct Key {
    int x;
    int y;
    int width;
    bool contains(int px, int py) const {
        return px >= x && px < x + width && py >= y && py < y + keyHeight;
    }
};

const char* rowKeys(int row) { return keyRows[symbols ? 2 : uppercase ? 1 : 0][row]; }

Key letterKey(int row, int column, int columns) {
    constexpr int pitch = 40;
    return {M5.Display.width() / 2 - columns * pitch / 2 + column * pitch, 174 + row * 43, pitch - 3};
}

Key controlKey(int column) {
    return {M5.Display.width() / 2 - 5 * controlPitch / 2 + column * controlPitch,
            controlY, controlPitch - 3};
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
    const auto background = display.color565(22, 65, 81);
    char mask[maxPassword + 1];
    memset(mask, '*', passwordLength);
    mask[passwordLength] = '\0';
    const char* text = passwordLength ? (showPassword ? password : mask) : "Password (blank for open Wi-Fi)";
    display.startWrite();
    display.setFont(uiFont::label());
    display.setTextSize(1);
    display.fillRoundRect(center - fieldWidth / 2, fieldY, fieldWidth, fieldHeight, 8, background);
    display.setTextDatum(middle_center);
    display.setTextColor(TFT_WHITE, background);
    while (*text && display.textWidth(text) > fieldWidth - 16) ++text;
    display.drawString(text, center, fieldY + fieldHeight / 2);
    display.fillRect(center - 75, revealY, 150, revealHeight, TFT_BLACK);
    display.setTextDatum(top_center);
    display.setTextColor(TFT_CYAN, TFT_BLACK);
    if (passwordLength) display.drawString(showPassword ? "Tap to hide" : "Tap to show", center, revealY + 2);
    display.fillRect(center - 150, 398, 300, 24, TFT_BLACK);
    display.drawString(entryMessage, center, 400);
    display.endWrite();
}

void drawKey(const Key& key, const char* label, uint16_t background) {
    auto& display = M5.Display;
    display.fillRoundRect(key.x, key.y, key.width, keyHeight, 5, background);
    display.setTextColor(TFT_WHITE, background);
    display.drawString(label, key.x + key.width / 2, key.y + keyHeight / 2);
}

void drawKeyboard() {
    auto& display = M5.Display;
    display.startWrite();
    display.setTextDatum(middle_center);
    display.setFont(uiFont::title());
    for (int row = 0; row < 4; ++row) {
        const char* keys = rowKeys(row);
        const int columns = strlen(keys);
        for (int column = 0; column < columns; ++column) {
            const char label[] = {keys[column], '\0'};
            drawKey(letterKey(row, column, columns), label, TFT_DARKGREY);
        }
    }
    display.setFont(uiFont::label());
    const char* labels[] = {uppercase ? "abc" : "ABC", symbols ? (uppercase ? "ABC" : "abc") : "Sym",
                            "Space", "Del", "Join"};
    for (int i = 0; i < 5; ++i) {
        drawKey(controlKey(i), labels[i], i == 4 ? TFT_DARKCYAN : TFT_DARKGREY);
    }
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
    if (page == Page::password || page == Page::joining || page == Page::joined) {
        display.setFont(uiFont::title());
        display.setTextColor(TFT_WHITE, TFT_BLACK);
        if (page == Page::password) {
            display.drawString(displayName(chosen, 320), center, 74);
            drawPassword();
            drawKeyboard();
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
    entryMessage = message;
    page = Page::password;
    draw();
}

void startJoin() {
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    if (!WiFi.mode(WIFI_OFF) || !WiFi.mode(WIFI_STA) ||
        WiFi.begin(chosen.c_str(), password) == WL_CONNECT_FAILED) {
        failJoin("Could not start Wi-Fi", "START");
        return;
    }
    joinStartedAt = millis();
    page = Page::joining;
    draw();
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
bool acceptsTouch() { return page == Page::password; }
bool joining() { return page == Page::joining; }
void redraw() { draw(); }

bool update(bool next, bool select, bool back) {
    if (back) {
        if (acceptsTouch() || joining()) {
            if (joining()) restoreAfterJoin();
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
    } else if (page == Page::results && count && (next || select)) {
        if (select) {
            chosen = networks[cursor].ssid;
            uppercase = symbols = false;
            entryMessage = "B: Back";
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

void tap(int x, int y, bool canJoin) {
    if (!acceptsTouch()) return;
    const int center = M5.Display.width() / 2;
    const bool fieldTapped = x >= center - fieldWidth / 2 && x < center + fieldWidth / 2 &&
                             y >= fieldY && y < fieldY + fieldHeight;
    const bool revealTapped = x >= center - 75 && x < center + 75 &&
                              y >= revealY && y < revealY + revealHeight;
    if (fieldTapped || revealTapped) {
        if (passwordLength) {
            showPassword = !showPassword;
            drawPassword();
        }
        return;
    }

    char typed = '\0';
    if (controlKey(0).contains(x, y)) {
        uppercase = !uppercase;
        symbols = false;
        draw();
        return;
    } else if (controlKey(1).contains(x, y)) {
        symbols = !symbols;
        draw();
        return;
    } else if (controlKey(2).contains(x, y)) {
        typed = ' ';
    } else if (controlKey(3).contains(x, y)) {
        if (passwordLength) password[--passwordLength] = '\0';
    } else if (controlKey(4).contains(x, y)) {
        if (!canJoin) entryMessage = "Device busy. Try again.";
        else if (passwordLength && passwordLength < 8) entryMessage = "Use 8-63 characters for a password.";
        else {
            startJoin();
            return;
        }
        drawPassword();
        return;
    } else {
        for (int row = 0; row < 4 && !typed; ++row) {
            const char* keys = rowKeys(row);
            const int columns = strlen(keys);
            for (int column = 0; column < columns; ++column) {
                if (letterKey(row, column, columns).contains(x, y)) {
                    typed = keys[column];
                    break;
                }
            }
        }
        if (!typed) return;
    }
    entryMessage = "B: Back";
    if (typed) {
        if (passwordLength < maxPassword) {
            password[passwordLength++] = typed;
            password[passwordLength] = '\0';
        } else entryMessage = "Password is limited to 63 characters.";
    }
    if (!passwordLength) showPassword = false;
    drawPassword();
}

const String& selected() { return chosen; }
}
