/*
  SlopeGuard ESP32
  ------------------------------------------------------------------------
  Le um sensor capacitivo de umidade do solo e um MPU6050 (inclinacao) e
  transmite os dados em JSON via Bluetooth Classic (SPP) e Serial USB.

  Principais diferenças em relação à versão original, com foco em
  confiabilidade para operação contínua e não supervisionada:

  1) Falha do MPU6050 não trava o equipamento. O sistema tenta inicializar
     algumas vezes; se ainda assim falhar, entra em modo degradado (para de
     reportar inclinação, mas continua enviando umidade) e sinaliza o
     defeito com o LED piscando. Um sensor crítico falhando em silêncio,
     reportando ângulos inválidos como se fossem bons, é o pior cenário
     para um sistema pensado para monitorar movimento de talude.

  2) A referência de instalação do MPU (tara / "Ponto 0") e a calibração de
     umidade ficam salvas na memória não volátil (NVS). Sem isso, cada
     reinicialização (queda de energia, watchdog, etc.) reseta o zero do
     sensor para a posição física atual — o que mascararia um deslocamento
     real do talude que tenha ocorrido durante essa reinicialização.

  3) Watchdog de tarefa (8 s): reinicia o ESP32 sozinho se o loop travar.

  4) Leitura de umidade com média de várias amostras, reduzindo o ruído
     típico do ADC do ESP32 e do próprio sensor capacitivo.

  5) JSON serializado direto no stream (Serial / SerialBT), sem montar uma
     String intermediária — evita fragmentação de heap em uso prolongado.

  6) Calibração de umidade e re-tara em campo via comando Bluetooth,
     sem precisar regravar o firmware (envie 'S', 'W' ou 'T').

  7) JSON separa "inclinacao" (X/Y, referenciada a gravidade, estável) de
     "rotacao_z" (heading em torno do eixo vertical). O acelerômetro não
     consegue corrigir o eixo Z, então ele vem de integração pura do
     giroscópio e vai se afastar de zero continuamente com o tempo, mesmo
     parado - isso é uma limitação física de IMU sem magnetômetro, não um
     bug. Por isso ele não entra no cálculo de risco/alerta.

  8) JSON manda "umidade" (% calibrado, para o card do dashboard) E
     "umidade_raw" (ADC bruto, sem calibração). O motivo: o dataset do
     Edge Impulse foi coletado em ADC bruto (~3100-3250 no Monitor Serial),
     não em %. Se o modelo treinado nessa escala receber "umidade" (0-100)
     na hora da inferência, os valores vão parar numa faixa completamente
     diferente da que ele aprendeu, e a classificação vira lixo silencioso.
     "umidade_raw" existe pra alimentar o modelo com a MESMA escala do
     treino; "umidade" continua existindo só para o ser humano ler o card.

  9) Inferência do TinyML rodando LOCAL no ESP32 (biblioteca exportada do
     Edge Impulse: SlopeGuard_inferencing). O modelo foi treinado com
     janelas de 20 amostras a 10Hz (2 segundos) de "angulo_x, angulo_y,
     umidade_raw" - por isso o loop mudou de "manda uma leitura a cada 2s"
     para "acumula 20 amostras a 100ms de intervalo, roda a inferência no
     fim da janela, manda o resultado". O JSON de saída ganha o campo
     "risco" ("baixo"/"medio"/"alto"/"indisponivel") e "risco_confianca"
     (a probabilidade que a rede deu pra essa classe). O dashboard não
     recalcula mais o risco sozinho a partir de limiares fixos - ele
     confia no que o ESP32 já classificou, e só aplica por cima o ajuste
     da previsão de chuva (isso fica no lado do dashboard, ver comentário
     lá). Sem MPU (modo degradado), não tem inferência possível (o modelo
     precisa dos 3 eixos juntos) - o campo "risco" vira "indisponivel" e o
     sistema volta a mandar só a umidade, no ritmo antigo de 2s.

  Observação de segurança: o BluetoothSerial usa Bluetooth Classic (SPP)
  sem autenticação por padrão. Isso não foi alterado aqui porque mudaria o
  protocolo de pareamento esperado pelo app receptor — mas para uso em
  campo/produção vale avaliar um PIN fixo ou migrar para BLE com bonding.
*/

