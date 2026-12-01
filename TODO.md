# TODO — ce qui reste, et ce qui ne se fera pas

Ce fichier n'est pas une file de sprint : c'est la **liste de passation**. Il dit
ce qui peut encore être terminé, ce qui serait beau mais demande du temps, ce qui
n'a de sens que si le développement continue, et ce qui a été délibérément
écarté. Le travail livré vit dans [`CHANGELOG.md`](CHANGELOG.md), les décisions
techniques dans le code et `git log`.

**Le logiciel 6502 a son propre backlog, [`dev/TODO6502.md`](dev/TODO6502.md),
et c'est la meilleure porte d'entrée** pour quelqu'un qui découvre le projet :
des programmes d'un après-midi, à résultat visible à l'écran, sur des
bibliothèques déjà écrites et testées. Ce fichier-ci est celui de l'émulateur, et
il est plus aride.

Architecture pour les humains : [`ARCHITECTURE.md`](ARCHITECTURE.md). Comment
contribuer : [`CONTRIBUTING.md`](CONTRIBUTING.md). Invariants et pièges :
[`CLAUDE.md`](CLAUDE.md).

## Règles

- Une case décrit un résultat vérifiable, pas l'historique qui y a conduit.
- Effort : **S** (<1 j), **M** (1–5 j), **L** (>5 j). Impact : **nice**, **solid**, **critical**.
- Une réalisation quitte immédiatement ce fichier pour `CHANGELOG.md`.
- 🚫 signifie qu'une ressource externe empêche réellement d'avancer.

## Où en est le projet

163 tests verts (~2 min en parallèle), deux oracles CPU cycle-exacts, quatre campagnes de
fuzzing dont deux ont trouvé de vrais défauts, ordre des verrous prouvé, cinq
tiers de CI en warnings-as-errors. Un clone neuf compile et passe la suite.

Les sept harnesses telnet — 2 977 lignes de Python écrites, déboguées et jamais
exécutées — sont dans la porte de sortie depuis l'arrivée du canal de contrôle
`--cmd-port` : 48 s, 198 assertions, plus un seul `sleep`. Leur conversion a
trouvé six défauts, dont `--tape`/`--save-tape` absents du chemin headless. Voir
`CHANGELOG.md`.

Les trois chantiers structurants sont **clos** :

1. **Isoler l'environnement de développement** — `-DPOM1_DEVTOOLS=OFF` produit un
   émulateur complet qui passe `ctest -L emulator` ; la frontière tient à 16
   arêtes dans 4 fichiers et `architecture_check` refuse la 17ᵉ. Mesure : 149 →
   104 unités de traduction, 4,13 → 2,86 Mo de binaire, 27 → 20 s de build.
2. **Services hôte injectés** — plus aucun test n'ouvre le périphérique audio de
   l'hôte ; un cœur nu se construit en 0,3 ms au lieu de 135 ms. Une seule
   recherche de ressources (`ResourceLocator`), et `resource_probes_sync` refuse
   la 53ᵉ sonde écrite à la main.
3. **Sortir les décisions de l'UI** — neuf seams purs, tous à 100 % de couverture
   de lignes ; le module `ui` passe de 2,4 % à 3,9 % sur 14 468 lignes, les neuf
   autres modules inchangés. Ce qui reste non couvert dessine.

Le **chantier beam** est clos lui aussi : les deux moteurs vidéo partagent une
horloge (`src/BeamClock.h`, équivalence prouvée sur 37 310 cycles), le journal de
commutateurs appartient à `Gen2VideoScanner`, et un rewind rejoue réellement le
faisceau — prouvé au pixel par `gen2_journal_snapshot_smoke`, contrôle compris.

Les grands refactors d'architecture planifiés puis écartés (`PeripheralManager`,
`CpuRunner`, `StateManager`, migration panneau par panneau) sont documentés en
bas de ce fichier, avec la raison et la condition de réactivation.

## Repris de POM2 — ce qui reste à porter

Comparaison systématique avec POM2 1.3.0 (1er décembre 2026), quatre axes :
débogueur, audio et services hôte, interface, infrastructure. Deux lots sont
livrés (`CHANGELOG.md`) : les portes de CI et le canal de contrôle, puis les
chemins UTF-8 à la frontière de l'OS. Ce qui suit est le reste, par lots, dans
l'ordre de rendement. **« lu »** = défaut relu dans le source de POM1 ;
**« rapporté »** = constaté par la comparaison, pas encore relu — à confirmer
avant de coder.

### Lot A — défauts de POM1 que POM2 a déjà corrigés chez lui

