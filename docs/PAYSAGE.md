# PAYSAGE — terrain, eau, sol, végétation, chemins et sites : la référence

> **Ce que c'est.** L'état présent du paysage généré : comment une carte est
> fabriquée, comment le jeu la lit, les décisions avec leur raison, les leçons
> qui évitent de refaire une erreur, et le travail ouvert. À lire avant de
> toucher `engine/terrain/`, `world/terrain/`, `game/MapBaker`,
> `game/TerrainBakeStreamer`, `game/scenes/SandboxWorldController`,
> `engine/rock/` ou les systèmes Terrain, Water, Vegetation, Grass, Tree et
> FarTerrain de `engine/render/landscape/`.
>
> **Journal complet : `docs/archive/PAYSAGE-JOURNAL.md`** (essais, mesures
> brique par brique, avis du dev, d'octobre à décembre 2026). Les coutures
> entre cartes, les hameaux et les chemins ont leur journal dans
> `docs/archive/BATI-JOURNAL.md`.
>
> **Les numéros de section sont stables** : le code les cite. Réécrire sur place,
> ne jamais renuméroter. En cas de désaccord, le code gagne : les en-têtes de
> `engine/terrain/generation/` portent les contrats et la raison des réglages.

Documents voisins :

| Sujet | Où |
|---|---|
| Types de points d'intérêt, règles de répartition, règle du triangle | `docs/POI-CATALOGUE.md` |
| Même graine, même monde sur toute plateforme | `docs/DETERMINISM.md` |
| Bâtiments, villages bâtis | `docs/BATI.md` |
| Donjons et leur pose sur la carte | `docs/DUNGEON-GEN.md` |
| Rendu, distances de vue, budgets GPU | `docs/RENDERING.md` §4 |
| Coûts CPU, journal des gains de cuisson | `docs/archive/chantiers/CPU-PERF.md` |
| Magie de l'eau, de la terre, du feu | `docs/CHANTIER-ESPRITS.md`, `docs/FIRE-RENDER.md` |
| Cartes vues par un joueur ou un moddeur | `userdoc/maps.md` |

## La génération en une page

Tout est calculé sur le CPU, sans moteur de rendu, en fonction pure de la graine et des
réglages. Les espaces de noms sont `render::terraingen` (génération) et `game`
(orchestration, cache).

| # | Étape | Ce qu'elle décide | Fichiers |
|---|---|---|---|
| 1 | **Couche monde** | continents et océan, altitude de base (étages), ceintures de massif, climat | `WorldLayer` |
| 2 | **Zones** | mosaïque de lieux de 512 m : archétype, palier, grammaire du relief, murs et portes | `ZonePlan`, table `ZoneArchetypeForm` |
| 3 | **Plan de points d'intérêt** | grands, moyens, petits, et les marches qui les relient | `PoiPlan` |
| 4 | **Contrôles et macro** | les trois couches réunies en champs, puis en hauteur ; bordures de carte | `TerrainGen`, `MapGrid` |
| 5 | **Réseau maître** | les grands cours d'eau d'un continent, avec leur vraie aire drainée | `MasterNetwork` |
| 6 | **Sol du continent** | macro + empreinte des fleuves + érosion fluviale et thermique + percement des cuvettes, une fois par continent, à 16 m | `ContinentGround`, `FluvialErosion`, `ThermalErosion`, `Hydrology` |
| 7 | **Stage-1 de la carte** | les champs de contrôle de la carte ; le sol est découpé dans celui du continent | `TileBake` (`bakeTileStage1`) |
| 8 | **Phase A : sol fin** | chaque tranche à 2 m, sans eau : suréchantillonnage, érosion fine, relief | `TileBake` (`bakeSliceGround`), `Finalize`, `FineErosion` |
| 9 | **Anneau et lignes** | le sol fin des voisines au bord, puis ce qui traverse chaque ligne de carte (portes, lacs) | `MapLine`, `game/MapBaker` |
| 10 | **Phase B : hydrologie** | percement, lacs, cours, profils d'eau, puis villages, chemins, hameaux, gués | `Hydrology`, `MapHydrology`, `Settlements`, `RouteField`, `PathTrace`, `PathNetwork` |
| 11 | **Phase C : creusement** | percement, entailles des portes, terrasses, bancs des chemins, lits, fonds de lac, masques | `TileBake` (`bakeSliceWater`), `Finalize`, `PathCarve` |
| 12 | **Publication** | tranches, vue d'ensemble, sites, manifeste | `game/MapBaker` |

Sauf mention, ces fichiers sont dans `engine/terrain/generation/`. L'ordre est celui de
`game::bakeMap`. `bakeSoloTile` est la même suite sur une carte d'une tranche, pour les
tests : **une étape ajoutée d'un côté l'est de l'autre**.

Ensuite, sans recuisson, à l'entrée sur la carte : les bâtiments (`VillageLots`), les
donjons (`DungeonSites`), puis en continu la végétation, la roche et la simulation
d'eau.

## 1. Le monde tel qu'il est construit

### 1.1 Le monde : des continents, un graphe de cartes, une ligne entre deux

**Échelle.**

| Quoi | Taille | Constante |
|---|---|---|
| Tranche | 4 096 m | `TileBakeParams::tileSize` |
| Carte | 2 × 2 tranches = 8 192 m | `game::kMapTilesPerSide` |
| Super-cellule = un continent | 49 152 m = 6 × 6 cartes | `MasterNetworkParams::superRegionSize` |
| Continent | environ 38 km de large au plus, océan entre | `WorldLayerParams::continentRadius` |
| Zone | 512 m | `ZoneParams::cellSize` |
| Niveau de la mer | 21 m | `kDefaultSeaLevel` |

- Le treillis des continents est décalé de −16 384 m (`superOrigin`, égal à
  `continentLatticeOrigin`) : la carte (0,0) est près du centre du continent (0,0). Une
  cellule sur cinq est vide, celle du départ jamais.
- **Aucune terre n'approche une ligne de super-cellule.** Toute source appartient donc à
  un seul continent et tout cours finit dans sa fenêtre.
- **Le départ n'a pas de règle de paysage.** La terre y est garantie par la géométrie du
  treillis, le reste est le monde tel quel. Les règles propres au départ (plaine
  aplatie, climat forcé) ont toutes été retirées : elles créaient des défauts qui
  n'existaient que là.
- **Style d'une ligne de carte** (`MapEdgeStyle`, lu sur la couche monde le long du
  segment) : `Sea` si l'océan domine, `Ridges` sur un massif, sinon `Open` — le paysage
  continue. Une ligne `Ridges` passe par une rangée de zones jamais plus basses que
  leurs voisines (le **rempart**) : sans lui, un fleuve suit la gouttière entre la
  chaîne et un mur de zone.

**La règle des lignes** (`TileBakeParams::lineLocks`). Ce qui traverse une ligne se
décide au-dessus des cartes, une fois, sur des données que les deux voisines partagent.
Une carte raffine son intérieur, elle ne déplace pas une traversée.

