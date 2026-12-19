/*
NMEA2000_esp32.h

Copyright (c) 2015-2020 Timo Lappalainen, Kave Oy, www.kave.fi

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to use,
copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the
Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE
OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Inherited NMEA2000 object for ESP32 modules. See also NMEA2000 library.

Thanks to Thomas Barth, barth-dev.de, who has written ESP32 CAN code. To avoid extra
libraries, I implemented his code directly to the NMEA2000_esp32 to avoid extra
can.h library, which may cause even naming problem. 

The library sets as default CAN Tx pin to GPIO 16 and CAN Rx pint to GPIO 4. If you
want to use other pins (I have not tested can any pins be used), add defines e.g.
#define ESP32_CAN_TX_PIN GPIO_NUM_34
#define ESP32_CAN_RX_PIN GPIO_NUM_35
before including NMEA2000_esp32.h or NMEA2000_CAN.h 
*/

#ifndef _NMEA2000_ESP32X_H_
#define _NMEA2000_ESP32X_H_

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "NMEA2000.h"
#include "N2kMsg.h"
#include "ESP32_CAN_def.h"

#ifndef ESP32_CAN_TX_PIN
#define ESP32_CAN_TX_PIN GPIO_NUM_16
#endif
#ifndef ESP32_CAN_RX_PIN
#define ESP32_CAN_RX_PIN GPIO_NUM_4
#endif

class tNMEA2000_esp32 : public tNMEA2000
{
private:
  bool IsOpen;
  static bool CanInUse;

protected:
  struct tCANFrame {
    uint32_t id; // can identifier
    uint8_t len; // length of data
    uint8_t buf[8];
  };

protected:
	CAN_speed_t    speed;	
  gpio_num_t     TxPin;	
  gpio_num_t     RxPin;
  QueueHandle_t  RxQueue;
  QueueHandle_t  TxQueue;

protected:
  void CAN_read_frame(); // Read frame to queue within interrupt
  void CAN_send_frame(tCANFrame &frame); // Send frame
  void CAN_init();

protected:
  bool CANSendFrame(unsigned long id, unsigned char len, const unsigned char *buf, bool wait_sent=true);
  bool CANOpen();
  bool CANGetFrame(unsigned long &id, unsigned char &len, unsigned char *buf);
  virtual void InitCANFrameBuffers();

public:
  tNMEA2000_esp32(gpio_num_t _TxPin=ESP32_CAN_TX_PIN,  gpio_num_t _RxPin=ESP32_CAN_RX_PIN);

  void InterruptHandler();

  // ---- added for the bridge: same diagnostics interface as tNMEA2000_twai ----
  volatile uint32_t TxOkCount = 0, BusErrCount = 0, ArbLostCount = 0;
  static const int TIMINGS = 1;
  static const char* timingName(int) { return "87.5 %, 3 samples (calibrator driver)"; }
  void setTiming(int) {}
  int timing = 0;
  void setListenOnly(bool) {}
  bool listenOnly() const { return false; }
  void setPins(gpio_num_t tx, gpio_num_t rx) { if (!IsOpen) { TxPin = tx; RxPin = rx; } }
  int txGpio() const { return TxPin; }
  int rxGpio() const { return RxPin; }
  // Bus off: the controller enters reset mode by itself; leave it to start again
  void tick() {
    if (!IsOpen) return;
    uint32_t now = millis();
    if (now - tCheck < 500) return;
    tCheck = now;
    txErrors = MODULE_CAN->TXERR.U & 0xff;
    rxErrors = MODULE_CAN->RXERR.U & 0xff;
    bool off = MODULE_CAN->SR.B.BS;
    state = off ? 2 : 1;
    if (off && MODULE_CAN->MOD.B.RM) { MODULE_CAN->MOD.B.RM = 0; recoveries++; }
    txOk = TxOkCount; busErrors = BusErrCount; arbAlerts = ArbLostCount;
    waiting = TxQueue ? uxQueueMessagesWaiting(TxQueue) : 0;
    // The original driver only sends the next frame from the "sent" interrupt. A frame lost to
    // a bus-off never gives one, so the queue would stand still: start it again here.
    if (!off && waiting && MODULE_CAN->SR.B.TBS) {
      tCANFrame f;
      if (xQueueReceive(TxQueue, &f, 0) == pdTRUE) { CAN_send_frame(f); kicks++; }
    }
  }
  uint32_t kicks = 0;
  uint32_t recoveries = 0, rxMissed = 0, txFailed = 0, txErrors = 0, rxErrors = 0, busErrors = 0, waiting = 0, arbAlerts = 0, txOk = 0;
  int state = -1;
private:
  uint32_t tCheck = 0;
};

#endif
