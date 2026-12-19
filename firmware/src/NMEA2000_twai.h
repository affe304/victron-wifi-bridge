// NMEA2000_twai.h – NMEA 2000 på ESP32-S3 (och C3/C6) med chipets inbyggda CAN (TWAI) via ESP-IDF:s drivrutin.
// NMEA2000_esp32 skriver direkt i den klassiska ESP32:ans CAN-register och fungerar inte på S3.
// Kräver en CAN-transceiver (t.ex. SN65HVD230) mellan stiften och bussen, precis som på DevKit-kortet.
#pragma once
#include <NMEA2000.h>
#include <driver/twai.h>

class tNMEA2000_twai : public tNMEA2000 {
public:
  tNMEA2000_twai(gpio_num_t tx, gpio_num_t rx) : txPin(tx), rxPin(rx) {}

  // Bara lyssna i hårdvaran: kvitterar inte meddelanden och skickar inget. Startar om drivrutinen.
  void setListenOnly(bool on) {
    if (on == lom) return;
    lom = on;
    if (!installed) return;
    twai_stop(); twai_driver_uninstall(); installed = false;
    install();
  }

  // Anropas ofta: återställer efter "bus off" (t.ex. kortslutning eller ingen annan nod) och efter stopp
  void tick() {
    if (!installed) return;
    uint32_t now = millis();
    if (now - tCheck < 500) return;
    tCheck = now;
    twai_status_info_t s;
    if (twai_get_status_info(&s) != ESP_OK) return;
    if (s.state == TWAI_STATE_BUS_OFF) { twai_initiate_recovery(); recoveries++; }
    else if (s.state == TWAI_STATE_STOPPED) twai_start();
    rxMissed = s.rx_missed_count; txFailed = s.tx_failed_count;
    state = s.state; txErrors = s.tx_error_counter; rxErrors = s.rx_error_counter;
    busErrors = s.bus_error_count; waiting = s.msgs_to_tx; arbLost = s.arb_lost_count;
  }
  uint32_t recoveries = 0, rxMissed = 0, txFailed = 0, txErrors = 0, rxErrors = 0, busErrors = 0, waiting = 0, arbLost = 0;
  int state = -1;  // twai_state_t: 0 stopped, 1 running, 2 bus off, 3 recovering

protected:
  bool CANSendFrame(unsigned long id, unsigned char len, const unsigned char *buf, bool /*wait_sent*/) override {
    if (!installed || lom) return false;
    twai_message_t m = {};
    m.extd = 1;
    m.identifier = id & 0x1FFFFFFF;
    m.data_length_code = len > 8 ? 8 : len;
    memcpy(m.data, buf, m.data_length_code);
    return twai_transmit(&m, 0) == ESP_OK;   // biblioteket har egen sändkö och försöker igen
  }
  bool CANOpen() override { return install(); }
  bool CANGetFrame(unsigned long &id, unsigned char &len, unsigned char *buf) override {
    if (!installed) return false;
    twai_message_t m;
    while (twai_receive(&m, 0) == ESP_OK) {
      if (!m.extd || m.rtr) continue;        // NMEA 2000 använder bara utökade ramar
      id = m.identifier; len = m.data_length_code > 8 ? 8 : m.data_length_code;
      memcpy(buf, m.data, len);
      return true;
    }
    return false;
  }

private:
  bool install() {
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(txPin, rxPin, lom ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
    g.tx_queue_len = 40;
    g.rx_queue_len = 200;                     // räcker en stund om skärmen eller WiFi håller loopen upptagen
    g.alerts_enabled = TWAI_ALERT_NONE;
    g.intr_flags = ESP_INTR_FLAG_LEVEL1;
    twai_timing_config_t t = TWAI_TIMING_CONFIG_250KBITS();
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
    if (twai_start() != ESP_OK) { twai_driver_uninstall(); return false; }
    installed = true;
    return true;
  }
  gpio_num_t txPin, rxPin;
  bool lom = false, installed = false;
  uint32_t tCheck = 0;
};
