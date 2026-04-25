/*
  ESP32 Firebase Bridge for STM32 robot

  Flow downlink:
    Firebase /robots/<ROBOT_ID>/command -> ESP32 -> UART2 binary packet -> STM32

  Flow uplink:
    STM32 sends text line to ESP32 UART2:
      TEL,lat,lng,fix,sats,heading,speed
    ESP32 -> Firebase /robots/<ROBOT_ID>/current

  UART2 default pins:
    ESP32 GPIO17 TX2 -> STM32 RX
    ESP32 GPIO16 RX2 <- STM32 TX
    ESP32 GND       <-> STM32 GND
*/

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

const char* WIFI_SSID = "TEN_WIFI";
const char* WIFI_PASS = "MAT_KHAU_WIFI";

const char* FIREBASE_DB_URL = "https://fir-143ab-default-rtdb.firebaseio.com";
const char* ROBOT_ID = "robot01";

#define STM32_RX_PIN 16
#define STM32_TX_PIN 17
#define STM32_BAUD   115200

#define MAX_PACKET_BYTES 20000
#define COMMAND_POLL_MS 1500
#define STATUS_PUSH_MS  5000

WiFiClientSecure secureClient;
String stm32Line = "";
uint64_t lastSeq = 0;
uint32_t lastCommandPoll = 0;
uint32_t lastStatusPush = 0;

String fbBase()
{
  String base = String(FIREBASE_DB_URL);
  while (base.endsWith("/")) base.remove(base.length() - 1);
  return base;
}

String fbPath(String path)
{
  if (path.startsWith("/")) path.remove(0, 1);
  return fbBase() + "/" + path + ".json";
}

int httpGET(String url, String &body)
{
  HTTPClient http;
  http.setTimeout(8000);
  http.begin(secureClient, url);
  int code = http.GET();
  body = http.getString();
  http.end();
  return code;
}

int httpPUT(String url, const String &json)
{
  HTTPClient http;
  http.setTimeout(8000);
  http.begin(secureClient, url);
  http.addHeader("Content-Type", "application/json");
  int code = http.PUT(json);
  http.end();
  return code;
}

String jsonEscape(const String &s)
{
  String out = "";
  for (size_t i = 0; i < s.length(); i++)
  {
    char c = s[i];
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else out += c;
  }
  return out;
}

void pushStatus(const String &state, const String &message)
{
  String url = fbPath("robots/" + String(ROBOT_ID) + "/status");
  String json = "{";
  json += "\"online\":true,";
  json += "\"state\":\"" + jsonEscape(state) + "\",";
  json += "\"message\":\"" + jsonEscape(message) + "\",";
  json += "\"last_seq\":" + String((unsigned long long)lastSeq) + ",";
  json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
  json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
  json += "\"updated_ms\":" + String(millis());
  json += "}";
  int code = httpPUT(url, json);
  Serial.print("Status PUT code: ");
  Serial.println(code);
}

