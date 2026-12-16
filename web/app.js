'use strict';
// Bilderrahmen – Weboberfläche (Handy, Tablet, PC). Einfach, groß, auf Deutsch.

// ================= Grundlagen =================
const $ = (s, w = document) => w.querySelector(s);
const $$ = (s, w = document) => [...w.querySelectorAll(s)];
const inhalt = $('#inhalt');
const zwei = n => String(n).padStart(2, '0');
const MONATE = ['Januar', 'Februar', 'März', 'April', 'Mai', 'Juni', 'Juli', 'August', 'September', 'Oktober', 'November', 'Dezember'];
const WOCHENTAGE = ['Sonntag', 'Montag', 'Dienstag', 'Mittwoch', 'Donnerstag', 'Freitag', 'Samstag'];

function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}
function el(html) { const t = document.createElement('template'); t.innerHTML = html.trim(); return t.content.firstElementChild; }
const warten = ms => new Promise(r => setTimeout(r, ms));

// Datum der Liste: Sekunden "Ortszeit als UTC" (wie im Rahmen)
function datumAus(d) { return new Date(d * 1000); }
function datumText(d, mitTag) {
  if (!d) return '';
  const x = datumAus(d);
  return (mitTag ? WOCHENTAGE[x.getUTCDay()] + ', ' : '') + `${x.getUTCDate()}. ${MONATE[x.getUTCMonth()]} ${x.getUTCFullYear()}`;
}
function monatText(d) { if (!d) return 'Ohne Datum'; const x = datumAus(d); return `${MONATE[x.getUTCMonth()]} ${x.getUTCFullYear()}`; }
function groesseText(b) {
  if (b >= 1e9) return (b / 1e9).toFixed(1).replace('.', ',') + ' GB';
  if (b >= 1e6) return Math.round(b / 1e6) + ' MB';
  return Math.max(1, Math.round(b / 1e3)) + ' KB';
}
function dauerText(ms) {
  const s = Math.round((ms || 0) / 1000);
  return s >= 3600 ? `${Math.floor(s / 3600)}:${zwei(Math.floor(s / 60) % 60)}:${zwei(s % 60)}` : `${Math.floor(s / 60)}:${zwei(s % 60)}`;
}
function minZuZeit(m) { return `${zwei(Math.floor(m / 60))}:${zwei(m % 60)}`; }
function zeitZuMin(t) { const [h, m] = t.split(':').map(Number); return h * 60 + m; }
const urlPfad = p => p.split('/').map(encodeURIComponent).join('/');
const dateiUrl = p => '/d/' + urlPfad(p);
function miniPfad(p) { const i = p.lastIndexOf('.'), s = p.lastIndexOf('/'); return '.rahmen/mini/' + (i > s ? p.slice(0, i) : p) + '.jpg'; }
function dateiname(p) { return p.slice(p.lastIndexOf('/') + 1); }
function videoTitel(p) {
  const n = dateiname(p).replace(/\.[^.]+$/, '');
  const m = n.match(/^\d{8}_\d{6}_[0-9a-zA-Z]+ (.+)$/);
  return m ? m[1] : '';
}

let meldungZeit = 0;
function meldung(text, ms = 3500) {
  const m = $('#meldung');
  m.textContent = text; m.hidden = false;
  clearTimeout(meldungZeit);
  meldungZeit = setTimeout(() => { m.hidden = true; }, ms);
}

// ================= Verbindung zum Rahmen =================
class Abgelehnt extends Error { }
async function api(pfad, { methode = 'GET', daten, roh } = {}) {
  const opt = { method: methode, headers: {} };
  if (methode !== 'GET') opt.headers['X-Rahmen'] = '1';
  if (daten !== undefined) { opt.headers['Content-Type'] = 'application/json'; opt.body = JSON.stringify(daten); }
  let r;
  try { r = await fetch(pfad, opt); }
  catch (e) { throw new Error('Der Bilderrahmen antwortet nicht. Ist er eingeschaltet und im selben WLAN?'); }
  if (r.status === 401) { anmeldungZeigen(); throw new Abgelehnt('Bitte anmelden'); }
  if (roh) { if (!r.ok) throw new Error('Fehler ' + r.status); return r; }
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.fehler || ('Fehler ' + r.status));
  return j;
}

const zustand = { status: null, liste: [], listeStand: -1, einst: null, auswahl: new Set(), auswahlModus: false, seite: '' };

async function statusLaden() {
  zustand.status = await api('/api/status');
  if (zustand.status.fotoFormat) Aufbereiten.formateSetzen(zustand.status);
  kopfZeigen();
  return zustand.status;
}
async function listeLaden(erzwingen) {
  const st = zustand.status;
  if (!erzwingen && st && st.stand === zustand.listeStand) return zustand.liste;
  const j = await api('/api/liste');
  zustand.liste = j.dateien || [];
  zustand.listeStand = j.stand;
  return zustand.liste;
}
function kopfZeigen() {
  const s = zustand.status;
  if (!s) return;
  $('#kopfName').textContent = s.name || 'Bilderrahmen';
  document.title = s.name || 'Bilderrahmen';
  if (s.angemeldet === false) { $('#kopfInfo').textContent = ''; return; }
  const teile = [];
  if (s.karte === 'ok') teile.push(`${s.fotos} Fotos`, `${s.videos} Videos`);
  else if (s.karte === 'fehlt') teile.push('Keine Speicherkarte');
  else teile.push('Speicherkarte nicht lesbar');
  if (s.liestEin) teile.push('liest gerade ein …');
  if (s.lotto && s.lotto.gewonnen) teile.unshift('🎉 Bitcoin-Lotto GEWONNEN!');
  $('#kopfInfo').textContent = teile.join(' · ');
}

// Uhrzeit an den Rahmen geben (falls er noch keine aus dem Internet hat)
function zeitSenden() { api('/api/zeit', { methode: 'POST', daten: { t: Math.floor(Date.now() / 1000) } }).catch(() => { }); }

// Bildschirm wach halten, solange umgewandelt/hochgeladen wird
let wachhalter = null, wachSperre = null;
async function wachHalten(an) {
  try {
    if (an) {
      if ('wakeLock' in navigator) { wachSperre = await navigator.wakeLock.request('screen'); return; }
      if (window.NoSleep) { wachhalter = wachhalter || new NoSleep(); await wachhalter.enable(); }
    } else {
      if (wachSperre) { wachSperre.release().catch(() => { }); wachSperre = null; }
      if (wachhalter) wachhalter.disable();
    }
  } catch (_) { /* nicht schlimm */ }
}

// ================= Seiten =================
const SEITEN = { fotos: fotosSeite, videos: videosSeite, einstellungen: einstellungenSeite, anleitung: anleitungSeite, papierkorb: papierkorbSeite };

function navigieren(seite) {
  if (!SEITEN[seite]) seite = 'fotos';
  if (location.hash !== '#' + seite) history.replaceState(null, '', '#' + seite);
  zustand.seite = seite;
  zustand.auswahlModus = false; zustand.auswahl.clear();
  $$('.reiter').forEach(b => b.classList.toggle('aktiv', b.dataset.seite === seite || (seite === 'papierkorb' && b.dataset.seite === 'einstellungen')));
  window.scrollTo(0, 0);
  SEITEN[seite]().catch(fehlerZeigen);
}
function fehlerZeigen(e) {
  if (e instanceof Abgelehnt) return;
  inhalt.innerHTML = '';
  inhalt.append(el(`<div class="fehlerbox"><h2>Das hat nicht geklappt</h2><p>${esc(e.message)}</p>
    <button class="haupt breit" onclick="location.reload()">Noch einmal versuchen</button></div>`));
}

// ---------- Anmelden ----------
function anmeldungZeigen() {
  $('#leiste').hidden = true;
  inhalt.innerHTML = '';
  const k = el(`<div class="karte">
    <h1>Anmelden</h1>
    <p>Dieser Bilderrahmen ist mit einem Kennwort geschützt.</p>
    <div class="feld"><label for="kw">Kennwort</label><input type="password" id="kw" autocomplete="current-password"></div>
    <button class="haupt breit" id="los">Anmelden</button>
    <p class="leise">Kennwort vergessen? In der gedruckten Anleitung steht, wie man es zurücksetzt.</p></div>`);
  inhalt.append(k);
  const los = async () => {
    try {
      await api('/api/anmelden', { methode: 'POST', daten: { kennwort: $('#kw').value } });
      start();
    } catch (e) { if (!(e instanceof Abgelehnt)) meldung(e.message); }
  };
  $('#los').onclick = los;
  $('#kw').onkeydown = e => { if (e.key === 'Enter') los(); };
  $('#kw').focus();
}

