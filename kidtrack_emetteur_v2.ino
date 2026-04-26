/*
 * ============================================================
 *  KidTrack — Émetteur v2
 *  XIAO ESP32C3 + NEO-6M GPS + SIM800L GPRS
 *  Avec enregistrement automatique et code d'accès
 * ============================================================
 *
 *  CONNEXIONS :
 *    GPS TX  → D7 (GPIO20)   GPS RX  → D6 (GPIO21)
 *    SIM TX  → D4 (GPIO6)    SIM RX  → D5 (GPIO7)
 *    GPS/SIM VCC → 3.3V/4.2V  GND → GND commun
 *
 *  BIBLIOTHÈQUES : TinyGPSPlus, ArduinoJson
 * ============================================================
 */

#include <HardwareSerial.h>
#include <TinyGPSPlus.h>
#include <ArduinoJson.h>

// ── À CONFIGURER ─────────────────────────────────────────────
const char* APN        = "internet";           // APN opérateur
const char* APN_USER   = "";
const char* APN_PASS   = "";
const char* SERVER     = "kidtrack.up.railway.app"; // ← Votre URL Railway
const int   PORT       = 80;
const char* DEVICE_ID  = "KIDTRACK_001";       // ID unique par appareil
const char* CHILD_NAME = "Amadou";             // Nom de l'enfant

// ── Intervalle d'envoi ────────────────────────────────────────
const unsigned long SEND_INTERVAL = 30000;     // 30 secondes

// ── Ports série ───────────────────────────────────────────────
HardwareSerial gpsSerial(1);
HardwareSerial simSerial(2);
TinyGPSPlus    gps;

// ── État ──────────────────────────────────────────────────────
bool   gprsConnected = false;
bool   registered    = false;
char   accessCode[16] = "";
unsigned long lastSendTime = 0;

// ─────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(1000);
  printBanner();

  gpsSerial.begin(9600, SERIAL_8N1, 20, 21);
  simSerial.begin(9600, SERIAL_8N1, 6, 7);
  delay(3000);

  gprsConnected = initGPRS();

  if (gprsConnected) {
    // Enregistrement auprès du serveur → reçoit le code d'accès
    registered = registerDevice();
    if (registered) {
      Serial.println("\n╔══════════════════════════════╗");
      Serial.printf( "║  CODE D'ACCÈS : %-12s  ║\n", accessCode);
      Serial.println("║  Donnez ce code au parent    ║");
      Serial.println("╚══════════════════════════════╝\n");
    }
  }
}

// ─────────────────────────────────────────────────────────────
void loop() {
  // Lecture GPS
  while (gpsSerial.available()) {
    gps.encode(gpsSerial.read());
  }

  unsigned long now = millis();
  if (now - lastSendTime >= SEND_INTERVAL) {
    lastSendTime = now;

    if (gps.location.isValid() && gps.location.age() < 5000) {
      float lat  = gps.location.lat();
      float lng  = gps.location.lng();
      float spd  = gps.speed.isValid()      ? gps.speed.kmph()      : 0;
      int   sats = gps.satellites.isValid() ? gps.satellites.value(): 0;

      Serial.printf("[GPS] %.6f, %.6f | %.1f km/h | %d sats\n", lat, lng, spd, sats);

      if (!gprsConnected) gprsConnected = initGPRS();

      if (gprsConnected) {
        sendLocation(lat, lng, spd, sats);
      }
    } else {
      Serial.printf("[GPS] Attente fix... (%d satellites)\n",
                    gps.satellites.isValid() ? gps.satellites.value() : 0);
    }
  }
}

// ─────────────────────────────────────────────────────────────
//  ENREGISTREMENT — obtient le code d'accès depuis le serveur
// ─────────────────────────────────────────────────────────────
bool registerDevice() {
  Serial.println("[REG] Enregistrement de l'appareil...");

  StaticJsonDocument<128> doc;
  doc["device_id"]   = DEVICE_ID;
  doc["child_name"]  = CHILD_NAME;
  String body;
  serializeJson(doc, body);

  String response = httpPost("/api/register", body);

  if (response.length() == 0) {
    Serial.println("[REG] Échec enregistrement");
    return false;
  }

  // Parser la réponse JSON pour extraire le code
  StaticJsonDocument<256> resp;
  DeserializationError err = deserializeJson(resp, response);
  if (err) {
    Serial.println("[REG] Erreur parsing JSON");
    return false;
  }

  if (resp["ok"] == true) {
    String code = resp["access_code"].as<String>();
    code.toCharArray(accessCode, sizeof(accessCode));
    Serial.printf("[REG] ✓ Code d'accès : %s\n", accessCode);
    return true;
  }

  return false;
}

