# DUNGEON-GEN — les donjons générés

> Référence courante. À lire avant de toucher `engine/dungeon/`,
> `world/dungeon/`, `engine/terrain/generation/DungeonSites`,
> `game/scenes/MapDungeons`, `DungeonBench`, `DungeonGenTool`,
> `game/data/base/dungeons.toml` ou le mouvement des PNJ en intérieur.
>
> Un donjon = une **graine** et un **thème** (un enregistrement). La sortie est
> faite d'enregistrements ordinaires. Le bac à sable pose et cuit les donjons de
> chaque carte. Passe v2 close et fusionnée le 2026-12-22 ; **jamais jouée de
> bout en bout** (§8.6 quinquies). Reste à faire : §8.9.
>
> Doc moddeur : `userdoc/dungeons.md`. Éclairage : `docs/RENDERING.md` §3.3.
> Journal complet : `docs/archive/DUNGEON-GEN-JOURNAL.md`.

## 1. Décisions structurantes

1. **Fonction pure** : `dungeon::bakeDungeon(DungeonParams)` → données CPU, bit
   pour bit identiques pour la même graine. Trois appelants : l'outil
   d'éditeur, le banc, la carte. Aucun code propre à l'un d'eux dans la
   bibliothèque.
2. **Étages empilés en Y dans UN worldspace intérieur** : salles traversantes,
   puits et ponts sont natifs. Pas d'un worldspace par étage.
3. **Une seule vérité géométrique**, un champ de densité analytique. Le
   maillage, la navigation, l'ombrage et les vérifications la lisent : ils ne
   peuvent pas se contredire.
4. **On vérifie, on ne répare pas** : un tracé qui casse un invariant est
   re-tiré sur la graine suivante d'un calendrier fixe.
5. **Un donjon n'est pas un silo** : portes ordinaires, même scène, même moteur
   de rendu, cellules retouchables avec tous les outils.