// ---------- Fotos ----------
const SEITE_GROESSE = 240;
async function fotosSeite() {
  inhalt.innerHTML = '<div class="laden">Fotos werden geladen …</div>';
  await statusLaden();
  const st = zustand.status;
  if (st.karte !== 'ok') return karteFehlt();
  await listeLaden();
  const fotos = zustand.liste.filter(d => d.a === 0).sort((a, b) => b.d - a.d || (a.p < b.p ? 1 : -1));
  const unpassend = zustand.liste.filter(d => d.a === 2);
  inhalt.innerHTML = '';
  inhalt.append(hinzufuegenKnopf('Fotos und Videos hinzufügen'));
  if (unpassend.length) inhalt.append(unpassendHinweis(unpassend));
  if (st.liestEin) inhalt.append(el('<div class="hinweis">Der Rahmen liest die Speicherkarte gerade ein. Gleich erscheinen alle Fotos.</div>'));
  if (!fotos.length) {
    inhalt.append(el(`<div class="karte mittig"><h2>Noch keine Fotos</h2><p>Tippen Sie oben auf <b>„Fotos und Videos hinzufügen“</b>
      und wählen Sie Bilder aus Ihrer Galerie.</p></div>`));
    return;
  }
  const werkzeug = el(`<div class="werkzeug">
    <button class="rand" id="wahlKnopf">☑️ Auswählen</button>
    <button class="gefahr" id="weg" hidden>🗑️ Löschen</button>
    <button class="rand" id="abbrechen" hidden>Fertig</button></div>`);
  inhalt.append(el(`<p class="leise">${fotos.length} Fotos – zum Ansehen auf ein Foto tippen.</p>`));
  inhalt.append(werkzeug);
  const raster = el('<div class="raster"></div>');
  inhalt.append(raster);
  let gezeigt = 0, letzterMonat = '';
  const mehr = el('<button class="rand breit" style="margin-top:14px">Weitere Fotos zeigen</button>');
  function weitere() {
    const bis = Math.min(fotos.length, gezeigt + SEITE_GROESSE);
    const f = document.createDocumentFragment();
    for (; gezeigt < bis; gezeigt++) {
      const d = fotos[gezeigt];
      const m = monatText(d.d);
      if (m !== letzterMonat) { f.append(el(`<div class="monat">${esc(m)}</div>`)); letzterMonat = m; }
      f.append(kachel(d));
    }
    raster.append(f);
    mehr.hidden = gezeigt >= fotos.length;
  }
  mehr.onclick = weitere;
  inhalt.append(mehr);
  weitere();

  const auswahlAnzeigen = () => {
    raster.classList.toggle('auswahl', zustand.auswahlModus);
    $('#wahlKnopf').hidden = zustand.auswahlModus;
    $('#weg').hidden = !zustand.auswahlModus;
    $('#abbrechen').hidden = !zustand.auswahlModus;
    $('#weg').disabled = !zustand.auswahl.size;
    $('#weg').textContent = zustand.auswahl.size ? `🗑️ ${zustand.auswahl.size} löschen` : '🗑️ Fotos antippen';
  };
  $('#wahlKnopf').onclick = () => { zustand.auswahlModus = true; auswahlAnzeigen(); };
  $('#abbrechen').onclick = () => {
    zustand.auswahlModus = false; zustand.auswahl.clear();
    $$('.kachel.gewaehlt', raster).forEach(k => k.classList.remove('gewaehlt'));
    auswahlAnzeigen();
  };
  $('#weg').onclick = async () => {
    const n = zustand.auswahl.size;
    if (!(await frage(`${n} ${n === 1 ? 'Foto' : 'Fotos'} löschen?`, 'Gelöschte Fotos kommen in den Papierkorb und können 30 Tage lang zurückgeholt werden.', 'Ja, löschen', true))) return;
    await loeschen([...zustand.auswahl]);
    fotosSeite();
  };
  raster.addEventListener('click', e => {
    const k = e.target.closest('.kachel');
    if (!k) return;
    const p = k.dataset.p;
    if (zustand.auswahlModus) {
      if (zustand.auswahl.has(p)) zustand.auswahl.delete(p); else zustand.auswahl.add(p);
      k.classList.toggle('gewaehlt', zustand.auswahl.has(p));
      auswahlAnzeigen();
    } else {
      fotoAnsehen(fotos, fotos.findIndex(x => x.p === p));
    }
  });
}

function kachel(d) {
  const k = el(`<button class="kachel" data-p="${esc(d.p)}" aria-label="Foto vom ${esc(datumText(d.d))}">
    <img loading="lazy" alt="" src="${dateiUrl(miniPfad(d.p))}"><span class="haken">✓</span></button>`);
  if (d.f) k.append(el('<span class="marke">⚠️ nicht lesbar</span>'));
  if (zustand.auswahl.has(d.p)) k.classList.add('gewaehlt');
  const img = $('img', k);
  img.onerror = () => {
    // Vorschaubild fehlt (z. B. Foto am PC auf die Karte kopiert): großes Bild zeigen und Vorschau nachreichen
    img.onerror = () => { img.replaceWith(el('<span class="ersatz">Kein Vorschaubild</span>')); };
    img.src = dateiUrl(d.p);
    miniNachreichen(d.p);
  };
  return k;
}

// Selbstheilung: fehlende Vorschaubilder nacheinander erzeugen
const miniWarteschlange = [];
let miniLaeuft = false;
function miniNachreichen(p) {
  if (miniWarteschlange.includes(p)) return;
  miniWarteschlange.push(p);
  if (miniLaeuft) return;
  miniLaeuft = true;
  (async () => {
    while (miniWarteschlange.length) {
      const pfad = miniWarteschlange.shift();
      try {
        const r = await fetch(dateiUrl(pfad));
        if (!r.ok) continue;
        const mini = await Aufbereiten.miniAusBild(await r.blob());
        await Aufbereiten.hochladen(miniPfad(pfad), mini);
      } catch (_) { /* nächstes Mal wieder */ }
    }
    miniLaeuft = false;
  })();
}

function fotoAnsehen(fotos, i) {
  if (i < 0) return;
  const d = fotos[i];
  const dlg = dialog(`<h2>${esc(datumText(d.d, true) || dateiname(d.p))}</h2>
    <img class="gross" src="${dateiUrl(d.p)}" alt="Foto">
    <div class="knopfreihe">
      <button class="rand" id="vor" ${i <= 0 ? 'disabled' : ''}>◀ Vorheriges</button>
      <button class="rand" id="nach" ${i >= fotos.length - 1 ? 'disabled' : ''}>Nächstes ▶</button>
    </div>
    <div class="knopfreihe">
      <button class="haupt" id="zeigen">🖼️ Jetzt am Rahmen zeigen</button>
      <a class="knopf rand" href="${dateiUrl(d.p)}?laden=1" download>⬇️ Herunterladen</a>
      <button class="gefahr" id="weg">🗑️ Löschen</button>
    </div>
    <button class="rand breit" id="zu">Schließen</button>`);
  $('#zu', dlg).onclick = dialogZu;
  $('#vor', dlg).onclick = () => fotoAnsehen(fotos, i - 1);
  $('#nach', dlg).onclick = () => fotoAnsehen(fotos, i + 1);
  $('#zeigen', dlg).onclick = async () => {
    try { await api('/api/zeigen', { methode: 'POST', daten: { pfad: d.p } }); meldung('Das Foto erscheint jetzt am Rahmen.'); }
    catch (e) { meldung(e.message); }
  };
  $('#weg', dlg).onclick = async () => {
    if (!(await frage('Dieses Foto löschen?', 'Es kommt in den Papierkorb und kann 30 Tage lang zurückgeholt werden.', 'Ja, löschen', true))) return;
    await loeschen([d.p]);
    fotosSeite();
  };
  // Wischen zum Blättern
  let x0 = null;
  const bild = $('.gross', dlg);
  bild.addEventListener('touchstart', e => { x0 = e.touches[0].clientX; }, { passive: true });
  bild.addEventListener('touchend', e => {
    if (x0 === null) return;
    const dx = e.changedTouches[0].clientX - x0; x0 = null;
    if (dx > 60 && i > 0) fotoAnsehen(fotos, i - 1);
    else if (dx < -60 && i < fotos.length - 1) fotoAnsehen(fotos, i + 1);
  });
}

async function loeschen(pfade) {
  try {
    const r = await api('/api/loeschen', { methode: 'POST', daten: { dateien: pfade } });
    meldung(r.fehler ? `${r.geloescht} gelöscht, ${r.fehler} ging nicht.` : `${r.geloescht} gelöscht. (Im Papierkorb unter „Einstellungen“)`);
    zustand.listeStand = -1;
  } catch (e) { meldung(e.message); }
}

function karteFehlt() {
  const st = zustand.status;
  inhalt.innerHTML = '';
  if (st.karte === 'fehlt') {
    inhalt.append(el(`<div class="hinweis"><h2>Keine Speicherkarte</h2>
      <p>Im Bilderrahmen steckt keine Speicherkarte. Bitte den Rahmen ausstecken, eine Karte einstecken (Schrift nach oben)
      und wieder einstecken.</p></div>`));
  } else {
    inhalt.append(el(`<div class="fehlerbox"><h2>Die Speicherkarte ist nicht lesbar</h2>
      <p>Vielleicht ist sie falsch eingerichtet (formatiert). Unter <b>Einstellungen → Speicherkarte</b> kann man sie
      passend einrichten. <b>Achtung:</b> Dabei wird alles auf der Karte gelöscht.</p>
      <button class="haupt breit" onclick="location.hash='#einstellungen'">Zu den Einstellungen</button></div>`));
  }
}

