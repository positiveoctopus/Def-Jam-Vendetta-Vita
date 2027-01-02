# Def Jam Vendetta (PS2, USA) per PS Vita: game pack PS2RC-Vita

Descrive a [PS2RC-Vita](https://github.com/SandstoneDev/PS2RC-Vita) il programma **SLUS-20639** e gli aggiunge grafica,
audio e filmati per PS Vita. **Non contiene il gioco**: servono i file del proprio disco americano. Il VPK che ne esce
contiene il programma del gioco tradotto: e' solo per chi possiede il disco, non va condiviso.

## Stato

| | PC | Vita3K | PS Vita vera |
|---|---|---|---|
| titolo, menu, incontro singolo intero | si' | si' | si', giocabile |
| Storia | primo incontro vinto e salvato, inizio del secondo | filmato e primo incontro | non verificata |
| musica, voci, effetti (senza riverbero) | si' | si' | non verificati uno per uno |
| filmati originali `.MPC` (MPEG-2, letti dal disco) | decodifica | si' | non verificati |
| salvataggi: creazione e ricarica | si' | si' | non verificati |

**Velocita' su PS Vita**: l'ultima misura, fatta prima della geometria nativa e del 16:9, dava 60 passi di gioco al secondo
e 38-40 immagini al secondo negli incontri, 22-36 in entrate e finisher. La versione attuale e' piu' leggera: giocabile, ma
non ancora rimisurata.
Mai provati: sospensione e ripresa della console, le altre modalita' di gioco.
Barre, menu e scritte in 16:9 sono allargati; i filmati restano in 4:3.

## Versioni

- **1.0.1**: corretto il blocco dell'immagine con l'audio che continua (segnalato durante la pausa nella sfida contro Drake).
  Le liste delle texture dei lottatori potevano essere lette mentre il gioco le riscriveva, e una volta riempiti i buffer
  della GPU l'immagine non tornava piu': ora le parti che cambiano sono sempre copiate, i dati senza senso scartati e i
  buffer svuotati. Incontri a 3 e 4: le texture dei lottatori (257 KB ciascuna) non sono piu' riscritte a ogni immagine.
- **1.0.0**: prima versione.

## Installazione su PS Vita

1. Costruire `djv.vpk` dal proprio disco (vedi sotto) e installarlo. Qui non c'e' un VPK pronto: conterrebbe il gioco.
2. Copiare **tutto il contenuto del disco** in `ux0:data/PDJV20639/disc/`, con le sue cartelle:

```
ux0:data/PDJV20639/disc/SLUS_206.39
ux0:data/PDJV20639/disc/DATA/DATA.BIN        237.606.912 byte
ux0:data/PDJV20639/disc/AUDIO/               659 MB, compreso VOLUMES.TXT (senza, il gioco e' muto)
ux0:data/PDJV20639/disc/CINEMA/              1015 MB, facoltativa (filmati della Storia)
ux0:data/PDJV20639/disc/TUTORIAL/            180 MB, facoltativa (filmati delle lezioni)
ux0:data/PDJV20639/disc/EABIG.MPC, INTRO.MPC facoltativi (filmati d'avvio)
```

Se manca un file necessario il gioco lo scrive sullo schermo. I filmati che mancano vengono saltati. START salta un
filmato. I salvataggi stanno in `ux0:data/PDJV20639/saves/`, il registro in `ux0:data/PDJV20639/session.log`.

`ux0:data/PDJV20639/ps2rc.cfg` (facoltativo, una riga per opzione):

```
widescreen = 2       # 2: 16:9 vero, si vede più arena ai lati (predefinito); 1: 4:3 stirato a 16:9; 0: 4:3 con bande nere
movies = 0           # salta tutti i filmati
```

Immagini proprie per la LiveArea: in `work/livearea/`, stessi nomi di `livearea/`; sostituiscono quelle del pack nel VPK.

SELECT+L e SELECT+R sono riservati al port: non arrivano al gioco.

## Costruzione (Linux)

Servono `git`, `python3` con `venv`, `gcc`; per la Vita anche [VitaSDK](https://vitasdk.org).

```bash
bash setup.sh
```
```bash
venv/bin/python tools/import_disc.py /percorso/DefJamVendetta.iso
```
```bash
bash tools/build_host.sh 60
```
```bash
VITASDK=~/vitasdk bash tools/build_ffmpeg.sh vita
```
```bash
VITASDK=~/vitasdk venv/bin/python tools/build_vita.py
```

`import_disc.py` rifiuta altre versioni ed estrae il disco in `work/`. `build_host.sh` traduce il gioco e lo avvia su PC
(finestra assente: il risultato e' un log; `DJV_SHOT`, `DJV_SHOTS` e `DJV_WAV` salvano immagini e audio).
`build_vita.py` scrive `work/djv/build_vita/djv.vpk`. `bash tests/synth_test.sh` prova la catena senza disco.

## Cosa c'e' in `src/`

- `hooks.def`: funzioni sostituite; `djv_cd.c`, `djv_pad.c`, `djv_mtap.c`: CD, controller, multitap;
- `ps2_gif.c`, `ps2_vu1.c`, `vita/gs_gxm.c`: grafica della PS2 su sceGxm; `host/gs_soft.c`: la stessa su PC;
- `gfx_ref.c`: riconosce modelli e texture che non cambiano da un'immagine all'altra e li fa leggere sul posto invece di
  copiarli (`DJV_REF=1` lo prova su PC e conta cio' che cambia senza essere visto).
  Matrici e comandi sono sempre copiati. `DJV_GUARD=10` protegge in scrittura per 10 immagini cio' che e' letto sul posto
  e segnala chi lo riscrive; `DJV_LATE=1 DJV_LAG=3` esegue le liste in ritardo, come fanno i tre core;
- `djv_snd.c`, `djv_mix.c`: il driver audio del gioco (48 voci ADPCM);
- `djv_movie.c`, `mpc.c`: lettore dei filmati;
- `djv_math.c`: funzioni del gioco riscritte a mano perche' pesanti (matrici, seno e coseno, quaternioni, ricampionatore
  e mix dell'audio); su PC l'opzione `--selftest` le confronta con gli originali;
- `vu_fast.h`: i due cicli di vertici piu' pesanti, a mano; gli altri programmi grafici li traduce `convert/vu1_to_c.py`
  (`DJV_VUCHK=1` li confronta con l'interprete);
- `geo.c`: la geometria di arena e lottatori senza passare dalla memoria di VU1: ogni blocco e' convertito una volta in una
  forma compatta (meta' della memoria da leggere), i pezzi fuori inquadratura si saltano, i vertici vanno dritti alla GPU.
  Prova su PC: `DJV_REF=1 DJV_GEOCHK=1` confronta ogni blocco col programma originale, `DJV_NOGEO=1` lo spegne;
- su Vita `ux0:data/PDJV20639/session.log` riporta ogni 5 secondi i tempi per fase; su PC `DJV_PIECE=n` manda le liste
  grafiche a pezzi di n byte, come farebbe una coda (le immagini devono restare uguali);
- tre core al lavoro: il gioco sul core 0, VIF1 e VU1 sul core 1, GIF, GS e GXM (piu' l'audio) sul core 2
  (`vita/djv_vita.c`; `DJV_PIPE=1` prova su PC il passaggio dei pacchetti). Il core 3 e' riservato al sistema;
- `djv_draw.c`: se la console resta indietro, al massimo due immagini di fila non vengono ne' preparate ne' disegnate, e
  il gioco mantiene i suoi 60 passi al secondo. Su PC: `DJV_SKIPDRAW=n`, `DJV_SKIPFROM=immagine`, `DJV_SKIPPART=bit`, e
  `DJV_DUMP=immagine,...` salva la memoria del gioco per confrontarla;
- `DJV_WIDE=1` su PC: la visuale 16:9;
- `poke = immagine:indirizzo=valore,...` in `ps2rc.cfg` (su PC `DJV_POKE`) cambia la memoria del gioco, solo per le prove;
- `patches/ps2rc-core.patch`: correzioni a PS2RC, applicate da `setup.sh`.

## Fonti degli indirizzi

Solo fatti (nomi e indirizzi), nessun codice copiato: [Def Jam Vendetta Remix](https://github.com/mechplaysgames/Def-Jam-Vendetta-Remix-Public) e
[def-jam-vendetta-recomp](https://github.com/jcsix694/def-jam-vendetta-recomp) (entrambi GPLv3), confrontati fra loro.

## Licenze

PS2RC License 1.2 (`LICENSE`, `NOTICE.md`): gratuito, senza dati di gioco. I filmati usano
[FFmpeg](https://ffmpeg.org) 7.1, LGPL 2.1 o successiva: `tools/build_ffmpeg.sh` scarica il sorgente, lo modifica in un
punto e lo compila, quindi il programma si puo' ricollegare con un'altra versione. La schermata dei file mancanti usa
`debugScreen` degli esempi di VitaSDK (MIT).

Based on PS2RC by SandstoneDev
https://github.com/SandstoneDev/PS2RC
Community: https://discord.gg/wV8x46ZTDu
