# DUNGEON-GEN — génération de donjons cyclique (v1 : les mines)

> Chantier démarré le 2026-08-07. Générateur « à tiroirs » fondé sur la
> cyclic dungeon generation (Dormans / Unexplored) : le même pipeline sert
> mines simples → antres → temples → donjons complexes en changeant des
> DONNÉES (patterns autorisés, récursion, vocabulaire lock/key, creusage),
> pas du code. Verticalité native : salles multi-étages, rampes, puits.
>
> Réalise l'outil « générateur de bases de donjons par règles » du
> MEADOWS-PLAN (§A, P1) : sortie = records/prefabs retouchables à la main,
> jamais un système runtime du monde canonique (décision 6 de l'époque ;
> **renversée** : les donjons sont générés en jeu, §8, et le monde est généré).
>
> **Suite : §8 — plan révisé DONJONS v2 (2026-12-20)**, centré sur les
> espaces partagés (vides, ponts, balcons, vues) et les thèmes de
> donjons. Proposé, pas encore ouvert.

---

## 1. Décisions structurantes (avec le dev, 2026-08-07)

1. **Portée v1 : mine jouable en jeu** — socle headless + outil éditeur +
   une mine explorable (entrée/sortie), nav intérieure comprise.
2. **Multi-étages : étages empilés en Y** dans UN worldspace intérieur
   (cellules XZ partagées, positions absolues). Salles traversantes, puits
   et balcons natifs. Pas de « un worldspace par étage ».
3. **Fonction pure, deux orchestrations** : `bakeDungeon(params) → données`
   est pur et déterministe (§8) ; v1 orchestré par l'outil éditeur
   uniquement. Le seam runtime-Sandbox est conçu, pas construit (le
   pattern terrain-gen : « un seul générateur, deux orchestrations »).
4. **Géométrie v1 : mesh de caverne généré** (champ de densité analytique
   creusé le long du graphe spatial → surface nets par cellule) — pas un
   assemblage de modules. Les modules/kits restent le second backend
   naturel (temples, parties bâties), tiroir ultérieur.
5. **Le donjon n'est PAS un silo** : entrées depuis la landscape scene OU
   depuis des intérieurs (portes ordinaires), même scène/renderer, sortie
   = cellules ordinaires retouchables avec TOUS les outils (LevelEditor,
   scatter, prefabs, végétation…).

## 2. Synthèse de recherche (sources et enseignements)

Sources : Dice Goblin (cyclic dungeon generation), Sersa Victory (les 12
cycle patterns), Boris the Brave (*Dungeon Generation in Unexplored*,
*Enter the Gungeon*, *Graph Rewriting*), thèse Dormans (*Engineering
Emergence*, mission/space grammars), blogs Ludomotion (Unexplored 2 :
génération en couches, *Theory of the Place*, *Tiles to Curves*), VAZGRIZ
(donjons 3D voxel : Delaunay + MST + cycles + escaliers A*).

Enseignements appliqués :
- **Mission / Space / Geometry séparés**, frontières sérialisables, dump
  visualisable à chaque étape (DOT, ASCII).
- **Le cycle est l'unité de design** : deux arcs différenciés entre entrée
  et objectif ; ~12 patterns encodant chacun une intention (lock-and-key,
  two-keys, hidden shortcut, dangerous route, foreshadowing, gambit,
  blocked retreat, altered return, monster patrol, false goal…) ;
  imbrication récursive aux nœuds Room.
- **Pas de moteur de réécriture de graphes généraliste** : la qualité
  d'Unexplored vient de ses ~5000 règles, pas du moteur. Les patterns
  codés en dur comme fonctions + insertion récursive suffisent (§2.11).
- **Grille de nœuds dès le départ** (pas de graphe libre) : la planarité
  par étage est garantie par construction, l'axe étage est libre.
- **Solvabilité = invariant de structure** : les liens lock↔clé sont des
  données du graphe, re-vérifiées après CHAQUE transformation (doctests),
  jamais réparées a posteriori.
- **La verticalité vit dans le graphe** : étage (ou intervalle d'étages)
  sur les nœuds, arêtes typées — la chute est le one-way naturel, le
  balcon un foreshadowing natif. Aucun pattern nouveau nécessaire.

## 3. Architecture

Lib headless `engine/dungeon/` (dans `meadows`, zéro include render —
même statut que `engine/terrain/generation/`). Pipeline D1→D7, chaque
étage une fonction pure testée :

```
D1 MissionGraph  engine/dungeon/MissionGraph   cycles, locks/keys, solvabilité, dump DOT
D2 SpaceGraph    engine/dungeon/SpaceGraph     embedding grille X×Z×étages, corridors
                                               routés (BFS), dump ASCII par étage
D3 CarveField    engine/dungeon/DensityField   SDF analytique : ellipsoïdes (salles),
                                               capsules (tunnels/rampes), bruit 3D parois,
                                               PLANCHERS PLATS par plan de sol
D4 MeshExtract   engine/dungeon/MeshExtract    surface nets sur lattice GLOBALE, chunks
                                               par cellule 64 m raccord au bit près
D5 NavBake       engine/dungeon/NavGrid        grille marchable MULTI-NIVEAUX (CSR),
                                               asset .nvg
D6 Populate      engine/dungeon/DungeonBake    torches en paroi, entrée, AO/teintes
                                               vertex-color échantillonnées dans le champ
D7 Emit          world/dungeon/DungeonRecords  bake → records (live + session)
Outil            game/scenes/DungeonGenTool    panel : bake (worker) → Accept → Export
```

### Décisions d'implémentation notables

- **Surface nets plutôt que marching cubes** (D4) : même contrat (lattice
  globale, coutures bit-identiques entre chunks — doctesté), sans les
  tables de cas ; sommet = centroïde des crossings, meilleure qualité sur
  l'organique. Un quad appartient au chunk qui possède le milieu de son
  arête de lattice.
- **Salles sur le sous-réseau pair** (D2) : x, z pairs — les rangées
  impaires restent des canaux de corridors, sinon le routage (cases
  libres uniquement) s'étouffe.
- **Corridors banals partageables, le reste exclusif** : deux tunnels
  Passage/Dangerous sans lock peuvent se croiser (naturel en mine, sans
  effet sur les locks) ; les corridors verrouillés/cachés/one-way restent
  exclusifs — la topologie D1 survit au creusage.
- **Un saut de rampe réserve son prisme vertical complet** (les cellules
  des deux étages aux deux positions) : sans cela, un tunnel plat routé
  au-dessus d'une rampe devient un balcon sur une goulotte — falaise de
  nav infranchissable (bug réel trouvé par le doctest end-to-end).
- **Planchers plats par plan de sol** (D3) : chaque primitive est coupée
  par `max(sd + bruit, solY − y)` — le bruit ne sculpte que parois et
  plafonds. Salles et tunnels d'un slot partagent le même plan (zéro
  lèvre aux jonctions), les rampes sont des plans inclinés réguliers
  (pente 11/14 ≈ 0,79, marchable), les puits restent des à-pics one-way.
  Sans cela, les lèvres des unions de surfaces courbes bruitées cassent
  la nav (> 0,55 m) à chaque embouchure. **Corollaire : toute primitive
  doit plonger sous le plan de plus que l'amplitude du bruit** (lift =
  0,45 pour tunnels ET salles) — sinon le bruit soulève le fond
  au-dessus du plan et le sol plat se brise en bosses courbes plus
  hautes que le pas de nav (raté à 1 cm près : 0,54 m pour 0,55 de
  limite). Et le **disque de sol plat vaut r·√(1−lift²)** : à 0,85 une
  salle n'offrait que 53 % de son rayon en sol utilisable — les props
  scatterés « spawnaient dans les murs » (seed 1340) et les salles
  paraissaient petites ; à 0,45 le disque fait ~90 % de r.
- **Embedding auto-grandissant** : tous les 8 essais échoués, la grille
  gagne +2 (déterministe) — l'embedding réussit par construction au lieu
  d'échouer seed par seed.
- **La capacité d'une salle est de 4 corridors** (4-voisinage des canaux)
  — trois contraintes en découlent, qu'aucune croissance de grille ne peut
  racheter : AUCUNE salle sur l'anneau extérieur de la grille (une salle
  de bord n'a que 2-3 canaux — les coins étaient les seeds inroutables),
  les sous-cycles ne se greffent que sur des salles de degré ≤ 2 (l'hôte
  monte à 4 pile), et le placement s'ÉTALE avec les tentatives (minRing
  jitté) — un cluster « plus proche slot libre » a la même forme à toute
  taille de grille, grossir ne le desserre pas. Trouvées par le sweep de
  seeds — les échecs d'embedding « impossibles » sont toujours une
  contrainte de degré ou de bord.
- **Un saut d'étage ne partage JAMAIS ses cellules** (paire + prisme
  vertical, même sur un corridor par ailleurs partageable) : son tube
  traverse la colonne en plein vide — tout autre corridor routé par ces
  cellules se fait percer par au-dessus (une bouche de rampe dans son
  plafond, trou infranchissable au lieu d'une jonction — le bug « on ne
  peut pas remonter » de la première session de jeu). **Y compris le
  corridor lui-même** (seed 1336) : le chemin d'une arête ne peut pas
  recouper le prisme de ses propres rampes — validé sur le chemin FINAL
  après routage (valider pendant la recherche la stérilise), rejet =
  nouvelle tentative.
- **La solvabilité est un invariant d'ÉTATS DE JEU, pas de graphe nu** :
  « tout atteignable depuis l'entrée + retour depuis le but » laissait
  des poches piégeuses (un one-way te dépose dans une zone dont la seule
  autre sortie est verrouillée, clé ailleurs). Trop fort dans l'autre
  sens (« retour depuis chaque nœud sans clé ») rejette les poches
  légitimes derrière serrure. Le bon invariant : pour chaque état
  (nœud, clés détenues) atteignable en jouant, le retour à l'entrée
  existe — clés en bitmask, espace d'états minuscule, doctesté (« rejects
  a strandable pocket »).
- **Le but s'ancre AVANT le reste, loin et profond** (retour dev,
  2026-08-14 : « l'objectif était un couloir plus loin ») : l'ordre
  Unexplored — épingler entrée ET but aux extrémités (coin opposé de la
  grille, étage le plus profond : une mine descend vers son trésor), puis
  étirer la boucle entre les deux. Le placement « au plus près du
  parent » seul agglutine TOUT autour de l'entrée, but compris. Les arcs
  du cycle principal sont aussi rembourrés (+2 salles) : un arc court
  d'une salle vers le but du donjon = donjon trivial. Doctesté (« goal
  anchors far and deep », 30 seeds).
- **Sortie de service** (retour dev, 2026-08-13) : le raccourci de salle
  du boss à la Skyrim — un nœud Key accroché au Goal + une arête Locked
  vers l'entrée, entièrement au niveau du graphe de mission
  (`MissionParams.serviceExit`) : la grille se voit à l'aller depuis
  l'entrée, le levier ne s'atteint que par le trésor, la machinerie
  barrière/levier existante fait le reste sans une ligne de plus.
- **NavGrid en sphere tracing** : la marche en colonne saute
  `|d| − marge` d'un coup dans la roche et l'air profonds (le SDF minore
  la distance, marge 1 m pour le bruit de paroi), pas fins de 0,25 m
  seulement au dernier mètre — bake nav ~10× plus rapide, résultat
  identique.
- **Nav multi-niveaux** : plusieurs sols par colonne XZ (CSR
  `{floorY, clearance}`), bakée du MÊME champ que le mesh (aucun
  désaccord possible). `world::InteriorNavigator` (A* colonnes×niveaux,
  `maxStep` 0,55 — les rampes passent, les puits non) derrière
  l'interface `nav::Navigator` inchangée.

### Identités et re-Accept

- `dungeonId` = famille `7e88a112-…` clé = seed (slot suivant du schéma
  TerrainGenTool) ; le guid du donjon EST celui du worldspace intérieur.
- Tout record/asset dérive par `Guid::combine(dungeonId, {index, salt})`
  → re-Accept = PATCH des mêmes records, jamais de doublon (doctesté) ;
  les retouches manuelles survivent en couche au-dessus (§5).
