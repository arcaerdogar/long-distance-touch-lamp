#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <WiFiClientSecure.h>
#include "../include/env_config.h"

// ============================================================================
// KONFIGÜRASYON
// ============================================================================

// WiFi Ayarları
const char* WIFI_SSID = ENV_WIFI_SSID;
const char* WIFI_PASSWORD = ENV_WIFI_PASSWORD;

// MQTT Ayarları (HiveMQ Cloud - SSL/TLS)
const char* MQTT_SERVER = ENV_MQTT_SERVER;
const int MQTT_PORT = ENV_MQTT_PORT;
const char* MQTT_USER = ENV_MQTT_USER;
const char* MQTT_PASS = ENV_MQTT_PASS;
const char* MQTT_CLIENT_ID = ENV_MQTT_CLIENT_ID;
const char* MQTT_TOPIC_CONTROL = ENV_MQTT_TOPIC_CONTROL;

// GPIO Ayarları
const int GPIO_PWM_LED = 18;                    // LED PWM pini (5kHz, 8-bit)
const int GPIO_TOUCH_INPUT = 27;                // Dokunma sensörü dijital giriş

// PWM Ayarları
const int PWM_FREQUENCY = 5000;                 // 5kHz
const int PWM_RESOLUTION_BITS = 8;              // 8-bit (0-255)
const int PWM_CHANNEL = 0;                      // LEDC Channel 0

// Parlaklık Değerleri
const int BRIGHTNESS_OFF = 0;                   // %0
const int BRIGHTNESS_MIN = 20;                  // PWM minimum (LED sönmeme eşiği - deneyerek ayarla)
const int BRIGHTNESS_STARTUP = 51;              // %20 (daha belirgin efekt için düşük)
const int BRIGHTNESS_MAX = 255;                 // %100

// Zaman Sabitleri
const unsigned long ANIMATION_HEARTBEAT_DURATION = 5000;    // 5 saniye
const unsigned long FADE_IN_DURATION = 1000;                // Fade-in 1 saniye
const unsigned long FADE_OUT_DURATION = 1000;               // Fade-out 2 saniye
const unsigned long FLASH_DURATION = 200;                   // 200ms flash
const unsigned long TOUCH_DEBOUNCE = 500;                   // Touch debounce (yarım saniye)
const unsigned long TOUCH_HISTORY_WINDOW = 5000;            // 5 saniye geçmiş tutuşunun penceresi
const unsigned long MQTT_RECONNECT_INTERVAL = 5000;         // MQTT reconnect
const unsigned long WIFI_RECONNECT_INTERVAL = 5000;         // WiFi reconnect

// ============================================================================
// GLOBAL DEĞİŞKENLER VE İLETİŞİM
// ============================================================================

WiFiClientSecure espClient;
PubSubClient mqttClient(espClient);

// WiFi & MQTT Durum Takibi
bool wifiConnected = false;
bool mqttConnected = false;
unsigned long lastMqttReconnectAttempt = 0;
unsigned long lastWiFiReconnectAttempt = 0;

// Touch Input Durum Takibi
bool touchPressed = false;
unsigned long lastTouchTime = (unsigned long)-TOUCH_DEBOUNCE;  // İlk dokunmayı hemen kabul et
unsigned long touchTimes[3] = {0, 0, 0};                       // Son 3 dokunmanın zamanları
int touchCount = 0;                                            // 5 saniye içinde kaç kere dokunuldu

// Lamba Durumu ve Animasyon
bool lampIsOn = false;                          // Lamba açık mı?
int currentBrightness = 0;
enum LampState {
  STATE_IDLE,           // Sabit parlaklıkta
  STATE_FLASH_WIFI,     // WiFi flash animasyonu
  STATE_FLASH_MQTT,     // MQTT flash animasyonu
  STATE_HEARTBEAT,      // Kalp atışı animasyonu
  STATE_FADE_ON,        // Açılırken fade (0 -> STARTUP)
  STATE_FADE_OFF        // Kapatılırken fade (STARTUP -> 0)
};
LampState lampState = STATE_IDLE;
unsigned long animationStartTime = 0;

// ============================================================================
// UTILITY FONKSİYONLAR
// ============================================================================

String getTimestamp() {
  char buffer[16];
  snprintf(buffer, sizeof(buffer), "%08lu", millis());
  return String(buffer);
}

