#include <Arduino.h>
#include "Platform-lib.h"
#include "led-lib.h"
#include <cstring>

GenericAdapter adapter;

#ifdef ARDUINO_ARCH_ESP32
#include <WiFi.h>
#include <WebServer.h>

constexpr int TX_PIN = -1;
constexpr int RX_PIN = 34;
constexpr unsigned long BIT_DURATION_MS = 1000; // длительность бита в миллисекундах
constexpr uint16_t THRESHOLD = 1000;
constexpr int CALIBRATE_STEP_MS = 50;
constexpr unsigned long SIGNAL_TIMEOUT_MS = 2500;
constexpr size_t FRAME_BUFFER_SIZE = 258; // 2 байта длины + полезная нагрузка

LedIntr dev(&adapter, TX_PIN, RX_PIN, BIT_DURATION_MS);

int currentValue = 0;
int previousValue = 0;
int calibrateValue = 0;
bool isChanged = false;
unsigned long lastSignalMillis = 0;
uint8_t frameBuffer[FRAME_BUFFER_SIZE];

constexpr const char *AP_SSID = "SKATCH_RECIEVER";
constexpr const char *AP_PASSWORD = "R3D-BL4CK";

WebServer server(80);

String lastMessage = F("ДАННЫХ ПОКА НЕТ");

constexpr size_t HISTORY_CAPACITY = 20;
struct HistoryEntry {
  String message;
  unsigned long timestamp;
};
HistoryEntry messageHistory[HISTORY_CAPACITY];
size_t historySize = 0;
size_t historyHead = 0;

unsigned long lastMessageMillis = 0;
unsigned long totalMessages = 0;
unsigned long longestMessageLength = 0;
unsigned long lastMessageLength = 0;

struct UiSettings {
  unsigned long refreshIntervalMs = 2000;
  bool autoSpeak = false;
  bool autoScroll = true;
  size_t historyLimit = 10;
};

UiSettings uiSettings;

unsigned long messageSequence = 0;

inline void serviceHttp() {
  server.handleClient();
}

bool calibrateUntilChange(unsigned long timeoutMs = SIGNAL_TIMEOUT_MS) {
  const unsigned long start = millis();

  while (true) {
    previousValue = currentValue;
    calibrateValue = currentValue = dev.receiveBitRaw(CALIBRATE_STEP_MS);
    //Serial.println(calibrateValue);

    isChanged = (currentValue - previousValue) >= static_cast<int>(THRESHOLD);
    if (isChanged) {
      lastSignalMillis = millis();
      return true;
    }

    if (timeoutMs && (millis() - start) >= timeoutMs) {
      return false;
    }

    serviceHttp();
    delay(1);
  }
}

void calibrate() {
  calibrateUntilChange(0);
}

size_t receiveFrame(uint8_t *buffer, size_t maxLength) {
  memset(buffer, 0, maxLength);

  int onesCount = 0;
  size_t byteIdx = 0;
  int8_t bitPos = 7;
  bool hasData = false;
  bool lengthKnown = false;
  uint16_t expectedPayload = 0;

  while (byteIdx < maxLength) {
    uint8_t bit = dev.receiveBit();
    Serial.print(F("Bit received: "));
    Serial.println(bit);
    hasData = true;

    if (bit) {
      onesCount++;
      buffer[byteIdx] |= static_cast<uint8_t>(1 << bitPos);

      if (onesCount == 5) {
        uint8_t stuffingBit = dev.receiveBit();
        serviceHttp();
        if (stuffingBit == 0) {
          onesCount = 0;
        } else {
          break;
        }
      }
    } else {
      onesCount = 0;
    }

    if (bitPos == 0) {
      bitPos = 7;
      ++byteIdx;

      if (!lengthKnown && byteIdx >= 2) {
        expectedPayload = (static_cast<uint16_t>(buffer[0]) << 8) | buffer[1];
        if (expectedPayload > maxLength - 2) {
          expectedPayload = static_cast<uint16_t>(maxLength - 2);
        }
        lengthKnown = true;
      }

      if (lengthKnown && byteIdx >= static_cast<size_t>(expectedPayload) + 2) {
        break;
      }

      if (byteIdx >= maxLength) {
        break;
      }
    } else {
      --bitPos;
    }

    serviceHttp();
  }

  if (!hasData || !lengthKnown) {
    return 0;
  }

  size_t totalBytes = byteIdx;
  if (bitPos != 7 && totalBytes < maxLength) {
    ++totalBytes;
  }

  const size_t expectedTotal = static_cast<size_t>(expectedPayload) + 2;
  if (totalBytes > expectedTotal) {
    totalBytes = expectedTotal;
  }

  return totalBytes;
}

String frameToString(const uint8_t *buffer, size_t length) {
  if (length < 2) {
    return String(F("--"));
  }

  uint16_t payloadLength = (static_cast<uint16_t>(buffer[0]) << 8) | buffer[1];
  if (payloadLength == 0) {
    return String(F("--"));
  }

  if (payloadLength + 2 > length) {
    payloadLength = length > 2 ? static_cast<uint16_t>(length - 2) : 0;
  }

  const uint8_t *payload = buffer + 2;

  bool printable = true;
  for (uint16_t i = 0; i < payloadLength; ++i) {
    const uint8_t byteVal = payload[i];
    if (byteVal != '\r' && byteVal != '\n' && byteVal != '\t' && byteVal < 0x20) {
      printable = false;
      break;
    }
  }

  String out;
  if (printable) {
    out.reserve(payloadLength);
    for (uint16_t i = 0; i < payloadLength; ++i) {
      out += static_cast<char>(payload[i]);
    }
    return out;
  }

  out.reserve(payloadLength * 3);
  for (uint16_t i = 0; i < payloadLength; ++i) {
    if (i) {
      out += ' ';
    }
    char hex[4];
    snprintf(hex, sizeof(hex), "%02X", payload[i]);
    out += hex;
  }
  return out;
}