6. **« À tiroirs »** (l'algorithme à tiroirs) : grotte, mine, crypte, tombeau
   sortent du même pipeline en changeant des DONNÉES, pas du code.

## 2. Ce que la recherche a fixé

Sources : Dormans / Unexplored, Boris the Brave, Sersa Victory, metazelda,
Bloodborne (donjons du Calice), Deep Rock Galactic, Brogue, kits de Skyrim.
Liens et fiabilité de chaque lecture : journal, §2 et §8.2.

- **Mission, espace, géométrie séparés** ; chaque étage a son vidage lisible.
- **Le cycle est l'unité de design** : deux arcs différents entre deux lieux,
  chaque motif portant une intention.
- **Pas de moteur de réécriture de graphes** : la qualité vient des règles, pas
  du moteur. Des fonctions C++ et une substitution récursive suffisent.
- **Une anatomie du lieu d'abord** (approche, antichambre, cœur, coffre-fort),
  les cycles remplissent ensuite ; les obstacles se résolvent tard, par le thème.
- **Une grille dès le départ** : la planarité est garantie par construction.
- **Aucun générateur publié ne produit volontairement des surplombs** : il faut
  donc vérifier les vues après placement, comme la marche.
- Critiques à éviter (Calices) : balcons qui ne mènent à rien, culs-de-sac sans
  butin, routine levier-porte.

## 3. Architecture

`engine/dungeon/` est headless (ni rendu, ni `data/`). Les étages D1 à D7 sont
cités par les commentaires du code :

| Étage | Fichier | Ce qu'il fait |
|---|---|---|
| **D1** mission | `MissionGraph` | anatomie, cycles, verrous et clés, intensité, lignes de vue ; `isSolvable`, `criticalRoute`, `toDot` |
| **D2** espace | `SpaceGraph` | stations et vides sur une grille X × Z × étages, tunnels, ponts, arêtes impliquées ; `toAscii` |
| — creusement | `SpaceCarve` → `CarvePlan` | le graphe traduit en formes à creuser et en formes pleines |
| **D3** champ | `DensityField` | densité signée, analytique, évaluée depuis le plan |
| **D4** maillage | `MeshExtract` (roche, surface nets) ou `BlockMesh` (maçonnerie) | un maillage par cellule de 64 m, raccord au bit près |
| **D5** navigation | `NavGrid` | grille marchable à plusieurs niveaux par colonne, `.nvg` |
| **D6** habillage | `DungeonShade`, `DungeonPopulate`, `DungeonPieces`, `DungeonKit` | matières et occlusion par sommet, ancres, échelles, boisage, pièces |
| **D7** émission | `world/dungeon/DungeonRecords` | le bake en enregistrements |

Orchestrateur : `DungeonBake.cpp` ; étages internes : `DungeonStages.hpp` ;
vérifications : `DungeonValidate` ; lectures chiffrées : `DungeonMetrics`.
La couture données → moteur est `world::buildDungeonTheme`
(`world/dungeon/DungeonTheme`), **seul lecteur** de `DungeonThemeForm`.

### Contrats entre étages

- **Un sol est un plan exact.** Une forme qui creuse n'ouvre l'air qu'AU-DESSUS
  de son plan : le bruit ne sculpte que parois et plafonds, et deux formes de
  même hauteur se rejoignent sans lèvre. Une forme pleine (tablier, corniche)
  n'existe que SOUS son plan. Les formes pleines passent après tous les
  creusages.
- **Le champ minore la distance** à la surface, à `margin()` près : la nav et
  les lancers de vue avancent par bonds. Un bruit plus fort élargit la marge ;
  la supposer constante rendrait la nav fausse en silence.
- **Réseau global, coutures au bit près** : une face appartient au morceau qui
  possède son arête (roche) ou sa cellule d'air (blocs). **Pas de décimation**
  par morceau, elle ouvrirait les coutures.
- **Limites de marche** réunies : `kNavStep` 0,5 m entre colonnes voisines,
  `kNavFloorSnap` 0,6 m pour qu'une ancre soit « sur un sol ». Le marcheur
  Jolt monte 0,4 m : un ressaut entre les deux passe la nav et arrête le joueur.
- **Slots opaques** : une ancre porte un numéro que `world::DungeonPalette`
  résout. La bibliothèque ne voit jamais une Form.
- **`anchorsOf(kind)` EST l'identité** : les enregistrements sont numérotés par
  leur rang dans leur famille.

### Invariants vérifiés à chaque bake

1. **Solvabilité en états de jeu** (nœud, clés détenues), pas sur le graphe nu :
   depuis tout état atteignable, le retour à l'entrée existe. « Tout est
   atteignable » laisse des poches où un sens unique enferme le joueur ;
   « retour possible sans clé » rejette des poches légitimes.
2. **Marche** : chaque station atteignable, chaque lien marché le long de SA
   ligne (un détour n'excuse pas un pont cassé), chutes modélisées, et
   **aucun puits** : de partout où l'on tombe, un retour existe.
3. **Vues** : chaque ligne de vue construite est un segment d'air. Exigée sur
   les huit premiers tracés ; après, un donjon sans sa vue vaut mieux que rien.
4. **Ancres** : tout contenu est sur un sol de nav ; les acteurs, en plus, à
   l'écart des murs.

### Identités et re-Accept

- L'identité d'un donjon est (graine, thème), plus la carte et le site pour
  ceux de la carte ; elle EST le guid de son worldspace.
- Tout dérive par `Guid::combine` : refaire un donjon **patche** les mêmes
  enregistrements. Une famille qui rétrécit désactive ses restes.
- **Le générateur possède tous les champs de ses enregistrements** : une
  retouche faite dessus est écrasée au re-bake. Ce qui doit survivre est un
  ajout, ou un plugin chargé après.
- Les enregistrements partent deux fois : dans la session (export) et en direct
  dans la base (jouer tout de suite). Le brouillon AVANT l'ajout direct, sinon
  la base masque la création.

### Fichiers

- `.cmesh` (`engine/assets/CookedMesh`) : maillage tel quel. Pas de glTF ici :
  son décodage recentre au sol, faux pour un morceau aligné sur sa cellule.
- `.nvg` : la grille de nav, lue au voyage par son `NavGridForm`.
- `kDungeonBakeVersion` = 2 : à monter quand le contenu change.

## 4. Invariants du projet respectés

Headless et testé sans jeu (§2.10 de `CLAUDE.md`) ; portes, meubles, lumières,
volumes d'eau et conteneurs ordinaires (§2.11) ; sortie en plugin ordinaire
(§5) ; `dmath::` et ordres totaux (§2.13, `docs/DETERMINISM.md`).

## 5. Tests

`tests/Dungeon*Test.cpp` et `tests/CookedMeshTest.cpp`, un fichier par étage ;
les bakes sont dans la suite `slow`. Couverts : déterminisme de chaque étage,
solvabilité par motif et après placement, raccord entre morceaux, pont marchable
au-dessus d'un sol marchable, jonction de rampe sans ressaut, ancres sur la nav,
re-Accept sans doublon, le bake de chacun des cinq thèmes, choix des sites.

`DungeonMetrics` est journalisé par un balayage de huit graines. À regarder
quand on change le tracé : chemin critique (cible autour de 11 étapes ; la v1 en
avait 2 ou 3), portée de vue, part des sols sous 6 m d'air, tracés tirés par
donjon (1 à 1,5). **Un nombre de tirages qui monte signale une règle de
géométrie fautive**, pas une malchance.

## 6. Leçons encore vraies

### Géométrie

- **Toute forme creuse plonge sous son plan de sol de plus que l'amplitude de
  son bruit**, sinon le bruit soulève le fond et bosselle le sol.
- **Un saut d'étage réserve son prisme vertical entier**, même contre son
  propre tunnel : sinon un tunnel plat devient un balcon sur une goulotte. Une
  rampe ne touche jamais une salle et reste droite.
- **Une rampe coupe l'air sous son plan** (`Shape::cutsBelow`) : le bout rond
  d'un tunnel voisin creuse sinon une poche et une marche à son pied.
- **Tracer d'abord les tunnels exclusifs** (verrouillés, cachés, à sens unique) :
  les partagés enferment les stations.
- **Les échecs de placement « impossibles » sont une contrainte de degré ou de
  bord** : une station a au plus quatre tunnels, aucune ne se pose sur l'anneau
  extérieur. Agrandir la grille n'y change rien.
- **Un pont** part à plat 5 m avant de descendre ; son palier est coupé droit où
  la pente commence (`Shape::clipped`). Une berge court du côté que les ponts ne
  prennent pas : passer dessous fermait le retour depuis l'eau.
- **La station montrée est à la TÊTE de la faille** : au bout, les ponts la
  masquent.
- **Le bruit n'entame jamais la largeur d'un marcheur** (`Shape::intrude`).

### Personnages en intérieur

- **Aucun appel à `terrain::height` côté scène hors d'une garde
  `interiorMode`.** En intérieur le sol est le maillage de collision
  (`groundAt`, `game/scenes/NpcMovement`). Chaque oubli téléporte un PNJ à
  l'altitude du terrain au-dessus du donjon, où il disparaît.
- **Une sonde sans sol est un bord de vide : le pas est refusé.** Un PNJ
  cinématique ne tombe ni ne marche dans l'air.
- **Sol ET murs à chaque pas** : la sonde refuse un impact trop haut (sinon il
  grimpe dans l'évasement du mur), trois rayons couvrent la capsule, une
  dépénétration le repousse.
- **Coller aux murs est un coût, jamais une érosion** de la grille (elle
  couperait les passages étroits).
- Sans marqueur de patrouille chargé, un PNJ n'erre pas et sa vision est
  immobile : le bake en pose un par station simple.
- **Un combattant brisé fuit vers l'entrée** et passe la porte ; sorti juste
  après lui, le joueur le retrouve dehors, blessé. Détruire un PNJ en pleine
  frame demande de purger d'abord toutes les cibles qui le visent, joueur
  compris, puis de le retirer de la liste du directeur.

### Mesure

- **Un compteur « par image » se lit deux fois** avant d'en conclure : l'un
  d'eux montrait la dernière image extérieure et a fait croire, à tort, que la
  végétation était dessinée depuis un donjon.

## 7. Différés de fond, chacun avec son déclencheur

« On ne pré-optimise pas » : rien ici ne s'ouvre sans la raison nommée.

| Différé | Ce qui l'ouvre |
|---|---|
| Éboulement joué (un sens unique mis en scène) | un besoin de moment, pas de géométrie |
| Clés en objets, en plus des leviers | le premier donjon à clé d'inventaire ; les verrous sont prêts |
| Donjon cible de quête, minerai récolté à l'outil et vendu | les quêtes générées, l'économie |
| Portails d'occlusion, décimation à bords verrouillés | un coût mesuré sur le M1 |
| Recast / Detour | des agents de tailles variées ou beaucoup d'obstacles mobiles |
| Effets en cours d'un fuyard (poison, posture) transportés dehors | un cas vu en jeu |
| Salles faites à la main (une `DungeonRoomForm`, jamais écrite) | un lieu que les familles d'espaces ne savent pas faire |

## 8. Donjons v2

### 8.1 Ce que la v2 corrige

La v1 (mines) était solide et sans intérêt : des bulles d'une seule taille
reliées par des tubes, aucune vue, un but à deux couloirs de l'entrée, un seul
verrou, un thème écrit en dur. La v2 garde le pipeline et remplace mission,
espace, champ et peuplement.

### 8.2 Mission

- **Trois anatomies** (`Archetype`) : *Descent* (approche, antichambre, un cycle
  vers le cœur, coffre-fort derrière une serrure dont le gardien tient la clé),
  *Hub* (deux ailes, une clé au bout de chacune, deux verrous en série),
  *Gauntlet* (un long chemin gardé, la clé cachée en route).
- **Dix motifs de cycle** (`CyclePattern`), emboîtés en remplaçant une arête par
  un cycle ; branches latérales toujours fermées sur une récompense.
- **Intensité** par nœud, de 0 à la porte à 1 au but, avec un creux après chaque
  serrure : elle règle ennemis et mises en scène.
- **Sortie de service** : un raccourci du but à l'entrée, vu à l'aller, ouvert
  d'un levier au retour. **Ligne de vue** : le but se voit de l'antichambre,
  longtemps avant d'être atteint.
- `EdgeKindTraits` porte tout ce que les étages lisent par genre d'arête : un
  genre de plus est une ligne de table.

### 8.3 L'espace partagé

**Un nœud de mission est une station** (un sol plat), pas une salle. Elle est
seule, dans une bulle fermée, ou s'ouvre sur un **vide** que plusieurs stations
partagent : on voit l'autre rive avant de savoir y aller.

- *Faille* (`Chasm`) : gorge longue, stations alternées sur les deux rives,
  ponts à des hauteurs différentes. Peut être **noyée** (`waterShare`) : qui
  tombe nage jusqu'à une berge. *Chambre* (`Chamber`) : grande caverne, stations
  sur ses quatre côtés, piliers ; dans un thème bâti, une salle à colonnes.
- Une **invitée** s'ouvre sur le vide sans pont : vue maintenant, atteinte par
  ailleurs.
- **Arêtes impliquées** : un vide relie ce que la mission ne reliait pas (une
  chute, un sol ouvert). Elles entrent dans la vérification : un vide qui piège
  le joueur ou contourne une serrure n'est pas construit.
- Un tunnel vertical est une chute s'il est à sens unique, une **échelle** sinon
  (`ladders`).

### 8.4 Thème, matières, pièces

**Thème** : `DungeonThemeForm` (`data/forms/DungeonForms.hpp`) porte tout le
réglage, avec quatre familles d'enfants : `DungeonSpawnForm` (qui remplit un
rôle, à quelle intensité), `DungeonSetpieceForm` et
`DungeonSetpieceFeatureForm` (petites scènes qui choisissent leur lieu, leurs
éléments placés par RELATION — centre, paroi, côté entrée, fond — jamais par
coordonnées), `DungeonKitForm` (pièces).

**Deux mailleurs, un champ.** Un thème `built` creuse d'équerre et sans bruit ;
`BlockMesh` lit le même champ en cellules de 0,5 × 0,25 m : murs d'aplomb, sols
de niveau, pentes en marches de 25 cm. Chaque coin est poussé de quelques
centimètres par une fonction de sa position : le maillage reste fermé.
`floorSpacing` = `cellSpacing` / 2 est imposé, pour qu'une marche tombe juste.

**Matières** : une bibliothèque propre aux donjons, 24 couches
(`dungeon::DungeonLayer`, `game/data/base/dungeons/materials.toml`), pour TOUTE
surface — roche, maçonnerie, pièces, portes. Dessinées par le shader du bâti
(`MaterialForm.dungeon`, `docs/BATI.md` « Matières »), projetées depuis l'espace
monde pour ne pas repartir de zéro à chaque cellule. Une surface n'est « sol »
que si elle est presque de niveau. La mousse garde l'indice 15.

**Kit** (`DungeonKit`) : pièces faites À LA MESURE du lieu — arc à la largeur du
tunnel, colonne à la hauteur de la salle —, dans une grotte comme dans une
crypte ; chacune est une référence retouchable. Dix-sept sortes (`KitPiece`),
plus échelles, boisage, portes (`doorMesh` : planches, grille, dalle) et
entrées (`entranceMesh`).

**Objets** : 21 photoscans CC0 allégés par `cooker cook-prop`, simples
`StaticForm` (`game/data/base/dungeon-props.toml`) posés par les mises en scène.
Sources : `python tools/scripts/fetch_dungeon_assets.py` (`--cook` recuit).

**Lumière** : pas de soleil ni de ciel ; `WorldspaceForm.interiorReach` porte la
portée des lumières (diagonale du plus grand vide + 16 m, 160 m au plus). Les
torches ne projettent pas d'ombre.

**Joueur** : [E] sur une échelle, avant et arrière, saut pour lâcher
(`gameplay/actors/Climbing`). Les PNJ ne grimpent pas.

### 8.5 Types de donjons

| Thème | Anatomie | Ce qui le distingue | Lieu sur la carte |
|---|---|---|---|
| `DungeonCave` | Descent | aucune serrure, aucune torche ; failles, eau, concrétions | où l'eau ou une faille a ouvert la roche |
| `DungeonMine` | Descent | boisage, échelles, gradins, grilles et leviers, torches | 300 à 1 200 m d'un village |
| `DungeonIceCave` | Descent | failles hautes, neige et glace, ni torche ni serrure | au-dessus de la ligne de neige |
| `DungeonCrypt` (bâti) | Hub | brique, arcs, voûtes, tombeaux, deux clés | sous un village abandonné |
| `DungeonBarrow` (bâti) | Gauntlet | grandes dalles, bas et étroit, sans lumière | une butte à 400 m au moins de tout village |

Les cinq partagent les bandits comme ennemis. Types prévus, non faits : château
abandonné, antre de bête, citerne, temple d'esprit (à recouper avec
`docs/CHANTIER-ESPRITS.md`), grande caverne.

### 8.6 Sur la carte du bac à sable

- **Choix des sites** : `terraingen::planDungeonSites`, pur : lieux de la carte,
  villages et leur abandon, altitudes. Cryptes d'abord (elles ne peuvent pas
  bouger), 500 m au moins entre deux entrées. `mapSite` et `perMap` du thème
  donnent le type de lieu et le nombre par carte.
