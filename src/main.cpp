// =================================================================
// --- CAPSULECORP - FIRMWARE ESP32 (WI-FI RESILIENTE + AP FALLBACK) ---
// =================================================================

// --- 1. INCLUSÃO DE BIBLIOTECAS ---
#include <Arduino.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <LittleFS.h>
#include <DNSServer.h>
#include <esp_task_wdt.h>
#include "config.h"

// =================================================================
// --- MODO DE DEBUG ---
// Mude para 'true' para ativar mensagens extras no Monitor Serial
// =================================================================
#define DEBUG_MODE false

#if DEBUG_MODE
  #define DEBUG_PRINTLN(x) Serial.println(x)
  #define DEBUG_PRINT(x) Serial.print(x)
#else
  #define DEBUG_PRINTLN(x)
  #define DEBUG_PRINT(x)
#endif

// --- 2. DECLARAÇÃO DE VARIÁVEIS GLOBAIS ---
DNSServer dnsServer;
Preferences preferences;
Preferences wifiPrefs;

// Controle da bomba / sensores
volatile int contadorDePulsos = 0;
bool isAutomaticMode = false;
bool manualMotorState = false;
bool motorLigado = false;
int pulsosAtuais = 0;
bool pressaoAtingida = false;
float litrosPorMinuto = 0.0;
double volumeTotal = 0.0;
unsigned long ultimoTempoVerificado = 0;
unsigned long ultimoTempoSalvo = 0;
unsigned long ultimoTempoLog = 0;
int autoLogicMode = 0;
unsigned long tempoMotorLigado = 0;
unsigned long tempoMotorDesligado = 0;
unsigned long cooldownDuration = 180000;
bool emCooldown = false;
bool isCooldownEnabled = true;
unsigned long tempoDesligamentoAposFluxoZero = 5000;
unsigned long tempoPrimeiroFluxoZero = 0;
double ultimoVolumeLog = 0.0;
unsigned long tempoMaximoSemPressao = 15000;
bool isProtectionEnabled = false;

// Gerenciamento de Wi-Fi (não-bloqueante)
String savedWifiSsid = "";
String savedWifiPass = "";
bool staConnected = false;
bool apActive = false;
bool apManualOverride = false;
bool otaInitialized = false;
unsigned long wifiDisconnectedSince = 0;
unsigned long wifiConnectedSince = 0;
unsigned long lastReconnectAttempt = 0;

// Comandos pendentes vindos da API HTTP (executados com segurança no loop)
volatile bool pendingWifiSave = false;
String pendingNewSsid = "";
String pendingNewPass = "";
volatile int pendingApAction = 0; // 0 = nenhum, 1 = ligar AP, 2 = desligar AP

// Segurança de login HTTP
IPAddress ipLoginFalhou;
int contadorLoginFalhou = 0;
unsigned long tempoBloqueioInicio = 0;
bool loginBloqueado = false;

// Buffer para body JSON nas rotas POST assíncronas
String wifiSaveBody = "";
String wifiApBody = "";

// Servidor Web e WebSocket
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

// --- 3. INTERRUPÇÃO DO SENSOR DE FLUXO ---
void IRAM_ATTR contaPulso() {
  contadorDePulsos++;
}

// --- 4. FUNÇÕES DE GERENCIAMENTO DE WI-FI E REDE ---
void connectSTA() {
  if (savedWifiSsid.length() > 0) {
    Serial.printf("INFO: Conectando ao Wi-Fi salvo '%s'...\n", savedWifiSsid.c_str());
    WiFi.begin(savedWifiSsid.c_str(), savedWifiPass.c_str());
  } else {
    // Fallback para credenciais já gravadas no NVS do ESP32 (ex: migração via OTA)
    Serial.println("INFO: Tentando conectar ao Wi-Fi armazenado na memória NVS...");
    WiFi.begin();
  }
}

