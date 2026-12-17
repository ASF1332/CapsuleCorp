#ifndef CONFIG_H
#define CONFIG_H

// =================================================================
// --- ARQUIVO DE CONFIGURAÇÃO CENTRAL DO PROJETO CAPSULECORP ---
// =================================================================

// --- Configurações de Rede / AP de Emergência ---
const char* ap_ssid = "CapsuleCorp-AP";
const char* ap_password = "KaKaroto133200-";
const char* mdns_hostname = "capsulecorp";

// --- Credenciais de Login para a Página Web ---
const char* http_user = "asf";
const char* http_pass = "00133200";

// --- Lógica de Segurança de Login ---
const int maxTentativas = 5;                    // Bloqueia após 5 tentativas erradas
const unsigned long tempoDeBloqueioMs = 300000; // Bloqueia por 5 minutos (300 * 1000 ms)

// --- Credenciais para Upload pela Rede (OTA) ---
const char* ota_hostname = "CapsuleCorp";
const char* ota_password = "KaKaroto133200-";

// --- Temporizações do Gerenciador de Wi-Fi (em milissegundos) ---
const unsigned long wifiBootTimeoutMs = 15000;        // Espera até 15s no boot antes de subir o AP
const unsigned long apFallbackDelayMs = 30000;        // Se o Wi-Fi cair por 30s, liga o CapsuleCorp-AP
const unsigned long wifiReconnectIntervalMs = 30000;  // Tenta reconectar ao Wi-Fi salvo a cada 30s
const unsigned long apShutdownGraceMs = 15000;        // Desliga o AP 15s após o Wi-Fi voltar (se sem clientes)

// --- Pinos de Conexão ---
const int pinoSensorFluxo = 25;
const int pinoTriac = 23;
const int pinoPressostato = 34;

// --- Lógica de Controle ---
// O valor inicial de minPulsosParaLigar é definido aqui, mas o valor
// da memória (Preferences) será usado após a inicialização.
int minPulsosParaLigar = 5;
const float pulsosPorLitro = 450.0;

// --- Intervalos de Temporização (em milissegundos) ---
const int intervaloDeVerificacao = 1000;   // 1 segundo
const int intervaloDeSalvamento = 300000;  // 5 minutos
const long intervaloDeLog = 3600000L;      // 1 hora

#endif // CONFIG_H
