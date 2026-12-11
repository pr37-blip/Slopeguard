/* ============================================================
   SlopeGuard: FIRMWARE ÚNICO (ESP32 + MPU6050 + sensor de umidade + vibracall)
   Versão 08/10-J (apresentação). O que mudou está no HISTÓRICO, no fim do arquivo.

   POR QUE ALVO E NÃO PWM: a estrutura tem ressonância, e ela muda com a mesa e o lugar. O mesmo PWM 140
   deu 86 mg numa sala e 25 mg na outra. O modelo aprende mg, não PWM. Então cada nível tem um ALVO em mg
   (ALVO_MG) e o comando C mede a curva e acha sozinho o PWM que dá cada alvo ALI, naquela mesa. O resultado
   fica salvo na memória do ESP32 (sobrevive a reset e a desligar). Mudou de lugar: mande C de novo.

   Modos (MODO_COLETA, USAR_MODELO e USAR_REGRA, logo abaixo):
     MODO_COLETA 1                    coleta: "vibracao,umidade_raw" a 50 Hz (Data Forwarder ou Monitor Serial)
     MODO_COLETA 0, sem modelo/regra  só dados: 1 JSON por segundo, sem risco (testa Bluetooth e dashboard)
     MODO_COLETA 0 + USAR_MODELO 1    inferência TinyML: o modelo classifica o risco, 1 JSON por segundo
     MODO_COLETA 0 + USAR_REGRA 1     regra: a matriz vibração x umidade classifica o risco, mesmo JSON (+ "fonte":"regra")
   A aquisição (leitura do MPU, filtros, vibração, umidade) é o MESMO código em todos os modos: o modelo vê
   na feira exatamente o tipo de número com que foi treinado.

   Bibliotecas: MPU6050_light (rfetick). Wire, Preferences e BluetoothSerial já vêm no core do ESP32.

   Arduino IDE: Ferramentas > Partition Scheme > "Huge APP (3MB No OTA)". Bluetooth + modelo não cabem na padrão.

   Estabilidade (08/10): AJUSTE_AUTOMATICO segura M1 e M2 no alvo em mg (bateria descarregando, motor esquentando,
   mesa nova), e a saída do modelo é suavizada (média de 2 s + confirmação). IGNORAR_BATIDAS: quando alguém bate ou
   encosta na mesa, o risco anterior é mantido até o sinal estabilizar (e a batida não entra no C nem no ajuste).

   Comandos (uma linha, Enter; maiúscula ou minúscula), pela USB ou pelo Bluetooth. A resposta volta por onde chegou.
     M0 / M1 / M2   vibração baixa / média / alta (PWM calibrado de cada nível)
     C              CALIBRAÇÃO: mede a curva (~100 s), acha o PWM de cada ALVO_MG, confere e salva. Termina em M0
     I              mostra os níveis atuais (alvo, PWM, se está calibrado)
     V              só mede e imprime a curva força x vibração (~90 s), sem salvar nada. Termina em M0
     A<0..100>      atividade: % do tempo ligado, em ciclos de 1 s, com a força do nível alto
     P<0..255>      motor contínuo nessa força (limitado a PWM_LIMITE)
     G<0..3>        alcance do acelerômetro (0=2g 1=4g 2=8g 3=16g). Só no modo coleta, só para bancada
     F              relatório de falhas desde o boot
   Linhas que começam com # são mensagens, não dados.
   ============================================================ */
#include <Wire.h>
#include <MPU6050_light.h>
#include <Preferences.h>        // memória do ESP32 (já vem no core): guarda a calibração

// Tipo usado em funções: fica AQUI no topo porque a Arduino IDE cria os protótipos das funções antes do resto do código.
enum class Medicao : uint8_t { NENHUMA, CURVA, CALIBRACAO, CONFERENCIA };   // comando em andamento (V, C)

// ---------- 1. MODO ----------
#define MODO_COLETA 0           // 1 = coleta | 0 = dados / inferência
#define USAR_MODELO 1           // só fora da coleta: troque para 1 depois de instalar a biblioteca do Edge Impulse
#define AJUSTE_AUTOMATICO 1     // 1 = em M1/M2 o ESP32 corrige a força sozinho para manter a vibração no ALVO_MG
#define IGNORAR_BATIDAS 1       // 1 = batida/encostada na mesa não muda o risco (mantém o último por até BATIDA_MAX_MS)
#define USAR_REGRA 0            // PLANO B sem modelo (com USAR_MODELO 0): classifica pela matriz vibração x umidade, mesmo JSON.
                                //     Se usar, diga na apresentação que é REGRA (o JSON leva "fonte":"regra").
#define BLUETOOTH_NA_COLETA 1   // 1 = rádio Bluetooth ligado também na coleta, para o treino ter as mesmas condições
                                //     elétricas da inferência (consumo, ruído no ADC). Bônus: dá para mandar M0/M1/M2
                                //     pelo Bluetooth enquanto o Data Forwarder ocupa a USB.

#define USA_BLUETOOTH (!MODO_COLETA || BLUETOOTH_NA_COLETA)
#if USA_BLUETOOTH
  #include "BluetoothSerial.h"
#endif
#if !MODO_COLETA && USAR_MODELO
  #include <SlopeGuard_inferencing.h>   // TROQUE pelo nome real (Sketch > Incluir biblioteca: o .h que termina em _inferencing.h)
#endif

// ---------- 2. CONFIGURAÇÃO ----------
constexpr int PINO_UMIDADE = 35;     // ADC1: funciona com o Bluetooth ligado
constexpr int PINO_LED     = 2;
constexpr int PINO_MOTOR   = 26;     // base do BC337 (resistor de 1 kΩ)

// Níveis: ALVO de vibração em mg. Baixa = motor parado (o alvo 0 não é usado).
// Com terra (07/10): parado ~4,5 mg; a curva sobe até ~22 mg (PWM 150 a 160). Sem terra o pico chegava a 54 mg.
// Regra para escolher: M1 ~ parado + 4 a 6 mg; M2 ~ 70% do maior valor da curva. O comando C sugere se precisar.
// Depois de gravar o dataset, NÃO mude os alvos (o modelo aprendeu estes mg). Mudar de lugar: só mande C.
constexpr float ALVO_MG[3]    = {0.0f, 8.0f, 13.5f};   // NÃO MUDE: o modelo aprendeu M1 de 6,3 a 9,3 mg e M2 de 11,3 a 15,5 mg
constexpr int   PWM_PADRAO[3] = {0, 85, 105};          // usados só até a primeira calibração (C)

// Regra (USAR_REGRA 1): valores BRUTOS de umidade das 3 zonas (o ADC CAI quando molha). Refez as zonas: troque aqui.
constexpr int UMID_RAW_SECO = 1850, UMID_RAW_UMIDO = 1370, UMID_RAW_SATURADO = 1110;   // logs de 07/10 (limites 1610 e 1240)
constexpr float VIB_PARADO_REF_MG = 4.4f;   // parado medido pelo C (linha "#CAL parado=")
constexpr uint8_t CONFIRMAR_REGRA = 2;      // risco novo só vale depois de 2 s seguidos: tira o "pisca" ao trocar o sensor de zona

// Motor.
constexpr unsigned long PERIODO_ATIVIDADE_MS = 1000;
constexpr int PWM_LIMITE      = 170;   // vibracall de 3 V: 170/255 de 5 V = 3,3 V. Acima disso a leitura até cai
constexpr int PWM_SEM_PARTIDA = 130;   // abaixo disso, parado, o vibracall não parte sozinho: leva um tranco
constexpr unsigned long TRANCO_MS = 120;
constexpr int PWM_HZ = 5000, PWM_BITS = 8, PWM_CANAL = 0;   // o canal só vale no core ESP32 2.x

// Nível ao ligar, para gravar com o Data Forwarder: 0, 1 ou 2 (ou mande M0/M1/M2 pelo Bluetooth).
constexpr int NIVEL_INICIAL = 0;
constexpr unsigned long ESPERA_ASSENTAR_MS = 3000;

// Curva (comandos C e V): PWMs medidos em ordem crescente. O primeiro é 0 (parado).
// Em cada passo os 2 s iniciais são descartados (motor acelerando) e os 3 s seguintes são medidos.
constexpr int CURVA_PWM[] = {0, 75, 80, 85, 90, 95, 100, 105, 110, 115, 120, 125, 130, 135, 140, 150, 160, 170};
constexpr unsigned long CURVA_ASSENTAR_MS = 2000, CURVA_MEDIR_MS = 3000;
constexpr uint32_t CURVA_MIN_PONTOS = 100;        // de 150 possíveis: menos que isso = sensor falhando, não salva
constexpr float    CAL_FOLGA_PARADO_MG = 3.0f;    // M1 precisa ficar pelo menos 3 mg acima do parado
constexpr float    CAL_TOLERANCIA = 0.20f;        // conferência: cada nível a no máximo 20% do alvo