- Chaque carte cuit aussi le sol fin des 12 tranches voisines qui la touchent
  (l'**anneau**) : au bit près le sol que la voisine cuira, à condition d'utiliser le
  champ de drainage de la carte propriétaire.
- Elle lit ses quatre lignes sur ce sol (`computeFineMapLine`) : des **portes**
  (`LineGate` : un cours traverse, à une place, un niveau et une largeur) et des **lacs
  de ligne**, tenus au même niveau des deux côtés.
- À moins de `overlapMargin` (64 m) d'une ligne, rien d'autre ne creuse ; au-delà le
  verrou s'efface. Chaque porte ouvre une entaille identique des deux côtés
  (`GateStamp`), et le cours est tiré dessus.
- **Une carte ne lit jamais la cuisson de sa voisine.** Cela a été essayé : le résultat
  dépendait de l'ordre de cuisson et les coutures s'aggravaient.

**En jeu.**

- `SandboxWorldController` tient la carte active ; `applyMap` est la transaction
  d'échange. Le passage est automatique à 8 m au-delà de la ligne. Les tranches chargées
  sont gardées, voisine comprise : elle est lue avant la ligne.
- `TerrainBakeStreamer` lit les tranches cuites, sinon lance **une** cuisson de fond
  pour tout le processus. La carte voisine se prépare à l'approche.
- **Une nouvelle partie dans un autre monde fait d'abord créer le personnage**, dans le
  monde qui est derrière le menu, pendant que le nouveau se cuit en fond (`WorldAhead`,
  `TerrainBakeStreamer::bakeAhead`). La scène est reconstruite quand le joueur a fini ;
  le voile n'attend que le reste de la cuisson. Deux mondes se fabriquent donc à la fois :
  réseaux et continents vont chacun dans le dossier de leur graine
  (`setMasterNetworkCacheDirs`). Depuis un intérieur, ou sans base de personnage, l'ordre
  est l'ancien : le monde, puis le créateur.
- Une carte absente du cache se cuit derrière un voile, qui se lève sur une carte
  complète (`takeMapLanded`), jamais sur un sol sans chemins ni bâtisses.
- Une tranche illisible fait recuire la carte (`kMapBakeAttempts`), puis la vue
  d'ensemble la remplace.
- Départ : `render::probeMapSpawn`, des anneaux depuis le centre ; un pré tempéré bas, à
  défaut l'endroit sec le plus doux.
- Lua et console : `travelToMap(mx, mz, x, z)`, `map`. `base/passes.toml` ne contient
  plus de col posé.
- La sauvegarde retient la carte active, la graine, les versions des générateurs et la
  clé de cuisson (`docs/ARCHITECTURE.md` §6). La graine se choisit à la nouvelle partie ;
  `MEADOWS_SEED` et la console (`newworld`, `where`) la donnent aux essais.
- Le voile ne s'ouvre pas tant qu'une carte se cuit : la sécurité de deux minutes ne
  compte que le temps sans travail (`WarmupController`).
- Export : `cooker bake-map --export-plugin` ou « Accept map -> records ». La carte
  devient un `WorldspaceForm` et des records ordinaires, retouchables par leur GUID.

### 1.2 Lire le sol en jeu : une seule fonction

```
hauteur = régions cuites à 2 m (bicubique + détail, fondues par poids de bord)
          sinon le sol de repli
          + retouches de sculpt (.ter)            toujours le dernier terme
sol de repli = vue d'ensemble de la carte (64 m), puis celles des voisines,
               puis le survol du continent, puis la macro analytique
```

- `terrain::height(TerrainParams, x, z)` est lue par tout le monde : maillage,
  collision, semis, lumière, horizon, simulation d'eau. Le repli a une seule
  implémentation, `sandboxFallbackHeight`.
- `TerrainParams` porte des couches partagées et immuables : `patches`, `base`,
  `sandbox`, `biomes`, `water`, `paths`. On publie une nouvelle instance, on ne modifie
  jamais celle qui est lue par un worker.
- `contentStamp` et `contentEvents` disent ce qui a changé et où : un consommateur borné
  ne refait que son rectangle.
- Bicubique obligatoire : le bilinéaire facette les normales.
- `terrain::meshHeight` est la hauteur d'un sommet de maillage : aux LOD grossiers elle
  reste sous l'eau qu'elle touche.
- Retoucher un terrain : un `TerrainPatchForm` et son `.ter` par chunk de 64 m ; des
  champs de `TerrainRegionForm` ou `WaterBodyForm` ; ou l'asset entier par GUID. Un sol
  façonné à la main (`terrain::handShaped`) ne reçoit pas de roche.

### 1.3 Le pipeline de cuisson d'une carte

**Avant la carte, une fois par continent.**

- *Réseau maître* (128 m, 513² avec sa marge) : écoulement sur la macro mise en forme
  par les bordures. Chaque nœud porte `area` et `qArea` (l'aire pondérée par la pluie et
  la neige), que lisent toutes les lois de largeur et de rang. Cache
  `network_<sx>_<sz>_<clé>.bin`.
- *Sol du continent* (16 m, 4 097²) : la recette du stage-1 et le percement, sur toute
  la super-cellule. Cache `continent_…bin` (134 Mo) et son survol à 64 m, `…_ov.bin`,
  qui sert d'horizon au jeu.

Recette du stage-1 (`bakeTileStage1`), sur la fenêtre du continent : `synthesizeMacro` →
bordures → comblement des petits creux du sol calme → empreinte des fleuves → bornes
d'érosion → `erodeFluvial` → `erodeThermal` → arrondi des crêtes → fonds de vallée
ajoutés à la famille calme. Une carte ne fait que la synthèse, les bordures et le
comblement ; `eroded` et `deposit` viennent du continent, nœud à nœud.

**La carte.**

- *Phase A, `bakeSliceGround`* : 16 m → 2 m. `bridgeCoarseRidges` garde les crêtes
  obliques, `carveCoarseDrainage` garde les chenaux d'un texel : sans eux,
  l'interpolation en fait des perles et des cuvettes. Puis érosion fine à 4 m (3,5 m de
  creusement au plus) et relief de 42 m de longueur d'onde.
- *Phase B, `extractMapHydrology`*, sur une fenêtre à 8 m de la carte plus 1 024 m,
  **sur le sol fin** :
  1. entailles des portes de ligne, puis verrou de la bande ;
  2. `pierceLakeOutlets` : toute cuvette qui ne mérite pas son lac est vidée par une
     entaille à son col, en 16 passes au plus ; puis `breachThinNecks` recoupe les
     méandres dont le col est trop mince ;
  3. `extractHydrology` : lacs, cours, étangs ; `classifyRivers` : rangs, gués ;
  4. `relevelMapHydrology` : chaque profil d'eau est refait sur le sol fin, dans l'ordre
     fixe de `kRelevelPasses` : recentrage, retracé des tronçons enterrés, lacs
     ré-assis, affluents raccourcis, remplissage, retenues, cascades, pente, lissage,
     bornes, gorges, assise, rétrécissement, vallée ;
  5. `placeVillages`, `pathGatesOf`, `routeVillagePaths`, `placeHamlets`, puis les gués
     que les chemins empruntent.
- *Phase C, `bakeSliceWater`* : `pierceDelta` → entailles des portes → terrasses → bancs
  des chemins → lits, fonds de lac, étangs → masques → la bande des lignes remise au sol
  fin → découpe.

**Ce qui est publié**, dans `terrain-cache/<graine>/map_<mx>_<mz>/` à côté de
l'exécutable :

| Fichier | Contenu |
|---|---|
| `tile_<tx>_<tz>_v<N>.trg` | hauteurs à 2 m (2 113²) et masques à 16 m : écoulement, humidité, plage, détail, biome, roche nue |
| `tile_….twb` | lacs (niveau, masque) et cours (axe, surface, demi-largeur, rang et aire par point, gués, type de source) |
| `overview.bin` | la carte à 64 m, prise sur le sol **final** |
| `settlements.txt` | villages, hameaux, chemins, sentiers, traversées |
| `manifest.txt` | écrit en dernier ; absent, la carte est à recuire |

Deux tranches voisines se recouvrent sur 128 m et y portent **les mêmes valeurs au bit
près**, hauteurs et masques : une seule est lue, la première chargée. Les masques sont
découpés dans la grille de la carte entière, avec un décalage par axe.

**Ménage** (`game::sweepTerrainCache`, sur un worker, une fois par monde et par session) :
les tranches de versions plus anciennes sont effacées, les sols et réseaux de continents
tenus sous 1,1 Go, les plus anciens partant d'abord. Un fichier est reconnu à son nom
entier ; le reste du dossier n'est pas touché. Un retour à une version plus ancienne du
code recuit donc ses cartes.

**Versions et clés.**

| Constante | Quand la monter |
|---|---|
| `kTileBakeVersion` (`TileBake.hpp`) | dès qu'une sortie de carte change, défaut C++ compris |
| `kContinentFormatVersion` (`ContinentGround.hpp`) | quand le **code** des contrôles, de l'érosion ou du percement change ; réseau, continent et cartes sont recuits : la clé d'une carte contient celle du continent dont elle est découpée |
| `kMapBakeVersion` (`MapBaker.hpp`) | quand la forme du manifeste change |

Un réglage modifié n'a pas besoin de montée de version : `mapBakeKey` et
`continentGroundKey` hachent tous les paramètres réfléchis. Un réglage de finalisation
(villages et chemins compris) ne recuit pas le continent. Un champ non réfléchi
(`lineLocks`) n'est dans aucune clé.

### 1.4 Les contrôles : ce qui dessine le relief

`ProceduralControls::at(x, z)` rend un `ControlSample`, fonction pure de la graine ;
`landHeight` en fait une hauteur. Chaque échelle a **un** propriétaire :

| Couche | Échelle | Ce qu'elle apporte |
|---|---|---|
| Couche monde | 7 à 28 km | plancher : table des étages, bancs, massifs, côte |
| Zones | 512 m, tendance 4 km | 0 à 4 paliers de 60 m, murs, portes, crêtes, petite forme de la zone |
| Points d'intérêt | 8 km / 2 km / 350 m | grand 500 à 700 m, moyen 220 à 340 m, petit 10 à 40 m (avant pentes raides) |
| Texture | 500 m et 1,8 km | roulis de l'étage × `reliefMul`, crêtes de l'archétype (`hillCrests`), toutes deux propriété de la zone |
| Lits | 3 km | un squelette de vallées, 14 à 35 m |

- Une marche entre deux moyens et une porte creusent un **couloir** : le sol y passe les
  murs en rampe et le relief s'y calme.
- **Trois champs sont relus à chaque texel** et non sur le treillis de 64 m :
  l'identifiant de biome, le plancher (`refineFloor`) et les petits (`petitLiftAt`). Une
  forme de moins de 350 m de longueur d'onde posée sur le treillis disparaît.
- `reliefSourcesAt` découpe la hauteur par source : l'instrument à lire avant de changer
  une amplitude.
- **Budget d'érosion** (`maxCut`) : 0,5 m sur le sol calme, 250 m sur le rude ; léger
  sur les formes dessinées, dès 30 % de leur propre hauteur, et sur les murs ;
  `erosionCut` de l'archétype à l'intérieur des zones. La famille calme vient de la
  grammaire et des formes, pas d'un seuil de hauteur.
- **Biomes** : dix palettes (0 tempéré, 1 aride, 2 alpin, 3 toundra, 4 subalpin, 5
  steppe, 6 forêt dense, 7 bocage, 8 clairière, 9 marais). Le climat choisit, puis
  l'archétype peut nommer la sienne. `BiomeForm.forestDensity` module tous les semis
  d'arbres par une seule fonction, `forestAt`.
- Les cartes de départ sont un pays haut (terre médiane vers 920 m). La neige, la ligne
  des arbres et les étages de biome sont réglés pour elles dans
  `game/data/base/landscape.toml`, pas dans les défauts C++.
- Océan en deux temps : un plateau côtier clair, puis le large sombre.