bool fetchMessage(String &messageOut, uint16_t &payloadLenOut) {
  if (!calibrateUntilChange()) {
    return false;
  }

  const size_t receivedBytes = receiveFrame(frameBuffer, FRAME_BUFFER_SIZE);
  if (receivedBytes == 0) {
    return false;
  }

  uint16_t payloadLength = 0;
  if (receivedBytes >= 2) {
    payloadLength = (static_cast<uint16_t>(frameBuffer[0]) << 8) | frameBuffer[1];
    if (payloadLength + 2 > receivedBytes) {
      payloadLength = receivedBytes > 2 ? static_cast<uint16_t>(receivedBytes - 2) : 0;
    }
  }

  payloadLenOut = payloadLength;
  messageOut = frameToString(frameBuffer, receivedBytes);
  return true;
}

String formatClock(unsigned long ms) {
  if (ms == 0) {
    return F("--");
  }

  unsigned long seconds = ms / 1000UL;
  unsigned long hours = (seconds / 3600UL) % 24UL;
  unsigned long minutes = (seconds / 60UL) % 60UL;
  unsigned long secs = seconds % 60UL;

  char buffer[12];
  snprintf(buffer, sizeof(buffer), "%02lu:%02lu:%02lu", hours, minutes, secs);
  return String(buffer);
}

String jsonEscape(const String &input) {
  String escaped;
  escaped.reserve(input.length() + 16);
  for (size_t i = 0; i < input.length(); ++i) {
    const char c = input.charAt(i);
    switch (c) {
    case '\\':
      escaped += F("\\\\");
      break;
    case '"':
      escaped += F("\\\"");
      break;
    case '\n':
      escaped += F("\\n");
      break;
    case '\r':
      escaped += F("\\r");
      break;
    case '\t':
      escaped += F("\\t");
      break;
    default:
      if (static_cast<uint8_t>(c) < 0x20) {
        char buf[7];
        snprintf(buf, sizeof(buf), "\\u%04X", static_cast<uint8_t>(c));
        escaped += buf;
      } else {
        escaped += c;
      }
      break;
    }
  }
  return escaped;
}

void addHistoryEntry(const String &message) {
  HistoryEntry &slot = messageHistory[historyHead];
  slot.message = message;
  slot.timestamp = millis();

  historyHead = (historyHead + 1) % HISTORY_CAPACITY;
  if (historySize < HISTORY_CAPACITY) {
    ++historySize;
  }
}

String buildHistoryJson(size_t limit) {
  if (limit == 0 || limit > historySize) {
    limit = historySize;
  }

  String json;
  json.reserve(limit * 80 + 16);
  json += '[';

  if (limit > 0) {
    int index = static_cast<int>(historyHead);
    for (size_t i = 0; i < limit; ++i) {
      index = index == 0 ? static_cast<int>(HISTORY_CAPACITY - 1) : index - 1;
      const HistoryEntry &entry = messageHistory[index];
      json += F("{\"timestamp\":\"");
      json += formatClock(entry.timestamp);
      json += F("\",\"message\":\"");
      json += jsonEscape(entry.message);
      json += F("\"}");
      if (i + 1 < limit) {
        json += ',';
      }
    }
  }

  json += ']';
  return json;
}

String buildHistoryMarkup(size_t limit) {
  if (limit == 0 || limit > uiSettings.historyLimit) {
    limit = uiSettings.historyLimit;
  }
  if (limit > HISTORY_CAPACITY) {
    limit = HISTORY_CAPACITY;
  }
  if (limit > historySize) {
    limit = historySize;
  }

  if (limit == 0) {
    return String(F("<div class=\"history-empty\">ДАННЫХ ПОКА НЕТ</div>"));
  }

  String markup;
  markup.reserve(limit * 140);

  int index = static_cast<int>(historyHead);
  for (size_t i = 0; i < limit; ++i) {
    index = index == 0 ? static_cast<int>(HISTORY_CAPACITY - 1) : index - 1;
    const HistoryEntry &entry = messageHistory[index];
    markup += F("<div class=\"history-item\"><time>");
    markup += formatClock(entry.timestamp);
    markup += F("</time><p>");
    markup += htmlEscape(entry.message);
    markup += F("</p></div>");
  }

  return markup;
}