// ─────────────────────────────────────────────────────────────
//  ENVOI POSITION
// ─────────────────────────────────────────────────────────────
void sendLocation(float lat, float lng, float speed, int sats) {
  StaticJsonDocument<256> doc;
  doc["device_id"]  = DEVICE_ID;
  doc["lat"]        = serialized(String(lat, 6));
  doc["lng"]        = serialized(String(lng, 6));
  doc["speed"]      = speed;
  doc["satellites"] = sats;
  doc["timestamp"]  = millis();

  String body;
  serializeJson(doc, body);

  String response = httpPost("/api/location", body);

  if (response.indexOf("\"ok\":true") != -1) {
    Serial.println("[HTTP] ✓ Position envoyée");
  } else {
    Serial.println("[HTTP] ✗ Erreur envoi");
    gprsConnected = false;
  }
}

// ─────────────────────────────────────────────────────────────
//  HTTP POST générique → retourne le corps de la réponse
// ─────────────────────────────────────────────────────────────
String httpPost(const char* endpoint, String& body) {
  String startCmd = "AT+CIPSTART=\"TCP\",\"" + String(SERVER) +
                    "\"," + String(PORT);
  if (!sendAT(startCmd.c_str(), "CONNECT", 10000)) {
    gprsConnected = false;
    return "";
  }
  delay(500);

  String request =
    "POST " + String(endpoint) + " HTTP/1.1\r\n"
    "Host: " + String(SERVER) + "\r\n"
    "Content-Type: application/json\r\n"
    "Content-Length: " + String(body.length()) + "\r\n"
    "Connection: close\r\n\r\n" + body;

  simSerial.println("AT+CIPSEND=" + String(request.length()));
  delay(1000);

  String result = "";
  if (simSerial.find(">")) {
    simSerial.print(request);
    delay(4000);
    result = simSerial.readString();
    // Extraire le corps JSON (après \r\n\r\n)
    int idx = result.indexOf("\r\n\r\n");
    if (idx != -1) result = result.substring(idx + 4);
    result.trim();
  }

  sendAT("AT+CIPCLOSE", "CLOSE OK", 3000);
  return result;
}

// ─────────────────────────────────────────────────────────────
//  INIT GPRS
// ─────────────────────────────────────────────────────────────
bool initGPRS() {
  Serial.println("[GPRS] Initialisation...");

  if (!sendAT("AT", "OK", 2000))      return false;
  sendAT("ATE0", "OK", 1000);
  if (!sendAT("AT+CPIN?", "READY", 3000)) return false;

  for (int i = 0; i < 10; i++) {
    if (sendAT("AT+CREG?", "+CREG: 0,1", 2000) ||
        sendAT("AT+CREG?", "+CREG: 0,5", 2000)) break;
    delay(3000);
  }

  sendAT("AT+CIPSHUT", "SHUT OK", 5000);
  sendAT("AT+CIPMUX=0", "OK", 2000);

  String apnCmd = "AT+CSTT=\"" + String(APN) + "\",\"" +
                  String(APN_USER) + "\",\"" + String(APN_PASS) + "\"";
  if (!sendAT(apnCmd.c_str(), "OK", 5000)) return false;
  if (!sendAT("AT+CIICR", "OK", 10000))   return false;

  simSerial.println("AT+CIFSR");
  delay(2000);
  String ip = simSerial.readString();
  Serial.println("[GPRS] IP : " + ip);

  return true;
}

// ─────────────────────────────────────────────────────────────
//  COMMANDE AT
// ─────────────────────────────────────────────────────────────
bool sendAT(const char* cmd, const char* expected, unsigned long timeout) {
  while (simSerial.available()) simSerial.read();
  simSerial.println(cmd);
  unsigned long start = millis();
  String resp = "";
  while (millis() - start < timeout) {
    while (simSerial.available()) resp += (char)simSerial.read();
    if (resp.indexOf(expected) != -1) return true;
    delay(10);
  }
  return false;
}

// ─────────────────────────────────────────────────────────────
void printBanner() {
  Serial.println("\n╔═══════════════════════════╗");
  Serial.println("║   KidTrack  Émetteur v2   ║");
  Serial.println("║   XIAO ESP32 + GPS + GPRS ║");
  Serial.println("╚═══════════════════════════╝\n");
}