#include <Wire.h>
#include <MPU6050_light.h>
#include <ArduinoJson.h>
#include "BluetoothSerial.h"
#include <Preferences.h>
#include <esp_task_wdt.h>
#include <SlopeGuard_inferencing.h>  // biblioteca exportada do Edge Impulse (Arduino library .zip)

#if !defined(CONFIG_BT_ENABLED) || !defined(CONFIG_BLUEDROID_ENABLED)
#error Bluetooth nao esta habilitado para este board. Ajuste em Tools > Partition Scheme / Board.
#endif

// ---------------------------------------------------------------------------
// Hardware
// ---------------------------------------------------------------------------
const int PINO_SENSOR_UMIDADE = 35;   // ADC1_CH7: nao conflita com WiFi/BT (evite pinos ADC2)
const int PINO_LED_STATUS     = 2;    // LED onboard na maioria das devkits ESP32 - ajuste para sua placa

// ---------------------------------------------------------------------------
// Calibracao padrao de umidade (usada apenas se nao houver nada salvo na NVS)
// ---------------------------------------------------------------------------
const int UMIDADE_SECO_PADRAO    = 3245;
const int UMIDADE_MOLHADO_PADRAO = 1150;

// ---------------------------------------------------------------------------
// Parametros de operacao
// ---------------------------------------------------------------------------
const unsigned long INTERVALO_ENVIO_DEGRADADO_MS = 2000; // ritmo de envio so-umidade, quando o MPU falha
const uint8_t  AMOSTRAS_UMIDADE   = 15;   // leituras usadas na media do ADC
const uint8_t  MAX_TENTATIVAS_MPU = 5;    // tentativas de inicializacao do MPU6050
const uint32_t WDT_TIMEOUT_S      = 8;    // watchdog: reinicia se o loop travar por mais que isso

// A janela de amostragem do modelo (tamanho, numero de eixos, intervalo em ms)
// vem direto da biblioteca exportada do Edge Impulse - nao redigite esses
// numeros a mao, ou uma janela diferente da que o modelo foi treinado vai
// gerar uma classificacao sem sentido.
const uint16_t AMOSTRAS_POR_JANELA   = EI_CLASSIFIER_RAW_SAMPLE_COUNT;      // 20 (2s a 10Hz)
const uint8_t  EIXOS_POR_AMOSTRA     = EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME; // 3 (x, y, umidade_raw)
const unsigned long INTERVALO_AMOSTRA_MS = EI_CLASSIFIER_INTERVAL_MS;      // 100 (10Hz)

BluetoothSerial SerialBT;
MPU6050 mpu(Wire);
Preferences prefs;

unsigned long tempoUltimoEnvioDegradado = 0;
unsigned long tempoUltimaAmostra = 0;
int   umidadeSeco;
int   umidadeMolhado;
float taraX = 0, taraY = 0, taraZ = 0;
bool  sensorMpuOk = false;

// Buffer da janela de inferencia e "ultima leitura conhecida" de cada eixo,
// usada tanto para alimentar o modelo quanto para preencher os cards
// numericos do dashboard (visor humano) sem precisar ler o sensor 2x.
float    bufferInferencia[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE];
uint16_t amostrasColetadas = 0;
float ultimoAnguloX = 0, ultimoAnguloY = 0, ultimaRotacaoZ = 0;
float ultimaUmidadePercentual = 0;

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  pinMode(PINO_LED_STATUS, OUTPUT);
  digitalWrite(PINO_LED_STATUS, LOW);

  prefs.begin("slopeguard", false);
  carregarCalibracaoUmidade();

  Wire.begin();
  sensorMpuOk = inicializarMPU();

  if (sensorMpuOk) {
    carregarOuDefinirTara();
    Serial.println("[OK] MPU6050 pronto e referencia de instalacao carregada.");
  } else {
    Serial.println("[FALHA] MPU6050 nao respondeu apos varias tentativas.");
    Serial.println("Operando em modo degradado: apenas umidade sera reportada.");
  }

  if (SerialBT.begin("SlopeGuard_ESP32")) {
    Serial.println("Bluetooth ativo. Nome: SlopeGuard_ESP32");
  } else {
    Serial.println("[AVISO] Falha ao iniciar Bluetooth. Dados apenas via Serial USB.");
  }

  configurarWatchdog();
}