String buildStatusJson(size_t limit) {
  if (limit == 0) {
    limit = uiSettings.historyLimit;
  }
  if (limit > HISTORY_CAPACITY) {
    limit = HISTORY_CAPACITY;
  }
  if (limit > uiSettings.historyLimit) {
    limit = uiSettings.historyLimit;
  }

  const bool hasMessage = totalMessages > 0;
  const unsigned long nowMs = millis();
  String json;
  json.reserve(512 + limit * 80);
  json += F("{\"current\":{\"message\":\"");
  json += jsonEscape(lastMessage);
  json += F("\",\"timestamp\":\"");
  json += hasMessage ? formatClock(lastMessageMillis) : F("--");
  json += F("\",\"sequence\":");
  json += String(messageSequence);
  json += F(",\"length\":");
  json += String(lastMessageLength);
  json += F("},\"counters\":{\"total\":");
  json += String(totalMessages);
  json += F(",\"longest\":");
  json += String(longestMessageLength);
  json += F(",\"lastLength\":");
  json += String(lastMessageLength);
  json += F(",\"threshold\":");
  json += String(dev.threshold());
  json += F(",\"bitMs\":");
  json += String(dev.bitDuration());
  json += F(",\"uptime\":\"");
  json += formatClock(nowMs);
  json += F("\",\"uptimeMs\":");
  json += String(nowMs);
  json += F("},\"history\":");
  json += buildHistoryJson(limit);
  json += F(",\"historyTotal\":");
  json += String(historySize);
  json += '}';
  return json;
}

String buildSettingsJson() {
  String json;
  json.reserve(96);
  json += F("{\"refreshMs\":");
  json += String(uiSettings.refreshIntervalMs);
  json += F(",\"autoSpeak\":");
  json += uiSettings.autoSpeak ? F("true") : F("false");
  json += F(",\"autoScroll\":");
  json += uiSettings.autoScroll ? F("true") : F("false");
  json += F(",\"historyLimit\":");
  json += String(uiSettings.historyLimit);
  json += '}';
  return json;
}

String csvEscape(const String &value) {
  bool needsQuotes = false;
  for (size_t i = 0; i < value.length() && !needsQuotes; ++i) {
    const char c = value.charAt(i);
    if (c == '"' || c == ',' || c == '\n' || c == '\r') {
      needsQuotes = true;
    }
  }

  String escaped = value;
  escaped.replace("\"", "\"\"");

  if (needsQuotes) {
    escaped = String('"') + escaped + '"';
  }
  return escaped;
}

String buildCsvExport() {
  String csv;
  csv.reserve((historySize + 1) * 64);
  csv += F("timestamp,message\n");

  if (historySize == 0) {
    return csv;
  }

  const size_t startIndex = historySize == HISTORY_CAPACITY ? historyHead : 0;
  for (size_t i = 0; i < historySize; ++i) {
    const size_t index = (startIndex + i) % HISTORY_CAPACITY;
    const HistoryEntry &entry = messageHistory[index];
    csv += formatClock(entry.timestamp);
    csv += ',';
    csv += csvEscape(entry.message);
    csv += '\n';
  }

  return csv;
}

String htmlEscape(const String &input) {
  String escaped;
  escaped.reserve(input.length() + 16);
  for (size_t i = 0; i < input.length(); ++i) {
    const char c = input.charAt(i);
    switch (c) {
    case '&':
      escaped += F("&amp;");
      break;
    case '<':
      escaped += F("&lt;");
      break;
    case '>':
      escaped += F("&gt;");
      break;
    case '"':
      escaped += F("&quot;");
      break;
    case '\'':
      escaped += F("&#39;");
      break;
    default:
      escaped += c;
      break;
    }
  }
  return escaped;
}