void startFallbackAP(bool manual) {
  if (manual) {
    apManualOverride = true;
  }
  if (apActive) {
    return;
  }

  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(ap_ssid, ap_password);
  delay(100);
  dnsServer.start(53, "*", WiFi.softAPIP());
  apActive = true;

  Serial.println("----------------------------------------------------");
  Serial.printf("INFO: Rede de emergência '%s' ATIVA.\n", ap_ssid);
  Serial.print("      Acesse o painel em: http://");
  Serial.println(WiFi.softAPIP());
  Serial.println("----------------------------------------------------");
}

void stopFallbackAP() {
  apManualOverride = false;
  if (!apActive) {
    return;
  }

  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;

  Serial.println("INFO: Rede de emergência desativada (Wi-Fi local estável).");
}

void initNetworkServices() {
  configTime(-3 * 3600, 0, "pool.ntp.org", "a.st1.ntp.br");

  MDNS.end();
  if (MDNS.begin(mdns_hostname)) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("INFO: mDNS ativo em http://%s.local\n", mdns_hostname);
  }

  if (!otaInitialized) {
    ArduinoOTA.setHostname(ota_hostname);
    ArduinoOTA.setPassword(ota_password);
    ArduinoOTA.onStart([]() {
      Serial.println("INFO: Iniciando atualização OTA...");
      esp_task_wdt_delete(NULL);
    }).onEnd([]() {
      Serial.println("INFO: Atualização OTA finalizada.");
      esp_task_wdt_add(NULL);
    }).onError([](ota_error_t error) {
      Serial.printf("ERRO: Falha na atualização OTA (código %u).\n", error);
      esp_task_wdt_add(NULL);
    });
    ArduinoOTA.begin();
    otaInitialized = true;
    Serial.println("INFO: Receptor OTA pronto!");
  }
}

void handleWiFi() {
  // 1. Aplica novas credenciais salvas via interface web
  if (pendingWifiSave) {
    pendingWifiSave = false;
    savedWifiSsid = pendingNewSsid;
    savedWifiPass = pendingNewPass;

    wifiPrefs.putString("ssid", savedWifiSsid);
    wifiPrefs.putString("pass", savedWifiPass);

    apManualOverride = false;
    staConnected = false;
    wifiDisconnectedSince = millis();
    lastReconnectAttempt = millis();

    WiFi.disconnect(false, false);
    connectSTA();
  }

  // 2. Aplica alternância manual do AP solicitada pelo painel
  if (pendingApAction == 1) {
    pendingApAction = 0;
    startFallbackAP(true);
  } else if (pendingApAction == 2) {
    pendingApAction = 0;
    if (staConnected) {
      stopFallbackAP();
    } else {
      apManualOverride = false;
    }
  }

  // 3. Monitora estado atual da conexão STA
  bool connectedNow = (WiFi.status() == WL_CONNECTED);

  if (connectedNow && !staConnected) {
    staConnected = true;
    wifiDisconnectedSince = 0;
    wifiConnectedSince = millis();

    // Se o usuário ainda não salvou via painel, guarda o SSID atual para exibição
    if (savedWifiSsid.length() == 0 && WiFi.SSID().length() > 0) {
      savedWifiSsid = WiFi.SSID();
    }

    Serial.println("----------------------------------------------------");
    Serial.printf("INFO: Conectado ao Wi-Fi '%s'\n", WiFi.SSID().c_str());
    Serial.print("      IP local: http://");
    Serial.println(WiFi.localIP());
    Serial.println("----------------------------------------------------");

    initNetworkServices();
  } else if (!connectedNow && staConnected) {
    staConnected = false;
    wifiDisconnectedSince = millis();
    lastReconnectAttempt = millis();
    Serial.println("AVISO: Conexão Wi-Fi perdida. Monitorando para reconexão e AP de emergência...");
  }

  // 4. Sem Wi-Fi local: ativa AP de emergência após apFallbackDelayMs e tenta reconectar
  if (!staConnected) {
    if (!apActive && wifiDisconnectedSince > 0 && (millis() - wifiDisconnectedSince >= apFallbackDelayMs)) {
      startFallbackAP(false);
    }

    bool scanRunning = (WiFi.scanComplete() == WIFI_SCAN_RUNNING);
    bool apHasClients = (apActive && WiFi.softAPgetStationNum() > 0);

    // Só tenta reconectar em segundo plano se não houver cliente usando o AP agora
    // (evita derrubar o celular conectado ao CapsuleCorp-AP por troca de canal)
    if (!scanRunning && !apHasClients && (millis() - lastReconnectAttempt >= wifiReconnectIntervalMs)) {
      lastReconnectAttempt = millis();
      connectSTA();
    }
  } else {
    // 5. Wi-Fi voltou e está estável: desliga AP automático se não houver clientes conectados
    if (apActive && !apManualOverride && WiFi.softAPgetStationNum() == 0 && (millis() - wifiConnectedSince >= apShutdownGraceMs)) {
      stopFallbackAP();
    }
  }
}