// Compensação do ruído de fundo. O modelo aprendeu com o parado em ~4,6 mg. Se a montagem ou o lugar deixam o parado
// mais alto (mesa vibrando, ruído elétrico), o C mede o parado novo e o firmware tira só o EXCESSO, em potência:
// v_comp = raiz(v² − (parado² − 4,6²)). Ruído e vibração do motor se somam em potência, então isso devolve M0, M1 e M2
// para a escala do treino. Com o parado normal, não muda nada.
constexpr float    PARADO_TREINO_MG = 4.6f;
constexpr float    PARADO_MAX_COMPENSAVEL_MG = 9.0f;   // acima disso não é ruído de fundo: é algo chacoalhando

// Ajuste fino automático (AJUSTE_AUTOMATICO): a cada 2 s compara a MEDIANA da vibração com o alvo (a mediana ignora
// batidas na mesa) e corrige a força em poucos passos de PWM, só se o erro apontar para o mesmo lado em DUAS medições
// seguidas (uma encostada raramente dura 4 s). Não mexe se o erro for pequeno ou se a leitura for absurda.
constexpr unsigned long AJUSTE_ESPERA_MS = 3000;   // depois de trocar de nível, espera o motor estabilizar
constexpr uint8_t  AJUSTE_PONTOS     = 100;        // 2 s de pontos por correção
constexpr float    AJUSTE_ZONA_MORTA = 0.05f;      // erro abaixo de 5% do alvo: não mexe
constexpr int      AJUSTE_MAX_PASSO  = 2;          // no máximo 2 de PWM por correção
constexpr int      AJUSTE_FAIXA_PWM  = 20;         // no máximo ±20 de PWM em torno do valor calibrado pelo C
constexpr int      AJUSTE_PWM_MINIMO = 60;

// Suavização da saída do modelo: média das probabilidades das últimas 2 inferências (1 s). Com a rejeição de batidas,
// mais suavização só atrasava a resposta (ensaio simulado de 08/10: 27 de 27 situações certas, reação até ~7 s).
constexpr uint8_t  SUAVIZAR_INFERENCIAS = 2;
constexpr uint8_t  CONFIRMAR_MODELO     = 1;

// Rejeição de batidas (IGNORAR_BATIDAS). Base = mediana da vibração no último 1 s, só com pontos normais. Um ponto acima
// de BATIDA_FATOR x base + BATIDA_MARGEM_MG é batida (limites: M0 ~4,5 -> 7,4 mg; M1 ~8 -> 11,9 mg; M2 ~13,5 -> 19 mg).
// Durante a batida e até BATIDA_ESTAVEL_MS depois dela, o risco não é atualizado (fica o anterior) e o ponto não entra
// no C nem no ajuste. Se "bater" sem parar por mais de BATIDA_MAX_MS, não é batida: é vibração real, e volta a classificar.
// Depois de qualquer mudança do motor (comando ou passo do C) há BATIDA_CARENCIA_MS sem detecção (o motor acelerando).
// 1,5 s: menor que os 2 s de estabilização de cada passo do C, então a medição do C fica toda protegida.
constexpr float    BATIDA_FATOR = 1.3f, BATIDA_MARGEM_MG = 1.5f;
constexpr uint8_t  BASE_PONTOS = 50, BASE_MINIMO = 25;
constexpr unsigned long BATIDA_ESTAVEL_MS = 1500, BATIDA_MAX_MS = 5000, BATIDA_CARENCIA_MS = 1500;

// Amostragem e filtros (NÃO mude depois de gravar o dataset: o modelo aprendeu com isto).
constexpr unsigned long PERIODO_AMOSTRA_MS = 20;   // 50 Hz
constexpr int     N_LEITURAS_UMIDADE = 9;          // mediana de 9 leituras do ADC
constexpr int     N_TENTATIVAS_MPU   = 5;
constexpr int     FAIXA_ACELEROMETRO = 2;          // +-8 g
constexpr float   MAG_MIN_G          = 0.4f;       // |a| fora de [0,4 ; 2] g = leitura corrompida pelo I2C: descarta
constexpr float   MAG_MAX_G          = 2.0f;
constexpr float   OUTLIER_G          = 0.12f;      // limite de salto: OUTLIER_G + OUTLIER_K x vibração recente (g).
constexpr float   OUTLIER_K          = 5.0f;       //   parado ~0,14 g; com 85 mg ~0,55 g
constexpr float   REFERENCIA_ALFA    = 0.01f;      // referência lenta (segue a gravidade, não a vibração)
constexpr uint8_t REJEITOS_PARA_REINICIAR = 20;    // 20 saltos seguidos = o módulo mudou de posição: nova referência
constexpr uint32_t I2C_HZ            = 100000;     // 100 kHz tolera melhor o ruído do motor
constexpr bool     LEITURA_DIRETA    = true;       // true: lê só os 6 bytes do acelerômetro e checa o retorno
constexpr uint8_t  MPU_ENDERECO      = 0x68;
constexpr uint8_t  N_MEDIANA         = 5;          // mediana de 5 pontos sobre a vibração
constexpr uint16_t I2C_TIMEOUT_MS    = 5;
constexpr uint8_t  TICKS_SEM_DADOS   = 5;          // 0,1 s sem leitura válida = sensor sem resposta (normal: nunca acontece)
constexpr uint8_t  TICKS_TRAVADO     = 2;          // 2 pontos de leituras idênticas = congelado (o ruído real nunca dá variância zero)
constexpr float    VAR_TRAVADO_G2    = 1e-10f;     // soma das variâncias abaixo disto = leituras idênticas (1 LSB já dá ~3e-9)
constexpr unsigned long PERIODO_RECUPERAR_MS = 2000;   // sensor travado ou ausente: tenta reiniciar o MPU a cada 2 s
constexpr uint8_t  TICKS_JANELA_FALHAS = 50;       // a cada 1 s confere a taxa de falhas
constexpr float    LIMITE_TAXA_FALHA = 0.05f;      // mais de 5% de leituras inválidas = LED pisca rápido

#if !MODO_COLETA
constexpr unsigned long PERIODO_INFERENCIA_MS = 500;   // passo da janela deslizante (igual ao do impulse)
constexpr unsigned long PERIODO_JSON_MS       = 1000;
#endif
#if USA_BLUETOOTH
const char* NOME_BLUETOOTH = "SlopeGuard";             // o MESMO nome pareado no notebook
#endif

// Erros de configuração viram erro de compilação, não surpresa na feira.
constexpr size_t N_CURVA = sizeof(CURVA_PWM) / sizeof(CURVA_PWM[0]);
constexpr bool curvaCrescente(size_t i) { return i + 1 >= N_CURVA || (CURVA_PWM[i] < CURVA_PWM[i + 1] && curvaCrescente(i + 1)); }
static_assert(CURVA_PWM[0] == 0 && curvaCrescente(0), "CURVA_PWM deve comecar em 0 e ser crescente");
static_assert(CURVA_PWM[N_CURVA - 1] <= PWM_LIMITE, "CURVA_PWM acima de PWM_LIMITE");
static_assert(ALVO_MG[1] > 0 && ALVO_MG[2] > ALVO_MG[1], "ALVO_MG: M2 precisa ser maior que M1");
static_assert(PWM_PADRAO[1] <= PWM_LIMITE && PWM_PADRAO[2] <= PWM_LIMITE, "PWM_PADRAO acima de PWM_LIMITE");
static_assert(!(USAR_MODELO && USAR_REGRA), "Use USAR_MODELO ou USAR_REGRA, nao os dois");
static_assert(UMID_RAW_SECO > UMID_RAW_UMIDO && UMID_RAW_UMIDO > UMID_RAW_SATURADO, "UMID_RAW: seco > umido > saturado (o ADC cai quando molha)");
static_assert(CONFIRMAR_REGRA >= 1, "CONFIRMAR_REGRA deve ser pelo menos 1");
static_assert(SUAVIZAR_INFERENCIAS >= 1 && CONFIRMAR_MODELO >= 1, "Suavizacao do modelo: valores >= 1");
static_assert(AJUSTE_PONTOS % 2 == 0 && AJUSTE_MAX_PASSO >= 1 && AJUSTE_FAIXA_PWM >= AJUSTE_MAX_PASSO, "Ajuste automatico: valores invalidos");
static_assert(NIVEL_INICIAL >= 0 && NIVEL_INICIAL <= 2, "NIVEL_INICIAL deve ser 0, 1 ou 2");
static_assert(N_LEITURAS_UMIDADE % 2 == 1, "N_LEITURAS_UMIDADE deve ser impar (mediana)");
static_assert(N_MEDIANA % 2 == 1, "N_MEDIANA deve ser impar (mediana)");