- [ ] **Écritures de fichiers sûres** `[M · critical]` — un helper d'écriture atomique (temporaire unique par processus, fermeture vérifiée, rename ; modèle : `AtomicFileReplace.h` de POM2) appliqué partout où POM1 écrit le fichier d'un utilisateur. Lu : `D64Image::save` teste le flux avant sa fermeture et utilise un `.tmp` au nom fixe ; `Drive1541` ignore le retour de `save()` et répond `00, OK` sur un SAVE raté ; `JukeBox::flushRomToFile` tronque et réécrit la ROM de 32 Ko en place à chaque octet modifié, sans contrôle d'erreur ; `SnapshotWriter` tronque en place. Rapporté : `saveMemoryRange`, la sauvegarde de film (succès annoncé avant la fermeture, nom à la seconde qui écrase une prise).
- [ ] **Plus d'E/S disque sous `stateMutex`** `[S · solid]` — lu : `EmulationController::saveSnapshot` / `loadSnapshot` gardent le verrou pendant la lecture ou l'écriture du fichier. Copier le tampon sous verrou, écrire hors verrou ; lire par `readFileBounded` hors verrou, appliquer sous verrou. Se limiter aux snapshots, à `saveMemoryRange` et au film : sortir `loadBinary`/`loadHexDump` du verrou coûterait une méthode publique sur `Memory`, qui est gelée.
- [ ] **Un chargement n'efface plus le point d'arrêt ni la pile** `[S · solid]` — lu : `loadBinary` et `loadHexDump` appellent `cpu->hardReset()`, donc `--break 0300 --load 0300:x.bin` perd le point d'arrêt, et un `--load` après `--snapshot-load` remet registres et page de pile à zéro. Préalable du cross-développement en ligne de commande (lot C).
- [ ] **Les éditions du Memory Viewer ne passent plus par le bus** `[S · solid]` — rapporté : elles vont par `memWrite`, donc taper une valeur sur `$D012`, `$C0xx` ou `$CC00/01` déclenche l'affichage, la bascule ACI ou le pointeur VRAM. Un seam pur « adresse réclamée par une carte branchée » sur `CardTypes`.
- [ ] **Barrière d'exception sur les fils longue durée** `[S · solid]` — lu : le fil d'émulation, `CommandPort` et le résolveur du `WiFiModem` sont lancés nus ; un `bad_alloc` y finit en `std::terminate` sans une ligne dans `logs/pom1.log`. Modèle : `ThreadGuard.h` de POM2 (83 lignes) et son test.
- [ ] **Changement de preset : filtrer les `DockId` orphelins** `[S · solid]` — rapporté : `applyMachineConfig` vide puis recharge l'ini en pleine trame, et une ligne `DockId=` dont le nœud n'existe plus mène ImGui à un déréférencement nul en Release. Latent : aucun des 13 `ini_defaults` n'en contient, un ini utilisateur peut. Filtre pur chaîne → chaîne dans `LayoutDecisions.h` (modèle : `dropDanglingDockIds`), puis `LoadIniSettingsFromMemory` ; idéalement, appliquer le preset entre deux trames.
- [ ] **Revalider une action différée au moment où elle part** `[S · solid]` — rapporté : le `4000R` tapé 3 s après un Run CodeTank part même si un snapshot a été chargé entre-temps (les trois chemins de chargement de snapshot ne désarment pas la minuterie). Vérifier au tir que CodeTank est toujours branchée et qu'une « génération machine » n'a pas bougé.
- [ ] **Une seule règle Silicon Strict** `[S · solid]` — rapporté : `gateStrictPlug()` est appelé pour GEN2, SID, SID-SE, TMS9918 et A1-IO, pas pour CFFA1, Juke-Box, microSD, IEC, CodeTank ni Wi-Fi ; en Strict, certaines cartes refusent et d'autres évincent sans rien dire. Déplacer le refus dans `setCardPlugged()`.
- [ ] **Panneau CRT : ne plus réécrire `ui.settings` à chaque trame** `[S · nice]` — rapporté : `renderCrtSettingsWindow` sauvegarde dès que `changed`, donc pendant tout un glissement de slider, par troncature en place. Sauver sur `IsItemDeactivatedAfterEdit`, comme le fait déjà le slider de zoom. Au passage : l'infobulle « no effect on the macOS Metal backend » est périmée.

### Lot B — cadence audio