// --- 5. HISTÓRICO E WEBSOCKET ---
void salvarHistorico() {
  double consumoHora = volumeTotal - ultimoVolumeLog;
  ultimoVolumeLog = volumeTotal;
  preferences.putDouble("lastVolLog", ultimoVolumeLog);

  JsonDocument newEntry;
  newEntry["time"] = time(nullptr);
  newEntry["volume"] = consumoHora;

  File file = LittleFS.open("/history.json", "r");
  JsonDocument doc;
  if (file) {
    deserializeJson(doc, file);
    file.close();
  }

  JsonArray array = doc.as<JsonArray>();
  if (doc.isNull()) {
    array = doc.to<JsonArray>();
  }
  array.add(newEntry);

  while (array.size() > 24) {
    array.remove(0);
  }

  file = LittleFS.open("/history.json", "w");
  if (file) {
    serializeJson(doc, file);
    file.close();
    Serial.println("INFO: Histórico de consumo salvo com sucesso.");
  } else {
    Serial.println("ERRO: Falha ao abrir history.json para escrita.");
  }
}

void notifyClients() {
  if (ws.count() == 0) {
    return;
  }

  JsonDocument wsDoc;
  wsDoc["isAuto"] = isAutomaticMode;
  wsDoc["motorOn"] = motorLigado;
  wsDoc["pulsos"] = pulsosAtuais;
  wsDoc["minPulsos"] = minPulsosParaLigar;
  wsDoc["lpm"] = litrosPorMinuto;
  wsDoc["volumeTotal"] = volumeTotal;
  wsDoc["pressureState"] = pressaoAtingida ? 1 : 0;
  wsDoc["autoLogicMode"] = autoLogicMode;
  wsDoc["cooldownEnabled"] = isCooldownEnabled;
  wsDoc["cooldownDuration"] = cooldownDuration;
  wsDoc["offDelay"] = tempoDesligamentoAposFluxoZero;
  wsDoc["protectionTime"] = tempoMaximoSemPressao;
  wsDoc["protectionEnabled"] = isProtectionEnabled;

  // Telemetria de rede
  wsDoc["wifiConnected"] = staConnected;
  wsDoc["wifiSsid"] = staConnected ? WiFi.SSID() : "";
  wsDoc["wifiIp"] = staConnected ? WiFi.localIP().toString() : "";
  wsDoc["wifiRssi"] = staConnected ? WiFi.RSSI() : 0;
  wsDoc["apActive"] = apActive;
  wsDoc["apSsid"] = ap_ssid;
  wsDoc["apIp"] = apActive ? WiFi.softAPIP().toString() : "";

  String statusKey = "status_unknown";
  int statusValue = 0;
  if (motorLigado) {
    if (autoLogicMode == 0 && pulsosAtuais == 0 && tempoPrimeiroFluxoZero > 0) {
      unsigned long elapsed = millis() - tempoPrimeiroFluxoZero;
      statusKey = "status_shutdown_noflow";
      statusValue = (elapsed < tempoDesligamentoAposFluxoZero)
        ? (int)((tempoDesligamentoAposFluxoZero - elapsed) / 1000)
        : 0;
    } else if (autoLogicMode != 1 && !pressaoAtingida && (millis() - tempoMotorLigado < tempoMaximoSemPressao)) {
      statusKey = "status_pressurizing";
    } else {
      statusKey = "status_pump_on";
    }
  } else if (emCooldown && isCooldownEnabled) {
    unsigned long elapsed = millis() - tempoMotorDesligado;
    statusKey = "status_cooldown";
    statusValue = (elapsed < cooldownDuration)
      ? (int)((cooldownDuration - elapsed) / 1000)
      : 0;
  } else if (!isAutomaticMode) {
    statusKey = "status_ready_manual";
  } else {
    if (autoLogicMode == 2) {
      statusKey = "status_awaiting_pressure";
    } else {
      statusKey = "status_awaiting_flow";
    }
  }
  wsDoc["statusKey"] = statusKey;
  wsDoc["statusValue"] = statusValue;

  String output;
  serializeJson(wsDoc, output);
  ws.textAll(output);
}

void onWsEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len) {
  if (type == WS_EVT_CONNECT) {
    Serial.println("INFO: Cliente WebSocket conectado.");

    JsonDocument doc;
    doc["event"] = "reconnected";
    String output;
    serializeJson(doc, output);
    client->text(output);

    notifyClients();
  } else if (type == WS_EVT_DISCONNECT) {
    Serial.println("INFO: Cliente WebSocket desconectado.");
  } else if (type == WS_EVT_DATA) {
    AwsFrameInfo *info = (AwsFrameInfo*)arg;
    if (!(info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT)) {
      return;
    }

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, data, len);
    if (error) {
      Serial.println("ERRO: Falha ao deserializar JSON do WebSocket.");
      return;
    }

    const char* action = doc["action"];
    if (!action) {
      return;
    }

    if (strcmp(action, "toggleMode") == 0) {
      isAutomaticMode = !isAutomaticMode;
      preferences.putBool("isAuto", isAutomaticMode);
      // Ao entrar no modo manual, garante que o motor comece desligado por segurança.
      if (!isAutomaticMode) {
        manualMotorState = false;
      }
    } else if (strcmp(action, "manualControl") == 0) {
      if (!isAutomaticMode) {
        manualMotorState = !manualMotorState;
      }
    } else if (strcmp(action, "setThreshold") == 0) {
      minPulsosParaLigar = doc["value"];
      preferences.putUInt("minPulsos", minPulsosParaLigar);
    } else if (strcmp(action, "resetTotal") == 0) {
      volumeTotal = 0.0;
      preferences.putDouble("volumeTotal", volumeTotal);
    } else if (strcmp(action, "setLogicMode") == 0) {
      autoLogicMode = doc["value"];
      preferences.putInt("autoLogic", autoLogicMode);
    } else if (strcmp(action, "toggleCooldown") == 0) {
      isCooldownEnabled = !isCooldownEnabled;
      preferences.putBool("cooldownOn", isCooldownEnabled);
    } else if (strcmp(action, "setCooldownTime") == 0) {
      cooldownDuration = doc["value"].as<unsigned long>() * 1000;
      preferences.putULong("cooldownTime", cooldownDuration);
    } else if (strcmp(action, "setOffDelay") == 0) {
      tempoDesligamentoAposFluxoZero = doc["value"].as<unsigned long>() * 1000;
      preferences.putULong("offDelay", tempoDesligamentoAposFluxoZero);
    } else if (strcmp(action, "resetHistory") == 0) {
      if (File file = LittleFS.open("/history.json", "w")) {
        file.print("[]");
        file.close();
        Serial.println("INFO: Histórico de consumo foi zerado.");
      }
    } else if (strcmp(action, "setProtectionTime") == 0) {
      tempoMaximoSemPressao = doc["value"].as<unsigned long>() * 1000;
      preferences.putULong("protTime", tempoMaximoSemPressao);
    } else if (strcmp(action, "toggleProtection") == 0) {
      isProtectionEnabled = !isProtectionEnabled;
      preferences.putBool("protOn", isProtectionEnabled);
    }

    notifyClients();
  }
}

