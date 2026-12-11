// SlopeGuard: dataset para o Edge Impulse a partir dos 3 logs reais (07/10).
// Métodos (literatura de aumento de dados para séries temporais de sensores):
//  1) dado REAL limpo como base (trechos estáveis);
//  2) separação treino/teste ANTES de qualquer síntese: o teste é só dado real (últimos 25% de cada trecho);
//  3) recombinação de canais independentes: vibração (motor/MPU) de um trecho + umidade (sensor no pote) de outro;
//  4) bootstrap em blocos móveis (blocos de 2 a 4 s): mantém a autocorrelação e as batidas reais;
//  5) "magnitude warping" da vibração no domínio da potência (preserva o piso de ruído do MPU) + deriva lenta;
//  6) deslocamento da umidade dentro da faixa observada de cada zona (pote secando, profundidade do sensor);
//  7) validação TSTR (treina no sintético, testa no real).
const fs = require('fs');
const trechos = JSON.parse(fs.readFileSync('trechos2.json', 'utf8'));
let semente = 20261007; const rnd = () => (semente = (semente * 1103515245 + 12345) % 2147483648) / 2147483648;
const U = (a, b) => a + (b - a) * rnd(); const N = () => { let u = 0; while (!u) u = rnd(); return Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * rnd()); };
const MATRIZ = { 0: { seco: 'baixo', umido: 'baixo', saturado: 'medio' }, 1: { seco: 'baixo', umido: 'medio', saturado: 'alto' }, 2: { seco: 'medio', umido: 'alto', saturado: 'alto' } };
const ZONAS = ['seco', 'umido', 'saturado'];
// Faixas-alvo (dos dados reais, alargadas para cobrir deriva e recalibração). M1/M2 centrados em ALVO_MG = {8; 13,5}.
const FAIXA_VIB = { 1: [6.3, 9.3], 2: [11.3, 15.5] };            // M0 = ruído real x [0,93 ; 1,12]
const FAIXA_UMID = { seco: [1780, 2360], umido: [1290, 1500], saturado: [975, 1150] };
const PISO_MG = 4.3, PONTOS = 1500, SINT_POR_SITUACAO = 12, FRACAO_TESTE = 0.25;

// --- 2) separação treino / teste (antes de sintetizar)
const treinoReal = [], testeReal = [], batidas = [];
const med_ = a => { const q = [...a].sort((x, y) => x - y); return q[q.length >> 1]; };
for (const t of trechos) {
  const corte = Math.floor(t.pts.length * (1 - FRACAO_TESTE));
  treinoReal.push({ ...t, pts: t.pts.slice(0, corte) });          // no treino as batidas ficam: o modelo aprende que batida curta não é risco
  const pts = t.pts.slice(corte), ref = med_(pts.map(p => p.v)), ruim = new Array(pts.length).fill(false);
  for (let i = 0; i < pts.length; i += 50) {
    const seg = pts.slice(i, i + 50); if (seg.reduce((a, p) => a + p.v, 0) / seg.length > 1.6 * ref)
      for (let k = Math.max(0, i - 50); k < Math.min(pts.length, i + 100); k++) ruim[k] = true;
  }
  if (ruim.some(Boolean)) batidas.push(`r${t.rodada}t${t.trecho} (M${t.nivel} x ${t.zona}): ${ruim.filter(Boolean).length / 50} s`);
  let ini = null, parte = 0;
  for (let i = 0; i <= pts.length; i++) {
    if (i < pts.length && !ruim[i]) { if (ini === null) ini = i; continue; }
    if (ini !== null && i - ini >= 150) testeReal.push({ ...t, trecho: t.trecho + (parte++ ? '_' + parte : ''), pts: pts.slice(ini, i) });
    ini = null;
  }
}
// Cada trecho é normalizado ANTES de entrar no "pool": a vibração vai (no domínio da potência) para a média do nível,
// e a umidade perde a própria mediana (fica só o ruído). Sem isso, o bootstrap emenda blocos de níveis diferentes e cria degraus.
const mediana = a => { const s = [...a].sort((x, y) => x - y); return s[s.length >> 1]; };
const poolVib = n => {
  const ts = treinoReal.filter(t => t.nivel === n), ref = ts.reduce((s, t) => s + media(t.pts.map(p => p.v)), 0) / ts.length;
  return ts.map(t => { const v = t.pts.map(p => p.v), m = media(v);
    if (n === 0) return v.map(x => x * ref / m);
    const k2 = (ref * ref - PISO_MG * PISO_MG) / (m * m - PISO_MG * PISO_MG);
    return v.map(x => Math.sqrt(Math.max(0.25, k2 * (x * x - PISO_MG * PISO_MG) + PISO_MG * PISO_MG))); });
};
const poolUmid = z => treinoReal.filter(t => t.zona === z).map(t => { const u = t.pts.map(p => p.u), m = mediana(u); return u.map(x => x - m); });