// ---------------------------------------------------------------------------
void loop() {
  esp_task_wdt_reset();

  if (sensorMpuOk) {
    // CRITICO: o update precisa rodar na velocidade maxima do loop, sem delays,
    // para o filtro complementar da biblioteca funcionar bem.
    mpu.update();
  } else {
    // Sem MPU disponivel: pisca o LED continuamente para sinalizar falha de hardware
    digitalWrite(PINO_LED_STATUS, (millis() / 250) % 2);
  }

  processarComandosBT();

  unsigned long agora = millis();

  if (sensorMpuOk) {
    // Modo normal: acumula amostras a 10Hz (mesma taxa da coleta de dataset).
    // A cada 20 amostras (2s), coletarAmostraParaInferencia() ja dispara a
    // classificacao e o envio sozinho - nao precisa de outro temporizador aqui.
    if (agora - tempoUltimaAmostra >= INTERVALO_AMOSTRA_MS) {
      tempoUltimaAmostra = agora;
      coletarAmostraParaInferencia();
    }
  } else {
    // Modo degradado: sem MPU nao ha como montar a janela de 3 eixos que o
    // modelo espera - a inferencia fica indisponivel, so a umidade continua
    // sendo reportada, no ritmo antigo de 2s.
    if (agora - tempoUltimoEnvioDegradado >= INTERVALO_ENVIO_DEGRADADO_MS) {
      tempoUltimoEnvioDegradado = agora;
      ultimaUmidadePercentual = lerUmidade();
      enviarLeitura("indisponivel", 0.0f);
    }
  }
}

// ---------------------------------------------------------------------------
// MPU6050
// ---------------------------------------------------------------------------
bool inicializarMPU() {
  byte status = 1;
  for (uint8_t tentativa = 1; tentativa <= MAX_TENTATIVAS_MPU && status != 0; tentativa++) {
    status = mpu.begin();
    Serial.printf("MPU6050: tentativa %u/%u, status %d\n", tentativa, MAX_TENTATIVAS_MPU, status);
    if (status != 0) delay(300);
  }
  if (status != 0) return false;

  Serial.println("Calibrando bias do sensor. Nao mova a placa...");
  delay(1000);
  mpu.calcOffsets();

  // 0.99 da mais peso ao giroscopio no filtro complementar nativo,
  // ignorando vibracoes curtas da mesa e focando na inclinacao real.
  mpu.setFilterGyroCoef(0.99);

  unsigned long t0 = millis();
  while (millis() - t0 < 2000) {
    mpu.update();
  }
  return true;
}

void carregarOuDefinirTara() {
  if (prefs.getBool("temTara", false)) {
    taraX = prefs.getFloat("taraX", 0);
    taraY = prefs.getFloat("taraY", 0);
    taraZ = prefs.getFloat("taraZ", 0);
    Serial.println("Tara (Ponto 0 de instalacao) carregada da memoria interna.");
  } else {
    definirNovaTara();
    Serial.println("Nenhuma tara salva. Ponto 0 de instalacao definido agora.");
  }
}

// So deve ser chamada na instalacao fisica (ou via comando BT 'T'):
// grava a inclinacao atual como o novo Ponto 0 absoluto da maquete/talude.
void definirNovaTara() {
  taraX = mpu.getAngleX();
  taraY = mpu.getAngleY();
  taraZ = mpu.getAngleZ();
  prefs.putFloat("taraX", taraX);
  prefs.putFloat("taraY", taraY);
  prefs.putFloat("taraZ", taraZ);
  prefs.putBool("temTara", true);
}

