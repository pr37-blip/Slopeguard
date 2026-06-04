# Slopeguard
Repositorio do slopeguard  para a projete 2k26.

O **SlopeGuard AI** é um sistema autônomo, robusto e preditivo desenvolvido para o monitoramento em tempo real da estabilidade de encostas urbanas e taludes rodoviários. Fundamentado nos conceitos de computação de borda e Inteligência Artificial de Borda (Edge AI / TinyML), o projeto opera de maneira 100% offline, garantindo o funcionamento contínuo e a emissão de alertas precoces mesmo sob colapso das redes públicas de comunicação durante eventos climáticos severos.

O núcleo do sistema utiliza um microcontrolador que realiza a fusão de dados cinemáticos e hídricos locais capturados por sensores industriais. Através de uma rede neural compacta e quantizada executada diretamente no hardware, o SlopeGuard AI supera as abordagens comerciais tradicionais baseadas em limites estáticos, calculando o risco de deslizamento com base em taxas de variação temporal de movimentação física e saturação do solo.

## Visão Geral

O monitoramento contemporâneo de taludes e encostas urbanas opera majoritariamente sob uma lógica reativa, mobilizando alertas e planos de contingência apenas após a consolidação física dos desastres geológicos. Esse modelo gera perdas humanas e severas interrupções em malhas logísticas essenciais, como no caso crônico da rodovia BR-381, além de expor comunidades vulneráveis em áreas de adensamento urbano.

O objetivo principal do SlopeGuard AI é solucionar essa falha metodológica por meio de uma engenharia proativa. Ao processar dados localmente e sem dependência da internet ou de infraestruturas de telefonia celular, o projeto visa antecipar cenários de colapso geológico por meio da análise em tempo real das variáveis microestruturais da encosta, emitindo sinais claros para evacuação antes que o deslizamento ocorra.

## Principais Características

* **Processamento 100% Offline:** Inferência preditiva executada localmente no nó de sensores, imune a quedas de energia e de conectividade externa.
* **Análise de Variação Temporal:** Lógica de detecção baseada na velocidade de movimentação da terra e no acumulado de precipitação por tempo, mitigando alarmes falsos.
* **Telemetria Resiliente:** Sistema híbrido de comunicação local com alternância automática entre canais sem fio e cabeados em caso de interferência.
* **Gerenciamento Energético Eficiente:** Arquitetura de baixo consumo configurada para operação autônoma prolongada em campo através de alimentação solar.
* **Sinalização Multi-nível:** Alertas visuais instantâneos no local e replicação de dados para interfaces gráficas dedicadas e dispositivos móveis.

## Arquitetura do Sistema

### Hardware

* **ESP32:** Unidade central de processamento embarcado, responsável pela execução do modelo TinyML, filtragem digital de sinais, controle de energia e transmissão de dados.
* **MPU6050:** Unidade de Medição Inercial (IMU) com acelerômetro e giroscópio de três eixos que monitora microinclinações estruturais e a velocidade angular do talude.
* **Sensor Capacitivo de Umidade do Solo (v1.2):** Sensor analógico protegido contra corrosão que afere o nível de saturação hídrica por capacitância.
* **Pluviômetro Mecânico:** Instrumento físico integrado para mensurar a taxa real de precipitação de água sobre a área monitorada.
* **Subsistema de Energia:** Composto por um mini painel solar fotovoltaico, módulo de gerenciamento de carga TP4056 e uma bateria de íons de lítio 18650, garantindo alimentação contínua ao circuito.
* **LEDs de Status:** Diodos físicos (Verde, Amarelo e Vermelho) para indicação visual imediata do nível de risco geológico calculado.

### Software

* **Firmware Embarcado:** Desenvolvido em C++, executa a varredura contínua dos pinos analógicos e digitais, aplica filtros contra ruídos espúrios, processa os blocos matemáticos do modelo de IA e gerencia as rotinas de telemetria.
* **Dashboard Local:** Interface web executada localmente em Python via framework Streamlit com renderização gráfica baseada em Plotly. Apresenta telemetria em tempo real, tabelas de controle e alertas visuais em modo escuro (*dark mode*).
* **Protocolo de Comunicação:** Arquitetura local híbrida que utiliza conexão sem fio via Bluetooth Classic/BLE pareada com um canal redundante USB Serial de alta velocidade.
* **Armazenamento de Dados:** Banco de dados offline baseado em arquivos `.csv` estruturados localmente para registro de ensaios e histórico do sistema.

### Inteligência Artificial

* **TinyML:** Algoritmos de Machine Learning otimizados e embarcados diretamente no núcleo de silício do microcontrolador, eliminando requisições para servidores em nuvem.
* **Modelo Preditivo:** Rede neural compacta desenvolvida e otimizada via plataforma Edge Impulse, convertida através de técnicas de quantização para o formato `INT8` para preservar a memória RAM/Flash do hardware.
* **Treinamento e Inferência:** O modelo analisa de forma supervisionada o comportamento temporal associado das variáveis de umidade, acúmulo de chuva e aceleração triaxial. A inferência é calculada em milissegundos dentro do loop principal do processador.
* **Critérios de Classificação de Risco:**
* **Risco Baixo (Verde):** Solo seco ou com umidade estável, ausência de chuva volumosa e estabilidade angular absoluta.
* **Risco Médio (Amarelo):** Saturação hídrica em elevação contínua e precipitação ativa registrada, configurando alerta meteorológico com solo mecanicamente estável.
* **Risco Alto (Vermelho):** Detecção de microinclinações contínuas e velocidade angular ativa em solo previamente saturado, indicando desabamento iminente.