// --- 4) bootstrap em blocos móveis, com emenda suave de 5 pontos
function bootstrap(series, n) {
  const out = [];
  while (out.length < n) {
    const s = series[Math.floor(rnd() * series.length)], L = 100 + Math.floor(rnd() * 101);
    const ini = Math.floor(rnd() * Math.max(1, s.length - L)), bloco = s.slice(ini, ini + L);
    if (out.length >= 5) for (let k = 0; k < 5; k++) { const w = (k + 1) / 6; out[out.length - 5 + k] = out[out.length - 5 + k] * (1 - w) + bloco[0] * w; }
    out.push(...bloco);
  }
  return out.slice(0, n);
}
const media = a => a.reduce((s, x) => s + x, 0) / a.length;
// --- 5) magnitude warping no domínio da potência + deriva lenta
function vibSintetica(nivel) {
  let v = bootstrap(poolVib(nivel), PONTOS);
  const a = U(-0.08, 0.08), b = U(0, 0.03), c = U(0.3, 1.5), f = U(0, 6.28);
  const deriva = i => 1 + a * (i / PONTOS - 0.5) + b * Math.sin(2 * Math.PI * c * i / PONTOS + f);
  if (nivel === 0) { const k = U(0.93, 1.12); return v.map((x, i) => Math.max(0.5, x * k * deriva(i) + 0.05 * N())); }
  const alvo = U(...FAIXA_VIB[nivel]), m = media(v);
  const k2 = (alvo * alvo - PISO_MG * PISO_MG) / Math.max(0.1, m * m - PISO_MG * PISO_MG);
  return v.map((x, i) => Math.sqrt(Math.max(0.25, k2 * (x * x - PISO_MG * PISO_MG) * deriva(i) ** 2 + PISO_MG * PISO_MG)) + 0.05 * N());
}
// --- 6) umidade: bootstrap da zona + deslocamento para um nível dentro da faixa
function umidSintetica(zona) {
  const u = bootstrap(poolUmid(zona), PONTOS), alvo = U(...FAIXA_UMID[zona]);
  return u.map(x => Math.round(x + alvo));
}
// --- formato de aquisição do Edge Impulse (o label vem do nome do arquivo: "baixo.xxx.json")
function salvar(pasta, nome, vib, umid) {
  fs.mkdirSync(pasta, { recursive: true });
  const doc = { protected: { ver: 'v1', alg: 'none', iat: 1791374400 }, signature: '0'.repeat(64),
    payload: { device_name: 'SlopeGuard', device_type: 'ESP32', interval_ms: 20,
      sensors: [{ name: 'vibracao', units: 'g' }, { name: 'umidade_raw', units: 'adc' }],
      values: vib.map((v, i) => [+(v / 1000).toFixed(6), Math.round(umid[i])]) } };
  fs.writeFileSync(`${pasta}/${nome}.json`, JSON.stringify(doc));
}
const SAIDA = 'SlopeGuard_dataset';
fs.rmSync(SAIDA, { recursive: true, force: true });
const inventario = [];
// 1) reais (treino e teste)
for (const [conj, lista] of [['treino', treinoReal], ['teste', testeReal]])
  for (const t of lista) {
    const rot = MATRIZ[t.nivel][t.zona], nome = `${rot}.M${t.nivel}_${t.zona}_real_${t.rodada}_${t.trecho}`;
    salvar(`${SAIDA}/${conj}`, nome, t.pts.map(p => p.v), t.pts.map(p => p.u));
    inventario.push({ conj, rot, nivel: t.nivel, zona: t.zona, tipo: 'real', s: t.pts.length / 50 });
  }