// ---------- Videos ----------
async function videosSeite() {
  inhalt.innerHTML = '<div class="laden">Videos werden geladen …</div>';
  await statusLaden();
  if (zustand.status.karte !== 'ok') return karteFehlt();
  await listeLaden();
  const videos = zustand.liste.filter(d => d.a === 1).sort((a, b) => b.d - a.d);
  const unpassend = zustand.liste.filter(d => d.a === 2);
  inhalt.innerHTML = '';
  inhalt.append(hinzufuegenKnopf('Videos hinzufügen'));
  if (unpassend.length) inhalt.append(unpassendHinweis(unpassend));
  if (!videos.length) {
    inhalt.append(el(`<div class="karte mittig"><h2>Noch keine Videos</h2><p>Tippen Sie oben auf <b>„Videos hinzufügen“</b>.
      Videos werden dabei für den Rahmen umgewandelt – das dauert etwa so lange wie das Video selbst.</p></div>`));
    return;
  }
  inhalt.append(el(`<p class="leise">${videos.length} Videos. Am Rahmen: aufs Bild tippen → „Videos“.</p>`));
  const liste = el('<div class="videoliste"></div>');
  for (const v of videos) {
    const titel = videoTitel(v.p) || datumText(v.d) || dateiname(v.p);
    const k = el(`<div class="videokarte">
      <div class="bild"><img loading="lazy" alt="" src="${dateiUrl(miniPfad(v.p))}"><span class="dauer">${dauerText(v.ms)}</span></div>
      <div class="unten"><div class="titel">${esc(titel)}</div><div class="leise">${esc(datumText(v.d))} · ${groesseText(v.g)}</div>
      <div class="knopfreihe">
        <button class="haupt" data-t="ab">▶️ Am Rahmen abspielen</button>
        <button class="rand" data-t="name">✏️ Name</button>
        <button class="gefahr" data-t="weg">🗑️ Löschen</button>
      </div></div></div>`);
    $('img', k).onerror = function () { this.replaceWith(el('<span class="ersatz" style="color:#bbb">🎬</span>')); };
    $('[data-t=ab]', k).onclick = async () => {
      try { await api('/api/zeigen', { methode: 'POST', daten: { pfad: v.p } }); meldung('Das Video startet jetzt am Rahmen.'); }
      catch (e) { meldung(e.message); }
    };
    $('[data-t=name]', k).onclick = () => videoUmbenennen(v);
    $('[data-t=weg]', k).onclick = async () => {
      if (!(await frage('Dieses Video löschen?', `„${titel}“ kommt in den Papierkorb und kann 30 Tage lang zurückgeholt werden.`, 'Ja, löschen', true))) return;
      await loeschen([v.p]);
      videosSeite();
    };
    liste.append(k);
  }
  inhalt.append(liste);
}

function videoUmbenennen(v) {
  const dlg = dialog(`<h2>Name des Videos</h2>
    <p>Dieser Name steht am Rahmen unter dem Video.</p>
    <div class="feld"><input type="text" id="nm" maxlength="40" value="${esc(videoTitel(v.p))}" placeholder="z. B. Weihnachten bei Oma"></div>
    <div class="knopfreihe"><button class="rand" id="ab">Abbrechen</button><button class="haupt" id="ok">Speichern</button></div>`);
  $('#ab', dlg).onclick = dialogZu;
  $('#ok', dlg).onclick = async () => {
    const t = Aufbereiten.titelBereinigen($('#nm', dlg).value);
    const name = dateiname(v.p).replace(/\.[^.]+$/, '');
    const kern = (name.match(/^\d{8}_\d{6}_[0-9a-zA-Z]+/) || [name])[0];
    const neu = v.p.slice(0, v.p.lastIndexOf('/') + 1) + kern + (t ? ' ' + t : '') + '.avi';
    if (neu === v.p) return dialogZu();
    try { await api('/api/umbenennen', { methode: 'POST', daten: { alt: v.p, neu } }); dialogZu(); meldung('Gespeichert.'); zustand.listeStand = -1; videosSeite(); }
    catch (e) { meldung(e.message); }
  };
  $('#nm', dlg).focus();
}

// ---------- Hinzufügen ----------
function hinzufuegenKnopf(text) {
  const b = el(`<button class="riesig"><span class="plus">＋</span> ${esc(text)}</button>`);
  b.onclick = () => $('#dateiwahl').click();
  return b;
}
$('#dateiwahl').addEventListener('change', e => {
  const dateien = [...e.target.files];
  e.target.value = '';
  if (dateien.length) hochladenStarten(dateien.map(f => ({ datei: f })));
});

function unpassendHinweis(unpassend) {
  const h = el(`<div class="hinweis"><b>${unpassend.length} ${unpassend.length === 1 ? 'Datei' : 'Dateien'} auf der Speicherkarte</b>
    ${unpassend.length === 1 ? 'kann' : 'können'} der Rahmen noch nicht zeigen (z. B. iPhone-Fotos oder Handy-Videos, die direkt auf die Karte kopiert wurden).
    Dieses Gerät kann sie jetzt passend umwandeln.<div class="knopfreihe"><button class="haupt">Jetzt umwandeln</button></div></div>`);
  $('button', h).onclick = () => hochladenStarten(unpassend.map(u => ({ vonKarte: u })));
  return h;
}

let hochladenAktiv = false;
async function hochladenStarten(aufgaben) {
  if (hochladenAktiv) return meldung('Es wird gerade schon hochgeladen.');
  hochladenAktiv = true;
  let abbruch = false;
  const dlg = dialog(`<h2>Wird zum Rahmen gebracht</h2>
    <p class="zustand" id="hz">Wird vorbereitet …</p>
    <div class="balken"><div id="hb"></div></div>
    <p class="leise" id="hd"></p>
    <video class="vorschau-video" id="hv" muted playsinline hidden></video>
    <div class="hinweis" id="hw">Bitte diese Seite <b>offen lassen</b>, bis „Fertig“ erscheint. Das Handy nicht sperren.</div>
    <ul class="liste-ergebnis" id="hl"></ul>
    <button class="rand breit" id="hx">Abbrechen</button>`, true);
  const z = $('#hz', dlg), balken = $('#hb', dlg), detail = $('#hd', dlg), liste = $('#hl', dlg), vid = $('#hv', dlg), knopf = $('#hx', dlg);
  knopf.onclick = () => { abbruch = true; knopf.disabled = true; knopf.textContent = 'Wird abgebrochen …'; };
  const ergebnis = { fotos: 0, videos: 0, doppelt: 0, fehler: 0, gekuerzt: 0 };
  const eintrag = (text, art) => { liste.prepend(el(`<li>${art === 'gut' ? '✅' : art === 'doppelt' ? '↩️' : '❌'} ${esc(text)}</li>`)); };
  await wachHalten(true);
  try {
    await statusLaden();
    if (zustand.status.karte !== 'ok') throw new Error('Im Rahmen ist keine lesbare Speicherkarte.');
    await listeLaden(true);
    const vorhanden = new Set();
    for (const d of zustand.liste) { const m = dateiname(d.p).match(/^\d{8}_\d{6}_([0-9a-f]{10})/); if (m) vorhanden.add(m[1]); }

    // Fotos zuerst (schnell), dann Videos
    aufgaben.forEach(a => { a.name = a.datei ? a.datei.name : dateiname(a.vonKarte.p); });
    aufgaben.sort((a, b) => (artVon(a) === 'video') - (artVon(b) === 'video'));
    function artVon(a) { return a.datei ? Aufbereiten.art(a.datei) : (/\.(jpe?g|jfif|png|gif|webp|bmp|heic|heif|avif|tiff?)$/i.test(a.name) ? 'foto' : 'video'); }

    for (let i = 0; i < aufgaben.length && !abbruch; i++) {
      const a = aufgaben[i];
      const nr = `${i + 1} von ${aufgaben.length}`;
      z.textContent = `${nr}: ${a.name}`;
      balken.style.width = (i / aufgaben.length * 100) + '%';
      detail.textContent = '';
      try {
        let datei = a.datei;
        if (a.vonKarte) {
          detail.textContent = 'Wird vom Rahmen gelesen …';
          const r = await fetch(dateiUrl(a.vonKarte.p));
          if (!r.ok) throw new Error('Datei nicht lesbar');
          const b = await r.blob();
          datei = new File([b], a.name, { type: b.type, lastModified: (a.vonKarte.d || 0) * 1000 });
        }
        const art = Aufbereiten.art(datei) || artVon(a);
        if (!art) throw new Error('Kein Foto und kein Video');
        const fp = await Aufbereiten.fingerabdruck(datei);
        if (vorhanden.has(fp)) {
          ergebnis.doppelt++; eintrag(`${a.name}: ist schon auf dem Rahmen`, 'doppelt');
          if (a.vonKarte) await api('/api/loeschen', { methode: 'POST', daten: { dateien: [a.vonKarte.p] } });
          continue;
        }
        if (art === 'foto') {
          detail.textContent = 'Foto wird vorbereitet …';
          const datum = await Aufbereiten.fotoDatum(datei);
          const { jpg, mini } = await Aufbereiten.fotoAufbereiten(datei);
          const ziel = `Fotos/${datum.getFullYear()}/${Aufbereiten.stempel(datum)}_${fp}.jpg`;
          detail.textContent = 'Wird gesendet …';
          await Aufbereiten.hochladen(miniPfad(ziel), mini);
          await Aufbereiten.hochladen(ziel, jpg);
          ergebnis.fotos++; eintrag(a.name, 'gut');
        } else {
          vid.hidden = false;
          const datum = (await Aufbereiten.videoDatum(datei)) || new Date(datei.lastModified || Date.now());
          const titel = Aufbereiten.titelVorschlag(a.name);
          const ziel = `Videos/${Aufbereiten.stempel(datum)}_${fp}${titel ? ' ' + titel : ''}.avi`;
          const start = Date.now();
          const r = await Aufbereiten.videoAufbereiten(datei, {
            ziel, miniZiel: miniPfad(ziel), anzeige: vid, abgebrochen: () => abbruch,
            fortschritt: (anteil, text) => {
              balken.style.width = ((i + anteil) / aufgaben.length * 100) + '%';
              if (text) { detail.textContent = text; return; }
              const vergangen = (Date.now() - start) / 1000;
              const rest = anteil > 0.03 ? Math.max(0, vergangen / anteil - vergangen) : 0;
              detail.textContent = `Video wird umgewandelt und gesendet: ${Math.round(anteil * 100)} %` +
                (rest > 5 ? ` – noch etwa ${rest > 90 ? Math.round(rest / 60) + ' Minuten' : Math.round(rest) + ' Sekunden'}` : '');
            },
          });
          vid.hidden = true;
          ergebnis.videos++;
          if (r.gekuerzt) ergebnis.gekuerzt++;
          eintrag(a.name + (r.gekuerzt ? ' (gekürzt auf 20 Minuten)' : ''), 'gut');
        }
        vorhanden.add(fp);
        if (a.vonKarte) await api('/api/loeschen', { methode: 'POST', daten: { dateien: [a.vonKarte.p] } });
      } catch (e) {
        vid.hidden = true;
        if (e.abbruch) break;
        if (e.vorhanden) { ergebnis.doppelt++; eintrag(`${a.name}: ist schon auf dem Rahmen`, 'doppelt'); continue; }
        ergebnis.fehler++;
        eintrag(`${a.name}: ${(e && e.message) || 'unbekannter Fehler'}`, 'fehler');
        if (/Speicherkarte im Rahmen ist voll|anmelden/.test(e.message)) break;
      }
    }
    balken.style.width = '100%';
    const t = [];
    if (ergebnis.fotos) t.push(`${ergebnis.fotos} ${ergebnis.fotos === 1 ? 'Foto' : 'Fotos'}`);
    if (ergebnis.videos) t.push(`${ergebnis.videos} ${ergebnis.videos === 1 ? 'Video' : 'Videos'}`);
    z.textContent = abbruch ? 'Abgebrochen.' : (t.length ? `Fertig! ${t.join(' und ')} ${ergebnis.fotos + ergebnis.videos === 1 ? 'ist' : 'sind'} jetzt auf dem Rahmen.` : 'Fertig.');
    const zusatz = [];
    if (ergebnis.doppelt) zusatz.push(`${ergebnis.doppelt} waren schon vorhanden`);
    if (ergebnis.fehler) zusatz.push(`${ergebnis.fehler} ging${ergebnis.fehler === 1 ? '' : 'en'} nicht (siehe Liste)`);
    detail.textContent = zusatz.join(', ');
    if (ergebnis.fotos && !abbruch) detail.textContent += (detail.textContent ? '. ' : '') + 'Die neuen Fotos zeigt der Rahmen als Nächstes.';
  } catch (e) {
    z.textContent = 'Das hat nicht geklappt.';
    detail.textContent = e.message;
  } finally {
    await wachHalten(false);
    hochladenAktiv = false;
    $('#hw', dlg).hidden = true;
    knopf.disabled = false; knopf.textContent = 'Fertig – Schließen'; knopf.className = 'haupt breit';
    knopf.onclick = () => { dialogZu(); zustand.listeStand = -1; navigieren(zustand.seite || 'fotos'); };
  }
}