- Les records sont stagés DEUX fois : LIVE dans la base résolue (la
  session courante peut streamer/voyager immédiatement — le précédent
  `materializeCell`, plus `WorldModel::indexReference` pour les
  références) ET en drafts d'EditSession (l'export shippe un mod
  ordinaire). L'ordre est important : le draft de session AVANT l'ajout
  live, sinon `forms.find()` masque la création (règle « shadowing »
  d'EditSession::createForm).

### Assets

- `.cmesh` (`engine/assets/CookedMesh`) : MeshData verbatim, magie CMSH +
  version format + version contenu (kDungeonBakeVersion). Distinct de
  glTF à dessein : le decode glTF de MeshCache recentre au sol et bake
  l'AO disque — faux pour des chunks alignés cellule. Le MeshCache charge
  les `.cmesh` tels quels (surcharge « version-blind » : un mesh shippé
  est un mesh ; seul le producteur exige sa version).
- `.nvg` (`engine/dungeon/NavGrid`) : la grille de nav, chargée au
  `performTravel` vers un worldspace intérieur via son `NavGridForm`.

## 4. Invariants respectés

- §2.10 : `engine/dungeon/` headless (lib meadows, prouvé par le simlink
  et les doctests) ; seul changement render = 6 lignes de branche
  `.cmesh` dans MeshCache::decode.
- §2.11 : réutilise WorldspaceForm/CellForm/ReferenceForm, cellGuidFor/
  materializeCell, EditSession/exportPlugin, Guid::combine, core::Rng,
  CellStreamer, DoorForm/MarkerForm/LightForm, nav::Navigator, le pattern
  TerrainGenTool. Nouveaux mécanismes uniquement là où rien n'existait :
  volumique (D3/D4), nav multi-niveaux, format .cmesh/.nvg.
- §5 : sortie = un mod TOML ordinaire ; le thème/tuning deviendra une
  Form moddable (tiroir).
- §8 : `bakeDungeon` bit-identique par (seed, params) — doctesté ; Rng
  seedé, aucune horloge.

## 5. Tests (tous headless, `tests/Dungeon*`, `CookedMeshTest`)

- Mission : déterminisme, solvabilité des 5 patterns × 50 seeds, mix
  récursif × 100 seeds, lock sans clé rejeté, piège one-way rejeté.
- Space : déterminisme + solvabilité re-vérifiée après embedding × 60
  seeds, salles sur slots distincts, salles hautes, chutes verticales
  seulement sur one-way et vers le bas, entrée en bordure étage 0,
  échec propre (graphe vide) si ça ne rentre pas.
- Density : salles/corridors creusés, roche pleine au large, pureté,
  gradient vers la roche.
- Mesh : sphère fermée (chaque arête partagée par 2 triangles),
  orientation cohérente, RACCORD ENTRE CHUNKS (union fermée), mesh vide
  hors volume, déterminisme.
- Bake : cellules locales, couleurs bornées, pas de doublon de cellule,
  bit-identique par seed, entrée dans la salle d'entrée étage 0.
- Nav : deux sols au même XZ, pas de chemin sans rampe, chemin par la
  rampe, round-trip .nvg + refus de version, **mine bakée marchable de
  l'entrée à l'objectif** (le test end-to-end qui a trouvé les deux
  vrais bugs : balcons de rampe et lèvres de planchers), **jonction
  couloir→rampe sans ressaut** (profil de sol scanné, > 0,35 m interdit),
  **toute ancre gameplay sur un sol nav** (la mine par défaut de l'outil,
  toutes familles).
- Records : émission complète (worldspace/cellules/statics/nav/portes),
  live + session, re-Accept = patch sans doublon, export = plugin,
  ennemis stagés aux positions du bake.

## 6. État & reste à faire

- ✅ Briques 1-10 : pipeline complet, outil, câblage scène, nav — 36
  doctests donjon verts (~110 k assertions), suite complète verte.
- ✅ Brique 12 — populate gameplay v1 (2026-08-13) : les nœuds du graphe
  de mission deviennent des objets jouables. `bakeDungeon` émet des
  ancres (`barriers`/`levers`/`chests`/`oreVeins`/`enemySpawns`/
  `npcSpawns`) ; `stageDungeonRecords` les instancie depuis le
  **mine-kit** (`game/data/base/mine-kit.toml` : MineBarrier, MineLever,
  MineChest + loadout, OreChunk, MineHermit + dialogue ; les ennemis
  réutilisent le Bandit du village, hostile via `Faction.Bandits`).
  Le couple levier→barrière est apparié sans état : la barrière a pour
  guid `barrierForLever(leverRef)` (combine), inversé par la scène au
  moment du [E]. Deux `PromptKind` ajoutés (`Container` : loadout roulé
  paresseusement dans l'Inventory puis écran de transfert — un coffre
  vidé reste vidé via la couche pending ; `Lever` : la barrière est
  détruite + `disableReference`, toast loc). Torches : 13 m / 4.8
  (retour dev).
- ✅ Retours de la première session de jeu (2026-08-13) : **sortie de
  service** (cf. §3) et **densité de peuplement** — ennemis par salle
  (chance paramétrable, `enemyChancePerRoom` 0.45), filon GARANTI dans
  chaque cul-de-sac + filons bonus (`bonusVeinChancePerRoom` 0.25),
  scatter déterministe par seed hors du centre des salles.
- ✅ Session seed 1340 (2026-08-14) : `MiscItemForm`/`ArmorForm`
  n'avaient AUCUNE catégorie spawnable (`registerCoreCategories`) — les
  références de filons étaient ignorées en silence par le CellLoader
  (bug du monde préexistant, révélé par les donjons) ; et le disque de
  sol des salles corrigé (cf. leçon planchers).
- ✅ Les ennemis invisibles (2026-08-14) : `NpcSpawner` ancrait TOUT
  acteur (et les markers de patrouille) à `render::terrain::height` —
  dans un intérieur, les bandits étaient téléportés à l'altitude du
  terrain extérieur au-dessus de la mine. Gate `interiorMode` posé
  (le y auteuré est absolu en intérieur). **Règle générale à retenir :
  toute consommation de `terrain::height` côté scène doit être gated
  par `interiorMode`** — troisième membre de la famille après le
  TerrainNavigator (nav) et le ground-snap du streaming.
- ✅ Session 2026-08-14 (bandits statiques + réalisme) : **marqueurs de
  patrouille stagés par salle** (sans marqueurs `patrol` chargés, les PNJ
  n'errent jamais — figés, cône de vision immobile, détection quasi
  nulle) ; **le levier de service dans le corridor, juste derrière sa
  grille** (le raccourci Dark Souls : tirer, et on est déjà à la porte) ;
  **greffe « sucette » des sous-cycles** (un couloir intermédiaire vers
  un hub qui porte le cycle) : distribution des degrés 2 > 3, plus
  aucune salle à 4 sorties — « les couloirs mènent quelque part » ;
  relief accentué (jitter 1,5, wobble 2,0).
- ✅ **La marchabilité est un invariant de génération VÉRIFIÉ** : après
  le bake nav (avant le maillage coûteux), un flood-fill valide que
  toutes les salles sont atteignables depuis l'entrée (chutes autorisées
  vers l'avant) et que l'entrée se re-rejoint EN MONTÉE depuis le but et
  chaque levier ; un embedding fautif est re-roulé (germe d'espace
  re-dérivé, déterministe). Motif : trois sessions de jeu ont trouvé
  trois pièges géométriques distincts un seed à la fois — la classe
  entière est close par l'invariant, plus par les correctifs. Règle
  géométrique ajoutée au passage : **une rampe ne touche jamais une
  salle** (l'enveloppe d'air d'une grande salle avale la fin de la rampe
  qui plane alors au-dessus du sol) — les rampes relient des cellules de
  canal, les salles s'abordent à plat.
- ✅ Naturalisation (proposition dev 2026-08-14) : **jitter de hauteur
  par slot** (bruit 2D lissé ±1,2 m, partagé par tous les étages d'une
  colonne — l'écart d'étages reste exact) : les salles d'un même étage ne
  sont plus à niveau, les couloirs deviennent des pentes douces ; et
  **ondulation des couloirs** façon branches du TreeGenerator (point
  médian décalé latéralement ±1,5 m par segment, haché par seed) — sous
  le rayon du tube pour que l'axe nominal (torches, waypoints) reste
  dans l'air. **Les rampes restent droites** : leurs deux plans de sol
  articulés au coude créeraient une marche de nav — et un escalier de
  mine se creuse droit. Tout l'aval (mesh, nav, records, portes) en
  hérite via slotCenter/le champ, zéro changement ailleurs.
- ✅ Compactage (retour dev 2026-08-14, « trop grand, couloirs trop
  longs ») : métrique resserrée (cellSpacing 14 m, floorSpacing 11 m,
  salles r 6-9), rembourrage du cycle principal +1 (au lieu de +2),
  arcs longs ≤ 2 salles. La grille de la sortie de service se place à
  l'embouchure CÔTÉ ENTRÉE (visible dès la salle d'entrée, sortie
  lisible d'un regard une fois le levier tiré).
- ✅ Session 2026-08-14 (marche en bas des rampes + ennemis re-disparus) :
  un seul diagnostic pour les deux. **La poche sous-rampe** : la calotte
  terminale du tube plat qui débouche sur la cellule basse d'une rampe
  creuse ~2 m d'air PLAT sous le sol montant de la rampe ; le sol y reste
  au niveau du couloir puis rattrape le sol de rampe d'un coup — ressaut
  ~0,5 m, juste au-dessus du step-up Jolt (0,4) et juste sous la tolérance
  du validateur nav (0,5), donc génération acceptée ET saut obligatoire.
  Correctif dans le champ : **une rampe coupe tout air sous son plan de
  sol dans sa bande XZ** (`Pipe::cutsBelow` ; légitime car les cellules
  de rampe sont revendiquées exclusivement), la coupe strictement bornée
  à l'emprise du segment (un clamp de t étendrait le sol de chaque
  demi-tube au-delà de ses bouts et falaiserait la section d'en dessous) ;
  et l'interpolation du sol des tubes passe en **projection horizontale**
  (la projection sur l'axe incliné décalait le plan de sol près des
  extrémités — c'est ce décalage qui masquait la poche au validateur).
  **Les ancres gameplay sont désormais validées par la grille nav au
  populate** : scatter re-tiré jusqu'à un sol nav (8 essais, repli centre
  de salle), milieux Dangerous rabattus sur la cellule marchable la plus
  proche, gardien/mineur vérifiés — c'était la cause des « ennemis
  disparus » : le scatter pouvait sortir du disque de sol érodé par le
  bruit (et re-jitté), l'acteur spawnait dans la roche. **Les barrières
  s'ancrent au centre d'une cellule du corridor** (jamais déplacé par le
  wobble — un milieu de segment peut être à 2 m de l'axe creusé, la
  grille dans le mur), cellule à voisins plats préférée. Le log d'Accept
  compte désormais ennemis/filons/patrouilles. Deux tests neufs :
  jonction de rampe sans ressaut (> 0,35 m interdit le long du parcours),
  et « toute ancre a un sol nav » sur la mine par défaut de l'outil.
- ✅ Re-Accept = mise à jour LIVE (demande dev 2026-08-14) : le `Stager`
  passe en add-**or-update** — un record déjà résolu (mod exporté d'une
  session antérieure) est réécrit en place par réflexion
  (`FormDatabase::getMutable`, l'écoutille outil-seulement que le
  commentaire d'index §2.2 prévoyait ; ré-indexation de cellule via
  `WorldModel::unindexReference` si la référence change de cellule).
  Une famille qui RÉTRÉCIT (moins d'ennemis, moins de cellules) voit ses
  restes désactivés (`enabled=false`, live + brouillon d'export) par
  balayage des guids contigus au-delà du nouveau compte — leviers/
  barrières balayés par lockId borné. Donc : re-générer le même seed met
  la session courante au niveau du nouveau bake, warning de l'outil
  reformulé (« Export again or the next session reloads the old
  version »). **Sémantique de propriété** : le générateur possède TOUS
  les champs de SES records — une regen écrase les retouches manuelles
  faites sur eux (y compris un `enabled` manuel). Le travail manuel qui
  doit survivre aux regens = des AJOUTS (nouvelles références, scatter,
  prefabs — guids propres, jamais touchés) ou des retouches dans un
  plugin séparé chargé APRÈS le mod du donjon (couche §5,
  dernier-écrivain-gagne — la vue de conflits les montre). Limite
  connue : si le donjon était déjà chargé/visité dans la session, les
  entités spawnées ne se rafraîchissent qu'au prochain voyage.
- ✅ Grille en diagonale (retour dev 2026-08-14, seed 1337) : une
  barrière posée sur un VIRAGE du corridor est orientée sur la
  bissectrice et doit couvrir la diagonale de la jonction, plus large
  que le tube droit. Les ancres portent une largeur (`Anchor.width`) :
  les verrous ordinaires préfèrent une cellule DROITE (segments
  alignés) près de leur cible, la sortie de service garde la proximité
  de l'embouchure (lisibilité d'abord) et sa grille s'élargit ×1,6 sur
  un virage.
- ✅ Le PNJ qui disparaît à l'approche (seed 1338, 2026-08-14) : QUATRE
  membres oubliés de la famille `terrain::height`/interiorMode, tous du
  côté mouvement. Un PNJ immobile restait visible ; son premier tick de
  déplacement (errance/perception à l'approche du joueur, combat)
  re-snappait son y à l'altitude du terrain EXTÉRIEUR → téléporté hors
  de la mine. Gates posés : `NpcMovement` (les deux fonctions de
  locomotion — en intérieur, sonde de collision vers le bas via
  `groundAt`, nouveau helper partagé), le point de fuite de
  `NpcCombatController` (but de chemin : même étage en intérieur),
  l'ancre de package de `NpcScheduleController` (y auteuré absolu en
  intérieur), et `FollowerController::teleportNear` (rattrapage /
  arrivées de voyage — `FollowerContext` porte désormais interiorMode +
  physics). Audit exhaustif fait : StreamingController (skipsSnap
  intérieur) et SceneEditor (branche interiorMode) étaient déjà gatés ;
  TerrainSculptTool/MapRaster/TerrainCollision sont extérieurs par
  nature. La règle reste : **tout `terrain::height` côté scène est gated
  par interiorMode, sans exception** — le sol intérieur, c'est la mesh
  de collision. Complément (bandit marchant au plafond) : un raté de la
  sonde (bouche de couloir donnant sur l'air d'une salle haute, sol
  11 m plus bas hors de portée) n'est PAS « rester sur place » mais
  **un bord de vide : le pas est refusé** (`groundAt` retourne false,
  les deux movers annulent le déplacement horizontal) — un PNJ
  cinématique ne tombe ni ne marche sur l'air ; le balcon redevient ce
  qu'il doit être, un poste d'observation.
- ✅ Bandits dans les murs (2026-08-14) — le rayon d'agent : la NavGrid
  0,5 m ne connaissait que le dégagement VERTICAL ; une colonne à 10 cm
  de la roche est « marchable », donc l'A* longeait les murs et le
  scatter posait des capsules à moitié dans la paroi. Réponse = étendre
  le système existant, PAS Recast (qui reste le tiroir différé) :
  `NavGrid::airAt`/`wallAdjacent` (8-voisins, air à hauteur d'homme) ;
  l'`InteriorNavigator` paye une **surtaxe murale** (+2 cellules) sur
  les colonnes collées — le chemin se centre où le tube est large, les
  passages étroits (couloirs Hidden ~1,3 m) restent traversables car
  c'est un coût, jamais une érosion (une érosion aurait déconnecté les
  raccourcis cachés) ; et les ancres d'ACTEURS (ennemis, gardien,
  mineur, scatter ennemi) exigent une colonne `standable` (marchable ET
  non murale) — les props (filons, coffres, torches) gardent le droit de
  coller aux murs. Le test d'ancres vérifie standable pour les familles
  d'acteurs.
- ✅ Bandit « dans le plafond » (seed 1338, 2026-08-14) — diagnostic par
  dump nav headless (colonnes empilées sol −1 + niveau intermédiaire) :
  les « étagères fantômes » sont en réalité **le flanc des rampes** — à
  la jonction basse, le tube de la rampe déborde latéralement dans le
  volume du couloir et son sol y forme une poche-balcon ~1,75 m
  au-dessus du sol, qui se lit « dans le plafond » depuis le couloir.
  Trois garde-fous (les deux premiers posés au passage) : la coupe
  sous-rampe devient une **dalle bornée en profondeur** (un demi-espace
  tranchait de vraies étagères plates dans le plafond des espaces plus
  profonds croisés par la bande) ; le **budget de la sonde de sol passe
  à 1,8 m** (1,2 au-dessus + 0,6 sous les pieds = une marche — l'ancien
  3 m laissait un PNJ descendre d'un coup sur une surface 2 m plus bas à
  travers une ouverture) ; et la poche est naturellement évitée par
  l'A* (cul-de-sac surtaxé) et par les ancres (`standable`). Les ancres
  du 1338 re-vérifiées saines une à une — le bandit perché venait du
  staging d'un build antérieur : re-Accept requis après chaque
  changement de génération.
- ✅ Bandit ENFONCÉ dans un mur (1337 minimal, capture du dev,
  2026-08-14) : ancres re-vérifiées saines sur sa config exacte → le
  bandit y est entré en MARCHANT, par deux failles du mouvement direct :
  (1) la sonde de sol acceptait un impact jusqu'à +1,2 m au-dessus des
  pieds — en marchant vers un mur elle accrochait l'évasement de sa
  BASE et faisait grimper le PNJ dans la roche tick après tick ; un
  impact au-dessus du budget de marche (+0,5 m) refuse maintenant le
  pas ; (2) `steerBlocked` ne lançait qu'UN rayon central à hauteur de
  poitrine — en incidence rasante sur un mur incurvé, le rayon glisse
  parallèle pendant que l'épaule de la capsule s'enfonce ; trois rayons
  couvrent désormais la largeur (centre ± 0,35 m perpendiculaire).
  Morale pour un PNJ cinématique en caverne : le sol ET les murs se
  testent à chaque pas — la sonde verticale borne les deux sens
  (−0,6/+0,5), les rayons horizontaux couvrent la capsule. Complété
  (retour dev : « ils entrent encore trop dedans ») par une
  **dépénétration active à chaque pas** (`resolveWallOverlap`, intérieur
  seulement) : huit sondes horizontales à hauteur de poitrine, tout
  impact plus proche que le rayon de capsule + marge (0,5 m) REPOUSSE le
  PNJ le long de la sonde — couvre les recouvrements rasants que les
  rayons directionnels ne voient pas ET le suivi de chemin qui coupait
  les coins entre waypoints (qui, lui, n'avait aucun test mural).
- ✅ Fuite vers la sortie (demande dev 2026-08-14) : en intérieur, un
  combattant brisé fuit vers **l'entrée de la mine** plutôt que « 12 m à
  l'opposé » (qui l'envoyait souvent au fond d'un cul-de-sac). Le point
  de sortie est le marqueur d'arrivée du dernier voyage, mémorisé par la
  scène (`interiorArrival`) et passé par `NpcContext.interiorExit` ;
  repli sur la fuite simple quand la sortie est derrière l'attaquant
  (produit scalaire) ou déjà atteinte (< 6 m). Le re-path de 0,8 s
  réévalue la condition en continu — si le joueur coupe la route, le
  bandit repart en fuite directionnelle. **Et il passe la porte** (suite
  demandée) : arrivé à < 3 m de la sortie, il est despawné et sa
  référence désactivée par la couche pending (§2.11 — il reste absent au
  re-entry ET dans les saves) ; si le joueur sort **dans les 20 s**, le
  fuyard réapparaît dehors (spawn transient sans cellule, ~14 m passé la
  porte, échelonné/alterné par fugitif, ancré terrain) — au-delà, fuite
  réussie. Chaîne : `Npc.escapedInterior` (posé par le flee du combat) →
  balayage `updateNpcs` (disable + destruct + horodatage
  `interiorEscapes`) → respawn au `performTravel` sortant. **Protocole
  de destruct appris à la dure (SIGSEGV du playtest)** : détruire une
  entité PNJ en pleine frame exige de purger d'abord TOUS les handles
  tenus — les `combatTarget` des autres PNJ ET le lock-on du joueur
  (`FollowerController::disengage`, factorisé du purge d'`onDeath`) — et
  de retirer l'entrée `Npc` de la liste du director AVANT le destruct
  (le reste de la frame parcourt cette liste). Et **ses blessures le
  suivent dehors** : la base `health` est capturée à la porte et
  re-seedée par l'idiome du Spawner (`setBaseValue` +
  `initializeCurrent` — écriture de persistance §2.9, pas une mutation
  gameplay) — **APRÈS `refreshNpcs`** : `finalizeActorSpawn` →
  `initializeActorStats` remplit les vitals de tout acteur frais, un
  re-seed fait avant est écrasé (trouvé au playtest : fugitifs revenus
  à pleine vie). **Et pas d'amnésie** (retour dev) : le fugitif re-sort
  avec sa `Perception` en Alert épinglée sur la porte et le joueur en
  `combatTarget` — sa santé étant sous le seuil de courage, le
  contrôleur de combat reprend la fuite dès le premier tick (aucun état
  « fuite » à transporter : la règle courage/santé le re-dérive).
- ✅ Brique 11 — validation IN-GAME (le dev) : ouvrir l'éditeur dans la
  LandscapeScene, panel « Dungeon generation » → Bake mine → Accept
  (porte posée à la caméra) → entrer par la porte : collision (fastCook
  sous fade), torches (froxels), parcours, PNJ éventuel (nav intérieure),
  re-Accept, Export + rechargement. Vigilances notées : `giOccluder` du
  chunk concave (fallback = flag par form), perf du cook Jolt (M1 Air),
  budget lumières si torches trop denses.

## 7. Revue des différés — CLÔTURE DU CHANTIER (2026-08-14)

Chantier **CLOS** : v1 des mines jouable, validée par les sessions du dev
(mission→espace→caverne→nav→records, objectifs, sortie de service,
ennemis/patrouilles, fuite et fugitifs), mergée dans `develop`
(`07f976d`). Chaque différé accumulé est arbitré ci-dessous : promu,
maintenu avec déclencheur nommé, ou absorbé. Rien d'abandonné — tous les
seams tiennent.

**PROMUS (les deux prochains tiroirs, actés avec le dev) :**
- **`DungeonThemeForm` + variante antre** : thème moddable (§5) —
  matériaux, pools de props/spawns (bandits variés/nommés, l'ennui des
  clones), tuning de creusage par type. Mine/antre/temple = données.
- **Intégration quêtes/économie** : le donjon comme cible de quête
  (le condition evaluator et les alias existent), minerai récoltable
  par outil (mining) et vendable — absorbe le « filons par outil » du
  populate.

**MAINTENUS, déclencheur nommé (on n'ouvre pas sans lui) :**
- *Les 7 autres cycle patterns* — premier donjon dont l'intention de
  gameplay n'est pas couverte par les 5 (l'API pattern est générale).
- *Second backend géométrie (modules/prefabs à connecteurs)* — premier
  donjon BÂTI (temple, ruine) où la caverne organique détonne ; même
  SpaceGraph derrière.
- *Éboulement joué (BlockedRetreat)* — besoin d'un one-way MIS EN SCÈNE
  (trigger + fx + son) plutôt que géométrique.
- *Clés-objets en plus des leviers* — premier donjon à clé d'inventaire
  (le vocabulaire lock/key du mission graph est déjà prêt).
- *Orchestration runtime Sandbox* — le mode Sandbox lui-même ; rupture
  de la décision 6 à faire valider explicitement ce jour-là.
- *Lacs/rivières souterrains* — rouvrir l'eau en interiorMode (chantier
  rendu) ; premier donjon aquatique.
- *Portals d'occlusion* — perf M1 Air MESURÉE en donjon dense (aucune
  plainte sur les mines actuelles ; on ne pré-optimise pas).