// ---------- 3. ESTADO ----------
MPU6050 mpu(Wire);
bool mpuOk = false;
uint32_t recuperacoesMpu = 0;
unsigned long ultimoTick = 0;

constexpr uint8_t TAM_CMD = 12;
char cmdUsb[TAM_CMD]; uint8_t nCmdUsb = 0;
#if USA_BLUETOOTH
BluetoothSerial SerialBT;
char cmdBt[TAM_CMD]; uint8_t nCmdBt = 0;
#endif
Print* saidaMsg = &Serial;    // para onde vão as mensagens #: a porta do último comando

// ---------- 4. MOTOR ----------
int pwmAtual = 0;
int nivelMotor = 0;           // 0, 1 ou 2 (botões); -1 quando em valor livre (P, A, curva, calibração)

void motorIniciar() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PINO_MOTOR, PWM_HZ, PWM_BITS);
#else
  ledcSetup(PWM_CANAL, PWM_HZ, PWM_BITS);
  ledcAttachPin(PINO_MOTOR, PWM_CANAL);
#endif
}

void motorPwmBruto(int pwm) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(PINO_MOTOR, pwm);
#else
  ledcWrite(PWM_CANAL, pwm);
#endif
}

void motorEscrever(int pwm) {
  pwm = constrain(pwm, 0, PWM_LIMITE);
  if (pwmAtual == 0 && pwm > 0 && pwm < PWM_SEM_PARTIDA) {   // do repouso para força baixa: tranco de partida.
    motorPwmBruto(PWM_LIMITE);                               // Bloqueia ~120 ms de propósito: esses pontos são pulados
    delay(TRANCO_MS);                                        // e o pico do tranco nunca entra nos dados.
  }
  pwmAtual = pwm;
  motorPwmBruto(pwm);
}

int atividadePct = 0;         // 0 = parado, 100 = contínuo, entre os dois = pulsos de PERIODO_ATIVIDADE_MS
int pwmLigado = 0;            // força quando ligado
unsigned long inicioCiclo = 0;

void atualizarMotor() {       // a cada volta do loop
  int alvo = 0;
  if (atividadePct >= 100) alvo = pwmLigado;
  else if (atividadePct > 0) {
    const unsigned long fase = (millis() - inicioCiclo) % PERIODO_ATIVIDADE_MS;
    if (fase * 100UL < (unsigned long)atividadePct * PERIODO_ATIVIDADE_MS) alvo = pwmLigado;
  }
  if (alvo != pwmAtual) motorEscrever(alvo);
}

// Ruído de fundo: parado medido no último C e o excesso em relação ao treino (mg²).
float paradoCalibrado = PARADO_TREINO_MG;
float excessoRuido2 = 0;
float excessoDe(float parado) {
  const float p = fminf(parado, PARADO_MAX_COMPENSAVEL_MG);
  return p > PARADO_TREINO_MG ? p * p - PARADO_TREINO_MG * PARADO_TREINO_MG : 0.0f;
}
float compensarMg(float mg, float excesso) {
  if (excesso <= 0) return mg;
  const float piso = 0.5f * PARADO_TREINO_MG, c2 = mg * mg - excesso;
  return c2 > piso * piso ? sqrtf(c2) : piso;
}

// PWM de cada nível: vem da calibração salva (comando C). Sem calibração, usa PWM_PADRAO.
int pwmNiveis[3] = {PWM_PADRAO[0], PWM_PADRAO[1], PWM_PADRAO[2]};
bool calibrado = false;
Preferences prefs;

void carregarCalibracao() {
  prefs.begin("slopeguard", true);
  const bool ok = prefs.getBool("ok", false);
  const float a1 = prefs.getFloat("alvo1", -1), a2 = prefs.getFloat("alvo2", -1);
  const int p1 = prefs.getInt("pwm1", -1), p2 = prefs.getInt("pwm2", -1);
  paradoCalibrado = prefs.getFloat("parado", PARADO_TREINO_MG);
  prefs.end();
  // Só vale se foi feita com os MESMOS alvos de agora (trocou ALVO_MG = precisa de um C novo).
  calibrado = ok && a1 == ALVO_MG[1] && a2 == ALVO_MG[2] && p1 > 0 && p2 > p1 && p2 <= PWM_LIMITE;
  if (calibrado) { pwmNiveis[1] = p1; pwmNiveis[2] = p2; }
  else paradoCalibrado = PARADO_TREINO_MG;
  excessoRuido2 = excessoDe(paradoCalibrado);
}

void salvarCalibracao() {
  prefs.begin("slopeguard", false);
  prefs.putFloat("alvo1", ALVO_MG[1]); prefs.putFloat("alvo2", ALVO_MG[2]);
  prefs.putInt("pwm1", pwmNiveis[1]);  prefs.putInt("pwm2", pwmNiveis[2]);
  prefs.putFloat("parado", paradoCalibrado);
  prefs.putBool("ok", true);
  prefs.end();
  calibrado = true;
}

int correcaoPwm[3] = {0, 0, 0};    // somada ao PWM calibrado pelo ajuste automático
unsigned long inicioNivel = 0;     // quando o nível atual começou (o ajuste espera o motor estabilizar)

void marcarMudancaMotor();          // seção 7b (rejeição de batidas)

void definirNivel(int nivel) {
  marcarMudancaMotor();
  nivelMotor = nivel;
  inicioNivel = millis();
  pwmLigado = nivel > 0 ? constrain(pwmNiveis[nivel] + correcaoPwm[nivel], 0, PWM_LIMITE) : 0;
  atividadePct = pwmLigado > 0 ? 100 : 0;
  inicioCiclo = millis();
  atualizarMotor();
}
void definirPwmLivre(int pwm) { marcarMudancaMotor(); nivelMotor = -1; pwmLigado = constrain(pwm, 0, PWM_LIMITE); atividadePct = 100; atualizarMotor(); }
void definirAtividade(int pct) {   // pulsos de 1 s com a força do M2 (no mínimo a que parte sozinha: sem tranco a cada ciclo)
  marcarMudancaMotor(); nivelMotor = -1; pwmLigado = max(pwmNiveis[2], PWM_SEM_PARTIDA); atividadePct = constrain(pct, 0, 100); atualizarMotor();
}

// ---------- 5. VIBRAÇÃO ----------
// Entre dois pontos de 20 ms o MPU é lido ~20 vezes. A vibração do ponto é a raiz da soma das variâncias dos 3 eixos:
// tira a gravidade e o offset, não depende de como o MPU está virado e vê vibração em qualquer direção.
// Cada leitura entra DESLOCADA pela primeira leitura do ponto: a variância é exatamente a mesma, mas em float32
// a conta "soma dos quadrados / n - média²" não perde mais precisão no eixo da gravidade (~1 g).
float somaX = 0, somaX2 = 0, somaY = 0, somaY2 = 0, somaZ = 0, somaZ2 = 0;
float baseX = 0, baseY = 0, baseZ = 0;
uint32_t nAmostras = 0;
uint8_t ticksParado = 0, ticksSemDados = 0;
float ultimaVib = 0;
uint32_t leiturasInvalidas = 0, leiturasTotais = 0, ticksAtrasados = 0, rejeitosSalto = 0;   // desde o boot (F)
uint32_t janFalhas = 0, janTotal = 0;          // janela de 1 s (LED)
uint32_t jsonFalhas = 0, jsonTotal = 0;        // janela do JSON (falhas_pct)
bool falhaAlta = false;
float vibRefG = 0;                             // vibração recente em g (limite adaptativo do salto)
float refX = 0, refY = 0, refZ = 0;            // referência lenta da aceleração
bool refOk = false;
uint8_t rejeitosSeguidos = 0;
float lsbPorG = 16384.0f / (float)(1 << FAIXA_ACELEROMETRO);

void zerarAcumuladores() { somaX = somaX2 = somaY = somaY2 = somaZ = somaZ2 = 0; nAmostras = 0; }

void acumularAmostra(float x, float y, float z) {
  if (nAmostras == 0) { baseX = x; baseY = y; baseZ = z; }
  x -= baseX; y -= baseY; z -= baseZ;
  somaX += x; somaX2 += x * x;
  somaY += y; somaY2 += y * y;
  somaZ += z; somaZ2 += z * z;
  nAmostras++;
}