String buildPage() {
  const String escapedMessage = htmlEscape(lastMessage);
  const String lastTimestamp = lastMessageMillis ? formatClock(lastMessageMillis) : F("--");
  const String uptime = formatClock(millis());
  const char *autoSpeakAttr = uiSettings.autoSpeak ? " checked" : "";
  const char *autoScrollAttr = uiSettings.autoScroll ? " checked" : "";
  const size_t renderHistoryLimit = uiSettings.historyLimit > HISTORY_CAPACITY ? HISTORY_CAPACITY : uiSettings.historyLimit;
  const size_t initialHistoryVisible = historySize < renderHistoryLimit ? historySize : renderHistoryLimit;
  String historyCountLabel;
  historyCountLabel.reserve(32);
  historyCountLabel += String(initialHistoryVisible);
  historyCountLabel += " / ";
  historyCountLabel += String(historySize);
  historyCountLabel += " ЗАПИСЕЙ";
  const String historyMarkup = buildHistoryMarkup(renderHistoryLimit);

  String html;
  html.reserve(9000);

  html += "<!DOCTYPE html><html lang=\"ru\"><head><meta charset=\"UTF-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>SKATCH RECIEVER</title><style>\n";
  html += "*{box-sizing:border-box;}body{margin:0;min-height:100vh;background:linear-gradient(140deg,#090909 0%,#161616 55%,#d40000 100%);font-family:'Montserrat','Helvetica Neue',Helvetica,Arial,sans-serif;color:#ffffff;display:flex;align-items:center;justify-content:center;padding:5vw;}\n";
  html += "body::before{content:'';position:fixed;top:-12vh;right:-12vw;width:48vw;height:48vw;border:2px solid rgba(255,255,255,0.12);border-radius:42% 58% 60% 40%;transform:rotate(18deg);mix-blend-mode:screen;pointer-events:none;}\n";
  html += ".shell{width:min(1180px,96vw);background:rgba(10,10,10,0.65);border:1px solid rgba(255,255,255,0.18);border-radius:clamp(22px,4vw,40px);padding:clamp(28px,5vw,68px);box-shadow:0 48px 90px rgba(0,0,0,0.6);backdrop-filter:blur(22px);display:flex;flex-direction:column;gap:clamp(28px,4.5vw,64px);}\n";
  html += ".hero{display:flex;flex-direction:column;gap:clamp(16px,2.5vw,32px);}\n";
  html += ".hero-top{display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:16px;}\n";
  html += ".tag{padding:8px 20px;border:1px solid rgba(255,255,255,0.35);border-radius:999px;font-size:clamp(11px,2vw,15px);letter-spacing:0.38em;text-transform:uppercase;background:rgba(0,0,0,0.35);}\n";
  html += ".actions{display:flex;flex-wrap:wrap;gap:12px;}\n";
  html += ".hero h1{margin:0;font-size:clamp(40px,12vw,120px);line-height:0.86;font-weight:800;text-transform:uppercase;}\n";
  html += ".hero h1 span{display:block;color:#ff4b4b;}\n";
  html += ".hero-sub{margin:0;font-size:clamp(14px,2.3vw,20px);letter-spacing:0.32em;text-transform:uppercase;color:rgba(255,255,255,0.62);}\n";
  html += ".btn{padding:12px 26px;border-radius:999px;border:1px solid transparent;text-transform:uppercase;font-weight:700;letter-spacing:0.26em;background:rgba(255,255,255,0.12);color:#ffffff;cursor:pointer;transition:transform 0.2s ease,box-shadow 0.2s ease,background 0.2s ease;}\n";
  html += ".btn.primary{background:#ff2f2f;color:#0a0a0a;box-shadow:0 18px 32px rgba(255,47,47,0.35);}\n";
  html += ".btn:hover{transform:translateY(-2px);}\n";
  html += ".btn:active{transform:scale(0.97);}\n";
  html += ".btn.disabled{opacity:0.4;cursor:not-allowed;box-shadow:none;}\n";
  html += ".btn.toggle-active{background:#0a0a0a;color:#ffffff;border-color:rgba(255,255,255,0.4);}\n";
  html += ".stack{display:flex;flex-direction:column;gap:clamp(22px,3.8vw,40px);}\n";
  html += ".panel{background:rgba(255,255,255,0.08);border:1px solid rgba(255,255,255,0.16);border-radius:clamp(20px,3vw,28px);padding:clamp(22px,4.2vw,48px);display:flex;flex-direction:column;gap:clamp(18px,3vw,32px);box-shadow:0 26px 52px rgba(0,0,0,0.35);}\n";
  html += ".panel.main{background:#ffffff;color:#0d0d0d;gap:clamp(22px,4vw,40px);}\n";
  html += ".panel-header{display:flex;justify-content:space-between;align-items:center;gap:16px;flex-wrap:wrap;font-size:clamp(12px,2.1vw,18px);text-transform:uppercase;letter-spacing:0.3em;color:rgba(255,255,255,0.65);}\n";
  html += ".panel.main .panel-header{color:rgba(10,10,10,0.6);}\n";
  html += ".panel-title{font-weight:700;letter-spacing:0.36em;color:#ffffff;}\n";
  html += ".panel.main .panel-title{color:#0d0d0d;}\n";
  html += ".panel-meta{font-weight:700;letter-spacing:0.22em;color:#ff2f2f;}\n";
  html += ".metrics{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:clamp(14px,2vw,24px);}\n";
  html += ".metric{display:flex;flex-direction:column;gap:6px;align-items:flex-start;}\n";
  html += ".metric span{font-size:11px;letter-spacing:0.32em;text-transform:uppercase;color:rgba(255,255,255,0.55);white-space:nowrap;}\n";
  html += ".metric strong{font-size:clamp(18px,4.2vw,32px);letter-spacing:0.08em;overflow-wrap:anywhere;word-break:break-word;color:#ffffff;}\n";
  html += ".panel.main .metric span{color:rgba(10,10,10,0.55);}\n";
  html += ".panel.main .metric strong{color:#0a0a0a;}\n";
  html += ".message-shell{border-radius:clamp(18px,3vw,26px);padding:clamp(20px,4.8vw,34px);background:linear-gradient(135deg,rgba(246,246,246,0.95) 0%,rgba(255,255,255,0.92) 100%);box-shadow:inset 0 0 0 1px rgba(0,0,0,0.05);display:flex;}\n";
  html += ".message{min-height:clamp(220px,32vh,340px);width:100%;font-size:clamp(22px,5vw,46px);font-weight:700;line-height:1.36;letter-spacing:0.18em;text-transform:uppercase;white-space:pre-wrap;word-break:break-word;color:#0a0a0a;}\n";
  html += ".panel.main .message{background:transparent;}\n";
  html += ".history-list{display:flex;flex-direction:column;gap:16px;max-height:clamp(260px,42vh,420px);overflow:auto;padding-right:4px;}\n";
  html += ".history-item{padding:16px 18px;border-radius:18px;background:rgba(0,0,0,0.18);display:flex;flex-direction:column;gap:6px;}\n";
  html += ".history-item time{font-size:11px;letter-spacing:0.28em;text-transform:uppercase;color:rgba(255,255,255,0.48);}\n";
  html += ".history-item p{margin:0;font-size:clamp(14px,3vw,24px);letter-spacing:0.12em;text-transform:uppercase;word-break:break-word;}\n";
  html += ".history-empty{text-transform:uppercase;letter-spacing:0.32em;opacity:0.5;}\n";
  html += ".settings-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:clamp(16px,2.6vw,26px);}\n";
  html += ".setting{display:flex;flex-direction:column;gap:10px;font-size:12px;text-transform:uppercase;letter-spacing:0.28em;}\n";
  html += ".setting label{color:rgba(255,255,255,0.6);}\n";
  html += ".panel.main .setting label{color:rgba(10,10,10,0.55);}\n";
  html += ".setting input[type=number]{border-radius:14px;border:1px solid rgba(255,255,255,0.25);padding:12px 16px;font-size:16px;background:rgba(0,0,0,0.45);color:#ffffff;}\n";
  html += ".panel.main .setting input[type=number]{background:rgba(245,245,245,0.9);color:#0b0b0b;border-color:rgba(0,0,0,0.15);}\n";
  html += ".toggle{display:flex;align-items:center;gap:12px;}\n";
  html += ".toggle input{width:18px;height:18px;cursor:pointer;}\n";
  html += ".footer{display:flex;flex-wrap:wrap;gap:clamp(12px,2.6vw,24px);font-size:clamp(10px,1.8vw,14px);letter-spacing:0.32em;text-transform:uppercase;color:rgba(255,255,255,0.7);}\n";
  html += ".footer span{white-space:nowrap;}\n";
  html += ".modal{position:fixed;inset:0;display:flex;align-items:center;justify-content:center;padding:5vw;transition:opacity 0.25s ease,visibility 0.25s ease;z-index:40;}\n";
  html += ".modal.is-hidden{opacity:0;visibility:hidden;pointer-events:none;}\n";
  html += ".modal::before{content:'';position:absolute;inset:0;background:rgba(0,0,0,0.75);backdrop-filter:blur(8px);}\n";
  html += ".modal-card{position:relative;max-width:420px;width:100%;background:rgba(12,12,12,0.92);border:1px solid rgba(255,255,255,0.2);border-radius:22px;padding:32px;box-shadow:0 30px 70px rgba(0,0,0,0.5);display:flex;flex-direction:column;gap:20px;text-align:left;}\n";
  html += ".modal-card h2{margin:0;font-size:26px;letter-spacing:0.24em;text-transform:uppercase;}\n";
  html += ".modal-card p{margin:0;font-size:15px;letter-spacing:0.12em;color:rgba(255,255,255,0.7);line-height:1.6;}\n";
  html += ".modal-actions{display:flex;gap:12px;flex-wrap:wrap;}\n";
  html += "@media (max-width:720px){.stack{gap:clamp(18px,6vw,32px);}.shell{padding:clamp(32px,11vw,56px);}.actions{width:100%;justify-content:flex-start;}.modal-card{padding:26px;}}\n";
  html += "</style></head><body data-seq=\"";
  html += String(messageSequence);
  html += "\" data-history-total=\"";
  html += String(historySize);
  html += "\"><div class=\"shell\"><header class=\"hero\"><div class=\"hero-top\"><span class=\"tag\">ESP32 / WIFI</span><div class=\"actions\"><button class=\"btn primary\" id=\"speak\">ОЗВУЧИТЬ</button><button class=\"btn\" id=\"export\">ЭКСПОРТ CSV</button></div></div><h1>SKATCH<span>RECIEVER</span></h1><p class=\"hero-sub\">коды света · умный декодер сигнала</p></header><div class=\"stack\"><section class=\"panel main\"><div class=\"panel-header\"><span class=\"panel-title\">ПОТОК</span><span class=\"panel-meta\" id=\"status\">";
  html += lastTimestamp;
  html += "</span></div><div class=\"message-shell\"><div class=\"message\" id=\"message\">";
  html += escapedMessage;
  html += "</div></div><div class=\"metrics\"><div class=\"metric\"><span>СЕТЬ</span><strong>";
  html += AP_SSID;
  html += "</strong></div><div class=\"metric\"><span>ВСЕГО</span><strong id=\"stat-total\">";
  html += String(totalMessages);
  html += "</strong></div><div class=\"metric\"><span>МАКС ДЛИНА</span><strong id=\"stat-longest\">";
  html += String(longestMessageLength);
  html += "</strong></div><div class=\"metric\"><span>ПОСЛЕДНЯЯ</span><strong id=\"stat-last\">";
  html += String(lastMessageLength);
  html += "</strong></div><div class=\"metric\"><span>ПОРОГ</span><strong id=\"stat-threshold\">";
  html += String(dev.threshold());
  html += "</strong></div><div class=\"metric\"><span>БИТ / МС</span><strong id=\"stat-bit\">";
  html += String(dev.bitDuration());
  html += "</strong></div><div class=\"metric\"><span>АПТАЙМ</span><strong id=\"stat-uptime\">";
  html += uptime;
  html += "</strong></div></div>";
  html += "</section><section class=\"panel\"><div class=\"panel-header\"><span class=\"panel-title\">ИСТОРИЯ</span><span class=\"panel-meta\" id=\"history-count\">";
  html += historyCountLabel;
  html += "</span></div><div class=\"history-list\" id=\"history\">";
  html += historyMarkup;
  html += "</div></section><section class=\"panel\"><div class=\"panel-header\"><span class=\"panel-title\">НАСТРОЙКИ</span><span class=\"panel-meta\">УПРАВЛЕНИЕ</span></div><form id=\"settings-form\" class=\"settings-grid\"><div class=\"setting\"><label for=\"refresh\">ИНТЕРВАЛ ОБНОВЛЕНИЯ (МС)</label><input type=\"number\" id=\"refresh\" name=\"refresh\" min=\"500\" max=\"10000\" step=\"100\" value=\"";
  html += String(uiSettings.refreshIntervalMs);
  html += "\"></div><div class=\"setting\"><label for=\"historyLimit\">ПОСЛЕДНИЕ СООБЩЕНИЯ</label><input type=\"number\" id=\"historyLimit\" name=\"historyLimit\" min=\"1\" max=\"20\" value=\"";
  html += String(uiSettings.historyLimit);
  html += "\"></div><div class=\"setting\"><label>АВТООЗВУЧКА</label><div class=\"toggle\"><input type=\"checkbox\" id=\"autoSpeak\" name=\"autoSpeak\"";
  html += autoSpeakAttr;
  html += "></div></div><div class=\"setting\"><label>АВТОПРОКРУТКА</label><div class=\"toggle\"><input type=\"checkbox\" id=\"autoScroll\" name=\"autoScroll\"";
  html += autoScrollAttr;
  html += "></div></div><div class=\"setting\"><button class=\"btn primary\" type=\"submit\">СОХРАНИТЬ</button></div></form></section></div><footer class=\"footer\"><span>ЦВЕТ · КРАСНЫЙ ЧЁРНЫЙ БЕЛЫЙ</span><span>SKATCH РЕЦЕЙВЕР</span><span>SKATCH 2025</span></footer></div><div class=\"modal is-hidden\" id=\"speech-modal\" aria-hidden=\"true\"><div class=\"modal-card\"><h2>Включить озвучку?</h2><p>Браузер может проговаривать входящие сообщения в реальном времени. Включить озвучивание прямо сейчас?</p><div class=\"modal-actions\"><button class=\"btn primary\" id=\"speech-yes\">Да, озвучивать</button><button class=\"btn\" id=\"speech-no\">Нет</button></div></div></div><script>\n";
  html += "const body=document.body;const statusEl=document.getElementById('status');const msgEl=document.getElementById('message');const histEl=document.getElementById('history');const histCount=document.getElementById('history-count');const totalEl=document.getElementById('stat-total');const longestEl=document.getElementById('stat-longest');const lastEl=document.getElementById('stat-last');const thresholdEl=document.getElementById('stat-threshold');const bitEl=document.getElementById('stat-bit');const uptimeEl=document.getElementById('stat-uptime');const form=document.getElementById('settings-form');const exportBtn=document.getElementById('export');const speakBtn=document.getElementById('speak');const autoSpeak=document.getElementById('autoSpeak');const autoScroll=document.getElementById('autoScroll');const historyLimit=document.getElementById('historyLimit');const refreshInput=document.getElementById('refresh');const modal=document.getElementById('speech-modal');const speechYes=document.getElementById('speech-yes');const speechNo=document.getElementById('speech-no');let refreshTimer=null;let uptimeTimer=null;let uptimeBaseMs=0;let uptimeSyncTs=0;let speechEnabled=autoSpeak.checked;let lastSequence=Number(body.getAttribute('data-seq'))||0;const supportsSpeech='speechSynthesis'in window;\n";
  html += "function updateSpeakButton(){speakBtn.textContent=speechEnabled?'ОЗВУЧКА ВКЛ':'ОЗВУЧИТЬ';speakBtn.classList.toggle('toggle-active',speechEnabled);}\n";
  html += "function formatDuration(ms){const totalSeconds=Math.max(0,Math.floor(ms/1000));const hours=String(Math.floor(totalSeconds/3600)%24).padStart(2,'0');const minutes=String(Math.floor(totalSeconds/60)%60).padStart(2,'0');const seconds=String(totalSeconds%60).padStart(2,'0');return `${hours}:${minutes}:${seconds}`;}\n";
  html += "function updateUptimeDisplay(){if(!uptimeEl)return;const elapsed=Date.now()-uptimeSyncTs;const total=uptimeBaseMs+elapsed;uptimeEl.textContent=formatDuration(total);}\n";
  html += "function speak(text){if(!supportsSpeech||!text)return;const utter=new SpeechSynthesisUtterance(text);utter.lang='ru-RU';speechSynthesis.cancel();speechSynthesis.speak(utter);}\n";
  html += "function handleSpeakToggle(){if(!supportsSpeech)return;speechEnabled=!speechEnabled;if(!speechEnabled){speechSynthesis.cancel();}if(speechEnabled&&msgEl.textContent.trim()){speak(msgEl.textContent.trim());}updateSpeakButton();}\n";
  html += "function renderHistory(items,total){histEl.innerHTML='';if(!items.length){const empty=document.createElement('div');empty.className='history-empty';empty.textContent='ДАННЫХ ПОКА НЕТ';histEl.appendChild(empty);}else{items.forEach(item=>{const wrap=document.createElement('div');wrap.className='history-item';const time=document.createElement('time');time.textContent=item.timestamp;const txt=document.createElement('p');txt.textContent=item.message;wrap.append(time,txt);histEl.appendChild(wrap);});if(autoScroll.checked){histEl.scrollTop=histEl.scrollHeight;}}histCount.textContent=`${items.length} / ${total} ЗАПИСЕЙ`; }\n";
  html += "async function sendSettings(showStatus){const data=new URLSearchParams();data.set('refresh',refreshInput.value||'2000');data.set('historyLimit',historyLimit.value||'10');if(autoSpeak.checked){data.set('autoSpeak','on');}if(autoScroll.checked){data.set('autoScroll','on');}try{const res=await fetch('/settings',{method:'POST',body:data});if(res.ok){if(showStatus){statusEl.textContent='НАСТРОЙКИ ОБНОВЛЕНЫ';}if(refreshTimer){clearInterval(refreshTimer);startRefresh();}}else{throw new Error('bad');}}catch(err){if(showStatus){statusEl.textContent='ОШИБКА НАСТРОЕК';}}}\n";
  html += "async function refresh(){try{const res=await fetch(`/status?limit=${historyLimit.value||10}`);if(!res.ok)throw new Error('bad');const data=await res.json();const text=data.current.message||'--';msgEl.textContent=text;statusEl.textContent=data.current.timestamp&&data.current.timestamp!=='--'?`ОБНОВЛЕНО · ${data.current.timestamp}`:'ОЖИДАНИЕ СИГНАЛА';totalEl.textContent=data.counters.total;longestEl.textContent=data.counters.longest;lastEl.textContent=data.counters.lastLength;thresholdEl.textContent=data.counters.threshold;bitEl.textContent=data.counters.bitMs;const uptimeMs=Number(data.counters.uptimeMs||0);if(!Number.isNaN(uptimeMs)){uptimeBaseMs=uptimeMs;uptimeSyncTs=Date.now();updateUptimeDisplay();if(!uptimeTimer){uptimeTimer=setInterval(updateUptimeDisplay,1000);}}else{if(uptimeTimer){clearInterval(uptimeTimer);uptimeTimer=null;}uptimeEl.textContent=data.counters.uptime||'--';}renderHistory(data.history,data.historyTotal);if((autoSpeak.checked||speechEnabled)&&data.current.sequence&&data.current.sequence!==lastSequence&&text&&text!=='--'){speak(text);}lastSequence=data.current.sequence;}catch(err){statusEl.textContent='СВЯЗЬ ПОТЕРЯНА';}}\n";
  html += "function startRefresh(){refresh();const interval=parseInt(refreshInput.value,10)||2000;refreshTimer=setInterval(refresh,interval);}\n";
  html += "function bootstrapSpeechPrompt(){updateSpeakButton();if(!supportsSpeech){speakBtn.classList.add('disabled');speakBtn.disabled=true;modal.remove();return;}if(autoSpeak.checked){speechEnabled=true;updateSpeakButton();return;}modal.classList.remove('is-hidden');modal.setAttribute('aria-hidden','false');speechYes.addEventListener('click',async()=>{speechEnabled=true;autoSpeak.checked=true;updateSpeakButton();modal.classList.add('is-hidden');modal.setAttribute('aria-hidden','true');if(msgEl.textContent.trim()){speak(msgEl.textContent.trim());}await sendSettings(false);});speechNo.addEventListener('click',()=>{speechEnabled=false;autoSpeak.checked=false;updateSpeakButton();modal.classList.add('is-hidden');modal.setAttribute('aria-hidden','true');});}\n";
  html += "speakBtn.addEventListener('click',e=>{e.preventDefault();handleSpeakToggle();});exportBtn.addEventListener('click',()=>{fetch('/export').then(res=>res.blob()).then(blob=>{const url=URL.createObjectURL(blob);const a=document.createElement('a');a.href=url;a.download='skatch-history.csv';a.click();URL.revokeObjectURL(url);}).catch(()=>{});});autoSpeak.addEventListener('change',()=>{speechEnabled=autoSpeak.checked;if(!speechEnabled&&supportsSpeech){speechSynthesis.cancel();}if(speechEnabled&&supportsSpeech&&msgEl.textContent.trim()){speak(msgEl.textContent.trim());}updateSpeakButton();});form.addEventListener('submit',async e=>{e.preventDefault();await sendSettings(true);});bootstrapSpeechPrompt();startRefresh();updateSpeakButton();</script></body></html>";

  return html;
}


