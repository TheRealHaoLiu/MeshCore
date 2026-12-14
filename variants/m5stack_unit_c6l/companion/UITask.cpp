#include "UITask.h"
#include <target.h>

#ifdef ENABLE_WIFI_INTERFACE
  #include <WiFi.h>
#endif

#ifdef UI_LINK_LINES
  #include <helpers/ui/emoji/UnifontEmoji.h>
  #include <helpers/esp32/SerialBLEInterface.h>
  extern SerialBLEInterface bluetooth_interface;   // defined in examples/companion_radio/main.cpp
#endif

#define DISPLAY_AUTO_OFF_MILLIS  30000  // 30 seconds
#define BOOT_SCREEN_MILLIS       4000   // 4 seconds
#define SCROLL_SPEED_MS          50     // ms per pixel
#define SCROLL_PAUSE_MS          2000   // pause at start/end
#define REFRESH_MS               200
#define REFRESH_SCROLL_MS        SCROLL_SPEED_MS   // while a line scrolls, redraw every step

#ifdef DISPLAY_CLASS
  UITask ui_task(&board);
#endif

void UITask::begin(DisplayDriver* display, SensorManager* sensors, NodePrefs* node_prefs, MultiSerialInterface* serial,
                   BaseChatMesh* mesh, uint32_t ble_pin, const char* ver, const char* build_date) {
  _display = display;
  _node_prefs = node_prefs;
  _interfaceManager = serial;
  _ble_pin = ble_pin;
  _msgcount = 0;
  _next_refresh = 0;
  _started_at = millis();
  _auto_off = millis() + DISPLAY_AUTO_OFF_MILLIS;
  _scroller.reset();
#ifdef ENABLE_WIFI_INTERFACE
  _status_scroller.reset();
  updateWifiStatus();
#endif

  // strip off dash and commit hash, e.g: v1.2.3-abcdef -> v1.2.3
  strncpy(_version, ver, sizeof(_version) - 1);
  _version[sizeof(_version) - 1] = '\0';
  char* dash = strchr(_version, '-');
  if (dash) *dash = '\0';

  if (_display != NULL) {
    _display->turnOn();
  }
}

void UITask::wakeDisplay() {
  if (_display != NULL && !_display->isOn()) {
    _display->turnOn();
    _auto_off = millis() + DISPLAY_AUTO_OFF_MILLIS;
  }
}

void UITask::onMessageRecv(mesh::Packet *pkt, const ContactInfo &from, uint8_t txt_type, uint32_t sender_timestamp, const char* text) {
  // only wake for text messages, not cli data
  if (!(txt_type == TXT_TYPE_PLAIN || txt_type == TXT_TYPE_SIGNED_PLAIN)) return;
  wakeDisplay();
}

void UITask::onChannelMessageRecv(mesh::Packet *pkt, ChannelDetails& channel_details, const char* text) {
  wakeDisplay();
}