void logSerial(const char* message) {
  Serial.printf("[%s] %s\n", getTimestamp().c_str(), message);
}

void logSerialF(const char* format, ...) {
  Serial.printf("[%s] ", getTimestamp().c_str());
  
  char buffer[256];
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  Serial.println(buffer);
}

// ============================================================================
// PWM VE PARLAKLYK KONTROLİ
// ============================================================================

/**
 * PWM modülünü başlatır (5kHz, 8-bit çözünürlük)
 * ESP32 LEDC API'sini kullan
 */
void lampPWM_Init() {
  // GPIO 18 için PWM kanalını yapılandır
  ledcSetup(PWM_CHANNEL, PWM_FREQUENCY, PWM_RESOLUTION_BITS);
  ledcAttachPin(GPIO_PWM_LED, PWM_CHANNEL);
  
  // İlk parlaklık değerini ayarla (0-255)
  ledcWrite(PWM_CHANNEL, BRIGHTNESS_OFF);
  
  logSerialF("[PWM] ✓ LEDC başlatıldı (Channel: %d, %dHz, %d-bit)", 
             PWM_CHANNEL, PWM_FREQUENCY, PWM_RESOLUTION_BITS);
}

/**
 * Direkt parlaklık değeri yazır (0-255)
 * @param brightness Parlaklık değeri (0 = kapalı, 255 = tam parlaklık)
 */
void lampPWM_SetBrightness(int brightness) {
  brightness = constrain(brightness, 0, 255);
  if (currentBrightness != brightness) {
    currentBrightness = brightness;
    ledcWrite(PWM_CHANNEL, brightness);
  }
}

/**
 * Mevcut parlaklık değerini döndürür
 */
int lampPWM_GetBrightness() {
  return currentBrightness;
}

// ============================================================================
// LAMBA ANIMASYON SİSTEMİ (Non-Blocking)
// ============================================================================

/**
 * Kalp atışı animasyonunu başlatır
 * Parlaklık: 128 -> 255 -> 128 (3 saniye)
 */
void lamp_StartHeartbeatAnimation() {
  lampState = STATE_HEARTBEAT;
  animationStartTime = millis();
  logSerial("[Lamp] ❤️  Kalp atışı animasyonu başladı (128->255->128, 3sn)");
}

/**
 * Lambayı açmak için fade animasyonu başlatır (0 -> BRIGHTNESS_STARTUP, 1 saniye)
 */
void lamp_StartFadeOn() {
  lampState = STATE_FADE_ON;
  animationStartTime = millis();
  logSerial("[Lamp] 🟢 Fade-in animasyonu başladı (0->STARTUP, 1sn)");
}

/**
 * Lambayı kapatmak için fade animasyonu başlatır (STARTUP -> 0, 1 saniye)
 */
void lamp_StartFadeOff() {
  lampState = STATE_FADE_OFF;
  animationStartTime = millis();
  logSerial("[Lamp] 🔴 Fade-out animasyonu başladı (STARTUP->0, 1sn)");
}

/**
 * WiFi bağlantı flash'ı başlatır (200ms)
 */
void lamp_StartWiFiFlash() {
  lampState = STATE_FLASH_WIFI;
  animationStartTime = millis();
  logSerial("[Lamp] 📡 WiFi flash animasyonu başladı (200ms)");
}

/**
 * MQTT bağlantı flash'ı başlatır (200ms)
 */
void lamp_StartMQTTFlash() {
  lampState = STATE_FLASH_MQTT;
  animationStartTime = millis();
  logSerial("[Lamp] 🌐 MQTT flash animasyonu başladı (200ms)");
}

/**
 * Animasyonları işler ve günceller (Non-blocking)
 * Her loop döngüsünde çağrılmalı
 */