// ---------------------------------------------------------------------------
// Umidade do solo
// ---------------------------------------------------------------------------
void carregarCalibracaoUmidade() {
  umidadeSeco    = prefs.getInt("uSeco", UMIDADE_SECO_PADRAO);
  umidadeMolhado = prefs.getInt("uMolhado", UMIDADE_MOLHADO_PADRAO);
}

float ultimaLeituraBrutaUmidade = 0; // ultima media de ADC bruto - mesma escala do dataset coletado pro TinyML

float lerUmidade() {
  long soma = 0;
  for (uint8_t i = 0; i < AMOSTRAS_UMIDADE; i++) {
    soma += analogRead(PINO_SENSOR_UMIDADE);
    delayMicroseconds(200);
  }
  float leituraMedia = (float)soma / AMOSTRAS_UMIDADE;
  ultimaLeituraBrutaUmidade = leituraMedia;
  float porcentagem = (leituraMedia - umidadeSeco) * 100.0f / (umidadeMolhado - umidadeSeco);
  return constrain(porcentagem, 0.0f, 100.0f);
}

// ---------------------------------------------------------------------------
// Inferencia do TinyML (Edge Impulse)
// ---------------------------------------------------------------------------

// Chamada a cada 100ms (10Hz) quando o MPU esta OK. Guarda uma amostra na
// janela e, quando ela completa 20 amostras (2 segundos), roda a inferencia
// e envia o resultado - tudo dentro dessa mesma chamada, sem bloquear o loop
// por mais que o tempo normal de uma iteracao.
void coletarAmostraParaInferencia() {
  ultimoAnguloX = mpu.getAngleX() - taraX;
  ultimoAnguloY = mpu.getAngleY() - taraY;
  ultimaRotacaoZ = mpu.getAngleZ() - taraZ;
  ultimaUmidadePercentual = lerUmidade(); // efeito colateral: atualiza ultimaLeituraBrutaUmidade

  // A ordem aqui TEM que bater com EI_CLASSIFIER_FUSION_AXES_STRING
  // ("angulo_x + angulo_y + umidade_raw"), na mesma ordem, com o valor BRUTO
  // de umidade (nao o %) - e a mesma escala usada para gravar o dataset.
  uint16_t indiceBase = amostrasColetadas * EIXOS_POR_AMOSTRA;
  bufferInferencia[indiceBase + 0] = ultimoAnguloX;
  bufferInferencia[indiceBase + 1] = ultimoAnguloY;
  bufferInferencia[indiceBase + 2] = ultimaLeituraBrutaUmidade;
  amostrasColetadas++;

  if (amostrasColetadas >= AMOSTRAS_POR_JANELA) {
    rodarInferenciaEEnviar();
    amostrasColetadas = 0;
  }
}

// Roda o modelo treinado em cima da janela cheia e manda o resultado.
void rodarInferenciaEEnviar() {
  signal_t sinal;
  int erroSinal = numpy::signal_from_buffer(bufferInferencia, EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE, &sinal);
  if (erroSinal != 0) {
    Serial.printf("[ERRO] signal_from_buffer: %d\n", erroSinal);
    return;
  }

  ei_impulse_result_t resultado = { 0 };
  int erroClassificacao = run_classifier(&sinal, &resultado, false /* debug_nn */);
  if (erroClassificacao != EI_IMPULSE_OK) {
    Serial.printf("[ERRO] run_classifier: %d\n", erroClassificacao);
    return;
  }

  // Acha a classe com maior probabilidade entre baixo/medio/alto.
  const char* rotuloVencedor = "desconhecido";
  float confiancaVencedora = 0.0f;
  for (size_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
    if (resultado.classification[i].value > confiancaVencedora) {
      confiancaVencedora = resultado.classification[i].value;
      rotuloVencedor = resultado.classification[i].label;
    }
  }

  enviarLeitura(rotuloVencedor, confiancaVencedora);
}

