# CPU-PERF — coûts CPU des bakes workers (chantier ÉCONOMIE)

> **CHANTIER CLOS (2026-09-10 → 13, décision dev).** Toutes les phases
> livrées : E0 instrumentation, E1 dédups bit-exact, E2 hygiène des
> triggers (E2.4b reconcile déclarée non nécessaire — résiduel 11-33 ms
> par publish non ressenti en jeu, pistes documentées à l'entrée E2.4),
> E3 pyramide `render::HeightField`, E4 cas isolés. Résultats de fin :
> lightmap atterrit ~10 s après boot et suit la marche (vs jamais,
> 131-250 s/bake) ; coût de marche −45 %/distance ; rcTile ÷4-5 ;
> publish sans copie de régions (evict 12-28 ms → 0,1 ms) ; fermeture
> < 1 s. Reste ouvert : la grande session F6 comme mesure de vérité.

> Pendant du modèle GPU-PERF : **mesurer d'abord, corriger dans l'ordre mesuré.**
> L'outillage est `core::JobProbe` (table F6 « Worker jobs » + ligne one-shot
> `cpu bakes (window)` au frame 2000 + `publish breakdown` par publish de tuile).
> Le plan du chantier (phases E0-E4, briques, preuves) vit hors dépôt ; l'inventaire
> d'origine et l'architecture HeightField y sont documentés. Ce fichier tient la
> **baseline** et les chiffres avant/après de chaque brique livrée.

## Baseline — marche standard du dev (2026-09-11, avant toute optimisation)

Fenêtre : la marche standard (~60 s) sur terrain pré-baké, `cpu-perf-base.png`.

| job | runs | avg (ms) | max | total (ms) | part |
|---|---|---|---|---|---|
| **rcTile** | **209** | **161.5** | 244.5 | **33 756** | **55 %** |
| grassScatter | 399 | 20.3 | 50.8 | 8 116 | 13 % |
| waterSim | 2962 | 2.0 | 19.3 | 5 889 | 10 % |
| vegScatter | 1425 | 3.9 | 14.7 | 5 606 | 9 % |
| farTerrain | 2 | 1469.7 | 1630.5 | 2 939 | 5 % |
| occlusionHorizon | 442 | 5.7 | 14.0 | 2 537 | 4 % |
| terrainMesh | 9525 | 0.2 | 5.7 | 2 345 | 4 % |
| terrainShadeMap | 5 | 66.0 | 69.7 | 330 | <1 % |
| waterPoolMap | 7 | 28.8 | 43.9 | 201 | <1 % |
| mistMap | 7 | 6.8 | 7.1 | 48 | <1 % |
| waterLocalMesh | 1 | 41.0 | 41.0 | 41 | <1 % |
| farWater | 2 | 1.7 | 1.9 | 3 | <1 % |
| **TOTAL** | | | | **61 800** | |

Lectures :

- **Avancer coûte plusieurs secondes de CPU par seconde de marche** ; à l'arrêt il ne
  reste que waterSim (~130 ms/s) et la lightmap par pas de soleil. Le compteur
  enregistre à l'atterrissage : un bake en vol ne compte pas encore.
- **rcTile domine tout** : rebake tous les 16 m de marche (span 160 m × 0.10),
  209 fois dans la fenêtre. Cible n°1 (hystérésis + coût par bake).
- **`terrainLightMap` absent de la fenêtre** : son bake (~2 min de worker) était en
  vol pendant toute la marche — il occupe un worker en quasi-permanence dès que
  l'heure du jour avance (rebake par pas de soleil ~8 s).
- Sur terrain bakée, le chemin `height()` rapide (~40-60 ns) rend mist/pool/shade
  quasi gratuits ; les avg « à froid » hors tuiles sont 10-60× plus chers
  (spawn : mistMap 404 ms, rcTile 1686 ms).
- `tileBake.stage1/.finalize` absents : marche sur cache disque plein — le
  pré-bake (`cooker pre-bake`) tient sa promesse.

## Références de non-régression

- Hash golden scatter : `10031847806692189656` (VegetationScatterTest).
- Banc tuile (`-tc="*bake benchmark*" -ns -s`, seed 1337) : **22,5 s**,
  `region.heights` hash **`4414106998705828656`** — toute brique qui bouge ce
  hash a changé le terrain.

## Mesure post-E1.2/E1.3/E2.1a — marche 2 (2026-09-11, cpu-perf-1.png)

Total 87,7 s MAIS ~1,9× la distance de la baseline (odomètre = occlusionHorizon,
848 vs 442 runs) + sortie de la zone pré-bakée + un lac interrompu. Normalisé :