void lamp_UpdateAnimation() {
  unsigned long elapsedTime = millis() - animationStartTime;

  switch (lampState) {
    
    case STATE_FADE_ON: {
      // Fade-in: 0 -> BRIGHTNESS_STARTUP (1 saniye)
      if (elapsedTime < FADE_IN_DURATION) {
        float progress = (float)elapsedTime / FADE_IN_DURATION;
        int brightness = (int)(progress * BRIGHTNESS_STARTUP);
        lampPWM_SetBrightness(brightness);
      } else {
        // Fade bitti, sabit parlaklıkta dur
        lampPWM_SetBrightness(BRIGHTNESS_STARTUP);
        lampState = STATE_IDLE;
      }
      break;
    }
    
    case STATE_FADE_OFF: {
      // Fade-out: BRIGHTNESS_STARTUP -> BRIGHTNESS_MIN (2 saniye), sonra direkt 0
      if (elapsedTime < FADE_OUT_DURATION) {
        // 2 saniye boyunca BRIGHTNESS_STARTUP (51) -> BRIGHTNESS_MIN (25) lineer
        float progress = (float)elapsedTime / FADE_OUT_DURATION;
        int brightness = (int)(BRIGHTNESS_STARTUP - (BRIGHTNESS_STARTUP - BRIGHTNESS_MIN) * progress);
        lampPWM_SetBrightness(brightness);
      } else {
        // 2 saniye tamamlandı, direkt 0'a çek
        lampPWM_SetBrightness(BRIGHTNESS_OFF);
        lampState = STATE_IDLE;
      }
      break;
    }
    
    case STATE_HEARTBEAT: {
      // Kalp atışı animasyonu
      // 0-1500ms: 128->255 (yukarı yönlü)
      // 1500-3000ms: 255->128 (aşağı yönlü)
      
      if (elapsedTime < ANIMATION_HEARTBEAT_DURATION) {
        int brightness;
        
        if (elapsedTime < ANIMATION_HEARTBEAT_DURATION / 2) {
          // Yukarı yönlü: 128 -> 255
          float progress = (float)elapsedTime / (ANIMATION_HEARTBEAT_DURATION / 2);
          brightness = BRIGHTNESS_STARTUP + (int)(progress * (BRIGHTNESS_MAX - BRIGHTNESS_STARTUP));
        } else {
          // Aşağı yönlü: 255 -> 128
          float progress = (float)(elapsedTime - ANIMATION_HEARTBEAT_DURATION / 2) / (ANIMATION_HEARTBEAT_DURATION / 2);
          brightness = BRIGHTNESS_MAX - (int)(progress * (BRIGHTNESS_MAX - BRIGHTNESS_STARTUP));
        }
        
        lampPWM_SetBrightness(brightness);
      } else {
        // Animasyon bitti, sabit değere dön
        if (lampIsOn) {
          lampPWM_SetBrightness(BRIGHTNESS_STARTUP);
        } else {
          lampPWM_SetBrightness(BRIGHTNESS_OFF);
        }
        lampState = STATE_IDLE;
      }
      break;
    }
    
    case STATE_FLASH_WIFI: {
      // WiFi flash: 0-100ms: full, 100-200ms: off
      if (elapsedTime < FLASH_DURATION) {
        if (elapsedTime < FLASH_DURATION / 2) {
          lampPWM_SetBrightness(BRIGHTNESS_MAX);
        } else {
          lampPWM_SetBrightness(BRIGHTNESS_OFF);
        }
      } else {
        // Flash bitti
        lampPWM_SetBrightness(BRIGHTNESS_STARTUP);
        lampState = STATE_IDLE;
      }
      break;
    }
    
    case STATE_FLASH_MQTT: {
      // MQTT flash: 0-100ms: full, 100-200ms: off
      if (elapsedTime < FLASH_DURATION) {
        if (elapsedTime < FLASH_DURATION / 2) {
          lampPWM_SetBrightness(BRIGHTNESS_MAX);
        } else {
          lampPWM_SetBrightness(BRIGHTNESS_OFF);
        }
      } else {
        // Flash bitti
        lampPWM_SetBrightness(BRIGHTNESS_STARTUP);
        lampState = STATE_IDLE;
      }
      break;
    }
    
    case STATE_IDLE:
    default: {
      // Sabit parlaklıkta (animasyon yapılmıyor)
      break;
    }
  }
}

// ============================================================================
// TOUCH INPUT MODÜLü
// ============================================================================

/**
 * Dokunma girişini başlatır
 * TTP223 push-pull çıkışa sahip (active driver) olduğu için INPUT kullan
 */
void touch_Init() {
  pinMode(GPIO_TOUCH_INPUT, INPUT);  // Pull-up yok - TTP223 zaten 0V/3.3V sürüyor
  delay(100);
  logSerialF("[Touch] ✓ GPIO %d INPUT olarak yapılandırıldı (TTP223 push-pull)", GPIO_TOUCH_INPUT);
  logSerial("[Touch] ℹ️  TTP223 modu - dokunma sensörüne dokunun...");
}