- *Recast/Detour réel* — besoin dépassant la grille + rayon d'agent :
  obstacles dynamiques nombreux, agents de tailles variées, chemins
  lissés. La NavGrid couvre la v1 et reste le format d'échange.
- *Décimation border-locked des chunks* — budget tris dépassé mesuré.
- *Triplanaire roche, minerai émissif* — passe de direction artistique
  des intérieurs (avec le texturé stylisé).
- *Fugitifs : effets actifs non transportés* (poison en cours, posture,
  buildup — seule la santé suit) — premier cas de jeu visible.
- *Re-path par rampe d'un poursuivant bloqué au bord d'un balcon* —
  observation en jeu (jamais rapporté à ce jour).
- *Entrée depuis un intérieur existant* (la liste d'ancrages le permet,
  jamais exercé) — première cave-sous-maison authorée.

**LIMITES DOCUMENTÉES (assumées, pas des tiroirs) :**
- Balayage des restes levier/barrière borné aux lockIds < 64 (générés
  en interne, toujours petits).
- Les fugitifs re-spawnent en références transient (disparaissent au
  voyage suivant) — voulu : une rencontre, pas un état du monde.

---

## 8. DONJONS v2 — plan révisé (2026-12-20)

> Plan PROPOSÉ, pas encore ouvert en chantier : rien n'est construit. Il
> part d'une critique de la v1 par le dev (« ne crée pas de donjons
> intéressants ») et de deux passes de recherche. Priorité fixée par le
> dev : **de véritables espaces souterrains** — des vides où l'on voit
> les ponts et les couloirs qu'on parcourra, des salles sur deux étages
> ou plus avec balcons. Les bulles reliées par des tunnels restent
> permises, comme une loi de tracé parmi d'autres.

### 8.1 Critique de la v1

À garder tel quel : la fonction pure déterministe, la solvabilité sur
les états de jeu, la marchabilité validée par la nav, la nav
multi-niveaux (deux sols au même XZ : c'est ce qui rend les ponts
possibles), le maillage par cellule, les records et le re-Accept,
l'outil. Le défaut de la v1 est l'absence de vocabulaire de contenu.

- **Mission** — une douzaine de nœuds par défaut ; 5 motifs tirés
  uniformément ; sous-cycles greffés en « sucette » (appendices, jamais
  entrecroisés avec le cycle principal) ; tous les nœuds `Room`
  identiques (ni rôle, ni obstacle, ni intensité) ; un seul verrou
  (grille + levier), clé toujours à un pas de la serrure ; `Hidden` =
  tube plus étroit, `Dangerous` = un ennemi au milieu du couloir. Le §2
  écartait le moteur de réécriture parce que « la qualité vient des
  règles » — mais les règles n'ont pas été écrites non plus.
- **Espace** — une salle = un slot de 14 m, donc une seule taille ;
  placement « slot libre le plus proche du parent » et BFS orthogonal,
  sans intention spatiale ; le « balcon = foreshadowing natif » du §2
  n'est construit par rien ; salles hautes tirées à 25 % sans raison ;
  la verticalité ne vit que dans les couloirs.
- **Géométrie** — ellipsoïde à sol plat + capsule de 2,2 m + un seul
  bruit. Ni piliers, ni corniches, ni gouffres, ni ponts, ni eau. Une
  salle est une bulle fermée, un couloir un tube dans la roche pleine :
  **rien ne traverse jamais un vide**, donc aucune vue.
- **Peuplement** — tirages par salle (ennemi 45 %, filon en cul-de-sac,
  torche tous les 13 m) ; aucune rencontre composée ; thème codé en dur
  (`DungeonThemeForm`, promu au §7, jamais construit).

### 8.2 Recherche (2026-12-20)

Fiabilité : *lu* = page ouverte ; *mémoire* = rappel non vérifié, à
revérifier avant de régler un chiffre dessus.

- **Unexplored 1** (lu — Boris the Brave ; Dormans sur gamedeveloper) :
  grille 5×5 de nœuds jamais déplacés ; **24 cycles majeurs** (dont
  hub à trois leviers, lac dont la rive est la boucle) ; puis cycles
  mineurs, règles d'allongement et de culs-de-sac ; nœuds abstraits
  (`Obstacle`, `Lock/Key`) résolus TARD ; salles typées (bibliothèque,
  forge, prison) avec leurs règles d'intérieur. Verrous : durs ou doux
  (la lave se traverse, au prix fort), périssables, temporaires, à sens
  unique (« valves ») ; verrous sans solution garantie permis hors du
  chemin principal seulement.
- **Unexplored 2** (lu — « Theory of the Place », « Tiles to Curves ») :
  un site = approche → chemin → antichambre (rencontre contournable) →
  seuil gardé → lieu → coffre-fort, plus entrées secondaires et repères
  visibles ; gabarits de structure authorés, transformés par couches
  (structure, rôles, thèmes). La logique reste sur grille, l'aspect
  organique vient d'une déformation après coup.
- **Bloodborne, donjons du Calice** (lu — wiki Tomb Prospectors) :
  **pas de génération à l'exécution** : ~2 300 cartes stockées,
  montées à partir de ~30 archétypes de salles. C'est notre cas
  (générer hors ligne, puis retoucher). Trois **niveaux de hauteur**
  discrets ; chaque salle déclare ceux qu'elle occupe et à quel niveau
  sont ses portes ; escaliers et échelles typés par transition, échelle
  absente = chute à sens unique. Salles retenues : balcon (rectangle à
  piliers, haut et bas), pont entre deux balcons, pont-levis à levier
  sur plateforme latérale, salle ronde à 2-3 étages percée vers le bas,
  jardin (plateforme centrale, anneau de balcons, ascenseurs), **faille
  à ponts empilés** traversant tous les niveaux, couloirs surplombés
  d'un balcon atteint plus tard. Squelette : la grille de sortie est à
  côté du point d'arrivée, son levier au fond de la boucle. Les rites
  changent le contenu, jamais la géométrie. Critique (lu — M. R.
  Johnson) : balcons qui ne mènent à rien, culs-de-sac sans butin,
  routine levier-porte, défauts d'assemblage (échelles vers nulle part).
- **Deep Rock Galactic** (lu — « Below Decks », éditeur communautaire) :
  119 gabarits de salles faits main, en primitives ; bruit réglé **par
  surface** (sol, mur, plafond) ; frontière externe bruitée et **noyau
  interne protégé** ; orbes aléatoires (creuser ou combler) ; piliers
  additifs ; sorties typées ; gabarits fusionnables en une très grande
  caverne ; bruit, débris et palette par biome.
- **Assemblage par tuiles** (lu — DunGen, Warframe, Trial Chambers,
  Remnant 2) : porte = socle typé avec un habillage « connecté » ET un
  habillage « bouché » ; sur-décorer puis garder un sous-ensemble ;
  injection de pièces faites main à une profondeur normalisée ;
  « épine fixe, organes aléatoires » ; couloirs volontairement
  quelconques, identité portée par quelques lieux forts ; un trait
  visuel fort par thème.
- **Mises en scène** (lu — source de Brogue) : blueprints en données
  qui choisissent leur site (cul-de-sac, vestibule, taille) et placent
  leurs éléments par relations (« loin de l'origine », « en vue de »,
  « dans le mur ») ; une serrure sous-traite sa clé à un blueprint
  porte-clé. **metazelda** (lu) : intensité par nœud en dents de scie,
  clé posée au pic d'intensité du palier précédent.
