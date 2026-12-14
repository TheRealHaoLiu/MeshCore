// Paged UI for the combined USB + Wi-Fi + BLE companion on the 64x48 OLED and its one button.
//
// One rule: a click goes to the next screen, holding the button changes what this screen
// shows, and each screen says what holding will do. The first click on a dark screen only
// wakes it. Home has no hold action, so it is a safe place to rest.
#include "UITask.h"

#ifdef UI_PAGES

#include <target.h>
#include <WiFi.h>
#include <helpers/ui/emoji/UnifontEmoji.h>
#include <helpers/esp32/SerialBLEInterface.h>

#include <helpers/ArduinoSerialInterface.h>

extern SerialBLEInterface bluetooth_interface;     // both defined in examples/companion_radio/main.cpp
extern ArduinoSerialInterface usb_serial_interface;

#define BOOT_SCREEN_MILLIS   4000
#define SCROLL_SPEED_MS      50      // ms per pixel
#define SCROLL_PAUSE_MS      2000    // pause at start/end
#define REFRESH_MS           200
#define CLICK_MAX_MILLIS     500     // a press shorter than this is a click
#define HOLD_SHOW_MILLIS     400     // a press this long starts to show the progress bar
#define HOLD_MILLIS          2000    // ... and this long performs the action
#define DEBOUNCE_MILLIS      30
#define DIM_AFTER_MILLIS     30000   // "Stays on": dim after this long without a press
#define SHIFT_EVERY_MILLIS   60000   // "Stays on": move the picture one pixel this often
#define DEFAULT_AUTO_OFF_S   (AUTO_OFF_MILLIS / 1000)

enum { LINK_OFF, LINK_ON, LINK_CONNECTED };

#define BLACK ((ColorVal)0)
#define WHITE (UIColor::primary_txt)

// ---- drawing helpers (all positions go through the wear shift) ----

void UITask::text(int x, int y, const char* s) {
  _display->setCursor(x + _ox, y + _oy);
  _display->print(s);
}

void UITask::textCentered(int y, const char* s) {
  text((_display->width() - (int)_display->getTextWidth(s)) / 2, y, s);
}

void UITask::titleBar(const char* s) {
  _display->fillRect(_ox, _oy, _display->width(), 9);
  _display->setColor(BLACK);
  textCentered(1, s);
  _display->setColor(WHITE);
}

// A 9x10 box with a letter: filled = connected, outline = enabled, slashed = disabled.
void UITask::badge(int x, char letter, uint8_t state) {
  char s[2] = { letter, 0 };
  if (state == LINK_CONNECTED) {
    _display->fillRect(x + _ox, _oy, 9, 10);
    _display->setColor(BLACK);
    text(x + 2, 1, s);
    _display->setColor(WHITE);
  } else {
    text(x + 2, 1, s);
    if (state == LINK_ON) {
      _display->drawRect(x + _ox, _oy, 9, 10);
    } else {
      for (int i = 0; i < 9; i++) _display->fillRect(x + i + _ox, 9 - i + _oy, 1, 1);
    }
  }
}

// Bottom of every screen: the hint (or the hold progress bar), and where we are in the cycle.
void UITask::footer(const char* hint) {
  int w = _display->width();
  int pct = holdPercent();
  if (pct >= 0 && pageHasAction()) {
    _display->drawRect(_ox, 33 + _oy, w, 8);
    _display->fillRect(2 + _ox, 35 + _oy, (w - 4) * pct / 100, 4);
  } else if (hint) {
    textCentered(33, hint);
  }
  // current screen = a bar, the others = dots
  int total = (PAGE_COUNT - 1) * 5 + 9;
  int x = (w - total) / 2;
  for (int i = 0; i < PAGE_COUNT; i++) {
    int dw = (i == _page) ? 7 : 3;
    _display->fillRect(x + _ox, 44 + _oy, dw, 3);
    x += dw + 2;
  }
}

// One marquee for the screen: every line too long for the display follows it.
int UITask::scrollX(int textW) const {
  int over = textW - _display->width();
  if (over <= 0) return 0;
  return -(_scroller.offset < over ? _scroller.offset : over);
}

// ---- state ----

// "Connected" for USB = a companion app has sent a frame since USB was switched on (or since the
// cable went in). Nothing can see the app closing the port again, so it stays until USB is
// switched off or unplugged.
static uint8_t usbState(MultiSerialInterface* m) {
  if (!m->isInterfaceEnabled(InterfaceType::USB)) return LINK_OFF;
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  if (!HWCDC::isPlugged()) usb_serial_interface.clearClientSeen();   // no computer on the cable
#endif
  return usb_serial_interface.clientSeen() ? LINK_CONNECTED : LINK_ON;
}

static uint8_t bleState(MultiSerialInterface* m) {
  if (!m->isInterfaceEnabled(InterfaceType::Bluetooth)) return LINK_OFF;
  return bluetooth_interface.isConnected() ? LINK_CONNECTED : LINK_ON;
}

