'use strict';
// Aufbereitung im Browser (Handy, Tablet, PC) – der Rahmen selbst kann nur JPEG und MJPEG:
//  - Fotos (JPEG, HEIC vom iPhone, PNG, WebP, GIF, AVIF …) -> 1024x600 JPEG + Vorschaubild 320x188
//  - Videos (MP4, MOV, 3GP, WebM … – alles, was der Browser abspielen kann) -> AVI mit MJPEG 800x448, 12 Bilder/s,
//    Ton als PCM 16 kHz mono (für einen später angeschlossenen Lautsprecher)
//  - Hochladen in Stücken mit Wiederholung und Fortsetzen nach Abbrüchen
const Aufbereiten = (() => {
  let FOTO = { b: 1024, h: 600, q: 0.88 };
  let MINI = { b: 320, h: 188, q: 0.8 };
  let VIDEO = { b: 800, h: 448, fps: 12, q: 0.72, ton: 16000, maxSek: 1200 };
  const STUECK = 1024 * 1024;

  function formateSetzen(st) {
    if (st.fotoFormat) FOTO = st.fotoFormat;
    if (st.miniFormat) MINI = st.miniFormat;
    if (st.videoFormat) VIDEO = st.videoFormat;
  }

  // ---------------- Hilfen ----------------
  const warten = ms => new Promise(r => setTimeout(r, ms));
  const zwei = n => String(n).padStart(2, '0');
  function stempel(d) {
    return `${d.getFullYear()}${zwei(d.getMonth() + 1)}${zwei(d.getDate())}_${zwei(d.getHours())}${zwei(d.getMinutes())}${zwei(d.getSeconds())}`;
  }
  function leinwand(w, h) { const c = document.createElement('canvas'); c.width = Math.max(1, Math.round(w)); c.height = Math.max(1, Math.round(h)); return c; }
  function alsJpeg(c, q) {
    return new Promise((ok, nein) => c.toBlob(b => (b ? ok(b) : nein(new Error('Das Bild konnte nicht umgewandelt werden (zu wenig Speicher?)'))), 'image/jpeg', q));
  }
  function fehlerMit(art, text) { const e = new Error(text); e[art] = true; return e; }

  const BILD_END = /\.(jpe?g|jfif|jpe|png|gif|webp|bmp|heic|heif|avif|tiff?)$/i;
  const VIDEO_END = /\.(mp4|m4v|mov|qt|3gp|3g2|webm|mkv|avi|mts|m2ts|mpe?g|wmv|ogv)$/i;
  function art(datei) {
    const t = (datei.type || '').toLowerCase();
    if (t.startsWith('video/') || VIDEO_END.test(datei.name)) return 'video';
    if (t.startsWith('image/') || BILD_END.test(datei.name)) return 'foto';
    return null;
  }

  // Fingerabdruck (Anfang + Ende + Größe): erkennt doppelt hochgeladene Dateien
  async function fingerabdruck(datei) {
    const n = 65536;
    const teile = [datei.slice(0, n)];
    if (datei.size > 2 * n) teile.push(datei.slice(datei.size - n));
    let h1 = (0x811c9dc5 ^ (datei.size >>> 0)) >>> 0, h2 = (0x01000193 ^ Math.floor(datei.size / 4294967296)) >>> 0;
    for (const t of teile) {
      const b = new Uint8Array(await t.arrayBuffer());
      for (let i = 0; i < b.length; i++) {
        h1 = Math.imul(h1 ^ b[i], 16777619);
        h2 = Math.imul(h2 ^ b[i], 2246822519);
      }
    }
    return ((h1 >>> 0).toString(16).padStart(8, '0') + (h2 >>> 0).toString(16).padStart(8, '0')).slice(0, 10);
  }

  // ---------------- Datum ----------------
  async function fotoDatum(datei) {
    try {
      if (window.exifr) {
        const e = await exifr.parse(datei, { ifd0: true, exif: true, gps: false, interop: false, ifd1: false, xmp: false, icc: false, iptc: false });
        const d = e && (e.DateTimeOriginal || e.CreateDate || e.DateTimeDigitized || e.ModifyDate);
        if (d instanceof Date && !isNaN(d) && d.getFullYear() > 1990) return d;
      }
    } catch (_) { /* keine EXIF-Daten */ }
    return new Date(datei.lastModified || Date.now());
  }

  async function videoDatum(datei) {
    // MP4/MOV: Box "moov" -> "mvhd" -> Erstellzeit (Sekunden seit 1904, UTC)
    try {
      let pos = 0;
      for (let i = 0; i < 300 && pos + 8 <= datei.size; i++) {
        const k = new DataView(await datei.slice(pos, pos + 16).arrayBuffer());
        if (k.byteLength < 8) break;
        let gr = k.getUint32(0), kopfL = 8;
        const typ = String.fromCharCode(k.getUint8(4), k.getUint8(5), k.getUint8(6), k.getUint8(7));
        if (gr === 1 && k.byteLength >= 16) { gr = k.getUint32(8) * 4294967296 + k.getUint32(12); kopfL = 16; }
        else if (gr === 0) gr = datei.size - pos;
        if (gr < 8) break;
        if (typ === 'moov') {
          const n = Math.min(gr, 16 * 1024 * 1024);
          const m = new DataView(await datei.slice(pos, pos + n).arrayBuffer());
          for (let j = kopfL; j + 20 < m.byteLength;) {
            const g = m.getUint32(j);
            const t = String.fromCharCode(m.getUint8(j + 4), m.getUint8(j + 5), m.getUint8(j + 6), m.getUint8(j + 7));
            if (t === 'mvhd') {
              const v = m.getUint8(j + 8);
              const s = v === 1 ? m.getUint32(j + 12) * 4294967296 + m.getUint32(j + 16) : m.getUint32(j + 12);
              const unix = s - 2082844800;
              return unix > 631152000 && unix < Date.now() / 1000 + 86400 ? new Date(unix * 1000) : null;
            }
            if (g < 8) break;
            j += g;
          }
          return null;
        }
        pos += gr;
      }
    } catch (_) { /* kein MP4/MOV */ }
    return null;
  }

  // Titel aus dem Dateinamen (nur wenn er etwas sagt – nicht "IMG_1234")
  function titelVorschlag(name) {
    let t = name.replace(/\.[^.]+$/, '').replace(/[_]+/g, ' ').trim();
    if (/^(img|vid|mov|mvi|pxl|dsc|dji|gopr|video|trim|screen ?recording|bildschirmaufnahme|signal|whatsapp)\b/i.test(t)) return '';
    if (/^[\d\s\-.:]+$/.test(t) || /^[0-9a-f-]{16,}$/i.test(t)) return '';
    t = t.replace(/[<>:"/\\|?*\u0000-\u001f]/g, '').replace(/\s+/g, ' ').trim();
    return t.slice(0, 40).trim();
  }
  function titelBereinigen(t) {
    return (t || '').replace(/[<>:"/\\|?*\u0000-\u001f]/g, '').replace(/\s+/g, ' ').replace(/^[.\s]+|[.\s]+$/g, '').slice(0, 40);
  }

  // ---------------- Bilder dekodieren ----------------
  function perImg(blob) {
    return new Promise((ok, nein) => {
      const url = URL.createObjectURL(blob);
      const i = new Image();
      i.onload = () => { ok(i); setTimeout(() => URL.revokeObjectURL(url), 2000); };
      i.onerror = () => { URL.revokeObjectURL(url); nein(new Error('Bild nicht lesbar')); };
      i.src = url;
    });
  }
  async function istHeic(datei) {
    if (/\.(heic|heif)$/i.test(datei.name || '') || /hei[cf]/i.test(datei.type || '')) return true;
    const b = new Uint8Array(await datei.slice(0, 32).arrayBuffer());
    const s = String.fromCharCode(...b);
    return s.slice(4, 8) === 'ftyp' && /heic|heix|hevc|heim|heis|hevx|mif1|msf1/.test(s.slice(8));
  }
  function skriptLaden(src) {
    return new Promise((ok, nein) => {
      const s = document.createElement('script');
      s.src = src; s.onload = ok; s.onerror = () => nein(new Error('Baustein konnte nicht geladen werden'));
      document.head.appendChild(s);
    });
  }
  let heifModul = null;
  async function heif() {
    if (!heifModul) {
      if (!window.libheif) await skriptLaden('/lib/libheif.js');
      const r = await fetch('/lib/libheif.wasm');
      if (!r.ok) throw new Error('Der HEIC-Baustein lädt nicht');
      const wasmBinary = await r.arrayBuffer();
      heifModul = await new Promise((ok, nein) => {
        const t = setTimeout(() => nein(new Error('Der HEIC-Baustein lädt nicht')), 60000);
        window.libheif({
          wasmBinary,
          locateFile: f => '/lib/' + f,
          onRuntimeInitialized() { clearTimeout(t); ok(this); },
          onAbort: () => { clearTimeout(t); nein(new Error('Der HEIC-Baustein lädt nicht')); },
        });
      });
    }
    return heifModul;
  }
  async function heicDekodieren(datei) {
    const lh = await heif();
    const daten = new Uint8Array(await datei.arrayBuffer());
    const dec = new lh.HeifDecoder();
    const bilder = dec.decode(daten);
    if (!bilder || !bilder.length) throw new Error('Die HEIC-Datei ist nicht lesbar');
    const b = bilder[0];
    const w = b.get_width(), h = b.get_height();
    const c = leinwand(w, h);
    const ctx = c.getContext('2d');
    const id = ctx.createImageData(w, h);
    await new Promise((ok, nein) => b.display(id, d => (d ? ok() : nein(new Error('Die HEIC-Datei ist nicht lesbar')))));
    ctx.putImageData(id, 0, 0);
    for (const x of bilder) if (x.free) x.free();
    return c;
  }
  async function bildDekodieren(datei) {
    try { return await createImageBitmap(datei, { imageOrientation: 'from-image' }); } catch (_) { }
    try { return await perImg(datei); } catch (_) { }
    if (await istHeic(datei)) {
      try { return await heicDekodieren(datei); }
      catch (e) { throw fehlerMit('format', e && e.message ? e.message : 'Die HEIC-Datei ist nicht lesbar'); }
    }
    throw fehlerMit('format', 'Dieses Bildformat kann nicht geöffnet werden');
  }
  const breiteVon = b => b.naturalWidth || b.videoWidth || b.width;
  const hoeheVon = b => b.naturalHeight || b.videoHeight || b.height;

  // Schrittweise halbieren: deutlich schönere Verkleinerung großer Fotos
  function verkleinert(quelle, sw, sh, zw, zh) {
    let q = quelle, w = sw, h = sh;
    while (w > zw * 2 && h > zh * 2) {
      const nw = Math.round(w / 2), nh = Math.round(h / 2);
      const c = leinwand(nw, nh);
      const x = c.getContext('2d');
      x.imageSmoothingQuality = 'high';
      x.drawImage(q, 0, 0, nw, nh);
      q = c; w = nw; h = nh;
    }
    return q;
  }

  // Bild in eine Fläche b x h setzen: passt das Seitenverhältnis fast, wird gefüllt (leicht beschnitten),
  // sonst ganz gezeigt – auf einem weichen, abgedunkelten Hintergrund aus demselben Bild.
  function einpassen(x, bild, B, H, weichHg) {
    const sw = breiteVon(bild), sh = hoeheVon(bild);
    const ziel = B / H, seiten = sw / sh;
    x.imageSmoothingQuality = 'high';
    if (Math.abs(seiten - ziel) / ziel < 0.14) {
      const s = Math.max(B / sw, H / sh), dw = sw * s, dh = sh * s;
      x.drawImage(verkleinert(bild, sw, sh, dw, dh), (B - dw) / 2, (H - dh) / 2, dw, dh);
      return;
    }
    if (weichHg) {
      const k = leinwand(24, 14), kx = k.getContext('2d');
      const s0 = Math.max(24 / sw, 14 / sh);
      kx.drawImage(verkleinert(bild, sw, sh, sw * s0, sh * s0), (24 - sw * s0) / 2, (14 - sh * s0) / 2, sw * s0, sh * s0);
      const m = leinwand(192, 112), mx = m.getContext('2d');
      mx.imageSmoothingQuality = 'high';
      mx.drawImage(k, 0, 0, 192, 112);
      x.drawImage(m, -B * 0.04, -H * 0.04, B * 1.08, H * 1.08);
      x.fillStyle = 'rgba(0,0,0,.45)';
      x.fillRect(0, 0, B, H);
    } else {
      x.fillStyle = '#000';
      x.fillRect(0, 0, B, H);
    }
    const s = Math.min(B / sw, H / sh), dw = sw * s, dh = sh * s;
    x.drawImage(verkleinert(bild, sw, sh, dw, dh), (B - dw) / 2, (H - dh) / 2, dw, dh);
  }

  async function fotoAufbereiten(datei) {
    const bild = await bildDekodieren(datei);
    if (!breiteVon(bild) || !hoeheVon(bild)) throw new Error('Das Bild ist leer');
    const c = leinwand(FOTO.b, FOTO.h);
    einpassen(c.getContext('2d'), bild, FOTO.b, FOTO.h, true);
    if (bild.close) bild.close();
    const jpg = await alsJpeg(c, FOTO.q);
    const m = leinwand(MINI.b, MINI.h);
    const mx = m.getContext('2d');
    mx.imageSmoothingQuality = 'high';
    mx.drawImage(c, 0, 0, MINI.b, MINI.h);
    const mini = await alsJpeg(m, MINI.q);
    return { jpg, mini };
  }

  // Vorschaubild für ein schon vorhandenes Foto (Selbstheilung, wenn es fehlt)
  async function miniAusBild(blob) {
    const bild = await bildDekodieren(blob);
    const m = leinwand(MINI.b, MINI.h);
    einpassen(m.getContext('2d'), bild, MINI.b, MINI.h, true);
    if (bild.close) bild.close();
    return alsJpeg(m, MINI.q);
  }

  // ---------------- Hochladen ----------------
  async function put(ziel, pos, blob, extra) {
    for (let v = 0; ; v++) {
      try {
        const r = await fetch(`/api/hochladen?ziel=${encodeURIComponent(ziel)}&pos=${pos}${extra || ''}`,
          { method: 'PUT', headers: { 'X-Rahmen': '1' }, body: blob });
        const j = await r.json().catch(() => ({}));
        if (r.ok) return j;
        if (r.status === 409 && j.vorhanden) throw fehlerMit('vorhanden', 'ist schon auf dem Rahmen');
        if (r.status === 409 && typeof j.groesse === 'number') {
          if (j.groesse === pos + blob.size) return { groesse: j.groesse };   // kam schon an (Antwort verloren)
          throw fehlerMit('endgueltig', 'Übertragung durcheinander – bitte noch einmal versuchen');
        }
        if (r.status === 401) throw fehlerMit('endgueltig', 'Bitte zuerst anmelden');
        if (r.status === 507) throw fehlerMit('endgueltig', 'Die Speicherkarte im Rahmen ist voll');
        if (r.status >= 400 && r.status < 500) throw fehlerMit('endgueltig', j.fehler || ('Fehler ' + r.status));
        throw new Error(j.fehler || ('Fehler ' + r.status));
      } catch (e) {
        if (e.endgueltig || e.vorhanden) throw e;
        if (v >= 7) throw fehlerMit('endgueltig', 'Die Verbindung zum Rahmen ist abgebrochen. Sind Handy und Rahmen im selben WLAN?');
        await warten(1000 * Math.min(16, 2 ** v));
      }
    }
  }

  // Ganze Datei (Foto, Vorschaubild)
  async function hochladen(ziel, blob, fortschritt) {
    let pos = 0;
    if (blob.size === 0) { await put(ziel, 0, blob, '&ende=1'); return; }
    while (pos < blob.size) {
      const stueck = blob.slice(pos, pos + STUECK);
      const letztes = pos + stueck.size >= blob.size;
      await put(ziel, pos, stueck, (pos === 0 ? `&gesamt=${blob.size}` : '') + (letztes ? '&ende=1' : ''));
      pos += stueck.size;
      if (fortschritt) fortschritt(pos / blob.size);
    }
  }

  // Fortlaufend entstehende Datei (Video): Stücke werden gesendet, während weiter umgewandelt wird
  class Strom {
    constructor(ziel, schaetzung) {
      this.ziel = ziel; this.pos = 0; this.teile = []; this.gepuffert = 0; this.unterwegs = 0;
      this.kette = Promise.resolve(); this.fehler = null; this.schaetzung = schaetzung || 0; this.gesendet = 0;
    }
    schreiben(blob) {
      if (this.fehler) throw this.fehler;
      this.teile.push(blob);
      this.gepuffert += blob.size;
      if (this.gepuffert >= STUECK) this._abschicken();
    }
    _abschicken() {
      if (!this.teile.length) return;
      const b = new Blob(this.teile);
      this.teile = []; this.gepuffert = 0; this.unterwegs += b.size;
      this.kette = this.kette.then(async () => {
        if (this.fehler) return;
        try {
          await put(this.ziel, this.pos, b, this.pos === 0 && this.schaetzung ? `&gesamt=${this.schaetzung}` : '');
          this.pos += b.size; this.gesendet += b.size;
        } catch (e) { this.fehler = e; }
        this.unterwegs -= b.size;
      });
    }
    ausstehend() { return this.unterwegs + this.gepuffert; }
    async fertig(kopf) {
      this._abschicken();
      await this.kette;
      if (this.fehler) throw this.fehler;
      if (kopf) await put(this.ziel, 0, kopf, '&kopf=1');
      await put(this.ziel, this.pos, new Blob([]), '&ende=1');
    }
  }

  // ---------------- AVI schreiben (MJPEG + PCM) ----------------
  const KOPF = 8192;
  class Avi {
    constructor(b, h, fps, tonRate) {
      this.b = b; this.h = h; this.fps = fps; this.ton = tonRate;
      this.index = []; this.moviPos = 4; this.bilder = 0; this.tonBytes = 0; this.maxBild = 0;
    }
    _chunk(id, daten, flags) {
      const gr = daten ? daten.size : 0;
      const k = new DataView(new ArrayBuffer(8));
      for (let i = 0; i < 4; i++) k.setUint8(i, id.charCodeAt(i));
      k.setUint32(4, gr, true);
      this.index.push([id, flags, this.moviPos, gr]);
      const pad = gr & 1;
      this.moviPos += 8 + gr + pad;
      const teile = [k.buffer];
      if (daten) teile.push(daten);
      if (pad) teile.push(new Uint8Array(1));
      return new Blob(teile);
    }
    bild(jpeg) {   // jpeg = Blob oder null (= vorheriges Bild wiederholen)
      this.bilder++;
      if (jpeg && jpeg.size > this.maxBild) this.maxBild = jpeg.size;
      return this._chunk('00dc', jpeg, 0x10);
    }
    tonStueck(pcm) {   // Int16Array
      this.tonBytes += pcm.byteLength;
      return this._chunk('01wb', new Blob([pcm.buffer.slice(pcm.byteOffset, pcm.byteOffset + pcm.byteLength)]), 0x10);
    }
    idx1() {
      const n = this.index.length;
      const d = new DataView(new ArrayBuffer(8 + n * 16));
      'idx1'.split('').forEach((c, i) => d.setUint8(i, c.charCodeAt(0)));
      d.setUint32(4, n * 16, true);
      this.index.forEach(([id, fl, off, gr], i) => {
        const o = 8 + i * 16;
        for (let k = 0; k < 4; k++) d.setUint8(o + k, id.charCodeAt(k));
        d.setUint32(o + 4, fl, true); d.setUint32(o + 8, off, true); d.setUint32(o + 12, gr, true);
      });
      this.idxGroesse = 8 + n * 16;
      return new Blob([d.buffer]);
    }
    kopf() {
      const d = new DataView(new ArrayBuffer(KOPF));
      let p = 0;
      const vier = s => { for (let i = 0; i < 4; i++) d.setUint8(p++, s.charCodeAt(i)); };
      const u32 = v => { d.setUint32(p, v >>> 0, true); p += 4; };
      const u16 = v => { d.setUint16(p, v, true); p += 2; };
      const moviDaten = this.moviPos - 4;
      const gesamt = KOPF + moviDaten + (this.idxGroesse || 0);
      const mitTon = !!this.ton;
      vier('RIFF'); u32(gesamt - 8); vier('AVI ');
      vier('LIST'); const hdrlGr = p; u32(0); vier('hdrl');
      vier('avih'); u32(56);
      u32(Math.round(1e6 / this.fps)); u32(this.maxBild * this.fps + (mitTon ? this.ton * 2 : 0)); u32(0); u32(0x10);
      u32(this.bilder); u32(0); u32(mitTon ? 2 : 1); u32(this.maxBild + 8); u32(this.b); u32(this.h); u32(0); u32(0); u32(0); u32(0);
      // Videostrom
      vier('LIST'); u32(4 + 64 + 48); vier('strl');
      vier('strh'); u32(56); vier('vids'); vier('MJPG'); u32(0); u16(0); u16(0); u32(0); u32(1); u32(this.fps); u32(0);
      u32(this.bilder); u32(this.maxBild + 8); u32(0xFFFFFFFF); u32(0); u16(0); u16(0); u16(this.b); u16(this.h);
      vier('strf'); u32(40); u32(40); u32(this.b); u32(this.h); u16(1); u16(24); vier('MJPG'); u32(this.b * this.h * 3); u32(0); u32(0); u32(0); u32(0);
      if (mitTon) {
        vier('LIST'); u32(4 + 64 + 26); vier('strl');
        vier('strh'); u32(56); vier('auds'); u32(0); u32(0); u16(0); u16(0); u32(0); u32(1); u32(this.ton); u32(0);
        u32(this.tonBytes / 2); u32(this.ton * 2); u32(0xFFFFFFFF); u32(2); u16(0); u16(0); u16(0); u16(0);
        vier('strf'); u32(18); u16(1); u16(1); u32(this.ton); u32(this.ton * 2); u16(2); u16(16); u16(0);
      }
      d.setUint32(hdrlGr, p - hdrlGr - 4, true);
      // Füllung bis kurz vor KOPF, dann LIST movi
      vier('JUNK'); u32(KOPF - 12 - p - 4); p = KOPF - 12;
      vier('LIST'); u32(4 + moviDaten); vier('movi');
      return new Blob([d.buffer]);
    }
  }

  // ---------------- Ton ----------------
  async function tonHolen(datei, dauer) {
    if (!VIDEO.ton || datei.size > 250 * 1024 * 1024) return null;
    const AC = window.AudioContext || window.webkitAudioContext;
    const OAC = window.OfflineAudioContext || window.webkitOfflineAudioContext;
    if (!AC || !OAC) return null;
    try {
      const ab = await datei.arrayBuffer();
      const ac = new AC();
      const puf = await new Promise((ok, nein) => {
        const p = ac.decodeAudioData(ab, ok, nein);
        if (p && p.then) p.then(ok, nein);
      });
      if (ac.close) ac.close();
      const rate = VIDEO.ton;
      const len = Math.ceil(Math.min(puf.duration, dauer) * rate);
      if (len <= 0) return null;
      const oac = new OAC(1, len, rate);
      const q = oac.createBufferSource();
      q.buffer = puf; q.connect(oac.destination); q.start(0);
      const r = await new Promise(ok => { oac.oncomplete = e => ok(e.renderedBuffer); oac.startRendering(); });
      const f = r.getChannelData(0);
      const out = new Int16Array(f.length);
      for (let i = 0; i < f.length; i++) { const v = Math.max(-1, Math.min(1, f[i])); out[i] = v < 0 ? v * 32768 : v * 32767; }
      return out;
    } catch (_) {
      return null;   // keine Tonspur oder Format nicht lesbar: dann ohne Ton
    }
  }

  // ---------------- Video umwandeln + gleichzeitig hochladen ----------------
  // optionen: { ziel, miniZiel, anzeige (sichtbares <video>), fortschritt(anteil, text), abgebrochen() }
  async function videoAufbereiten(datei, optionen) {
    const { ziel, miniZiel, fortschritt = () => { }, abgebrochen = () => false } = optionen;
    const v = optionen.anzeige || document.createElement('video');
    v.muted = true; v.defaultMuted = true; v.playsInline = true;
    v.setAttribute('playsinline', ''); v.setAttribute('muted', '');
    v.preload = 'auto';
    const url = URL.createObjectURL(datei);
    v.src = url;
    try {
      await new Promise((ok, nein) => {
        const t = setTimeout(() => nein(fehlerMit('format', 'Dieses Video kann der Browser nicht öffnen')), 30000);
        v.onloadedmetadata = () => { clearTimeout(t); ok(); };
        v.onerror = () => { clearTimeout(t); nein(fehlerMit('format', 'Dieses Videoformat kann der Browser nicht abspielen')); };
      });
      const vw = v.videoWidth, vh = v.videoHeight;
      if (!vw || !vh) throw fehlerMit('format', 'Das Video hat kein Bild');
      let dauer = isFinite(v.duration) && v.duration > 0 ? v.duration : VIDEO.maxSek;
      const gekuerzt = dauer > VIDEO.maxSek;
      dauer = Math.min(dauer, VIDEO.maxSek);
      const fps = VIDEO.fps, gesamt = Math.max(1, Math.ceil(dauer * fps));

      fortschritt(0, 'Ton wird gelesen …');
      const pcm = await tonHolen(datei, dauer);
      if (abgebrochen()) throw fehlerMit('abbruch', 'abgebrochen');
      const avi = new Avi(VIDEO.b, VIDEO.h, fps, pcm ? VIDEO.ton : 0);
      const schaetzung = Math.round(gesamt * 45000 + (pcm ? pcm.byteLength : 0));
      const strom = new Strom(ziel, schaetzung);
      strom.schreiben(avi.kopf());   // Platzhalter, wird am Ende ersetzt

      const c = leinwand(VIDEO.b, VIDEO.h);
      const x = c.getContext('2d');
      let miniBlob = null;
      const posterBild = Math.min(gesamt - 1, Math.round(Math.min(1.5, dauer / 3) * fps));
      const warteschlange = [];   // Promises (Blob oder null) in Reihenfolge
      let naechstes = 0, geschrieben = 0, tonSek = 0;

      function aufnehmen() {
        einpassen(x, v, VIDEO.b, VIDEO.h, false);
        return alsJpeg(c, VIDEO.q);
      }
      async function schreiber() {
        while (geschrieben < warteschlange.length) {
          const blob = await warteschlange[geschrieben];
          // Ton sekundenweise vor den Bildern der jeweiligen Sekunde
          if (pcm && geschrieben % fps === 0) {
            const a = tonSek * VIDEO.ton, e = Math.min(pcm.length, a + VIDEO.ton);
            if (a < e) strom.schreiben(avi.tonStueck(pcm.subarray(a, e)));
            tonSek++;
          }
          strom.schreiben(avi.bild(blob));
          warteschlange[geschrieben] = null;
          geschrieben++;
        }
      }

      let fertig = false, schreibKette = Promise.resolve();
      function bildDa(mediaTime) {
        if (fertig) return;
        const idx = Math.floor(mediaTime * fps + 0.5);
        if (idx < naechstes) return;
        // verpasste Bilder = Wiederholung des vorigen
        while (naechstes < idx && naechstes < gesamt) { warteschlange.push(Promise.resolve(null)); naechstes++; }
        if (naechstes >= gesamt) { fertig = true; return; }
        const p = aufnehmen();
        if (naechstes === posterBild) {
          const m = leinwand(MINI.b, MINI.h);
          einpassen(m.getContext('2d'), c, MINI.b, MINI.h, true);
          alsJpeg(m, MINI.q).then(b => { miniBlob = b; }).catch(() => { });
        }
        warteschlange.push(p);
        naechstes++;
        schreibKette = schreibKette.then(schreiber);
        fortschritt(Math.min(0.99, naechstes / gesamt), null);
      }

      // Abspielen und Bilder einsammeln
      await new Promise((ok, nein) => {
        let pausiertWegenStau = false, aus = false;
        const ende = () => { if (aus) return; aus = true; fertig = true; v.pause(); ok(); };
        v.onended = ende;
        v.onerror = () => { aus = true; nein(fehlerMit('format', 'Das Video ließ sich nicht vollständig lesen')); };
        const pruefen = () => {
          if (abgebrochen()) { aus = true; v.pause(); nein(fehlerMit('abbruch', 'abgebrochen')); return true; }
          if (strom.fehler) { aus = true; v.pause(); nein(strom.fehler); return true; }
          if (v.currentTime >= dauer - 0.001 || naechstes >= gesamt) { ende(); return true; }
          // Stau beim Hochladen: kurz anhalten
          if (strom.ausstehend() > 12 * 1024 * 1024 && !pausiertWegenStau) { pausiertWegenStau = true; v.pause(); }
          else if (pausiertWegenStau && strom.ausstehend() < 4 * 1024 * 1024) { pausiertWegenStau = false; v.play().catch(() => { }); }
          return false;
        };
        if ('requestVideoFrameCallback' in HTMLVideoElement.prototype) {
          const schleife = (jetzt, meta) => { if (aus) return; bildDa(meta.mediaTime); if (!pruefen()) v.requestVideoFrameCallback(schleife); };
          v.requestVideoFrameCallback(schleife);
        } else {
          let letzt = -1;
          const schleife = () => {
            if (aus) return;
            if (v.currentTime !== letzt) { letzt = v.currentTime; bildDa(letzt); }
            if (!pruefen()) requestAnimationFrame(schleife);
          };
          requestAnimationFrame(schleife);
        }
        // Seite im Hintergrund: Browser hält das Video an -> beim Zurückkommen weiter
        v.onpause = () => { if (!aus && !pausiertWegenStau && !document.hidden) v.play().catch(() => { }); };
        const sichtbar = () => { if (!document.hidden && !aus && !pausiertWegenStau) v.play().catch(() => { }); };
        document.addEventListener('visibilitychange', sichtbar);
        v.currentTime = 0;
        v.play().catch(e => { aus = true; nein(fehlerMit('format', 'Das Video lässt sich hier nicht abspielen')); });
        // Sicherheitsnetz: hängt die Wiedergabe (kein Fortschritt über 20 s), mit dem bisher Gesammelten fertig werden
        let letzteZeit = -1, stillSeit = Date.now();
        const wache = setInterval(() => {
          if (aus) { clearInterval(wache); document.removeEventListener('visibilitychange', sichtbar); return; }
          if (v.currentTime !== letzteZeit || pausiertWegenStau || document.hidden) { letzteZeit = v.currentTime; stillSeit = Date.now(); }
          else if (Date.now() - stillSeit > 20000) { clearInterval(wache); if (naechstes > 0) ende(); else { aus = true; nein(fehlerMit('format', 'Das Video bleibt hängen')); } }
        }, 1000);
      });
      await schreibKette;
      await schreiber();
      // restlicher Ton
      if (pcm) {
        while (tonSek * VIDEO.ton < pcm.length) {
          const a = tonSek * VIDEO.ton;
          strom.schreiben(avi.tonStueck(pcm.subarray(a, Math.min(pcm.length, a + VIDEO.ton))));
          tonSek++;
        }
      }
      if (avi.bilder === 0) throw fehlerMit('format', 'Aus dem Video kam kein Bild');
      fortschritt(0.995, 'Wird abgeschlossen …');
      strom.schreiben(avi.idx1());
      if (miniZiel && miniBlob) await hochladen(miniZiel, miniBlob);
      await strom.fertig(avi.kopf());
      return { bilder: avi.bilder, sekunden: avi.bilder / fps, gekuerzt, mitTon: !!pcm };
    } finally {
      v.removeAttribute('src');
      try { v.load(); } catch (_) { }
      URL.revokeObjectURL(url);
    }
  }

  return {
    formateSetzen, art, fingerabdruck, fotoDatum, videoDatum, stempel, titelVorschlag, titelBereinigen,
    fotoAufbereiten, miniAusBild, videoAufbereiten, hochladen, istHeic,
    get formate() { return { FOTO, MINI, VIDEO }; },
  };
})();