// ---------- Dialoge ----------
function dialog(html, festhalten) {
  const s = $('#schicht');
  s.innerHTML = '';
  const d = el(`<div class="dialog" role="dialog" aria-modal="true">${html}</div>`);
  s.append(d);
  s.hidden = false;
  s.onclick = festhalten ? null : e => { if (e.target === s) dialogZu(); };
  document.body.style.overflow = 'hidden';
  s.scrollTop = 0;
  return d;
}
function dialogZu() { const s = $('#schicht'); s.hidden = true; s.innerHTML = ''; document.body.style.overflow = ''; }
function frage(titel, text, jaText, gefaehrlich) {
  return new Promise(ok => {
    const d = dialog(`<h2>${esc(titel)}</h2><p>${esc(text)}</p>
      <div class="knopfreihe"><button class="rand" id="nein">Nein, abbrechen</button>
      <button class="${gefaehrlich ? 'gefahr' : 'haupt'}" id="ja">${esc(jaText)}</button></div>`);
    $('#nein', d).onclick = () => { dialogZu(); ok(false); };
    $('#ja', d).onclick = () => { dialogZu(); ok(true); };
  });
}

// ---------- Papierkorb ----------
async function papierkorbSeite() {
  inhalt.innerHTML = '<div class="laden">Papierkorb wird geladen …</div>';
  const eintraege = await api('/api/papierkorb');
  inhalt.innerHTML = '';
  inhalt.append(el(`<h1>🗑️ Papierkorb</h1>`));
  inhalt.append(el(`<p>Gelöschte Fotos und Videos bleiben hier 30 Tage, dann verschwinden sie von selbst.</p>`));
  const zurueck = el('<button class="rand breit">← Zurück zu den Einstellungen</button>');
  zurueck.onclick = () => { location.hash = '#einstellungen'; };
  if (!eintraege.length) {
    inhalt.append(el('<div class="karte mittig"><p>Der Papierkorb ist leer.</p></div>'));
    inhalt.append(zurueck);
    return;
  }
  eintraege.sort((a, b) => (a.tag < b.tag ? 1 : -1));
  const liste = el('<div class="karte"></div>');
  for (const e of eintraege) {
    const t = e.tag;
    const geloescht = `${+t.slice(6, 8)}. ${MONATE[+t.slice(4, 6) - 1]} ${t.slice(0, 4)}`;
    const istVideo = /\.avi$/i.test(e.p);
    const name = istVideo ? (videoTitel(e.p) || 'Video') : 'Foto';
    const m = dateiname(e.p).match(/^(\d{4})(\d{2})(\d{2})_/);
    const von = m ? ` vom ${+m[3]}. ${MONATE[+m[2] - 1]} ${m[1]}` : ` (${dateiname(e.p)})`;
    const z = el(`<div class="schalter" style="cursor:default"><div><b>${istVideo ? '🎬' : '🖼️'} ${esc(name + von)}</b>
      <div class="leise">gelöscht am ${esc(geloescht)} · ${groesseText(e.g)}</div></div><button class="rand">Zurückholen</button></div>`);
    $('button', z).onclick = async () => {
      try { await api('/api/wiederherstellen', { methode: 'POST', daten: { eintraege: [e] } }); meldung('Zurückgeholt.'); zustand.listeStand = -1; papierkorbSeite(); }
      catch (x) { meldung(x.message); }
    };
    liste.append(z);
  }
  inhalt.append(liste);
  const leeren = el('<button class="gefahr breit">Papierkorb jetzt endgültig leeren</button>');
  leeren.onclick = async () => {
    if (!(await frage('Papierkorb leeren?', 'Alles im Papierkorb wird endgültig gelöscht. Das kann man nicht rückgängig machen.', 'Ja, endgültig löschen', true))) return;
    try { await api('/api/papierkorb-leeren', { methode: 'POST' }); meldung('Der Papierkorb ist leer.'); papierkorbSeite(); }
    catch (x) { meldung(x.message); }
  };
  inhalt.append(leeren);
  inhalt.append(el('<div style="height:12px"></div>'));
  inhalt.append(zurueck);
}