- **Vues** (lu — Totten ; analyses d'Elden Ring) : perspective et
  refuge (le refuge suivant doit être visible depuis le courant) ; une
  porte fixe la caméra, donc la vue se compose dans son axe ; un but
  centré se lit obligatoire, désaxé optionnel ; l'architecture comme
  chemin (corniches, entablements). **Aucun générateur publié ne
  produit délibérément des surplombs** : dans les jeux livrés ils
  viennent de pièces authorées. Nous devrons donc le VÉRIFIER après
  placement (§8.3, vues).
- **Kits Skyrim** (lu — Burgess) : gabarit de porte unique, empreintes
  multiples les unes des autres, sous-kits de puits pour l'empilement,
  identité par mélange de kits et quelques pièces uniques.
- **Milieux réels** (résumés d'articles + mémoire) : karst en arbre
  d'affluents convergeant vers un collecteur, tubes ronds, canyons
  étroits qui descendent, chambres aux jonctions agrandies par
  effondrement, niveaux empilés (hauts secs, bas actifs) ; glace :
  canyon à méandres, descente en marches de 1 à 5 m, moulins ; mine :
  niveaux réguliers, galeries suivant le filon, travers-bancs,
  montages et descenderies, chambre d'extraction.

### 8.3 Principe central : l'espace partagé

**Un nœud de mission n'est plus une salle.** C'est une **station** :
un sol marchable (fond, corniche, balcon, palier, tablier de pont)
portant un plan de sol, à l'intérieur d'un **espace**. Un espace est un
vide qui occupe plusieurs slots et plusieurs étages et héberge
plusieurs stations ; la bulle de la v1 est l'espace à une station.

- **Arêtes internes** (visibles d'un bord à l'autre) : pont, corniche
  le long de la paroi, escalier ou rampe à flanc, échelle, saut vers le
  bas (le sens unique naturel). **Arêtes externes** : les tunnels de la
  v1, avec des profils (§8.4).
- **Un cycle se plie dans un espace** : ses deux arcs passent sur des
  rives ou des niveaux opposés du même vide. On voit l'autre arc en
  marchant le premier — le cycle devient lisible, ce que la v1 ne
  montrait jamais.
- **Familles d'espaces paramétriques** (C++, une fonction par
  famille) : *faille* (vide linéaire, ponts empilés, le chemin serpente
  d'une rive à l'autre en descendant), *atrium* (vide central, anneaux
  de galeries sur 2-3 niveaux), *puits* (vertical, paliers en spirale),
  *canyon* (méandres étroits et hauts, marches), *chambre
  d'extraction* (grand vide irrégulier à gradins), *grande caverne*
  (fusion de plusieurs gabarits, îlots et piliers), *bulle* (v1).
  Plus des **gabarits authorés en données** (§8.4) pour les lieux forts.
- **Géométrie** : le champ de densité reste ; il gagne des primitives
  (boîte, cylindre, polyligne à rayon/hauteur variables), le bruit par
  surface, le noyau protégé, et des **solides additifs** (pilier, arche
  de roche, tablier). La règle des planchers plats se généralise : un
  plan de sol PAR STATION. Une corniche = une couche haute plus large
  que la couche basse. Les ponts bâtis (bois, pierre) sont des pièces
  posées, avec collision et sol de nav.
- **Vues, vérifiées comme la nav** : la mission porte des arêtes
  « vue » non traversables (annoncer le but, montrer une récompense
  refusée). Après placement, un lancer dans le champ de densité, de la
  bouche d'entrée de la station amont à hauteur d'œil vers la station
  aval, valide la ligne de vue ; sinon on re-tire, comme pour
  l'invariant de marchabilité.
- **Règles de composition** (issues de la recherche) : toute galerie
  haute se paie (butin, levier, sortie, raccourci) ; un balcon peut
  n'avoir aucun accès interne (vu maintenant, atteint plus tard par une
  salle voisine) ; la sortie verrouillée se voit depuis l'entrée (la
  sortie de service de la v1, généralisée) ; un pont peut être montré
  levé, son levier ailleurs ; la vue se place dans l'axe d'une bouche ;
  parapet sur les passerelles bâties.

### 8.4 Les autres couches

- **Thème en données — `DungeonThemeForm`** : lois de tracé et
  familles d'espaces permises, motifs de mission, pools de gabarits,
  profils de couloirs, bruit, matières, props, mises en scène,
  vocabulaire de verrous. Un donjon peut porter **deux zones** de
  thèmes différents (mine qui débouche sur une crypte).
- **Gabarits — `DungeonRoomForm`** (modèle DRG) : primitives et
  stations en enregistrements enfants (`childrenOf`, la réflexion reste
  plate), connecteurs typés avec leur niveau, tags de rôle et de
  taille, orbes aléatoires, prises d'ancrage relationnelles.
- **Profils de couloirs** : boyau, tube, canyon, trou de serrure,
  galerie boisée, escalier, puits, section noyée — un profil (largeur,
  hauteur, forme du sol) au lieu d'un rayon.
- **Mission** : une anatomie du lieu d'abord (archétypes authorés :
  approche, antichambre, seuil, cœur, coffre-fort, entrée secondaire,
  repère), les cycles remplissent ensuite ; une douzaine de motifs ;
  **substitution d'une arête par un cycle** (vrai emboîtement, à la
  place de la sucette) ; nœuds `Obstacle` résolus tard par le thème ;
  verrous à attributs (dur/doux, sens unique, temporaire) ; intensité
  par nœud. Toujours des fonctions C++, pas de moteur de réécriture.
- **Mises en scène** (modèle Brogue) : blueprints en données, placement
  relationnel, serrure qui sous-traite sa clé à un porte-clé (gardien,
  autel qui effondre le sol, autre rive d'une faille). Budget
  d'ennemis tiré de l'intensité, plus du tirage par salle. Culs-de-sac
  récompensés ou élagués.
- **Placement** : la grille reste (planarité par construction), plus
  fine (~7 m), empreintes multi-slots et multi-étages, A* à coûts
  (virages pénalisés, réemploi favorisé) à la place du BFS. Placement
  continu par espaces de configuration (Edgar) : en réserve, seulement
  si la grille se lit encore.
- **Mesure** : chaque bake sort longueur du chemin critique, nombre de
  choix, courbe d'intensité, diversité des espaces, nombre de vues
  validées ; balayage de seeds pour comparer deux versions.

### 8.5 Types de donjons

| Thème | Loi de tracé | Espaces | Verrous et obstacles |
|---|---|---|---|
| Grotte naturelle | arbre d'affluents vers un collecteur, 2-3 niveaux empilés | chambres d'effondrement aux jonctions, faille, tubes, canyons ; **bulles permises** | siphon, étroiture, à-pic ; aucune porte |
| Grotte de glace | canyon à méandres, marches de 1 à 5 m | moulins (puits), vasques, ponts de crevasse, sol de roche sous toit de glace | mur de glace à fondre, sol glissant |
| Mine | orthogonal, niveaux stricts, galeries sur le filon | chambre d'extraction à gradins, puits du treuil, boisages, rails ; **bulles permises** | éboulement, monte-charge, niveau noyé à pomper |
| Cave aménagée / crypte | bâti, petite échelle, entrée depuis un intérieur | voûtes, celliers, niches, salle à galerie | portes et clés, mur secret, percée vers une grotte |
| Château abandonné | cour, logis, tours, sous-sols ; monte autant qu'il descend | grande salle à tribune, cage d'escalier ouverte, chemin de ronde | herse, escalier rompu, pont-levis |
| Antre de bête | un seul lieu et son approche | une grande caverne, corniches d'observation | la bête elle-même ; entrée secondaire cachée |
| Tombeau à tertre | axe court, chambres latérales | puits funéraire, salle à piliers | dalle, pièges, mur secret |
| Citerne / égouts | réseau maillé sur un niveau d'eau | bassin à passerelles, déversoir | vanne qui change le niveau d'eau |
| Temple d'esprit | atrium central, ailes par épreuve | atrium à galeries, pont montré avant d'être ouvert | verrous doux liés aux éléments des esprits |
| Grande caverne (cité engloutie) | UN très grand vide, îlots et piliers | ruines sur corniches, ponts longs, repère visible de partout | trajets visibles mais détournés |

Le temple d'esprit et les verrous élémentaires sont à recouper avec
`CHANTIER-ESPRITS.md` avant d'être spécifiés. Citerne, niveau noyé et
siphon dépendent de l'eau en intérieur (différé du §7).

### 8.6 Briques proposées

Ordre dicté par la priorité « espaces » ; chaque brique reste prouvable
headless (doctests) avant le câblage en scène.

1. **Mesure** — métriques par bake, balayage de seeds, coupes
   verticales du champ en dump (l'ASCII par étage ne montre pas un
   vide).
2. **Socle géométrie** — nouvelles primitives, bruit par surface,
   noyau protégé, solides additifs, un plan de sol par station.
   Doctests : pont marchable au-dessus d'un sol marchable, corniche
   sans ressaut, parois fermées.
3. **Espaces dans le graphe spatial** — stations, empreintes
   multi-slots/multi-étages, arêtes internes typées, A* à coûts ;
   familles *bulle*, *faille*, *atrium*. Solvabilité et marchabilité
   re-vérifiées.
4. **Vues** — arêtes « vue », validation par lancer, repère, sortie
   visible de l'entrée, pont refusé.
5. **Thème et gabarits en données** — `DungeonThemeForm`,
   `DungeonRoomForm`, profils de couloirs ; thèmes *mine* (refaite) et
   *grotte naturelle* ; familles *puits*, *chambre d'extraction*.
6. **Mission** — anatomie, rôles, intensité, motifs supplémentaires,
   emboîtement, obstacles, verrous à attributs.
7. **Mises en scène** — blueprints, porte-clés, budget d'ennemis,
   culs-de-sac et galeries récompensés.
8. **Performance et éclairage des grands volumes** — mesure sur le M1
   Air (triangles visibles, cook Jolt, budget de lumières) ; le contrat
   avec le rendu (lumières, froxels, GI en intérieur) s'écrit dans
   cette brique et se consigne dans `RENDERING.md`.
9. **Grotte de glace** — famille *canyon*, matière, sol glissant.
10. **Bâti** — cave/crypte, puis château. La maçonnerie ne sort pas du
    champ de densité (le surface nets arrondit les arêtes) : générateur
    BÂTI (`docs/BATI.md`) ou second backend, à trancher à l'ouverture.
11. **Thèmes restants** — antre, tombeau, grande caverne, puis citerne
    et temple quand leurs dépendances (eau, esprits) sont levées.
12. **Clôture** — revue des différés.

### 8.6 bis Chantier ouvert (2026-12-20) — décisions et journal

Le chantier **DONJONS v2** est ouvert sur la branche
`chantier-donjons-v2`. Réponses du dev aux questions du §8.8 :

- Échelles et escaliers praticables ; la mécanique d'échelle est à
  programmer dans le chantier.
- Bâti : pas de kit existant — un générateur produit le kit de pièces
  (`MasonryKit`, sur les constructeurs vieillis de `engine/building/`).
- L'eau en intérieur fait partie du chantier (volumes statiques
  `WaterVolumeForm` ; ni courant ni simulation).
- Les mines v1 exportées seront re-générées : pas de compatibilité, le
  code v1 des étages mission/espace/champ est remplacé.
- **Cinq types d'abord**, ceux que la carte actuelle appelle : grotte
  naturelle, mine abandonnée, grotte de glace, cave/crypte sous village
  ruiné, tombeau à tertre.
- **Placement automatique** : le bac à sable pose et génère les donjons
  de chaque carte, comme les bâtiments — dérogation à la décision 6 de
  `MEADOWS-PLAN.md`, à y inscrire à la brique de placement.

Ordre des briques retenu (il remplace la liste du §8.6) : 1 mesure,
2 socle géométrie (`CarvePlan`), 3 espaces, 4 vues, 5 mission v2,
6 thème + mises en scène + eau (→ grotte naturelle), 7 matière +
éclairage + performance, 8 échelles, 9 mine, 10 grotte de glace,
11 `MasonryKit` + bâti (→ cave/crypte), 12 tombeau à tertre,
13 placement sur la carte, 14 clôture.