- **rcTile : 168 runs à 71,1 ms = 11,9 s** vs 33,8 s baseline → **÷2,4 par mètre**
  (l'hystérésis 0,25) **et** avg ÷2,3 → **÷5,4 de coût par distance**.
- **grassScatter : 16,6 ms/chunk** vs 20,3 (**−18 %**, E1.3).
- tileBake.stage1 4×2,36 s + finalize 2×2,28 s = **14 s de terrain FRAIS**
  (hors zone pré-bakée — absent de la baseline, coût légitime).
- waterSim 8023×2,7 = 21,8 s (×3,7) : ~6 publishes de tuiles → refreshTerrain
  (66k height) + re-pin des lacs à chaque fois ; amplifié par un « lac
  interrompu » rencontré en chemin (observation à creuser côté EAU).
- Hors tuiles fraîches : ~52 s pour 1,9× la distance ≈ **coût de marche ÷2,3**
  après trois briques.

Méthode : les A/B suivants se font sur LE MÊME trajet en zone pré-bakée ;
l'odomètre occlusion (runs × 8 m) sert de normalisation quand le trajet dévie.

## Marche 3 — E1.2+E1.3+E1.4+E2.1a, avant E1.5 (cpu-perf-2.png)

54,5 s, odomètre 606 (×1,37), terrain pré-baké (zéro tileBake) →
**39,8 s par distance-baseline, −36 % vs 61,8 s.** rcTile ÷2,6 par distance
(90 vs 209 normalisé) — l'hystérésis 0,25 tient sa prédiction. Les runs par
distance des triggers inchangés collent (grass 404≈399, veg 1442≈1425,
mesh 9473≈9525) — l'odomètre est fiable. Leçons de mesure : les **avg
unitaires sont bruités inter-sessions** (rcTile 161→71→145 : contention
workers + position — bandes de recouvrement 2×, rims analytiques) ; seuls
runs/distance et total/distance font foi. L'effet E1.3 est illisible ici
(biome quasi sans herbe, 6k brins à l'écran vs 139k baseline).

## Marche 4 — + E1.5/E1.6/E1.7/E2.2 (2026-09-11, cpu-perf-3.png)

48,2 s ; odomètre : terrainMesh 13509 / vegScatter 2057 runs = ×1,04 vs
marche 3, ×1,42 vs baseline (l'occlusion ne sert plus d'odomètre : ×24 m/run
depuis E2.2). Normalisé : **33,9 s par distance-baseline → −45 % cumulés.**
occlusionHorizon **÷3,0** (E2.2, avg stable 5,7), farTerrain **−33 %/bake**
(E1.7 : 632 vs 949 ms), vegScatter −11 % (E1.5), grass −6 %, rcTile avg −10 %.
Dominants restants : rcTile 16,0 s (33 %), grass 10,6 s, veg 8,0 s,
waterSim 5,5 s — la suite : E2.1c (atterrissage RC), E2.3 (scoping), E3.

## Session longue — première mesure directe de la lightmap (2026-09-12)

Session de ~25 km de vol (odomètre occlusion 1064 × 24 m), 421,7 s de worker
(`lac-interrompu.png`) : **terrainLightMap = 2 bakes, avg 131 s, max 251 s —
262 s, 62 % du total de la session**, en n'atterrissant que deux fois (la
carte court après le soleil en permanence ; en zone fraîche ses marches
solaires payent l'analytique hors tuiles). Confirme E3.7 (grille partagée)
comme LE gros gain restant. Le reste : waterSim 84 s (21,7k ticks),
grass 15,2 s, rcTile 14,9 s (199 runs — hystérésis en place),
tileBake 14 s (4 stage-1 + 2 finalize, zone fraîche), veg 11,6 s.

## Régime « vol rapide » (2026-09-12, cpu-perf-4.png)

68,1 s de worker en vol spectateur rapide. Le régime change de dominants :
**churn des anneaux = 30 s** (veg 12,6 + grass 15,1 + mesh 2,5 — des chunks
scatterés puis évincés sans avoir été vus) devant rcTile 17 s ; les cartes
caméra-centrées s'enchérissent à l'unité en dépassant le prefetch (mist
6,8→28,6 ms, pool →66,8, farWater →184,8 avg / 1,1 s max : texels hors
régions → chemin analytique) — argument de plus pour la grille E3.
**L'odomètre occlusion casse à haute vitesse** (cadence bornée par la latence
du job, 265 runs) : en vol, étalon = runs vegScatter/terrainMesh. Zéro
tileBake : les hits du cache disque ne sont pas chronométrés (hors scopes).
Brique dérivée : E2.7 « scatter hold en vol » (seuil de vitesse → suspendre
les requêtes grass/veg via le holdRequests existant).

## Briques livrées

- **E1.2 — dédup continentalité** (2026-09-11) : `ProceduralControls::at(x, z,
  f32& outContinentalness)` réutilisée par `macroHeightAnalytic` — une seule
  évaluation de la continentalité (warp + layout kernels, ~un quart de l'appel
  analytique) au lieu de deux. Bit-exact prouvé : doctest champ-à-champ +
  `c == continentalness()` (TerrainGenTest), 703/703, hash golden inchangé,
  miroir analytique (« erosion calibration ») vert. Gain attendu ~25 % sur tout
  le chemin analytique (FarTerrain hors tuiles, rims des cartes, occlusion
  lointaine, macro des bakes) — à lire sur la table F6 des prochaines marches.
- **E1.3 — regionFieldsAt dédupliqué dans la boucle de cellules grass**
  (2026-09-11) : overload `materialWeightsAt(..., const RegionFields&)` ; la
  cellule échantillonne ses fields UNE fois (5 biomeBlended) pour les poids ET
  les scores d'espèces. Portée réelle : GrassSystem seul — les sites scatter
  pointés par l'audit étaient dans des boucles différentes (pas le même point).
  703/703, hash golden inchangé. Attendu : grassScatter (20,3 ms/chunk baseline)
  en baisse sensible sur cellules acceptées.
- **E2.1a — hystérésis de la tuile RC** (2026-09-11) : le trigger 16 m
  (`span × 0.10` codé en dur) devient le knob GI « GI tile rebake drift »
  (défaut 0,25 → 40 m, bornes 0,05-0,5, persisté via RcTuningForm §5).
  L'ancienne tuile continue de s'appliquer pendant le bake — le seul coût est
  un décalage du sol GI de N mètres. Attendu sur la marche baseline :
  rcTile 209 → ~84 rebakes (33,8 s → ~13,5 s). **Validation dev EN ATTENTE** :
  A/B en marchant (offset GI perceptible ? sinon pousser vers 0,3-0,4).
- **E1.4 — index de régions sur lattice 4096 m** (2026-09-11) :
  `TerrainBase::cellIndex` (cellule → indices ASCENDANTS des régions
  intersectantes ; ordre ascendant = ordre du blend, load-bearing pour la
  bit-exactitude de l'accumulation) ; `height()` et `regionAt()` passent au
  bucket O(1-4) au lieu du scan O(25) ; index vide ⇒ scan legacy (tests/outils
  inchangés) ; construit par `buildTerrainBase` et `publishBakedTiles` (base
  publiée immutable → jamais stale). Preuves : doctest 5×5 régions à rims
  souples dense indexé-vs-linéaire EXACT, 704/704, golden inchangé, hash banc
  tuile identique. Gain : facteur constant sur TOUT height()/regionAt en
  région — chemin golden compris (mesh, scatter, grass, collision, nav, sim).
- **E1.5 — sous-ensemble d'eau par chunk** (2026-09-11) :
  `terrain::waterBodiesInRect` (indices ASCENDANTS des corps dont la bbox
  touche le rect) + overloads `waterSurfaceAt`/`waterDepthAt`/
  `underLocalWater` sur sous-ensemble ; les bakes scatter (5 sites) et grass
  construisent le sous-ensemble une fois par chunk (rect ±8 m) au lieu de
  payer les ~158 tests bbox résidents (et les marches de segments des
  rivières à grande bbox) par candidat. Bit-exact : un corps exclu échoue son
  propre test bbox pour tout point du rect ; ordre relatif préservé. Preuves :
  doctest subset-vs-full dense EXACT, 705/705, golden inchangé, hash banc
  identique, smoke run 0 erreur. Attendu : vegScatter/grassScatter en baisse
  surtout près des réseaux de rivières.
- **E1.6 — probe de flow par chunk dans le mesher** (2026-09-11) :
  `terrain::flowMaskTouches(rect)` — un scan du sous-rect de masque (+1 texel
  de support bilinéaire) une fois par chunk ; les chunks sans flow (l'immense
  majorité) appellent `height()` direct au lieu de payer `regionAt` +
  `maskSample` par vertex dans `meshHeight`. Bit-exact : tous les texels de
  support < 0,5 ⇒ toute lecture bilinéaire < 0,5 ⇒ le gate ne tire jamais.
  Correction d'audit : le 9-tap ne frappait déjà QUE les vertex sur le canal
  (gate par vertex existant) — le gain réel est la suppression du lookup par
  vertex, pas du 9-tap massif supposé. Preuves : doctest identité (pente,
  région à flow partiel, contrôle positif « le gate tire bien sur le canal »),
  706/706, golden inchangé, hash banc identique, smoke 0 erreur.
- **E1.7 — impostors FarTerrain sur la demi-grille [VISUEL, A/B]**
  (2026-09-11) : les candidats d'arbres lointains (270k/bake, survivants ×5
  height() analytiques chacun) prennent hauteur bilinéaire + pente par
  différences centrales sur la demi-grille 35 m que le bake possède déjà —
  la bande d'impostors (±5,2 km) tient entière dans son span (±9 km).
  PAS bit-exact : placements décalés sub-texel à >1 km, les gates (mer,
  slope 0,3, treeline) basculent sur les cas limites. Toggle « Far impostors
  from grid » (panel Rendering, défaut ON, persisté LandscapeTuningForm) ;
  le flip re-bake immédiatement (état bakedFromGrid). Aussi : treeLine
  hoisté hors de la boucle candidats. 706/706, golden inchangé (système
  distinct du scatter), smoke 0 erreur. **VALIDATION VISUELLE DEV EN
  ATTENTE** : vue dégagée sur l'horizon, toggle A/B — la frange de forêt
  lointaine doit garder sa silhouette/densité.
- **E2.2 — hystérésis occlusion 8 → 24 m [knob]** (2026-09-11) :
  `ChunkOcclusion::rebuildDistance` (la constante 8 m devient un slider
  « Occlusion rebake drift » 8-64 m, panel Culling & debug, persisté
  LandscapeTuningForm). Les verdicts restent conservatifs PAR POSITION ; le
  drift ne fait que les vieillir — une crête franchie au-delà de
  l'hystérésis peut popper tard. Attendu : occlusionHorizon ÷3 en fréquence
  (442-848 runs/marche → ~150-280). 706/706, golden OK, smoke 0 erreur.
  **VALIDATION DEV** : marcher des lignes de crête, vérifier l'absence de
  pop-in ; sinon redescendre le slider.
- **E2.1b + E2.5a — settle des knobs (SettleTimer)** (2026-09-11) :
  `core::SettleTimer<T>` (débounceur générique, 0,4 s de calme) ; le tint GI
  et les knobs grass (splatUvScale/tint/rootAlbedo ×4) ne déclenchent plus
  leur rebake (tuile RC 65k texels / re-scatter des 49 chunks) qu'UNE fois
  par drag au lieu d'une par tick. 706/706, golden OK.
- **E2.1c — atterrissage RC sans marteau** (2026-09-11) :
  `rebuildTileGroups` ne rebinde que les groups référençant les textures de
  tuile (build par niveau, binding 8 + inject 8/9/12) au lieu de
  `appliedResolution = 0` (recréation de TOUS les volumes de cascades sur le
  main thread). Bonus visuel attendu : la radiance accumulée SURVIT à
  l'atterrissage — fini la re-convergence du GI à chaque pas de tuile de
  40 m. Risque : bind groups, deux backends — **VALIDATION DEV** : marcher
  en regardant le GI aux atterrissages (ligne F6 frame-max), vérifier
  l'absence de flash/reset. 706/706, golden OK.
- **E2.3 — scoping spatial du contentStamp** (2026-09-12) :
  `TerrainParams::contentEvents` (ring borné de 32 `{stamp, rect}`, poussé à
  CHAQUE bump — publish : rects publiés ET évincés ; bascule de mode : rect
  monde ; contrat documenté dans le header) +
  `terrain::contentTouchedSince(params, seen, rect)` (conservatif au
  débordement du ring via `completeFrom`). Consommateurs scopés :
  TerrainShadeMap (3 km), minimap (rect baké), pool map (le stamp fusionné
  bodies+content est séparé en deux lanes), refresh du sol de la sim
  (`simWindowIntersects`, fenêtre 512 m) et `invalidateOcclusion` (carré
  caméra du reach). FarTerrain/far-water restent sur le stamp brut (18 km —
  leur fix = coalescing, brique E2.3b à venir). Effet : un publish de tuile
  à 4 km ne rebake plus pool/minimap/shade/sim/occlusion. Preuves : doctest
  scoping + débordement conservatif, 707/707, golden inchangé, hash banc
  identique, smoke 0 erreur (publish breakdown intact).
- **E2.3b — coalescing des géants de 18 km** (2026-09-12) : FarTerrain et le
  far-water attendent **1 s de calme du contentStamp** avant leur rebake au
  stamp (les triggers stray/seed/mer/knobs restent immédiats) — une rafale de
  N publishes coûte UN bake de chaque au lieu de N (le far-water rescanne le
  cache disque à chaque collect : c'était N scans). Motif wall-clock inline
  (lastSeenStamp + quietSince), partagé entre les deux sites. Reste en
  backlog : le far-water incrémental (liste alimentée par les événements du
  streamer au lieu du rescan). 707/707, golden OK, smoke 0 erreur.
  Diagnostic du creux eau posé au passage : log « revealed CALM/CAP » à
  chaque révélation — au spawn : CALM à 2,4 s (proche du plafond 3 s).
- **E3.1 — le composant `render::HeightField`** (2026-09-12) : pyramide
  caméra-centrée 3 niveaux (L0 4 m/4 km, L1 16 m/8 km, L2 64 m/32 km),
  remplie sur workers (mailbox par niveau, origines snappées au lattice,
  stop-flag par ligne), publiée en snapshots immutables (contrat
  TerrainBase : swap sptr sur main, lectures lock-free). Politique de
  remplissage : sol couvert/story = `height()` exact (chemin baké rapide) ;
  sandbox non couvert = upsample bilinéaire du niveau plus grossier capturé —
  seul L2 paye la pile analytique. `snapshot.height()` retombe sur la
  fonction exacte hors de tout niveau (jamais faux, au pire lent).
  Invalidation par `contentTouchedSince` (rect du niveau) — **E3.2 (révisions
  de régions) rendue inutile par E2.3, absorbée**. Toggle maître « Shared
  height field » (persisté). Aucun consommateur converti (no-op visuel).
  Coûts mesurés au spawn : L0 1,86 s, L1 0,56 s, L2 0,89 s par fill.
  Preuves : 3 doctests (exact aux centres de texels, borne bilinéaire,
  fallback exact, sélection coarse, refill scopé par événement), 710/710,
  golden inchangé, smoke 0 erreur.
- **E3.3 — occlusion sur la grille partagée** (2026-09-12) : les rayons
  d'horizon lisent `heightCoarse(…, 16 m)` (L1 couvre tout le reach) quand un
  snapshot est fourni ; `Input.field` nul = chemin exact inchangé (doctest
  headless intact, toggle maître off). Direction conservative préservée : la
  grille lisse les pics vers le BAS → l'horizon ne peut que baisser → on
  dessine plus, jamais moins. Le gain frappe surtout HORS zone pré-bakée où
  chaque échantillon payait l'analytique (~20-45 ms/rebake mesurés à froid).
  710/710, golden OK, smoke 0 erreur. **VALIDATION DEV** : lignes de crête,
  A/B « Shared height field », pas de sur-cull attendu (l'inverse est
  géométriquement impossible).
- **E3.4 — mist + pool map + minimap sur la grille** (2026-09-12) :
  `MistMap::update`, `WaterSystem::update` et `MiniMapPanel::draw` prennent
  le snapshot en option (null = chemin exact — MapController/carte du monde
  et tests restent exacts) ; les bakes lisent `field->height()` (fallback
  interne du snapshot pour le non-couvert). Non-régression au smoke : la
  ligne « mist map baked » est identique (588.0 m). NB : le premier bake du
  boot part souvent avant le premier fill de la pyramide (course bénigne —
  chemin exact) ; les REBAKES en marche prennent la grille. Attendu : les
  avg « à froid » (mist 288→~10 ms, pool 172→~15 ms, minimap) s'effondrent
  hors zone pré-bakée. 710/710, golden OK, smoke 0 erreur. **VALIDATION
  DEV** : brume au fond des vallées + assombrissement des hauts-fonds +
  minimap, A/B « Shared height field ».
- **E3.5 — FarTerrain sur la grille** (2026-09-12) : la demi-grille 513²
  (263k échantillons sur 18 km, l'essentiel en analytique) lit
  `heightCoarse(…, 16 m)` (L1 où il couvre, L2 au-delà) ; les impostors
  E1.7 lisent la demi-grille et en héritent. Null = chemin exact. Au smoke :
  farTerrain 528 ms au spawn vs 875-985 avant (premier bake encore en course
  avec le premier fill). 710/710, golden OK. **VALIDATION DEV** : silhouettes
  d'horizon + frange de forêt, A/B « Shared height field ».
- **E3.7 — LA LIGHTMAP SUR LA GRILLE (le payoff de l'axe)** (2026-09-12) :
  les ~89 échantillons par texel (h0, marche solaire 24 pas, ciel 8×8)
  lisent la pyramide — h0/ciel au plus fin, marche solaire sur
  `heightCoarse(max(4, 0.03·t))` (empreinte qui grandit avec la distance :
  L0 près, L1/L2 loin). Texels 3 m et nombre de pas INCHANGÉS (tuning
  anti-banding). Le premier kick attend le premier snapshot (~2 s de boot)
  — sinon il partait en chemin exact pour 2 min. Log « terrain light map
  baked » ajouté (la carte était invisible). **Mesure : atterrissage ~10 s
  après le boot, contre JAMAIS en 25 km de session avant (bakes de
  131-250 s)** — la carte suit enfin le pas de soleil de ~8 s. Header
  corrigé (kSize²/kSpan au lieu du 512²/1,5 km périmé). 710/710, golden OK.
  **VALIDATION DEV** : pentes au couchant/levant — les fronts d'ombre
  longue doivent ramper sans banding (le scénario documenté du texel 3 m) ;
  A/B « Shared height field ».
- **E3.8 — normales RC à stencil large [EXPÉRIENCE, défaut OFF]**
  (2026-09-13) : checkbox « GI tile grid normals (exp) » (panel GI,
  persisté) — les normales de la tuile viennent d'un stencil ±2 texels sur
  une grille à apron (lisse inter-facettes, le remède candidat au banding
  mesuré des différences par facette) au lieu de 4 height() analytiques par
  texel (4/5 de l'échantillonnage de la tuile ; ON = rcTile ~÷4). Le flip
  re-bake immédiatement. À N'ADOPTER (défaut ON) qu'après validation du
  bounce au soleil rasant. 710/710, golden OK, smoke OK.
- **Banding GI résiduel — diagnostic dev (2026-09-13)** : un léger banding
  rare au soleil rasant, INSENSIBLE au toggle maître « Shared height field »
  ET au toggle grid normals, disparaît en éclairage classique sans GI →
  inhérent au chemin Radiance Cascades (antérieur au chantier, très allégé
  vs les débuts de RC ; candidats structurels : normales/albedo de tuile en
  8 bits, résolution angulaire des cascades). ACCEPTÉ par le dev — résiduel
  connu, hors chantier économie. Corollaire : grid normals ON/OFF
  indistinguables ⇒ E3.8 passe son A/B (adoption par défaut = décision dev).
- **E3.8 adoptée par défaut (décision dev 2026-09-13)** : grid normals
  ON/OFF indistinguables à l'A/B (le banding résiduel vient du chemin RC
  lui-même, voir diagnostic) → défaut ON (RcTuning + Form ; OFF = chemin
  analytique de référence). Mesure spawn : rcTile 283 ms vs 1204-1686.
  NB : un mods/render-tuning.toml sauvé avec l'ancienne valeur primerait
  (couches §5) — recocher + re-save le cas échéant.
- **E4.1 — navigator : mémo + index** (2026-09-13) : (a) mémo par requête
  du lazy-grid 1 m — chaque cellule payait le callback hauteur (pile
  complète, MAIN thread) ~9× (nœud + voisin de 8) ; valeurs identiques par
  pureté, ~÷9 d'évaluations (180k → ~20k pire cas) ; (b) `blocked()` passe
  d'un scan de toutes les boxes par voisin à un index par cellules de 16 m
  (construit dans setBlockingBoxes, une box s'enregistre dans chaque
  cellule touchée). Doctest : boxes à cheval sur les frontières de
  cellules + coordonnées négatives bloquent toujours. 711/711, golden OK,
  smoke 0 erreur.
- **E4.2 — VegetationCollision sur worker** (2026-09-13) : le
  `scatterProps` (~1400 height/chunk) quittait le MAIN thread — pattern
  TerrainCollision (§2.11) : le worker cuit la liste compacte de colliders
  (troncs/rochers/débris, probe « vegCollision »), le main ne fait que les
  `addStaticBox` Jolt (règle Phase-5 : le worker ne touche ni monde ni
  physique). Pureté du scatter ⇒ résultat identique ; chunk évincé en vol
  droppé à l'arrivée (gardes pending/chunks). Fallback synchrone sans
  JobSystem (tests headless). 711/711, golden OK, smoke 0 erreur.
  Validation dev : les troncs/rochers bloquent toujours en marchant.
- **E2.5b — tint de l'herbe sur lattice grossier** (2026-09-13) :
  `scatterGrass` payait un `regionShadingAt` (fbm3 « banni des hot
  paths » par son propre header) par coin de 0,6 m — 109² ≈ 11 880
  évals/chunk — pour un tint macro qui dérive sur ~700 m. Désormais un
  sous-lattice ~8 m (10² ≈ 100 évals) est bilerpé aux coins ;
  base/grassBlotch/grassZoneAt restent par coin (le raccord splat tient).
  Toggle `Coarse tint lattice` dans Grass → Scatter (re-scatter au flip,
  OFF = chemin exact de référence), persisté
  (`LandscapeTuningForm.grassCoarseTint`, défaut ON). Smoke au spawn :
  grassScatter 49× avg 18 ms vs 23-25 ms (−25 % — le tint n'était qu'une
  part du coût des coins, les brins dominent). Pas de golden grass : la
  validation est visuelle (cohérence de teinte herbe/sol sur les dérives
  longues, A/B au couchant).
- **E2.4 — pic main-thread du publish, ordonnée par la ventilation dev**
  (2026-09-13, logs d'une marche fraîche jusqu'après le lac interrompu) :
  mesures = evict 12-28 ms À CHAQUE publish, reconcile 0,7-16,7 ms,
  collision 0,1-0,2 ms, dedupe ≤0,6 ms (mais 28 ms une fois à 213 lacs
  résidents), republish ≤1,6 ms. Décisions :
  - **(c) LIVRÉE — régions partagées-immutables.** Le bucket « evict »
    était en réalité la copie profonde `next->regions =
    terrainBase->regions` (~25 régions × ~18 Mo) à chaque publish.
    `TerrainBase::regions` devient `vector<sptr<const TerrainRegion>>`
    (personne ne mute une région publiée : le sculpt passe par les
    HeightPatches, un re-bake remplace le handle) — la copie de publish
    coûte ~25 refcounts. **Confirmé en jeu : evict 0,0-0,1 ms partout**
    (session dev 18:36, « je n'ai pas eu de hard bake »). 711/711,
    golden OK.
  - **(a) SKIP mesurée** : collision destroy+recreate = 0,1-0,2 ms
    depuis E4.2 — le risque des updates incrémentales Jolt ne vaut
    rien.
  - **(d) SKIP mesurée** (0,1-0,6 ms typique) ; NB : peut piquer à
    ~28 ms au-delà de ~200 lacs résidents — à surveiller.
  - **(b) reconcile = le résiduel dominant** (11,9-33,3 ms sur les
    publishes multi-tuiles du build (c)) : le coût est le
    `terrain::height()` par cellule humide des masques de lacs frais
    (plancher 2 m intouchable). Pistes dessinées si le dev sent les
    pics : scan borné à l'intersection lac∩région (ne gagne que sur
    les lacs de bordure), ou déport worker post-publish (les lakes
    frais s'affichent 1-2 frames avant re-validation). Republish 11 ms
    une fois (rebuild WaterBodies à ~180 lacs) = même famille.
- **E4.3 — outil éditeur via streamer** (2026-09-13) : « Bake region
  here » appelait `bakeTile()` brut — 9 stage-1 recalculés inline à
  chaque clic, aucun cache, pas d'annulation. L'outil possède désormais
  son propre `TerrainBakeStreamer` (cache `terrain-cache/gen_<seed>_
  <taille>` — le répertoire encode ce que les noms de fichiers ne
  portent pas) : registry stage-1 partagé entre bakes voisins, 2e clic
  = lecture cache (.trg + sidecar eau, tuile identique par
  déterminisme), annulation shutdown et probes F6 hérités. Le code de
  bake ad hoc de l'outil est supprimé (§2.11).
- **E3.9 — clôture de l'axe** : note d'orientation ajoutée à RENDERING.md
  §4.1 (JobProbe + HeightField → ce doc). L'AXE E3 EST CLOS : lightmap
  ~10 s après boot (vs jamais), occlusion/mist/pool/minimap/farTerrain sur
  la grille, RC en expérience.
- **E3.6 — déjà couverte par E2.3** (trigger ShadeMap scopé ; son bake
  n'appelle pas height()).
- **E2.6 — SKIP vérifié** : le trigger arbres du FarTerrain se base sur une
  silhouette MESURÉE déterministe (mêmes params ⇒ même hauteur ⇒ pas de
  retrigger, seuil 0,5 m) ; un reseed retuné DOIT re-baker la frange
  (design documenté). L'item d'audit était faux.
- **E2.7 — REJETÉE dev** : pas de scatter-hold en vol — la vitesse
  spectateur n'existe pas en jeu ; le churn d'anneaux en vol est accepté.
- **E1.7 (validée dev 2026-09-11)** : la frange lointaine passe l'A/B — le
  toggle reste ON par défaut.
- **E1.1 — copie ProceduralControls : SKIP mesuré.** La « copie ~55 floats »
  par appel pèse ~220 octets de stack (<1 % d'un appel analytique) ; l'éviter
  demanderait un membre-référence (piège de lifetime) ou un cache d'état.
  Non rentable — décision : ne rien faire.

## Z1 — la génération et le chargement du sandbox (2026-10-08, chantier PAYSAGE)

Le dev : « le paysage apparaissait quasi instantanément, maintenant il
prend à nouveau du temps à se charger ». Mesuré avec les nouveaux
chronomètres (`Load: bootstrap …`, `Load: sandbox …`, `stage-1 (…) :
synthesis | borders+dimple | imprint+budget | fluvial | thermal | rounding |
fusion`, `synthesis … controls | per-texel | landHeight`, `master network
super (…) : analytic samples | flood+route`, et le bloc `cost:` de
`cooker landscape-report`) :

| Mesure (Release, cache de carte valide) | avant | après Z1 |
|---|---|---|
| reconstruction de scène au boot | 10,8 s | **3,0 s** |
| dont sonde de spawn (`probeSandboxSpawn`) | 7,7 s | 9 ms |
| lightmap après le boot | +13 s | +5 s |
| bake d'une carte 2×2, à froid | 25 s (stage-1 19,6) | **15 s (stage-1 12,5)** ; +5 s de phase B depuis le routage 8 m (chantier routage fin, PAYSAGE §7.8 2026-10-15 : hydrologie ~7 s à froid, horloge de phases au log) |
| dont imprint des fleuves (réseau maître) | 6,6 s | 1,7 s à froid, 0 à chaud |
| réseau maître plan-on, 25 super-cellules, à froid | 6,6 s | 2,5 s (parallèle), 1 ms (cache) |
| typage des POI (réseau plan-off, 4 super-cellules) | 0,8 s | 0,2 s / 2 ms |
| coût par appel : `worldSampleAt` / `planSampleAt` / `controls.at` / `biomeIdAt` / `macroHeightAnalytic` | — | 0,7 / 3,6 / 5,8 / 2,6 / 6,1 µs |

**Le coupable** : le réseau maître des fleuves (stage 0, `MasterNetwork`)
est une fonction pure de (paramètres, super-cellule de 24,6 km + apron
8 km = 321² échantillons de l'analytique) ; `masterRiversNear` sur un rect
de carte touche **25 super-cellules** (le rect + l'apron + l'anneau de
propriété des cours), soit 2,5 millions d'appels à `macroHeightAnalytic`
à 6 µs (le plan de POI en fait 3,6) = 6,6 s, recalculés **à chaque
chargement** (eau lointaine des cartes voisines non bakées, oracle
d'humidité de la sonde de spawn) et **à chaque bake** (l'imprint). La
régression 18 → 41 s du bake mesurée la veille était pour moitié mes
chaînes Debug tournant en parallèle (seul : 25 s), pour l'autre le coût
de l'analytique sous le plan.

**Les correctifs** :
- **cache disque des super-cellules** (`setMasterNetworkCacheDir`,
  `terrain-cache/<seed>/network_<sx>_<sz>_<clé>.bin`, format MNW1, clé =
  seed + `hashParams` monde/rythme/POI/macro + paramètres réseau) : écrit
  une fois, lu par le jeu (`setSandboxMode`), `pre-bake`, `bake-map` et
  `landscape-report` ; un cache périmé par un réglage du pupitre se
  recalcule tout seul (clé) ;
- **calcul parallèle des super-cellules manquantes** (`std::async` par
  cellule dans `masterRiversNear`) : 6,6 → 2,5 s à froid (la cellule la
  plus chère, 2,8 s, borne) ;
- la règle « pas de bump de version sans cache livré » (mémoire) : les
  cinq bumps du 6 octobre faisaient re-baker la carte au dev à chaque
  lancement — ce qu'il a vu.

**Reste à faire (noté, pas fait)** : `planSampleAt` coûte 3,6 µs des 5,8
de `controls.at` et jusqu'à 28 µs par échantillon près du départ (la
boucle des marches sans bbox) — à traiter en Z2 quand le plan passe aux
zones ; la synthèse lit deux fois `worldSampleAt` par texel
(`refineFloor` + `biomeIdAt`, ~0,6 s) ; en Debug : reconstruction de scène
50,5 → 7,9 s (sonde 43 s → 47 ms, ressources de rendu 7 s), lightmap à
+37 s (était +78) — le reste est le coût Debug lui-même.

**Addendum Z2 (2026-10-08)** : le mémo mémoire du réseau maître
(`masterNetworkFor`) comparait les structs de paramètres **octet par
octet, padding compris** (`memcmp` sur `ProceduralControlParams`, qui
contient des `bool` suivis de `f32`) : une copie fraîche sur la pile a
un padding indéterminé, donc le mémo ratait et recalculait une
super-cellule (0,2-3 s) à chaque typage de POI d'eau — invisible avec
le cache disque (lecture en ms), mais la suite headless, qui n'a pas de
cache disque, a tourné **2 h 17** sur cinq tests de 200 km. Le mémo est
clé sur le hash des paramètres (`networkFileKey`, zones incluses). Règle
retenue : **jamais de `memcmp` sur un struct de paramètres** — un hash
champ par champ (`hashParams`), toujours.


## Z3 — le test d'eau par candidat du scatter (2026-11-05, chantier PAYSAGE)

Le dev : « la génération des détails à l'approche d'une cellule avait été
rendue bien plus rapide ; où en est le code ? ». Mesuré d'abord, sur deux
instruments :

- la ligne `cpu bakes (window)` d'un boot scripté de 100 s en Release
  (`MEADOWS_BOOT=sandbox`), debout au spawn : **21,1 s de worker, dont
  vegScatter 841 × 10 ms = 8,4 s (40 %)**, waterSim 1448 × 3 ms, lightmap
  2 × 1,5 s, farTerrain 2 × 1,27 s, grassScatter 49 × 9 ms, terrainMesh
  3721 × < 0,5 ms, rcTile 1 × 9 ms. Contre la marche 4 d'ÉCONOMIE
  (vegScatter 3,5-3,9 ms/chunk) : **×2,7 par chunk**.
- le nouveau banc headless **`cooker scatter-bench <game> <mapX> <mapZ>
  <x> <z> [rayon chunks]`** : les (2r+1)² chunks autour du point sur la
  carte cuite, avec les paramètres du jeu (tranches, eau, table de
  biomes, lignes de mer/neige/arbres), chronométrés par règle et par
  phase via `ScatterTiming` (sonde nulle en jeu, zéro coût) — candidats,
  passés aux portes, acceptés, ms sol / eau / accept — plus le coût
  unitaire de chaque requête terrain (height 0,12 µs, normal 0,40,
  regionFieldsAt 0,21, materialWeightsAt 0,25, forestAt 0,24,
  grassZoneAt 0,05, underLocalWater 0,6 → 2,5 µs selon le nombre de corps
  du sous-ensemble).

**Le coupable** : sur l'anneau du jeu (29 × 29 chunks au spawn) le banc
donne 8,0 ms par chunk (médiane 5,4, max 22), dont **5,8 ms dans la
phase eau** — `underLocalWater` par candidat (2 978 candidats par chunk,
dont 1 225 cailloux et 1 024 plantes de masse) marche TOUS les segments
de chaque cours du sous-ensemble E1.5 (bbox de cours), soit 139 à 784
nœuds par cours publié ; depuis PAYSAGE (E9 : tous les cours publiés,
208 par carte, ruisseaux compris) la bbox d'un cours couvre bien plus de
chunks qu'en septembre et chaque appel coûte 1-2,5 µs. Les dédups
d'ÉCONOMIE (E1.2-E1.7, E2.x, E3, index de régions, sous-ensemble par
chunk) sont tous en place ; c'est le volume d'eau publiée qui a grandi
sous eux.

**La brique (bit-exacte)** : `WaterBodiesSubset` porte désormais les
**runs de segments** de chaque cours retenu — le segment i joint un run
quand sa bbox élargie de 1,4 × la plus grande demi-largeur de ses bouts
touche le rect ; un point du rect est plus loin que 1,4 × la
demi-largeur locale de tout autre segment, que le test du ruban rejette
de toute façon. Le parcours des runs (cours ascendants, segments
ascendants, bornes du cours testées d'abord) visite exactement les
segments que le parcours complet retient, dans le même ordre : même
`best`, bit-identique. Un parcours du cours par chunk (`waterBodiesInRect`)
au lieu d'un par candidat. Consommateurs : scatter et herbe (les deux
bâtissent le sous-ensemble par chunk) ; les requêtes complètes (nage,
FarTerrain, rendu) inchangées. Preuves : test « rect water subset is
bit-identical » étendu d'un méandre de 81 nœuds qui entre et sort du
rect (≥ 3 runs, jamais le cours entier, comparaison dense EXACTE) ;
golden scatter inchangé (`10031847806692189656`).

| Mesure | avant | après |
|---|---|---|
| banc, anneau 29 × 29 au spawn, ms/chunk (avg / médiane / max) | 8,0 / 5,4 / 22,2 | **2,35 / 2,34 / 4,0** |
| dont phase eau, ms/chunk | 5,8 | 0,3 |
| banc, 9 × 9 à (5125, 3830) | 5,0 | 2,3 |
| `underLocalWater`, µs/appel, 17 corps | 2,47 | 0,85 |
| boot 100 s, vegScatter 841 runs, avg | 10 ms | **4 ms** |
| boot 100 s, worker total (fenêtre de 33 s) | 21,1 s | 17,2 s |

**Ce qui reste par chunk (banc, après)** : sol 1,6 ms (height + normal
= 5 échantillons par candidat sur 2 978 candidats), accept 0,9 ms, eau
0,3 ms. Pistes, à mesurer avant : (1) les règles plante/masse tirent
1 465 candidats par chunk pour 0 à 5 acceptés — une borne EXACTE par
chunk (présence d'herbe nulle sur toute l'empreinte) sauterait la règle
sans toucher au golden ; (2) la normale par 4 hauteurs à 0,5 m : une
dérivée analytique de la base bicubique ne serait PAS bit-exacte (golden
à ré-épingler, décision dev) ; (3) grassScatter, désormais le job le
plus cher par chunk (13 ms au boot, 49 runs) : même banc à écrire sur sa
boucle de cellules ; (4) au boot : lightmap 2 × 1,7 s, farTerrain
2 × 1,2 s (dont le rejeu d'arbres sur 81 × 81 chunks), waterSim ~160 ms/s.

### Z3b — le plafond de présence d'herbe par chunk (2026-11-05)

La piste (1) de Z3, faite. Le poids d'herbe de la règle des matériaux est
`max(1 − rock − snow − sand − cliff, 0) × grassPresence`, donc
**grass ≤ grassPresence** ; et `regionFieldsAt` ne lit la présence que
dans les ids de biome du masque cuit autour de ses cinq points (le point
et la croix ±32 m, bilinéaire sur 4 texels, ou le texel le plus proche).
`terrain::grassPresenceCeiling(params, rect)` = le max de la table sur
les ids des texels du rect élargi de 32 m et d'un texel, sur toute
région qui intersecte le rect élargi (sur-ensemble de ce que `regionAt`
choisit point par point) ; le max de la table entière si un point peut
tomber hors des masques (biomeAt → id peint) ou si une carte peinte
existe. Chaque règle porte désormais son plancher d'herbe
(`ScatterRule::grassFloor` : plante et masse 0,55, buisson 0,5, les
accept lisent ce champ au lieu de leur littéral) ; `scatterProps` saute
une règle dont le plancher dépasse le plafond du chunk — aucun candidat
ne pouvait passer, et chaque candidat sème son propre rng : les autres
règles ne voient rien. Bit-exact par construction, golden scatter
inchangé (`10031847806692189656`), mêmes instances au banc (91 967 sur
l'anneau, 7 914 à (5125, 3830)). Les biomes de (0,0) sous 0,55 :
Aride 0,25, Toundra 0,4, Forêt dense 0,5 — **750 des 841 chunks de
l'anneau du spawn sautent les trois règles** (60 sur 81 à (5125, 3830)).
Banc : anneau 29 × 29 **2,35 → 1,27 ms/chunk** (médiane 1,16, max 2,9) ;
(5125, 3830) 2,28 → 1,45. Reste : les cailloux (1 225 candidats, 1,0 ms)
et les arbres/rochers (0,1).

### Z3c — la boucle d'herbe (2026-11-05)

Instrument : `cooker scatter-bench … --grass` (`GrassTiming` : lattice,
cellules, brins, tri, avec les comptes ; sonde nulle en jeu ; tuning du
record comme la scène le câble). Mesuré, anneau 29 × 29 au spawn :
**7,07 ms/chunk** (médiane 6,9, max 28,6 ; jeu 13 ms au boot sous
contention) = lattice de coins 2,93 (11 664 coins : height 0,12 µs +
zone + blotch + teinte) + cellules 2,54 (11 449 cellules de 0,6 m :
masque de patch pour toutes, puis fields/poids/eau pour les 51 % dans
un patch, 33 % poussent) + brins 1,18 (60 k candidats, 3 957 brins) +
tri 0,19. À (5125, 3830) : 6,25 ms (20 % de cellules poussent).

**Brique (bit-exacte) : la lattice de coins paresseuse.** Un coin est
échantillonné la première fois qu'une cellule qui pousse le demande —
fonction pure de sa position monde, donc la valeur de la lattice
complète quel que soit l'ordre ; les coins des cellules hors de tout
patch ne sont jamais payés. Mesuré : 6 190 coins sur 11 664 (53 %) ;
anneau **7,07 → 5,84 ms/chunk**, (5125, 3830) 6,25 → 5,08 ; golden
herbe inchangé (`8288326442141430962`), golden scatter inchangé.
Reste : la passe cellules (4,2 ms avec les coins paresseux : le masque
de patch sur toutes les cellules, 2 bruits ; fields + poids + eau sur
la moitié ; les coins), les brins 1,2 ms. Rien de bit-exact évident
au-delà : réduire le masque de patch ou les fields par cellule change
les valeurs — décision dev, pas une dédup.

### Z3d — le FarTerrain au boot : le rejeu d'arbres et la marche des segments (2026-11-05)

Instrument : chaque bake du FarTerrain imprime son recensement de
phases (`far terrain bake (<ring>): half-grid | vertices | trees
(chunks, candidats au sol, impostors) | total`). Mesuré au boot, anneau
intérieur (18 km, treeFar 5 200 m) : **1 190-1 270 ms par bake**, dont
le rejeu d'arbres sur 26 896 chunks (163²) et 566 727 candidats mis au
sol — chaque candidat testait l'eau DEUX fois (sonde à h et à h − 16 m)
sur **tous** les corps de la carte, marche complète des cours dont la
bbox le contient (le même défaut que le scatter en Z3, ×2 et sans
sous-ensemble).

**Briques (bit-exactes)** : (1) les deux sondes du rejeu passent par le
sous-ensemble du chunk (`waterBodiesInRect` ±8 m + runs de segments,
la recette E1.5 du scatter near) — un candidat vit dans son chunk, le
sous-ensemble est bit-identique au parcours complet ; (2) dans la
marche des segments elle-même (`riverSurfaceSegments`, toutes les
requêtes), chaque segment est rejeté par sa bbox élargie de 1,4 × sa
plus grande demi-largeur AVANT la projection (4 comparaisons contre un
produit scalaire, une division et une racine) — un point hors de cette
bbox est plus loin que 1,4 × toute demi-largeur du segment, que le test
de distance rejetait de toute façon. Preuves : test « rect water subset
is bit-identical » (le méandre) et golden géométrie d'eau inchangé.
Mesuré au boot : **farTerrain 1 267 → 172 ms (premier bake) et 1 189 →
472 ms (second, arbres 376 ms)**, moyenne 322 ms ; la passe sommets
(66 k sommets × 2 sondes complètes) 14-90 ms après le rejet par bbox.

### Z3e — la lightmap : le ciel ne dépend pas du soleil (2026-11-05)

Mesuré au boot : `terrainLightMap` **1 500-1 700 ms par bake, un bake
toutes les ~16 s** (le pas de soleil quantifié des cascades) — ~10 %
d'un worker en permanence, le poste « la carte court après le soleil »
de septembre (E3.7 avait ramené le bake de 131 s à ~1,5 s). Par texel :
~24 échantillons de marche vers le soleil + 64 d'ouverture du ciel (8
azimuts × 8 pas) ; or l'ouverture du ciel ne dépend que du sol.

**Brique (bit-exacte)** : un rebake déclenché par le seul pas de soleil
(le focus n'a pas quitté la moitié intérieure) garde le CENTRE du bake
précédent — chaque texel retombe au même point — et copie son canal G
(`lastPixels`, partagé immuable) au lieu de remarcher les 64
échantillons ; la réutilisation n'a lieu que si le snapshot de la
pyramide de hauteurs (`field`), le `contentStamp` et la graine sont
ceux du bake précédent (`Baked::fieldKey/contentStamp/seed`), sinon
bake complet. Seul effet de bord : la fenêtre de 3 km de la carte
n'est plus recentrée à chaque pas de soleil mais au seuil
`strayed` (kSpan × 0,25) comme avant pour le déplacement. Le log
imprime `in N ms, sky reused|baked`. Mesuré : **1 667 / 1 308 ms (ciel
cuit, les deux premiers bakes, tuiles en cours de pose) puis 318-352 ms
par pas de soleil (ciel réutilisé)** — −80 % sur le régime permanent.

| Boot 100 s au spawn, Release, fenêtre de 33 s | avant Z3 | Z3 | Z3b-e |
|---|---|---|---|
| worker total | 21,1 s | 17,2 s | **11,0 s** |
| vegScatter, 841 runs, avg | 10 ms | 4 ms | 2 ms |
| grassScatter, 49 runs, avg | 9 ms | 13 ms | 8 ms |
| farTerrain, 2 runs, avg | 1 267 ms | 1 189 ms | 322 ms |
| terrainLightMap, par pas de soleil | ~1 500 ms | ~1 500 ms | ~320 ms |

## Z4 — la cuisson d'une carte (2026-11-30, chantier BÂTI, coutures)

La règle de la ligne (docs/BATI.md) avait porté la cuisson d'une carte
de 21 s à environ 50 s : l'anneau des voisines et les quatre lignes en
plus. Mesure d'abord, sur (0,0), au journal de `cooker bake-map` (les
écarts entre lignes horodatées) :

| Poste, (0,0), Release, 20 cœurs | avant | après |
|---|---|---|
| stage-1 de la carte | 4,0 s | 1,5 s |
| passe de sol (A) | 2,2 s | 2,5 s |
| anneau : stage-1 large + 12 tranches | 14,4 s, après la passe de sol | 7,7 s, dont 3,4 s après la passe de sol |
| quatre lignes fines (en parallèle) | 14,1 s | 8,0 s |
| hydrologie de carte (dont percée) | 9,3 s (8,0) | 5,3 s (4,3) |
| chemins des villages | 9,3 s | 2,5 s |
| passe d'eau (C) et écriture | 3 s | 2 s |
| **total** | **51 s** | **26 s** |

Cinq briques, toutes **bit-exactes** : les quatre cartes recuites
((0,0), (0,−1), (1,0), (−1,−1)) sont identiques à l'octet près aux
caches v158 livrés, donc pas de bump. Les autres : 15,7 à 23 s (38 à
51 s avant).

1. **La synthèse du stage-1 par lignes en parallèle**
   (`core::parallelRows`, `engine/core/ParallelRows.hpp` : fils courts,
   deux cœurs laissés au jeu). Les trois boucles de `synthesizeMacro`
   (treillis de contrôles, plancher + biome + petit par texel, hauteur
   + côte) sont des fonctions pures de la position, les mémos des
   contrôles sont par fil. 2,9 s -> 0,5 s et 7,3 s -> 1,0 s (fenêtre
   large de l'anneau).
2. **L'anneau à côté du stage-1 et de la passe de sol**
   (`bakeRing`, lancé par `bakeGlobalStage1` dès que le sol du
   continent est là, attendu par `readMapLines`) : il ne lit ni l'un
   ni l'autre. Sans job system (tests) il reste sur le fil de la
   cuisson.
3. **Les chemins des villages, un par fil** (`routeVillagePaths`) :
   chaque lien est un A* indépendant sur un champ en lecture seule ;
   les chemins sortent dans le même ordre.
4. **L'aire drainée sans tri** (`routeFlowUnordered`) : l'hydrologie
   ne lit que les receveurs et l'aire, jamais l'ordre. L'aire d'une
   cellule est son nombre de cellules amont fois l'aire d'une maille ;
   quand ce produit est exact en flottant (aire de maille puissance de
   deux, moins de 2^24 cellules) la somme ne dépend pas de l'ordre de
   ses termes : on balaie par dépendance (compteur de donneurs) au lieu
   de trier 2,4 millions de cellules à chaque passe de percée. 0,45 s
   -> 0,04 s par passe. Hors de cette condition, c'est `routeFlow`.
   L'érosion garde `routeFlow` (elle lit l'ordre).
5. **Le tas de l'inondation** (`priorityFloodFill`) : un tas 4-aire de
   clés (niveau, cellule) tassées dans un entier qui s'ordonne comme la
   paire — mêmes sorties dans le même ordre. 0,45 s -> 0,34 s par passe
   sur une fenêtre de ligne. L'érosion passe par le même tas (gain non
   mesuré à part).

Mesuré et laissé : la percée s'arrête à une passe qui n'abaisse aucune
cellule (exact, 2 passes gagnées sur une ligne) ; l'hydrologie de carte
fait ses 16 passes parce que ~88 cuvettes au bord de la bande
verrouillée rabotent encore 80 à 200 cellules par passe — couper là
changerait le sol (bump). Restes, dans l'ordre : l'inondation refaite
entière à chaque passe de percée (0,34 s × 10 à 16 passes par ligne et
par carte), les 12 tranches de l'anneau (4 à 5 s), le plus long A* des
chemins (2,5 s).

## Chantier PERF (2026-12-17) — CPU

Protocole et relevés GPU : `docs/RENDERING.md` §4.5. Release, Vulkan,
1080p, `MEADOWS_BOOT=sandbox`.

Relevé de départ :

- **Thread principal** (ligne « cpu frame », commande `cpuperf`) : période
  16,7 ms (vsync), `update` 0,2 à 0,3 ms, `render` 3,7 à 4,4 ms
  (copyHizWater 1,3, ombres 0,8, eau 0,3 à 0,6). Le thread principal
  tient en 4 ms : un fil de rendu séparé ne rapporterait rien ici.
- **Workers sur la fenêtre de boot** : 21,2 s (waterSim 1 616 × 4 ms,
  cliffMasonry 289 × 18 ms, terrainLightMap 2 × 1,7 s, vegScatter
  841 × 4 ms, grassScatter 49 × 18 ms, farTerrain 2 × 410 ms).
- **Boot** : `scene rebuild` 7,07 s, dont `sandbox apply map world` 3,2 s
  et `render resources` 3,3 s.

### La pose des villages, un village par fil

`sandbox apply map world` passait 3,0 s dans `planVillageBuildings` : la
pose mesure l'emprise de chaque bâtiment tiré en le construisant entier
(`lotExtentOf`), l'un après l'autre. Un village ne lit que ses propres
tirages et son propre sol (`VillageLayout::taken` est à lui) : chaque
village est posé dans son plan, sur son fil (`core::parallelRows`, un
village par prise), et les plans sont réunis dans l'ordre des villages.
Même plan qu'en séquentiel, vérifié champ par champ sur la carte (0, 0)
(131 bâtiments, 91 rues). Le contrat de `LotBoxFn` le dit : fonction
pure, appelée de plusieurs fils.

| | avant | après |
|---|---|---|
| `sandbox apply map world` | 3 096 ms | 649 ms |
| `scene rebuild` | 7 070 ms | 4 147 ms |

`cooker bake-map` et `landscape-report` passent par la même fonction.

### Les étages de shader compilés, gardés sur disque

Une ligne `Load: renderer <système>` par système de rendu lent et
`Load: resources <étape>` découpent désormais `render resources`. Le
relevé : 2,28 s dans `renderer.create`, étalés sur dix systèmes, presque
tout en compilation GLSL -> SPIR-V (shaderc) refaite à chaque lancement
— le cache de pipelines persistant n'épargne que l'étape d'après.

`compileToSpv` garde chaque étage compilé dans `vulkan-spirv-cache/`, à
côté de `vulkan-pipeline-cache.bin` : un fichier par étage, nommé par le
hash de la source expansée, du type d'étage et de la version SPIR-V du
compilateur ; l'en-tête porte un second hash et la longueur, vérifiés
avant usage. Une retouche de shader change la clé (le rechargement à
chaud n'a rien à invalider) ; un lancement qui trouve tout sur disque
n'initialise jamais glslang. 93 fichiers, 1,1 Mo. Supprimer le dossier
suffit à tout recompiler (à faire après un changement de SDK Vulkan si
un doute naît : la clé ne voit que la version SPIR-V).

| | avant | premier lancement | suivants |
|---|---|---|---|
| `resources renderer` | 2 284 ms | 2 982 ms | 422 ms |
| `render resources` | 2 994 ms | 3 750 ms | 1 097 ms |
| `scene rebuild` | 4 103 ms | 5 286 ms | 2 184 ms |

Restes de `render resources` : scans de props et plantes 0,48 s (glTF +
images 1k décodés sur le fil principal), végétation 0,22 s, écorces et
pierre 0,17 s.

### Thread principal : le tri des candidats et les lanceurs d'ombre

Deux parcours refaits à chaque image, sortie inchangée :

- **Le tri « plus proche d'abord » des candidats du culling GPU**
  (`recordSceneCopyAndOcclusion`) était un `stable_sort` dont chaque
  comparaison recalculait deux distances. Les distances sont calculées
  une fois, puis triées par base sur leurs bits (un flottant positif
  s'ordonne comme ses bits) : linéaire et stable, donc le même ordre.
- **`VegetationSystem::drawDepth`** reparcourait toute la table des
  chunks pour chacune des variantes qui portent une ombre, test de
  frustum compris. Les chunks que la passe voit sont jugés une fois
  (`casterScratch`), les variantes parcourent cette liste : mêmes
  tracés, dans le même ordre.

| portée (ms, moyenne aux quatre spots) | avant | après |
|---|---|---|
| `copyHizWater` | 0,77 | 0,38 |
| `shadows` | 0,75 | 0,48 |
| `render` | 3,38 | 2,73 |

Essayé et retiré : donner aux candidats de la végétation un ordre
d'avant en arrière par chunk — le tri ci-dessus le faisait déjà, et la
végétation n'est pas limitée par ses pixels cachés (`mainVeg` garde
1,38 ms sur 2,2 quand `tree.frag` rejette tout : les deux tiers sont de
la géométrie, soit les rayons de LOD `highDetailRadius` /
`lowDetailRadius`).

### Les scans et les plantes, décodés côte à côte

`loadPropScans` et les quatre plantes texturées lisaient, décodaient et
décimaient leurs fichiers l'un après l'autre sur le fil principal (gltf,
trois ou quatre images 1k, trois décimations par objet). Les chemins sont
résolus d'abord, chaque objet est préparé sur son fil
(`core::parallelRows`, rien de partagé, aucun appel GPU), puis remis au
rendu dans l'ordre de la table : mêmes maillages, mêmes textures, même
ordre de création.

| étape | avant | après |
|---|---|---|
| `resources prop scans and plants` | 482 ms | 251 ms |
| `scene rebuild` (second lancement) | 2,18 s | 1,96 s |

Ce qui reste du poste est la remise au rendu (tampons, textures, mips).
Mesuré au passage : les soumissions bloquantes du backend Vulkan
(`immediateSubmit`) ne pèsent que ~30 ms sur tout le chargement des
ressources — les regrouper ne vaut pas le risque.

### Cuisson de carte : le routage des chemins, mesuré et laissé

Référence de la carte (0, 0) en dossier isolé : 31,1 s, dont 11,4 s pour
les chemins (villages 6,0 s, hameaux 5,4 s). Relevé dans `routeCells` :
la recherche A* fait 90 % du temps (9,2 s pour 32 recherches, 26 millions
d'états ouverts), le reflux de l'heuristique 1,1 s, les codes de
mouvement 0,07 s. Deux pistes fermées :

- **Chercher les liaisons en parallèle** : chaque liaison lit les chemins
  déjà posés (`Laid`, prix du chemin partagé, écart aux tracés) — la
  sortie en dépend, l'ordre est la donnée. Fermée tant que la cuisson
  doit rester identique.
- **Regrouper `best` / `held` / `parent` en un seul enregistrement par
  état** (une ligne de cache au lieu de trois) : essayé, sortie
  identique, aucun gain (village 6,00 s, hameaux 5,56 s). Retiré.

Le levier restant est le nombre d'états ouverts (heuristique plus serrée,
recherche bidirectionnelle) : il change l'ordre des égalités, donc les
tracés — à ouvrir avec un bump de version et un cache livré, pas ici.

### L'envoi de la carte de simulation d'eau

`water` est le premier poste du fil principal hors tracés (0,4 à 0,7 ms
par image selon le spot). Relevé dans `uploadSimTextures`, par envoi (un
toutes les deux images environ) : assemblage de la carte 0,26 ms, texture
0,38 ms, groupe 0,002 ms, maillage 0,08 ms.

- L'assemblage allouait et remettait à zéro 1 Mo à chaque envoi : le
  tampon est gardé d'un envoi à l'autre (`simMapScratch`), 0,26 → 0,12 ms.
- La conversion f32 → demi-flottant n'est pas le coût de la texture : une
  conversion directe, vérifiée égale à `glm::packHalf1x16` sur les 2³²
  flottants, n'a rien changé (0,38 → 0,42 ms). Retirée. Le coût est la
  création de l'image et de son staging à chaque envoi.

### La carte d'eau préparée par le worker, réécrite en place

La sim reste sur le CPU : son état est relu à chaque tick par les
requêtes de gameplay, le cache de session, la porte de stabilisation et
le maillage, et le pas de simulation ne fait que 1,2 ms des 2,7 ms d'un
tick (l'extraction fait le reste). Un noyau en compute demanderait une
relecture par tick et un second noyau à tenir d'accord avec celui des
tests. Ce qui pesait sur l'image était l'envoi, traité ici :

- **`extractSnapshot` écrit la carte au format du GPU**
  (`WaterSimSnapshot::gpuMap`, demi-flottants RGBA) pendant qu'il publie
  les cellules mouillées. Le fil principal n'assemble plus rien et ne
  convertit plus rien.
- **`TextureDesc::pixelsAreHalf`** : une texture R16F / RGBA16F peut
  recevoir ses pixels déjà en demi-flottants (GL : `GL_HALF_FLOAT`,
  Vulkan : copie directe).
- **`rhi::Device::updateTexture`** réécrit le niveau de base d'une
  texture 2D à un seul mip. GL 4.6 : `glTextureSubImage2D`. Vulkan : la
  voie d'envoi de l'image en cours (`recordImageUpload`), ordonnée après
  les lectures de l'image précédente et avant celles de l'image en cours,
  comme les tampons. Hors de cette voie il répond faux et l'appelant
  recrée la texture. Une texture demi-flottant n'est toujours pas *créée*
  par cette voie : la chaîne compute asynchrone en lit (tuile de terrain
  du GI) sans attendre la voie d'envoi.

Retiré : `simMapScratch` (le tampon d'assemblage du commit précédent,
devenu sans objet).

| portée (ms par image, avg aux quatre spots) | avant | après |
|---|---|---|
| `water` | 0,62 à 0,68 | 0,11 à 0,27 |
| `render` | 2,75 à 2,89 | 2,16 à 2,47 |

Non vérifié : la validation de synchronisation Vulkan
(`MEADOWS_VK_SYNC_VALIDATION`, build Debug seulement) n'a pas été
passée sur ce chemin.

### Le tick de la sim d'eau sur son worker

Un tick coûtait 2,7 ms (pas 1,22 ms, extraction 1,48 ms). Limiter le pas
aux zones mouillées n'est pas possible à sortie égale : la pluie nette
s'ajoute à chaque cellule à chaque sous-pas, toutes sont actives.

- **Le pas, quatre cellules à la fois** (`pipesRowSse2`, `depthRowSse2`,
  SSE2, rangées intérieures ; les bords et les autres cibles gardent la
  boucle scalaire). Chaque voie fait les opérations du noyau scalaire dans
  son ordre, et chaque min / max a l'ordre d'opérandes qui rend ce que
  `glm::min` / `glm::max` rendent à égalité. Vérifié par un build qui
  faisait les deux à chaque tick et comparait les cinq plans octet par
  octet : 0 tick différent sur 1 800, téléportation comprise.
- **L'extraction** garde ses trois tables de slots d'un tick à l'autre
  (par fil) et réserve au maillage la place du tick précédent.

| par tick (ms) | avant | après |
|---|---|---|
| pas (1,75 sous-pas) | 1,22 | 0,56 |
| extraction | 1,48 | 1,35 |

Ce qui reste de l'extraction : cinq plans neufs par instantané (un
instantané est immuable et partagé, ses tampons ne se réutilisent pas
sans une réserve d'instantanés) et les trois passes par cellule.

### L'anneau se remplit au rythme des workers, plus à deux chunks par image

Avant de mettre les dérivés par chunk sur disque, mesure du remplissage
réel de l'anneau de végétation au boot (`vegload` toutes les 0,5 s) :
115 chunks par seconde, soit exactement 2 par image, 7,5 s pour les 805
chunks. Le calcul n'était pas la limite (un semis = 4 ms, 19 workers
libres) : c'était le budget fixe par image (`kMaxUploadsPerFrame = 2`).
Un cache disque des semis n'aurait rien changé à ce délai.

Règle générale, dans `core::ChunkStreamer` :

- **Requêtes** : `requestBudget(floor)` = le plancher de la petite
  machine, ou la moitié des workers (plafond 16). Une requête occupe un
  worker le temps de son calcul : le nombre qui n'affame personne est une
  part des workers, pas une constante.
- **Envois** : au temps (`kUploadMsBudget` = 0,5 ms par système et par
  image, un envoi passe toujours), le nombre (`kUploadCountCap` = 16) ne
  borne qu'une rafale de petits envois.

Appliquée à la végétation, aux falaises et à l'herbe ; le terrain garde
ses budgets propres (il avait déjà un plafond en temps et un régime de
voile). Retiré : `kMaxUploadsPerFrame` / `kMaxRequestsPerFrame` de
`VegetationSystem` et `GrassSystem`, `kCliffUploadsPerFrame` /
`kCliffRequestsPerFrame`.

| | avant | après |
|---|---|---|
| anneau complet au boot | 7,5 s après la publication | < 3,5 s (plein au premier relevé) |
| anneau complet après téléportation | ~7,3 s | 1,8 s |
| portée `veg` pendant le remplissage (avg/max) | — | 0,28 / 0,95 ms |

### La lightmap du terrain, rangées côte à côte

Le seul dérivé dont le délai était du calcul : un job d'un seul fil de
1,9 s (1 024² texels, ~89 lectures du sol chacun), relancé au boot et à
chaque téléportation — la carte d'ombre et d'ouverture du ciel restait
celle de l'ancien endroit pendant deux secondes. Un texel lit le sol et
n'écrit que ses cellules : les rangées des deux passes (`bakeTexel`, le
retour de soleil) passent par `core::parallelRows`. Vérifié par un build
qui refaisait le bake en séquentiel et comparait les pixels : identiques
aux trois bakes du relevé.

| bake (ms) | avant | après |
|---|---|---|
| au boot (workers chargés) | 1 897 | 596 |
| après téléportation | 2 010 | 477 |
| au calme (pas de soleil) | ~1 500 | 167 |

**Les dérivés par chunk sur disque : non construits, et pourquoi.** Le
remplissage de l'anneau était borné par un budget par image, pas par le
calcul (brique précédente) ; la lightmap dépend de la direction du soleil
et de l'endroit, un cache ne la servirait qu'au même point à la même
heure. Ce qui reste aux workers (semis 4 ms, falaises 17 ms, herbe 21 ms
par chunk) tient dans le débit de requêtes. Sur cette machine un cache
disque n'aurait rien d'observable à gagner et porterait le risque d'un
semis périmé après une retouche de réglage ; il redevient pertinent sur
une machine à quatre cœurs, à rouvrir avec le MacBook Air.

### Le percement des lacs ne ré-inonde plus la fenêtre à chaque passe

`pierceLakeOutlets` fait jusqu'à 16 passes ; chacune refaisait le
remplissage complet de la fenêtre (`priorityFloodFill` : 0,19 s sur les
1 281² de la carte, 0,3 s par ligne, 1,9 s sur les 4 097² du continent)
alors qu'une passe n'abaisse que ~1 400 cellules.

Le remplissage est l'unique solution de
`filled[p] = max(height[p], min des voisins(filled) + eps[p])` ; une
entaille ne peut que l'abaisser. `priorityFloodLower` part des cellules
entaillées, propage la baisse du plus bas au plus haut et s'arrête là où
une cellule garde son niveau : les mêmes octets que le remplissage
complet. La boucle garde le remplissage d'une passe à l'autre et ne
ré-inonde que si une cellule a été relevée (jamais observé).

Vérifié par un build qui faisait les deux à chaque passe et comparait les
tableaux : 70 passes sur 70 identiques (continent, quatre lignes, fenêtre
de la carte) ; les 11 fichiers de la carte (0, 0) inchangés, cache de
continent vide ou plein.

| | avant | après |
|---|---|---|
| percement de la fenêtre de carte | 3,68 s | 1,36 s |
| quatre lignes fines | 7,1 s | 3,1 s |
| carte (0, 0), continent en cache | 30,5 s | 25,0 s |
| sol du continent | 106 s | 75,5 s |

Ce qui reste d'une passe : la copie du sol de début de passe, l'étiquetage
des bassins et le routage paresseux (0,16 s sur le continent).

### Un réseau maître demandé à plusieurs n'est fait qu'une fois

Sur un continent à froid, le journal comptait 98 « master network super »
pour 27 fichiers écrits : les workers de la synthèse demandent la même
super-cellule ensemble, tous manquaient le mémo et tous la calculaient
(~1 s chacun), jusqu'à 21 fois pour (0, 0). Le mémo inscrit maintenant
l'entrée dès que le premier appelant part la faire
(`std::shared_future`) ; les suivants l'attendent.

| continent à froid | avant | après |
|---|---|---|
| réseaux calculés | 98 | 27 |
| temps de cœur des réseaux | ~98 s | ~27 s |
| « controls » de la synthèse | 5,83 s | 4,45 s |
| sol du continent | 75,5 s | 74,5 s |

Le gain d'horloge est faible sur 20 fils (les doublons tournaient en
parallèle) ; sur quatre cœurs ce sont ~70 s de calcul en moins. Sorties
identiques (11 fichiers de la carte inchangés).

**Ce qui reste du sol du continent (74,5 s)** : érosion fluviale 36,4 s,
synthèse 12,2 s, quatre passes de « neck breach » 8,4 s, percement 6 s,
imprint 5,4 s. **De la carte (25 s)** : tracé des chemins 11,4 s (villages
5,9 s, hameaux 5,4 s dont deux recherches de 1,6 s), anneau 6,7 s, sols
des tranches 3,2 s, gravure et écriture 2,5 s, hydrologie 2,4 s.

**Tracé des chemins en parallèle, écarté par la mesure.** Relevé de chaque
liaison (fenêtre lue, boîte du chemin posé, temps) : les neuf liaisons de
village ont des fenêtres de 4 à 6 km (marge de 1 500 m) sur une carte de
8 km, et huit sur neuf lisent des cellules que la liaison précédente vient
de poser. Une exécution spéculative validée par « rien de posé dans ma
fenêtre » serait rejouée presque à chaque fois ; valider plus fin ne tient
pas, l'heuristique de la recherche étant une inondation de toute la
fenêtre. Le coût par relaxation est déjà de ~22 ns.

**La cuisson en graphe d'étages, bornée par la même mesure.** Le tracé des
chemins est le dernier calcul avant la gravure : toute retouche en amont
(eau, relief) le rejoue, soit 14 à 16 s sur 25 quoi qu'on mette en cache.
Un cache de l'état « avant chemins » ne servirait que les retouches de
réglages de chemins (25 -> 14 s) et demande d'écrire sur disque cinq
familles de structures avec une clé par étage, dont l'oubli d'un champ
donne une carte fausse sans bruit. Non construit ; à décider si
l'itération sur les chemins devient fréquente.

### Le remplissage porté du percement jusqu'aux méandres

Les quatre passes de « neck breach » qui suivent le percement refaisaient
chacune le remplissage complet (1,9 s des 2,1 s d'une passe sur le
continent, 0,4 s par passe sur une fenêtre de 8 m même sans candidat).
`CarriedFill` (Hydrology.cpp) porte le remplissage d'une lecture à la
suivante, du percement aux méandres : il compare le sol à celui de sa
dernière lecture, abaisse le remplissage depuis les cellules entaillées
(`priorityFloodLower`), ré-inonde si une cellule a été relevée. Le
percement y lit aussi son sol de début de passe (une copie de moins).

Vérifié comme le percement : 87 lectures sur 87 identiques à un
remplissage complet (81 incrémentales), 11 fichiers inchangés.

| | avant | après |
|---|---|---|
| passe de méandres, continent | 2,1 s | 0,28 s |
| percement + méandres de la fenêtre de carte | 1,36 s | 0,92 s |
| quatre lignes fines | 3,1 s | 2,1 s |
| carte (0, 0), continent en cache | 25,0 s | 23,6 s |
| sol du continent | 74,5 s | 67,1 s |

Depuis le début de la série : carte 30,5 -> 23,6 s, continent 106 ->
67,1 s, mêmes octets.

### SIMD exact et recherche des chemins : fermés par la mesure

**Génération compilée en AVX2** (`/arch:AVX2` sur tout le build, essai
non gardé) : les 11 fichiers de la carte sont identiques, la cuisson
passe de 23,6 à 24,0 s — le bruit. Le compilateur ne vectorise rien de
ce qui pèse (tas, parcours de graphes, `dmath` scalaire). Un SIMD écrit
à la main ne viserait que la synthèse : ~2,3 s des 24 d'une carte,
12,2 s des 67 d'un continent cuit une fois par graine. Non engagé.

**Recherche des chemins** (`routeCells`), instrumentée sur la carte
(0, 0) : 32 appels, 11,5 s dont codes de mouvement 0,07 s, inondation
arrière (l'heuristique) 1,15 s, recherche 9,3 s. La recherche ouvre
26 M d'états, soit ~416 M de mouvements évalués à ~22 ns : le coût est
le prix d'un mouvement, pas la mémoire. Essai : les tableaux par état
(`best`, `held`, `parent`, code) réunis en un enregistrement de 16
octets — 9,30 -> 9,15 s, sorties identiques, non gardé. Le coût d'un
chemin vaut 4 à 8 fois l'heuristique de son départ (virages, épingles,
pente tenue) : la recherche ouvre la moitié des états de la fenêtre.
Une heuristique plus serrée changerait l'ordre d'ouverture, donc les
tracés (la pente tenue dépend du chemin d'arrivée) : c'est une décision
de contenu, pas une optimisation à sortie identique.