const recombinados = [];
// 3) situação sem dado real (M1 x úmido): teste por recombinação de blocos REAIS de teste
for (let n = 0; n < 3; n++) for (const z of ZONAS) {
  if (testeReal.some(t => t.nivel === n && t.zona === z)) continue;
  const vs = testeReal.filter(t => t.nivel === n), us = testeReal.filter(t => t.zona === z), rot = MATRIZ[n][z];
  for (let k = 0; k < Math.min(vs.length, us.length); k++) {
    const L = Math.min(vs[k].pts.length, us[k].pts.length);
    const par = { nivel: n, zona: z, v: vs[k].pts.slice(0, L).map(p => p.v), u: us[k].pts.slice(0, L).map(p => p.u) };
    recombinados.push(par);
    salvar(`${SAIDA}/teste`, `${rot}.M${n}_${z}_recombinado_${k + 1}`, par.v, par.u);
    inventario.push({ conj: 'teste', rot, nivel: n, zona: z, tipo: 'recombinado', s: L / 50 });
  }
}
// sintéticos (só treino)
const sint = [];
for (let n = 0; n < 3; n++) for (const z of ZONAS) for (let k = 1; k <= SINT_POR_SITUACAO; k++) {
  const v = vibSintetica(n), u = umidSintetica(z), rot = MATRIZ[n][z];
  salvar(`${SAIDA}/treino`, `${rot}.M${n}_${z}_sint_${String(k).padStart(2, '0')}`, v, u);
  sint.push({ nivel: n, zona: z, rot, v, u });
  inventario.push({ conj: 'treino', rot, nivel: n, zona: z, tipo: 'sintetico', s: PONTOS / 50 });
}
fs.writeFileSync('inventario.json', JSON.stringify(inventario));

