// Junta os trechos estáveis de TODOS os logs: os 3 de hoje cedo (rodadas) e os 5 novos (A, B, C).
// Zona pelo valor medido. Fronteiras escolhidas no vão entre as zonas observadas (ver o resumo impresso).
const fs = require('fs'); const { ler, med, media } = require('./ler2.js');
const LIM_SECO = 1640, LIM_SATURADO = 1210;
const zonaDe = u => u > LIM_SECO ? 'seco' : u > LIM_SATURADO ? 'umido' : 'saturado';
function estavel(seg) {               // maior trecho com mediana de 1 s dentro de ±20 da mediana do trecho; tira 1 s de cada ponta
  const um = []; for (let s = 0; s + 50 <= seg.length; s += 50) um.push(med(seg.slice(s, s + 50).map(p => p.u)));
  let melhor = [0, 0];
  for (let i = 0; i < um.length; i++) for (let j = i + 1; j <= um.length; j++) {
    const c = med(um.slice(i, j)); if (um.slice(i, j).every(x => Math.abs(x - c) <= 20)) { if (j - i > melhor[1] - melhor[0]) melhor = [i, j]; } else break;
  }
  return seg.slice((melhor[0] + 1) * 50, (melhor[1] - 1) * 50);
}
const todos = [];
// manhã (formato antigo: trechos entre F consecutivos, já segmentados)
for (const t of JSON.parse(fs.readFileSync('trechos.json'))) todos.push({ fonte: `manha_r${t.rodada}t${t.trecho}`, nivel: t.nivel, pts: t.pts });
// tarde (pares de F)
for (const [arq, n, nome] of [['A_M0_txt.txt', 0, 'A0'], ['A_M1_txt.txt', 1, 'A1'], ['A_M2_txt.txt', 2, 'A2'], ['B_txt.txt', 0, 'B'], ['C_txt_.txt', 0, 'C']]) {
  const { pts, pares } = ler('/mnt/user-data/uploads/' + arq, n);
  pares.forEach(([i, j], k) => { const seg = pts.slice(i, j); if (seg.length < 500) return;
    const e = estavel(seg); if (e.length >= 500) todos.push({ fonte: `${nome}_t${k + 1}`, nivel: e[0].nivel, pts: e.map(p => ({ v: p.v, u: p.u })) }); });
}
for (const t of todos) { t.umid = med(t.pts.map(p => p.u)); t.zona = zonaDe(t.umid); t.vib = media(t.pts.map(p => p.v)); }
console.log('fonte          nível zona       seg   vib(mg)  umidade');
for (const t of todos) console.log(`${t.fonte.padEnd(14)} M${t.nivel}    ${t.zona.padEnd(9)} ${String(Math.round(t.pts.length / 50)).padStart(4)}   ${t.vib.toFixed(2).padStart(5)}   ${t.umid}`);
const resumo = {};
for (const t of todos) { const k = `M${t.nivel}`; (resumo[k] ||= []).push(t.vib); const z = t.zona; (resumo[z] ||= []).push(t.umid); }
console.log('\nFAIXAS OBSERVADAS'); for (const [k, v] of Object.entries(resumo)) console.log(`  ${k.padEnd(9)} ${Math.min(...v).toFixed(1)} a ${Math.max(...v).toFixed(1)}`);
console.log(`\nTotal real: ${(todos.reduce((s, t) => s + t.pts.length, 0) / 50 / 60).toFixed(1)} min`);
fs.writeFileSync('trechos2.json', JSON.stringify(todos.map((t, i) => ({ ...t, rodada: t.fonte, trecho: i + 1 }))));
