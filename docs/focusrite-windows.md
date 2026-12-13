# Ottimizzare la latenza su Windows con la Focusrite

Guida scritta per chi ha riportato «lag oltre un secondo» con la 0.3.0 su una
macchina Windows con Scarlett. Serve a due cose: abbassare la latenza per
quanto è possibile oggi, e **capire** se quello che resta è nostro o del
sistema.

La cosa che va letta prima: **il periodo audio lo decide il driver, non la
CPU.** Una macchina più veloce non abbassa la latenza se il driver continua a
dare blocchi da 22 ms. Serve a permetterti buffer piccoli senza click, che è
un'altra cosa.

---

## 0. Prima di toccare niente: leggi la riga giusta

Nel log (`namzero-lite.log`, accanto a `namzero-lite.exe`) cerca:

```
audio: Speakers (2- Focusrite USB Audio) | 48000 Hz | periodo 1056 frame |
       buffer 3168 frame | 3 periodi
latenza totale: 45.33 ms (periodo 1056 frame, 22.00 ms, + 22.00 ms di priming,
                + 1.33 ms di catena; margine anello 66.00 ms)
```

Il numero che conta è **`periodo N frame`**. Da solo decide la latenza:

| periodo | durata | latenza attesa (tipica) |
|---|---|---|
| 1056 | 22,0 ms | **45 ms** |
| 970 (a 44,1 kHz) | 22,0 ms | 45 ms |
| 480 | 10,0 ms | 21 ms |
| 256 | 5,3 ms | 17 ms |
| 128 | 2,7 ms | 9 ms |
| 64 | 1,3 ms | 5 ms |

Questi numeri vengono da un modello del percorso (`poc/latency_model.cpp`, nel
repository) e il conto è `periodo + priming + catena`, con il priming pari a
`max(periodo, 2×periodo limitato a 10 ms)`.

Sul Mac di sviluppo lo stesso modello prevede 5,3 ms e il motore ne stampa
5,33: il conto torna. Su Windows con periodo 1056 deve dare ~45 ms.

**Se cambi qualcosa e quel numero non cambia, la modifica non ha avuto
effetto.** È il test più utile di tutta questa guida.

---

## 1. Verifica che l'uscita sia la Focusrite e non un mixer virtuale

Sul PC risultavano attivi, oltre alla Focusrite, `Sonic Studio Virtual Mixer`
(driver ASUS) e due microfoni USB. Un mixer virtuale nel percorso aggiunge
latenza sua, a volte centinaia di millisecondi.

1. Tasto destro sull'icona dell'altoparlante → **Impostazioni audio**.
2. **Uscita** = `Speakers (2- Focusrite USB Audio)`.
3. **Ingresso** = `Analogue 1 + 2 (2- Focusrite USB Audio)`.
4. Pannello di controllo → **Programmi** → disinstalla o disabilita
   *Sonic Studio* / *Sonic Radar* (sono suite ASUS; se il PC è ASUS ci sono).
5. Riavvia il motore e guarda di nuovo la riga `audio:`: deve dire
   `Speakers (2- Focusrite USB Audio)`.

**Atteso:** a volte questo da solo toglie il «oltre un secondo». Se il periodo
resta 1056 ma il ritardo percepito crolla, era un mixer virtuale.

---

## 2. Metti il formato a 48 kHz

Il motore lavora a 48 kHz fissi. Se Windows è a 44,1 kHz, il sistema
ricampiona e aggiunge ritardo (e nel log si è visto un avvio a 44100).

1. **Impostazioni audio** → Focusrite → **Proprietà** (o «Altre opzioni
   dispositivo»).
2. Scheda **Avanzate** → **Formato predefinito**: `24 bit, 48000 Hz`.
   (Anche 32 bit va bene; 24 è la scelta sicura.)
3. Nella stessa scheda togli la spunta a **«Consenti alle applicazioni di
   assumere il controllo esclusivo»** — vedi il punto 4, sul perché.
4. **Spazio riservato** / *Riserva esclusiva*: lascia i valori predefiniti.

**Atteso:** nel log non deve più comparire `44100 Hz`. La latenza in ms non
cambia molto, ma sparisce il ricampionamento e il periodo dovrebbe diventare
1056 anche qui (era 970 a 44,1 kHz, cioè gli stessi 22 ms).

---

## 3. Disattiva gli effetti audio di Windows

