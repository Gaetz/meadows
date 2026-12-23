# BÂTI — bâtiments, ruines, villages et intérieurs générés

> Référence courante. À lire avant de toucher `engine/building/`,
> `world/building/`, `engine/terrain/generation/VillageLots`,
> `game/scenes/VillageBuildings`, `game/scenes/BuildingGenTool`,
> `building.frag` ou `game/data/base/buildings.toml`.
> **Le terrain des villages n'est pas ici** : choix des sites, terrasses,
> chemins, sentiers, gués, coutures entre cartes → `docs/PAYSAGE.md`.
>
> Journal complet : `docs/archive/BATI-JOURNAL.md`.

## 1. Contexte et décisions

Le monde visité est ancien, humide, en grande partie en ruine. Un générateur
fait les bâtiments, un placeur les pose sur les terrasses des villages et des
hameaux, un pont en fait des enregistrements ordinaires.

| Décision | Pourquoi |
|---|---|
| Maillage généré par notre code, pas d'assemblage de kit médiéval | des plans, des tailles et des usures sans limite de pièces |
| Rien de droit ni de neuf : tout bâtiment passe par une couche de vieillissement, intact compris ; la ruine en est le prolongement | un bâtiment « d'équerre » se lit comme une maquette |
| Matières CC0 (Poly Haven) mêlées sur un même bâtiment : plaques de réparation | un mur d'une seule texture se répète et paraît neuf |
| **Budget de polygones très faible, pas de subdivision des murs** : le relief de la pierre est l'affaire du shader, les triangles vont aux détails | le jeu doit tourner sur de petites machines |
| La pose est une **fonction pure du fichier des sites** (`settlements.txt`), calculée au chargement de la carte | la disposition se règle sans recuire de carte ; mêmes bâtiments à chaque session |
| Un bâtiment posé est un `StaticForm` et une `ReferenceForm` comme les autres | affichage, collision, édition, export et mods n'ont aucun chemin particulier (`CLAUDE.md` §2.12) |
| Un bâtiment entier a un intérieur à part, derrière une porte ; une ruine est une coque ouverte, visitée sans transition | pas de lumière ni de navigation intérieure à gérer dehors |
| La plupart des villages sont abandonnés ; un ou deux par carte sont habités ; chaque hameau tire son propre sort | ce qui a vidé le pays a frappé chaque lieu pour lui-même |

## Formes : un bâtiment qui a vécu

`bakeBuilding(BuildingParams) → BuildingBake` (`engine/building/Building.hpp`) :
pur, déterministe, sans rendu. Étapes : plan → volumes d'équerre →
vieillissement → ruine → normales et canaux cuits.

- **Un bâtiment est plusieurs volumes** (`Volume`) : un corps, puis 0 à 3
  ajouts, chacun sous son toit — rallonge dans l'axe, aile en retour (L ou T),
  appentis à un pan. Le côté d'attache n'a pas de mur. Pas de CSG : le faîtage
  d'une aile est prolongé dans le corps jusqu'à rencontrer son versant.
- **Les murs sont des solides fermés** qui se pénètrent aux angles : aucun
  joint à tenir. Un socle plus large les porte, prolongé de `foundationDepth`
  (1,2 m) sous le sol : sur une pente, la maison montre sa fondation.
- **Étages** (`storeys` 1 à 3) : volumes empilés, plus légers que le
  rez-de-chaussée, en encorbellement, posés un peu de travers ; le dernier de
  trois est en bois. `loftHeight` : une partie de bois sous le toit, sur son
  plancher.
- **Le toit est fait de pans** (`Pane`) dont les rangs sont communs : deux pans
  se rejoignent rang pour rang le long d'un arêtier. Pignon, croupe,
  demi-croupe (`hipStart` / `hipEnd`), profil bombé ou creux (`roofBulge`),
  débord négatif (toit en retrait), pan arrière prolongé (`catslide`), rangée
  de cellules à pignon (`gableRow`), égout soulevé au-dessus des fenêtres
  (`eyebrows`).
- **Le plan arrondi est un champ de position** (`Volume::rounded`) : tout est
  bâti d'équerre puis passe par le même champ. Un plan carré donne une maison
  ronde, un rectangle des bouts en abside.
- **Vieillissement** : `agedVolume` (par volume), puis `Settling` (errance et
  dévers communs). Faîtage en selle, murs ventrus, ouvertures de travers.