static bool wifiConfigured(const NodePrefs* p) { return p->getWifiSSID()[0] != 0; }

static uint8_t wifiState(const NodePrefs* p) {
  if (!p->wifi_enabled || !wifiConfigured(p)) return LINK_OFF;
  return WiFi.status() == WL_CONNECTED ? LINK_CONNECTED : LINK_ON;
}

static const char* stateWord(uint8_t st) {
  return st == LINK_CONNECTED ? "Connected" : st == LINK_ON ? "Enabled" : "Disabled";
}

int UITask::holdPercent() const {
  if (!_btn_down || _btn_swallow || _btn_fired) return -1;
  unsigned long held = millis() - _btn_since;
  if (held < HOLD_SHOW_MILLIS) return -1;
  if (held >= HOLD_MILLIS) return 100;
  return (int)((held - HOLD_SHOW_MILLIS) * 100 / (HOLD_MILLIS - HOLD_SHOW_MILLIS));
}

bool UITask::pageHasAction() const {
  if (_page == PAGE_HOME) return false;
  if (_page == PAGE_WIFI) return wifiConfigured(_node_prefs);   // nothing to switch without a network
  return true;
}

void UITask::pageAction() {
  switch (_page) {
    case PAGE_BLE: {
      bool on = !_interfaceManager->isInterfaceEnabled(InterfaceType::Bluetooth);
      _interfaceManager->setInterfaceEnabled(InterfaceType::Bluetooth, on);
      _node_prefs->ble_enabled = on;
      _mesh->savePrefs();
      break;
    }
    case PAGE_USB: {
      bool on = !_interfaceManager->isInterfaceEnabled(InterfaceType::USB);
      _interfaceManager->setInterfaceEnabled(InterfaceType::USB, on);
      _node_prefs->usb_enabled = on;
      _mesh->savePrefs();
      break;
    }
    case PAGE_WIFI:
      // Wi-Fi is brought up once at boot (same as the CLI's "set wifi.enabled": reboot to apply)
      _node_prefs->wifi_enabled = !_node_prefs->wifi_enabled;
      _mesh->savePrefs();
      _display->startFrame();
      _display->setColor(WHITE);
      textCentered(12, "Wi-Fi");
      textCentered(22, _node_prefs->wifi_enabled ? "Enabled" : "Disabled");
      textCentered(36, "Restarting");
      _display->endFrame();
      delay(1200);
      board.reboot();
      break;
    case PAGE_SCREEN:
      if (_node_prefs->ui_auto_off_delay == 0) {
        _node_prefs->ui_auto_off_delay = _last_auto_off ? _last_auto_off : DEFAULT_AUTO_OFF_S;
      } else {
        _last_auto_off = _node_prefs->ui_auto_off_delay;
        _node_prefs->ui_auto_off_delay = 0;
      }
      _mesh->savePrefs();
      break;
    default:
      break;
  }
}

// Any press: keep the screen on (and bright) a while longer.
void UITask::activity() {
  _idle_since = millis();
  _auto_off = millis() + autoOffMillis();
  if (_dimmed) { _display->setDim(false); _dimmed = false; }
}

void UITask::handleButton() {
  bool down = board.isButtonPressed();
  unsigned long now = millis();

  if (down && !_btn_down) {            // pressed
    _btn_since = now;
    _btn_fired = false;
    _btn_swallow = !_display->isOn();  // a press on a dark screen only wakes it
    if (_btn_swallow) _display->turnOn();
    activity();
  } else if (down) {                   // held
    activity();
    if (!_btn_swallow && !_btn_fired && pageHasAction() && now - _btn_since >= HOLD_MILLIS) {
      _btn_fired = true;
      pageAction();
    }
  } else if (_btn_down) {              // released
    unsigned long held = now - _btn_since;
    // a click; a hold let go early (the bar was showing) cancels instead
    if (!_btn_swallow && !_btn_fired && held >= DEBOUNCE_MILLIS && (held < CLICK_MAX_MILLIS || !pageHasAction())) {
      _page = (_page + 1) % PAGE_COUNT;
      _scroller.reset();
    }
  }
  _btn_down = down;
}

// ---- screens ----

void UITask::renderHome() {
  int w = _display->width();
  char tmp[12];

  badge(0,  'U', usbState(_interfaceManager));
  badge(12, 'B', bleState(_interfaceManager));
  badge(24, 'W', wifiState(_node_prefs));

  if (_msgcount > 0) {   // unread count and an envelope
    static const uint8_t envelope[] = { 0xFF,0xE0, 0xC0,0x60, 0xA0,0xA0, 0x91,0x20, 0x8E,0x20, 0x80,0x20, 0xFF,0xE0 };
    _display->drawXbm(w - 11 + _ox, 1 + _oy, envelope, 11, 7);
    if (_msgcount > 99) strcpy(tmp, "99"); else sprintf(tmp, "%d", _msgcount);
    text(w - 13 - (int)_display->getTextWidth(tmp), 1, tmp);
  }

  const char* name = _node_prefs->node_name;
  int nameW = drawEmojiText(_display, 0, 0, name, false);
  int x = (nameW <= w) ? (w - nameW) / 2 : scrollX(nameW);   // centred when it fits
  drawEmojiText(_display, x + _ox, 18 + _oy, name);

  footer(NULL);
}