1. Stessa scheda **Avanzate** → togli **«Abilita effetti audio»**.
2. **Spazialità** (spatial sound) → **Disattivato**.
3. Se compare **«Miglioramenti audio»** in Impostazioni → Sistema → Audio →
   Tutti i dispositivi sonori → Focusrite: disattivali.

**Atteso:** nessun cambiamento nel numero del periodo. Serve a togliere
elaborazioni aggiuntive dal percorso, e a evitare che Windows ricampionи per
applicare un effetto.

---

## 4. Il punto onesto: il buffer di Focusrite Control non c'entra

Qui bisogna essere chiari, perché è il malinteso più probabile.

**Focusrite Control imposta il buffer del driver ASIO.** Il nostro motore non
usa ASIO: usa **WASAPI in modalità condivisa**, che passa dal mixer di Windows.
In condivisa, la dimensione del blocco la decide il *motore audio di Windows*
insieme al driver WDM, e un'applicazione non può imporla.

Quindi: puoi mettere Focusrite Control a 16 campioni, e il log dirà ancora
`periodo 1056`.

**Ma vale la pena provarlo**, perché costa un minuto e perché è l'unico modo
di sapere se quel driver WDM segue il buffer ASIO:

1. Apri **Focusrite Control** (o *Focusrite Control 2*).
2. Cerca **Buffer Size** / *Sample Rate* nelle impostazioni del dispositivo.
3. Metti il buffer più piccolo disponibile (tipicamente 16 o 32 campioni) e
   48 kHz.
4. Riavvia il motore e **guarda la riga `periodo`**.

**Atteso:** nella grande maggioranza dei casi non cambia niente. Se però
scendesse (per esempio a 480), la latenza scenderebbe a ~21 ms e sarebbe una
bella notizia. Il log te lo dice in un secondo.

---

## 5. Cosa NON aiuta, e va detto

- **Più CPU, più RAM, scheda video migliore**: non cambiano la latenza di un
  millisecondo. La latenza è geometria di buffer. La potenza serve solo a
  permettere buffer piccoli senza click.
- **`periodi` (Impostazioni → Interfaccia audio)**: cambia la *capacità*
  dell'anello, cioè il margine contro i click, non la latenza tipica. Portarlo
  da 3 a 2 fa scendere il numero «margine anello» e il caso peggiore, non il
  valore tipico. Metterlo a 8 (come in un avvio del log) peggiora solo il caso
  peggiore: non serve.
- **Chiudere il browser**: irrilevante per la latenza, utile solo contro i
  click se il sistema è pieno di DPC.
- **Disattivare il risparmio energetico di Windows**: utile contro i click
  (gli stalli), non contro la latenza.

---

## 6. Se il ritardo resta «oltre un secondo»

A quel punto non è spiegabile dal percorso audio: 45 ms sono 45 ms. Servono
misure, non impressioni.

1. **Registra il ritardo** con un loopback fisico: cavo dall'uscita
   dell'interfaccia all'ingresso, un colpo secco (una penna sul corpo della
   chitarra), e registra con Audacity. Il ritardo si vede sull'onda e si misura
   in campioni.
2. **Confronto con un DAW**: apri Reaper con lo **stesso** device e gli stessi
   buffer, guarda il round-trip che riporta in alto a destra.
   - Se Reaper in ASIO dice 5 ms e noi 45, il divario è il percorso Windows
     condiviso (e la strada è la modalità esclusiva, che non è ancora nel
     motore).
   - Se anche Reaper è lento, è la macchina o il driver.
3. **Il badge `⚠ +N`** in alto a destra nella UI: se cresce mentre suoni sono
   underrun veri (sistema che stalla), se resta a zero i click non sono
   underrun.
4. **Il log completo**, dalla riga `=== ... avvio ===` in poi, con la riga
   `latenza totale` e la riga `audio:`.

---

## 7. Riepilogo: cosa aspettarsi

| Situazione | Latenza tipica |
|---|---|
| Oggi, con periodo 1056 (22 ms) | **~45 ms** |
| Se il periodo scendesse a 480 (10 ms) | ~21 ms |
| Se il periodo scendesse a 256 (5,3 ms) | ~17 ms |
| Modalità esclusiva WASAPI (non ancora implementata) | ~4-9 ms |
| Backend ASIO (non implementato) | come il DAW, ~3-6 ms |

Con la 0.3.2 la latenza «oltre un secondo» non è riproducibile dal nostro
codice: i conti danno 45 ms. Se resta, è fuori dal motore — e i punti 6.1 e
6.2 lo dimostrano in pochi minuti.