## Funcionamento

```
[Estímulo Físico (Chuva/Inclinação)]
                 │
                 ▼
[Sensores (MPU6050/Umidade/Pluviômetro)]
                 │
                 ▼
[Filtragem Digital Exponencial no ESP32]
                 │
                 ▼
[Inferência do Modelo TinyML (INT8)]
                 │
        ┌────────┴────────┐
        ▼                 ▼
[LEDs de Status]   [Telemetria Bluetooth]
                          │ (Se falhar por 3s)
                          ▼
                   [Fallback para USB Serial]
                          │
                          ▼
               [Dashboard Streamlit / App Mobile]

```

1. **Captação e Filtragem:** As alterações físicas de inclinação e chuva sensibilizam os sensores. Os dados brutos da IMU passam por um filtro de Média Móvel Exponencial no firmware para eliminar ruídos mecânicos isolados e focar estritamente na taxa de variação angular real.
2. **Análise Preditiva:** O microcontrolador processa as variáveis limpas através da rede neural quantizada local, classificando o cenário geológico em tempo real.
3. **Sinalização Física:** O hardware chaveia os pinos digitais correspondentes para acionar os LEDs de status local (Verde, Amarelo ou Vermelho).
4. **Transmissão com Fallback:** O sistema envia a string de dados e a classificação de risco prioritariamente via Bluetooth. Caso o link sem fio sofra atenuação ou perda de pacotes por mais de 3 segundos, o firmware chaveia automaticamente o fluxo para a conexão física USB Serial sem interromper a execução do sistema.
5. **Exibição Gráfica:** O painel local em Python captura os dados da porta ativa e atualiza os gráficos dinâmicos instantaneamente. Paralelamente, smartphones pareados recebem alertas textuais contínuos através de um terminal serial dedicado.

## Tecnologias Utilizadas

* **Linguagens de Programação:** C++ (Sistemas Embarcados), Python (Análise de Dados e Interface).
* **Ambientes e Plataformas:** Arduino IDE, Edge Impulse (TinyML Pipeline).
* **Frameworks e Bibliotecas Python:** Streamlit, Plotly, Pandas.
* **Tecnologias de Conectividade:** Bluetooth Classic, Bluetooth Low Energy (BLE), USB Serial (UART).
* **Arquitetura de Modelos:** Redes Neurais Artificiais com otimização e quantização de dados para o formato `INT8`.

## Estrutura Física

O projeto é estruturado em uma maquete física simuladora que reproduz as condições geológicas de um talude:

* **Módulo Contentor:** Uma caixa prismática fechada de 50x30x30 cm construída em madeira de alta densidade tratada contra absorção hídrica, equipada com um painel frontal em acrílico transparente para visualização em corte das camadas de terra.
* **Mecanismo de Inclinação:** Dobradiças industriais integradas na base traseira da estrutura, permitindo a alteração manual e gradual da angulação geral do terreno para simular a perda de estabilidade geométrica da encosta.
* **Simulador de Precipitação:** Sistema superior de gotejamento hidráulico regulável por gravidade para aplicação homogênea de água sobre o solo.
* **Isolamento e Segurança:** Aplicação de selagem dupla com silicone industrial em todas as junções internas. O microcontrolador fica acondicionado externamente em um invólucro plástico estanque, isolado da umidade.
* **Fixação dos Sensores:** Uma estaca rígida é enterrada verticalmente no centro da massa de solo. O sensor capacitivo opera submerso na base da estrutura, enquanto o inclinômetro MPU6050 é aparafusado firmemente no topo da estaca, assegurando que qualquer deslocamento de terra movimente o conjunto solidariamente.

## Status do Projeto

O projeto encontra-se em estágio de **desenvolvimento ativo e consolidação técnica**.

* A arquitetura lógica foi completamente convertida para o ecossistema 100% offline baseado em Edge AI.
* Os modelos de filtragem exponencial e a infraestrutura física de simulação estão definidos e em fase de testes preliminares de bancada.
* As próximas etapas contemplam a execução de ensaios físicos controlados de desabamento para a coleta e estruturação de um dataset proprietário em formato `.csv`, seguido pelo treinamento definitivo, quantização do modelo na plataforma Edge Impulse e validação do mecanismo de tolerância a falhas (*fallback*) da comunicação.

## Diferenciais da Solução

* **Autonomia Crítica:** O processamento local elimina a dependência de servidores centralizados e redes celulares, operando exatamente nos momentos de intempéries em que a infraestrutura de comunicação pública costuma colapsar.
* **Métricas Dinâmicas:** A substituição de limites estáticos por taxas de variação temporal (velocidade angular e acúmulo hídrico por tempo) eleva significativamente a acurácia diagnóstica e reduz alarmes falsos.
* **Resiliência Sistêmica:** Mecanismo de *fallback* em tempo de execução que previne o congelamento de dados e garante a continuidade do monitoramento em ambientes com alta interferência eletromagnética.
* **Eficiência Energética:** O uso combinado de modos de baixo consumo (*Deep Sleep*) e componentes eficientes possibilita a sustentabilidade do nó de sensores via captação fotovoltaica direta.

## Licença

Este projeto é destinado a fins acadêmicos e educacionais.