> **Règle du générateur : toute déformation est une fonction de la POSITION.**
> Deux sommets confondus avant le vieillissement le restent après. Une
> déformation qui dépend de l'appartenance du sommet (sa face, son mur) ouvre
> des fentes. Test : `building: ageing opens no seam in the masonry`.

- **Le maillage n'est coupé que là où il plie** (`meshStep`, 3 m). Un mur est
  un ruban de bandes verticales coupées aux ouvertures, pas une grille.
- **Une porte doit se passer.** Elle fait au moins 1,9 m (`kDoorTop`) et
  l'égout se soulève devant elle jusqu'à dégager 2,1 m (`kDoorPassage`) : la
  collision est le maillage, un toit bas arrête la capsule. Une porte d'aile
  qui tomberait sous le débord du corps devient une fenêtre. Test :
  `building: a traveler reaches every door`.

### La ruine

`BuildingParams::ruin`, 0 = entier, 1 = tracé de fondations.

| `ruin` | Ce qui tombe |
|---|---|
| 0,05 → 0,45 | le toit se perce carreau par carreau, chevrons à nu ; vantaux et vitres partent tôt |
| 0,45 | plus de toit, quelques pièces de charpente au sol |
| 0,4 → 0,65 | pignons et étages écrêtés ; le plancher devient des solives nues |
| 0,65 → 0,9 | murs écrêtés par assises de 0,3 m |
| 1 | tracé de fondations |

- **Un seul champ de faiblesse pour tout le bâtiment** (`Volume::weakness`),
  indépendant de `ruin` : seul le seuil avance. C'est ce qui rend la ruine
  **monotone** (rien ne revient quand on la pousse), et c'est testé.
- Tout ce qui s'accroche suit le mur : poteaux, chaînes d'angle, linteaux.
- La casse (dessus de mur en biais, bouts de bois rompus, pierres en saillie)
  évite l'aspect démonté rectangle par rectangle, presque sans triangles.
- Le maillage du toit peut être **vide** : l'appelant doit l'accepter.

### Les types

Un type est un jeu de fourchettes ; la graine en tire un bâtiment
(`paramsFor`). Enregistrement moddable : `data::BuildingTypeForm`
(`data/forms/BuildingForms.hpp`), traduit par `world::toBuildingType`.
Bibliothèque : `game/data/base/buildings.toml`, seize types :

`stone-house`, `hut`, `timber-cottage`, `farm`, `barn`, `blackhouse`,
`oval-house`, `roundhouse`, `stone-hut`, `reed-house`, `steep-thatch`,
`marsh-cottage`, `thatched-cottage`, `great-farm`, `catslide-house`, `turf-row`.

- `farm` est une longère : logis et grange sous un même toit (`barnShare`),
  cour murée possible (`yardDepth`).
- `role` : 0 logis, 1 ferme, 2 dépendance. `frequency` : son poids quand un
  village choisit ses genres ; 0 = jamais bâti dans un village.

**Budget de triangles**, tenu par les tests : maison seule < 1 200 ; avec deux
volumes < 2 400 ; deux niveaux < 2 100 ; trois niveaux < 3 000 ; pire stade de
ruine < 3 600.

## Matières : textures mêlées, humidité, réparations

- **Bibliothèque** : 16 couches, manifeste
  `game/data/base/buildings/materials.toml`, cuites par
  `cooker cook-terrain-materials` (préfixe `building`) au build. L'ordre du
  manifeste EST celui de `building::BuildingLayer`
  (`engine/building/BuildingLayers.hpp`) et de `building_layers.glsl`.
  Sources hors dépôt (`assets-src/buildings`) ; les `.mtex` sont livrés.
- **Contrat de sommet** : `uv` = deux couches (matière principale, matière de
  reprise) ; couleur = trois canaux cuits (ombre, où vont les réparations,
  humidité). `kGlassLayer` (−1) = vitre sombre sans texture. Le générateur
  cuit ces canaux parce qu'il connaît le pied des murs et les égouts.
- **`building.frag`** : projection triplanaire depuis le repère du bâtiment
  (aucun UV à déplier sur des formes tordues), parallaxe à auto-ombrage sur la
  face dominante, puis les dépôts : plaques de réparation à bord net mêlées
  par la hauteur, mousse dans l'humide, coulures. Ombres du soleil reçues ;
  ambiante d'intérieur sous un toit.
- Le même shader sert aux donjons avec une autre bibliothèque
  (`MaterialForm.dungeon`, `docs/DUNGEON-GEN.md` §8.4). La couche 15 est la
  mousse dans les deux : le dépôt du shader la lit.
