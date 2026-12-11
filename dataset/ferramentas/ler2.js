// Leitor dos logs novos: pares de F (início, fim). Nível pelo último "#OK M" (ou pelo nome do arquivo).
const fs = require('fs');
const med = a => { const s = [...a].sort((x, y) => x - y); return s[s.length >> 1]; };
const media = a => a.reduce((s, x) => s + x, 0) / a.length;
function ler(arq, nivelPadrao) {
  const pts = [], ev = []; let nivel = nivelPadrao;
  for (const l of fs.readFileSync(arq, 'utf8').split(/\r?\n/).map(s => s.trim())) {
    if (l.startsWith('#FALHAS')) ev.push({ t: 'F', i: pts.length, nivel });
    else if (/^#OK M[0-2]/.test(l)) nivel = +l[5];
    else { const m = /^(-?\d+\.\d+),(\d+)$/.exec(l); if (m) pts.push({ v: +m[1] * 1000, u: +m[2], nivel }); }
  }
  const pares = []; const F = ev.filter(e => e.t === 'F');
  for (let k = 0; k < F.length; k += 2) pares.push([F[k].i, k + 1 < F.length ? F[k + 1].i : pts.length]);
  return { pts, pares };
}
module.exports = { ler, med, media };
if (require.main === module) {
  const arqs = [['A_M0_txt.txt', 0], ['A_M1_txt.txt', 1], ['A_M2_txt.txt', 2], ['B_txt.txt', 0], ['C_txt_.txt', 0]];
  for (const [a, n] of arqs) {
    const { pts, pares } = ler('/mnt/user-data/uploads/' + a, n);
    console.log(`\n== ${a}: ${pts.length} pontos, ${pares.length} trechos`);
    pares.forEach(([i, j], k) => {
      const seg = pts.slice(i, j); let s = '';
      for (let q = 0; q + 50 <= seg.length; q += 250) { const b = seg.slice(q, q + 250); s += `${med(b.map(p => p.u))}/${media(b.map(p => p.v)).toFixed(1)} `; }
      console.log(`  trecho ${k + 1}: M${seg[0] ? seg[0].nivel : '?'} ${(seg.length / 50).toFixed(0)} s | a cada 5 s umid/vib: ${s}`);
    });
  }
}