// --- 6. ROTAS DA API WI-FI E CAPTIVE PORTAL ---
bool checkHttpAuth(AsyncWebServerRequest *request) {
  IPAddress clientIp = request->client()->remoteIP();

  if (loginBloqueado && clientIp == ipLoginFalhou) {
    if (millis() - tempoBloqueioInicio < tempoDeBloqueioMs) {
      request->send(401, "text/plain", "Muitas tentativas de login falharam. Aguarde 5 minutos.");
      return false;
    } else {
      loginBloqueado = false;
      contadorLoginFalhou = 0;
    }
  }

  if (!request->authenticate(http_user, http_pass)) {
    if (clientIp == ipLoginFalhou) {
      contadorLoginFalhou++;
    } else {
      ipLoginFalhou = clientIp;
      contadorLoginFalhou = 1;
      loginBloqueado = false;
    }

    if (contadorLoginFalhou >= maxTentativas) {
      loginBloqueado = true;
      tempoBloqueioInicio = millis();
      Serial.println("ALERTA: IP " + ipLoginFalhou.toString() + " bloqueado por 5 minutos.");
    }

    request->requestAuthentication("CapsuleCorp");
    return false;
  }

  if (clientIp == ipLoginFalhou) {
    contadorLoginFalhou = 0;
    loginBloqueado = false;
  }
  return true;
}