void handleRoot() {
  server.send(200, "text/html; charset=utf-8", buildPage());
}

void handleMessage() {
  server.send(200, "text/plain; charset=utf-8", lastMessage);
}

void handleStatus() {
  size_t limit = uiSettings.historyLimit;
  if (server.hasArg("limit")) {
    const long parsed = server.arg("limit").toInt();
    if (parsed > 0) {
      limit = static_cast<size_t>(parsed);
    }
  }

  server.send(200, "application/json; charset=utf-8", buildStatusJson(limit));
}

void handleSettingsGet() {
  server.send(200, "application/json; charset=utf-8", buildSettingsJson());
}

void handleSettingsPost() {
  if (server.hasArg("refresh")) {
    unsigned long value = static_cast<unsigned long>(server.arg("refresh").toInt());
    if (value < 500UL) {
      value = 500UL;
    } else if (value > 10000UL) {
      value = 10000UL;
    }
    uiSettings.refreshIntervalMs = value;
  }

  if (server.hasArg("historyLimit")) {
    long value = server.arg("historyLimit").toInt();
    if (value < 1) {
      value = 1;
    }
    if (value > static_cast<long>(HISTORY_CAPACITY)) {
      value = static_cast<long>(HISTORY_CAPACITY);
    }
    uiSettings.historyLimit = static_cast<size_t>(value);
  }

  uiSettings.autoSpeak = server.hasArg("autoSpeak");
  uiSettings.autoScroll = server.hasArg("autoScroll");

  server.send(200, "application/json; charset=utf-8", buildSettingsJson());
}