### 1.5 L'eau

**Ce que la cuisson décide.**

- Trois rangs, **par point** du cours, croissants vers l'aval : ruisseau (0), rivière
  (1, `riviereArea`), fleuve (2, `fleuveArea`). Un cours est guéable dans ses montagnes
  et devient un obstacle dans sa plaine.
- Une seule loi de largeur, `riverLawHalfWidth`, sur `qArea` : empreinte, classement et
  eau lointaine l'appellent.
- Un lac est **gardé** si son verrou au col est entre 12 et 60 m et sa surface d'au
  moins 10 ha environ. Plus bas, une vallée que le ruisseau recoupe ; plus haut, une
  vallée noyée par un mur de zone, percée en gorge.
- Les retenues trouvées sous un cours se tiennent au niveau de leur **col**.
- **Un lac couché dans le lit d'un cours n'est pas un lac** (`lakeLiesInBed`, passe
  « beds ») : un creux du fond, souvent large d'une case, que le ruban contournait en
  laissant sec le reste du chenal. Et le ruban ne s'efface sous une nappe que là où elle
  tient **le chenal**, l'axe et les deux côtés : un goulet plus étroit que le cours ne le
  coupe pas. Ces trous ne se voient que de loin : de près la simulation les remplit.
- Gués : sur les rivières, une grille du monde et les traversées de chemin ; sur les
  fleuves, seulement ceux qu'un chemin emprunte. Un gué est du terrain.
- Une embouchure s'évase (`mouthFlare`) avec un éventail de sable.
- Un point dont la surface pend trop au-dessus du sol final publie une largeur nulle
  (`ribbonHangFloor`) : pas de ruban, pas d'eau tenue.

**En jeu.**

- `WaterBodies` : la mer, les lacs et les rivières publiés, immuables.
- `WaterSim` et `WaterSimControl` : une fenêtre de 512 m à 2 m qui suit la caméra, au
  pas de 1/30 s sur un worker. Elle lit le sol et la roche posée dessus
  (`GroundRelief`).
  - Les lacs et les cours d'au moins `pinRiverHalfWidth` (4 m) sont **tenus** à leur
    niveau ; le niveau tenu ne dépasse jamais ce qui se déverse en aval.
  - Plus étroit, un ruisseau vit de ses sources ; « Baked discharge boost » ne nourrit
    que ceux-là.
  - La fenêtre défile avec la caméra. Quatre états récents sont gardés (`kSimCacheCap`),
    jamais sauvegardés ; leur eau reste dessinée, figée. Un retour reprend l'état au
    lieu de tout recalculer.
  - Révélation : la sim tourne derrière l'eau cuite jusqu'à ce que son volume se calme,
    3 s au plus.
- **La surface est un seul maillage fermé**, construit sur le worker par *marching
  squares* sur la grille duale, avec un seuil mouillé/sec à **hystérésis**. L'étendue de
  l'eau est la géométrie ; jamais de `discard` pour une cellule sèche. La face qui la
  ferme au bord descend au sol et ne monte jamais plus haut que la nappe : contre une
  falaise, le sol de la case voisine est des dizaines de mètres au-dessus.
- **Qui possède l'eau** : dans le rectangle de confiance (retrait de 64 m) la sim,
  ruisseaux compris ; ailleurs l'eau cuite ; la mer autour. `setSimOwnerRect` borne la
  sim aux cartes dont les tranches sont chargées.
- **`WaterQuery` est la seule question du jeu** (nage, courant, feu, sorts) : la sim
  fait foi dans son rectangle, eau **et** sécheresse.
- Au loin (9 km) : les `.twb` des 3 × 3 cartes, sinon le réseau maître assis sur le sol
  de l'horizon. Les lacs d'une carte sont coupés à sa ligne (`clipLakesToMapRect`).
- Habillage : brume aux sources, embruns aux chutes (`RiverSourceFxForm`, sons non
  branchés).

Un correctif de la sim se vérifie d'abord hors du jeu : `cooker water-replay` sur un
enregistrement (`.wsd`, bouton du panneau Water) ou `cooker water-bench` à un point
donné.

### 1.6 Le sol

- Poids des matières calculés dans le shader (`terrain_weights.glsl`), avec un miroir
  CPU (`terrain::materialWeights*`) : **modifier les deux ensemble**. Pas de carte de
  poids cuite, seulement les masques de la tranche.
- `kSplatArrayLayers` couches (table commentée dans `SplatTextures.hpp`, miroir
  `splat_layers.glsl`) : familles herbe, roche, neige, sable, falaise ; éboulis ; givre,
  lande, pelouse alpine, steppe ; terre et pierres de chemin.
- **Deux façons de varier** : tirer entre des textures de même teinte, par sommet du
  treillis hexagonal ; ou **déposer** une autre matière par pixel sur la première.
  Jamais tirer entre deux teintes : le treillis se voit.
- Mélange par hauteur (`splatBlendDepth`), relief parallaxe, humidité, sol raide lu de
  côté.
- `TerrainShadeMap` porte la teinte de région (biome, humidité, plages) pour le sol,
  l'herbe et la GI : une source, `regionShadingAt`. Au-delà de sa portée (`kReach`,
  2,5 km) les shaders prennent un climat neutre : tout ce qui la lit doit rester dedans.
- Matières cuites par `cooker cook-terrain-materials` (manifeste
  `game/data/base/terrain/materials.toml`, sources CC0), au format `.mtex`, Vulkan seul.
- Le bruit d'un pas suit la matière visible (`materialWeightsShaded`) ; les semis
  gardent leurs masques historiques.

### 1.7 Végétation, roche, arbres, herbe

**Le semis** (`VegetationScatter.cpp`) : une table de règles (`kRules`), une boucle.
Grille de candidats par chunk de 64 m, portes communes (mer, pente, eau douce, chemin,
ligne des arbres), puis l'acceptation propre à la famille.

- Huit familles (`PropFamily`) : arbres, rochers, buissons, débris, plantes, masse,
  cailloux, affleurements (éteints par défaut). La table `kFamilies` dit qui porte une
  ombre, entre dans la GI, a un modèle détaillé.
- **L'ordre des tirages est un contrat**, figé par `VegetationScatterTest`. Une règle
  s'ajoute à la fin de la table.
