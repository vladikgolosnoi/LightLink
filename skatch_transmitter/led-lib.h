#ifndef LEDINTR_H
#define LEDINTR_H

#include <Arduino.h>

class IGpioAdapter {
public:
  virtual void pinWrite(int pin, bool value) = 0;
  virtual bool pinRead(int pin) = 0;
  virtual void delay(unsigned long ms) = 0;
  virtual void delayMicro(unsigned long us) = 0;
  virtual ~IGpioAdapter() {}
};

class LedIntr {
public:
  LedIntr(IGpioAdapter *adapter,
          int txPin = -1,
          int rxPin = -1,
          unsigned long bitDuration = 500);

  void sendPacket(const uint8_t *data, size_t length);

  void setThreshold(uint16_t threshold);
  uint16_t threshold() const { return _threshold; }

  void setBitDuration(unsigned long bitDuration);
  unsigned long bitDuration() const { return _bitDuration; }

  uint8_t receiveBit();
  int receiveBitRaw(unsigned long sampleDelayMs);

private:
  void sendBit(uint8_t bit);

  IGpioAdapter *_adapter;
  int _txPin;
  int _rxPin;
  unsigned long _bitDuration;
  uint16_t _threshold = 0;
};

#endif
