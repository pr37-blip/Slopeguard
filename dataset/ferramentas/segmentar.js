// Separa os trechos estáveis de cada rodada. Um trecho começa no "#OK M" ou no "#FALHAS" (o que vier depois) e vai
// até o próximo "#FALHAS". Dentro dele, fica só o MAIOR intervalo em que a umidade (mediana de 1 s) fica dentro de
// ±20 da mediana do próprio intervalo: o tempo de trocar o sensor de pote e limpar sai automaticamente.
// A zona é decidida pelo VALOR medido, não pela ordem planejada.
const fs = require('fs');
const LIM_SECO = 1600, LIM_SATURADO = 1250;   // fronteiras entre zonas tiradas dos próprios dados
function ler(arq) {
  const pts = [], ev = []; let nivel = null;
  for (const l of fs.readFileSync(arq, 'utf8').split(/\r?\n/).map(s => s.trim())) {
    if (l.startsWith('#FALHAS')) ev.push({ t: 'F', i: pts.length });
    else if (/^#OK M[0-2]/.test(l)) { nivel = +l[5]; ev.push({ t: 'M', i: pts.length, nivel }); }
    else { const m = /^(-?\d+\.\d+),(\d+)$/.exec(l); if (m) pts.push({ v: +m[1] * 1000, u: +m[2] }); }
  }
  return { pts, ev };
}
const med = a => { const s = [...a].sort((x, y) => x - y); return s[s.length >> 1]; };
function trechos(r) {
  const { pts, ev } = ler(`/mnt/user-data/uploads/rodada${r}.txt`);
  const nivel = ev.find(e => e.t === 'M').nivel, iM = ev.find(e => e.t === 'M').i;
  const fs_ = ev.filter(e => e.t === 'F').map(e => e.i);
  const out = [];
  for (let k = 0; k + 1 < fs_.length; k++) {
    const a = Math.max(fs_[k], iM), b = fs_[k + 1];
    if (b - a < 500) continue;
    const seg = pts.slice(a, b);
    const um = []; for (let s = 0; s + 50 <= seg.length; s += 50) um.push(med(seg.slice(s, s + 50).map(p => p.u)));
    let melhor = [0, 0];                                                     // maior trecho estável (em segundos)
    for (let i = 0; i < um.length; i++) for (let j = i + 1; j <= um.length; j++) {
      const c = med(um.slice(i, j)); if (um.slice(i, j).every(x => Math.abs(x - c) <= 20)) { if (j - i > melhor[1] - melhor[0]) melhor = [i, j]; } else break;
    }
    const [i0, i1] = [melhor[0] + 1, melhor[1] - 1];                          // tira 1 s de cada ponta
    const limpo = seg.slice(i0 * 50, i1 * 50);
    const u = med(limpo.map(p => p.u)), zona = u > LIM_SECO ? 'seco' : u > LIM_SATURADO ? 'umido' : 'saturado';
    out.push({ rodada: r, trecho: k + 1, nivel, zona, inicio_s: (a + i0 * 50) / 50, pts: limpo, umid: u });
  }
  return out;
}
const todos = [1, 2, 3].flatMap(trechos);
const st = a => { const m = a.reduce((s, x) => s + x, 0) / a.length; return [m, Math.sqrt(a.reduce((s, x) => s + (x - m) ** 2, 0) / a.length)]; };
console.log('rodada trecho nivel zona      segundos  vib(mg) med±dp  [p5..p95]      umid med  dp');
for (const t of todos) {
  const v = t.pts.map(p => p.v), u = t.pts.map(p => p.u), [vm, vd] = st(v), [, ud] = st(u), vs = [...v].sort((a, b) => a - b);
  console.log(`  ${t.rodada}      ${t.trecho}     M${t.nivel}   ${t.zona.padEnd(9)} ${(t.pts.length / 50).toFixed(0).padStart(4)}     ${vm.toFixed(2).padStart(5)}±${vd.toFixed(2)}   [${vs[Math.floor(v.length * .05)].toFixed(1)}..${vs[Math.floor(v.length * .95)].toFixed(1)}]   ${t.umid}  ${ud.toFixed(1)}`);
}
fs.writeFileSync('trechos.json', JSON.stringify(todos));