- [ ] **Loi de cadence hôte : la vitesse met à l'échelle tempo et hauteur** `[M · solid]` — chaque source rend le temps émulé, et le facteur de vitesse n'intervient qu'à la conversion en échantillons (modèle : `HostPacing.h`, tests `host_pacing_law` / `pacing_invisible`). Lu : l'horloge cadencée de la cassette existe déjà (`hardwareAccurateLiveAudio`) mais vaut `false` et n'a aucun appelant. **Commencer par un test qui reproduit** : que x2 retombe à x1 dès que la cassette produit du son, et que le SID sature son anneau à x2, est un raisonnement sur le code, pas une mesure.
- [ ] **Taille du tampon audio en échelle, et surveillance de la sortie** `[M · nice]` — tampon fixe 256×3 aujourd'hui, `--audio-latency` manuel sur le Pi, aucune réouverture si la sortie disparaît. Modèles purs : `AudioBufferPolicy.h`, `AudioBufferLadder.h`, `AudioDeviceWatch.h`. Piège : `initAudio()` appelle `shutdownAudio()`, qui vide les sources.
- [ ] **Avance cible de l'anneau SID** `[M · nice]` — à mesurer avant tout portage : relever `sidUnderruns` / `sidOverflows` (build Debug) sur une longue écoute et au démarrage sur Pi. Sans mesure, ne rien porter d'`AudioWarmup.h`.

### Lot C — débogueur

- [ ] **Fenêtre Watch** `[S · solid]` — une liste d'adresses suivies sans arrêter la machine (octet / mot / binaire, surlignage d'un changement). Seam pur `WatchList.h`, lit `uiSnapshot.memory`, aucune méthode de façade. Modèle : `DebuggerWatchList.h`.
- [ ] **Compteur de cycles avec repère** `[S · solid]` — publier `emulatedCycles_` dans `EmulationSnapshot` (un champ, pas une méthode) et l'afficher avec un repère remis à zéro, pour mesurer une routine.
- [ ] **Cross-développement en ligne de commande** `[M · solid]` — `--snapshot-load` puis `--load` puis `--run`, machine tenue entre les deux ; `--symbols`. Dépend du lot A (`hardReset`). `--symbols` vise le `MemoryViewer`, que le dispatcher ne doit pas atteindre : passer par la file des actions différées de l'UI. Modèle : `ProgramLoad.{h,cpp}`.
- [ ] **Points d'arrêt multiples avec conditions** `[M · solid]` — plusieurs BP, condition sur un registre, sur la valeur lue ou écrite, N passages ignorés. **Remplacer** les cinq méthodes `*CpuBreakpoint` par une commande structurée : `controller_public_methods` ne doit pas monter. La condition sur la valeur d'un watchpoint s'évalue dans le contrôleur, `Memory` restant gelée. Libère au passage le DevBench, bâti autour d'un unique point d'arrêt partagé.
- [ ] **Step Out, Run-to-cursor, Step Over correct** `[M · solid]` — sur le fil d'émulation, pas sur le fil UI sous `stateMutex` (jusqu'à 5 M de cycles aujourd'hui) ; le Step Over actuel suppose un retour à PC+3. Les cycles passent par `runCpuCounted()` ; aucun raccourci CTRL+lettre.
- [ ] **Listing de désassemblage dans le débogueur** `[M · nice]` — gouttière, clic pour poser un point d'arrêt, « Run to here », « Set the PC here ». Extraire le rendu du `MemoryViewer`. Modèles : `DisasmListing`, `DebugAddressMenu.h`.
- [ ] **Profileur, historique d'instructions, trace fichier** `[M · nice]` — visites et cycles par PC, export callgrind, 256 dernières instructions. Coût nul quand c'est désarmé (choix de boucle par tranche) ; à vérifier avec `measured_cpu_rate_smoke`.
- [ ] **Memory Heatmap** `[M · nice]` — lecture / écriture / exécution par octet, 64 Ko dans une grille 256×256. Coûte +1 sur la façade `Memory` gelée, à justifier ou à contourner ; exclure les accès factices NMOS (`inDummyAccess()`).
- [ ] **Step Back par le rewind** `[L · nice]` — le plus coûteux : barrières à poser sur toute E/S hôte (Terminal Card, Wi-Fi, écritures microSD/CFFA1/IEC, RTC, cassette, télémétrie), son coupé pendant le rejeu, interaction avec le re-recording des movies. À ne prendre qu'après les points d'arrêt multiples.

### Lot D — movies et snapshots

Complète la case « Movies : finir l'export longplay » de la section 1.