- **L'entrée** est au PIED du relief, tournée vers l'extérieur (son centre est
  sa roche, son eau ou son sommet), puis calée sur le sol fin le moins raide à
  120 m, jamais dans l'eau (`settleDungeonSite`). Seulement sur le terrain
  **cuit et résident** : l'aperçu grossier donnerait une autre place, et
  l'entrée doit être au même endroit à chaque session.
- **`game::MapDungeons`** : à moins de 450 m du voyageur, le donjon le plus
  proche est cuit sur un worker, un à la fois, puis posé. Rien n'est écrit sauf
  la grille de nav (`dungeon-cache/`).
- **Sauvegarde** : même carte, mêmes donjons, mêmes enregistrements. Une
  sauvegarde faite dedans cuit le donjon au chargement
  (`MapDungeons::ensure`). Les lieux visités sont des `VisitedPlaceForm`.
- La mini-carte du spectateur montre les entrées, sombres une fois visitées.
- Un donjon retouché à la main s'exporte en mod ordinaire par l'outil.

### Outils

| Outil | Usage |
|---|---|
| Fenêtre « Dungeon bench » (bouton **Dungeons**) | générer, survoler, puis **jouer** : c'est la scène du monde, avec le vrai joueur |
| `dungeon <thème> [graine]`, `dungeonview <lieu>`, `dungeonlight <0..1>` | le même par la console ; `dungeonview prop <n>`, `dungeonview piece <nom> [n]` |
| `mapdungeons`, `mapdungeon <n> [enter]` | ceux de la carte ; `minimap` |
| Panneau « Dungeon generation » de l'éditeur | Bake, Accept, Export |
| `MEADOWS_BOOT=dungeon`, `MEADOWS_DUNGEON="<thème> <graine>"`, `MEADOWS_BOOT_CONSOLE` | un donjon photographié sans main |