void setupWebRoutes() {
  // Painel principal (protegido por login e senha)
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!checkHttpAuth(request)) return;
    request->send(LittleFS, "/index.html", "text/html");
  });
  server.on("/style.css", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/style.css", "text/css");
  });
  server.on("/script.js", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(LittleFS, "/script.js", "text/javascript");
  });
  server.on("/history", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!checkHttpAuth(request)) return;
    request->send(LittleFS, "/history.json", "application/json");
  });
  server.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(204);
  });

  // Status atual do Wi-Fi e AP
  server.on("/api/wifi/status", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!checkHttpAuth(request)) return;
    JsonDocument doc;
    doc["connected"] = staConnected;
    doc["ssid"] = staConnected ? WiFi.SSID() : "";
    doc["ip"] = staConnected ? WiFi.localIP().toString() : "";
    doc["rssi"] = staConnected ? WiFi.RSSI() : 0;
    doc["apActive"] = apActive;
    doc["apManual"] = apManualOverride;
    doc["apSsid"] = ap_ssid;
    doc["apIp"] = apActive ? WiFi.softAPIP().toString() : "";
    doc["apClients"] = apActive ? WiFi.softAPgetStationNum() : 0;
    doc["savedSsid"] = savedWifiSsid;

    String out;
    serializeJson(doc, out);
    request->send(200, "application/json", out);
  });

  // Scan assíncrono de redes Wi-Fi próximas
  server.on("/api/wifi/scan", HTTP_GET, [](AsyncWebServerRequest *request) {
    if (!checkHttpAuth(request)) return;
    JsonDocument doc;
    int n = WiFi.scanComplete();

    if (n == WIFI_SCAN_FAILED) {
      // Garante que o rádio STA esteja habilitado para escanear
      if (WiFi.getMode() == WIFI_AP) {
        WiFi.mode(WIFI_AP_STA);
      }
      WiFi.scanNetworks(true, false);
      doc["status"] = "scanning";
      doc["networks"].to<JsonArray>();
    } else if (n == WIFI_SCAN_RUNNING) {
      doc["status"] = "scanning";
      doc["networks"].to<JsonArray>();
    } else {
      doc["status"] = "done";
      JsonArray networks = doc["networks"].to<JsonArray>();

      // Ordena índices por sinal (RSSI) decrescente
      int indices[32];
      int count = (n > 32) ? 32 : n;
      for (int i = 0; i < count; i++) indices[i] = i;
      for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
          if (WiFi.RSSI(indices[j]) > WiFi.RSSI(indices[i])) {
            int tmp = indices[i];
            indices[i] = indices[j];
            indices[j] = tmp;
          }
        }
      }

      // Deduplica SSIDs repetidos mantendo o sinal mais forte
      for (int i = 0; i < count; i++) {
        String ssid = WiFi.SSID(indices[i]);
        if (ssid.length() == 0) continue;

        bool duplicate = false;
        for (JsonObject existing : networks) {
          if (ssid == existing["ssid"].as<const char*>()) {
            duplicate = true;
            break;
          }
        }
        if (duplicate) continue;

        JsonObject net = networks.add<JsonObject>();
        net["ssid"] = ssid;
        net["rssi"] = WiFi.RSSI(indices[i]);
        net["secure"] = (WiFi.encryptionType(indices[i]) != WIFI_AUTH_OPEN);
      }

      WiFi.scanDelete();
    }

    String out;
    serializeJson(doc, out);
    request->send(200, "application/json", out);
  });

  // Salvar novas credenciais Wi-Fi e conectar
  server.on(
    "/api/wifi/save",
    HTTP_POST,
    [](AsyncWebServerRequest *request) {
      if (!checkHttpAuth(request)) return;
      JsonDocument doc;
      DeserializationError err = deserializeJson(doc, wifiSaveBody);
      wifiSaveBody = "";

      if (err || !doc["ssid"].is<const char*>()) {
        request->send(400, "application/json", "{\"ok\":false,\"error\":\"SSID inválido\"}");
        return;
      }

      String ssid = doc["ssid"].as<String>();
      String pass = doc["password"].is<const char*>() ? doc["password"].as<String>() : "";
      ssid.trim();

      if (ssid.length() == 0) {
        request->send(400, "application/json", "{\"ok\":false,\"error\":\"Informe o nome da rede\"}");
        return;
      }

      pendingNewSsid = ssid;
      pendingNewPass = pass;
      pendingWifiSave = true;

      request->send(200, "application/json", "{\"ok\":true,\"message\":\"Credenciais salvas. Conectando...\"}");
    },
    NULL,
    [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
      if (index == 0) wifiSaveBody = "";
      wifiSaveBody.concat((const char*)data, len);
    }
  );

  // Ligar ou desligar o AP de emergência manualmente pelo painel
  server.on(
    "/api/wifi/ap",
    HTTP_POST,
    [](AsyncWebServerRequest *request) {
      if (!checkHttpAuth(request)) return;
      JsonDocument doc;
      DeserializationError err = deserializeJson(doc, wifiApBody);
      wifiApBody = "";

      if (err || !doc["enable"].is<bool>()) {
        request->send(400, "application/json", "{\"ok\":false,\"error\":\"Parâmetro inválido\"}");
        return;
      }

      bool enable = doc["enable"].as<bool>();
      if (!enable && !staConnected) {
        request->send(409, "application/json", "{\"ok\":false,\"error\":\"Não é possível desligar o AP sem Wi-Fi local conectado\"}");
        return;
      }

      pendingApAction = enable ? 1 : 2;
      request->send(200, "application/json", "{\"ok\":true}");
    },
    NULL,
    [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
      if (index == 0) wifiApBody = "";
      wifiApBody.concat((const char*)data, len);
    }
  );

  // Captive Portal: redireciona checagens de conectividade de celulares para o painel no AP
  auto captiveRedirect = [](AsyncWebServerRequest *request) {
    if (apActive) {
      request->redirect("http://" + WiFi.softAPIP().toString() + "/");
    } else {
      request->send(204);
    }
  };
  server.on("/generate_204", HTTP_GET, captiveRedirect);
  server.on("/hotspot-detect.html", HTTP_GET, captiveRedirect);
  server.on("/fwlink", HTTP_GET, captiveRedirect);
  server.on("/connecttest.txt", HTTP_GET, captiveRedirect);
  server.on("/ncsi.txt", HTTP_GET, captiveRedirect);

  server.onNotFound([](AsyncWebServerRequest *request) {
    if (apActive) {
      request->redirect("http://" + WiFi.softAPIP().toString() + "/");
    } else {
      request->send(404, "text/plain", "Not Found");
    }
  });
}

