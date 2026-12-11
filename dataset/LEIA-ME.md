# SlopeGuard: dataset v2 para o Edge Impulse (07/10/2026, tarde)

Feito a partir de **todos os dados reais** gravados no dia: os 3 logs da manhã (rodadas) e os 5 da tarde
(A_M0, A_M1, A_M2, B e C). São **22,4 min de dado real estável** (os segundos de troca de sensor foram descartados).

## Conteúdo

| Pasta | Arquivos | O que tem |
|---|---|---|
| `treino/` | 133 | trechos reais (75% iniciais de cada trecho) + 108 sintéticos de 30 s (12 por situação). ~21 a 25 min por label |
| `teste/` | 24 | **só dado real** (25% finais de cada trecho), as 9 situações, ~5,5 min |
| `ferramentas/` | 4 | scripts que geraram tudo (reprodutível, semente fixa) |
| `validacao.txt` | — | números da validação |

O label vem do nome do arquivo (`baixo.`, `medio.`, `alto.`). Nomes: `<label>.M<nível>_<zona>_<real|sint>_<origem>`.

## Rotulagem

A zona foi decidida pelo **valor medido**, com as fronteiras no vão entre as zonas observadas:
**seco acima de 1640, saturado abaixo de 1210**. São as mesmas regiões dos limites da regra do firmware (1610 e 1240).

| | Faixa real medida |
|---|---|
| Seco | 1792 a 2320 |
| Úmido | 1313 a 1489 |
| Saturado | 987 a 1191 |
| M0 (parado) | 4,4 a 5,0 mg |
| M1 | 6,8 a 8,2 mg (cai ~1 mg em 2 min de motor ligado) |
| M2 | 11,3 a 13,8 mg |

Atenção: o trecho "úmido" de A_M2 mediu 1191 (zona saturada pelo valor). Não muda o rótulo, porque M2 × úmido e
M2 × saturado são os dois `alto`. Mas mostra que **o pote úmido tem pontos mais molhados**. Na apresentação, use
um ponto do pote que leia entre 1300 e 1480.

## Métodos

1. **Separação treino/teste antes de sintetizar.** O teste é só dado real e nunca alimenta o gerador (avaliação TSTR).
2. **Recombinação de canais independentes** (vibração de um trecho + umidade de outro): mistura de padrões.
3. **Bootstrap em blocos móveis** de 2 a 4 s, com cada trecho normalizado antes, sem degraus artificiais.
4. **Magnitude warping no domínio da potência** (preserva o piso de ruído de 4,3 mg do MPU), com deriva lenta
   de até ±8% (aquecimento do motor) e escala aleatória dentro da faixa do nível.
5. **Deslocamento da umidade** dentro da faixa da zona. O ruído e as quedas raras do ADC são os reais.
6. **Jitter** de 0,05 mg.

Faixas sorteadas nos sintéticos: M0 = ruído real × 0,93 a 1,12; **M1 6,3 a 9,3 mg; M2 11,3 a 15,5 mg**;
seco 1780 a 2360; úmido 1290 a 1500; saturado 975 a 1150.

## Validação (classificador k-NN com os atributos do Flatten, janelas de 2 s, passo de 0,5 s)

| Teste | Resultado |
|---|---|
| Fidelidade, desvio em 2 s (real × sintético) | M0 0,44 × 0,46; M1 0,59 × 0,62; M2 0,49 × 0,52 mg |
| Fidelidade, autocorrelação lag-1 | M0 0,80 × 0,81; M1 0,78 × 0,80; M2 0,75 × 0,75 |
| Fidelidade, ruído da umidade em 2 s | 2,4 a 2,7 × 2,5 a 2,6 |
| Treina só no real → teste real | 100% (579 janelas) |
| **Treina só no sintético → teste real (TSTR)** | **100%** |
| Real + sintético → teste real | 100% |
| Teste real com M1/M2 15% mais fracos ou mais fortes | 100% / 100% |

Retirados do teste: 5 s de uma batida na mesa (manhã, M0 × úmido). No treino as batidas ficaram, de propósito.

## Edge Impulse (resumo)

1. Apague os dados antigos. **Upload data**: `treino/` em Training, `teste/` em Testing, label "Infer from filename".
   Confira: **133 em Training e 24 em Test**.
2. Impulse: 2000 ms / 500 ms / 50 Hz. Dois **Flatten**: `Vibracao` (só `vibracao`, Scale axes **100**) e
   `Umidade` (só `umidade_raw`, Scale axes **0.001**). Classification com os dois.
3. Vibracao: Average, Minimum, Maximum, RMS, Standard deviation. Umidade: Average, Minimum, Maximum.
   Se existir "Normalize features" no Generate features, ligue.
4. Classifier: 100 cycles, learning rate 0.001, validação 20%, batch 32, int8 desligado.
5. Model testing → Classify all. Deployment → Arduino library, Unoptimized (float32).