**Brique 1 — mesure (2026-12-21).** `engine/dungeon/DungeonMetrics` :
lectures de structure (nœuds, cycles, verrous, choix, culs-de-sac,
chemin critique en états de jeu) et d'ouverture (portée de vue à hauteur
d'œil sur 8 caps, hauteur d'air, part des sols sous 6 m d'air ou plus,
cellules en surplomb — un sol marchable sur un tablier mince au-dessus
d'un autre sol). Remplies par `bakeDungeon` (`DungeonBakeResult::
metrics`), affichées dans le panneau, journalisées par un balayage de
8 seeds (suite `slow`). `sectionAscii` : coupe verticale du champ.

Référence v1 (8 seeds, grille 6, 2 étages, voxel 1,8 m) :

| Lecture | v1 |
|---|---|
| Nœuds | 11 à 15 |
| Chemin critique | **2 arêtes sur 6 seeds sur 8** (moyenne 2,75) |
| Portée de vue moyenne / p90 | 7,6 m / 16,3 m |
| Sols sous ≥ 6 m d'air | 5 % |
| Cellules en surplomb | 20 sur ~160 000 |

Lecture : le but est à deux couloirs de l'entrée sur la plupart des
graines (l'arc court du motif à deux chemins vaut `arcRoomsMin` = 1
salle, et l'ancrage « loin et profond » n'allonge que les couloirs, pas
le graphe) ; on ne voit presque jamais à plus de 16 m ; il n'y a aucun
surplomb. Ce sont les trois nombres que les briques 3 à 5 doivent
déplacer.

**Briques 2 et 3 — socle géométrie et espaces (2026-12-21).**

- `engine/dungeon/CarvePlan` : la seule vérité géométrique. Formes qui
  CREUSENT (ellipsoïde, capsule, boîte arrondie), chacune avec son plan
  de sol exact, et formes SOLIDES appliquées après tous les creusages
  (poutre à dessus plan : tablier de pont, corniche ; pilier). Bruit par
  forme, borné des deux côtés (`expand`, `intrude`).
- `DensityField` n'évalue plus le graphe mais un plan, à travers une
  grille d'accélération (cellules de 8 m, portée 6 m). Contrat écrit et
  testé : la valeur minore la distance à la surface, à `margin()` près ;
  la nav lit cette marge au lieu de supposer 1 m.
- `SpaceGraph` v2 : un nœud de mission est une **station** ; une station
  est une bulle fermée ou s'ouvre sur un **espace**. Deux familles :
  *faille* (gorge d'un slot de large, stations alternées sur les deux
  rives, ponts droits puis diagonaux, seuls les diagonaux descendent d'un
  étage) et *chambre* (caverne de 3 × 3 slots, stations au sol sur ses
  quatre côtés, piliers de roche). Les vides sont choisis sur le graphe
  de mission (chaînes induites pour la faille), le but d'abord.
- **Arêtes impliquées** : un vide relie ce que la mission ne reliait pas
  (chute depuis un pont vers le fond, sol ouvert d'une chambre). Elles
  entrent dans la vérification : un vide n'est construit que si la
  mission reste sans piège ET si ce qu'on atteint sans clé ne change pas.
- Tunnels : plus court chemin à coûts (réemploi d'un tunnel partageable
  moins cher que la roche neuve), **tunnels exclusifs tracés d'abord**.
- `DungeonBake.cpp` éclaté : `DungeonShade`, `DungeonValidate`,
  `DungeonPopulate`, orchestrateur mince ; un seul champ par bake.
- Validation de la nav refaite : composantes de marche, chutes modélisées
  vers la colonne VOISINE (le sol où l'on atterrit en quittant un bord),
  chaque lien marché le long de SA ligne dans une bande de 4 m (un détour
  n'excuse plus un pont cassé), et aucun puits : tout endroit atteignable,
  chutes comprises, a un retour.
- Torches aux joues de chaque bouche de station sur un vide : de l'autre
  rive, les lumières marquent où sont les passages.

Leçons :
- La v1 tirait les tunnels dans l'ordre de la mission ; les tunnels
  partagés enfermaient les stations avant le passage des verrouillés.
  Tracer les exclusifs d'abord supprime la plupart des échecs.
- Un plus-court-chemin produit souvent une rampe qui repasse sous son
  propre couloir ; le cas courant se refuse pendant la recherche (le
  prisme de la rampe est la cellule d'où l'on vient), le reste sur le
  chemin final.
- Une faille demande des colonnes : sur une grille de 8, le sous-réseau
  pair n'offre que 2 colonnes de stations. Défaut passé à 10, et le
  nombre de vides ne baisse qu'après 32 essais (la grille grandit avant).
- Hors du champ, « à au moins 6 m de toute surface » n'est vrai que si
  la grille déborde des bornes de 6 m : le test de borne l'a trouvé.

Mesures (mêmes 8 graines, grille 10, 3 étages) :

| Lecture | v1 | après briques 2-3 |
|---|---|---|
| Portée de vue moyenne / p90 | 7,6 m / 16,3 m | 12,1 m / 30,7 m |
| Sols sous ≥ 6 m d'air | 5 % | 40 % |
| Cellules en surplomb | 20 | 9 695 |
| Vides / ponts par donjon | 0 / 0 | 2 / 2 à 6 |
| Chemin critique | 2,75 arêtes | 2,75 (inchangé : brique 5) |

Écart au plan, assumé : le bruit est réglé par forme et non par surface
(le sol est déjà exact par son plan) ; les familles *puits*, *canyon* et
*chambre d'extraction* viennent avec leurs thèmes ; les tests donjon
prennent 52 s au lieu de 13 (à reprendre en brique 7).

**Briques 5 et 4 — mission v2 et vues (2026-12-21).** Faites dans cet
ordre : les lignes de vue sont des données de la mission.

- **Anatomie d'abord** (`Archetype`) : *Descent* (approche, antichambre,
  un cycle vers le cœur, coffre-fort derrière une serrure dont la clé
  est gardée), *Hub* (deux ailes finissant chacune sur une clé, deux
  grilles en série), *Gauntlet* (un long chemin d'obstacles, la clé
  cachée à mi-parcours). Rôles par nœud (`NodeRole`).
- **Dix motifs** de cycle (+ LockedShortcut, TwoKeys, GuardedShortcut,
  Gambit, AlteredReturn) ; **emboîtement par substitution** d'une arête
  simple par un cycle (la sucette disparaît) ; branches latérales en
  cul-de-sac fermées sur une récompense, parfois cachées ; nœuds
  `Obstacle` ; **intensité** par nœud (rampe le long du chemin critique,
  un creux après chaque serrure).
- Un tirage non solvable est retiré sur la graine suivante d'un
  calendrier fixe : l'invariant décide, pas le motif.
- **Lignes de vue** (`SightLine`, antichambre → but) : le générateur
  construit une faille depuis l'extrémité qui voit et y assoit l'autre
  comme **invitée** — une station ouverte sur le vide sans aucun pont,
  reliée par ses seuls tunnels (le balcon vu d'abord, atteint plus
  tard). Vérifiée par un lancer dans le champ ; bloquée, le tracé est
  re-tiré (pendant la première moitié des essais).

Leçons :
- L'invitée au bout de la faille était masquée par les ponts (5 vues
  dégagées sur 7). À la TÊTE de la faille, deux slots avant le premier
  membre sur la rive opposée, aucun pont ne passe entre les deux : 8 sur
  8.
- Un palier plat dont le bout arrondi déborde sur une travée en pente y
  laisse une marche de 0,7 m : les paliers sont coupés droit là où la
  pente commence (`Shape::clipped`).
- Deux ponts quittent le même palier ; celui qui descend plongeait sous
  l'autre avant que les deux tabliers se soient écartés. Chaque pont
  court à plat 5 m le long de sa travée avant de descendre.
- Sur le sol ouvert d'une chambre, la droite entre deux côtés voisins
  coupe un angle que les parois arrondies ont gardé plein : le lien passe
  par le milieu.
- Un puits de chute s'ouvrait au centre du sol d'une station (là où se
  pose son contenu) : une chute ne part plus que d'un tunnel.
- Les tunnels cachés (rayon 1,5 m) étaient étranglés par le bruit : le
  bruit ne peut plus entamer la largeur d'un marcheur.
- Une épingle — deux rampes revenant l'une sur l'autre — bouche le haut
  de la première par la dalle de la seconde : refusée par le routeur.

Ces sept corrections ont fait passer le nombre de tracés tirés par
donjon de 1 à 9 (une graine en échec) à **1 partout**, et la suite
donjon de 138 s à 27 s.

| Lecture (8 graines) | v1 | briques 2-3 | briques 4-5 |
|---|---|---|---|
| Nœuds | 11 à 15 | 11 à 15 | 17 à 21 |
| Chemin critique | 2,75 | 2,75 | **11,5** |
| Culs-de-sac récompensés | 0 à 1 | 0 à 1 | 2 à 3 |
| Vue moyenne / p90 | 7,6 / 16,3 m | 12,1 / 30,7 m | 11,2 / 26,4 m |
| Sols sous ≥ 6 m d'air | 5 % | 40 % | 29 % |
| Lignes de vue dégagées | — | — | 8 sur 8 |

(La part de sols ouverts baisse parce que le donjon a deux fois plus de
tunnels pour le même nombre de vides.)

**Brique 6 — thèmes, mises en scène, eau (2026-12-21).**

- **Le thème est un enregistrement** : `DungeonThemeForm`
  (`data/forms/DungeonForms.hpp`) porte tout le réglage — archétype et
  motifs permis, tracé, creusage, peuplement, teinte de l'eau — et trois
  familles d'enfants : `DungeonSpawnForm` (pool d'un rôle, pondéré,
  chaque entrée chez elle dans une plage d'intensité),
  `DungeonSetpieceForm` et `DungeonSetpieceFeatureForm`.
  `world::buildDungeonTheme` est le seul lecteur : il rend les paramètres
  plats du bake et une **palette**.
- **Slots opaques** : la bibliothèque donjon ne voit jamais une form.
  Chaque ancre porte un slot ; `world::DungeonPalette` le résout. Le
  `DungeonKit` à six cases n'est plus qu'une palette parmi d'autres.
- **Mises en scène** (modèle Brogue) : une scène choisit son site
  (cul-de-sac, récompense, obstacle, cœur, antichambre, coffre-fort,
  bord de vide, n'importe où) et sa plage d'intensité ; ses éléments se
  placent par relation — centre, sol, contre la paroi, côté entrée, fond
  de la station. Les lieux nommés sont toujours habillés, les autres
  selon `setpieceChance`.
- **Hostiles par intensité** au lieu du tirage à 45 % : une station
  simple en reçoit `intensité × enemiesPerStation` ; un obstacle est tenu
  par un gardien, doublé au fond du donjon.
- **Eau** : une faille peut être noyée (`waterShare`). Son sol descend
  sous ses stations les plus basses, qui restent au sec ; une **berge**
  monte de l'eau vers chacune d'elles le long de la paroi ; le bake émet
  une ancre `Water`, les records un `WaterVolumeForm` par plan d'eau.
  Qui tombe d'un pont nage jusqu'à la berge — et la vérification « aucun
  puits » le garantit sans règle de plus.
- Options de thème nées de la grotte : `vaultLocked` (sans serrure, ce
  qui garde la clé garde le coffre lui-même) et `torchSpacing ≤ 0`
  (personne n'a éclairé le lieu).
- Familles de références élargies à 65 536 guids chacune (à 256, les
  props d'un donjon auraient débordé sur la famille suivante).
- L'outil choisit un thème ; l'identité d'un donjon est (graine, thème).
- `game/data/base/dungeons.toml` : thèmes **DungeonCave** et
  **DungeonMine**, 40 enregistrements, validés par `cooker validate` sur
  toute la pile de plugins. `mine-kit.toml` reste : ses forms servent
  aux deux thèmes.

Ce que la brique ne fait pas encore : les verrous naturels de la grotte
(siphon à traverser à la nage, étroiture) — la grotte se passe de
serrures ; les mises en scène n'ont que les props du dépôt (feu de camp,
caisses, wagon, blocs, lit, siège) ; les PNJ ne savent pas que l'eau est
de l'eau.

**Brique 7 — matière, éclairage, performance (2026-12-21).**

- **Bibliothèque de matières des donjons** : 16 couches cuites depuis
  les sources déjà présentes (`assets-src/terrain`) —
  `game/data/base/dungeons/materials.toml` →
  `textures/dungeons/dungeon_*.mtex`, ordre = `dungeon::DungeonLayer`.
  Trois couches sont des DOUBLURES à remplacer par de vraies sources :
  glace, calcite, minerai.
- **La roche passe par le shader du bâti** sur ce second jeu de tableaux
  (`MaterialForm.dungeon`). Un sommet porte ses deux couches (sol ou
  paroi selon la normale, chacune avec sa couche de reprise) et trois
  canaux cuits : occlusion sondée dans le champ, bandes de strates où se
  rassemblent les reprises, humidité (trempé à la ligne d'eau d'une
  faille noyée, sec trois mètres plus haut). Les matières sont projetées
  depuis l'espace MONDE : la roche est découpée en un maillage par
  cellule et ne doit pas repartir de zéro à chaque couture.
- Le thème choisit ses couches (`wallLayer`, `floorLayer`, leurs
  reprises, `damp`, `rockTile`) : grotte en roche fissurée sur éboulis,
  mine en roche sombre taillée sur terre battue.
- **Portée des lumières par worldspace** (`WorldspaceForm.
  interiorReach`) : les records écrivent la diagonale du plus grand vide
  + 16 m. Contrat complet consigné dans `RENDERING.md` §3.3.
- **Performance du bake mesurée** à la résolution de l'outil (voxel
  0,8 m, graine 3, 20 nœuds, 2 vides) : **2,8 s** au total — nav 0,85 s,
  extraction 0,35 s, ombrage 0,49 s, 321 formes, 57 ns par échantillon du
  champ, 160 000 triangles. Rien à optimiser ; ni décimation ni portals.

Vérifié sans le jeu : le corpus de shaders compile entièrement en SPIR-V
(`vksmoke`), le jeu démarre et charge les plugins et les tableaux sans
erreur. **Non vérifié : l'image.** Personne n'a encore regardé un donjon
v2 à l'écran — matières, échelle des tuiles, lisibilité des vides,
coût image sur le M1 Air restent à juger en jeu.

**Brique 8 — échelles (2026-12-21).**

- **Génération** : avec `ladders` (thème), un tunnel à double sens peut
  monter droit d'un étage par un puits, de cellule de tunnel à cellule de
  tunnel (jamais dans une station). `laddersOf` en tire une échelle par
  saut vertical : posée contre la paroi du puits du côté d'où le tunnel
  du haut arrive, le grimpeur sort par là.
- **Pièces fabriquées** (`DungeonBakeResult::pieces`) : le bake produit
  lui-même des maillages et les pose par ancre (`Anchor::piece`).
  L'échelle est la première ; c'est le socle du kit de maçonnerie de la
  brique 11. Les pièces suivent le contrat de sommet du bâti et portent
  ses matières (bois de charpente).
- **Validation** : une échelle relie son pied et son sommet dans la
  marche de la nav (les deux doivent avoir un sol). Les PNJ ne grimpent
  pas : `InteriorNavigator` ignore les échelles, ils restent à leur
  niveau.
- **Enregistrements** : un `FurnitureForm` par échelle (interaction
  `ladder`, `climbHeight`) sur le maillage écrit par l'outil.
- **Joueur** : `gameplay/actors/Climbing` (le patron de `Swimming` : une
  fonction pure décide, le contrôleur exécute) ; `BodyControl::Climbing`
  (mains prises, pas d'esquive) ; [E] sur l'échelle, avant/arrière pour
  monter et descendre, saut pour lâcher ; un coup qui ébranle fait
  lâcher ; aucun dégât de chute dû pour la hauteur grimpée.

Non vérifié en jeu : la sensation de la grimpe, la position de la
caméra sur l'échelle, la sortie en haut du puits.

**Briques 9 et 10 — mine et grotte de glace (2026-12-21).**

- **Concrétions** (`concretions`, 0..1) : stalactites sous le toit des
  stations et des vides, stalagmites au sol des stations, écartées de
  tout passage. Ce sont des solides du champ : même roche, même
  matière, aucune pièce à poser.
- **Gradins** (`chamberBenches`) : des bancs de roche en escalier contre
  une paroi de chambre où aucune station ne débouche — ce qu'une chambre
  d'extraction laisse. Décor : leurs dessus ne se rejoignent pas à pied.
- **Boisage** (`timberSpacing`) : un cadre (deux poteaux, un chapeau) à
  la mesure du tunnel, posé sur les tronçons de niveau. Pièce fabriquée
  par le bake, `AnchorKind::Piece` → un `StaticForm` par pièce.
- **Mine** : échelles, boisage tous les 9 m, gradins, torches, grilles
  et leviers, roche sombre sur terre battue, peu de relief.
- **Grotte de glace** (`DungeonIceCave`) : failles longues et hautes
  (14 m d'air, relief de paroi 3 m), glace aux parois et neige tassée au
  sol, concrétions denses (glaçons), flaques d'eau de fonte, ni torche
  ni serrure.
- **Berges** : refaites comme les ponts (palier, départ à plat, pente),
  à 3,5 m de la paroi, et du côté de la faille que les ponts ne prennent
  pas ; une faille noyée s'allonge d'un slot à chaque bout.

Leçon : une berge qui descendait vers le milieu de la faille passait
SOUS le pont diagonal arrivant à la même station ; le corps du pont lui
bouchait le haut, le fond du lac devenait un puits sans retour et la
validation rejetait deux tracés sur trois. La vérification « aucun
puits » a fait son travail ; la cause était dans la géométrie.

Tirages par donjon, 4 graines par thème : grotte 1,25, mine 1,25,
glace 1,5.

Reportés, avec leur raison :
- *Niveau noyé et pompe* (mine) — demande un verrou d'eau dans la
  mission (une arête que la pompe ouvre), pas seulement un levier.
- *Sol glissant* (glace) — les déclencheurs de zone n'émettent qu'un
  événement à l'entrée ; il faut un effet tenu tant qu'on est dedans.
- *Mur de glace fondant au feu* — les esprits sont coupés en intérieur
  (`allowsSpirits` faux).
- *Canyon à méandres et à marches* — la faille reste droite ; ses parois
  bougent par le bruit seulement.
- *Créatures de thème* — les trois thèmes partagent les bandits.

**Briques 11 et 12 — bâti : cave/crypte et tombeau à tertre
(2026-12-21).**

- **Même plan, autre lecture.** Un thème `built` creuse des volumes à
  angles droits et sans bruit : stations carrées, couloirs carrés
  (`corridorWidth` × `corridorHeight`), salle à piliers carrés en rangs
  à la place de la chambre. Le champ, la nav, la validation et le
  peuplement sont ceux de la roche.
- **Maillage en blocs** (`engine/dungeon/BlockMesh`) : le champ lu sur
  un réseau de cellules de 0,5 × 0,25 × 0,5 m ; une face plane partout
  où l'air touche le plein. Murs d'aplomb fusionnés sur leur hauteur,
  sols de niveau, angles vifs ; un sol en pente sort en **volée de
  marches de 25 cm**, que le marcheur prend sans sauter. Même contrat
  de couture que le surface nets (réseau global, une face appartient au
  chunk de sa cellule d'air).
- **Vieillissement** : chaque coin est poussé hors de son point de
  réseau de quelques centimètres (`wear`), par une fonction de la seule
  position — toutes les faces qui partagent un coin le déplacent de la
  même façon, le maillage reste fermé.
- **Matières** : les faces portent les couches de la bibliothèque du
  BÂTI (moellons, pierre de taille, pied de mur moussu), projetées
  depuis l'espace monde (`MaterialForm.worldProjected`).
- Pente imposée aux thèmes bâtis : `floorSpacing` = `cellSpacing` / 2
  (12 m et 6 m), pour que chaque demi-mètre de course monte d'une
  marche exactement.
- **Thèmes** : `DungeonCrypt` (archétype Hub, salle à piliers, grilles
  et leviers, mises en scène de cellier et de réfectoire) et
  `DungeonBarrow` (archétype Gauntlet : un seul chemin gardé, la clé
  cachée à mi-parcours ; bas, étroit, grandes dalles, sans torche).

Mesuré : un donjon bâti fait 56 000 à 63 000 faces ; 1 à 1,5 tracé tiré
par donjon. Torches ramenées à une tous les 18 m (mine) et 22 m
(crypte) : à 12 m une crypte en portait 187.

Écarts au plan, assumés :
- Le « générateur de kit » est le mailleur en blocs : il produit la
  maçonnerie entière d'un donjon, pas des pièces détachées à
  assembler. Les constructeurs de `engine/building/Building.cpp` ne
  sont pas réutilisés (les extraire d'un fichier de 163 Ko était un
  chantier en soi) ; seules ses matières le sont.
- Pas encore de pièces d'architecture : arcs de porte, voûtes, niches,
  colonnes rondes, sarcophages. Les plafonds sont des dalles plates —
  juste pour un tombeau mégalithique, pauvre pour une crypte.
- Pas de brèche vers une poche de grotte (donjon à deux zones).
- La butte et la porte d'entrée du tertre viennent avec le placement
  sur la carte.

**Brique 13 — placement sur la carte : la moitié pure (2026-12-21).**

- `engine/terrain/generation/DungeonSites` : `planDungeonSites`, fonction
  pure de ce que la carte porte déjà — ses lieux (`PoiSite`), ses
  villages et leur état d'abandon, ses altitudes. Chaque type a le lieu
  qui l'explique : grotte où l'eau ou une faille a ouvert la roche
  (canyon, escarpement, cascade, tours karstiques, source, cratère) ;
  mine à une marche du village qui l'a creusée (300 à 1 200 m) ; grotte
  de glace au-dessus de la ligne de neige (cirque, lac de cirque, col,
  sommet) ; crypte sous un village abandonné (`decay` ≥ 0,3) ; tombeau
  sur une butte à l'écart des vivants (≥ 400 m de tout village).
- Quota par carte et par type (3, 2, 2, 3, 2), 500 m au moins entre deux
  entrées, cryptes tirées d'abord (elles ne peuvent pas bouger), graine
  propre à chaque donjon. Dans le périmètre de l'audit de déterminisme.

**Non fait : l'orchestration dans le bac à sable.** Il reste à brancher
cette liste dans la scène : cuire chaque donjon sur un worker à
l'arrivée de la carte, injecter ses maillages comme le font les
bâtiments des villages (`MeshCache::injectProcedural`), poser ses
enregistrements en direct, garder sa nav en mémoire, et dresser son
entrée sur le terrain (bouche, cadre de galerie, trappe, butte). Je me
suis arrêté là volontairement : ce branchement touche
`SandboxWorldController` et `LandscapeScene`, ne se vérifie qu'en jeu,
et repose sur douze briques que personne n'a encore vues à l'écran. Le
faire à l'aveugle risquait de casser le démarrage du jeu. Points déjà
repérés pour le reprendre :
- le modèle est `game/scenes/VillageBuildings` (plan → bake → injection
  → `stageVillageBuildings(nullptr, …)`) ;
- `stageDungeonRecords` exige une `EditSession` : il lui faut un mode
  sans session, comme les bâtiments ;
- la hauteur du sol à un site n'est exacte qu'une fois sa tuile
  résidente : poser la porte avec `snapToGround`, et vérifier ce que
  fait `performTravel` du marqueur d'arrivée ;
- la dérogation à la décision 6 de `MEADOWS-PLAN.md` est à inscrire le
  jour où le branchement existe.

**Banc de donjon (2026-12-21, demande du dev : une scène pour tester et
itérer, où l'on peut aussi JOUER).**

- Le banc n'est pas une scène à part comme celles des arbres et des
  pierres : c'est la scène du monde ouverte sur un donjon. Le joueur, les
  ennemis, les leviers, les échelles et l'eau y sont les vrais — une
  scène séparée aurait dû les recopier (§2.11).
- `game/scenes/DungeonBench` : fenêtre « Dungeon bench » (bouton
  **Dungeons** de la barre du haut, en vue libre ou en édition) — thème,
  graine, **Generate and enter**, **Next seed**, lectures du bake ;
  boutons de point de vue (entrée, antichambre, cœur, but, chaque station
  d'un vide, n'importe quelle station) ; **Inspection light** (ajoute à
  l'ambiant intérieur pour juger la roche là où personne n'a éclairé — à
  0 pour jouer) ; **Play from the entrance**.
- Console : `dungeon <thème> [graine]` (cuit, pose, entre),
  `dungeonview <lieu>`, `dungeonlight <0..1>`.
- Démarrage direct : `MEADOWS_BOOT=dungeon`, avec
  `MEADOWS_DUNGEON="<thème> <graine>"`. Combiné à
  `MEADOWS_BOOT_CONSOLE` (lignes séparées par `;`, `wait <s>`,
  `capture <fichier>`) et `MEADOWS_BOOT_SECONDS`, un donjon se
  photographie sans main : c'est ainsi que les premières images ont été
  faites.

**Premières images (captures scriptées, 2026-12-21).** Grotte, mine,
crypte et glace regardées. Ce qui tient : la faille noyée avec son pont
en contrebas vu d'une corniche ; dans la mine, le cadre de boisage
devant le tunnel éclairé et les torches des stations d'en face visibles
à travers le vide ; la crypte en moellons et dalles. Corrigé sur image :
- stalagmites plus fines qu'un voxel → éclats plats ; grosseur minimale
  0,9 m ;
- la nappe d'eau reflétait le ciel en intérieur (bleu vif sous terre) ;
  elle reflète l'ambiant de la salle ;
- la matière de sol grimpait les parois en dents : n'est sol que ce qui
  est de niveau (normale.y > 0,93) ;
- glace : la couche de reprise était sombre et tachait les parois.

Reste visible : la limite sol/paroi est en dents de scie le long des
tabliers (une couche par triangle) ; la grotte sans torche est très
sombre sans la lumière d'inspection ; la « glace » n'est que de la
neige. Non regardé : la grimpe, la nage, le combat sur un pont, le coût
par image.

**Kit de pièces (2026-12-21, rappel du dev : « un kit d'éléments en plus
des parties creusées »).** L'idée n'était faite qu'à moitié (échelle et
boisage). Elle l'est maintenant pour de bon :

- `engine/dungeon/DungeonKit` : des pièces fabriquées À LA MESURE du
  lieu — un arc à la largeur de son tunnel, une colonne à la hauteur de
  sa salle — et posées aussi bien dans une grotte que dans une crypte.
  Chaque pièce posée est une référence ordinaire, retouchable une à une.
- Pièces : arc sur piédroits (claveaux, clef saillante), linteau sur
  piédroits, colonne (base, fût à huit pans en tambours, chapiteau),
  pile de blocs, parapet de pierre sèche, sarcophage (couvercle de
  travers), autel, gravats de maçonnerie, bloc de roche (générateur
  `engine/rock`, vêtu des matières du donjon).
- Sites : `mouth` (bouche d'un tunnel dans une station), `rib` (en
  travers d'un tunnel de niveau, tous les n mètres), `bridge` (les deux
  bords d'un pont de niveau), `ring` (quatre autour du milieu d'une
  station, du sol au toit), `centre`, `wall` ; filtrables par lieu
  (cœur, coffre-fort, récompense, cul-de-sac…).
- En données : `DungeonKitForm`, enfant du thème (pièce, site, lieu,
  chance, espacement, nombre, deux couches de matière). Les cinq thèmes
  ont leur kit : arcs, doubleaux, colonnes et tombeaux pour la crypte ;
  linteaux, piles, parapets et gravats pour la mine ; linteaux de dalle
  et piles pour le tertre ; blocs tombés du toit pour les grottes, et
  parfois un passage qu'on a jadis maçonné.
- Les pièces de même mesure partagent un maillage (10 maillages pour
  120 poses sur le donjon de test).

Vu sur captures : l'arc de porte et les doubleaux de la crypte, les
piles et les cadres de la mine. Corrigé sur image : cadres et doubleaux
ne se posent plus dans les salles qu'un tunnel relie ; un doubleau tous
les 12 m et non 6 (475 pièces par crypte).

Limites : les pièces solides (colonnes, tombeaux) ont une collision mais
la nav ne les connaît pas ; toutes portent encore les matières du bâti ;
ni voûtes, ni niches, ni portes ; aucun objet de la vie médiévale ni
plante — ce sont des modèles à sourcer, liste soumise au dev.

**Matières sourcées (2026-12-21, liste validée par le dev).** Treize
jeux CC0 téléchargés dans `assets-src/dungeons` (hors dépôt) : Poly
Haven `castle_brick_01`, `monastery_stone_floor`, `medieval_blocks_03`,
`old_sandstone_02`, `marble_cliff_03`, `dark_rock_02`, `rusty_metal_04`,
`dark_wooden_planks` (bois neuf), `rough_wood` (bois ancien), `roots`,
`brown_mud_03` ; ambientCG `Moss002`, `Ice003`. La bibliothèque des
donjons passe à **24 couches** (`dungeon::DungeonLayer`) : les 16
premières pour la roche, les 8 suivantes pour ce qui est bâti ou laissé
(brique, dalles, grands blocs, grès taillé, fer, planches, vieux bois,
terre à racines). Les doublures (glace, calcite, minerai, boue, mousse)
sont remplacées.

Conséquence : **toute surface de donjon porte désormais la bibliothèque
des donjons** — roche, maçonnerie du mailleur en blocs, pièces du kit,
échelles et boisage. Celle du bâti n'y sert plus.
`BuildingMaterials::create` reçoit le nombre de couches de sa
bibliothèque (elle exigeait 16 : les tableaux à 24 étaient refusés et
les surfaces sortaient en couleurs brutes — vu sur capture).

Vu sur captures : crypte en brique sur dalles d'ardoise, tertre en
grands blocs sur sol à racines. `Ice003` est une glace de lac presque
noire : en paroi entière elle éteint la grotte ; le thème la porte en
veines dans une paroi de neige croûtée. Un vrai bleu de glacier
demandera une teinte au shader.

**Objets sourcés (2026-12-21, source validée par le dev : Poly Haven).**
21 photoscans CC0 (tonneau, barrique, caisse, seau, coffre, table,
tabouret, banc, lanterne, chandelier, cruche, pot, pioche, bêche, masse,
échelle de bois, grille de fer, porte de chêne, statue, racines,
cailloux), sources dans `assets-src/dungeons/models` (hors dépôt).
`cooker cook-prop <in.gltf> <out.cmesh> <triangles> [lay]` les aplatit en
un maillage, les allège (`assets::simplifyMesh` : 225 000 → 4 000
triangles pour les racines, 213 000 → 600 pour le chandelier) et pose
leur base sur y = 0 ; `lay` couche au sol un outil modelé debout. Seuls
le `.cmesh` et l'albedo 1K sont livrés (`models/dungeon`,
`textures/props` : 14 Mo). Ce sont des `StaticForm` ordinaires
(`game/data/base/dungeon-props.toml`), posés par les mises en scène
existantes (`DungeonSetpieceForm`) : aucun mécanisme nouveau. Onze
scènes ajoutées aux cinq thèmes (outils laissés, réserve, réfectoire de
la mine ; cellier à vin, chapelle, pièce habitée de la crypte ; offrandes
et racines du tertre ; cache et racines de la grotte).

Vu sur captures (`dungeonview prop <n>`, ajouté au banc) : les objets
portent leur texture et sont à l'échelle. Corrigé : pioche, bêche et
masse tenaient debout seules au milieu du passage → cuites couchées.
Limites : albedo seul (ni normale ni rugosité du scan), d'où un rendu
plus mat et plus sombre que la roche ; le banc peint, rouge sombre, sort
presque noir à contre-jour. Non posés par une scène : coffre, grille,
porte (ils attendent les portes et les seuils). Non pris : `fern_02`
(feuilles en découpe alpha, que le matériau des statiques ne sait pas
dessiner) et `rock_moss_set_01`.

**Formes du générateur (2026-12-21).** Ce qu'aucune source n'offrait
dans un style compatible est fabriqué par `DungeonKit`, huit pièces de
plus : `vault` (berceau de voussoirs qui naît des murs d'un couloir bâti,
long de `spacing`, posé bout à bout — le plafond plat du mailleur en
blocs disparaît derrière), `rails` (voie étroite : rails de fer sur
traverses, bout à bout, calée sur le sol réel lu dans le champ), `cart`
(wagonnet de planches cerclé, roues de fer), `urn` (une à trois, une sur
quatre renversée), `bones` (crâne, os longs, côtes), `mushrooms`,
`icicles` (pendus au toit au-dessus du point de mur), `drums` (tambours
d'une colonne tombée et son chapiteau). Un outil commun, `appendLathe`
(surface de révolution à facettes), fait urnes, roues, champignons,
glaçons, crânes. Treize règles ajoutées aux thèmes : voûtes, urnes,
ossements et colonne tombée pour la crypte ; voie, wagonnet et
champignons pour la mine ; glaçons pour la glace ; champignons et
ossements pour la grotte ; urnes et ossements pour le tertre.

Vu sur captures (`dungeonview piece <nom> [n]`, ajouté au banc) : voûte
lisible dans les couloirs de la crypte, urne, ossements, wagonnet, voie.
Corrigé : traverses flottant au-dessus du sol bruité du tunnel. Limites :
le premier tronçon d'un couloir, contre une salle, garde son plafond plat
(les pièces de `rib` s'arrêtent à 1,5 m des salles) ; les tambours à huit
pans se lisent comme des blocs ; les glaçons sont gris tant que la glace
n'a pas sa teinte. Non faits : chaînes, cages, appliques, herse, treuil,
lianes, niches, portes et grilles posées dans les seuils.

**Brique 13, seconde moitié — les donjons sur la carte (2026-12-21).**

*Chaîne.* `SandboxWorldController::applyMap` calcule le plan des donjons
de la carte à côté de celui des villages (`planDungeons`) : lieux
analytiques de la carte (`poiSitesNear`), villages et abandon du
sidecar, altitudes de l'aperçu à 64 m → `planDungeonSites` → sites sous
l'eau déplacés ou retirés (eau lointaine de la carte) →
`world::planMapDungeons` (`world/dungeon/DungeonMapSites`). Le thème
porte trois données nouvelles : `mapSite` (le type de site auquel il
répond), `perMap` (combien une carte peut en tenir — les quotas ne sont
plus en C++) et `entrance` (ce qui se dresse dehors). L'identité d'un
donjon = (carte, graine du site, thème) : la même carte ramène les mêmes
donjons, et ce qu'une sauvegarde en retient retombe sur les mêmes
records.

`game/scenes/MapDungeons` (frère de `VillageBuildings`) suit le plan :
à moins de 450 m du voyageur, le donjon le plus proche dont le terrain
est résident est cuit sur un worker (un seul à la fois), puis posé
l'image où il arrive : maillages injectés dans le cache
(`injectProcedural`, aucun fichier), records par
`stageDungeonRecords` sur une `EditSession` jetable (joués, jamais
exportés), grille de nav écrite dans `dungeon-cache/` à côté de
l'exécutable (le voyage la lit par l'`AssetDatabase`), cellule
extérieure rechargée. Rien d'autre n'est écrit : un donjon est re-cuit à
chaque session.

*Entrée.* `DungeonAnchor` gagne `onGround` (porte et habillage assis sur
le terrain là où ils apparaissent, comme tout statique `snapToGround`)
et `dressing` (un maillage dressé avec la porte). `dungeon::entranceMesh`
fait l'habillage : encadrement (arc ou linteau), couloir muré derrière,
et ce sous quoi il mène — blocs de roche (grotte, glace), tas de terre
(mine), maçonnerie seule (crypte), grand tertre rond (tombeau) —, le
tout enfoncé de 1,5 à 2 m pour rejoindre un sol en pente.

*Où exactement.* Trois règles, trouvées sur captures :
1. le site est au **pied** de son relief, tourné vers l'extérieur
   (`planDungeonSites`) : le centre d'un relief est sa roche, son eau ou
   son sommet ;
2. l'entrée se **cale sur le terrain fin** (`settleDungeonSite`) : le
   sol le moins raide à 120 m à la ronde, jugé à l'échelle du pas
   (gradient à 2 m sur un disque de 9 m) et non à la pente du versant —
   une porte se creuse DANS une pente — ; au-delà d'environ 1,2 de
   pente le sol est habillé de pierre de falaise
   (`rock::CliffParams::slopeMin`), le seuil est 0,8 ; l'eau est refusée
   avec une marge (un fond d'étang est le sol le plus plat qui soit) ;
   la porte regarde vers le bas de la pente ;
3. ce calage n'a lieu que sur le terrain **cuit et résident**
   (`TerrainBakeStreamer::publishedAt`) : l'aperçu à 64 m donne une
   autre réponse, et l'entrée doit être au même endroit à chaque
   session.

*Sauvegarde.* Une sauvegarde faite DANS un donjon de la carte le fait
cuire au chargement, avant que son worldspace soit cherché
(`MapDungeons::ensure`, bloquant). `performTravel` ne pose plus jamais
le voyageur sous le sol en extérieur (max de la hauteur du marqueur et
du terrain).

*Mesuré (M1, carte 0,0 de la graine 1337).* 12 donjons sur la carte
(3 cryptes, 2 mines, 2 grottes de glace, 3 grottes, 2 tertres). Cuisson
1 à 4 s seule, 6 à 17 s quand le terrain se charge en même temps (même
file de workers). Pose : 60 à 120 ms sur l'image où elle arrive
(225 ms une fois) — **un à-coup visible**, à étaler si le jeu le montre.

*Vu sur captures* (`mapdungeons`, `mapdungeon <n> [enter]`) : tertre à
porte de grands blocs sur un versant, bouche de grotte au pied d'une
falaise, galerie boisée sous les arbres, édicule de crypte dans un
village en ruine ; entrée dans une grotte par la console. Corrigés en
chemin : entrées englouties par les falaises (site au centre du relief),
entrée dans un étang, porte avalée par son propre tertre.

*Limites connues.*
- **Non joué** : marcher jusqu'à une porte, l'ouvrir, ressortir ; le
  chargement d'une sauvegarde faite dedans (écrit, jamais exécuté).
- Une sauvegarde chargée dedans pose l'entrée à l'endroit PRÉVU, sans
  calage (le terrain extérieur n'est pas résident) : elle peut différer
  de celle d'une session normale.
- La roche des entrées (brun-rouge) jure avec le gris du terrain ; arbres et herbe ne sont pas écartés de l'entrée ; un tertre
  peut se retrouver au-dessus de la ligne de neige.
- La crypte se dresse au centre de son village, pas dans une ruine
  précise (la trappe dans une coque du plan n'est pas faite).
- Pas d'export en records avec la carte (`exportVillageBuildings` a son
  pendant à écrire), pas de chemin vers les entrées, pas de repère sur
  la carte du joueur (la mini-carte du spectateur les montre).
- Les donjons d'une carte quittée restent en mémoire (records et
  maillages).

**Portes à la mesure du thème (2026-12-22, demande du dev : les portes
étaient des placeholders).** Le vantail n'est plus la porte de maison du
village mais une pièce du kit, `dungeon::doorMesh`, faite aux mesures de
l'encadrement : `planks` (planches inégales, deux pentures et un anneau
de fer), `grille` (barreaux et plats de fer), `slab` (une dalle dressée
en travers, calée de pierres). Sous un arc, la tête des planches et des
barreaux suit le cintre. Le thème choisit (`door`, `doorLayer`,
`doorPatch`) : planches pour la grotte, la mine et la glace, grille pour
la crypte, dalle pour le tertre. La même porte sert dehors et au pied de
la sortie, dedans ; elle porte les matières du donjon
(`DungeonStageInputs.doorOfKit`). L'outil de génération écrit
`door.cmesh` avec les autres fichiers ; `MapDungeons` l'injecte. Vu sur
captures (tertre, grotte, crypte). La porte ne s'ouvre pas : on la
traverse par l'interaction, comme avant.

**Entrées sur la mini-carte (2026-12-22, demande du dev).** La
mini-carte du mode spectateur (`MiniMapPanel`, bouton « Map ») montre
les entrées des donjons de la carte : un losange par donjon
(`MiniMapMark`, dessiné chaque image par-dessus le raster, sans
re-cuisson), **clair tant que le joueur n'y est pas entré, sombre
ensuite** (correction du dev le jour même : sombre voulait d'abord dire
« posé ») ; une fois le donjon posé le losange saute du site prévu à
l'endroit où l'entrée s'est calée ; le survol donne son numéro (celui de
`mapdungeon <n>`), son type et son état.

« Visité » = le joueur, en mode jeu, a voyagé dans le worldspace
intérieur (`performTravel`) ; la console `mapdungeon <n> enter` depuis
le spectateur ne compte pas. La scène tient l'ensemble
(`visitedPlaces`) et la sauvegarde l'emporte : un record
`VisitedPlaceForm` par lieu, ajouté aux records de la couche de
sauvegarde par le même crochet que l'état du feu (`extraRecords`), relu
au chargement — aucun mécanisme nouveau (§2.4). L'ensemble vaut pour
tout intérieur, maisons de village comprises ; seule la mini-carte le
lit pour l'instant. Console : `minimap` ouvre ou ferme la mini-carte. **Non vu** : la
capture d'image ne prend pas les fenêtres ImGui. La carte du joueur
(touche M) n'est pas touchée.

### 8.6 quinquies État du chantier (2026-12-22, passe close)

| Brique | État |
|---|---|
| 1 mesure | faite |
| 2 socle géométrie | faite |
| 3 espaces | faite |
| 4 vues | faite |
| 5 mission v2 | faite |
| 6 thèmes, mises en scène, eau | faite (verrous naturels de grotte reportés) |
| 7 matière, éclairage, performance | faite, image vue sur captures (4 thèmes) ; coût par image mesuré à la clôture (§8.9) |
| 8 échelles | faite, **grimpe non vérifiée en jeu** |
| 9 mine | faite (pompe reportée) |
| 10 grotte de glace | faite (sol glissant, mur fondant reportés) |
| 11 bâti : cave/crypte | faite (sans pièces d'architecture) |
| 12 tombeau à tertre | thème fait ; butte d'entrée avec la brique 13 |
| 13 placement sur la carte | faite, entrées vues sur captures ; **parcours non joué** (voir le journal ci-dessous) |
| 14 clôture | faite le 2026-12-22 (§8.9) : passe close, améliorations ouvertes |

Vérifié sans le jeu : 78 cas de test donjon (dont le bake de chacun des
cinq thèmes), la suite rapide entière, l'audit de déterminisme, la
validation de toute la pile de plugins, la compilation du corpus de
shaders, un démarrage du jeu sans erreur.

**À valider en jeu avant d'aller plus loin** (panneau « Dungeon
generation » → thème → Bake → Accept → entrer) :
1. la collision sur les ponts et les berges, les chutes dans un vide ;
2. les matières de roche et de maçonnerie, l'échelle des tuiles ;
3. la lisibilité des vides : voit-on l'autre rive, le coffre-fort
   depuis l'antichambre ? la portée des lumières suffit-elle ?
4. les escaliers du bâti (marches de 25 cm) et les échelles ;
5. les PNJ sur les ponts ; le nombre de torches ;
6. le coût image sur le M1 Air.

### 8.6 ter Évaluation du code v1 (2026-12-21)

Demandée par le dev avant la suite. Lecture complète de
`engine/dungeon/`, `world/dungeon/`, `DungeonGenTool`, des tests et des
points de contact dans `LandscapeScene`.

**Solide, gardé tel quel**
- Étages purs et déterministes, chacun testé (44 cas donjon).
- `MeshExtract` et `NavGrid` ne dépendent que d'une `DensityFn` : le
  bon seam, réutilisable sans retouche.
- Invariants VÉRIFIÉS (solvabilité en états de jeu, inondation de la
  nav) plutôt que réparations.
- Records : identités `Guid::combine`, add-or-update, table
  `kAnchorEmits`, `data::RecordStager` partagé.
- Discipline de couches respectée (`engine/dungeon` sans `data/`).

**Défauts d'architecture, et ce que la v2 en fait**

| Défaut | Conséquence | Réponse v2 |
|---|---|---|
| `slotCenter(params, pos)` sert d'oracle de coordonnées dans 5 fichiers ; `DensityField` se construit directement sur `SpaceGraph` | changer la forme d'une salle touche tout ; aucune trace de « ce qui a été creusé où » | `CarvePlan` devient le seul seam géométrique ; les stations portent leur position monde |
| `DungeonBake.cpp` fait tout (AO, validation nav, 3 passes de peuplement, choix de barrière, torches, orchestration) | 600 lignes sans frontière, torches en ligne dans `bakeDungeon` | éclaté : `DungeonShade`, `DungeonValidate`, `DungeonPopulate`, orchestrateur mince |
| La mine est câblée dans les couches génériques : `AnchorKind::OreVein`, PNJ « près du premier filon », `DungeonKit` à 6 cases, editorIds en dur dans l'outil, couleurs de roche littérales, `entranceDir` = −X, étages seulement vers le bas | un second thème demande du code partout | ancres par RÔLE + case de thème ; tout le reste dans `DungeonThemeForm` |
| Contrat numérique implicite et dispersé : trois limites de marche (0,5 / 0,55 / 0,6) dans trois fichiers ; la marge de saut de la nav (1,0 m) suppose un bruit ≤ 0,9 m sans le vérifier | un thème au bruit plus fort rend la nav fausse EN SILENCE | constantes réunies (`NavContract`) ; le champ expose sa marge, la nav la lit |
| `DensityField::sample` parcourt toutes les primitives deux fois, pour chaque échantillon de lattice, 6 fois par sommet (gradient) et 28 fois par sommet (AO) ; le champ est construit deux fois ; boucle de chunks mono-thread ; `anchorsOf` copie | tient pour 12 salles, pas pour des espaces à dizaines de primitives | grille d'accélération des primitives, un seul champ, gradient analytique par différences sur le cache de lattice |
| Un sommet ne porte qu'une couleur ; `uv` sans signification | impossible de mêler sol, paroi, glace, concrétion | couches de matière par sommet (§8.6 quater) |
| `NavGrid` ignore liens (échelles), eau, sauts | ni échelle ni siphon exprimables | liens hors-maillage + drapeau « noyé » |
| Identité d'un donjon = graine seule (`dungeonGuidFor(seed)`) | même graine, autre thème ou autres réglages → mêmes guids, écrasement | identité = (site ou graine, thème) |
| La logique levier → barrière et le chargement de la nav vivent dans `LandscapeScene.cpp` (5 974 lignes) | échelles et vannes l'alourdiraient encore | contrôleur dédié `game/scenes/DungeonInteractions` |
| Variété nulle du peuplement : une form par famille d'ancre (tout ennemi est le même `Bandit`) | « l'ennui des clones » déjà noté au §7 | pools pondérés par rôle dans le thème |
| Tests qui épinglent la géométrie v1 (entrée à `rayon` du centre, « une salle par slot ») ; `mineParams` dupliqué | seront faux par construction | réécrits sur les invariants (station atteignable, ancre sur sol) ; fabrique de params partagée |
| Commentaires au style journal (« playtest », « seed 1336 », « retour dev ») | contraire à la politique de commentaires du 2026-07-22 | les fichiers réécrits la suivent ; l'histoire reste ici |

Rien dans cette liste ne remet en cause le pipeline ; elle confirme que
le remplacement des étages mission/espace/champ/bake est le bon
périmètre et que `MeshExtract`, `NavGrid`, `DungeonRecords` s'étendent.

### 8.6 quater Structure, pièces et matières par type

Un donjon maçonné à arches et colonnes n'a ni la structure, ni les
modèles, ni les textures d'une grotte creusée. Le thème
(`DungeonThemeForm`) porte donc CINQ choix, pas seulement des poids :
le **backend** (creusé, bâti, mixte), la **loi de tracé**, le **jeu de
pièces**, la **palette de matières**, et l'**ambiance** (lumières,
ambiant, poussière, sons).

**Bibliothèque de matières des donjons.** Tableaux `.mtex` propres,
manifeste `game/data/base/dungeons/materials.toml`, cuits par
`cooker cook-terrain-materials` (comme `buildings/materials.toml`),
dessinés par le chemin triplanaire de `building.frag` avec un second jeu
de tableaux. Séparée de la bibliothèque du bâti pour pouvoir être cuite
sans ses sources (`assets-src/buildings` n'existe que sur le PC
Windows). Un sommet porte deux couches et un poids (sol/paroi par la
normale, dépôt par bruit) ; l'AO et l'humidité restent en couleur.

| Type | Backend | Parois | Sol | Dépôts et accents | Pièces générées | Props | Lumière et ambiance |
|---|---|---|---|---|---|---|---|
| Grotte naturelle | creusé | roche fissurée (`rock_face`, `cliff_grey`) | éboulis et gravier (`rocks_ground_06`, `Ground037`) | roche moussue près des entrées, calcite pâle sur les concrétions, boue au bord de l'eau | aucune pièce bâtie ; concrétions (stalagmites, stalactites, colonnes) et arches de roche en solides additifs du champ ; blocs d'effondrement du générateur `engine/rock` | os, restes de camp, feu de camp | pas de torches ; ambiant bas, lueurs ponctuelles (champignons, cristaux), gouttes |
| Mine abandonnée | creusé + pièces | roche sombre taillée (`rock_05`, `rock_06`), moins de bruit, parois plus planes | terre battue (`rocky_trail`), planches sur les passerelles | veine de minerai (couche dédiée, à sourcer), poussière | cadres de boisage (deux poteaux, un chapeau), étais, passerelle en planches, échelle, rail, chevalement du treuil | caisses, wagonnet (`Prop_Crate`, `Prop_Wagon`), étai (`Prop_Support`), grille | torches espacées, certaines éteintes ; poussière dense |
| Grotte de glace | creusé | glace bleue (à sourcer), bandes de débris | neige tassée (`snow-var2`) ou roche sous toit de glace | givre, congères (`snow-var3`) | stalactites et colonnes de glace, pont de neige | carcasses gelées | lumière bleutée diffuse (ambiant plus haut, teinté), vent |
| Cave / crypte | bâti | moellons et pierre de taille (couches `wall-rubble`, `wall-blocks`, `wall-mossy` du bâti) | dalles (à sourcer) ou terre battue | enduit tombé (`plaster-worn`), mousse, salpêtre | mur, dalle, voûte en berceau, arc de porte, porte bouchée, pilier carré, colonne ronde, niche, volée d'escalier, parapet, brèche | tonneaux, caisses, étagères, mobilier du générateur `Furniture` (table, banc, coffre), sarcophage | torches murales aux portes ; ambiant très bas |
| Tombeau à tertre | bâti | grandes dalles dressées (pierre sèche, `wall-blocks` à grande échelle) | terre, dalles brutes | racines, terre infiltrée, mousse | orthostates, linteau, dalle de couverture en encorbellement, pilier brut ; **ni arc ni voûte** | urnes, offrandes, sarcophage, pièges | aucune lumière posée ; ambiant minimal |

Constats sur les ressources :
- Le kit `ModularDungeon` du dépôt n'existe qu'en FBX/OBJ/Blend : il
  n'est pas chargeable (le moteur lit du glTF). Il reste inutilisé
  tant qu'il n'est pas converti ; le plan ne s'appuie pas dessus.
- `MedievalVillageMegaKit` (glTF) fournit caisses, wagon, étai, grilles,
  clôtures : assez pour la mine et la cave.
- Quatre matières manquent et sont à sourcer en CC0 (Poly Haven ou
  ambientCG) : **glace**, **dalles de sol**, **veine de minerai**,
  **calcite**. En attendant, une couche existante teintée les remplace,
  marquée dans le manifeste.

### 8.7 Différés du §7 rouverts par ce plan

Les autres motifs de cycle (brique 6), le second backend de géométrie
(brique 10), les clés-objets (briques 6-7), l'entrée depuis un
intérieur existant (cave, brique 10), les lacs et rivières souterrains
(brique 11), et les portals d'occlusion si la mesure de la brique 8 le
demande. Les autres différés gardent leur déclencheur.

### 8.8 Questions ouvertes (au dev) — toutes répondues le 2026-12-20

Réponses : échelles et escaliers praticables (mécanique programmée à la
brique 8) ; pas de kit existant, un générateur le fabrique ; eau en
intérieur dans le chantier ; les mines v1 sont re-générées, aucune
compatibilité. Les questions d'origine :

- Les échelles et l'escalade : mécanique joueur disponible, ou
  seulement escaliers, rampes et sauts vers le bas ?
- Bâti : générateur BÂTI ou kit de pièces pour les caves et le château ?
- L'eau en intérieur : dans ce chantier, ou thèmes aquatiques reportés ?
- Compatibilité : les mines v1 déjà exportées restent-elles
  régénérables à l'identique (ancien chemin gardé derrière
  `kDungeonBakeVersion`), ou accepte-t-on de les re-générer ?

### 8.9 Clôture de la passe (2026-12-22)

Le dev clôt la passe : « un bon début, encore largement améliorable ».
Branche `chantier-donjons-v2` fusionnée dans `develop`. Ce qui suit est
l'état laissé et la liste de reprise.

**Ce que la passe livre.** Cinq thèmes de donjon en données (grotte,
mine, grotte de glace, crypte, tertre) sur un pipeline mission → espaces
→ plan de creusement → roche (surface nets) ou maçonnerie (blocs) → nav
validée → peuplement → records ordinaires ; de vrais vides (gorges,
chambres, ponts, vues vérifiées, lacs) ; échelles grimpables ; kit de
pièces fait à la mesure (24 sortes, portes comprises) ; 24 matières et
21 objets sourcés CC0 ; banc de donjon ; placement automatique sur la
carte du bac à sable avec entrées, mini-carte et lieux visités
sauvegardés.

**Vérifié, et comment.** Tests headless (82 cas donjon, suite rapide
entière), audits de déterminisme et de couches, validation de la pile de
plugins, captures par démarrage scripté de chaque thème, de chaque
famille de pièces, de quatre entrées sur la carte et d'une entrée par la
console. **La suite de tests complète (lente) n'a pas été relancée à la
clôture** (décision du dev) : à faire avant un push.

**Jamais exécuté.** Une partie jouée (aller à une porte, entrer,
grimper, nager, combattre sur un pont, ressortir) ; le chargement d'une
sauvegarde faite dans un donjon ; la mini-carte à l'écran (la capture ne
prend pas ImGui) ; la persistance des lieux visités de bout en bout.

**Coût par image (M1, Release, fenêtre du démarrage scripté, vue du
cœur du donjon).**

| Donjon | GPU moy. / max | Image CPU moy. | Passes les plus chères |
|---|---|---|---|
| grotte, graine 2 | 17,2 / 22,7 ms | 20,6 ms | mainPass 7,0 · ssdm 3,3 · rcBuild 3,1 · rcMerge 2,9 |
| crypte, graine 2 | 14,9 / 17,0 ms | 21,7 ms | rcInject 7,3 · mainPass 6,2 · rcMerge 3,9 · rcBuild 3,5 |
| mine, graine 2 | 18,3 / 23,8 ms | 23,5 ms | mainPass 7,6 · rcInject 5,9 · rcBuild 3,3 · ssdm 3,2 |

Soit 43 à 49 images par seconde. Constats pour la reprise :
- `rcInject` monte à 6-7 ms dès que le lieu est éclairé (crypte, mine :
  torches) contre 1,1 ms dans la grotte sans lumière ;
- `mainPass` (6 à 7,5 ms) est le maillage du donjon lui-même, 120 000 à
  190 000 triangles sous le shader triplanaire à deux couches ;
- `copyHizWater` (1,5 à 1,9 ms) tourne en intérieur, où il n'y a ni
  occlusion GPU ni eau de carte : à vérifier.

*Rectification (2026-12-22).* La clôture annonçait d'abord que **la
végétation extérieure était dessinée depuis l'intérieur** (3 à 4 millions
de triangles lus dans `gpuperf`). **C'était faux.** `WorldRenderer` ne
dessine ni végétation, ni herbe, ni terrain en intérieur (passe
principale, miroir, cascades d'ombre et abri de pluie sont tous gardés
par `interiorMode`) ; le compteur lu n'était remis à zéro que par
`update()`, qui ne tourne pas en intérieur, et montrait donc la dernière
image extérieure — deux lectures à six secondes d'écart donnaient le même
nombre à l'unité près. Corrigé : `pumpStreaming` remet les compteurs à
zéro en intérieur (`clearFrameCounters`), `gpuperf` y lit désormais 0, et
le temps GPU est inchangé (16,3 ms), comme attendu. Leçon : un compteur
« par image » se vérifie en le lisant deux fois.

**Revue des différés.** Par ordre d'effet sur le jeu.

| Différé | Pourquoi reporté | Ce qu'il faut |
|---|---|---|
| `copyHizWater` actif en intérieur (1,5 à 1,9 ms) | vu à la mesure de clôture, non examiné | vérifier ce qu'il sert en intérieur, le garder ou le couper |
| À-coup de 60 à 225 ms à la pose d'un donjon | mesuré à la brique 13, non traité | étaler `stageDungeonRecords` et l'injection des maillages sur plusieurs images |
| Re-cuisson à chaque session (1 à 17 s en fond) | simplicité | cache disque du bake (maillages `.cmesh` + ancres), clé = (identité, `kDungeonBakeVersion`, thème) |
| Entrée d'une sauvegarde chargée dedans non calée | le terrain extérieur n'est pas résident | recaler l'entrée quand le terrain arrive (re-poser porte, habillage et marqueur) |
| Créatures par thème | tous les ennemis sont des bandits | acteurs dédiés dans les pools de `DungeonSpawnForm` (données seules) |
| Verrous naturels de grotte (siphon, étroiture) | la grotte se passe de verrous | arêtes noyées franchies à la nage, nav « noyé » pour les PNJ |
| Pompe et niveau noyé de la mine | eau statique seulement | levier apparié à un volume d'eau (`barrierForLever`) |
| Sol glissant, mur de glace à fondre | dépend des esprits (feu) et d'un tag de surface | tag `Surface.Ice` par trigger + GameplayEffect ; mur = barrière sensible au feu |
| Teinte de la glace | `Ice003` est une glace de lac presque noire | teinte et translucidité dans `building.frag` pour la couche glace |
| Portes et grilles dans les seuils intérieurs, niches, chaînes, cages, appliques, herse, treuil, lianes | le kit couvre le gros œuvre | nouvelles pièces de `DungeonKit` ; les modèles `PropIronGate`, `PropCastleDoor`, `PropTreasureChest` sont cuits mais posés nulle part |
| Les PNJ ne contournent pas les pièces du kit | la nav est cuite avant le kit | marquer les colonnes de nav sous une pièce qui a une collision |
| Premier tronçon de couloir sans voûte, tambours de colonne anguleux, bord sol/paroi en dents de scie sur les tabliers | finitions vues sur captures | pièces de `rib` jusqu'au seuil ; plus de pans ; reprise de `DungeonShade` |
| Objets : albedo seul, pas de plantes à feuilles | le matériau des statiques n'a ni normale ni découpe alpha | cartes normale/rugosité et découpe dans le chemin des statiques |
| Crypte au centre du village, pas dans une ruine | la trappe dans une coque du plan de village n'est pas faite | choisir un lot en ruine du `VillageBuildingPlan`, entrée dans son emprise |
| Scatter non écarté des entrées, roche d'entrée brun-rouge, tertre possible dans la neige | finitions vues sur captures | trou de scatter autour du site ; couches d'entrée accordées au terrain ; test de la ligne de neige au site calé |
| Pas d'export avec la carte, pas de chemin vers les entrées, pas de repère sur la carte du joueur | hors du périmètre de la passe | pendant de `exportVillageBuildings` ; `MapPath` vers le site ; marques dans `MapController` (la mini-carte du spectateur les a) |
| Donjons d'une carte quittée gardés en mémoire | simplicité | retirer records et maillages au changement de carte |
| Méandres de canyon de glace, gabarits de salles authorés (`DungeonRoomForm`), PNJ sur les échelles, courant souterrain, entrée depuis un intérieur intact, les cinq autres thèmes du §8.5 | plan initial, non atteints | inchangé |

**Ménage fait à la clôture.** L'ancien kit fixe (`world::DungeonKit`,
`paletteOf`, la surcharge de `stageDungeonRecords` qui le prenait) est
sorti de l'API : il ne restait que dans les tests, où il vit désormais
comme outillage. `mine-kit.toml` reste : cinq de ses forms (barrière,
levier, coffre, minerai, ermite) sont instanciés par les thèmes.

**Sources des matières et des objets.** `assets-src/dungeons` est hors
dépôt. `python tools/scripts/fetch_dungeon_assets.py` les retélécharge
(Poly Haven, ambientCG, CC0) ; `--cook` recuit les tableaux de matières
et les 21 objets — vérifié : la recuisson reproduit les fichiers du
dépôt à l'octet près. Les tableaux de matières lisent aussi
`assets-src/terrain`.