// ---------- 7) validação ----------
// (a) fidelidade: desvio dentro de janelas de 2 s e autocorrelação lag-1 da vibração, real x sintético
const lag1 = a => { const m = media(a); let n = 0, d = 0; for (let i = 0; i < a.length; i++) { d += (a[i] - m) ** 2; if (i) n += (a[i] - m) * (a[i - 1] - m); } return n / d; };
const dpJan = a => { const r = []; for (let i = 0; i + 100 <= a.length; i += 100) { const w = a.slice(i, i + 100), m = media(w); r.push(Math.sqrt(media(w.map(x => (x - m) ** 2)))); } return media(r); };
console.log('FIDELIDADE (vibração)      dp em 2 s (mg)   autocorr. lag-1   | umidade: dp em 2 s');
for (let n = 0; n < 3; n++) {
  const R = treinoReal.filter(t => t.nivel === n).map(t => t.pts.map(p => p.v)), S = sint.filter(s => s.nivel === n).map(s => s.v);
  const RU = treinoReal.filter(t => t.nivel === n).map(t => t.pts.map(p => p.u)), SU = sint.filter(s => s.nivel === n).map(s => s.u);
  console.log(`  M${n} real      ${media(R.map(dpJan)).toFixed(2).padStart(6)}            ${media(R.map(lag1)).toFixed(2)}             |  ${media(RU.map(dpJan)).toFixed(1)}`);
  console.log(`  M${n} sintético ${media(S.map(dpJan)).toFixed(2).padStart(6)}            ${media(S.map(lag1)).toFixed(2)}             |  ${media(SU.map(dpJan)).toFixed(1)}`);
}
// (b) TSTR: janelas de 2 s (passo 0,5 s), atributos do bloco Flatten, regressão logística multinomial
const ROT = ['baixo', 'medio', 'alto'];
function janelas(v, u, rot) {
  const out = [];
  for (let i = 0; i + 100 <= v.length; i += 25) {
    const w = v.slice(i, i + 100), x = u.slice(i, i + 100), mw = media(w), mx = media(x);
    out.push({ f: [mw, Math.min(...w), Math.max(...w), Math.sqrt(media(w.map(a => a * a))), Math.sqrt(media(w.map(a => (a - mw) ** 2))),
                   mx, Math.min(...x), Math.max(...x), Math.sqrt(media(x.map(a => (a - mx) ** 2)))], y: ROT.indexOf(rot) });
  }
  return out;
}
function treinarLogistica(J) {
  const d = J[0].f.length, mu = [], sd = [];
  for (let j = 0; j < d; j++) { const c = J.map(e => e.f[j]); mu[j] = media(c); sd[j] = Math.sqrt(media(c.map(a => (a - mu[j]) ** 2))) || 1; }
  const X = J.map(e => e.f.map((a, j) => (a - mu[j]) / sd[j])), W = ROT.map(() => new Array(d + 1).fill(0));
  for (let ep = 0; ep < 400; ep++) {
    const G = ROT.map(() => new Array(d + 1).fill(0));
    X.forEach((x, i) => { const z = W.map(w => w[d] + x.reduce((s, a, j) => s + a * w[j], 0)), mx = Math.max(...z), e = z.map(a => Math.exp(a - mx)), s = e[0] + e[1] + e[2];
      e.forEach((p, c) => { const g = p / s - (c === J[i].y ? 1 : 0); for (let j = 0; j < d; j++) G[c][j] += g * x[j]; G[c][d] += g; }); });
    W.forEach((w, c) => w.forEach((_, j) => { w[j] -= 0.5 * (G[c][j] / X.length + (j < d ? 1e-3 * w[j] : 0)); }));
  }
  return f => { const x = f.map((a, j) => (a - mu[j]) / sd[j]), z = W.map(w => w[d] + x.reduce((s, a, j) => s + a * w[j], 0)); return z.indexOf(Math.max(...z)); };
}
// k-NN (k = 15) com atributos padronizados: não linear, como a rede neural do Edge Impulse.
function treinar(J) {
  const d = J[0].f.length, mu = [], sd = [];
  for (let j = 0; j < d; j++) { const c = J.map(e => e.f[j]); mu[j] = media(c); sd[j] = Math.sqrt(media(c.map(a => (a - mu[j]) ** 2))) || 1; }
  const X = J.map(e => ({ x: e.f.map((a, j) => (a - mu[j]) / sd[j]), y: e.y }));
  return f => { const q = f.map((a, j) => (a - mu[j]) / sd[j]);
    const viz = X.map(e => ({ d: e.x.reduce((s, a, j) => s + (a - q[j]) ** 2, 0), y: e.y })).sort((a, b) => a.d - b.d).slice(0, 15);
    const v = [0, 0, 0]; viz.forEach(e => v[e.y]++); return v.indexOf(Math.max(...v)); };
}
const testeJ = []; for (const t of testeReal) testeJ.push(...janelas(t.pts.map(p => p.v), t.pts.map(p => p.u), MATRIZ[t.nivel][t.zona]).map(j => ({ ...j, sit: `M${t.nivel}x${t.zona}` })));
for (const r of recombinados) testeJ.push(...janelas(r.v, r.u, MATRIZ[r.nivel][r.zona]).map(j => ({ ...j, sit: `M${r.nivel}x${r.zona}*` })));
console.log('\nBatidas retiradas do TESTE: ' + (batidas.join(' | ') || 'nenhuma'));
function avaliar(nome, modelo) {
  const sit = {}; let ok = 0; const C = ROT.map(() => [0, 0, 0]);
  for (const j of testeJ) { const p = modelo(j.f); C[j.y][p]++; ok += p === j.y; (sit[j.sit] ||= [0, 0]); sit[j.sit][0] += p === j.y; sit[j.sit][1]++; }
  console.log(`\n${nome}: ${(100 * ok / testeJ.length).toFixed(1)}% em ${testeJ.length} janelas REAIS de teste`);
  console.log('  por situação: ' + Object.entries(sit).map(([k, [a, b]]) => `${k} ${Math.round(100 * a / b)}%`).join(' | '));
  console.log('  matriz (linha = real, coluna = previsto, ordem baixo/medio/alto): ' + C.map(r => r.join(' ')).join(' ; '));
}
const jReal = treinoReal.flatMap(t => janelas(t.pts.map(p => p.v), t.pts.map(p => p.u), MATRIZ[t.nivel][t.zona]));
const jSint = sint.flatMap(s => janelas(s.v, s.u, s.rot));
avaliar('Só dados reais', treinar(jReal));
avaliar('Só sintético (TSTR)', treinar(jSint));
avaliar('Real + sintético (o que vai para o Edge Impulse)', treinar([...jReal, ...jSint]));
// (c) robustez: teste real com a vibração deslocada para as pontas das faixas (recalibração / aquecimento)
const modeloFinal = treinar([...jReal, ...jSint]);
for (const [rotulo, fator] of [['M1 e M2 15% mais fracos', 0.85], ['M1 e M2 15% mais fortes', 1.15]]) {
  let ok = 0, n = 0;
  for (const t of testeReal) { if (t.nivel === 0) continue;
    const v = t.pts.map(p => Math.sqrt(Math.max(0.25, fator * fator * (p.v * p.v - PISO_MG * PISO_MG) + PISO_MG * PISO_MG)));
    let okT = 0, nT = 0; for (const j of janelas(v, t.pts.map(p => p.u), MATRIZ[t.nivel][t.zona])) { const c = modeloFinal(j.f) === j.y; ok += c; okT += c; n++; nT++; }
    if (okT < nT) console.log(`   (erros em M${t.nivel} x ${t.zona}: ${nT - okT} de ${nT}; vib média ${media(v).toFixed(1)} mg)`); }
  console.log(`Robustez, teste real com ${rotulo}: ${(100 * ok / n).toFixed(1)}%`);
}
console.log('\nINVENTÁRIO');
for (const conj of ['treino', 'teste']) for (const r of ROT) {
  const it = inventario.filter(i => i.conj === conj && i.rot === r);
  console.log(`  ${conj.padEnd(6)} ${r.padEnd(5)}: ${String(it.length).padStart(3)} arquivos, ${(it.reduce((s, i) => s + i.s, 0) / 60).toFixed(1)} min (real ${(it.filter(i => i.tipo !== 'sintetico').reduce((s, i) => s + i.s, 0)).toFixed(0)} s)`);
}
