#pragma once

#include <Arduino.h>
#include <MeshCore.h>
#include <helpers/ui/DisplayDriver.h>
#include <helpers/SensorManager.h>
#include <helpers/BaseChatMesh.h>
#include <helpers/MultiSerialInterface.h>
#include <helpers/ui/AbstractUITask.h>
#include <helpers/CompanionNodePrefs.h>

#if defined(BLE_PIN_CODE) && defined(ENABLE_WIFI_INTERFACE) && defined(ENABLE_USB_INTERFACE)
  // Combined build: paged UI (UIPages.cpp). One rule: click = next screen, hold = change what
  // this screen shows.
  #define UI_PAGES
#endif

// Minimal UITask for 64x48 display - just shows PIN and basic status
class UITask : public AbstractUITask {
public:
  UITask(mesh::MainBoard* board) : AbstractUITask(board), _display(NULL), _node_prefs(NULL) {
    _ble_pin = 0;
    _msgcount = 0;
    _next_refresh = 0;
    _auto_off = 0;
    _started_at = 0;
    _version[0] = 0;
    _disp_name[0] = 0;
#ifdef ENABLE_WIFI_INTERFACE
    _status_text[0] = 0;
#endif
  }

  void begin(DisplayDriver* display, SensorManager* sensors, NodePrefs* node_prefs, MultiSerialInterface* serial,
             BaseChatMesh* mesh, uint32_t ble_pin, const char* ver, const char* build_date);

  // MeshEventListener
  void onMessageRecv(mesh::Packet *pkt, const ContactInfo &from, uint8_t txt_type, uint32_t sender_timestamp, const char* text) override;
  void onChannelMessageRecv(mesh::Packet *pkt, ChannelDetails& channel_details, const char* text) override;
  void onQueueSizeChanged(int offline_queue_size) override { _msgcount = offline_queue_size; }

  // from AbstractUITask
  void notify(UIEventType t = UIEventType::none) override {}
  void loop() override;

private:
  void renderScreen();
  void wakeDisplay();
  unsigned long autoOffMillis() const;

  DisplayDriver* _display;
  NodePrefs* _node_prefs;
  uint32_t _ble_pin;
  int _msgcount;
  unsigned long _next_refresh;
  unsigned long _auto_off;
  unsigned long _started_at;
  char _version[16];
  char _disp_name[32];   // node name with non-ASCII (emoji etc) mapped to displayable blocks
  MarqueeScroller _scroller;
#ifdef ENABLE_WIFI_INTERFACE
  void updateWifiStatus();
  char _status_text[24];   // "USB Ready", "WiFi..." or "WiFi <ip>"
  MarqueeScroller _status_scroller;
#endif
#ifdef UI_PAGES
  enum Page : uint8_t { PAGE_HOME, PAGE_BLE, PAGE_WIFI, PAGE_USB, PAGE_SCREEN, PAGE_COUNT };
  BaseChatMesh* _mesh = NULL;
  uint8_t _page = PAGE_HOME;
  bool _btn_down = false;       // button state seen on the previous loop
  bool _btn_swallow = false;    // this press only woke the screen
  bool _btn_fired = false;      // this press already triggered the hold action
  unsigned long _btn_since = 0;
  unsigned long _idle_since = 0;
  bool _dimmed = false;
  uint32_t _last_auto_off = 0;  // last non-zero ui_auto_off_delay seen, to restore from "Stays on"
  int _ox = 0, _oy = 0;         // pixel shift while the screen stays on (OLED wear)

  void handleButton();
  void activity();
  bool pageHasAction() const;
  void pageAction();
  int  holdPercent() const;     // -1 = not holding, else 0..100
  int  scrollX(int textW) const;
  void text(int x, int y, const char* s);
  void textCentered(int y, const char* s);
  void titleBar(const char* s);
  void badge(int x, char letter, uint8_t state);
  void footer(const char* hint);
  void renderHome();
  void renderLink(const char* title, const char* state, const char* detail, const char* hint);
#endif
};