/**
 * Dokunmayı kontrol eder ve işler
 * Non-blocking, debounce kontrolü ile (1 saniye)
 * Son 5 saniye içinde 3 kere dokunulursa ON/OFF toggle
 * TTP223 standart: HIGH = dokundu, LOW = dokunulmadı (active HIGH)
 */
void touch_CheckAndHandle() {
  static unsigned long lastDebugTime = 0;
  int touchValue = digitalRead(GPIO_TOUCH_INPUT);
  
  // Her 500ms'de GPIO durumunu göster (debug)
  if (millis() - lastDebugTime > 500) {
    lastDebugTime = millis();
    logSerialF("[Touch] GPIO 27 = %d (%s), Debounce: %ldms", touchValue, touchValue == HIGH ? "HIGH/dokundu" : "LOW/boş", TOUCH_DEBOUNCE);
  }
  
  // TTP223: dokunduğunda HIGH veriyor
  bool pressed = (touchValue == HIGH);
  unsigned long now = millis();
  
  if (pressed && !touchPressed && (now - lastTouchTime > TOUCH_DEBOUNCE)) {
    touchPressed = true;
    lastTouchTime = now;
    
    logSerialF("[Touch] 👆 Dokunuş algılandı! (GPIO: %d, Debounce: %ldms)", touchValue, TOUCH_DEBOUNCE);
    
    // Dokunma tarihçesine ekle (shift + yeni değer)
    touchTimes[0] = touchTimes[1];
    touchTimes[1] = touchTimes[2];
    touchTimes[2] = now;
    
    // Son 5 saniye içindeki dokunmaları say
    touchCount = 0;
    for (int i = 0; i < 3; i++) {
      if (touchTimes[i] > 0 && (now - touchTimes[i]) < TOUCH_HISTORY_WINDOW) {
        touchCount++;
      }
    }
    
    logSerialF("[Touch] 📊 Son 5sn içinde %d dokunuş", touchCount);
    
    // 3 dokunma ise ON/OFF kararı ver
    if (touchCount >= 3) {
      touchCount = 0; // Sayacı sıfırla
      for (int i = 0; i < 3; i++) touchTimes[i] = 0;  // Tarihçeyi de sıfırla
      
      if (lampIsOn) {
        // Lambayı söndür
        lampIsOn = false;
        logSerial("[Touch] 🔴 Lamba söndürülüyor (3x dokunuş)");
        
        // Fade-out animasyonunu başlat
        lamp_StartFadeOff();
        
        // MQTT bağlıysa event gönder
        if (mqttConnected) {
          mqttClient.publish(MQTT_TOPIC_CONTROL, "OFF");
          logSerial("[Touch] ✓ MQTT mesajı gönderildi: ev/lamba/kontrol -> OFF");
        }
      } else {
        // Lambayı aç
        lampIsOn = true;
        logSerial("[Touch] 🟢 Lamba açılıyor (3x dokunuş)");
        
        // Fade-in animasyonunu başlat
        lamp_StartFadeOn();
        
        // MQTT bağlıysa event gönder
        if (mqttConnected) {
          mqttClient.publish(MQTT_TOPIC_CONTROL, "ON");
          logSerial("[Touch] ✓ MQTT mesajı gönderildi: ev/lamba/kontrol -> ON");
        }
      }
    } else {
      // Normal dokunma (3x değilse) -> efekt çalışirken restart etme, sayacı artır
      if (lampIsOn) {
        // Sayıyı artır ama efekti restart etme (sadece durmuşsa başlat)
        logSerialF("[Touch] 👇 Dokunuş sayıldı (Toplam 5sn içinde: %d/3)", touchCount);
        
        if (lampState == STATE_IDLE) {
          lamp_StartHeartbeatAnimation();
        }
        
        // MQTT bağlıysa event gönder
        if (mqttConnected) {
          mqttClient.publish(MQTT_TOPIC_CONTROL, "ON");
          logSerial("[Touch] ✓ MQTT mesajı gönderildi: ev/lamba/kontrol -> ON");
        }
      } else {
        // Kapalı lambaya dokunma -> Sayıyı artır, efekt çalışmıyorsa başlat
        logSerialF("[Touch] 👇 Dokunuş sayıldı (Toplam 5sn içinde: %d/3) [Lamba kapalı]", touchCount);
        
        // Efekt devam etmiyorsa başlat ve ON event gönder
        if (lampState == STATE_IDLE) {
          lamp_StartHeartbeatAnimation();  // Efekt oynat
          
          // ON event i gönder (sadece efekt başlarken)
          if (mqttConnected) {
            mqttClient.publish(MQTT_TOPIC_CONTROL, "ON");
            logSerial("[Touch] ✓ Kapalı lambaya ON event i gönderildi (efekt başlatıldı)");
          }
        } else {
          // Efekt çalışıyor -> Sadece sayı artır, event gönderme
          logSerial("[Touch] ✓ Efekt devam ediyor, sayı artırıldı (event gönderilmedi)");
        }
      }
    }
  } else if (!pressed) {
    touchPressed = false;
  }
}