- **Rochers des pentes** (`acceptSlopeRock`) : des blocs isolés entre les affleurements,
  sur les pentes de 11° à 50°, plus serrés sur certaines épaules que sur d'autres.
  `slopeRocks` dit combien, `slopeRockSizeMin` et `slopeRockSizeMax` leur largeur en
  mètres (1 à 4 ; beaucoup de petits pour un gros). Panneau « Rocks on the slopes »,
  console `sloperocks`. Chacun est enfoncé jusqu'à ce que son bas touche le sol tout
  autour, et retiré s'il faudrait l'enterrer de près de la moitié. À 0,5 : une
  vingtaine à l'hectare de pente, 1,7 m de large en médiane (`cooker scatter-bench …
  --slope-rocks`, trois cartes).
- Le semis évite l'eau **cuite**, la même pour tous. L'eau **simulée** déborde plus
  loin : un buisson ou une plante basse dont le pied y est noyé n'est pas dessiné
  (`hideDrowned`), et revient quand elle se retire. Les arbres restent. Console :
  `drowned` les compte.
- Une instance n'a **aucune identité** : ni numéro, ni espèce (§5.5).
- La collision rejoue le même semis près du joueur (`VegetationCollision`) : troncs,
  rochers, débris et falaises solides, buissons traversables.
- Débris et plantes viennent de scans CC0 décimés à quelques centaines de triangles. Les
  plantes sont texturées, sans ombre ni collision ; la « masse » est leur version
  légère, dense et de courte portée.
- Le pied de chaque objet prend la teinte du sol sur 40 cm.

**La roche** (`engine/rock/`, réglages en données) :

- *Rochers et cailloux* : un empilement de lits taillés par des joints, usé vers une
  coque (`Rock.hpp`). Les types sont des records `RockTypeForm` (`base/rocks.toml`).
- *Falaises maçonnées* (`Cliff.hpp`, `VegetationCliffs.cpp`) : le sol trop raide pour
  marcher (`kWalkableSlope`) est rebâti en blocs jointifs. Le litage suit une direction
  régionale (`beddingAt`).
- **La pente se lit de loin, pas sous les pieds** (`CliffGround::broad`, sur 25 et 90 m).
  Les versants générés sont en escalier (`cliffStep`, une marche tous les 30 à 40 m) :
  habillées une à une, les marches font un pavage d'étagères. Un **mur** est bâti
  partout, en piliers d'un seul jet jusqu'à 120 m ; un **versant** porte des
  **affleurements** (`cragSize`, `cragShare`) qui enjambent ses marches, séparés par des
  pentes nues ; un escarpement isolé reste bâti.
- **Quatre échelles** : pilier (jusqu'à 68 m de large), contrefort (`ribWidth`, 11 m, en
  retrait de plusieurs mètres), écaille verticale (`CliffFracture::width`, 4,6 m), pierre.
  Sauter une échelle se voit : un grand bloc sans contreforts est une boîte.
- **Les crêtes sont usées** (`crownWear`) : l'épaule de chaque contrefort est arrondie en
  trois facettes, avec sa force et sa direction, et les pierres du bord sont ébréchées.
  L'usure fait partie de la taille : elle tient à toute distance.
- Dresser les fronts ou aplatir les dessus sur un versant refait des étagères : le front
  suit la pente (`upright` 0,35), sans jamais se coucher (`kMostLean`).
- `cooker scatter-bench --cliffs` mesure la taille et la variété des blocs, la part de
  sol couverte par pente, les surplombs et les défauts.
- Aucun bloc sur un chemin, un cours, un lac ni un sol façonné à la main ; un bloc né à
  côté est ouvert en tranchée. `cliffcheck` et l'audit le vérifient.
- **Un seul volume à toute distance.** Un bloc est taillé une fois ; ses formes légères
  (`rock::CliffForm`) rejouent les mêmes coupes, moins celles trop peu profondes pour se
  voir. Une forme lointaine refaite avec d'autres réglages, ou tendue comme un drap sur
  les sommets, gonflait la falaise de 4 à 5,5 m ; l'écart est maintenant de 0,1 m.
  Pierres jusqu'à 70 m, écailles seules jusqu'à 500 m, puis des blocs entiers en
  un maillage par tuile de 512 m jusqu'à 2 km (`VegetationFarCliffs.cpp`, cache disque
  `data/cache/farcliff`, trié par morceau de 64 m, chacun restant dessiné tant que ses
  blocs proches ne sont pas arrivés) ; au-delà le sol lointain est relevé.
  Le cache est tenu sous 500 Mo (`core::trimCache`) : les tuiles inutilisées depuis le
  plus longtemps partent d'abord. Une carte de montagne parcourue en entier en écrit une
  cinquantaine. Console : `cliffs` déplace ces distances et dit la mémoire des maillages.
- **De près, des pierres** (`CliffFracture.cpp`) : les écailles sont refendues, peu selon
  les lits, beaucoup de joints étant soudés. Des assises qui courent se lisent comme un
  mur bâti. Rien ne sort du bloc ni ne recule de plus de 1,2 m, donc une forme peut se
  dissoudre par-dessus l'autre.
- **Un bloc est planté dans le sol** : il descend jusqu'à ce que tous ses coins soient
  enterrés (un voisin ne le porte que s'il descend plus bas que lui), et s'ouvre en
  tranchée au-dessus de l'eau comme d'un chemin.
- **L'habillage part des blocs, pas du terrain** (`CliffDressing.cpp`, `dressCliffs`) :
  ce qui tomberait dans la roche est retiré ; un talus au pied, les plus grosses pierres
  contre la paroi ; herbe, buissons et petits arbres sur les replats. Le sol y devient
  éboulis par le quatrième canal de la carte des chemins (`TerrainPathMap`).
- **Une falaise est fabriquée une fois, et personne ne l'attend.** Arbres, rochers et
  herbe sont semés tout de suite sur le terrain nu ; la tâche de la falaise apporte
  l'habillage de son morceau, qui remplace le premier semis d'un coup (`landProps`),
  l'herbe repousse et le talus lit les blocs présents. La taille est gardée
  (`rock::CliffMasonry`) : les pierres de près et la collision en tirent leur forme sans
  relire le sol. Quand chacun refabriquait les
  blocs pour lui, un morceau d'arbres coûtait 19 ms au lieu de 3 et tout le chargement
  faisait la queue derrière.
- Les strates (`prop_rock.glsl`, `rockFace`) sont calculées : lits d'épaisseurs très
  inégales, joints plus ou moins marqués et interrompus. Réguliers, ils se lisent de loin
  comme du papier rayé. Le grand relief de la pierre suit le pavage hexagonal du grain.
- Ce qui est vu de près est solide ; l'eau lit les blocs entiers et les pierres du talus.
- Banc : la scène Rock creation.

**Les arbres et les buissons** (`TreeSpecies.hpp`, `TreeGrowth.cpp`) : un seul
générateur, en **mètres réels**, trois ports.
- **Feuillu** : le tronc pousse d'abord seul, jusqu'où l'espèce le garde entier ; les
  branches colonisent ensuite le houppier (Runions 2007) sans jamais rebrousser chemin.
- **Conifère** : un tronc jusqu'à la pointe et des **étages** de branches plus courtes
  vers le haut. La colonisation ne sait pas le faire : elle va vers l'espace libre, donc
  ses branches remontent et la cime reste nue.
- **Buisson** : une gerbe de tiges depuis un seul pied, sans tronc.
- **Le rayon du bois se lit au nombre de rameaux portés** : le pied a la grosseur de
  l'espèce, à toute taille. Une épaisseur de rameau fixe donnait un tronc de 25 cm à un
  buisson de 70 cm.
- **Le feuillage est fait de rameaux** (`Sprig`) : une carte fixe dans l'espace, portant
  l'image d'une branche feuillue (`sprigPixels`), ancrée au bois. Elle connaît sa part
  de ciel (`lightSprigs`), qui l'assombrit : aucun rayon n'est lancé. Les feuilles y
  sont peu nombreuses, grandes et de tons différents ; trop serrées, le rameau entier
  se lit comme une seule feuille géante.
- **Les espèces sont des Forms** (`TreeSpeciesForm`, `trees.toml`) avec leur climat
  (`treeSuits`). `buildTreeCast` les répartit : 7 modèles de feuillus, 5 de conifères,
  4 de buissons, une espèce au plus par modèle. L'altitude garde l'ordre voulu :
  feuillus en bas, mélange de 0,45 à 0,7 de la limite des arbres, conifères au-dessus. Le tirage prend la place de l'ancien : l'arbre est au même endroit,
  son espèce suit le climat. La collision prend la grosseur de son tronc.
- La couleur des feuilles et celle d'automne sont lues au dessin (`uLeafColour`,
  `uLeafSeason`) : les changer ne refait pas les modèles.
- Au loin, des imposteurs cuits depuis les vrais arbres (`TreeImpostorAtlas`), posés
  par le **même** semis (`replayTreeScatter`) ; le passage est un tramage d'écran.
- **Banc** : `cooker tree-bench <gameDir> [planche.bmp] [espèces] [graines] [détail]`
  mesure chaque espèce et dessine la planche sans le jeu. Console : `totree
  <modèle> [distance]`, `season <automne> [chute]`.
- **L'atelier** (`TreeCreationScene`, mode édition, Scenes ; `MEADOWS_BOOT=trees`)
  édite ces mêmes fiches et les montre comme la forêt les fait pousser, plusieurs
  graines côte à côte. Il passe par une `EditSession` : ce qu'il écrit ne contient que
  ce qui a changé, champ par champ. `mods/tree-species.toml` est la couche du joueur ;
  « Export as a mod » écrit une espèce seule, à partager.
- Une couronne peut aussi être **pleine** (`solid`) : des boules à la place des
  rameaux, pour un style.

**L'herbe** (`GrassSystem`) : une instance est une **touffe** de brins fins qui
s'ouvrent autour d'une racine, parfois un épi, une plume, une fleur ou une massette.
Deux étages semés à part : les herbes hautes, en plaques, et le **gazon ras** entre
elles (`turf`), qui s'arrête à 34 m. La densité suit une **rampe** du poids d'herbe,
jamais un seuil.
- **Les espèces sont des Forms** (`GrassSpeciesForm`, `grass.toml`, seize au plus,
  rassemblées par `buildGrassFlora`) : forme, couleurs, tête, et un **habitat** en
  température, humidité, couvert et hauteur sous la neige (`grassHabitat`). Les biomes
  ne nomment aucune espèce : leur climat choisit. Un test vérifie que chaque biome a
  de quoi pousser aux deux étages.
- **Couleur** : celle du sol peint à cet endroit, étapes du climat comprises (steppe,
  lande, givre, neige : `groundColour`, miroir de `terrain_grass.glsl`), que l'espèce
  décale. Changer l'un sans l'autre sépare l'herbe du sol.
- **Hauteurs** : les champs de foin vont de la cuisse à la taille (la moitié des touffes
  au-dessus de 95 à 115 cm), les fétuques au genou, le gazon de 8 à 20 cm. Elles se
  **mesurent** : `cooker scatter-bench … --grass` donne la médiane par espèce.
- **Le gazon doit se distinguer du sol** : à sa couleur exacte et clairsemé, il se
  confond avec la photo peinte dessous, quelle que soit sa hauteur. D'où un pied
  sombre, une pointe claire et vingt brins par touffe. Le relief d'écran (`ssdm`,
  ±6 cm) n'y est presque pour rien.
- **Au loin**, une touffe perd ses brins par groupes et les autres s'élargissent
  (`TuftMeshes`, `bladeKept`), puis la densité baisse encore jusqu'à 140 m
  (`kDistantShare`). Tout s'enfonce dans le sol entre 140 et 190 m.
- Console : `flora` dit le climat sous la caméra et ce qui y pousse ; `flora
  <température> <humidité> [forêt]` va au pré le plus proche de ce climat ; `grasslod`
  règle les distances pour les mesurer.

**Le feu** : l'herbe brûle et repousse ; un arbre brûle par son feuillage et revient, il
ne disparaît jamais par un masque. Rien n'est sauvegardé.

### 1.8 Le contenu posé sur le terrain

- Villages, hameaux et chemins : cuits (§7.10). Bâtiments et donjons : calculés à
  l'entrée sur la carte, en fonctions pures des sites cuits.
- Le jeu lit `settlements.txt` ; le sol peint, les semis et l'herbe suivent `PathField`,
  chemins des cartes voisines déjà cuites compris.
- L'écran de carte et la mini-carte lisent d'abord les records `SettlementForm`,
  `PathForm`, `PathPointForm` s'il y en a, sinon `settlements.txt`.
- Les cellules extérieures sont implicites ; aucun contenu n'est encore généré par
  cellule sauvage.

### 1.9 Outils, éditeur, tests

**`cooker`**, à lancer depuis le dossier `tools/` du build, avec le dossier `game` du
même build comme `<gameDir>`. Lancé d'ailleurs, il écrit un cache neuf et recuit le
continent.

| Commande | Pour quoi |
|---|---|
| `landscape-report <gameDir> [mx mz]` | **la mesure d'une brique** : recuit si besoin, puis relief, murs, lacs, cours, visibilité, chemins, sites, coûts ; écrit `plan.png`, `relief.png`, `visibility.png`, `paths.png`, `settlements.png`, `village_<i>.png` et une ligne d'historique |
| … `--at x z` | tout ce qui passe à un point : coupe du sol, cours, chemins |
| … `--witness x z` | recuit et raconte ce que voit chaque passe d'eau à ce point |
| `bake-map <gameDir> mx mz` | cuit une carte ; `--export-plugin <nom>` en fait un mod |
| … `--pair x z` | la couture avec une voisine ; `--keep` lit le cache, `--gates`, `--stages`, `--ring`, `--dump` détaillent |
| … `--no-continent`, `--no-line-locks` | comparer sans ces mécanismes |
| `pre-bake <gameDir> …` | remplir le cache d'une région |
| `water-bench`, `water-replay` | la simulation d'eau hors du jeu |
| `terrain-map` | image du monde analytique, de 10 à 300 km, sans cuisson |
| `erosion-bench`, `scatter-bench` | variantes d'érosion ; coût du semis |
| `determinism-report` | comparer deux plateformes |
| `cook-terrain-materials` | recuire les matières du sol |
| `--threads N` | borner les fils d'une cuisson |

**En jeu** : panneau « Terrain generation » (le pupitre : filtre, « Apply & re-bake map
», « Save overlay », préréglages) ; panneaux Water, Terrain materials, Paths,
Vegetation, Grass, Tree builder, Rock creation. Console : `map`, `tp`, `look`, `lookat`,
`village`, `capture`, `cliffcheck`, `vegload`, `gpuperf`, `cpuperf`. Démarrage scripté :
`MEADOWS_BOOT`, `MEADOWS_BOOT_CONSOLE` (avec `wait` et `capture`),
`MEADOWS_BOOT_SECONDS`.

**Tests** (`docs/TESTS.md`) : `MapBakerTest` (carte de référence, empreinte, couture de
deux cartes), `MapLineTest`, `MapRecordsTest`, `HydrologyTest`, `TileBakeTest`,
`TerrainGenTest`, `WorldLayerTest`, `ZonePlanTest`, `PoiPlanTest`, `PathRoutingTest`,
`RockTest`, `VegetationScatterTest`. Les cas de `SpawnDiagnosticTest` sont des
instruments, lancés à la main.

### 1.10 Ce qui est réglable en données

| En données | En C++ seulement |
|---|---|
| `TerrainGenTuningForm` : le pupitre (monde, rythme, points d'intérêt, macro, zones, érosion, eau), défauts égaux aux défauts C++ | `FinalizeParams` : **villages, hameaux, chemins**, lits, gués, berges |
| `ZoneArchetypeForm` : les 14 archétypes et leurs points d'intérêt | formes et règles des points d'intérêt (`PoiPlan.cpp`) ; table C++ miroir pour les tests |
| `LandscapeTuningForm` : graine, mer, neige, ligne des arbres, falaises, simulation d'eau, matières | portes de ligne, constantes du marcheur |
| `BiomeForm`, `RockTypeForm`, `GrassSpeciesForm`, `TreeSpeciesForm`, matières | règles du semis, habitats des plantes basses |
| Records d'une carte exportée | |

`WorldspaceForm` déclare `mapSeed`, `seaLevel`, `snowLine` et `dominantBiome`, que rien
ne lit.

## 2. Décisions actées

### 2.1 Relief

| Décision | Pourquoi |
|---|---|
| La génération reste sur le CPU | même résultat partout, testable sans écran, workers sans GPU |
| Une érosion par **continent**, les cartes y sont découpées | deux fenêtres voisines érodées à part convergent vers deux équilibres : 34 m d'écart moyen à la ligne, 317 m au pire |
| Cartes de 8 km et non 24 | les distances et les temps de marche des jeux de référence ; une cuisson de l'ordre de la demi-minute |
| Monde en **archipel** : continents finis, océan entre | chaque fleuve va de sa source à la mer sans couture |
| Le calme est la règle, le drame l'exception, et il est placé | des sommets partout, c'est du relief nulle part |
| La verticalité est aux frontières des zones | des murs et des portes lisibles, au lieu de pentes uniformes |
| La texture entre les formes appartient à l'archétype | cinq sources de relief sans contrat commun se noyaient l'une l'autre |
| Le sculpt est le dernier terme, jamais aplati | il survit à toute recuisson |
| Pas de règle propre au départ | elle finit en défauts propres au départ |

### 2.2 Cartes et contenu

| Décision | Pourquoi |
|---|---|
| Une carte est un worldspace ; un mod peut en ajouter ou en patcher une | le modèle des plugins suffit |
| Ce qui traverse une ligne se décide au-dessus des cartes | sinon chaque voisine invente sa traversée |
| Un site se choisit **après** l'érosion et le routage | un replat de 10 m dessiné avant ne survit pas ; deux essais mesurés |
| Un village peu accessible peut rester sans chemin direct | faire le tour est logique et intrigue |
| La triangulation « cacher puis révéler » reste telle quelle | déplacer les portes n'y gagnait presque rien |
| Villes : 0 à 2 par continent, **aucune sur le premier** | la ville est une découverte de voyage |

### 2.3 Eau

| Décision | Pourquoi |
|---|---|
| **Option C : une simulation en fenêtre, en temps réel.** L'option D (équilibre calculé à la cuisson) ne revient pas | une grille de 8 m ne suit pas un sol de 2 m ; `solveSteadyWater` ne sert plus qu'à l'amorçage et d'oracle aux tests |
| L'eau est placée **sur le sol final**, en trois phases | placée avant, il fallait une pile de correcteurs, chacun cachant l'écart suivant |
| La rivière est maîtresse de son fond : une crête en travers devient une gorge | sinon l'eau passait en tunnel ou en escalier |
| Des pentes douces et quelques chutes franches, pas d'escaliers ni de vasques | les vasques faisaient des amphithéâtres d'eau |
| Un lac est une destination : peu, grands | des centaines de flaques ne sont que du bruit |
| L'eau cuite cède partout où la sim possède l'eau | deux réseaux superposés se contredisent |

### 2.4 Sol

| Décision | Pourquoi |
|---|---|
| Poids dans le shader, pas de carte de poids | le monde est généré au fil de la marche |
| Varier dans la même famille de teinte | des taches de couleur ont été rejetées |
| Relief par pixel et transitions plutôt que toujours plus d'objets | coût et lisibilité |

### 2.5 Végétation et semis

| Décision | Pourquoi |
|---|---|
| Un seul semis pour les vrais arbres, les imposteurs et la collision | ce qu'on voit au loin est ce qu'on trouve |
| La roche est générée, plus scannée ; scans gardés en comparaison | variété, litage régional, falaises à la mesure du sol |
| Brûlé est transitoire | un arbre ne s'efface pas |
| Rochers, troncs et buissons doivent devenir de vrais objets **à la demande** | l'esprit Terre et la physique en ont besoin (§5.5) |

## 3. Leçons à ne pas repayer

### 3.1 Relief et érosion

- **Le `max` de deux levées protège le sommet et relève tout autour** : une forme
  dessinée perd sa proéminence avant toute cuisson. Chaque texture nouvelle doit céder
  sous une forme.
- **Une levée artificielle sans budget d'érosion est rabotée.**
- **Soulever le sol sous un repère écrase la variété** : un socle sous chaque moyen a
  gommé l'escalier des zones. Poser les moyens sur la zone la plus haute les a tous mis
  dans le même paysage.
- **Changer la distribution des types, c'est changer de paysage** : mesurer relief,
  murs, lacs et cours **avant** la visibilité.
- **Une longueur d'onde qui varie avec la position fait des arcs** : fondre plusieurs
  bruits d'échelle fixe.
- **Une borne en « tout ou rien » laisse des aiguilles** : une cellule qui dépasse reste
  entière à côté de cellules coupées. `boundedCut` s'éteint avec la distance.
- Une forme plus longue que son empreinte est tranchée net : elle s'éteint dedans
  (`poiFootprintReach`).
- Un remplissage à pente minimale régulière aligne l'eau et l'érosion sur la grille : la
  pente est perturbée par un bruit du monde (`fillEpsJitterAt`).
- Un réseau de zones aligné sur les axes fait des murs parallèles aux lignes de carte,
  donc des gouttières : d'où le rempart.

### 3.2 Instruments

- **Mesurer le sol publié, pas l'analytique.** `plan.png` montre le plan ; `relief.png`
  montre ce que l'érosion a fait.
- **Un instrument peut mentir** : la cible d'un cratère est son rebord, celle d'une mesa
  son épaule. Trois corrections de visibilité ont changé les chiffres sans toucher au
  sol.
- Changer une chose à la fois, sur deux cartes au moins : un effet peut y être de signe
  contraire.
- Une sonde de spawn sans oracle d'eau choisit le fond d'un lac.

### 3.3 Déterminisme, caches, build

- **Monter la version avant de mesurer** quand le changement est du code : sinon la
  mesure lit l'ancien sol sans le dire (piège payé plusieurs fois).
- **Purger les objets compilés avant une mesure ou une livraison** : une dépendance
  d'en-tête manquée a livré un continent cuit par deux versions du code.
- Jamais de `memcmp` sur une structure de réglages (son remplissage est indéterminé) :
  hacher champ par champ.
- Ne pas livrer une montée de version sans les cartes de travail recuites : sinon le dev
  attend une cuisson à chaque lancement.
- Ne pas écrire dans `terrain-cache` pendant qu'une partie tourne.
- Une empreinte de référence a **une** valeur pour toutes les plateformes. Si elle
  bouge, le monde a changé : dire pourquoi avant de la remplacer.

### 3.4 Simulation d'eau

1. Vidange bornée à 25 % par sous-pas, sinon l'eau saute des cellules.
2. Un réservoir tenu a une sortie bornée ; libre, il déversait 6 200 m³/s.
3. L'eau dormante vient de l'eau cuite, jamais de l'initialisation.
4. Les bandes qui entrent au défilement entrent sèches.
5. La vitesse de la caméra n'invalide pas la fenêtre ; seule une téléportation.
6. Un bief en pente tenu à son niveau fait des plateaux d'eau au pied des chutes ; non
   tenu, il se vide. La bonne règle est le plafond par l'aval.
7. Quand une règle a deux faces (tenir, alimenter), elles partagent **le même**
   prédicat.
8. Attendre le sol final sous la caméra avant d'ouvrir une fenêtre.

### 3.5 Eau : profils, surfaces, rivages

- **Déplacer les points d'un cours après son lissage recrée des zigzags** et de fausses
  cascades. Garde-fou : la part de virages de plus de 45°.
- Relire la surface d'un cours par **projection** sur sa trace, pas par fraction de
  longueur.
- « La vérité du réseau maître » s'**attribue** à un seul cours : lue par proximité,
  elle transformait chaque affluent voisin en second fleuve.
- La gorge se coupe avant d'ajuster les largeurs ; l'inverse étrangle le fleuve.
- Un cours ne creuse rien sous un lac : le lit y est celui du lac.
- Un texel d'eau se compare au sol **à sa propre résolution**, de près comme de loin.
- La couleur de l'eau ne lit jamais le champ simulé (taches mouvantes).

### 3.6 Sol et matières

- Tout terme par pixel passe par les prises hexagonales, sinon le treillis transparaît.
- Un tirage par sommet ne choisit qu'entre textures ancrées sur les mêmes moyennes
  (couleur, rugosité, hauteur).
- Un banc de chemin est plat sur n'importe quel versant : les règles du sol y lisent la
  pente du **versant** (`benchSlope`), sinon un ruban d'herbe traverse la roche.

### 3.7 Semis et performance

- Des milliers de corps physiques pour des débris font planter la destruction : les
  cailloux n'ont pas de collision.
- `GpuOcclusion` doit avoir au moins autant de groupes que de variantes : un
  `static_assert` le garde.
- Le remplissage de l'anneau était borné par un budget par image, pas par le calcul :
  `ChunkStreamer` suit le nombre de workers.

## 4. La cible

Rythme : une course à 5,5 m/s ; **45 s, soit environ 250 m, est l'unité de changement**.
Les sous-parties ci-dessous sont citées « §4 §n ».

- **§1 Trois échelles.** Micro (50 à 250 m) : l'incident. Méso (jusqu'à 1,5 km) : une
  forme qu'on peut nommer. Macro : la région et ses repères.
- **§2 Relief 40 / 35 / 25.** Socle calme (pentes sous 10°, moins de 15 m par 250 m),
  versants, drame (plus de 30°). *Mesuré : le socle est à 0 %* sur le treillis du
  rapport, plus strict que les transects d'origine. C'est une amplitude de données à
  arbitrer (§6.1).
- **§3 Vues.** Depuis presque partout, un grand et un moyen (§7.7).
- **§4 Eau.** Un ruisseau tous les 500 à 800 m, une rivière par vallée, un fleuve par
  région ; des franchissements ; des lacs qui sont des destinations.
- **§5 Peuplement.**

| Niveau | Bâtiments | Espacement | Où |
|---|---|---|---|
| Hameau | 2 à 5 | 0,8 à 1,2 km | replat près d'un ruisseau |
| Village | 10 à 25 | 2,5 à 4 km | confluence, rive, croisée |
| Ville | 30 et plus | 8 à 12 km | grande confluence, estuaire, butte |
| Port | — | 10 à 15 km de côte | baie abritée |

  Hameaux et villages existent ; villes et ports non. Chemins : du sentier au chemin de
  charrette ; jamais de cul-de-sac régional.
- **§6 Critères.** Un événement tous les 500 m au plus, de types alternés ; pas
  d'infranchissable de plus de 400 m sans passage.

## 4 bis. Les principes de composition

Toute remarque sur le paysage se relit contre ces principes avant de toucher au code ;
jamais une couche parallèle pour corriger localement.

1. **Le monde est une mosaïque de zones**, chacune avec un archétype, un palier et une
   grammaire. *(512 m aujourd'hui, 1 km à l'origine.)*
2. Les ondes longues décident l'étage, les zones décident la nature.
3. **La verticalité est aux frontières** : un palier d'écart fait une bande
   franchissable, deux ou plus un escarpement, deux massifs égaux une crête
   (`BorderStyle`).
4. **Chaque mur a ses portes, et une porte est un lieu réel** : encoche, brèche, col
   (`GateKind`). Jamais 400 m de mur sans passage.
5. La règle du triangle : une porte cache puis révèle.
6. Hiérarchie des repères : le grand de la carte, un moyen toutes les deux ou trois
   zones, un petit par zone.
7. Le calme est dans la zone, le drame à ses bords et à son point d'intérêt.
8. **Tout est réglable sans compiler, et tout est donnée** : le pupitre, les archétypes.

## 5. État des lieux

### 5.1 Où est chaque chose

| Capacité | Où |
|---|---|
| Cuisson, cache, manifeste, couture mesurée | `game/MapBaker` (`bakeMap`, `mapBakedAndValid`, `measureMapSeam`) |
| Réglages ↔ paramètres | `game/TerrainGenTuning` (`makeTerrainBakeParams`) |
| Lecture en jeu, voyage, départ | `game/TerrainBakeStreamer`, `game/scenes/SandboxWorldController` |
| Sol lu en jeu | `engine/terrain/TerrainNoise`, `SandboxTerrain` |
| Régions, retouches, biomes, export ; carte relue par un outil | `world/terrain/` ; `game/MapView` |
| Eau | `engine/terrain/` (`WaterBodies`, `WaterSim`, `WaterSimControl`, `WaterQuery`, `WaterGeometry`), `engine/render/landscape/` (`WaterSystem`, `WaterRenderer`) |
| Semis, arbres, herbe, roche | `engine/render/landscape/Vegetation*`, `GrassSystem`, `engine/rock/`, `world/rock/` |
| Mesures | `tools/cooker/LandscapeReport`, `BakeMapTool` |

### 5.2 Code dormant

Compilé mais sans effet sur le monde du jeu. À retirer ou à brancher :

- `Authoring` (`stampRidge`, `alterElevation`) : testé, sans appelant. Les terrasses de
  village sont taillées par `stampVillages`.
- `FinalizeParams::strataAmplitude` : à 0 depuis toujours.
- Champs d'eau de `TerrainRegion` : ni écrits ni lus, gardés pour lire le format.
- `BiomeMapForm` et `.tbm` : mécanisme complet, aucun record, aucun pinceau.
- Porteuse de continent à l'infini (`continentCellSupers` à 0) et styles de bordure
  tirés au sort (`borderFromWorld` faux) : anciens chemins de comparaison.
- `computeMapLines`, `LineGate::pierce`, `riverHalfWidthFromArea`, `basinType`.
- `Floater` : aucun producteur (support de la flottabilité, §6.3).
- `cooker terrain-pad` : pour le sol du mode histoire seulement.

### 5.3 Absences

Fondues dans le travail ouvert, §6.

### 5.4 À savoir en lisant un ancien document

- « Tuile » = tranche ; « sandbox » = monde généré.
- Les codes de brique (N1-N5, Z0-Z5, E0-E10, W1-W5, R0-R4, H1-H3) renvoient au journal.
- Les cartes de 24 km, le climat du départ, les amers en grille, les vallées maîtresses
  et les montagnes du mode histoire dans le monde généré n'existent plus.
- Le mode histoire garde son propre sol (`proceduralBase`, bruit simple) : c'est un banc
  d'essai.

### 5.5 Du semis à l'objet : le point dur

Vouloir saisir, brûler ou briser un rocher semé bute sur sept faits :

1. aucune identité d'instance ; seulement (chunk, règle, candidat), à réglages
   constants, ou une position arrondie (ce que fait `treeKey` pour le feu) ;
2. le semis se rejoue : un sculpt ou une arrivée de tranche peut déplacer une instance ;
3. aucun moyen de retirer **une** instance ;
4. pas de `StaticForm` pour un rocher généré ou un scan ;
5. la collision ne sait pas retirer une boîte ;
6. le semis est exécuté plusieurs fois (rendu, collision, eau, imposteurs) ;
7. la persistance, elle, existe : la couche de sauvegarde crée et désactive des
   références, `Displaced` garde une pose libre.

La fondation est donc : un semis exécuté une fois et partagé, avec une identité.

### 5.6 Chiffres

**Grilles** : réseau maître 513² à 128 m ; continent 4 097² à 16 m ; stage-1 de carte
897² ; hydrologie 1 281² à 8 m ; tranche 2 113² à 2 m ; vue d'ensemble 225² à 64 m ;
simulation 257² à 2 m.

**Cuisson**, sur le PC (20 fils, Release, décembre) :

| Quoi | Durée |
|---|---|
| Sol d'un continent, une fois par graine et par jeu de réglages | 67 s, environ 2,7 Go au plus fort (mesure de novembre) |
| Une carte, continent en cache | 24 s |
| — dont tracé des chemins | 11 s |
| — dont anneau des voisines | 7 s |

Sur le MacBook Air (8 fils, Release) : 14 à 28 s par carte par l'outil, 30 à 45 s
derrière le voile du jeu, 2 Go au plus fort. Le continent, lui, prend **2 min 30 à
3 min 20** (érosion fluviale 92 s, synthèse 27 s) : la première entrée dans un monde
neuf dure donc quatre à cinq minutes, une seule fois. Le détail et les pistes fermées par la
mesure (SIMD, chemins en parallèle, cache des lignes ou des étages) :
`docs/archive/chantiers/CPU-PERF.md`.

**Ce qui coûte** : l'analytique (6 µs par point, dont 3,6 pour le plan de points
d'intérêt) ; dans le tracé, le prix d'un mouvement. Garder les mémos par fil et les tas
de `FloodHeap.hpp`.

**Rendu** : `docs/RENDERING.md` §4.4 et §4.5. Sur le PC la géométrie de la végétation
domine ; le sol coûte moins.

### 5.7 À valider en jeu

Livré, mesuré, jamais confirmé par le dev. La table d'octobre, qui portait sur l'ancien
monde, n'a pas été reprise.

| Sujet | Quoi regarder |
|---|---|
| Retenues au niveau de leur col (v170) | des lacs en plus : naturels, bien posés ? |
| Coutures entre cartes | franchir les quatre lignes à pied, un lac à cheval, un cours qui traverse |
| Eau des cartes voisines dans la fenêtre de la sim | pas de trou ni de marche près d'une ligne |
| Falaises maçonnées | débouché des portes et des chemins ; pierres de près, talus, grimper dessus |
| Embruns et brume des sources | visibles sans excès |

## 6. Travail ouvert

Une seule liste. Les validations en jeu sont au §5.7.

### 6.1 Génération et structure

- **Le socle calme** : à arbitrer au pupitre (amplitude du roulis, `reliefMul` des
  archétypes, profondeur des lits). Pas un masque de plus.
- **Le grand vu de loin** : 60 % du sol voit un grand et un moyen, pour 90 % visés.
  Paliers et murs le cachent : choisir la cible avant une brique.
- **Climat géographique** : température par latitude, altitude et distance à la mer ;
  humidité portée par un vent dominant tiré de la graine, avec ombre de pluie ; mêmes
  vents que la météo.
- **Érosion par gouttelettes** : jamais essayée ; permise depuis qu'une érosion couvre
  tout un continent.
- **Côtes et embouchures** : bras, deltas, bancs de sable, lagunes ; traversée des
  détroits.
- **Confluences au niveau inversé** : le chenal imposé d'un fleuve peut rester plus haut
  que la vallée érodée de son affluent, d'où des lits parallèles. Mesurer au continent
  (empreinte contre érosion) avant de coder. Un recentrage élargi a été essayé en trois
  variantes, sans succès.
- **Coutures, résidus** : les coins où quatre cartes se touchent (il faudrait lire aussi
  les portes des segments voisins) ; un lac tenu peut être plus petit d'un côté ; le
  cours de sortie d'un lac tenu n'est pas contrôlé.
- **Percement** : le plafond de 16 passes arrête un creusement lent en route. L'arrêter
  plus tôt ajouterait des mares.
- **Peindre les contrôles** (étages, biomes, mer) : la jointure `ControlSource` existe,
  sans second fournisseur. Sert un futur mode histoire.
- **Ré-ancrer le sculpt** quand la carte est recuite : aujourd'hui l'écart est rejoué
  sur le nouveau sol.
- **Prochain format de tranche** : retirer les champs d'eau morts ; publier calme,
  dépôt, dureté si un lecteur existe.
- Champs de `WorldspaceForm` jamais lus : les brancher ou les retirer.
- Preuve du déterminisme sur un second compilateur (`docs/DETERMINISM.md`).
- **La première entrée dans un monde neuf** : quatre à cinq minutes sur le MacBook Air
  (§5.6), cachées en partie par la création du personnage (§1.1). Pistes : les 92 s de
  l'érosion fluviale et les 27 s de synthèse ; livrer quelques mondes déjà cuits.

### 6.2 Végétation et sol

- **Du semis à l'objet** (§5.5).
- **Espèces en Forms** : plantes basses et constantes du semis, comme l'herbe et les
  arbres aujourd'hui (§1.7) ; un ensemble par type de zone.
- Éboulis posés d'après le dépôt cuit ; plages de lac.
- Semer des détails sur les chemins (touffes, cailloux).
- Chemins absents du reflet et au-delà de 2 km ; réglages « Paths » non sauvegardés dans
  le plugin de rendu.
- Compression des textures de plantes ; inclinaison par instance ; matière du sol peinte
  à la main.

### 6.3 Eau

- Révélation de la sim : juger l'étendue mouillée, pas seulement le volume (un petit
  creux se révèle trop tôt).
- **Flottabilité** : `Floater` existe sans producteur ; brancher la physique ou le
  retirer.
- Écume des corps cuits (calculée puis annulée) et des rives ; matières d'eau dans la
  simulation (une lave y redevient de l'eau) ; `tint` et `chop` recopiés sans lecteur.
- Sons de source, de cascade et de pluie à brancher.
- Vus et non traités : un nœud de rivière au bord de la fenêtre injecté deux fois ; un
  cours creusé plus bas que sa loi, donc une eau simulée sous l'eau cuite.
- Réunir `WaterVolume` (volumes posés) et `WaterQuery`.
- Gués absents de l'export (`RiverForm`) : du terrain creusé, sans lecteur.

### 6.4 Outillage et tests

- Un seul instrument par question : `SpawnDiagnosticTest` et `landscape-report` se
  recouvrent.
- Chemins et sites : pas de test sur beaucoup de graines pour les règles dures (hors de
  l'eau, sans mur).
- Retirer le code dormant du §5.2.

### 6.5 Chemins et peuplement

- **Ponts** : les traversées de fleuve sans gué et de lac sont des sites de pont, où
  rien n'est bâti ; le chemin s'arrête à l'eau.
- **Villes** (0 à 2 par continent, aucune sur le premier) et **ports** : aucun
  générateur. Aucun replat de 300 m n'existe sur les cartes mesurées : une ville sera
  étagée.
- **Murs restants sur les chemins** : une poignée sur les cinq cartes de travail,
  relevés dans `docs/archive/BATI-JOURNAL.md`.
- Un chemin de porte part du village le plus proche à vol d'oiseau ; il devrait viser le
  réseau. Une carte sans village ne relie pas ses portes. La porte n'a pas de marque sur
  l'écran de carte.
- Réglages des sites et des chemins au pupitre (§1.10).
- Une carte **jouée depuis son plugin** ne publie pas ses chemins au rendu.
- Contenu par cellule sauvage : campements, restes, rencontres.
- Une voisine cuite en cours de partie ne montre ses chemins qu'au changement de carte
  suivant.

## 7. Le chantier, par passe

Un résumé par passe : ce qu'elle a laissé dans le code. Le récit est au journal.

### 7.1 Périmètre

La génération et l'essentiel du peuplement sont livrés ; le semis qui devient des objets
(rochers, troncs, buissons) n'est pas commencé (§5.5).

### 7.2 Comment changer la génération

1. **Mesurer d'abord** (`landscape-report` sur (0,0) et (1,0)), et regarder les images.
2. Corriger dans la règle qui produit le défaut, pas à l'endroit où il se voit.
3. Un changement, une bascule de comparaison si besoin, retirée après l'avis du dev.
4. Version : la table du §1.3. Un test d'empreinte qui bouge doit être voulu.
5. Un gain de vitesse est **bit-exact** : mêmes octets sur plusieurs cartes, donc aucune
   montée de version. Sinon c'est un changement de contenu.
6. Recuire et livrer les cartes de travail dans les dossiers de lancement Release **et**
   Debug : (0,0), (1,0), (0,−1), (−1,0), (−1,−1).
7. Une amélioration de générateur **déplace le monde** sous une partie en cours : elle le
   voit, le dit au joueur et le repose au sec (`docs/ARCHITECTURE.md` §6). Ce qui est
   posé sur la carte sans version propre (bâtisses, sites de donjon) a la sienne :
   `kWorldPlanVersion`, à monter à la main.

### 7.3 Les tests de la carte

- `tests/MapWorldFixture.hpp` : la carte bornée derrière la même couture que le jeu, lue
  dans un cache (`MEADOWS_MAP_CACHE`) ou cuite au besoin.
- `MapBakerTest` : une petite carte de bout en bout (manifeste, vue d'ensemble,
  tranches, lecteur, tranche tronquée), son empreinte de contenu, et la couture de deux
  cartes voisines.

### 7.4 Repères de mesure

Ce que rend `landscape-report` sur les cinq cartes de travail de la graine 1337, bake
v172 (l'eau bouge beaucoup d'une version à l'autre, le relief peu) :

| Carte | Relief par 250 m | Lacs naturels | Cours |
|---|---|---|---|
| (0,0) | 89 m | 32 | 263 |
| (1,0) | 81 m | 32 | 268 |
| (0,−1) | 62 m | 27 | 164 |
| (−1,0) | 72 m | 20 | 210 |
| (−1,−1) | 77 m | 13 | 118 |

Visibilité à la clôture de sa passe (v150), (0,0) / (1,0) : un moyen à moins de 3 km,
92 / 92 % du sol marchable ; le grand et un moyen, 60 / 59 % ; but en vue à l'arrivée
d'une marche, 95 / 94 %.

Les instruments de `SpawnDiagnosticTest` impriment d'autres grandeurs (familles,
transects, vues, neige). Leur première relève, d'octobre, portait sur la carte de
24 km : elle est au journal et ne se compare plus.

### 7.5 La nouvelle base : cartes de 8 km, couche monde, budget d'érosion

- **Le monde de travail est le bac à sable**, une infinité de cartes tirées d'une
  graine. Le paysage continue d'une carte à l'autre.
- Deux couches : le **monde** (lent, continu, il choisit l'étage) et le **rythme** (à
  l'échelle du joueur, relatif à l'étage : ±75 m sur 500 m en plaine).
- Le **budget d'érosion** est une borne dure par texel, lue pendant le balayage : le sol
  calme garde son relief brut, le rude se dissèque.
- La macro analytique est égale à la synthèse hors des côtes : elle sert d'horizon et de
  condition au bord.

### 7.6 Le plan de points d'intérêt

- Les repères viennent d'abord, le sol est sculpté autour. Trois treillis ancrés au
  monde : un **grand** par carte, 16 **moyens**, environ 300 **petits**. Types et
  règles : `docs/POI-CATALOGUE.md`.
- Le grand est toujours une **silhouette** (sommet, aiguille, cratère, cap) ; un canyon
  peut être un moyen, jamais le grand. Près du départ, c'est le **pied** de son flanc
  qui garde ses distances.
- Le moyen est le point d'intérêt de sa **zone** : à son centre, tiré dans la table de
  l'archétype. `PoiPlan` lit `ZonePlan`, jamais l'inverse.
- Les moyens sont reliés par des **marches** : un couloir et un écran, qui cachent puis
  révèlent le but.
- Cascades, canyons et confluences n'existent que sur un cours maître
  (`poiNearestCourse`).

### 7.7 Zones, pupitre, visibilité, et l'eau à sa place

- **Le pupitre** (`TerrainGenTuningForm`) : un seul passage du Form aux paramètres, pour
  le jeu, le cooker et les tests ; l'enregistrement est un patch,
  `mods/terrain-gen.toml`. Un réglage modifié change la clé.
- **Les zones** : 14 archétypes, murs selon l'écart de paliers, portes tirées par paire
  de zones, donc les mêmes vues des deux côtés.
- **Visibilité** : l'instrument lit le sol publié et vise la silhouette. Ce qui cache un
  but est le premier plan, comme voulu ; un couloir ne cache pas.
- **Règles de l'eau nées ici**, que le code cite :
  - une recherche de fond **s'arrête au mur** : au-delà, c'est une autre vallée ;
  - **l'eau possède son fond** : le ruban couvre le fond mouillé, le lit garde la
    largeur de la loi ;
  - un cycle de jonctions se coupe **dans le cycle**, pas en amont ;
  - un affluent rejoint son receveur dès qu'il le longe à eau commune ;
  - un nœud maître n'a **qu'un** porteur, celui de la plus grande aire ;
  - un méandre au col trop mince est recoupé (`breachThinNecks`).
- **Le témoin de cuisson** (`TileBakeParams::witness`) : un point suivi passe après
  passe, sans effet sur le résultat.
- **Au loin** : le maillage grossier reste sous l'eau ; le fond de décor est coupé sous
  les chunks chargés ; les imposteurs sont les vrais arbres (`docs/RENDERING.md` §4.4).

### 7.8 Eau et continents

- **Archipel** : un continent par super-cellule, disque déformé, taille variable, gardé
  dans le cœur de sa cellule.
- **Débit** : `qArea` = aire pondérée par le climat ; une loi de largeur ; un rang par
  point ; des sources typées (résurgence, névé, glacier, lac).
- **Lacs** : la rétention lit le **verrou au col**, un critère local que deux fenêtres
  voisines jugent pareil ; la taille seule basculait.
- **Trois phases** : sol, puis eau sur ce sol, puis creusement. Règle générale apprise
  ici : un consommateur doit être accordé au sol à sa résolution et à son étape.
- **Routage à 8 m** : 16 m enterrait bien plus de cours, 4 m n'apporte rien pour quatre
  fois le prix, 2 m fragmente le réseau en rigoles.
- **La rivière maîtresse de son fond** (`cutGorges`) : un tronçon enterré est ouvert en
  gorge, parois à 56° en profondeur ; une remontée de moins de 6 m fait une retenue
  (`poolMaxDepth`).
- **Percement en bande**, au gabarit du cours : une entaille d'une cellule disparaît à
  l'interpolation.

### 7.9 Le relief de base

- **Une grammaire, trois échelles** : plancher (monde et paliers), formes dessinées
  (points d'intérêt, murs, fleuves), texture (l'archétype seul). La ceinture de massif
  choisit les archétypes, elle ne dessine plus de crêtes.
- Le sol du continent (§1.3) porte cette composition ; `reliefSourcesAt` et le rapport
  la décomposent par source.
- Laissé tel quel, faute d'effet mesuré : adoucir le pied des moyens.

### 7.10 Chemins, villages et hameaux

**Les villages** (`Settlements.cpp`). Choisis sur le sol et l'eau réels : un carré sec,
pente moyenne sous 10°, eau à moins de 250 m, un par 2,5 km au plus. Une terrasse par 3
m de dénivelé environ, huit au plus ; une rue principale en biais qui coupe les talus,
une ruelle par terrasse. Seul le sol est cuit (terrasses, rue principale) : maisons et
ruelles peintes se calculent au chargement (`docs/BATI.md`).

**Les hameaux.** Jusqu'à 15, posés **après** les chemins, chacun au site le plus vide
restant. Tirer d'abord, relier ensuite, du plus proche au plus lointain : la
vérification pendant le tirage vidait un quart de carte. Un hameau dont le sentier
garderait un mur reste debout, sans sentier.

**Le tracé** (`RouteField.cpp`, `PathTrace.cpp`, `PathNetwork.cpp`).

- Un A\* à 8 m, seize directions, qui paie la pente, les virages, les épingles, la
  falaise et l'eau. Heuristique exacte, clés à ordre total.
- **La pente se lit sur 48 m de ligne, pas sur un pas** ; seule, cette règle se trompe
  par des allers-retours, d'où le prix d'une épingle. Ensemble elles font peu de longs
  lacets.
- Le tracé et le profil lisent le **sol fin** : une ravine entre deux points de 8 m
  n'existe pas sur la fenêtre.
- **Le réseau est un** : un chemin posé coûte moins cher à suivre, et le suivre c'est
  être ce chemin, au même niveau. Des liaisons tracées chacune pour soi se tressaient.
- Un chemin garde ses distances avec un autre niveau, et avec lui-même.
- **Il ne monte pas un mur** : renchéri, puis contourné ; une liaison murée que le
  réseau joint déjà n'est pas posée.
- Chemin : pente visée 15 %, banc de 3 m de demi-largeur. Sentier : 20 %, 1,5 m, détour
  borné.

**Le profil et l'eau.** Déblai et remblai bornés ; au-delà de 50 % (60 % pour un
sentier) le chemin s'entaille, jamais de remblai. Il descend au ruisseau et le passe à
gué. La passe d'eau laisse les bancs debout (`pathFloor`).

**D'une carte à l'autre.** Une porte de chemin par ligne au plus (`pathGatesOf`), lue
sur ce que les deux voisines partagent ; chacune y mène son chemin, au même point et au
même niveau. Dans la bande de 96 m (`kMapLineBand`) aucun banc n'est taillé.

**Au sol et en données.** `PathRun` → `PathField` → peinture du sol, herbe couchée,
semis écartés. Un sentier est plus étroit et rompu. `settlements.txt` et les records
`SettlementForm`, `PathForm`, `PathPointForm` portent le reste ; les énumérations
(`PathTier`, `CrossingKind`, `PathFooting`) y sont écrites par valeur : **leur ordre est
le format**.

Mesuré et abandonné : dessiner le village dans le plan avant l'érosion ; interdire les
falaises au tracé (les murs se déplacent) ; chercher les liaisons en parallèle (chacune
lit les précédentes).

## 8. Glossaire

| Terme | Sens |
|---|---|
| Étage, palier | altitude de région (couche monde) ; marche de 60 m d'une zone |
| Calme, rude | familles d'érosion : relief gardé, relief disséqué |
| Porte | passage dans un mur de zone (`GateKind`) ; cours traversant une ligne de carte (`LineGate`) ; chemin traversant une ligne (`PathGate`) |
| Marche | lien du plan entre deux moyens (`PoiEdge`), distinct d'un chemin |
| Chemin, sentier | entre villages et vers les voisines ; vers un hameau |
| Percement | entaille qui vide une cuvette par son col |
| Verrou | profondeur d'une cuvette sous son col ; ou bande protégée d'une ligne |
| Ruban | surface d'un cours publié, largeur comprise |
| Tenu (*pinned*) | niveau d'eau imposé à la simulation |
| Anneau | sol fin des tranches voisines qui touchent la carte |