void handleExport() {
  server.send(200, "text/csv; charset=utf-8", buildCsvExport());
}

void handleNotFound() {
  server.send(404, "text/plain; charset=utf-8", F("404\nСТРАНИЦА НЕ НАЙДЕНА"));
}

void setup() {
  Serial.begin(115200);
  delay(2000);

  Serial.println(F("--- ESP32 LED receiver ready ---"));
  dev.setThreshold(THRESHOLD);
  Serial.print(F("Threshold: "));
  Serial.println(dev.threshold());
  Serial.print(F("Bit duration (ms): "));
  Serial.println(dev.bitDuration());

  memset(frameBuffer, 0, sizeof(frameBuffer));
  lastSignalMillis = millis();
  lastMessageLength = 0;

  WiFi.mode(WIFI_AP);
  if (WiFi.softAP(AP_SSID, AP_PASSWORD)) {
    Serial.print(F("Access Point started. SSID: "));
    Serial.print(AP_SSID);
    Serial.print(F(" | IP: "));
    Serial.println(WiFi.softAPIP());
  } else {
    Serial.println(F("Failed to start Access Point"));
  }

  server.on("/", handleRoot);
  server.on("/message", HTTP_GET, handleMessage);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/settings", HTTP_GET, handleSettingsGet);
  server.on("/settings", HTTP_POST, handleSettingsPost);
  server.on("/export", HTTP_GET, handleExport);
  server.onNotFound(handleNotFound);
  server.begin();
}