// ---------- Einstellungen ----------
async function einstellungenSeite() {
  inhalt.innerHTML = '<div class="laden">Einstellungen werden geladen …</div>';
  await statusLaden();
  const e = zustand.einst = await api('/api/einstellungen');
  const st = zustand.status;
  inhalt.innerHTML = '';
  inhalt.append(el('<h1>⚙️ Einstellungen</h1>'));
  inhalt.append(el('<p class="leise">Änderungen werden sofort gespeichert.</p>'));

  // Zeiten
  const zeiten = el(`<div class="karte"><h2 style="margin-top:0">⏰ Ein- und Ausschalten</h2>
    <label class="schalter"><span>Bildschirm automatisch ein- und ausschalten</span><input type="checkbox" id="timerAn"></label>
    <div class="zeiten" id="zeitFelder">
      <div class="feld"><label for="an">Morgens an um</label><input type="time" id="an" step="300"></div>
      <div class="feld"><label for="aus">Abends aus um</label><input type="time" id="aus" step="300"></div>
    </div>
    <div class="feld"><label for="wach">Nach Antippen im Dunkeln an für</label>
      <select id="wach">${[5, 10, 15, 30, 60].map(m => `<option value="${m}">${m} Minuten</option>`).join('')}</select></div>
    <p class="leise" id="uhrInfo"></p></div>`);
  inhalt.append(zeiten);
  $('#timerAn').checked = e.timerAn;
  $('#an').value = minZuZeit(e.an); $('#aus').value = minZuZeit(e.aus);
  wahlSetzen($('#wach'), e.wach);
  const zf = () => { $('#zeitFelder').style.opacity = e.timerAn ? 1 : 0.4; };
  zf();
  $('#timerAn').onchange = () => { e.timerAn = $('#timerAn').checked; zf(); speichern({ timerAn: e.timerAn }); };
  $('#an').onchange = () => { if ($('#an').value) speichern({ an: zeitZuMin($('#an').value) }); };
  $('#aus').onchange = () => { if ($('#aus').value) speichern({ aus: zeitZuMin($('#aus').value) }); };
  $('#wach').onchange = () => speichern({ wach: +$('#wach').value });
  const jetzt = st.zeitOk ? new Date(st.zeit * 1000) : null;
  $('#uhrInfo').textContent = jetzt
    ? `Uhrzeit im Rahmen: ${zwei(jetzt.getHours())}:${zwei(jetzt.getMinutes())} Uhr – Quelle: ${st.zeitQuelle}.`
    : 'Der Rahmen kennt die Uhrzeit noch nicht (kein Internet). Bis dahin bleibt der Bildschirm an.';

  // Diashow
  const dia = el(`<div class="karte"><h2 style="margin-top:0">🖼️ Diashow</h2>
    <div class="feldname">Reihenfolge der Fotos</div>
    <label class="wahl"><input type="radio" name="rf" value="0"> Zufällig gemischt</label>
    <label class="wahl"><input type="radio" name="rf" value="1"> Nach Datum – älteste zuerst</label>
    <label class="wahl"><input type="radio" name="rf" value="2"> Nach Datum – neueste zuerst</label>
    <div class="feld"><label for="dauer">Jedes Foto zeigen für</label>
      <select id="dauer">${[[10, '10 Sekunden'], [20, '20 Sekunden'], [30, '30 Sekunden'], [60, '1 Minute'], [120, '2 Minuten'], [300, '5 Minuten'], [900, '15 Minuten'], [3600, '1 Stunde']]
      .map(([v, t]) => `<option value="${v}">${t}</option>`).join('')}</select></div>
    <label class="schalter"><span>Uhrzeit auf dem Foto zeigen</span><input type="checkbox" id="uhr"></label>
    <label class="schalter"><span>Aufnahmedatum auf dem Foto zeigen</span><input type="checkbox" id="datum"></label>
    <label class="schalter"><span>Bild auf den Kopf drehen (wenn der Rahmen umgedreht steht)</span><input type="checkbox" id="gedreht"></label>
    <div class="feld"><label for="menue">Menü am Rahmen schließt sich nach</label>
      <select id="menue">${[1, 2, 3, 5, 10].map(m => `<option value="${m}">${m} ${m === 1 ? 'Minute' : 'Minuten'}</option>`).join('')}</select></div></div>`);
  inhalt.append(dia);
  $$('input[name=rf]', dia).forEach(r => { r.checked = +r.value === e.reihenfolge; r.onchange = () => speichern({ reihenfolge: +r.value }); });
  wahlSetzen($('#dauer'), e.dauer); $('#dauer').onchange = () => speichern({ dauer: +$('#dauer').value });
  wahlSetzen($('#menue'), e.menue); $('#menue').onchange = () => speichern({ menue: +$('#menue').value });
  for (const k of ['uhr', 'datum', 'gedreht']) { $('#' + k).checked = e[k]; $('#' + k).onchange = () => speichern({ [k]: $('#' + k).checked }); }

  // WLAN
  const wlan = el(`<div class="karte"><h2 style="margin-top:0">📶 WLAN</h2>
    <p class="zustand">${esc(st.wlan)}</p>
    <p>Adresse dieser Seite: <b>${esc(st.adresse)}</b>${st.hostname ? ` oder <b>http://${esc(st.hostname)}.local</b>` : ''}</p>
    <p class="leise">Nur nötig bei neuem Router oder neuem WLAN-Kennwort.</p>
    <button class="haupt breit" id="wlanNeu">Anderes WLAN einstellen</button></div>`);
  inhalt.append(wlan);
  $('#wlanNeu').onclick = () => wlanAssistent(false);

  // Name + Kennwort
  const name = el(`<div class="karte"><h2 style="margin-top:0">🏷️ Name und Kennwort</h2>
    <div class="feld"><label for="nm">Name des Rahmens</label><input type="text" id="nm" maxlength="32"></div>
    <p class="leise">Der Name steht oben auf dieser Seite und ergibt die Adresse im WLAN.</p>
    <div class="feldname" style="margin-top:18px">Kennwort für diese Seite</div>
    <p>${e.kennwort ? 'Die Seite ist mit einem Kennwort geschützt.' : 'Zurzeit kann jeder im WLAN diese Seite öffnen (zu Hause meist in Ordnung).'}</p>
    <button class="rand breit" id="kwKnopf">${e.kennwort ? 'Kennwort ändern oder entfernen' : 'Kennwort festlegen'}</button></div>`);
  inhalt.append(name);
  $('#nm').value = e.name;
  $('#nm').onchange = () => { const v = $('#nm').value.trim(); if (v) speichern({ name: v }); };
  $('#kwKnopf').onclick = () => kennwortDialog(e.kennwort);

  // Speicherkarte
  const k = el(`<div class="karte"><h2 style="margin-top:0">💾 Speicherkarte</h2><div id="kInfo"></div>
    <div class="knopfreihe">
      <button class="rand" id="korb">🗑️ Papierkorb öffnen</button>
      <button class="rand" id="einlesen">🔄 Karte neu einlesen</button>
    </div><div id="format"></div></div>`);
  inhalt.append(k);
  if (st.karte === 'ok') {
    const belegt = st.gesamt - st.frei;
    $('#kInfo').append(el(`<div><p>${st.fotos} Fotos, ${st.videos} Videos. Noch frei: <b>${groesseText(st.frei)}</b> von ${groesseText(st.gesamt)}.</p>
      <div class="platz"><div style="width:${Math.round(belegt / st.gesamt * 100)}%"></div></div></div>`));
  } else {
    $('#kInfo').append(el(`<p class="zustand">${st.karte === 'fehlt' ? 'Es steckt keine Speicherkarte im Rahmen.' : 'Die Speicherkarte ist nicht lesbar.'}</p>`));
  }
  $('#korb').onclick = () => { location.hash = '#papierkorb'; };
  $('#einlesen').onclick = async () => {
    try { await api('/api/einlesen', { methode: 'POST' }); meldung('Die Karte wird neu eingelesen.'); zustand.listeStand = -1; }
    catch (x) { meldung(x.message); }
  };
  if (st.karte === 'unlesbar') {
    const f = el(`<div class="fehlerbox"><b>Karte einrichten (formatieren)</b><p>Damit wird die Karte für den Rahmen passend gemacht.
      <b>Alles, was darauf ist, wird gelöscht.</b></p><button class="gefahr breit">Karte jetzt einrichten</button></div>`);
    $('button', f).onclick = formatieren;
    $('#format').append(f);
  }

  // Ton
  const ton = el(`<div class="karte"><h2 style="margin-top:0">🔊 Ton (Lautsprecher)</h2>
    <p class="leise">Nur nötig, wenn ein Lautsprecher-Verstärker (I2S, z. B. MAX98357A) angeschlossen wurde. Videos werden immer mit Ton gespeichert.</p>
    <label class="schalter"><span>Ton bei Videos abspielen</span><input type="checkbox" id="tonAn"></label>
    <div class="feld"><label for="laut">Lautstärke: <span id="lautW"></span> %</label><input type="range" id="laut" min="0" max="100" step="5"></div>
    <details><summary class="leise" style="cursor:pointer;padding:8px 0">Anschluss (für Bastler)</summary>
      <div class="zeiten">${['pinBclk:BCLK', 'pinLrc:LRC / WS', 'pinDout:DIN'].map(x => {
    const [id, t] = x.split(':');
    return `<div class="feld"><label for="${id}">${t}</label><select id="${id}"><option value="-1">–</option>${[15, 16, 43, 44].map(p => `<option value="${p}">GPIO ${p}</option>`).join('')}</select></div>`;
  }).join('')}</div>
      <p class="leise">Freie Pins am Board: 15, 16 (Steckleiste) sowie 43, 44 (UART-Buchse, TX/RX).</p></details>
    <button class="rand breit" id="testton">🔔 Testton abspielen</button></div>`);
  inhalt.append(ton);
  $('#tonAn').checked = e.ton; $('#tonAn').onchange = () => speichern({ ton: $('#tonAn').checked });
  $('#laut').value = e.lautstaerke; $('#lautW').textContent = e.lautstaerke;
  $('#laut').oninput = () => { $('#lautW').textContent = $('#laut').value; };
  $('#laut').onchange = () => speichern({ lautstaerke: +$('#laut').value });
  for (const id of ['pinBclk', 'pinLrc', 'pinDout']) { wahlSetzen($('#' + id), e[id]); $('#' + id).onchange = () => speichern({ [id]: +$('#' + id).value }); }
  $('#testton').onclick = async () => { try { await api('/api/tontest', { methode: 'POST' }); meldung('Testton läuft …'); } catch (x) { meldung(x.message); } };

  // Bitcoin-Lotto
  const l = st.lotto || {};
  const lotto = el(`<div class="karte"><h2 style="margin-top:0">🎰 Bitcoin-Lotto</h2>
    <p>Wenn der Bildschirm nachts aus ist, kann der Rahmen „Bitcoin-Lotto“ spielen: Er probiert Lose für einen
    Bitcoin-Block. Ein Treffer ist extrem unwahrscheinlich (viel seltener als ein Lotto-Sechser) – aber möglich.
    Ein Gewinn geht direkt an die Bitcoin-Adresse unten. Strom: weniger als 1 Watt.</p>
    ${l.gewonnen ? '<div class="hinweis" style="font-size:1.2rem"><b>🎉 GEWONNEN!</b> Der Rahmen hat einen Bitcoin-Block gefunden. Bitte die Wallet prüfen.</div>' : ''}
    <label class="schalter"><span>Bitcoin-Lotto in der Ruhezeit spielen</span><input type="checkbox" id="lottoAn"></label>
    <div class="feld"><label for="lottoAdr">Bitcoin-Adresse für einen Gewinn</label>
      <input type="text" id="lottoAdr" autocapitalize="off" autocorrect="off" spellcheck="false" placeholder="bc1q…">
      <p class="leise">Am besten in der Wallet-App „Empfangen“ wählen, die Adresse kopieren und hier einfügen.
      Die Adresse wird geprüft – ein Tippfehler wird erkannt.</p></div>
    <button class="rand breit" id="lottoAdrOk">Adresse speichern</button>
    <div id="lottoStand" style="margin-top:14px"></div>
    <details><summary class="leise" style="cursor:pointer;padding:8px 0">Pool (für Bastler)</summary>
      <div class="zeiten"><div class="feld"><label for="lottoPool">Solo-Pool</label><input type="text" id="lottoPool" autocapitalize="off"></div>
      <div class="feld"><label for="lottoPort">Port</label><input type="number" id="lottoPort" min="1" max="65535"></div></div>
      <p class="leise">Vorgabe: public-pool.io, Port 21496 (Solo-Pool ohne Gebühr – der ganze Block ginge an die Adresse).</p></details></div>`);
  inhalt.append(lotto);
  $('#lottoAn').checked = e.lottoAn;
  $('#lottoAdr').value = e.lottoAdresse || '';
  $('#lottoPool').value = e.lottoPool; $('#lottoPort').value = e.lottoPort;
  $('#lottoAn').onchange = async () => {
    const an = $('#lottoAn').checked;
    try { zustand.einst = await api('/api/einstellungen', { methode: 'POST', daten: { lottoAn: an } }); meldung(an ? '✓ Bitcoin-Lotto ist an (spielt, wenn der Bildschirm aus ist)' : '✓ Bitcoin-Lotto ist aus', 2500); }
    catch (x) { $('#lottoAn').checked = !an; meldung(x.message, 6000); }
  };
  $('#lottoAdrOk').onclick = async () => {
    const a = $('#lottoAdr').value.trim();
    try { zustand.einst = await api('/api/einstellungen', { methode: 'POST', daten: { lottoAdresse: a } }); meldung(a ? '✓ Adresse ist gültig und gespeichert' : '✓ Adresse entfernt, Lotto aus', 3000); if (!a) $('#lottoAn').checked = false; }
    catch (x) { meldung(x.message, 7000); }
  };
  $('#lottoPool').onchange = () => speichern({ lottoPool: $('#lottoPool').value.trim() });
  $('#lottoPort').onchange = () => speichern({ lottoPort: +$('#lottoPort').value });
  const lottoStand = () => {
    const x = (zustand.status && zustand.status.lotto) || {};
    const z = [];
    z.push(`<b>Zustand:</b> ${esc(x.zustand || '')}${x.laeuft && x.khs ? ` (${Math.round(x.khs)} 000 Lose pro Sekunde)` : ''}`);
    z.push(`<b>Lose bisher:</b> ${esc(x.loseText || '0')}`);
    if (x.beste) z.push(`<b>Bestes Los:</b> ${x.beste < 1 ? x.beste.toPrecision(2).replace('.', ',') : Math.round(x.beste).toLocaleString('de-DE')}
      – für einen Gewinn nötig: ${x.netz ? Math.round(x.netz).toLocaleString('de-DE') : '…'}`);
    if (x.angenommen || x.abgelehnt) z.push(`<span class="leise">Anteile beim Pool: ${x.angenommen} angenommen${x.abgelehnt ? `, ${x.abgelehnt} abgelehnt` : ''}</span>`);
    if (x.hardware === false) z.push('<span class="leise">Hinweis: SHA-Hardware-Test fehlgeschlagen, rechnet langsam in Software.</span>');
    $('#lottoStand').innerHTML = z.map(t => `<div>${t}</div>`).join('');
  };
  lottoStand();
  clearInterval(window.lottoUhr);
  window.lottoUhr = setInterval(() => { if (zustand.seite !== 'einstellungen' || !$('#lottoStand')) return clearInterval(window.lottoUhr); statusLaden().then(lottoStand).catch(() => { }); }, 10000);

  // Gerät
  const ger = el(`<div class="karte"><h2 style="margin-top:0">🛠️ Gerät</h2>
    <p>Version ${esc(st.version)} · läuft seit ${laufzeitText(st.laufzeit)}</p>
    <div class="knopfreihe">
      <button class="rand" id="neustart">🔁 Rahmen neu starten</button>
      <button class="rand" id="update">⬆️ Neue Firmware einspielen</button>
      <button class="rand" id="prot">📋 Protokoll anzeigen</button>
    </div><input type="file" id="fwDatei" accept=".bin" hidden></div>`);
  inhalt.append(ger);
  $('#neustart').onclick = async () => {
    if (!(await frage('Rahmen neu starten?', 'Der Rahmen ist danach etwa 20 Sekunden nicht erreichbar.', 'Ja, neu starten'))) return;
    try { await api('/api/neustart', { methode: 'POST' }); } catch (_) { }
    meldung('Der Rahmen startet neu …', 8000);
    setTimeout(() => location.reload(), 20000);
  };
  $('#update').onclick = () => $('#fwDatei').click();
  $('#fwDatei').onchange = ev => { const f = ev.target.files[0]; ev.target.value = ''; if (f) firmwareEinspielen(f); };
  $('#prot').onclick = async () => {
    const r = await api('/api/protokoll', { roh: true });
    const t = await r.text();
    const d = dialog(`<h2>Protokoll</h2><pre class="protokoll">${esc(t)}</pre><button class="rand breit">Schließen</button>`);
    $('button', d).onclick = dialogZu;
    const pre = $('pre', d); pre.scrollTop = pre.scrollHeight;
  };
}
function wahlSetzen(sel, wert) {
  if (![...sel.options].some(o => +o.value === +wert)) sel.append(el(`<option value="${wert}">${wert}</option>`));
  sel.value = String(wert);
}
function laufzeitText(s) {
  if (s < 3600) return Math.round(s / 60) + ' Minuten';
  if (s < 86400 * 2) return Math.round(s / 3600) + ' Stunden';
  return Math.round(s / 86400) + ' Tagen';
}
let speichernKette = Promise.resolve();
function speichern(teil) {
  speichernKette = speichernKette.then(async () => {
    try { zustand.einst = await api('/api/einstellungen', { methode: 'POST', daten: teil }); meldung('✓ Gespeichert', 1800); if (teil.name) statusLaden(); }
    catch (e) { meldung(e.message); }
  });
  return speichernKette;
}

function kennwortDialog(hatKennwort) {
  const direkt = location.hostname === '192.168.4.1';   // über das Einrichtungs-WLAN: altes Kennwort nicht nötig
  if (direkt) hatKennwort = hatKennwort && 'ohneAlt';
  const d = dialog(`<h2>Kennwort</h2>
    ${hatKennwort && hatKennwort !== 'ohneAlt' ? '<div class="feld"><label for="alt">Bisheriges Kennwort</label><input type="password" id="alt" autocomplete="current-password"></div>' : ''}
    <div class="feld"><label for="neu">Neues Kennwort (mindestens 4 Zeichen)</label><input type="text" id="neu" autocomplete="new-password"></div>
    <p class="leise">Tipp: Kennwort aufschreiben und zur Anleitung legen.</p>
    <div class="knopfreihe"><button class="rand" id="ab">Abbrechen</button><button class="haupt" id="ok">Kennwort speichern</button></div>
    ${hatKennwort ? '<button class="gefahr breit" id="weg">Kennwort entfernen</button>' : ''}`);
  $('#ab', d).onclick = dialogZu;
  const senden = async neu => {
    try {
      await api('/api/einstellungen', { methode: 'POST', daten: { kennwortNeu: neu, kennwortAlt: $('#alt', d) ? $('#alt', d).value : '' } });
      dialogZu(); meldung(neu ? 'Das Kennwort ist gespeichert.' : 'Das Kennwort ist entfernt.'); einstellungenSeite();
    } catch (e) { meldung(e.message); }
  };
  $('#ok', d).onclick = () => { const n = $('#neu', d).value; if (n.length < 4) return meldung('Bitte mindestens 4 Zeichen.'); senden(n); };
  if (hatKennwort) $('#weg', d).onclick = () => senden('');
}

async function formatieren() {
  const d = dialog(`<h2>Speicherkarte einrichten</h2>
    <p><b>Alles auf der Karte wird gelöscht.</b> Zum Bestätigen bitte <b>LÖSCHEN</b> eintippen:</p>
    <div class="feld"><input type="text" id="best" autocapitalize="characters"></div>
    <div class="knopfreihe"><button class="rand" id="ab">Abbrechen</button><button class="gefahr" id="ok">Karte einrichten</button></div>`);
  $('#ab', d).onclick = dialogZu;
  $('#ok', d).onclick = async () => {
    $('#ok', d).disabled = true; $('#ok', d).textContent = 'Bitte warten (bis zu 1 Minute) …';
    try {
      await api('/api/formatieren', { methode: 'POST', daten: { bestaetigung: $('#best', d).value.trim().toUpperCase() } });
      dialogZu(); meldung('Die Karte ist eingerichtet.'); einstellungenSeite();
    } catch (e) { meldung(e.message); $('#ok', d).disabled = false; $('#ok', d).textContent = 'Karte einrichten'; }
  };
}

function firmwareEinspielen(datei) {
  const d = dialog(`<h2>Neue Firmware</h2><p>Datei: <b>${esc(datei.name)}</b> (${groesseText(datei.size)})</p>
    <p>Der Bildschirm ist während des Einspielens dunkel. Danach startet der Rahmen neu. <b>Nicht ausstecken!</b></p>
    <div class="balken"><div id="fb"></div></div><p class="zustand" id="fz"></p>
    <div class="knopfreihe"><button class="rand" id="ab">Abbrechen</button><button class="haupt" id="ok">Jetzt einspielen</button></div>`, true);
  $('#ab', d).onclick = dialogZu;
  $('#ok', d).onclick = () => {
    $('#ok', d).disabled = true; $('#ab', d).disabled = true;
    const x = new XMLHttpRequest();
    x.open('POST', '/api/update');
    x.setRequestHeader('X-Rahmen', '1');
    x.upload.onprogress = ev => { if (ev.lengthComputable) { $('#fb', d).style.width = (ev.loaded / ev.total * 100) + '%'; $('#fz', d).textContent = `Wird übertragen: ${Math.round(ev.loaded / ev.total * 100)} %`; } };
    x.onload = () => {
      if (x.status === 200) {
        $('#fz', d).textContent = 'Geschafft! Der Rahmen startet neu …';
        setTimeout(() => location.reload(), 25000);
      } else {
        let t = 'Fehler'; try { t = JSON.parse(x.responseText).fehler; } catch (_) { }
        $('#fz', d).textContent = t; $('#ab', d).disabled = false; $('#ab', d).textContent = 'Schließen';
      }
    };
    x.onerror = () => { $('#fz', d).textContent = 'Verbindung unterbrochen. Bitte Rahmen kurz aus- und einstecken und noch einmal versuchen.'; $('#ab', d).disabled = false; };
    x.send(datei);
  };
}

// ---------- WLAN-Assistent (auch für die Ersteinrichtung) ----------
async function wlanAssistent(ersteinrichtung) {
  const d = dialog(`<h2>${ersteinrichtung ? 'Willkommen! WLAN einrichten' : 'WLAN einstellen'}</h2>
    <p>${ersteinrichtung ? 'Damit Sie den Bilderrahmen zu Hause mit Fotos füllen können, kommt er jetzt in Ihr WLAN.' : ''}
    Bitte Ihr WLAN in der Liste antippen:</p>
    <div id="netze"><p class="leise">Suche nach WLANs (dauert ein paar Sekunden) …</p></div>
    <button class="rand breit" id="nochmal">🔄 Noch einmal suchen</button>
    <div id="pwBereich" hidden>
      <div class="feld"><label for="ssid">WLAN-Name</label><input type="text" id="ssid" autocapitalize="off" autocorrect="off"></div>
      <div class="feld"><label for="pw">WLAN-Kennwort (steht meist hinten auf dem Router)</label>
        <input type="text" id="pw" autocapitalize="off" autocorrect="off" spellcheck="false"></div>
      <button class="haupt breit" id="verbinden">Verbinden</button>
    </div>
    <p class="zustand" id="wz"></p>
    ${ersteinrichtung ? '' : '<button class="rand breit" id="zu" style="margin-top:10px">Abbrechen</button>'}`, ersteinrichtung);
  if (!ersteinrichtung) $('#zu', d).onclick = dialogZu;
  const zeigeFeld = (ssid, offen) => {
    $('#pwBereich', d).hidden = false;
    $('#ssid', d).value = ssid; $('#pw', d).value = '';
    $('#pw', d).placeholder = offen ? 'Offenes WLAN – kein Kennwort' : '';
    $$('.netz', d).forEach(b => b.classList.toggle('gewaehlt', b.dataset.ssid === ssid));
    if (!offen) $('#pw', d).focus();
  };
  const suchen = async () => {
    $('#netze', d).innerHTML = '<p class="leise">Suche nach WLANs …</p>';
    try {
      const netze = await api('/api/wlan-suche');
      const box = $('#netze', d);
      box.innerHTML = '';
      if (!netze.length) box.append(el('<p>Kein WLAN gefunden. Steht der Rahmen zu weit vom Router weg?</p>'));
      for (const n of netze.slice(0, 12)) {
        const balken = n.rssi > -60 ? '▂▄▆█' : n.rssi > -70 ? '▂▄▆' : n.rssi > -80 ? '▂▄' : '▂';
        const b = el(`<button class="netz" data-ssid="${esc(n.ssid)}"><span>${n.offen ? '' : '🔒 '}${esc(n.ssid)}</span><span>${balken}</span></button>`);
        b.onclick = () => zeigeFeld(n.ssid, n.offen);
        box.append(b);
      }
      const anders = el('<button class="netz"><span>✏️ Name selbst eintippen</span><span></span></button>');
      anders.onclick = () => zeigeFeld('', false);
      box.append(anders);
    } catch (e) { $('#netze', d).innerHTML = `<p>${esc(e.message)}</p>`; }
  };
  $('#nochmal', d).onclick = suchen;
  $('#verbinden', d).onclick = async () => {
    const ssid = $('#ssid', d).value.trim(), pw = $('#pw', d).value;
    if (!ssid) return meldung('Bitte einen WLAN-Namen wählen.');
    if (pw && pw.length < 8) return meldung('WLAN-Kennwörter haben mindestens 8 Zeichen.');
    $('#verbinden', d).disabled = true;
    $('#wz', d).textContent = 'Der Rahmen verbindet sich … (bis zu 30 Sekunden)';
    try { await api('/api/wlan', { methode: 'POST', daten: { ssid, pw } }); }
    catch (e) { $('#wz', d).textContent = e.message; $('#verbinden', d).disabled = false; return; }
    if (!ersteinrichtung) {
      $('#wz', d).innerHTML = 'Der Rahmen wechselt jetzt das WLAN. Diese Seite ist danach in dem neuen WLAN erreichbar.';
      return;
    }
    // Über das Einrichtungs-WLAN den Erfolg abwarten (es bleibt nach der Verbindung noch 3 Minuten an)
    for (let i = 0; i < 20; i++) {
      await warten(2500);
      try {
        const st = await statusLaden();
        if (st.ip && /Verbunden/.test(st.wlan)) {
          $('#wz', d).innerHTML = '';
          $('#pwBereich', d).hidden = true; $('#netze', d).hidden = true; $('#nochmal', d).hidden = true;
          d.append(el(`<div><div class="karte" style="background:#e8f4ea"><h2 style="margin-top:0">✅ Geschafft!</h2>
            <p>Der Rahmen ist jetzt in „${esc(ssid)}“.</p>
            <p>So geht es weiter:</p><ol>
            <li>Das Handy wieder mit dem eigenen WLAN „${esc(ssid)}“ verbinden (passiert meist von selbst).</li>
            <li>Diese Adresse öffnen: <b style="font-size:1.2rem">${esc(st.adresse)}</b><br>oder <b>http://${esc(st.hostname)}.local</b></li>
            <li>Die Seite als Lesezeichen speichern oder „Zum Home-Bildschirm“ hinzufügen.</li></ol>
            <p class="leise">Die Adresse steht auch am Rahmen: aufs Bild tippen → „Anleitung“.</p></div></div>`));
          return;
        }
      } catch (_) { /* Handy wechselt evtl. schon das WLAN */ }
    }
    $('#wz', d).textContent = 'Das hat nicht geklappt. Stimmt das Kennwort? Bitte noch einmal versuchen.';
    $('#verbinden', d).disabled = false;
  };
  suchen();
}

// ---------- Anleitung ----------
async function anleitungSeite() {
  const st = zustand.status || {};
  const adr = st.adresse && !/192\.168\.4\.1/.test(st.adresse) ? st.adresse : '';
  const name = st.hostname ? `http://${st.hostname}.local` : '';
  inhalt.innerHTML = '';
  inhalt.append(el(`<div class="anleitung">
  <h1>❓ Anleitung</h1>
  <div class="knopfreihe nicht-drucken"><button class="rand" onclick="window.print()">🖨️ Anleitung drucken</button></div>

  <h2>Der Bilderrahmen in Kürze</h2>
  <div class="schritt"><ul>
    <li>Der Rahmen zeigt <b>von allein</b> nacheinander alle Fotos.</li>
    <li>Er geht <b>morgens von selbst an</b> und <b>abends von selbst aus</b> (die Zeiten stehen unter „Einstellungen“).</li>
    <li>Man muss <b>nichts drücken</b>. Einfach eingesteckt lassen.</li>
  </ul></div>

  <h2>Am Rahmen selbst</h2>
  <div class="schritt"><ol>
    <li><b>Einmal aufs Bild tippen:</b> Das Menü erscheint mit großer Uhr und Knöpfen.</li>
    <li><span class="taste">◀ Zurück</span> und <span class="taste">Weiter ▶</span> blättern durch die Fotos.
      Man kann auch mit dem Finger über das Bild <b>wischen</b>.</li>
    <li><span class="taste">Anhalten</span> lässt das aktuelle Foto stehen. <span class="taste">Fortsetzen</span> lässt es weiterlaufen.</li>
    <li><span class="taste">Videos</span> zeigt alle Videos. Ein Video antippen – es startet.
      Während das Video läuft: antippen für <span class="taste">Von vorn</span>, <span class="taste">Weiter</span> oder <span class="taste">Beenden</span>.</li>
    <li><span class="taste">Ausschalten</span> macht den Bildschirm dunkel. Antippen macht ihn wieder hell.</li>
    <li><span class="taste">Schließen</span> blendet das Menü aus. Nach 2 Minuten geht es auch von allein weg.</li>
  </ol>
  <div class="tipp">💡 Ist der Bildschirm abends dunkel? Einfach antippen – er geht für 10 Minuten an.</div></div>

  <h2>Fotos vom Handy auf den Rahmen bringen</h2>
  <div class="schritt"><ol>
    <li>Das Handy muss <b>zu Hause im WLAN</b> sein (wie sonst auch).</li>
    <li>Im Internet-Programm (Safari, Chrome …) diese Adresse öffnen:<br>
      <b style="font-size:1.25rem">${esc(adr || 'die Adresse vom Rahmen')}</b>${name ? `<br>oder <b>${esc(name)}</b>` : ''}<br>
      <span class="leise">Die Adresse steht auch am Rahmen: antippen → <span class="taste">Anleitung</span> → dort ist auch ein Code zum Scannen mit der Handy-Kamera.</span></li>
    <li>Auf den großen blauen Knopf <span class="taste">＋ Fotos und Videos hinzufügen</span> tippen.</li>
    <li>Fotos auswählen (mehrere antippen geht) und <b>„Hinzufügen“</b> oder <b>„Fertig“</b> tippen.</li>
    <li>Warten, bis <b>„Fertig!“</b> erscheint. Die Seite so lange offen lassen.</li>
  </ol>
  <div class="tipp">💡 Die neuen Fotos zeigt der Rahmen <b>gleich als Nächstes</b>.</div>
  <div class="tipp">💡 Damit man die Adresse nicht jedes Mal eintippen muss: Auf dem iPhone unten auf das Teilen-Symbol (□↑) →
    „Zum Home-Bildschirm“. Bei Android oben rechts auf ⋮ → „Zum Startbildschirm hinzufügen“. Dann ist der Rahmen eine App auf dem Handy.</div></div>

  <h2>Videos</h2>
  <div class="schritt"><ul>
    <li>Videos fügt man genauso hinzu wie Fotos.</li>
    <li>Das Handy wandelt jedes Video dabei für den Rahmen um. Das dauert <b>etwa so lange wie das Video</b>. Die Seite währenddessen offen lassen.</li>
    <li>Unter <span class="taste">🎬 Videos</span> kann man einem Video einen Namen geben (<span class="taste">✏️ Name</span>), z. B. „Weihnachten 2024“.</li>
  </ul></div>

  <h2>Fotos löschen</h2>
  <div class="schritt"><ol>
    <li>Unter <span class="taste">🖼️ Fotos</span> auf <span class="taste">☑️ Auswählen</span> tippen.</li>
    <li>Die Fotos antippen, die weg sollen (sie bekommen einen blauen Haken).</li>
    <li>Auf <span class="taste">🗑️ löschen</span> tippen und mit „Ja“ bestätigen.</li>
  </ol>
  <div class="tipp">💡 Aus Versehen gelöscht? Kein Problem: Unter <span class="taste">⚙️ Einstellungen</span> → <span class="taste">Papierkorb öffnen</span> → <span class="taste">Zurückholen</span>. Das geht 30 Tage lang.</div></div>

  <h2>Wenn etwas nicht klappt</h2>
  <div class="schritt">
    <h3>Der Bildschirm ist dunkel</h3>
    <p>Abends und nachts ist das normal. Einmal antippen – er geht für 10 Minuten an. Bleibt er auch dann dunkel: den Stecker
      ziehen, 10 Sekunden warten, wieder einstecken.</p>
    <h3>Die Seite lässt sich nicht öffnen</h3>
    <p>Ist das Handy im WLAN zu Hause (nicht unterwegs im Mobilfunk)? Dann den Rahmen kurz aus- und wieder einstecken und
      eine Minute warten. Der Rahmen verbindet sich von selbst wieder mit dem WLAN, auch wenn das Internet einmal weg war.</p>
    <h3>Neuer Router oder neues WLAN-Kennwort</h3>
    <p>Am Rahmen antippen → <span class="taste">Anleitung</span> → bis zur letzten Seite blättern →
      <span class="taste">WLAN einrichten</span>. Dann erscheinen zwei Codes auf dem Rahmen: den ersten mit der Handy-Kamera scannen
      (verbindet das Handy mit dem Rahmen), dann den zweiten. Dort das neue WLAN antippen und das Kennwort eingeben.</p>
    <h3>Die Uhrzeit stimmt nicht</h3>
    <p>Der Rahmen holt sich die Uhrzeit selbst aus dem Internet, auch die Sommerzeit. Ohne Internet übernimmt er sie, sobald
      man diese Seite auf dem Handy öffnet.</p>
    <h3>Speicherkarte tauschen</h3>
    <p>Erst den Stecker ziehen, dann die Karte tauschen, dann wieder einstecken. Der Rahmen liest die neue Karte von selbst ein.</p>
    <h3>Kennwort vergessen</h3>
    <p>Am Rahmen antippen → <span class="taste">Anleitung</span> → letzte Seite → <span class="taste">WLAN einrichten</span>.
      Den ersten Code mit der Handy-Kamera scannen, dann den zweiten. Über diese Verbindung geht es ohne Kennwort:
      unter <span class="taste">⚙️ Einstellungen</span> → <span class="taste">Kennwort ändern oder entfernen</span>.
      Danach am Rahmen auf <span class="taste">Fertig</span> tippen. Fotos und WLAN bleiben dabei, wie sie sind.</p>
  </div>

  <h2>Bitcoin-Lotto (falls eingeschaltet)</h2>
  <div class="schritt"><ul>
    <li>Nachts, wenn der Bildschirm aus ist, spielt der Rahmen ganz von allein „Bitcoin-Lotto“.</li>
    <li>Im Menü am Rahmen steht unten, wie viele Lose schon gespielt wurden.</li>
    <li>Ein Gewinn ist <b>sehr</b> unwahrscheinlich. Falls doch: Im Menü steht dann groß <b>„GEWONNEN!“</b> – bitte gleich in der Familie Bescheid geben.</li>
    <li>Die Fotos merken davon nichts: Sobald jemand den Bildschirm antippt, hört das Lotto sofort auf.</li>
  </ul></div>

  <h2>Gut zu wissen</h2>
  <div class="schritt"><ul>
    <li>Die Fotos bleiben <b>nur auf dem Rahmen</b> (auf der Speicherkarte). Nichts geht ins Internet.</li>
    <li>Auf dem Handy bleiben die Fotos natürlich auch.</li>
    <li>iPhone-Fotos (HEIC) und alle Handy-Videos werden beim Hinzufügen automatisch passend gemacht.</li>
    <li>Mehrfach hinzugefügte Fotos erkennt der Rahmen und speichert sie nur einmal.</li>
  </ul></div>
  </div>`));
}

// ================= Ersteinrichtung =================
function einrichtungSeite() {
  $('#leiste').hidden = true;
  inhalt.innerHTML = '';
  inhalt.append(el(`<div class="karte mittig"><h1>Bilderrahmen einrichten</h1><p>Einen Moment …</p></div>`));
  wlanAssistent(true);
}

// ================= Start =================
async function start() {
  try {
    zeitSenden();
    const st = await statusLaden();
    if (st.kennwort && !st.angemeldet) return anmeldungZeigen();
    $('#leiste').hidden = false;
    // Über das Einrichtungs-WLAN geöffnet und noch kein WLAN verbunden: gleich den Assistenten
    if (st.einrichtung && !st.ip && location.hostname === '192.168.4.1') return einrichtungSeite();
    navigieren(location.hash.slice(1));
  } catch (e) {
    if (e instanceof Abgelehnt) return;
    fehlerZeigen(e);
  }
}
$$('.reiter').forEach(b => { b.onclick = () => { if (location.hash === '#' + b.dataset.seite) navigieren(b.dataset.seite); else location.hash = '#' + b.dataset.seite; }; });
window.addEventListener('hashchange', () => { if (!$('#leiste').hidden) { dialogZu(); navigieren(location.hash.slice(1)); } });
// Kopfzeile aktuell halten (alle 30 s, nur wenn die Seite sichtbar ist)
setInterval(() => { if (!document.hidden && zustand.status && zustand.status.angemeldet !== false) statusLaden().catch(() => { }); }, 30000);
document.addEventListener('visibilitychange', () => { if (!document.hidden) zeitSenden(); });
start();