- [ ] **Couper un movie proprement quand la machine change sous lui** `[M · solid]` — reset, chargement de snapshot, édition mémoire, chargement de programme ou changement de carte pendant l'enregistrement : aujourd'hui « DIVERGED » à la toute fin du rejeu, sans dire où. Arrêter à la dernière frontière valide et dire pourquoi ; une empreinte toutes les N trames (format v2) pour localiser une divergence.
- [ ] **Movie sauvé à la fermeture, noms qui n'écrasent rien** `[S · solid]` — rapporté : `~MainWindow_ImGui` vide `--save-tape` mais pas le movie en cours ; le nom horodaté à la seconde écrase une prise de la même seconde.
- [ ] **RTC reproductible dans un movie** `[S · solid]` — rapporté : l'A1-IO RTC lit `system_clock` en heure locale, donc un movie rejoué un autre jour ou dans un autre fuseau diverge. Le mode « pinned » qui compte en cycles existe : l'armer sur l'instant de départ du movie, en UTC.
- [ ] **État marche/arrêt dans le snapshot** `[S · solid]` — un snapshot pris arrêté sur un point d'arrêt repart en marche. Section `RUNSTATE` optionnelle en fin de fichier (jamais pour le rewind ni les movies), le lecteur ignorant déjà les sections inconnues.
- [ ] **Cliquet d'aller-retour snapshot sur tout le registre des cartes** `[S · solid]` — pour chaque ligne de `Memory::cardSlots()` : brancher, exécuter, sauver, recharger dans une machine d'un autre preset, recapturer octet pour octet.
- [ ] **Emplacements de sauvegarde rapide** `[M · nice]` — Ctrl+Alt+chiffre, annulation du dernier chargement. Vérifier d'abord dans `Apple1KeyMap` qu'aucune de ces combinaisons n'atteint l'Apple-1. Modèle : `QuickSlots.h`.

### Lot E — interface

- [ ] **File ▸ Copy screen text** `[S · solid]` — le pendant de Paste sur une machine purement texte. Seam pur `ScreenText.h` (grille 40×24 → texte), réutilisable par le verbe `screen` du canal de contrôle. Menu et palette seulement : pas de Ctrl+C.
- [ ] **Bouton mute global** `[S · solid]` — un `atomic<bool>` lu dans `AudioDevice::mixSources`, `setMasterMuted` sur `IAudioService`. L'icône haut-parleur de la barre d'outils branche aujourd'hui la carte SID : lui donner une autre icône.
- [ ] **Capture d'écran utilisateur** `[S · nice]` — numérotée, écriture atomique, image émulée avant CRT. F9 est pris par la palette. Modèle : `ScreenshotExport`.
- [ ] **View ▸ Layout : « Previous layout » et layouts personnels** `[M · solid]` — Reset supprime aujourd'hui les fichiers sans retour, et un arrangement de travail se refait pour chacun des 13 presets. Porter `UserLayouts.h` (pur). Ne jamais capturer un mode plein écran ; charger entre deux trames (lot A).
- [ ] **Menu View et raccourci plein écran** `[M · nice]` — le plein écran ne passe que par une case de Settings ou `--fullscreen`, et Settings est un fourre-tout. `Command::ToggleFullscreen` dans `ShortcutTable.h` ; F9 et F10 sont pris.
- [ ] **Éditeurs du DevBench : largeurs en dur, zoom d'interface ignoré** `[M · nice]` — rapporté : `leftBarW = 66.0f`, liste SFX à 240 px, `SetNextItemWidth` bruts, et aucun `FontScaleMain` dans les cinq éditeurs. Les copies ont divergé de POM2 : c'est une fusion à trois, pas une copie.
- [ ] **Liens WASM partageables** `[M · nice]` — `?preset=`, `?load=`, `?embed=1`. `main()` passe déjà `argv` au dispatcher ; il manque le passage de l'URL à `argv` (JS pur, testable sous node). Pas de `--preset-file` par URL.

### Lot F — infrastructure