int hexNibble(char c)
{
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool hexToBytes(const String &hex, uint8_t *out, size_t maxLen, size_t *outLen)
{
  String h = hex;
  h.trim();
  h.replace(" ", "");
  h.replace("\n", "");
  h.replace("\r", "");

  if (h.length() % 2 != 0) return false;
  size_t byteLen = h.length() / 2;
  if (byteLen > maxLen) return false;

  for (size_t i = 0; i < byteLen; i++)
  {
    int hi = hexNibble(h[2 * i]);
    int lo = hexNibble(h[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }

  *outLen = byteLen;
  return true;
}

bool checkPacket(const uint8_t *buf, size_t len, String &err)
{
  if (len < 7)
  {
    err = "packet too short";
    return false;
  }

  if (buf[0] != 0xAA || buf[1] != 0x55)
  {
    err = "bad header";
    return false;
  }

  if (buf[len - 2] != 0xFF || buf[len - 1] != 0xFE)
  {
    err = "bad tail";
    return false;
  }

  uint16_t n = ((uint16_t)buf[2] << 8) | buf[3];
  size_t expectedLen = 7 + ((size_t)n * 14);

  if (len != expectedLen)
  {
    err = "bad length, expected=" + String(expectedLen) + ", got=" + String(len);
    return false;
  }

  uint8_t chk = 0;
  for (size_t i = 2; i < len - 3; i++) chk ^= buf[i];

  if (chk != buf[len - 3])
  {
    err = "bad checksum";
    return false;
  }

  return true;
}

String extractJsonString(const String &json, const String &key)
{
  String pat = "\"" + key + "\"";
  int k = json.indexOf(pat);
  if (k < 0) return "";
  int colon = json.indexOf(':', k + pat.length());
  if (colon < 0) return "";
  int q1 = json.indexOf('"', colon + 1);
  if (q1 < 0) return "";
  int q2 = json.indexOf('"', q1 + 1);
  if (q2 < 0) return "";
  return json.substring(q1 + 1, q2);
}

uint64_t extractJsonUInt64(const String &json, const String &key)
{
  String pat = "\"" + key + "\"";
  int k = json.indexOf(pat);
  if (k < 0) return 0;
  int colon = json.indexOf(':', k + pat.length());
  if (colon < 0) return 0;
  int i = colon + 1;
  while (i < json.length() && (json[i] == ' ' || json[i] == '\t')) i++;
  uint64_t val = 0;
  while (i < json.length() && json[i] >= '0' && json[i] <= '9')
  {
    val = val * 10 + (uint64_t)(json[i] - '0');
    i++;
  }
  return val;
}

void checkFirebaseCommand()
{
  if (millis() - lastCommandPoll < COMMAND_POLL_MS) return;
  lastCommandPoll = millis();

  if (WiFi.status() != WL_CONNECTED) return;

  String body;
  String url = fbPath("robots/" + String(ROBOT_ID) + "/command");
  int code = httpGET(url, body);

  if (code != 200)
  {
    Serial.print("Command GET failed: ");
    Serial.println(code);
    return;
  }

  if (body == "null" || body.length() < 10) return;

  uint64_t seq = extractJsonUInt64(body, "seq");
  if (seq == 0 || seq == lastSeq) return;

  String hex = extractJsonString(body, "packet_hex");
  if (hex.length() == 0)
  {
    pushStatus("error", "command has no packet_hex");
    return;
  }

  static uint8_t packet[MAX_PACKET_BYTES];
  size_t packetLen = 0;

  if (!hexToBytes(hex, packet, sizeof(packet), &packetLen))
  {
    pushStatus("error", "hex decode failed or packet too large");
    return;
  }

  String err;
  if (!checkPacket(packet, packetLen, err))
  {
    pushStatus("error", err);
    return;
  }

  uint16_t pointCount = ((uint16_t)packet[2] << 8) | packet[3];

  Serial.print("New Firebase command seq=");
  Serial.print((unsigned long long)seq);
  Serial.print(", points=");
  Serial.print(pointCount);
  Serial.print(", bytes=");
  Serial.println(packetLen);

  Serial2.write(packet, packetLen);
  Serial2.flush();

  lastSeq = seq;
  pushStatus("sent_to_stm32", "Packet OK, points=" + String(pointCount) + ", bytes=" + String(packetLen));
}

void uploadCurrentGpsToFirebase(double lat, double lng, int fix, int sats, double heading, double speed)
{
  if (WiFi.status() != WL_CONNECTED) return;

  String url = fbPath("robots/" + String(ROBOT_ID) + "/current");
  String json = "{";
  json += "\"lat\":" + String(lat, 7) + ",";
  json += "\"lng\":" + String(lng, 7) + ",";
  json += "\"fix\":" + String(fix) + ",";
  json += "\"sats\":" + String(sats) + ",";
  json += "\"heading\":" + String(heading, 1) + ",";
  json += "\"speed\":" + String(speed, 2) + ",";
  json += "\"source\":\"stm32-uart\",";
  json += "\"updated_ms\":" + String(millis());
  json += "}";

  int code = httpPUT(url, json);
  Serial.print("Current GPS PUT code: ");
  Serial.println(code);
}

void processStm32Line(String line)
{
  line.trim();
  if (line.length() == 0) return;

  Serial.print("STM32: ");
  Serial.println(line);

  if (!line.startsWith("TEL,"))
  {
    if (line.startsWith("ACK")) pushStatus("stm32_ack", line);
    else if (line.startsWith("NACK")) pushStatus("stm32_nack", line);
    return;
  }

  char buf[220];
  line.toCharArray(buf, sizeof(buf));

  char *tok = strtok(buf, ","); // TEL
  tok = strtok(NULL, ","); if (!tok) return; double lat = atof(tok);
  tok = strtok(NULL, ","); if (!tok) return; double lng = atof(tok);
  tok = strtok(NULL, ","); if (!tok) return; int fix = atoi(tok);
  tok = strtok(NULL, ","); if (!tok) return; int sats = atoi(tok);
  tok = strtok(NULL, ","); if (!tok) return; double heading = atof(tok);
  tok = strtok(NULL, ","); if (!tok) return; double speed = atof(tok);

  uploadCurrentGpsToFirebase(lat, lng, fix, sats, heading, speed);
}

void handleStm32Uart()
{
  while (Serial2.available())
  {
    char c = (char)Serial2.read();
    if (c == '\n')
    {
      processStm32Line(stm32Line);
      stm32Line = "";
    }
    else if (c != '\r')
    {
      if (stm32Line.length() < 200) stm32Line += c;
      else stm32Line = "";
    }
  }
}

void ensureWiFi()
{
  if (WiFi.status() == WL_CONNECTED) return;

  Serial.print("Connecting WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000)
  {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED)
  {
    Serial.print("WiFi connected, IP: ");
    Serial.println(WiFi.localIP());
    pushStatus("online", "ESP32 connected to WiFi");
  }
  else
  {
    Serial.println("WiFi connect failed");
  }
}

void setup()
{
  Serial.begin(115200);
  delay(500);

  Serial2.begin(STM32_BAUD, SERIAL_8N1, STM32_RX_PIN, STM32_TX_PIN);

  secureClient.setInsecure(); // Test mode. For production, install Firebase TLS root CA.

  Serial.println("ESP32 Firebase Bridge starting...");
  Serial.print("Firebase: ");
  Serial.println(FIREBASE_DB_URL);
  Serial.print("Robot ID: ");
  Serial.println(ROBOT_ID);

  WiFi.mode(WIFI_STA);
  ensureWiFi();
}

void loop()
{
  ensureWiFi();
  checkFirebaseCommand();
  handleStm32Uart();

  if (WiFi.status() == WL_CONNECTED && millis() - lastStatusPush > STATUS_PUSH_MS)
  {
    lastStatusPush = millis();
    pushStatus("online", "ESP32 alive");
  }
}