// ============================================================================
// MQTT MODÜLü
// ============================================================================

/**
 * MQTT callback - broker'dan mesaj alındığında çağrılır
 */
void mqtt_Callback(char* topic, byte* payload, unsigned int length) {
  char message[length + 1];
  memcpy(message, payload, length);
  message[length] = '\0';
  
  logSerialF("[MQTT] Mesaj alındı [%s]: %s", topic, message);
  
  // "ev/lamba/kontrol" topic'inde "ON" mesajı -> Heartbeat animasyonu
  if (strcmp(message, "ON") == 0) {
    if (!lampIsOn) {
      // Lamba kapalıyken ON -> efekti oynat ama kapalı kalsın
      lampPWM_SetBrightness(BRIGHTNESS_OFF);
      logSerial("[MQTT] ✓ Lamba kapalı konumdan ON efekti başlatılıyor (efekt sonrası kapalı kalacak)");
      // lampIsOn değişme - false kalsın!
    } else {
      // Lamba açıksa, açık konumda kalacak
      logSerial("[MQTT] ✓ Lamba açık konumdaki ON efekti başlatılıyor");
    }
    
    // Efekt çalışirken restart etme, sadece durmuşsa başlat
    if (lampState == STATE_IDLE) {
      lamp_StartHeartbeatAnimation();
      logSerial("[MQTT] ✓ Heartbeat animasyonu başladı");
    } else {
      logSerial("[MQTT] ✓ Efekt zaten çalışıyor, restart edilmedi");
    }
  }
  else if (strcmp(message, "OFF") == 0) {
    // Lambayı söndür
    lampIsOn = false;
    lampPWM_SetBrightness(BRIGHTNESS_OFF);
    lampState = STATE_IDLE;
    logSerial("[MQTT] ✓ Lamba söndürüldü");
  }
}

/**
 * MQTT reconnect denemesi yap
 */
boolean mqtt_Reconnect() {
  if (mqttClient.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASS)) {
    logSerial("[MQTT] ✓ Bağlanıldı! Topic subscribe yapılıyor...");
    mqttClient.subscribe(MQTT_TOPIC_CONTROL);
    lamp_StartMQTTFlash();  // MQTT bağlantısı flash'ı
    return true;
  } else {
    logSerialF("[MQTT] ✗ Bağlantı hatası (durum: %d)", mqttClient.state());
    return false;
  }
}

/**
 * MQTT bağlantı durumunu kontrol et ve gerektiğinde reconnect yap
 * Non-blocking, interval temelli
 */
void mqtt_CheckConnection() {
  bool currentStatus = mqttClient.connected();
  
  // Durum değişirse log at
  if (currentStatus != mqttConnected) {
    mqttConnected = currentStatus;
    if (mqttConnected) {
      logSerial("[MQTT] 🟢 Broker bağlantısı açık");
    } else {
      logSerial("[MQTT] 🔴 Broker bağlantısı kapalı");
    }
  }
  
  // WiFi bağlıysa reconnect denemesi yap (interval: 5 saniye)
  if (wifiConnected && !mqttConnected) {
    unsigned long now = millis();
    if (now - lastMqttReconnectAttempt > MQTT_RECONNECT_INTERVAL) {
      lastMqttReconnectAttempt = now;
      logSerial("[MQTT] 🔄 Reconnect deneniyor...");
      mqtt_Reconnect();
    }
  }
}

// ============================================================================
// WiFi MODÜLü
// ============================================================================