// ---------------------------------------------------------------------------
// Comandos remotos via Bluetooth (calibracao em campo, sem regravar o firmware)
//   'S' -> grava a leitura atual como ponto de solo SECO
//   'W' -> grava a leitura atual como ponto de solo MOLHADO
//   'T' -> re-tara o MPU6050 (novo Ponto 0 de instalacao)
// ---------------------------------------------------------------------------
void processarComandosBT() {
  while (SerialBT.available()) {
    char c = SerialBT.read();
    switch (c) {
      case 'S': case 's':
        umidadeSeco = analogRead(PINO_SENSOR_UMIDADE);
        prefs.putInt("uSeco", umidadeSeco);
        SerialBT.printf("{\"evento\":\"calibracao_seco\",\"valor\":%d}\n", umidadeSeco);
        break;
      case 'W': case 'w':
        umidadeMolhado = analogRead(PINO_SENSOR_UMIDADE);
        prefs.putInt("uMolhado", umidadeMolhado);
        SerialBT.printf("{\"evento\":\"calibracao_molhado\",\"valor\":%d}\n", umidadeMolhado);
        break;
      case 'T': case 't':
        if (sensorMpuOk) {
          definirNovaTara();
          SerialBT.println("{\"evento\":\"tara_atualizada\"}");
        }
        break;
      default:
        break;
    }
  }
}

// ---------------------------------------------------------------------------
// Envio de dados
// ---------------------------------------------------------------------------
// "risco" vem do modelo do Edge Impulse ("baixo"/"medio"/"alto"), ou
// "indisponivel" quando o MPU falhou e nao ha janela valida pra classificar.
// "confianca" e a probabilidade que a rede deu pra essa classe (0.0 a 1.0).
void enviarLeitura(const char* risco, float confianca) {
  JsonDocument doc;
  doc["timestamp_ms"] = millis();
  doc["umidade"] = ultimaUmidadePercentual;        // % calibrado - para exibir no card do dashboard
  doc["umidade_raw"] = ultimaLeituraBrutaUmidade;  // ADC bruto - mesma escala do CSV coletado pro TinyML
  doc["mpu_ok"] = sensorMpuOk;
  doc["risco"] = risco;
  doc["risco_confianca"] = confianca;

  if (sensorMpuOk) {
    // X e Y: inclinacao real (referenciada a gravidade pelo acelerometro) - estavel no tempo.
    doc["inclinacao"]["x"] = ultimoAnguloX;
    doc["inclinacao"]["y"] = ultimoAnguloY;

    // Z: rotacao (heading) em torno do eixo vertical. O acelerometro NAO consegue
    // observar essa rotacao (girar em Z nao muda a direcao da gravidade), entao
    // esse valor vem de integracao pura do giroscopio e VAI se afastar de zero
    // continuamente com o tempo, mesmo com o sensor parado. Isso e uma limitacao
    // fisica de IMU sem magnetometro, nao um bug - por isso fica fora do campo
    // "inclinacao" e nao entra como feature separada de risco (ela ja alimentou
    // o modelo antes, mas so como parte da janela, nao usada nesse projeto).
    doc["rotacao_z"] = ultimaRotacaoZ;
  }

  serializeJson(doc, Serial);
  Serial.println();

  if (SerialBT.hasClient()) {
    serializeJson(doc, SerialBT);
    SerialBT.println();
  }
}

// ---------------------------------------------------------------------------
// Watchdog de tarefa
// ---------------------------------------------------------------------------
void configurarWatchdog() {
  // API valida para Arduino-ESP32 core 3.x (baseado em ESP-IDF 5.x).
  // Em core 2.x, troque este bloco por:
  //   esp_task_wdt_init(WDT_TIMEOUT_S, true);
  //   esp_task_wdt_add(NULL);
  esp_task_wdt_deinit(); // remove a config padrao que o core ja inicializa
  esp_task_wdt_config_t wdtConfig = {
    .timeout_ms = WDT_TIMEOUT_S * 1000,
    .idle_core_mask = (1 << portNUM_PROCESSORS) - 1,
    .trigger_panic = true
  };
  esp_task_wdt_init(&wdtConfig);
  esp_task_wdt_add(NULL);
}