void loop() {
  serviceHttp();

  String received;
  uint16_t payloadLength = 0;
  if (fetchMessage(received, payloadLength)) {
    Serial.print(F("RX: "));
    Serial.println(received);
    Serial.print(F("Payload bytes: "));
    Serial.println(payloadLength);

    String normalized = received.length() ? received : String(F("--"));
    lastMessage = normalized;
    lastMessageLength = static_cast<unsigned long>(payloadLength);
    lastMessageMillis = millis();
    if (lastMessageLength > longestMessageLength) {
      longestMessageLength = lastMessageLength;
    }
    ++totalMessages;
    ++messageSequence;
    addHistoryEntry(lastMessage);
  } else {
    delay(1);
  }

  serviceHttp();
}

#else

constexpr int TX_PIN = -1;
constexpr int RX_PIN = 34;
constexpr unsigned long BIT_DURATION_MS = 1000;
constexpr uint16_t THRESHOLD = 1000;
constexpr int CALIBRATE_STEP_MS = 50;

LedIntr dev(&adapter, TX_PIN, RX_PIN, BIT_DURATION_MS);

int currentValue = 0;
int previousValue = 0;
bool isChanged = false;

void calibrate() {
  while (true) {
    previousValue = currentValue;
    int raw = dev.receiveBitRaw(CALIBRATE_STEP_MS);
    currentValue = raw;
    Serial.println(raw);

    isChanged = (currentValue - previousValue) >= static_cast<int>(THRESHOLD);
    if (isChanged) {
      break;
    }
  }
}