#ifdef ENABLE_WIFI_INTERFACE
// No network set (or WiFi turned off): "USB Ready". Network set but not joined: "WiFi...".
// Joined: "WiFi <ip>".
void UITask::updateWifiStatus() {
  if (!_node_prefs->wifi_enabled || _node_prefs->getWifiSSID()[0] == 0) {
#ifdef UI_LINK_LINES
    strcpy(_status_text, "WiFi off");
#else
    strcpy(_status_text, "USB Ready");
#endif
  } else if (WiFi.status() == WL_CONNECTED) {
    IPAddress ip = WiFi.localIP();
    snprintf(_status_text, sizeof(_status_text), "WiFi %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
  } else {
    strcpy(_status_text, "WiFi...");
  }
}
#endif

#ifdef UI_LINK_LINES
// USB: "on" while a computer has enumerated the port (a charger alone reads "off").
// BLE: "on" while a phone is connected, else the pairing PIN.
void UITask::updateLinkStatus() {
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  strcpy(_usb_text, HWCDC::isPlugged() ? "USB on" : "USB off");
#else
  strcpy(_usb_text, "USB");
#endif
  if (bluetooth_interface.isConnected()) {
    strcpy(_ble_text, "BLE on");
  } else if (_ble_pin != 0) {
    snprintf(_ble_text, sizeof(_ble_text), "BLE PIN %06d", (int)_ble_pin);
  } else {
    strcpy(_ble_text, "BLE ready");
  }
}

// One marquee drives every line, sized to the widest: all long lines start, move and jump back
// together; a shorter one stops at its own end and waits. Lines that fit stay left-aligned.
int UITask::scrollX(int textW) {
  int over = textW - _display->width();
  if (over <= 0) return 0;
  return -(_scroller.offset < over ? _scroller.offset : over);
}
#endif

void UITask::renderScreen() {
  if (_display == NULL) return;

  int w = _display->width();
  char tmp[32];

  _display->setColor(UIColor::primary_txt);
  _display->setTextSize(1);

  if (millis() < _started_at + BOOT_SCREEN_MILLIS) {
    // Boot screen
    _display->drawTextCentered(w / 2, 3, "MeshCore");
    _display->drawTextCentered(w / 2, 20, _version);
    _display->drawTextCentered(w / 2, 34, "Companion");
    return;
  }

#ifdef UI_LINK_LINES
  // 8 px rows for the links, a 16 px row for the name so its emoji draw full size
  _display->setCursor(scrollX(_display->getTextWidth(_usb_text)), 0);
  _display->print(_usb_text);
  _display->setCursor(scrollX(_display->getTextWidth(_ble_text)), 8);
  _display->print(_ble_text);
  _display->setCursor(scrollX(_display->getTextWidth(_status_text)), 16);
  _display->print(_status_text);
  const char* name = _node_prefs->node_name;
  drawEmojiText(_display, scrollX(drawEmojiText(_display, 0, 24, name, false)), 24, name);
  // Last line: frequency on the left, unread count on the right
  sprintf(tmp, "%.3f", _node_prefs->freq);
  _display->setCursor(0, 40);
  _display->print(tmp);
  if (_msgcount > 0) {
    if (_msgcount > 99) strcpy(tmp, "99+");
    else sprintf(tmp, "%d", _msgcount);
    _display->setCursor(w - _display->getTextWidth(tmp), 40);
    _display->print(tmp);
  }
  return;
#endif

  // Line 1: status (y=0)
#ifdef BLE_PIN_CODE
  if (hasConnection()) {
    _display->drawTextCentered(w / 2, 0, "Connected");
  } else if (_ble_pin != 0) {
    sprintf(tmp, "PIN:%06d", (int)_ble_pin);
    _display->drawTextCentered(w / 2, 0, tmp);
  } else {
    _display->drawTextCentered(w / 2, 0, "Ready");
  }
#elif defined(ENABLE_WIFI_INTERFACE)
  // Centred when it fits, otherwise scrolls like the node name
  if (_display->getTextWidth(_status_text) <= w) {
    _display->drawTextCentered(w / 2, 0, _status_text);
  } else {
    _display->setCursor(-_status_scroller.offset, 0);
    _display->print(_status_text);
  }
#else
  _display->drawTextCentered(w / 2, 0, "USB Ready");
#endif

  // Line 2: Node name with marquee scroll (y=10)
  int nameW = _display->getTextWidth(_disp_name);
  if (nameW <= w) {
    // Fits on screen, no scroll needed
    _display->setCursor(0, 10);
    _display->print(_disp_name);
  } else {
    // Marquee: draw at negative offset
    _display->setCursor(-_scroller.offset, 10);
    _display->print(_disp_name);
  }

  // Line 3: Frequency (y=20)
  sprintf(tmp, "%.3f", _node_prefs->freq);
  _display->setCursor(0, 20);
  _display->print(tmp);

  // Line 4: Unread messages (y=30)
  if (_msgcount > 0) {
    sprintf(tmp, "%d unread", _msgcount);
    _display->setCursor(0, 30);
    _display->print(tmp);
  }
}

void UITask::loop() {
  if (_display == NULL) return;

  // Check button press to wake display (button is on the I2C expander)
  if (board.isButtonPressed()) {
    if (!_display->isOn()) {
      _display->turnOn();
    }
    _auto_off = millis() + DISPLAY_AUTO_OFF_MILLIS;
  }

  if (_display->isOn()) {
#ifdef UI_LINK_LINES
    updateWifiStatus();
    updateLinkStatus();
    // One shared marquee, sized to the widest line
    int widest = drawEmojiText(_display, 0, 24, _node_prefs->node_name, false);
    const char* lines[] = { _usb_text, _ble_text, _status_text };
    for (const char* t : lines) {
      int tw = _display->getTextWidth(t);
      if (tw > widest) widest = tw;
    }
    bool scrolling = _scroller.update(widest, _display->width(), millis(), SCROLL_SPEED_MS, SCROLL_PAUSE_MS);
#else
    // The built-in font has no emoji/UTF-8 glyphs: map them to block characters
    _display->translateUTF8ToBlocks(_disp_name, _node_prefs->node_name, sizeof(_disp_name));

    // Update marquee scroll
    bool scrolling = _scroller.update(_display->getTextWidth(_disp_name),
                                      _display->width(), millis(), SCROLL_SPEED_MS, SCROLL_PAUSE_MS);
#ifdef ENABLE_WIFI_INTERFACE
    updateWifiStatus();
    scrolling |= _status_scroller.update(_display->getTextWidth(_status_text),
                                         _display->width(), millis(), SCROLL_SPEED_MS, SCROLL_PAUSE_MS);
#endif
#endif

    if (millis() >= _next_refresh) {
      _display->startFrame();
      renderScreen();
      _display->endFrame();
      _next_refresh = millis() + (scrolling ? REFRESH_SCROLL_MS : REFRESH_MS);
    }

    if (millis() > _auto_off) {
      _display->turnOff();
    }
  }
}