float varianciaEixo(float soma, float soma2) {
  const float media = soma / nAmostras;
  const float v = soma2 / nAmostras - media * media;
  return v > 0 ? v : 0;
}

float fecharVibracao() {
  if (nAmostras < 2) {                         // poucas leituras válidas: mantém o último valor (sem 0 falso)
    if (ticksSemDados < 255) ticksSemDados++;
    zerarAcumuladores();
    return ultimaVib;
  }
  ticksSemDados = 0;
  const float soma = varianciaEixo(somaX, somaX2) + varianciaEixo(somaY, somaY2) + varianciaEixo(somaZ, somaZ2);
  if (soma < VAR_TRAVADO_G2) { if (ticksParado < 255) ticksParado++; } else ticksParado = 0;
  zerarAcumuladores();
  ultimaVib = sqrtf(soma);
  return ultimaVib;
}

bool sensorTravado() { return ticksParado >= TICKS_TRAVADO || ticksSemDados >= TICKS_SEM_DADOS; }
bool dadoValido()    { return mpuOk && !sensorTravado(); }

// Leitura direta dos 6 bytes do acelerômetro (registro 0x3B). Devolve false quando o I2C falha.
bool lerAccDireto(float &x, float &y, float &z) {
  Wire.beginTransmission(MPU_ENDERECO);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)MPU_ENDERECO, 6, (int)true) != 6) return false;
  int16_t r[3];
  for (int i = 0; i < 3; i++) {
    const int hi = Wire.read(), lo = Wire.read();
    if (hi < 0 || lo < 0) return false;
    r[i] = (int16_t)((hi << 8) | lo);
  }
  x = r[0] / lsbPorG; y = r[1] / lsbPorG; z = r[2] / lsbPorG;
  return true;
}

// Lê o acelerômetro e DESCARTA leituras corrompidas pelo ruído do motor no I2C:
//  1) sem resposta / resposta curta -> lerAccDireto devolve false;
//  2) bytes 0xFF ou eixo zerado: |a| sai de perto de 1 g -> filtro de módulo;
//  3) erro de bit: um eixo salta com |a| ainda plausível -> filtro de salto (adaptativo).
void lerAcelerometro() {
  float x = 0, y = 0, z = 0;
  bool ok = true;
  if (LEITURA_DIRETA) ok = lerAccDireto(x, y, z);
  else { mpu.update(); x = mpu.getAccX(); y = mpu.getAccY(); z = mpu.getAccZ(); }
  const float m2 = x * x + y * y + z * z;
  leiturasTotais++; janTotal++; jsonTotal++;
  if (!ok || m2 < MAG_MIN_G * MAG_MIN_G || m2 > MAG_MAX_G * MAG_MAX_G) {
    leiturasInvalidas++; janFalhas++; jsonFalhas++;
    return;
  }
  const float limiteSalto = OUTLIER_G + OUTLIER_K * vibRefG;
  if (!refOk) { refX = x; refY = y; refZ = z; refOk = true; }
  else if (fabsf(x - refX) > limiteSalto || fabsf(y - refY) > limiteSalto || fabsf(z - refZ) > limiteSalto) {
    if (++rejeitosSeguidos < REJEITOS_PARA_REINICIAR) {      // salto isolado: erro do I2C
      leiturasInvalidas++; rejeitosSalto++; janFalhas++; jsonFalhas++;
      return;
    }
    refX = x; refY = y; refZ = z;                            // muitos seguidos: mudou de posição de verdade
  }
  rejeitosSeguidos = 0;
  refX += REFERENCIA_ALFA * (x - refX); refY += REFERENCIA_ALFA * (y - refY); refZ += REFERENCIA_ALFA * (z - refZ);
  acumularAmostra(x, y, z);
}

// Mediana de N_MEDIANA pontos: tira picos isolados e preserva degraus reais (M0 -> M2). Atraso de 40 ms.
float histVib[N_MEDIANA];
uint8_t posVib = 0, nVib = 0;
float medianaVib(float v) {
  histVib[posVib] = v;
  posVib = (posVib + 1) % N_MEDIANA;
  if (nVib < N_MEDIANA) nVib++;
  float c[N_MEDIANA];
  for (uint8_t i = 0; i < nVib; i++) {                       // cópia ordenada (inserção)
    const float x = histVib[i]; int j = i - 1;
    while (j >= 0 && c[j] > x) { c[j + 1] = c[j]; j--; }
    c[j + 1] = x;
  }
  return c[nVib / 2];
}

void atualizarTaxaFalhas() {                                 // a cada ponto de 20 ms
  static uint8_t n = 0;
  if (++n >= TICKS_JANELA_FALHAS) {
    n = 0;
    falhaAlta = janTotal > 0 && (float)janFalhas / (float)janTotal > LIMITE_TAXA_FALHA;
    janFalhas = janTotal = 0;
  }
}