// void loop() {
//   calibrate();

//   uint16_t data = 0;
//   Serial.println(F("Receiving 16 bits..."));

//   // Читаем 16 бит
//   for (int i = 0; i < 16; i++) {
//     uint8_t bit = dev.receiveBit();
//     data = (data << 1) | (bit & 1);
//     Serial.print(bit);
//   }

//   Serial.println();

//   // Разбиваем на два байта (старший и младший)
//   uint8_t highByte = (data >> 8) & 0xFF;
//   uint8_t lowByte = data & 0xFF;

//   Serial.print(F("High byte: "));
//   Serial.println(highByte, BIN);
//   Serial.print(F("Low byte: "));
//   Serial.println(lowByte, BIN);

//   // Преобразуем в символы
//   char text[3];
//   text[0] = (char)highByte;
//   text[1] = (char)lowByte;
//   text[2] = '\0';

//   Serial.print(F("Decoded text: "));
//   Serial.println(text);
//   Serial.println(F("-------------------"));
// }

// void loop() {
//   calibrate();

//   uint8_t data = 0;
//   Serial.println(F("Receiving 8 bits..."));

//   // Считываем 8 бит
//   for (int i = 0; i < 8; i++) {
//     uint8_t bit = dev.receiveBit();
//     data = (data << 1) | (bit & 1);
//     Serial.print(bit);
//   }

//   Serial.println();

//   // Преобразуем в символ
//   char ch = (char)data;

//   Serial.print(F("Byte (BIN): "));
//   Serial.println(data, BIN);
//   Serial.print(F("Byte (DEC): "));
//   Serial.println(data);
//   Serial.print(F("Character: "));
//   if (isprint(ch)) Serial.println(ch);
//   else Serial.println(F("(non-printable)"));

//   Serial.println(F("-------------------"));
// }

#endif