### Coûts mesurés (M1, Release)

Bake 1 à 4 s seul, 6 à 17 s pendant que le terrain se charge ; pose 60 à 225 ms
**sur une seule image**. En jeu, 15 à 18 ms de GPU (43 à 49 images par seconde) :
`mainPass` 6 à 7,5 ms (120 000 à 190 000 triangles) ; `rcInject` monte de 1 à
6-7 ms dès que le lieu a des torches.

### 8.6 quinquies À valider en jeu

Vérifié sans jouer : tests, audits, validation des plugins, captures de chaque
thème, des pièces et de quatre entrées. **Jamais exécuté** :

1. une partie entière : marcher jusqu'à une porte, entrer, grimper, nager,
   combattre sur un pont, ressortir ;
2. charger une sauvegarde faite dans un donjon ; les lieux visités de bout en
   bout ;
3. la mini-carte à l'écran (la capture ne prend pas ImGui).

À juger à l'œil en y passant : collision des ponts et des berges, lisibilité des
vides, portée et nombre des torches, marches de la maçonnerie, PNJ sur les
ponts.

### 8.9 Reste à faire, par effet sur le jeu

| Quoi | Ce qu'il faut |
|---|---|
| **Créatures propres au thème** (tous les ennemis sont des bandits) | des acteurs dans les pools `DungeonSpawnForm` : des données seules |
| **Trésors** : le contenu des coffres est fixe | tables de butin (`docs/MEADOWS-PLAN.md`) |
| **À-coup à la pose** (60 à 225 ms) | étaler `stageDungeonRecords` et l'injection sur plusieurs images |
| **Re-cuisson à chaque session** | cache disque, clé = (identité, `kDungeonBakeVersion`, thème) |
| Entrée mal placée quand on charge une sauvegarde faite dedans | recaler porte, habillage et marqueur quand le terrain arrive |
| Pas de chemin vers les entrées, pas de repère sur la carte du joueur, pas d'export avec la carte | un `MapPath` vers le site ; des marques dans `MapController` ; le pendant d'`exportVillageBuildings` |
| Verrous naturels de la grotte (siphon, étroiture) | arêtes noyées franchies à la nage |
| Pompe et niveau noyé de la mine | un levier apparié à un volume d'eau |
| Sol glissant, mur de glace à fondre | un effet tenu tant qu'on est dans la zone ; les esprits en intérieur (`allowsSpirits` est faux) |
| Crypte dressée au centre du village, pas dans une ruine | choisir un lot en ruine du plan de village |
| Portes et grilles dans les seuils intérieurs, niches, chaînes, herse, treuil | des pièces de `DungeonKit` ; trois modèles cuits attendent (`PropIronGate`, `PropCastleDoor`, `PropTreasureChest`) |
| Les PNJ ne contournent pas les pièces du kit | la nav est cuite avant : marquer les colonnes sous une pièce solide |
| La glace est presque noire | teinte et translucidité pour cette couche |
| Objets sans relief ni plantes à feuilles | normales, rugosité et découpe dans le chemin des statiques |
| Finitions : premier tronçon de couloir sans voûte, bord sol/paroi en dents de scie sur les tabliers, arbres devant une entrée, roche d'entrée brun-rouge, tertre dans la neige | voir le journal, §8.9 |
| Donjons d'une carte quittée gardés en mémoire | retirer enregistrements et maillages |
| `copyHizWater` coûte 1,5 à 1,9 ms en intérieur | la copie de profondeur y est nécessaire (l'occlusion la lit) ; reste à voir si la copie de couleur l'est aussi |
| Méandres de la glace, courant souterrain, PNJ sur les échelles, entrée depuis une maison intacte, les cinq autres thèmes du §8.5 | plan d'origine, non atteint |
