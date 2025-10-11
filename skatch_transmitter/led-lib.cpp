#include "led-lib.h"
#include <Arduino.h>

LedIntr::LedIntr(IGpioAdapter *adapter,
                 int txPin,
                 int rxPin,
                 unsigned long bitDelay)
    : _adapter(adapter), _txPin(txPin), _rxPin(rxPin), _bitDuration(bitDelay) {
  if (_txPin != -1) {
    pinMode(_txPin, OUTPUT);
    digitalWrite(_txPin, HIGH);
  }
  if (_rxPin != -1) {
    pinMode(_rxPin, INPUT);
  }
}

void LedIntr::setThreshold(uint16_t threshold) {
  _threshold = threshold;
}

void LedIntr::setBitDuration(unsigned long bitDuration) {
  _bitDuration = bitDuration;
}

void LedIntr::sendBit(uint8_t bit) {
  if (_txPin == -1 || _adapter == nullptr) {
    return;
  }

  _adapter->pinWrite(_txPin, bit ? HIGH : LOW);
  _adapter->delay(_bitDuration);
}

void LedIntr::sendPacket(const uint8_t *data, size_t length) {
  if (_txPin == -1 || _adapter == nullptr || data == nullptr || length == 0) {
    return;
  }

  for (uint8_t i = 0; i < 3; ++i) {
    sendBit(1);
  }

  size_t onesCount = 0;
  for (size_t byteIdx = 0; byteIdx < length; ++byteIdx) {
    for (int bitPos = 7; bitPos >= 0; --bitPos) {
      const bool bit = (data[byteIdx] >> bitPos) & 0x01;
      sendBit(bit);

      if (bit) {
        ++onesCount;
        if (onesCount == 5) {
          sendBit(0);
          _adapter->delay(_bitDuration);
          onesCount = 0;
        }
      } else {
        onesCount = 0;
      }
    }
  }
}

uint8_t LedIntr::receiveBit() {
  if (_rxPin == -1 || _adapter == nullptr) {
    return 0;
  }

  const int analogVal = analogRead(_rxPin);
  const uint8_t bit = (analogVal > _threshold) ? 1 : 0;
  _adapter->delay(_bitDuration);
  return bit;
}

int LedIntr::receiveBitRaw(unsigned long sampleDelayMs) {
  if (_rxPin == -1 || _adapter == nullptr) {
    return 0;
  }

  const int analogVal = analogRead(_rxPin);
  if (sampleDelayMs > 0) {
    _adapter->delay(sampleDelayMs);
  }
  return analogVal;
}