- Réglages : `render::BuildingLook` (`BuildingMaterials.hpp`), panneau
  Rendering → « Buildings ». Le relief en espace écran (`screenRelief`) est une
  option éteinte : scintillement et étirement aux angles vifs.
- Sans tableaux cuits, repli sur le shader de maillage ordinaire.

## Ce qu'on réutilise (rien de parallèle)

| Besoin | Mécanisme |
|---|---|
| Maillage affiché et solide | `StaticForm`, `MeshCache`, collision cuite par `StreamingController` |
| Champ sur `MaterialForm` (`building`) | envoie le maillage au shader de bâti |
| Identités dérivées, re-pose qui patche | `Guid::combine`, `RecordStager` |
| Intérieur, portes, arrivées | `WorldspaceForm`, `CellForm`, `DoorForm`, `MarkerForm` |
| Meubles, coffre, lumières | `FurnitureForm`, `LoadoutEntryForm`, `LightForm` (projecteur lié au soleil) |
| Rues peintes, herbe et arbres écartés | `PathRun` / `PathField`, comme les chemins |

## Architecture

```
settlements.txt ─▶ world::planVillageBuildings ─▶ VillageBuildingPlan
 (villages, chemins)   (types du plugin, états, lots, rues)
                                   │
      bac à sable : game::VillageBuildings      export : world::exportVillageBuildings
        maillages dans le MeshCache               fichiers .cmesh
                                   └─▶ world::stageVillageBuildings ─▶ records
```

### Le village (`render::terraingen::placeBuildings`, `VillageLots`)

- **Voies** : la rue principale (`villageSpine`) monte par les terrasses et
  passe par le cœur ; une ruelle part d'elle sur chaque terrasse (en anneau sur
  une butte) ; un chemin de campagne rejoint la ruelle de la terrasse qu'il
  rencontre. Les maisons bordent d'abord la rue, puis les ruelles, façade sur
  la voie, serrées au cœur, parfois un jardin entre deux.
- **Une parcelle tient** si tout son rectangle est le sol plat d'UNE terrasse
  (à 0,35 m), hors des voies, hors de la place du cœur (7 m), à 1,2 m des
  autres. Son emprise est celle du bâtiment réel (`building::lotExtentOf`) :
  des boîtes « au pire » par type gaspillaient la moitié de la place.
- **Un style par village** : un logis dominant, un second, une ferme, une
  dépendance ; pas les seize types mêlés. Les fermes vont vers la lisière.
- **Combien** : 10 à 20 bâtiments, à l'échelle de sa surface.
- **État** (`villageStates`) : deux villages habités à partir de six, un sinon ;
  les autres ont une ruine de 0,22 à 0,95, chaque bâtiment ± 0,25. Dans un
  village habité, un bâtiment sur huit est quand même en ruine.
- **Raccords** : `PathRun::fadeStart` / `fadeEnd` à faux aux jonctions, sinon
  la peinture s'estompe et laisse un trou entre rue et chemin.

### Le hameau

Même fonction, autres règles : 2 à 5 bâtisses (`Village::hamlet` ; un camp de
berger en est un), fermes d'abord ; le long de son chemin ou autour d'une cour
(un sur deux, sol battu au milieu). Son replat est trop petit pour des rangées :
ce que les voies laissent libre se pose autour du cœur, façade vers lui, le type
tiré cédant aux plus petits. Habité une fois sur quatre.

### En jeu (`game::VillageBuildings`)

- Tous les bâtiments de la carte sont générés au chargement, un seul maillage
  chacun (`building::mergedMesh`), et posés en enregistrements vivants, jamais
  sauvés. Le streamer de cellules les affiche et cuit leur collision.
- Au-delà des cellules chargées, la classe dessine elle-même les mêmes
  maillages, jusqu'à `range` (900 m).

### Les intérieurs

- Bâtiment entier (`world::lotHasInterior`, ruine < 0,05) : un worldspace à
  lui, qui contient **le même maillage vu de dedans**, plus
  `building::interiorFit` (planchers du rez-de-chaussée, dessous du toit), un
  feu au foyer, un projecteur lié au soleil par fenêtre basse. L'intérieur est
  tourné comme la maison : le soleil entre par les bonnes fenêtres.
- Chaque porte est une paire de `DoorForm` sans modèle (le vantail est dans le
  maillage).
- **Mobilier** (`building::furnish`, `engine/building/Furniture`) : lit, table,
  banc, tabouret, coffre, générés une fois par sorte ; dos aux murs, loin des
  portes et du foyer. Les Forms du kit sont des données
  (`game/data/base/building-kit.toml`, `HouseBed`, `HouseTable`…), trouvées par
  editorId ; sans le kit, l'intérieur reste nu. Table et coffre sont solides,
  lit et sièges non.