// ---------- 6. UMIDADE ----------
// Mediana de N leituras: o ADC recebe picos quando o motor liga, e a média seria puxada por eles.
float lerUmidade() {
  uint16_t v[N_LEITURAS_UMIDADE];
  for (int i = 0; i < N_LEITURAS_UMIDADE; i++) { v[i] = analogRead(PINO_UMIDADE); delayMicroseconds(30); }
  for (int i = 1; i < N_LEITURAS_UMIDADE; i++) {
    const uint16_t x = v[i]; int j = i - 1;
    while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  return (float)v[N_LEITURAS_UMIDADE / 2];
}

// ---------- 7. MPU (início e recuperação) ----------
void iniciarI2C() {
  Wire.begin();
  Wire.setClock(I2C_HZ);
  Wire.setTimeOut(I2C_TIMEOUT_MS);
}

bool iniciarMPU(int tentativas) {
  byte status = 1;
  for (int t = 1; t <= tentativas && status != 0; t++) {
    status = mpu.begin(1, FAIXA_ACELEROMETRO);
    if (status != 0 && t < tentativas) delay(300);
  }
  if (status == 0) lsbPorG = 16384.0f / (float)(1 << FAIXA_ACELEROMETRO);   // begin volta ao alcance padrão
  return status == 0;    // sem calcOffsets(): a variância já elimina o offset
}

// MPU sem resposta ou congelado: a cada 2 s solta o barramento e reinicia o sensor. Antes, travou = travou até o reset.
void tentarRecuperarMPU(unsigned long agora) {
  static unsigned long ultimaTentativa = 0;
  if (dadoValido() || agora - ultimaTentativa < PERIODO_RECUPERAR_MS) return;
  ultimaTentativa = agora;
  Wire.end();
  iniciarI2C();
  mpuOk = iniciarMPU(1);
  if (!mpuOk) return;
  recuperacoesMpu++;
  zerarAcumuladores();
  refOk = false; rejeitosSeguidos = 0;
  nVib = posVib = 0;                        // a mediana não mistura valores de antes da falha
  ticksSemDados = TICKS_SEM_DADOS;          // continua "travado" até chegar um ponto bom de verdade:
}                                           // se o sensor seguir congelado, nenhum dado repetido escapa

// ---------- 7b. REJEIÇÃO DE BATIDAS (IGNORAR_BATIDAS) ----------
float baseBuf[BASE_PONTOS];
uint8_t baseN = 0, basePos = 0;
bool pontoBatida = false;          // o ponto de 20 ms atual é batida
bool sinalPerturbado = false;      // em batida, ou há menos de BATIDA_ESTAVEL_MS da última
unsigned long ultimaBatida = 0, inicioPerturbacao = 0, ultimaMudancaMotor = 0;
uint32_t batidasIgnoradas = 0;     // quantas batidas desde o boot (aparece no F)

void reiniciarBase() { baseN = basePos = 0; sinalPerturbado = false; }
void marcarMudancaMotor() { ultimaMudancaMotor = millis(); reiniciarBase(); }

float medianaBase() {
  float c[BASE_PONTOS];
  for (uint8_t i = 0; i < baseN; i++) {
    const float x = baseBuf[i]; int j = i - 1;
    while (j >= 0 && c[j] > x) { c[j + 1] = c[j]; j--; }
    c[j + 1] = x;
  }
  return c[baseN / 2];
}

void detectarBatida(float vibG) {   // a cada ponto de 20 ms, antes de C, ajuste e saída
#if IGNORAR_BATIDAS
  const unsigned long agora = millis();
  const float v = vibG * 1000.0f;
  pontoBatida = false;
  if (!dadoValido()) return;
  if (atividadePct > 0 && atividadePct < 100) { sinalPerturbado = false; return; }   // pulsos (comando A) não são batida
  if (agora - ultimaMudancaMotor >= BATIDA_CARENCIA_MS && baseN >= BASE_MINIMO)
    pontoBatida = v > BATIDA_FATOR * medianaBase() + BATIDA_MARGEM_MG;
  if (pontoBatida) {
    if (!sinalPerturbado) { sinalPerturbado = true; inicioPerturbacao = agora; batidasIgnoradas++; }
    ultimaBatida = agora;
    if (agora - inicioPerturbacao >= BATIDA_MAX_MS) { reiniciarBase(); pontoBatida = false; }   // vibração real e contínua
    return;                                                  // ponto de batida não entra na base
  }
  if (sinalPerturbado && agora - ultimaBatida >= BATIDA_ESTAVEL_MS) sinalPerturbado = false;
  baseBuf[basePos] = v;
  basePos = (basePos + 1) % BASE_PONTOS;
  if (baseN < BASE_PONTOS) baseN++;
#else
  (void)vibG;
#endif
}

// ---------- 8. CURVA E CALIBRAÇÃO (comandos V e C) ----------
// Uma medição percorre uma lista de PWMs e tira a média da vibração em cada um.
//   V: mede CURVA_PWM e só imprime.
//   C: mede CURVA_PWM, calcula o PWM de cada alvo, CONFERE medindo M1 e M2 de novo e só então salva.
Medicao medicao = Medicao::NENHUMA;
const char* prefixoMedicao = "#VARREDURA";
int passosPwm[N_CURVA];
float mediasPasso[N_CURVA];
uint32_t pontosPasso[N_CURVA];
uint8_t nPassos = 0, passo = 0, repeticoesPasso = 0;
unsigned long inicioPasso = 0;
float somaMed = 0, soma2Med = 0;
uint32_t nMed = 0;
int pwmCalculado[3] = {0, 0, 0};
float excessoPendente = 0, paradoCalibradoPendente = PARADO_TREINO_MG;   // do C em andamento (só valem se ele der OK)

bool medindo() { return medicao != Medicao::NENHUMA; }

void iniciarPasso() {
  definirPwmLivre(passosPwm[passo]);
  inicioPasso = millis();
  repeticoesPasso = 0;
  somaMed = soma2Med = 0; nMed = 0;
}

void iniciarMedicao(Medicao m, const int *pwms, uint8_t n) {
  medicao = m; nPassos = n; passo = 0;
  for (uint8_t i = 0; i < n; i++) passosPwm[i] = pwms[i];
  prefixoMedicao = (m == Medicao::CURVA) ? "#VARREDURA" : "#CAL";
  iniciarPasso();
}

void iniciarCurva(bool calibrar) {
  const unsigned long porPasso = (CURVA_ASSENTAR_MS + CURVA_MEDIR_MS) / 1000;
  saidaMsg->printf("%s inicio: %u passos de %lu s (~%lu s). Nao encoste na estrutura nem na mesa.\n",
                   calibrar ? "#CAL" : "#VARREDURA", (unsigned)N_CURVA, porPasso,
                   (unsigned long)N_CURVA * porPasso + (calibrar ? 2 * porPasso : 0));
  iniciarMedicao(calibrar ? Medicao::CALIBRACAO : Medicao::CURVA, CURVA_PWM, N_CURVA);
}

void terminarMedicao(const char *msg) {
  medicao = Medicao::NENHUMA;
  definirNivel(0);
  zerarAcumuladores();
  saidaMsg->println(msg);
}

void pararMedicao() {                                       // outro comando chegou no meio: cancela sem salvar
  if (!medindo()) return;
  medicao = Medicao::NENHUMA;
  saidaMsg->printf("%s cancelada (nada foi salvo)\n", prefixoMedicao);
}

// PWM que dá "alvo" mg. Procura só no trecho que SOBE (do primeiro PWM até o pico) e interpola entre dois passos.
// Devolve -1 se o alvo passa do pico.
int pwmParaAlvo(float alvo, uint8_t pico) {
  for (uint8_t i = 1; i <= pico; i++) {
    if (mediasPasso[i] < alvo) continue;
    if (i == 1) return passosPwm[1];                        // o menor PWM já passa do alvo (a conferência avisa)
    const float m0 = mediasPasso[i - 1], m1 = mediasPasso[i];
    const int p0 = passosPwm[i - 1], p1 = passosPwm[i];
    return (int)lroundf(p0 + (alvo - m0) * (p1 - p0) / (m1 - m0));
  }
  return -1;
}

void concluirCalibracao() {
  for (uint8_t i = 0; i < nPassos; i++)
    if (pontosPasso[i] < CURVA_MIN_PONTOS) { terminarMedicao("#CAL FALHOU: leituras insuficientes (sensor falhando ou mesa batendo sem parar). Nada foi salvo; mande C de novo."); return; }
  // parado medido agora -> excesso de ruído; a curva inteira passa para a escala do treino
  const float parado = mediasPasso[0];
  paradoCalibradoPendente = parado;
  excessoPendente = excessoDe(parado);
  for (uint8_t i = 0; i < nPassos; i++) mediasPasso[i] = compensarMg(mediasPasso[i], excessoPendente);
  uint8_t pico = 1;
  for (uint8_t i = 2; i < nPassos; i++) if (mediasPasso[i] > mediasPasso[pico]) pico = i;
  saidaMsg->printf("#CAL parado medido=%.1f mg (o modelo aprendeu ~%.1f) | ruido extra compensado: %s | pico=%.1f mg em PWM %d\n",
                   parado, PARADO_TREINO_MG, excessoPendente > 0 ? "sim" : "nao precisa", mediasPasso[pico], passosPwm[pico]);
  if (parado > PARADO_MAX_COMPENSAVEL_MG)
    saidaMsg->printf("#CAL AVISO: parado de %.1f mg e alto demais para compensar: algo esta chacoalhando (caixinha, fios, mesa).\n", parado);
  saidaMsg->printf("#CAL curva (mg): PWM 75=%.1f | 100=%.1f | 125=%.1f | 150=%.1f\n",
                   mediasPasso[1], mediasPasso[6], mediasPasso[11], mediasPasso[15]);

  bool ok = true;
  for (int n = 1; n <= 2; n++) {
    pwmCalculado[n] = pwmParaAlvo(ALVO_MG[n], pico);
    if (pwmCalculado[n] < 0) {
      saidaMsg->printf("#CAL ERRO: o motor nao chega a %.1f mg (M%d) nesta montagem: o maximo foi %.1f mg. Algo esta amortecendo ou segurando a chapa.\n",
                       ALVO_MG[n], n, mediasPasso[pico]);
      ok = false;
    }
  }
  if (ok && pwmCalculado[2] <= pwmCalculado[1]) {
    saidaMsg->printf("#CAL ERRO: ja na forca minima (PWM %d) a estrutura vibra %.1f mg, mais que o M1 (%.1f mg). Algo esta solto e chacoalhando com o motor (caixinha, fios, tampa). Firme e mande C de novo.\n",
                     passosPwm[1], mediasPasso[1], ALVO_MG[1]);
    ok = false;
  }
  if (!ok) { terminarMedicao("#CAL nada foi salvo (a calibracao anterior continua valendo). NAO mude o ALVO_MG: corrija o motivo acima e mande C de novo."); return; }

  saidaMsg->printf("#CAL calculado: M1 = PWM %d, M2 = PWM %d. Conferindo (10 s)...\n", pwmCalculado[1], pwmCalculado[2]);
  const int conferir[2] = {pwmCalculado[1], pwmCalculado[2]};
  iniciarMedicao(Medicao::CONFERENCIA, conferir, 2);
}

void concluirConferencia() {
  bool ok = true;
  for (int n = 1; n <= 2; n++) {
    const float m = compensarMg(mediasPasso[n - 1], excessoPendente);
    const bool bom = pontosPasso[n - 1] >= CURVA_MIN_PONTOS && fabsf(m - ALVO_MG[n]) <= CAL_TOLERANCIA * ALVO_MG[n];
    saidaMsg->printf("#CAL conferencia M%d: PWM %d deu %.1f mg (alvo %.1f) %s\n", n, pwmCalculado[n], m, ALVO_MG[n], bom ? "ok" : "FORA");
    ok = ok && bom;
  }
  if (!ok) { terminarMedicao("#CAL nada foi salvo: a conferencia nao bateu. Mande C de novo, sem ninguem encostar na mesa."); return; }
  pwmNiveis[1] = pwmCalculado[1];
  pwmNiveis[2] = pwmCalculado[2];
  correcaoPwm[1] = correcaoPwm[2] = 0;
  paradoCalibrado = paradoCalibradoPendente;
  excessoRuido2 = excessoPendente;
  salvarCalibracao();
  terminarMedicao("#CAL OK e SALVA na memoria do ESP32. Motor em M0.");
}

void medicaoTick(float vibG) {                              // a cada ponto de 20 ms
  if (!medindo()) return;
  const unsigned long t = millis() - inicioPasso;
  if (t < CURVA_ASSENTAR_MS) return;
  if (dadoValido() && !pontoBatida) { const float mg = vibG * 1000.0f; somaMed += mg; soma2Med += mg * mg; nMed++; }
  if (t < CURVA_ASSENTAR_MS + CURVA_MEDIR_MS) return;
  if (nMed < CURVA_MIN_PONTOS && repeticoesPasso < 3) {     // batidas na mesa tiraram pontos demais: mede o passo de novo
    repeticoesPasso++;
    inicioPasso = millis() - CURVA_ASSENTAR_MS;
    somaMed = soma2Med = 0; nMed = 0;
    return;
  }
  const float media  = nMed ? somaMed / nMed : 0.0f;
  const float desvio = nMed > 1 ? sqrtf(fmaxf(0.0f, soma2Med / nMed - media * media)) : 0.0f;
  mediasPasso[passo] = media;
  pontosPasso[passo] = nMed;
  if (medicao != Medicao::CONFERENCIA)
    saidaMsg->printf("%s pwm=%d media=%.1f mg desvio=%.1f pontos=%lu\n", prefixoMedicao, passosPwm[passo], media, desvio, (unsigned long)nMed);
  if (++passo < nPassos) { iniciarPasso(); return; }
  switch (medicao) {
    case Medicao::CURVA:       terminarMedicao("#VARREDURA fim (motor em M0)"); break;
    case Medicao::CALIBRACAO:  concluirCalibracao(); break;
    case Medicao::CONFERENCIA: concluirConferencia(); break;
    default: break;
  }
}

void imprimirNiveis() {
  saidaMsg->printf("#NIVEIS %s | M1: alvo %.1f mg = PWM %d (ajuste %+d) | M2: alvo %.1f mg = PWM %d (ajuste %+d) | parado calibrado %.1f mg (%s)\n",
                   calibrado ? "calibrado (salvo)" : "SEM CALIBRACAO, mande C", ALVO_MG[1], pwmNiveis[1], correcaoPwm[1],
                   ALVO_MG[2], pwmNiveis[2], correcaoPwm[2], paradoCalibrado, excessoRuido2 > 0 ? "ruido extra compensado" : "sem compensacao");
}

// Ajuste fino automático: chamado a cada ponto de 20 ms. Só age em M1/M2 (botões), fora do C/V e com o sensor ok.
void ajusteTick(float vibG) {
#if AJUSTE_AUTOMATICO
  static float buf[AJUSTE_PONTOS];
  static uint8_t n = 0;
  if (nivelMotor < 1 || medindo() || !dadoValido() || millis() - inicioNivel < AJUSTE_ESPERA_MS) { n = 0; return; }
  if (pontoBatida) return;                                  // batida não entra na mediana
  buf[n++] = vibG * 1000.0f;
  if (n < AJUSTE_PONTOS) return;
  n = 0;
  for (int i = 1; i < AJUSTE_PONTOS; i++) {                 // ordena para pegar a mediana (ignora batidas)
    const float x = buf[i]; int j = i - 1;
    while (j >= 0 && buf[j] > x) { buf[j + 1] = buf[j]; j--; }
    buf[j + 1] = x;
  }
  const float mediana = buf[AJUSTE_PONTOS / 2], alvo = ALVO_MG[nivelMotor], erro = (alvo - mediana) / alvo;
  static int8_t ladoAnterior = 0;                           // -1 = acima do alvo, +1 = abaixo, 0 = ok
  const int8_t lado = (fabsf(erro) < AJUSTE_ZONA_MORTA || mediana > 1.6f * alvo || mediana < 0.5f * alvo) ? 0 : (erro > 0 ? 1 : -1);
  const bool confirmado = lado != 0 && lado == ladoAnterior;
  ladoAnterior = lado;
  if (!confirmado) return;
  int passo = constrain((int)lroundf(erro * 20.0f), -AJUSTE_MAX_PASSO, AJUSTE_MAX_PASSO);
  if (passo == 0) passo = erro > 0 ? 1 : -1;
  const int c = constrain(correcaoPwm[nivelMotor] + passo, -AJUSTE_FAIXA_PWM, AJUSTE_FAIXA_PWM);
  const int pwm = constrain(pwmNiveis[nivelMotor] + c, AJUSTE_PWM_MINIMO, PWM_LIMITE);
  if (pwm == pwmLigado) return;
  correcaoPwm[nivelMotor] = c;
  pwmLigado = pwm;
  motorEscrever(pwm);                                       // motor já girando: sem tranco
#else
  (void)vibG;
#endif
}

// ---------- 9. COMANDOS ----------
bool lerLinha(Stream &s, char *buf, uint8_t &n) {           // true quando uma linha completa chegou
  while (s.available()) {
    const char c = (char)s.read();
    if (c == '\n' || c == '\r') { if (n > 0) { buf[n] = 0; n = 0; return true; } }
    else if (c != ' ' && n < TAM_CMD - 1) buf[n++] = (char)toupper((unsigned char)c);   // "m1 " vira "M1"
  }
  return false;
}

bool soDigitos(const char *s) {
  if (*s == 0) return false;
  for (; *s; s++) if (*s < '0' || *s > '9') return false;
  return true;
}

void imprimirFalhas() {
  saidaMsg->printf("#FALHAS invalidas=%lu (leitura ruim=%lu, salto=%lu) total=%lu (%.1f%%) atrasos=%lu reinicios_mpu=%lu batidas=%lu\n",
                   (unsigned long)leiturasInvalidas, (unsigned long)(leiturasInvalidas - rejeitosSalto),
                   (unsigned long)rejeitosSalto, (unsigned long)leiturasTotais,
                   leiturasTotais ? 100.0f * leiturasInvalidas / leiturasTotais : 0.0f,
                   (unsigned long)ticksAtrasados, (unsigned long)recuperacoesMpu, (unsigned long)batidasIgnoradas);
}

#if MODO_COLETA
bool mudarAlcance(uint8_t g) {             // só bancada: depois de gravar o dataset, NÃO use
  if (mpu.setAccConfig(g) != 0) return false;
  lsbPorG = 16384.0f / (float)(1 << g);
  refOk = false;
  return true;
}
#endif

// Devolve true se o comando foi aceito.
bool executarComando(const char *c) {
  const size_t len = strlen(c);
  const bool comNumero = len >= 2 && len <= 4 && soDigitos(c + 1);
  switch (c[0]) {
    case 'M': if (len == 2 && c[1] >= '0' && c[1] <= '2') { pararMedicao(); definirNivel(c[1] - '0'); return true; } break;
    case 'P': if (comNumero) { pararMedicao(); definirPwmLivre(atoi(c + 1)); return true; } break;
    case 'A': if (comNumero) { pararMedicao(); definirAtividade(atoi(c + 1)); return true; } break;
    case 'V': if (len == 1) { pararMedicao(); iniciarCurva(false); return true; } break;
    case 'C': if (len == 1) { pararMedicao(); iniciarCurva(true);  return true; } break;
#if MODO_COLETA
    case 'G': if (len == 2 && c[1] >= '0' && c[1] <= '3') return mudarAlcance(c[1] - '0'); break;
#endif
  }
  return false;                            // desconhecido: ignora sem mexer em nada
}

void processarComando(const char *c, Print &origem) {
  saidaMsg = &origem;
  if (strcmp(c, "F") == 0) { imprimirFalhas(); return; }
  if (strcmp(c, "I") == 0) { imprimirNiveis(); return; }
  if (!executarComando(c)) return;
  saidaMsg->printf("#OK %s atividade=%d%% pwm=%d\n", c, atividadePct, pwmAtual);
  zerarAcumuladores();                     // o próximo ponto não mistura o nível antigo com o novo
}

// ---------- 10. LED DA PLACA ----------
void atualizarLed(unsigned long agora) {
  const unsigned long meio = (!dadoValido() || falhaAlta) ? 125 : 500;   // rápido = problema, lento = vivo
  digitalWrite(PINO_LED, (agora / meio) % 2);
}

// ---------- 11. SAÍDA: CSV (coleta) ou JSON + modelo (inferência) ----------
#if MODO_COLETA

void saidaTick(float vib, float umid) {
  if (!dadoValido()) return;               // não suja o dataset com valores de um sensor travado
  char linha[32];
  snprintf(linha, sizeof(linha), "%.6f,%.0f", vib, umid);   // vibração em g (0,001 mg de resolução), umidade bruta
  Serial.println(linha);
}

#else

float somaVibSeg = 0, somaUmidSeg = 0;     // médias do último segundo (JSON)
uint32_t nSeg = 0;
bool temRisco = false;
const char* riscoAtual = "";
const char* const NOMES_RISCO[3] = {"baixo", "medio", "alto"};   // ordem das probabilidades (modelo e regra)
float confiancaAtual = 0, probBaixo = 0, probMedio = 0, probAlto = 0;
unsigned long ultimaInferencia = 0, ultimoJson = 0;

#if USAR_MODELO
// O modelo precisa bater com este firmware. Se não bater, o erro aparece AO COMPILAR.
static_assert(EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME == 2, "Modelo incompativel: esperado 2 eixos (vibracao, umidade_raw)");
static_assert(EI_CLASSIFIER_INTERVAL_MS > 18 && EI_CLASSIFIER_INTERVAL_MS < 22, "Modelo incompativel: esperado 50 Hz");
static_assert(EI_CLASSIFIER_LABEL_COUNT == 3, "Modelo incompativel: esperado 3 classes (baixo, medio, alto)");

constexpr size_t EIXOS      = EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME;
constexpr size_t TAM_JANELA = EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE;   // pontos x eixos
float janela[TAM_JANELA];
size_t posEscrita = 0;                      // próxima posição = o ponto mais antigo
size_t pontosNaJanela = 0;

int obterDadosJanela(size_t offset, size_t length, float *saida) {
  for (size_t i = 0; i < length; i++) saida[i] = janela[(posEscrita + offset + i) % TAM_JANELA];
  return 0;
}

void empurrarNaJanela(float vibracao, float umidade) {
  janela[posEscrita]     = vibracao;
  janela[posEscrita + 1] = umidade;
  posEscrita = (posEscrita + EIXOS) % TAM_JANELA;
  if (pontosNaJanela < TAM_JANELA / EIXOS) pontosNaJanela++;
}

bool rotulosConferem() {                    // rótulos sem acento, iguais aos do dashboard
  const char* esperados[] = {"baixo", "medio", "alto"};
  for (const char* e : esperados) {
    bool achou = false;
    for (size_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++) if (strcmp(ei_classifier_inferencing_categories[i], e) == 0) achou = true;
    if (!achou) return false;
  }
  return true;
}

void rodarInferencia() {
  if (!dadoValido() || pontosNaJanela < TAM_JANELA / EIXOS) return;
  if (sinalPerturbado) return;                              // batida na mesa: mantém o risco anterior
  signal_t sinal;
  sinal.total_length = TAM_JANELA;
  sinal.get_data = &obterDadosJanela;
  ei_impulse_result_t resultado = {};
  if (run_classifier(&sinal, &resultado, false) != EI_IMPULSE_OK) return;

  float p[3] = {0, 0, 0};                                   // na ordem baixo, medio, alto
  for (size_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++)
    for (int k = 0; k < 3; k++) if (!strcmp(resultado.classification[i].label, NOMES_RISCO[k])) p[k] = resultado.classification[i].value;

  // média das últimas SUAVIZAR_INFERENCIAS inferências (2 s)
  static float hist[SUAVIZAR_INFERENCIAS][3];
  static uint8_t pos = 0, n = 0, candidato = 255, repeticoes = 0;
  for (int k = 0; k < 3; k++) hist[pos][k] = p[k];
  pos = (pos + 1) % SUAVIZAR_INFERENCIAS;
  if (n < SUAVIZAR_INFERENCIAS) n++;
  float m[3] = {0, 0, 0};
  for (uint8_t i = 0; i < n; i++) for (int k = 0; k < 3; k++) m[k] += hist[i][k] / n;
  probBaixo = m[0]; probMedio = m[1]; probAlto = m[2];
  const uint8_t c = (m[1] > m[0] && m[1] >= m[2]) ? 1 : (m[2] > m[0] ? 2 : 0);

  // a classe nova só vale depois de vencer CONFIRMAR_MODELO vezes seguidas (a primeira vale na hora)
  if (c != candidato) { candidato = c; repeticoes = 0; }
  if (repeticoes < 255) repeticoes++;
  if (temRisco && repeticoes < CONFIRMAR_MODELO) return;
  riscoAtual = NOMES_RISCO[c];
  confiancaAtual = m[c];
  temRisco = true;
}
#endif

void saidaTick(float vib, float umid) {
  somaVibSeg += vib; somaUmidSeg += umid; nSeg++;
#if USAR_MODELO
  if (dadoValido()) empurrarNaJanela(vib, umid);   // não empurra valores repetidos de um sensor travado
#endif
}


#if USAR_REGRA
// PLANO B: a matriz de risco do projeto, aplicada à média do último segundo. Limites de vibração no meio (média
// geométrica) entre os níveis; limites de umidade no meio entre as zonas medidas.
constexpr uint8_t MATRIZ_RISCO[3][3] = {{0, 0, 1}, {0, 1, 2}, {1, 2, 2}};   // [vibração baixa/média/alta][umidade seca/úmida/saturada]
const float LIMITE_VIB_1_MG = sqrtf(VIB_PARADO_REF_MG * ALVO_MG[1]);
const float LIMITE_VIB_2_MG = sqrtf(ALVO_MG[1] * ALVO_MG[2]);
constexpr float LIMITE_UMIDO_RAW    = (UMID_RAW_SECO + UMID_RAW_UMIDO) / 2.0f;
constexpr float LIMITE_SATURADO_RAW = (UMID_RAW_UMIDO + UMID_RAW_SATURADO) / 2.0f;

// A primeira classificação vale na hora; depois, uma classe nova precisa se repetir CONFIRMAR_REGRA segundos seguidos.
// Assim o sensor passando pela zona do meio (ao trocar de pote) não faz o risco piscar no dashboard.
void classificarPorRegra(float mg, float umidRaw) {
  static uint8_t candidato = 255, repeticoes = 0;
  const uint8_t v = mg < LIMITE_VIB_1_MG ? 0 : mg < LIMITE_VIB_2_MG ? 1 : 2;
  const uint8_t u = umidRaw > LIMITE_UMIDO_RAW ? 0 : umidRaw > LIMITE_SATURADO_RAW ? 1 : 2;
  const uint8_t r = MATRIZ_RISCO[v][u];
  if (r != candidato) { candidato = r; repeticoes = 0; }
  if (repeticoes < 255) repeticoes++;
  if (temRisco && repeticoes < CONFIRMAR_REGRA) return;
  riscoAtual = NOMES_RISCO[r];
  confiancaAtual = 0.90f;
  probBaixo = r == 0 ? 0.90f : 0.05f;
  probMedio = r == 1 ? 0.90f : 0.05f;
  probAlto  = r == 2 ? 0.90f : 0.05f;
  temRisco = true;
}

void imprimirRegra() {
  saidaMsg->printf("#REGRA ativa (sem modelo): vibracao baixa < %.1f mg <= media < %.1f mg <= alta | umidade seca > %.0f >= umida > %.0f >= saturada\n",
                   LIMITE_VIB_1_MG, LIMITE_VIB_2_MG, LIMITE_UMIDO_RAW, LIMITE_SATURADO_RAW);
}
#endif

void enviarJson() {
  const float vib  = nSeg > 0 ? somaVibSeg / nSeg : 0.0f;
  const float umid = nSeg > 0 ? somaUmidSeg / nSeg : 0.0f;
  somaVibSeg = somaUmidSeg = 0; nSeg = 0;
  const float falhasPct = jsonTotal ? 100.0f * jsonFalhas / jsonTotal : 0.0f;
  jsonFalhas = jsonTotal = 0;
  const bool ok = dadoValido();
#if USAR_REGRA
  if (ok && !sinalPerturbado) classificarPorRegra(vib * 1000.0f, umid);
#endif

  char linha[256];
  int n = snprintf(linha, sizeof(linha), "{\"mpu_ok\":%s,\"vibracao\":%.4f,\"umidade_raw\":%.0f,\"falhas_pct\":%.1f",
                   ok ? "true" : "false", vib, umid, falhasPct);
  if (temRisco && ok && n > 0 && n < (int)sizeof(linha))
    n += snprintf(linha + n, sizeof(linha) - n, ",\"risco\":\"%s\",\"risco_confianca\":%.2f,\"p\":{\"baixo\":%.2f,\"medio\":%.2f,\"alto\":%.2f}%s",
                  riscoAtual, confiancaAtual, probBaixo, probMedio, probAlto, USAR_REGRA ? ",\"fonte\":\"regra\"" : "");
  if (n > 0 && n < (int)sizeof(linha))
    snprintf(linha + n, sizeof(linha) - n, ",\"motor\":%d,\"atividade\":%d,\"pwm\":%d%s}", nivelMotor, atividadePct, pwmAtual,
             sinalPerturbado ? ",\"perturbacao\":true" : "");

  Serial.println(linha);
  if (SerialBT.hasClient()) SerialBT.println(linha);
}

#endif

// ---------- 12. PONTO DE 20 ms, SETUP E LOOP (iguais em todos os modos) ----------
void tick() {
  atualizarTaxaFalhas();
  const float bruta = medianaVib(fecharVibracao());
  vibRefG = bruta;                                          // o filtro de salto trabalha no valor bruto
  const float vib = compensarMg(bruta * 1000.0f, excessoRuido2) / 1000.0f;   // escala do treino do modelo
  const float umid = lerUmidade();
  detectarBatida(vib);
  medicaoTick(bruta);                                       // o C mede bruto e compensa no fim (com o parado novo)
  ajusteTick(vib);
  saidaTick(vib, umid);
}

void setup() {
  Serial.begin(115200);
  pinMode(PINO_LED, OUTPUT);
  pinMode(PINO_MOTOR, OUTPUT);
  digitalWrite(PINO_MOTOR, LOW);           // motor parado desde o primeiro instante
  motorIniciar();
  motorEscrever(0);
  carregarCalibracao();                    // PWM de cada nível, salvo pelo último C
  analogReadResolution(12);
  analogSetPinAttenuation(PINO_UMIDADE, ADC_11db);
  iniciarI2C();
  mpuOk = iniciarMPU(N_TENTATIVAS_MPU);    // se falhar, o loop tenta de novo a cada 2 s (LED pisca rápido)
  if (!mpuOk) Serial.println("#FALHA MPU6050 nao respondeu: confira a fiacao. Tentando de novo a cada 2 s.");

#if !MODO_COLETA && USAR_MODELO
  if (!rotulosConferem()) {
    Serial.println("#ERRO Rotulos do modelo devem ser exatamente: baixo, medio, alto (sem acento).");
    while (true) { digitalWrite(PINO_LED, !digitalRead(PINO_LED)); delay(100); }
  }
#endif
#if USA_BLUETOOTH
  SerialBT.begin(NOME_BLUETOOTH);
#endif
  delay(1000);                              // estabiliza antes de mandar dados

#if MODO_COLETA
  definirNivel(NIVEL_INICIAL);              // liga o motor só agora, antes de mandar dados
  if (NIVEL_INICIAL > 0) delay(ESPERA_ASSENTAR_MS);
  Serial.println("vibracao,umidade_raw");
#endif
  zerarAcumuladores();
  ultimoTick = millis();
#if !MODO_COLETA
  ultimaInferencia = ultimoJson = ultimoTick;
  imprimirNiveis();                        // na coleta não: o Data Forwarder lê a USB (use o comando I)
#if USAR_REGRA
  imprimirRegra();
#endif
#endif
}

void loop() {
  if (lerLinha(Serial, cmdUsb, nCmdUsb)) processarComando(cmdUsb, Serial);
#if USA_BLUETOOTH
  if (lerLinha(SerialBT, cmdBt, nCmdBt)) processarComando(cmdBt, SerialBT);
#endif
  atualizarMotor();
  if (mpuOk) lerAcelerometro();

  const unsigned long agora = millis();
  if (agora - ultimoTick >= PERIODO_AMOSTRA_MS) {
    ultimoTick += PERIODO_AMOSTRA_MS;                           // passo fixo: 50 Hz exatos, sem deriva
    if (agora - ultimoTick > PERIODO_AMOSTRA_MS) { ultimoTick = agora; ticksAtrasados++; }   // travou: pula os perdidos
    tick();
  }
#if !MODO_COLETA
#if USAR_MODELO
  if (agora - ultimaInferencia >= PERIODO_INFERENCIA_MS) { ultimaInferencia = agora; rodarInferencia(); }
#endif
  if (agora - ultimoJson >= PERIODO_JSON_MS) { ultimoJson = agora; enviarJson(); }
#endif
  tentarRecuperarMPU(agora);
  atualizarLed(agora);
}

/* NOTAS
   - Edge Impulse: dois blocos Flatten, um por eixo (vibracao com Scale axes 100, umidade_raw com 0.001), porque as
     escalas são muito diferentes (0,004 a 0,016 g contra 1000 a 2300). A escala vai junto na biblioteca exportada.
   - Leituras corrompidas são descartadas e contadas (F). Acima de 5% o LED pisca rápido: ruído do motor no I2C.
   - I2C a 100 kHz + leitura direta de 6 bytes: ~1 kHz de leituras, bastante para o motor (150 a 250 Hz).
   - O MPU6050 (biblioteca MPU6050_light) fica com banda de ~260 Hz: um motor muito rápido lê menos.
   - Fonte: grave e apresente com a mesma fonte (o mesmo notebook, de preferência). A tensão muda a força do motor.

   HISTÓRICO
   08/10-J Compensação do ruído de fundo (o C mede o parado; o excesso sobre 4,6 mg é tirado em potência e salvo na
          memória). Mensagens do C claras e com números; o C nunca mais manda mudar o ALVO_MG. I mostra o parado.
   08/10-I Ensaio simulado da apresentação (bateria, Bluetooth, público batendo, 5 padrões): suavização 2 inferências sem
          confirmação extra, estabilidade 1,5 s e carência 1,5 s (protege a conferência do C). Passo do C com batidas demais é medido de novo (até 3 vezes).
          Detecção de batida 1,3x + 1,5 mg; ajuste só corrige com erro confirmado em 2 medições (passo máx. 2 PWM).
   08/10-H Rejeição de batidas (IGNORAR_BATIDAS): batida/encostada na mesa mantém o risco anterior até 2 s de sinal
          estável (no máximo 5 s; vibração contínua volta a classificar), não entra no C nem no ajuste automático,
          aparece no JSON ("perturbacao":true) e no F (batidas=).
   08/10-G Apresentação: AJUSTE_AUTOMATICO (segura M1/M2 no alvo em mg pela mediana a cada 2 s, ±20 PWM), saída do
          modelo suavizada (média de 4 inferências + confirmação 2x), C só AVISA quando o parado está alto (antes
          recusava e mandava mudar o ALVO_MG, o que tirava o M1 da faixa do modelo). Padrão: modelo ligado.
   07/10-F Fita de LED removida (não será usada). Alvos 8 e 13,5 mg e umidade 1850/1370/1110 como padrão. Nota do
          Edge Impulse corrigida (dois blocos Flatten). Sai em MODO_COLETA 1 para a coleta.
   07/10-E Revisão final: fita ligada por padrão (FITA_LED 1), regra com confirmação de 2 s (CONFIRMAR_REGRA), comandos
          aceitam minúscula e espaços, aviso da fita no boot, cabeçalho e configuração reorganizados.
   07/10-D Fita de LED opcional (FITA_LED: 1 = WS2812B no GPIO27, 2 = RGB comum nos GPIO25/27/32) com a cor do risco.
          Padrões do arquivo = configuração gravada no estande (regra, alvos 10/16 mg, umidade 1750/1320/1020).
   07/10-C Plano B: USAR_REGRA (matriz vibração x umidade, mesmo JSON com "fonte":"regra"). ALVO_MG[1] = 10,5.
   07/10-B Níveis por ALVO de vibração (ALVO_MG) em vez de PWM fixo. Comando C: mede a curva, acha o PWM de cada
          alvo só no trecho que sobe (antes do pico de ressonância), confere e salva na memória (Preferences).
          Comando I mostra os níveis. V passou a ir de 0 a 170 em passos de 5 (só mede). Motivo: a ressonância da
          estrutura muda com o lugar (PWM 140 = 86 mg numa sala, 25 mg na outra, mesma fonte e montagem).
   07/10  Revisão dupla. Vibração calculada com deslocamento (mesmo valor, sem erro de arredondamento no eixo da
          gravidade). Detecção de MPU congelado com limiar em vez de "== 0" exato. MPU travado ou ausente agora é
          reiniciado sozinho a cada 2 s (antes ficava travado até o reset); F mostra "reinicios_mpu". Bluetooth também
          na coleta (BLUETOOTH_NA_COLETA), com comandos por ele. Comando V (curva). G só na coleta. CSV com
          6 casas (antes 4). Verificação do modelo (eixos, 50 Hz, 3 classes) na compilação e dos rótulos no boot.
          Setup e loop unificados, comentários atualizados, travas de configuração (static_assert).
   06/10  Níveis por amplitude {0, 85, 140}, filtro de salto adaptativo, leitura direta a 100 kHz, mediana de 5.
*/