void UITask::renderLink(const char* title, const char* state, const char* detail, const char* hint) {
  titleBar(title);
  text(0, 12, state);
  if (detail) text(scrollX(_display->getTextWidth(detail)), 22, detail);
  footer(hint);
}

void UITask::renderScreen() {
  if (_display == NULL) return;
  char tmp[40];

  _display->setColor(WHITE);
  _display->setTextSize(1);

  if (millis() < _started_at + BOOT_SCREEN_MILLIS) {
    int w = _display->width();
    _display->drawTextCentered(w / 2, 3, "MeshCore");
    _display->drawTextCentered(w / 2, 20, _version);
    _display->drawTextCentered(w / 2, 34, "Companion");
    return;
  }

  switch (_page) {
    case PAGE_BLE: {
      uint8_t st = bleState(_interfaceManager);
      const char* detail = NULL;
      if (st == LINK_ON && _ble_pin != 0) { sprintf(tmp, "PIN %06d", (int)_ble_pin); detail = tmp; }
      renderLink("Bluetooth", stateWord(st), detail, st == LINK_OFF ? "Hold = on" : "Hold = off");
      break;
    }
    case PAGE_WIFI: {
      uint8_t st = wifiState(_node_prefs);
      const char* detail = NULL;
      if (st == LINK_CONNECTED) {
        IPAddress ip = WiFi.localIP();
        snprintf(tmp, sizeof(tmp), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        detail = tmp;
      } else if (st == LINK_ON) {
        detail = _node_prefs->getWifiSSID();   // the network it is trying to join
      }
      if (!wifiConfigured(_node_prefs)) {
        renderLink("Wi-Fi", "Not set up", NULL, NULL);
      } else {
        renderLink("Wi-Fi", stateWord(st), detail, st == LINK_OFF ? "Hold = on" : "Hold = off");
      }
      break;
    }
    case PAGE_USB: {
      uint8_t st = usbState(_interfaceManager);
      renderLink("USB", stateWord(st), NULL, st == LINK_OFF ? "Hold = on" : "Hold = off");
      break;
    }
    case PAGE_SCREEN:
      if (_node_prefs->ui_auto_off_delay == 0) {
        renderLink("Screen", "Stays on", NULL, "Hold=sleep");
      } else {
        snprintf(tmp, sizeof(tmp), "Sleeps %us", (unsigned)_node_prefs->ui_auto_off_delay);
        renderLink("Screen", tmp, NULL, "Hold=awake");
      }
      break;
    default:
      renderHome();
      break;
  }
}

void UITask::loop() {
  if (_display == NULL) return;

  handleButton();

  if (!_display->isOn()) return;

  unsigned long now = millis();
  bool stays_on = (_node_prefs->ui_auto_off_delay == 0);

  // widest scrolling line on this screen drives the marquee
  int widest = 0;
  if (_page == PAGE_HOME) {
    widest = drawEmojiText(_display, 0, 0, _node_prefs->node_name, false);
  } else if (_page == PAGE_WIFI) {
    uint8_t st = wifiState(_node_prefs);
    if (st == LINK_CONNECTED) {
      widest = _display->getTextWidth(WiFi.localIP().toString().c_str());
    } else if (st == LINK_ON) {
      widest = _display->getTextWidth(_node_prefs->getWifiSSID());
    }
  }
  bool scrolling = _scroller.update(widest, _display->width(), now, SCROLL_SPEED_MS, SCROLL_PAUSE_MS);
  bool holding = holdPercent() >= 0;

  // a screen left on: dim it and keep moving the picture by a pixel
  if (stays_on) {
    if (!_dimmed && now - _idle_since > DIM_AFTER_MILLIS) { _display->setDim(true); _dimmed = true; }
    unsigned step = (now / SHIFT_EVERY_MILLIS) % 4;
    _ox = (step == 1 || step == 2) ? 1 : 0;
    _oy = (step >= 2) ? 1 : 0;
  } else {
    _ox = _oy = 0;
  }

  if (now >= _next_refresh) {
    _display->startFrame();
    renderScreen();
    _display->endFrame();
    _next_refresh = now + ((scrolling || holding) ? SCROLL_SPEED_MS : REFRESH_MS);
  }

  if (!stays_on && now > _auto_off && !_btn_down) {
    _display->turnOff();
    _page = PAGE_HOME;     // wake up on Home
    _scroller.reset();
  }
}

#endif // UI_PAGES
