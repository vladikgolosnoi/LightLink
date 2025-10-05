#include <Arduino.h>
#include "Platform-lib.h"
#include "led-lib.h"

// Настройки
#define TX_PIN 10
#define RX_PIN -1
#define BIT_DURATION 1000  // миллисекунды, совпадает с приёмником

constexpr size_t MAX_MESSAGE_LEN = 256;

GenericAdapter adapter;

LedIntr dev(&adapter, TX_PIN, RX_PIN, BIT_DURATION);

void sendText(const String &text) {
    if (text.length() == 0) {
        Serial.println(F("Пустая строка — нечего отправлять"));
        return;
    }

    static uint8_t frame[MAX_MESSAGE_LEN + 2];

    size_t payloadLen = static_cast<size_t>(text.length());
    if (payloadLen > MAX_MESSAGE_LEN) {
        Serial.print(F("Внимание: обрезаем до "));
        Serial.print(MAX_MESSAGE_LEN);
        Serial.println(F(" символов"));
        payloadLen = MAX_MESSAGE_LEN;
    }

    frame[0] = static_cast<uint8_t>((payloadLen >> 8) & 0xFF);
    frame[1] = static_cast<uint8_t>(payloadLen & 0xFF);

    for (size_t i = 0; i < payloadLen; ++i) {
        frame[2 + i] = static_cast<uint8_t>(text[i]);
    }

    Serial.print(F("Отправка текста ("));
    Serial.print(payloadLen);
    Serial.println(F(" байт"));
    dev.sendPacket(frame, static_cast<int>(payloadLen + 2));
    Serial.println(F("Кадр отправлен"));
}

void setup() {
    Serial.begin(115200);
    delay(1000);
    Serial.println("Transmitter started");
    Serial.println(F("Введите текст и нажмите Enter, чтобы отправить его по свету"));
}

void loop() {
    if (Serial.available() > 0) {
      String input = Serial.readStringUntil('\n');
      while (input.endsWith("\r")) {
        input.remove(input.length() - 1);
      }
      if (input.length() == 0) {
        return;
      }

      Serial.print(F("Получено из Serial: "));
      Serial.println(input);
      sendText(input);
    }
    // Serial.println("Sending packet...");
    
    // delay(2000); // пауза между отправками
}