// --- 7. FUNÇÃO SETUP ---
void setup() {
  Serial.begin(115200);
  Serial.println("\n\nINFO: Sistema CapsuleCorp iniciando...");

  if (!LittleFS.begin(true)) {
    Serial.println("ERRO FATAL: Falha ao montar o sistema de arquivos LittleFS.");
    while (1) { delay(1000); }
  }
  DEBUG_PRINTLN("LittleFS inicializado com sucesso.");

  // Carrega configurações da bomba (incluindo último modo Automático/Manual)
  preferences.begin("bomba_app", false);
  isAutomaticMode = preferences.getBool("isAuto", false);
  minPulsosParaLigar = preferences.getUInt("minPulsos", 5);
  volumeTotal = preferences.getDouble("volumeTotal", 0.0);
  autoLogicMode = preferences.getInt("autoLogic", 0);
  isCooldownEnabled = preferences.getBool("cooldownOn", true);
  cooldownDuration = preferences.getULong("cooldownTime", 180000);
  tempoDesligamentoAposFluxoZero = preferences.getULong("offDelay", 5000);
  ultimoVolumeLog = preferences.getDouble("lastVolLog", volumeTotal);
  tempoMaximoSemPressao = preferences.getULong("protTime", 15000);
  isProtectionEnabled = preferences.getBool("protOn", false);

  // Carrega credenciais Wi-Fi salvas
  wifiPrefs.begin("wifi_cfg", false);
  savedWifiSsid = wifiPrefs.getString("ssid", "");
  savedWifiPass = wifiPrefs.getString("pass", "");
  DEBUG_PRINTLN("Preferências carregadas.");

  // Configura pinos e interrupção antes da rede (segurança da bomba)
  pinMode(pinoTriac, OUTPUT);
  digitalWrite(pinoTriac, LOW);
  pinMode(pinoSensorFluxo, INPUT_PULLUP);
  pinMode(pinoPressostato, INPUT);
  attachInterrupt(digitalPinToInterrupt(pinoSensorFluxo), contaPulso, FALLING);
  DEBUG_PRINTLN("Pinos e interrupções configurados.");

  // --- CONEXÃO WI-FI RESILIENTE ---
  WiFi.persistent(true);
  WiFi.setHostname(ota_hostname);
  WiFi.setAutoReconnect(true);
  WiFi.mode(WIFI_STA);
  connectSTA();

  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - startAttempt < wifiBootTimeoutMs)) {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    staConnected = true;
    wifiConnectedSince = millis();
    if (savedWifiSsid.length() == 0 && WiFi.SSID().length() > 0) {
      savedWifiSsid = WiFi.SSID();
    }
    Serial.println("----------------------------------------------------");
    Serial.printf("INFO: Conectado ao Wi-Fi '%s'\n", WiFi.SSID().c_str());
    Serial.print("      IP local: http://");
    Serial.println(WiFi.localIP());
    Serial.println("----------------------------------------------------");
    initNetworkServices();
  } else {
    staConnected = false;
    wifiDisconnectedSince = millis();
    lastReconnectAttempt = millis();
    Serial.println("AVISO: Wi-Fi local indisponível no boot. Ativando rede de emergência...");
    startFallbackAP(false);
  }

  // Configura WebSocket e rotas HTTP
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  setupWebRoutes();

  esp_task_wdt_init(15, true);
  esp_task_wdt_add(NULL);
  Serial.println("INFO: Watchdog Timer de segurança ativado.");

  server.begin();
  Serial.println("INFO: Servidor Web iniciado. Sistema CapsuleCorp pronto!");
}