### L'export

`world::exportVillageBuildings`, par « Accept map → records » de l'éditeur ou
`cooker bake-map --export-plugin` : les mêmes enregistrements, placés dans le
worldspace de la carte, et les maillages en `.cmesh` sous
`data/mods/terrain/map_X_Z/buildings/`. Une carte jouée depuis son plugin ne
génère rien, et un plugin chargé après la retouche par guid.

Mise en scène contre une base vide : la base vivante porte déjà les mêmes
guids, et chaque enregistrement doit être CRÉÉ par le plugin de la carte.

> **Les identités suivent l'indice du lot.** Changer la bibliothèque de types,
> les règles de pose ou recuire la carte décale les lots : une retouche vise
> alors un autre bâtiment.

### Outils

| Outil | Usage |
|---|---|
| Fenêtre « Buildings » (Spectateur, Édition) | un bâtiment régénéré à chaque curseur ; section « Villages » : portée, comptes |
| `building <x> <z> [seed] [age] [yawDeg] [storeys] [wings]` | un bâtiment à la main ; `upperWalls`, `woodenGables`, `loftHeight`, `ruin` se lisent à la suite |
| `buildtype <type> <x> <z> [seed] [age] [yaw] [ruin]` | un bâtiment d'un type |
| `village` / `village <n>` | liste, ou s'y rendre |
| `enter` | par la porte de la maison la plus proche |
| test ignoré « building: dump the types » + `tools/scripts/building_preview.py` | chaque type rendu hors écran, faces arrière en rouge : **c'est ce qui montre les trous** |
| test ignoré « village: dump the villages » | un village entier, même rendu |
| `landscape-report` | bâtiments par village et par hameau, écart du sol sous les lots |

## Leçons

- **Mesurer avant de placer** : l'axe des premiers villages était faux parce que
  l'ajustement du plan n'était pas centré sur ses échantillons ; le symptôme
  (« une colline rasée ») était au bout de la chaîne, pas dans la pose.
- **L'échelle se vérifie contre la capsule du joueur** (1,8 m), pas à l'œil :
  murs, portes et arbres étaient chacun faux à leur façon.
- **Un outil hors écran avant la capture en jeu** : les sommets faux d'une
  maison ronde n'étaient visibles qu'en faces arrière rouges.
- La bibliothèque standard ne vérifie qu'en Debug : passer une carte neuve en
  Debug attrape ce que Release laisse courir.

## Ce qui reste

**Pour le jeu**
- Les villages « habités » sont vides : ni habitants, ni métiers, ni emplois du
  temps ; les coffres ont un contenu fixe.
- Lieux de métier et de culte (auberge, forge, chapelle, moulin), tour, villes,
  ports, ruines isolées hors village : aucun type, aucune pose.
- L'étage n'est pas desservi ; une aile sans porte est une pièce où l'on
  n'entre pas.
- Portes animées et serrures.

**Pour l'allure**
- Rien n'écarte les arbres et l'herbe d'une maison, seulement des rues ; pas de
  végétation qui envahit une ruine (lierre, arbre poussé dedans).
- Pas de version allégée au loin : les bâtiments apparaissent à `range`.
- Un hameau peut mêler trois familles de maisons ; pas de muret autour de sa
  cour. Une terrasse unique reste un grand plat.
- Vitres sombres vues de dedans ; plancher de planches partout, cahutes
  comprises. Pas de matière propre pour la tourbe ni pour le torchis.
- Le remplissage d'un pan de bois ne tombe pas avant sa charpente. Pas d'étage
  sur les volumes ajoutés, pas de grange séparée plus haute que le logis.

**Pour la technique**
- Les maillages d'une carte quittée restent en mémoire.
- Dans le bac à sable, les bâtiments sont remis en scène par-dessus un plugin
  de carte : ses retouches n'y sont pas lues. Les rues peintes ne sont pas
  exportées, et la vue de loin n'existe que dans le bac à sable.
- Le terrain et les voisins devant une porte, une fois le bâtiment posé, ne
  sont vérifiés par aucun test ; ni les gravats d'une ruine avancée.
- L'occluseur de GI est la boîte englobante : à revoir pour une ruine ouverte.

**Sans verdict du dev au journal** : les intérieurs et leur mobilier, une carte
exportée puis jouée depuis son plugin.