/**
 * WiFi bağlantı durumunu kontrol et
 * Non-blocking, durum değişikliğinde log at
 */
void wifi_CheckConnection() {
  bool currentStatus = (WiFi.status() == WL_CONNECTED);
  
  // Durum değişirse işle
  if (currentStatus != wifiConnected) {
    wifiConnected = currentStatus;
    
    if (wifiConnected) {
      logSerialF("[WiFi] 🟢 Bağlantı başarılı! IP: %s", WiFi.localIP().toString().c_str());
      
      // SSL/TLS sertifikası ayarla (sertifika doğrulaması devre dışı - HiveMQ için)
      espClient.setInsecure();
      logSerial("[WiFi] ✓ SSL/TLS yapılandırıldı");
      
      // WiFi bağlantı flash'ı
      lamp_StartWiFiFlash();
      
      // MQTT reconnect denemesi başlat (hemen)
      lastMqttReconnectAttempt = 0;
    } else {
      logSerial("[WiFi] 🔴 WiFi bağlantısı kaybedildi!");
      mqttConnected = false;  // WiFi giderse MQTT de gidiyor
    }
  }
}

// ============================================================================
// SETUP FONKSİYONU
// ============================================================================

void setup() {
  Serial.begin(115200);
  delay(1000);
  
  // Başlangıç mesajı
  Serial.println("\n\n╔════════════════════════════════════════════════╗");
  Serial.println("║     LongDistanceTouchLamp v1.0                ║");
  Serial.println("║     PWM Control & Modular Architecture        ║");
  Serial.println("║     - 5kHz PWM, 8-bit Resolution             ║");
  Serial.println("║     - Non-Blocking Animations                ║");
  Serial.println("║     - HiveMQ Cloud (SSL/TLS)                 ║");
  Serial.println("╚════════════════════════════════════════════════╝\n");
  
  // === 1. PWM Başlatma ===
  logSerial("[Init] PWM modülü başlatılıyor...");
  lampPWM_Init();
  
  // Lamba açılı durumda başla ve yavaşça fade-in yap
  lampIsOn = true;
  lamp_StartFadeOn();
  logSerial("[Init] 🟢 Lamba fade-in ile başlatılıyor...");
  
  // === 2. Touch Input Başlatma ===
  logSerial("[Init] Touch sensörü başlatılıyor...");
  touch_Init();
  
  
  // === 3. WiFi Başlatma ===
  logSerialF("[Init] WiFi'a bağlanılıyor: %s", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  
  // === 4. MQTT Yapılandırma ===
  logSerial("[Init] MQTT config yapılıyor...");
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqtt_Callback);
  mqttClient.setKeepAlive(60);
  mqttClient.setSocketTimeout(30);
  mqttClient.setBufferSize(2048);
  
  logSerial("[Init] ✓ Tüm modüller başlatıldı, loop başlıyor...");
  delay(500);
}

// ============================================================================
// MAIN LOOP
// ============================================================================

void loop() {
  // === PHASE 1: Bağlantı Yönetimi ===
  // WiFi kontrol et (durum değişirse bilgi ver)
  wifi_CheckConnection();

  // WiFi bağlı değilse belirli aralıklarla yeniden bağlanmayı dene
  if (!wifiConnected) {
    unsigned long now = millis();
    if (now - lastWiFiReconnectAttempt > WIFI_RECONNECT_INTERVAL) {
      lastWiFiReconnectAttempt = now;
      logSerial("[WiFi] 🔄 Yeniden bağlanma deneniyor...");
      WiFi.mode(WIFI_STA);
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
  }
  
  // MQTT kontrol et (durum değişirse ou reconnect dene)
  mqtt_CheckConnection();
  
  // === PHASE 2: MQTT İşlemleri ===
  // Gelen MQTT mesajlarını işle (non-blocking)
  if (mqttConnected) {
    mqttClient.loop();
  }
  
  // === PHASE 3: Fiziksel Giriş İşleme ===
  // Dokunma sensörünü kontrol et (debounce ile)
  touch_CheckAndHandle();
  
  // === PHASE 4: Lamba Animasyon Güncellemesi ===
  // Non-blocking animasyonları güncelle (millis-based)
  lamp_UpdateAnimation();
  
  // Küçük gecikme (CPU yükü azaltmak, MQTT'nin processing zamanı vermek)
  delayMicroseconds(100);
}