// --- 8. FUNÇÃO LOOP ---
void loop() {
  esp_task_wdt_reset();

  if (apActive) {
    dnsServer.processNextRequest();
  }

  handleWiFi();

  if (otaInitialized) {
    ArduinoOTA.handle();
  }

  ws.cleanupClients();

  if (millis() - ultimoTempoVerificado >= intervaloDeVerificacao) {
    noInterrupts();
    pulsosAtuais = contadorDePulsos;
    contadorDePulsos = 0;
    interrupts();

    if (isCooldownEnabled && emCooldown && (millis() - tempoMotorDesligado > cooldownDuration)) {
      emCooldown = false;
      Serial.println("INFO: Cooldown do motor finalizado.");
    }

    pressaoAtingida = (digitalRead(pinoPressostato) == HIGH);
    litrosPorMinuto = ((float)pulsosAtuais / pulsosPorLitro) * 60.0;
    volumeTotal += (float)pulsosAtuais / pulsosPorLitro;

    bool estadoDesejadoDoMotor = motorLigado;
    if (isAutomaticMode) {
      switch (autoLogicMode) {
        case 0:
          if (!motorLigado && !pressaoAtingida && !emCooldown) {
            estadoDesejadoDoMotor = true;
          } else if (motorLigado) {
            if (pulsosAtuais == 0) {
              if (tempoPrimeiroFluxoZero == 0) {
                tempoPrimeiroFluxoZero = millis();
              }
            } else {
              tempoPrimeiroFluxoZero = 0;
            }
            if (tempoPrimeiroFluxoZero > 0 && (millis() - tempoPrimeiroFluxoZero >= tempoDesligamentoAposFluxoZero)) {
              estadoDesejadoDoMotor = false;
            }
          }
          break;

        case 1:
          if (!motorLigado && (pulsosAtuais >= minPulsosParaLigar) && !emCooldown) {
            estadoDesejadoDoMotor = true;
          } else if (motorLigado && (pulsosAtuais == 0)) {
            estadoDesejadoDoMotor = false;
          }
          break;

        case 2:
          if (!pressaoAtingida && !motorLigado && !emCooldown) {
            estadoDesejadoDoMotor = true;
          } else if (pressaoAtingida && motorLigado) {
            estadoDesejadoDoMotor = false;
          }
          break;
      }

      if (isProtectionEnabled && (autoLogicMode == 0 || autoLogicMode == 2) && motorLigado && !pressaoAtingida && (millis() - tempoMotorLigado > tempoMaximoSemPressao)) {
        estadoDesejadoDoMotor = false;
        Serial.println("ALERTA: Desligando por falta de pressão (proteção).");
      }
    } else {
      estadoDesejadoDoMotor = manualMotorState;
    }

    if (estadoDesejadoDoMotor != motorLigado) {
      motorLigado = estadoDesejadoDoMotor;
      digitalWrite(pinoTriac, motorLigado);
      if (motorLigado) {
        tempoMotorLigado = millis();
        tempoPrimeiroFluxoZero = 0;
        Serial.println("AÇÃO: Motor LIGADO.");
      } else {
        tempoMotorDesligado = millis();
        if (isCooldownEnabled) {
          emCooldown = true;
          Serial.println("AÇÃO: Motor DESLIGADO. Cooldown iniciado.");
        } else {
          emCooldown = false;
          Serial.println("AÇÃO: Motor DESLIGADO. (Cooldown desabilitado)");
        }
      }
    }

    notifyClients();
    ultimoTempoVerificado = millis();
  }

  if (millis() - ultimoTempoSalvo >= intervaloDeSalvamento) {
    preferences.putDouble("volumeTotal", volumeTotal);
    ultimoTempoSalvo = millis();
  }

  if (millis() - ultimoTempoLog >= intervaloDeLog) {
    salvarHistorico();
    ultimoTempoLog = millis();
  }
}
