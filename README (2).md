# SlopeGuard 🏔️

**Monitoramento preditivo de risco de deslizamento de encostas com TinyML embarcado no ESP32.**

🏅 **Honra ao Mérito na categoria Recursos Naturais da PROJETE 2026** (ETE FMC, Santa Rita do Sapucaí, MG).

![SlopeGuard no estande da PROJETE](imagens/estande.jpg)

---

## O problema

Deslizamentos de terra matam pessoas todos os anos no Brasil, principalmente em períodos de chuva forte. Muitos sistemas de monitoramento são **reativos**: medem a inclinação do terreno e só alertam quando a encosta já começou a se mover.

O SlopeGuard foi pensado para ser **preditivo**: em vez de esperar o terreno ceder, ele observa os sinais que vêm antes, que são a **umidade do solo** (o principal gatilho da maioria dos deslizamentos) e a **vibração** do terreno, e cruza isso com a **previsão de chuva**.

## Como funciona

```
 Sensor de umidade ─┐
                    ├─► ESP32 ─► modelo TinyML (roda no próprio ESP32) ─► risco: baixo / médio / alto
 MPU6050 (vibração)─┘                      │
                                           ▼  JSON 1x por segundo (USB ou Bluetooth)
                                   Dashboard web ◄── previsão de chuva (Open-Meteo)
```

1. O **ESP32** lê o acelerômetro MPU6050 e o sensor de umidade capacitivo a 50 Hz.
2. Um **modelo de rede neural treinado no Edge Impulse** roda localmente no ESP32, sem internet e sem nuvem, e classifica o risco em `baixo`, `medio` ou `alto` a partir de janelas de 2 segundos.
3. O resultado é enviado por **USB ou Bluetooth** para um **dashboard web** que roda no navegador, offline.
4. O dashboard consulta a **previsão de chuva** (API Open-Meteo) e eleva o alerta em um nível quando há chuva forte agora ou prevista para a próxima hora.

### Matriz de risco

O modelo aprendeu a combinar vibração e umidade conforme esta matriz:

| Vibração ↓ / Umidade → | Seco  | Úmido | Saturado |
|------------------------|-------|-------|----------|
| **Baixa**              | baixo | baixo | médio    |
| **Média**              | baixo | médio | alto     |
| **Alta**               | médio | alto  | alto     |

## Hardware

| Componente | Função |
|---|---|
| ESP32 (30 pinos) + shield com bateria 18650 | processamento, TinyML e Bluetooth |
| MPU6050 (I2C) | mede a vibração do terreno |
| Sensor de umidade do solo capacitivo (GPIO35) | mede a umidade da terra |
| Micro motor de vibração (coin) + driver com BC337 | simula vibração do terreno na maquete, em 3 níveis diferentes |
| "Maquete" de madeira com terra | representa a encosta |

## Destaques técnicos

- **IA embarcada de verdade:** a classificação roda no microcontrolador, sem servidor e sem internet. Modelo de TinyML feito via EdgeImpulse
- **Vibração independente da posição do sensor:** calculada pela variância dos três eixos do acelerômetro, o que elimina a gravidade e o offset.
- **Robustez contra ruído elétrico:** o motor corrompia a comunicação I2C. O problema foi diagnosticado pelos dados e resolvido com capacitores no hardware, I2C a 100 kHz, leitura direta dos registradores, filtros de leituras inválidas e medianas no software.
- **Autocalibração:** a ressonância da maquete mudava por causa do movimento. O firmware mede a curva força × vibração e encontra sozinho a força do motor que gera cada nível, salvando o resultado na memória do ESP32, fazendo com que assim, mesmo que a maquete mude de posição, ou a caixa de circuitos mude de posição, a calibração tenta achar o  nível PWM ideal para o
- **Rejeição de batidas:** se alguém esbarra na mesa, o risco anterior é mantido até o sinal estabilizar.
- **Dashboard offline:** um único arquivo HTML, sem bibliotecas externas, com modo de simulação para funcionar mesmo caso  o circuito tenha falha, para assim, podermos continuar apresentando o projeto caso tivessem imprevistos na apresentação, oque, não aconteceu.

## Estrutura do repositório

```
firmware/SlopeGuard/SlopeGuard.ino   firmware do ESP32 (coleta, inferência e plano B por regra)
dashboard/dashboard.html             painel web (abrir no Chrome ou Edge)
imagens/                             fotos do projeto
```

## Como rodar

**Firmware**

1. Instale a Arduino IDE com o core do ESP32 e a biblioteca `MPU6050_light`.
2. Em *Ferramentas → Partition Scheme*, escolha **Huge APP (3MB No OTA)**.
3. Escolha o modo no topo do `SlopeGuard.ino`:
   - `MODO_COLETA 1`: envia os dados a 50 Hz para coleta no Edge Impulse (Data Forwarder);
   - `MODO_COLETA 0` + `USAR_MODELO 1`: inferência com o modelo TinyML;
   - `MODO_COLETA 0` + `USAR_MODELO 0` + `USAR_REGRA 1`: plano B, classificação por regra -- Como o modelo foi feito com poucas situações possiveis, um plano B para caso não conseguissemos treinar o modelo a tempo.
4. Para a inferência, é preciso treinar o próprio modelo no Edge Impulse e instalar a biblioteca Arduino exportada . 
5.  Ajuste o `#include` para o nome dela.

**Dashboard**

Abra `dashboard/dashboard.html` no **Chrome ou Edge** (usa a Web Serial API), clique em *Conectar ESP32* e escolha a porta USB ou a porta do Bluetooth. Sem o ESP32, use o botão **Simulação**.

**Comandos pela serial** (115200 baud): `M0`, `M1`, `M2` (níveis de vibração), `C` (calibração), `I` (níveis atuais), `F` (relatório de falhas).

## Resultados

- O modelo foi treinado com dados reais coletados na maquete, complementados por dados sintéticos gerados pelo claude opus 5.5 nas 9 combinações de vibração e umidade.
- No teste do Edge Impulse, o modelo classificou corretamente todas as amostras de teste. Rodando no ESP32, acertou os três níveis nas três zonas de umidade; os erros aparecem só nas janelas de transição, enquanto o sinal muda de um nível para outro.
- Na feira, o sistema foi apresentado em modo de inferência, alimentado pela bateria e conectado ao dashboard.

## Limitações e próximos passos

Este é um **protótipo de feira em escala de maquete**, não um equipamento de campo. A vibração é gerada por um motor e a umidade é alterada movendo o sensor entre terra seca e terra molhada. Para uso real, seriam necessários dados de encostas reais, calibração do sensor de umidade por tipo de solo, validação com especialistas em geotecnia, invólucro à prova d'água e alimentação solar.

## Equipe

- Felipe Ferreira Sales Cúrcio
- Lucas Santos Faustino
- Miguel Ferreira Ribeiro
- Pedro Renato Cruzes Rosa
- Raul Papandréa Duarte

**Orientadora:** Profa. Me. Ana Letícia Gomes Gonçalves

Escola Técnica de Eletrônica "Francisco Moreira da Costa" (ETE FMC), Santa Rita do Sapucaí, MG.

## Licença

Distribuído sob a licença MIT. Veja o arquivo [LICENSE](LICENSE).