- [ ] **Épingler ce qui flotte encore** `[S · solid]` — rapporté : emsdk en `version: latest`, `npm install playwright` sans version, `debian:bookworm` sans digest. Étendre `tools/check_action_pins.py` aux images Docker et à emsdk.
- [ ] **Vérifier que ctest laisse l'arbre source intact** `[S · solid]` — `sdcard_os_commands` crée puis supprime des fixtures dans `sdcard/`, suivi par git ; un test qui échoue avant son nettoyage laisse un arbre sale. Un garde à écrire sur le modèle de `check_tracked_unchanged.sh` chez POM2 (`--record` avant, `--compare` après), sur Linux, macOS et le job `quality` de la release.
- [ ] **`concurrency` et timeouts dans la CI** `[S · nice]` — aucun `concurrency` dans `ci.yml` ni `release.yml`, pas de timeout sur le job `linux`. Mettre `event_name` dans la clé : chez POM2 un nightly a déjà annulé un push.
- [ ] **Corps de release lu au tag** `[S · solid]` — `publish` lit `doc/releases/v<X.Y.Z>.md` au lieu de `--generate-notes`, ce qui rend mécanique la règle « notes en anglais, titre POM1 <v> — <Nom> ». Exiger exactement le nombre de paquets attendu, pas « au moins un ».
- [ ] **Démarrer le paquet livré et vérifier son contenu** `[M · solid]` — dans chaque job de paquet : exécuter du 6502 depuis le paquet (`--headless --exit-after-cycles`, `--dump-gen2-frame`) et comparer le contenu à un `packaging/bundle.manifest`. Recoupe « Automatiser la porte de sortie » de la section 1.
- [ ] **`SECURITY.md`, `THIRD-PARTY.md`, gabarit d'issue** `[S · nice]` — POM1 a des portes ouvertes (`--cmd-port`, Terminal Card TCP :6502, Wi-Fi Modem) et du code vendu (libresidfp, ImGuiColorTextEdit, miniaudio, stb, cc65 dans les paquets). Recoupe « SBOM et inventaire de licences » de la section 4.
- [ ] **`tools/test_game_smoke.py` ne doit pas rendre 0 sans binaire** `[S · nice]` — rapporté : faux vert quand le binaire est absent ; un saut doit répondre 77.
- [ ] **Golden d'identité de l'émulation** `[M · nice]` — nombre de cycles et hash de la RAM par charge de travail, d'un commit à l'autre (`deterministic_run_smoke` ne compare que deux runs d'un même build). Par `--cmd-port`, sans méthode de façade.
- [ ] **Une passe GL réelle sous llvmpipe et Xvfb** `[M · nice]` — la CI compile `PomRenderer_GL`, `CrtEffectStack` et le tier GLES sans jamais les exécuter. Les tests sont à écrire, hors de `pom1_test_devices`.

### Préalables au cœur libretro

S'ajoutent au premier pas déjà nommé dans « Cœur libretro » (section 2). Les
chemins UTF-8, troisième préalable, sont livrés.

- [ ] **Une vraie bibliothèque du cœur, une seule liste de sources** `[L · solid]` — `pom1_core` et `pom1_devices` sont des cibles INTERFACE sans sources, la liste vit dans `tests/CMakeLists.txt`. Garder deux identités (tests en `-UNDEBUG`, application en `NDEBUG`). Modèle : `POM2_CORE_SOURCES`, `-ffp-contract=off`.
- [ ] **Le kit libretro de POM2** `[L · solid]` — se transfèrent : les motifs du CMake libretro de POM2 (MODULE, export limité à `retro_*`, runtime statique sous MinGW), le frontend ABI en ctypes pour ctest (`libretro_frontend.py` chez POM2), les gabarits du buildbot, le `.info` **généré depuis `VERSION`**. Ne se transfèrent pas : profils de manettes, playlists de disques, archives, shaders.

### Examiné, à ne pas reprendre

Sessions compressées (l'état de POM1 pèse ~117 Ko et le rewind est déjà en
deltas) ; qualificatifs de banque et trace des appels OS (l'Apple-1 est plat et
n'a pas d'ABI système) ; menu kiosk à la manette, boutons de souris en paddles ;
huit Memory Viewers ; état du débogueur dans la session (se heurte au rollback
des snapshots — persister la liste dans l'ini) ; export SDK ; ccache ; cache de
médias et d'archives ; plafond de taille par fichier (doublon des plafonds
agrégés). *Réactiver si* : le besoin concret apparaît, et il doit être nommé.

## 1. Finissable — bornée, vérifiable, une session chacune

Le travail qu'on peut réellement terminer, par ordre de rendement.

- [ ] **Movies : finir l'export longplay** `[M · solid]` — l'issue #40 est close : re-record par le rewind, reprise d'un rejeu, `--movie-play` (code de sortie = verdict) et `--movie-frames` (PNG par trame, TMS9918 ou GEN2) existent (`input_movie_smoke`, `movie_play_cli`). Reste : (1) le son — le mixeur n'a pas de sortie fichier ; un WAV aligné sur les trames ; (2) les trames de l'écran texte Apple-1, qui n'a de rendu que dans l'UI (`Screen_ImGui`) ; (3) un snapshot chargé pendant un enregistrement ne porte pas l'horloge du movie — aujourd'hui divergence déclarée ; (4) les resets pendant l'enregistrement pourraient devenir des événements du movie plutôt qu'une divergence.
- [ ] **Donner un second observable aux micro-tests** `[M · solid]` — `tools/test_lib_micro.py` ne lit qu'une boîte aux lettres en RAM, donc il ne peut rien dire des bibliothèques dont l'effet est un affichage ou une écriture sans relecture : `text40/`, `apple1/print*`, `gt6144/`. POM1 capture déjà le texte de l'écran en headless (`headless display capture:` dans le journal, et le verbe `screen` du canal de contrôle). Exposer cette capture au harnais — un en-tête `EXPECT-SCREEN:` — rendrait ces trois-là testables ; c'est ce qui manque pour finir l'item « dix micro-tests ».
- [ ] **Trancher le sort de `dev/lib/gt6144/`** `[S · nice]` — son propre en-tête dit *« STATUS: not yet adopted — both demos still carry inline copies; migrate them onto this module or retire it »*. Deux ans que le module attend son premier consommateur. Migrer `gt6144_demo_hello` et `gt6144_demo_life` dessus, ou le retirer — mais pas le laisser en dette.
- [ ] **Corriger la dérive de `sdcard/TMS/DIAPO#060300`** `[S · solid]` — l'artefact livré fait 580 octets, une reconstruction depuis `sketchs/tms9918/tool_diapo/` en produit 600. Le binaire embarqué n'a pas été bâti depuis la source présente. Rebâtir et recommiter, ou retrouver pourquoi la source a divergé — mais les deux ne peuvent pas rester en désaccord.
- [ ] **`a2port_buzzard_bait` : son propre `make verify` est rouge** `[S · solid]` — le Makefile désassemble puis réassemble `buzzard_bait.s` pour prouver que le portage est fidèle, et la comparaison échoue à l'octet 1908. Ce contrôle est la seule preuve que ce portage Apple II est correct ; tant qu'il est rouge, il ne prouve rien.
- [ ] **Générer la recette des croquis au lieu de la recopier** `[M · nice]` — suite de `sketch_manifests_sync` : le manifeste est désormais unique et gardé, mais les 19 Makefiles répètent encore la recette (`ca65` ; boucle sur `EXTRA_ASM` ; `ld65`), 42 % de lignes identiques. `dev/cc65/space.mk` montre que le mécanisme d'inclusion partagée existe déjà. Un `dev/cc65/sketch.mk` inclus par chaque croquis retirerait la recette ; ce qui reste bespoke (les étapes `emit_*_txt.py`, les vérifications maison) resterait local.
- [ ] **Décider du packaging** `[S · solid]` — la mesure ci-dessus est là, il reste à trancher : release unique avec outillage (statu quo), ou build « émulateur seul » pour la borne et le WASM. Deux points à traiter avec la décision : les jobs de `release.yml` embarquent cc65 inconditionnellement, et le préchargement WASM de `dev/` + `sketchs/` (~310 Ko) n'est utile qu'à la DevBench — les deux ne coûtent rien tant que `POM1_DEVTOOLS=ON` reste le défaut de release.
- [ ] **Charger paresseusement les cassettes WASM** `[S · nice]` — retirer du téléchargement initial les 2,5 Mo de `cassettes/`, notamment `WOZ_talk.mp3` ; ne pas complexifier le chargement de `cfcard.po` sans mesure justifiant le gain.
- [ ] **Intégrer le bootloader `flowenol/apple1-serial`** `[S · solid]` — choisir explicitement Terminal Card ou variante ACIA et réutiliser le pipeline de chargement pur.
- [ ] **Automatiser la porte de sortie de consolidation** `[S · solid]` — réunir warnings-as-errors sur trois OS, matrice headless, navigateur WASM, sanitizers, fuzz smoke, couverture et bundle de diagnostic dans une checklist release.

## 2. Le beau travail — à construire

Rien ici n'est bloquant, tout y est du vrai artisanat, et chacun peut être pris
isolément.

- [ ] **Ajouter les variables chaîne au BASIC natif** `[L · nice]` — descripteurs ptr+len, heap, runtime chaîne, expressions typées et tests de pression mémoire.
- [ ] **Ajouter un périphérique SpeakJet/TTS optionnel** `[M · nice]` — router l’UART vers un backend TTS injecté sans dupliquer 6522/6551 ni rendre le service obligatoire.
- [ ] **Étendre le débogage source au C et au WASM** `[M · solid]` — transporter les `.dbg` via cl65/cc65 web et prendre en charge plusieurs points d’arrêt.
- [ ] **Cœur libretro** `[L · solid]` — aucun cœur Apple-1 dédié chez libretro. Carte de la frontière, deux écrans composés en une image, chantiers et règles : [`doc/LIBRETRO_FR.md`](doc/LIBRETRO_FR.md). Premier pas : sortir le terminal de `Screen_ImGui`. Licence des ROM Apple à trancher avec libretro avant la soumission.

> **La paire est livrée.** `--cmd-port` pilote POM1 de l'extérieur, `--preset-file`
> le configure de l'extérieur : une machine définie par l'utilisateur, validée
> par `CardTopology`, démarrée et pilotée sans recompiler. `preset_file_boot`
> est le premier test où les deux moitiés se rencontrent. Ce qui reste est de
> l'exposition (le menu GUI) et une décision : les deux mécanismes ont été
> construits pour la CI, sans versionnement d'API côté canal ; les stabiliser
> pour des tiers se tranche séparément.

## 3. À trancher, pas à coder — chacun attend une mesure

Ces trois-là ressemblent à des tâches et n'en sont pas : coder d'abord
reviendrait à choisir sans preuve. Ils figurent ici pour que personne ne les
prenne pour du travail en attente.

- [ ] **Décider si le TMS9918 doit passer à un `renderUntil(beam)` paresseux** `[M · nice]` — dernier point ouvert du chantier beam, et c'est une DÉCISION avant d'être un travail. Tout le reste est fait (`CHANGELOG.md`) : les deux moteurs partagent une horloge, le journal appartient à `Gen2VideoScanner`, et un rewind rejoue le faisceau — prouvé au pixel, contrôle compris. Reste que `TMS9918::advanceCycles` committe les lignes complètes au fil du balayage plutôt que de rendre à la demande. Ce n'est pas évidemment un défaut : ce commit progressif est précisément ce qui rend visibles les changements mi-trame dont vivent les démos raster, et le renderer est calibré par image témoin. À trancher avec une mesure — coût du rendu progressif contre gain d'un rendu paresseux — pas au jugé.
- [ ] **Confirmer le modèle de synchro trame sur du matériel réel** `[M · solid]` — `src/TerminalTiming.h` livre `FieldSync` : PB7 reste occupé jusqu'au prochain passage du balayage plutôt qu'un décompte fixe, ce qui est le comportement d'un terminal à registre à décalage. Le débit est préservé (une écriture par trame, épinglé), mais **le point de verrouillage est modélisé au bord de trame alors qu'en vrai il suit le curseur qui descend l'écran**. Confirmer à l'oscilloscope sur une section terminal, ou depuis les notes de timing de Woz ; ni l'un ni l'autre n'est dans cet arbre. Tant que ce n'est pas fait, le modèle reste hors bundle et désactivé par défaut (`--display-field-sync`). Le bruit périodique déterministe reste à faire.
- [ ] **Valider le fetch SAT TMS9918 une ligne en avance** `[M · solid]` — mesurer d’abord sur silicium les écritures SAT en zone active, puis modéliser et tester la latence observée.

## 4. Entretien — n'a de sens que si le développement continue

**Si le projet s'arrête, cette section est caduque.** Ce sont des investissements
dans la vitesse d'un développement futur, pas dans la qualité de ce qui est
livré : rien ici ne corrige un défaut ni n'ajoute une capacité.

- [ ] **Ajouter une analyse statique incrémentale** `[M · solid]` — `clang-tidy` sur le code POM1 modifié, avec baseline initiale explicite ; ne pas analyser le code vendu.
- [ ] **Ajouter des budgets de performance** `[M · solid]` — seuils reproductibles pour débit CPU, callback audio, application d'un preset et rewind ; alerter sur tendance avant de bloquer une PR.
- [ ] **Créer un bundle local de diagnostic** `[M · solid]` — *Aide → Signaler un problème* assemble versions, journal, snapshot et configuration dans un zip explicitement choisi par l'utilisateur, sans télémétrie automatique. Éviter du travail non async-signal-safe dans un handler fatal.
- [ ] **Produire SBOM et inventaire de licences** `[M · solid]` — attacher les deux aux releases et vérifier les composants vendus/bundlés.
- [ ] **Libérer `EmulationSnapshot.h` des périphériques concrets** `[M · solid]` — retirer les dépendances vers `JukeBox`, `CodeTank`, TMS9918, réseau et imprimante ; basculer les consommateurs d'enums vers `src/CardTypes.h`. Justification mesurable : temps de recompilation, pas esthétique. À faire quand le fan-out coûte réellement.
- [ ] **Remplacer les passthroughs par des commandes structurées** `[M · solid]` — préférer `applyCardConfiguration` et `setCardEnabled` aux wrappers par carte sur `EmulationController` (~215 méthodes publiques) ; supprimer chaque ancienne API dès son dernier appelant. Aucun grand refactor : on ne retire que ce qui n'a plus d'appelant.
- [ ] **Fermer les trous résiduels du snapshot** `[M · nice]` — position de cassette en flux, reconnexion propre modem/terminal, état interne libresidfp si une API amont le permet, et pied SHA-256 v2.
- [ ] **Optimiser les deltas rewind TMS9918** `[M · nice]` — dirty-tracking des pages VRAM, seulement après profilage du coût de capture.
- [ ] **Produire l’artefact Pi `cortex-a72` avec PGO en CI** `[M · nice]` — entraîner sur runner ARM64 et conserver l’AppImage aarch64 générique.

## 5. Hors de portée sans quelque chose — ou quelqu'un — d'autre

- [ ] **Valider la borne sur un Raspberry Pi réel** `[S · solid]` — vérifier démarrage kiosk, GLSL, audio à `POM1_AUDIO_LATENCY=120`, plein écran sans WM et restauration correcte par `--uninstall`.
- [x] **Le vrai jeu de caractères de la GEN2** `[S · solid]` — gabarit d'Uncle Bernie reçu (message du 21 septembre 2026), conservé dans `roms/gen2_char.template`. `tools/build_gen2_chargen.py` prend les huit premières lignes de chaque glyphe ; `roms/gen2_char.rom` est chargé avant la ROM IIe. `gen2_chargen_smoke` vérifie les plages du tableau 2, la ligne blanche en haut, les pixels de `A`, le jambage de `g` et le curseur en damier `$FF`.
- [ ] 🚫 **Chargeur TurboType 57 600 bauds** `[M · solid]` — attendre la spécification détaillée et une ROM/binaire du dropper d'Uncle Bernie ; à réception, implémenter parser `.TUR`/`.APL`, injection 8 bits sans écho, CRC, sentinelle et retour Woz Monitor. C'est le plus réjouissant des items bloqués : charger à 57 600 bauds dans une machine de 1976.

- [ ] **Alléger le dépôt Git** `[M · nice]` — inventorier les gros PDF, ZIP, vidéos, images et binaires FPGA ; conserver les sources indispensables, déplacer les archives vers releases/LFS ou un dépôt documentaire, puis documenter leur provenance. Repère : `.git` pèse 387 Mo, dont un `.po` de 32 Mo, un PDF de 18,5 Mo et une vidéo de 8,3 Mo. Le coût de ce chantier ne fait qu'augmenter.

> **Avis contraire sur l'allègement du dépôt, si le projet s'arrête.** La logique
> « le coût ne fait qu'augmenter » s'inverse à l'arrêt : réécrire l'historique
> d'un dépôt qu'on s'apprête à figer casse tous les clones existants et tous les
> liens de commit, pour un gain purement esthétique sur un arbre qui ne grossira
> plus. À ne faire que si le développement reprend vraiment.

## Écarté — architecture non retenue pour l'instant

Ces chantiers ont été planifiés puis écartés après évaluation. Ils ne sont pas
absurdes ; ils sont **mal rentables à un mainteneur** : refactor pur, sans
valeur utilisateur, avec un risque de régression réel sur un cœur stable et
vert. Conservés ici pour être réactivés si un besoin concret apparaît — et ce
besoin doit être nommé au moment de la réactivation.

- **`PeripheralManager`** `[L]` — transférer depuis `Memory` la propriété et le cycle de vie des cartes. Écarté : `src/CardTopology.h` et `src/MachineCoordinator.h` fournissent déjà la politique et le plan de transition ; déplacer la propriété ne corrige aucun défaut connu. Remplacé par « geler `Memory` » (chantier 2). *Réactiver si* : une deuxième machine (POM2) doit partager la gestion des cartes.
- **`CpuRunner` et `StateManager`** `[L]` — extraire le pacing et l'état hors de `EmulationController`. Écarté : le découpage en 4 unités de traduction a déjà réglé la lisibilité, et le contrôleur est le seul point où l'ordre des verrous est tenu — le fragmenter déplace le risque sans le réduire. *Réactiver si* : un second frontend a besoin du moteur sans le contrôleur.
- **Abaisser `EmulationController` sous 1 500 lignes** `[M]` — cible de ligne sans défaut associé. Remplacé par la suppression des passthroughs au fil de l'eau (chantier 4).
- **Fabrique d'`IPanel`, migration panneau par panneau, et cible « noyau `MainWindow_ImGui` sous 500 lignes »** `[L]` — 4 à 6 semaines pour ré-héberger du code de dessin déjà fonctionnel. Écarté au profit de l'extraction des seules décisions (chantier 3), qui apporte la testabilité sans la réécriture. *Réactiver si* : les panneaux doivent devenir dynamiques (plugins, panneaux externes).
- **Extraire les DTO `CpuView` / `MachineView` / `CardView`** `[M]` — utile en principe, mais `src/SnapshotPublisher.h` remplit déjà le rôle. Ne garder que la partie mesurable : libérer `EmulationSnapshot.h` (chantier 4).
