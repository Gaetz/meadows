# BÂTI — bâtiments et ruines générés

> Référence et journal du chantier **BÂTI** (ouvert le 2026-11-23, à la
> suite de PAYSAGE Z5 qui a posé les villages et leurs chemins). À lire
> avant de toucher `engine/building/`, `game/scenes/BuildingGenTool`, le
> shader de bâti ou la disposition des villages.

## 1. Contexte et décisions


Z5 a choisi l'emplacement des villages, taillé leurs terrasses et tracé les chemins,
mais aucun bâtiment n'existe dessus. Le monde visité est ancien, humide et en grande
partie en ruine : il faut un générateur de bâtiments de plusieurs types (maison de
pierre, ferme, cahute…) qui aient l'air **marqués par le temps** — par leurs formes
comme par leurs matières —, dont l'état de ruine fait partie du générateur, puis un
générateur de village qui les pose sur les terrasses.

Décisions du dev (23/11) :
- **Géométrie** : maillage généré par notre code (pas l'assemblage du kit médiéval).
- **Formes** : rien de droit ni de neuf — murs et toits légèrement convexes ou
  concaves, étages pas tout à fait alignés, matériaux mêlés (bois et pierre).
- **Textures** : libres de droits (Poly Haven), **mélangées sur un même bâtiment**
  pour donner des plaques de réparation (toits, parties en bois).
- **Intérieurs** : séparés dès le départ (porte → intérieur généré) pour les maisons
  intactes ; les ruines restent des coques ouvertes qu'on visite sans transition.
- **Présence** : cuits avec la carte ; le bac à sable les affiche, l'export de carte
  les écrit en enregistrements retouchables. Cela étend aux bâtiments la dérogation
  du bac à sable à la décision 6 de `docs/MEADOWS-PLAN.md` (« monde fait main ») —
  à inscrire dans ce document.
- **Ruine** : majorité de villages abandonnés à des degrés divers, 1 ou 2 villages
  habités par carte, eux-mêmes avec quelques bâtisses effondrées.

## Formes : un bâtiment qui a vécu

Le générateur construit d'abord un bâtiment « d'équerre », puis une **couche de
vieillissement** le déforme. Elle s'applique à tous les bâtiments, intacts compris ;
la ruine (plus bas) en est le prolongement. Un curseur « âge » par type et par village.

- **Toits** : faîtage qui s'affaisse en selle entre les pignons, pans creusés entre
  les fermes ou au contraire bombés (chaume), rives qui ondulent, débords inégaux.
- **Murs** : ventre (bombement à mi-hauteur), fruit (plus épais à la base), léger
  dévers, arêtes et angles jamais d'aplomb, nu du mur qui ondule sur quelques mètres.
- **Étages** : chaque niveau posé avec un petit décalage et une petite rotation ;
  encorbellements en bois qui débordent du rez-de-chaussée en pierre ; hauteurs
  d'étage inégales ; planchers qui penchent.
- **Ouvertures** : fenêtres et portes de tailles et de hauteurs légèrement
  différentes, linteaux fléchis, encadrements de travers.
- **Bois** : poteaux et poutres de sections irrégulières, légèrement tors, contrefiches
  ajoutées après coup (étais, béquilles contre un mur qui penche).
- **Volumes ajoutés** : appentis, auvents, cheminées reprises, rehausses — un
  bâtiment agrandi par à-coups, jamais d'un seul jet.
- **Matériaux mêlés par construction** : soubassement en pierre et étage en pans de
  bois, pignon en planches sur mur de moellons, angle repris en pierres plus grosses,
  travée rebouchée (ancienne porte murée), toit moitié tuiles moitié chaume.

Technique : subdivision suffisante des murs et des pans de toit (maille ~0,5 m) pour
que les déformations se lisent ; champs de bruit lents par bâtiment (graine du
bâtiment), appliqués avant le calcul des normales et de l'occlusion.

## Matières : textures mêlées, humidité, réparations

Aujourd'hui les objets posés n'ont qu'une texture plate par appel d'affichage, pas de
relief, et ne reçoivent pas les ombres du soleil (`mesh.frag`). Les bâtiments ont
besoin de mieux ; on **étend le système de matières du sol**, qui sait déjà tout
faire (tableau de textures cuit, mélange par hauteur, relief, dépôts par pixel).

- **Une bibliothèque de matières de bâti** : sources CC0 Poly Haven dans
  `assets-src/`, manifeste `game/data/base/buildings/materials.toml`, cuites en
  tableaux `.mtex` par le cuiseur existant (`cooker cook-terrain-materials`, étendu
  d'un second manifeste). Familles visées, 2 à 3 variantes chacune : moellons, pierre
  de taille, enduit/torchis, colombage, planches, bardeaux, tuiles, ardoise/lauzes,
  chaume, bois de charpente, mousse.
- **Un shader de bâti** (`building.frag`, sur le modèle de `terrain.frag`) : projection
  triplanaire depuis la position (aucun dépliage d'UV à gérer sur des formes
  déformées), relief par carte de normales, ombres du soleil reçues, puis les dépôts :
  - **plaques de réparation** : chaque surface porte une matière principale et une
    matière de reprise ; un masque de bruit à bord net, mélangé par hauteur (les tuiles
    hautes tiennent, les creux cèdent), dessine des plaques — tuiles neuves dans un
    toit ancien, bardeaux sur un trou de chaume, planches claires clouées sur un
    bardage gris, pierres rejointoyées ;
  - **humidité et âge** : mousse sur les pans au nord et dans les creux, coulures
    sombres sous les rives et les appuis de fenêtre, pied de mur assombri et verdi
    (remontées d'eau), lichen sur la pierre, bois grisé, enduit tombé qui laisse voir
    la pierre dessous.
- **Où vivent les choix** : le format de sommet (position, normale, uv, couleur) reste
  inchangé. Le triplanaire libère l'`uv` : il porte les deux indices de matière
  (principale, reprise) ; la couleur porte l'occlusion, l'usure et l'humidité, cuites
  par le générateur (qui connaît le nord, la hauteur, les débords).
- Réglages vivants au panneau (force des plaques, mousse, coulures, A/B), comme pour
  les chemins.

## Ce qu'on réutilise (rien de parallèle)

| Besoin | Mécanisme existant |
|---|---|
| Générateur pur, déterministe, hors rendu | patron `bakeDungeon` (`engine/dungeon/DungeonBake.hpp`) |
| Maillage CPU | `render::MeshData` / `MeshVertex` (`engine/assets/MeshData.hpp`), aides de `engine/render/MeshBuilder.hpp` (à déplacer hors de la lib de rendu), `noise::fbm` / `fbm3` (`engine/terrain/Noise.hpp`), `assets::bakeVertexAo` |
| Matières : tableaux cuits, mélange par hauteur, dépôts par pixel | `cooker cook-terrain-materials` + `.mtex` (`engine/assets/CookedTexture`), `terrain_blend.glsl`, la recette de dépôt de `terrain.frag` / `pathmap.glsl`, le triplanaire de `tree.frag` (écorce) |
| Maillage sur disque → affichage + collision | `.cmesh` (`engine/assets/CookedMesh.hpp`), `MeshCache`, `StaticForm.collides` cuit par `StreamingController::updateStaticColliders` |
| Enregistrements à identité dérivée, ré-export qui patche | `RecordStager`, `Guid::combine`, `stageDungeonRecords` (`world/dungeon/DungeonRecords.hpp`), `stageMapSettlements` (`world/terrain/MapRecords.cpp`, bases 0x7000-0x9000) |
| Intérieur, porte, marqueurs | `WorldspaceForm{interior}`, `CellForm`, `DoorForm.targetMarker`, `MarkerForm` — le patron de `game/data/base/village.toml` et de `DungeonRecords.cpp` |
| Mobilier, coffres, lumières | `FurnitureForm` + `FurniturePointForm`, `LoadoutEntryForm`, `LightForm` (projecteur de fenêtre `sunLinked`) |
| Types réglables + bibliothèque + scène d'aperçu | patron `ColonizedTreeTuningForm` / `TreeCreationScene` / `mods/tree-types.toml` |
| Site du village | `Village`, `villageTerraceAt`, `villageGroundAt`, `MapPath`, `PathField` (`engine/terrain/generation/Settlements.hpp`), sidecar `settlements.txt` (`game/MapBaker`) |
| Contrôle visuel par moi | `MEADOWS_BOOT_CONSOLE` + commande `look` + capture d'écran (session du 23/11) |

## Architecture

- **`engine/building/`** (lib de base, headless, à côté de `engine/dungeon`) :
  `bakeBuilding(const BuildingParams&) -> BuildingBake`.
  - `BuildingParams` : type, emprise (rectangle, L ou T sur une trame), étages,
    matières par partie, type de toit, **âge 0..1**, **ruine 0..1**, graine.
  - `BuildingBake` : quelques maillages fusionnés (murs, toit, bois, gravats) — une
    maison = 3-4 appels d'affichage —, boîtes de collision simples, ancres (porte,
    fenêtres, foyer, emplacements de mobilier), emprise au sol.
  - Étapes : plan → volumes d'équerre (murs épais découpés en panneaux autour des
    ouvertures, sans CSG ; pignons ; toit ; charpente) → **vieillissement** (formes)
    → **ruine** → normales, occlusion, canaux d'usure et d'humidité.
  - **Ruine** : un champ d'usure (bruit 3D + direction d'effondrement) abaisse le haut
    des murs par assises, perce puis retire le toit en laissant des chevrons, enlève
    porte et volets, entasse des gravats au pied des murs. Paliers lisibles : intact →
    toit percé → sans toit → murs écrêtés → simple tracé de fondations.
- **`BuildingTypeForm`** (réfléchi, `data/forms/`) : un type = un enregistrement
  (maison de pierre, ferme, cahute…) ; bibliothèque moddable, valeurs par défaut en C++.
- **Rendu** : `building.frag` + tableaux de matières de bâti ; `MaterialForm` gagne de
  quoi désigner ce chemin de rendu (un champ, pas un nouveau type).
- **Disposition du village** : `placeBuildings(village, paths, sol)` dans
  `engine/terrain/generation/` — parcelles sur les terrasses, le long du chemin et
  autour d'une place, façades tournées vers le chemin, rien sur les rampes, les talus,
  l'eau ni le chemin ; état du village (habité / abandonné + degré) et âge tirés de
  son hash. Résultat ajouté au sidecar `settlements.txt` (une ligne par bâtiment).
- **Cuisson** : la cuisson de carte écrit les `.cmesh` des bâtiments dans le dossier
  de la carte (bump de version, caches livrés).
- **Présence en jeu** : au chargement d'une carte du bac à sable, les bâtiments sont
  mis en scène comme enregistrements vivants (non sauvegardés) dans les cellules de
  l'Overworld — le streamer de cellules ordinaire les affiche, cuit leur collision et
  les décharge. À l'export de carte : `exportVillageBuildings`.
- **Intérieurs** : pour chaque maison intacte, un espace intérieur généré du même plan
  (sol, murs intérieurs, plafond à poutres — mêmes matières et même vieillissement),
  paire de portes + marqueurs, mobilier aux ancres, coffre, lumières de fenêtre.

## Briques (une à la fois, validation visuelle entre chacune, un commit par brique)

| Brique | Contenu | Recuisson |
|---|---|---|
| **B0** socle et formes | `engine/building/`, maison de pierre à un niveau, **couche de vieillissement des formes** (toit en selle, murs ventrus, ouvertures de travers), outil d'aperçu avec curseurs (âge, graine), tests de base | non |
| **B1** matières | textures Poly Haven, tableaux de bâti cuits, `building.frag` (triplanaire, relief, ombres reçues), **plaques de réparation**, mousse / coulures / pied de mur humide, réglages au panneau | non |
| **B2** étages et matériaux mêlés | étage en pans de bois sur soubassement de pierre, encorbellement, étages désalignés, plans en L, appentis et rehausses, étais | non |
| **B3** la ruine | champ d'usure, les cinq paliers, gravats, charpente à nu ; curseur de ruine dans l'aperçu | non |
| **B4** les types | cahute (bois/chaume), ferme (logis + grange + muret de cour) ; `BuildingTypeForm` + bibliothèque | non |
| **B5** le village | `placeBuildings`, état habité/abandonné par village, sidecar, instrument du rapport, `.cmesh` cuits, mise en scène dans le bac à sable | oui |
| **B6** les intérieurs | intérieur généré, portes, mobilier, coffre, lumières pour les maisons intactes | oui |
| **B7** l'export | `exportVillageBuildings`, test d'aller-retour, doc moddeur | non |

Les briques B0 à B4 se jugent dans l'outil d'aperçu, sans toucher aux cartes : le dev
valide l'allure d'un bâtiment avant qu'on en couvre les villages.

Hors périmètre, notés : habitants et emplois du temps, tables de butin, portes animées
et serrures, LOD lointain des bâtiments, hameaux/villes/ports, ruines isolées hors
village (POI), moulin/chapelle/tour, détails semés (gravats, touffes), végétation qui
envahit les ruines (lierre, arbres poussés dedans).

## Points à vérifier en cours de route (risques connus)

- Le shader de bâti est une brique graphique : A/B au panneau, non commitée avant le
  verdict visuel du dev.
- Taille des tableaux de matières (une vingtaine de couches en 1K ≈ le poids des
  matières du sol) et coût du triplanaire (3 échantillons par matière, 2 matières).
- Retirer les enregistrements vivants d'une carte quand on en change (le patron
  donjon ne fait qu'ajouter) — à vérifier en B5.
- Coût de cuisson de collision (2 maillages par image) : boîtes pour les murs droits,
  maillage seulement pour les ruines.
- L'occluseur de GI est la boîte englobante du maillage : acceptable puisque les
  intérieurs sont séparés ; à revoir pour les ruines ouvertes.
- La navigation des PNJ dehors suit le terrain : le sol de la terrasse reste le sol
  de la maison.
- Chaque bump de cuisson : caches livrés dans les dossiers Debug et Release ;
  `cooker bake-map` lancé depuis `cmake-build-release-visual-studio/tools`.


## Journal

- **2026-11-23 — B0 : le socle et les formes.** `engine/building/`
  (`bakeBuilding(BuildingParams) -> BuildingBake`, lib de base, headless,
  pur et déterministe) : une maison de pierre à un niveau — quatre murs
  épais taillés sur une grille de 0,55 m, les ouvertures laissées vides
  avec leurs tableaux, pignons montés sous le toit, toit à deux pans en
  dalle avec débords, cheminée, panne faîtière, pieds de chevrons,
  linteaux et appuis de bois, porte en planches, fenêtres à croisée sur
  fond sombre ; trois maillages (maçonnerie, toit, bois) ; ancres porte /
  fenêtres / foyer. **La couche de vieillissement** (`aged`) : des champs
  de position lents appliqués à TOUS les sommets par leur position — donc
  rien ne se détache : ouvertures tournées de quelques degrés et linteaux
  fléchis, murs ventrus (ou creux) à mi-hauteur avec un fruit au pied,
  pans de toit creusés entre égout et faîtage, ligne d'égout qui erre,
  faîtage en selle (les têtes de murs suivent), errance générale de la
  maçonnerie tenue au sol, dévers. Normales recalculées après
  déformation (lisses sur une face, vives aux arêtes). L'outil d'aperçu :
  fenêtre « Buildings » (Spectateur / Édition) et commande de console
  `building x z [seed] [age] [yawDeg]` — une maison régénérée à chaque
  curseur, dessinée par le chemin ordinaire des maillages de scène,
  rien de sauvegardé. Tests `building*` : mêmes octets pour la même
  graine, maillages sains, la porte dehors, et le vieillissement déplace
  sans rien défaire (même topologie, déplacement borné). Couleurs par
  sommet provisoires (les matières sont B1). Vu sur captures : faîtage
  en selle, linteaux fléchis et dévers lisibles à âge 0,7.
- **2026-11-23 — B0 bis : une maison est plusieurs pièces** (retour dev :
  « des maisons composées d'une ou plusieurs pièces de tailles
  différentes, pas juste des rectangles » — avancé depuis B2). Un
  bâtiment = un corps principal + 0 à 3 **volumes** ajoutés, chacun une
  pièce sous son propre toit (`Volume`, bâti d'équerre dans son repère,
  vieilli là, puis tourné par quarts de tour et posé) : la **rallonge**
  dans l'axe sur le pignon sans cheminée (plus courte, plus étroite,
  plus basse, alignée sur la façade, le dos ou le milieu), l'**aile** en
  retour à l'arrière (plan en L ou en T ; son faîtage, jamais plus haut
  que celui du corps, est porté à l'intérieur jusqu'à rencontrer le
  versant — pas de CSG, la noue vient de l'intersection), l'**appentis**
  à un pan sous l'égout (au dos ou contre le pignon de la cheminée).
  Le côté d'attache n'a pas de mur ; les murs du corps ne percent rien
  sous un volume adossé (`Wall::taken`). `BuildingParams::wings` (−1 =
  tiré par la graine : 22 % sans ajout, 46 % un, 32 % deux),
  `BuildingBake::rooms` (une pièce par volume, hors partie portée dans
  le corps) pour les intérieurs de B6. Le vieillissement est scindé :
  `agedVolume` (par volume, dans son repère) puis `Settling` (errance
  et dévers communs à tout le bâtiment — ce qui était joint le reste).
  Test : sur 40 graines, plus de la moitié composées, chaque ajout plus
  petit que le corps, dehors, jamais plus haut.
- **2026-11-23 — B0 ter : des murs pleins, un socle** (retour dev : « il
  manque une réelle épaisseur des murs, ce qui évitera de devoir faire
  des jointures, et un socle : il est rare qu'une maison existe sans
  socle ou fondation »). (1) Chaque mur est un **solide fermé** (ses
  deux bouts sont refermés) : les murs se rencontrent en se pénétrant,
  il n'y a plus de joint à tenir quand le vieillissement les écarte ;
  épaisseur réglable jusqu'à 1,2 m. (2) Le **socle** : sous chaque mur
  bâti, une assise de pierre plus large que le mur (9 à 16 cm de
  ressaut), haute de `plinthHeight` × 0,7-1,3 selon le volume (chaque
  volume a été fondé en son temps), prolongée de `foundationDepth`
  (1,2 m) sous le sol — une maison posée sur une pente montre sa
  fondation au lieu d'un vide. Le socle s'interrompt aux portes, où une
  pierre de seuil déborde vers l'extérieur. Curseurs au panneau.
- **2026-11-23 — fentes dans la maçonnerie** (retour dev : « il y a des
  trous entre la surface d'un mur et la surface de son épaisseur »).
  Deux causes, une même racine — un déplacement qui dépendait de
  l'APPARTENANCE du sommet et non de sa PLACE : (1) les bandes
  d'épaisseur (tableaux, dessus, bouts) copiaient les sommets de la
  face sans leur rôle, donc sans le fruit du pied de mur → elles
  restaient en place pendant que la face avançait ; elles sont
  maintenant les JUMELLES des sommets copiés (même rôle, même charge).
  (2) Le fruit poussait chaque face selon la normale de SON mur → à
  l'angle, les deux murs (assemblés en onglet) s'écartaient ; le fruit
  est désormais un champ de la position (direction « loin du milieu du
  volume »), identique pour deux sommets au même endroit. **Règle du
  générateur : toute déformation est une fonction de la position ;
  deux sommets confondus avant vieillissement le restent après.**
  Test `ageing opens no seam` : les arêtes libres de la maçonnerie
  (sommets confondus soudés) sont les mêmes à âge 0 et à âge 1.
- **2026-11-23 — B1 (a) : les matières** (non commité avant le verdict
  visuel). Recherche demandée par le dev sur le rendu de pierre de
  Crimson Desert : d'après les analyses de la communauté (aucune source
  officielle), le moteur BlackSpace fait un **déplacement en espace
  écran** (l'image rendue sur le modèle droit est déformée le long de la
  normale par la carte de hauteur), avec repli en parallaxe et un fort
  auto-ombrage ; défauts connus : scintillement avec les filtres
  temporels, étirement aux angles vifs, ombres portées qui ignorent le
  relief. Le moteur a déjà cette famille (`ssdm_*.frag`, l'essai du dev
  sur les troncs). **Décision dev : la combinaison** — vrai relief dans
  le maillage généré + parallaxe à auto-ombrage dans le shader + la
  passe en espace écran en option.
  Livré dans cette étape :
  - La bibliothèque : 16 matières CC0 Poly Haven (`assets-src/buildings`,
    manifeste `game/data/base/buildings/materials.toml`), cuites en
    quatre tableaux `building_*.mtex` par le cuiseur du sol (troisième
    argument `prefix`), recuisson automatique au build
    (`building-materials`). Couches = `building::BuildingLayer`
    (`engine/building/BuildingLayers.hpp`).
  - `render::BuildingMaterials` (chargement, groupe de liaison aux
    unités du sol 0/3/8/9, `BuildingLook`) et le chemin de rendu :
    `MeshInstance::building` → `building.vert/.frag`, ombres du soleil
    reçues (ce que `mesh.frag` n'a pas). Sans tableaux (GL, fichiers
    absents) : repli sur le shader de maillage ordinaire.
  - `building.frag` : projection triplanaire depuis le repère du
    bâtiment, parallaxe à 14 pas sur la face dominante avec
    auto-ombrage (3 prises vers le soleil), puis les dépôts — plaques
    de RÉPARATION (seconde matière, bord net, mélange par hauteur),
    mousse (humide, vers le haut ou le nord, creux d'abord), coulures.
  - Le générateur écrit dans chaque sommet ses deux couches (uv) et
    trois canaux cuits (couleur : ombre, où vont les réparations,
    humidité — pied de mur, sous l'égout, toits). Matières tirées par
    bâtiment ; un volume ajouté suit le corps 2 fois sur 3.
  - Réglages vivants : Rendering → « Buildings ».
- **2026-11-23 — B1 (b) : le budget de polygones, les détails.**
  Décision dev : **pas de subdivision des murs** — le budget de
  polygones reste très faible (le jeu doit tourner sur de petites
  machines) ; le relief de la pierre reste l'affaire du shader. Le
  « relief dans le maillage » de la combinaison est donc ABANDONNÉ.
  Les triangles vont aux détails, là où ils se justifient.
  - Le maillage n'est coupé que là où il plie. `BuildingParams::meshStep`
    (3 m, était une constante de 0,55 m) : la plus longue arête des
    murs, des pans et des poutres. Un mur n'est plus une grille : il est
    coupé en bandes verticales à ses bouts et aux côtés des ouvertures,
    chaque coupe ne porte que ses hauteurs utiles (pied, égout, ligne de
    toit, appui et linteau d'une ouverture, ou un point à mi-hauteur
    pour le ventre) et une bande est le ruban cousu entre ses deux
    coupes (aucun sommet sur une arête dont il ne fait pas partie, donc
    rien ne s'ouvre quand le mur plie). Les faces intérieures restent :
    les ruines en ont besoin. Un pan de toit garde une rangée à
    mi-pente. Les poutres perdent leurs faces invisibles (`BeamSkip`).
    Mesuré : corps + 2 volumes 8 400-11 200 triangles → 1 500-1 800 ;
    maison seule 920-980 (murs, socle et pierres de taille ≈ 600, toit
    104, bois ≈ 250). Test de budget (`< 1 200` / `< 2 200`).
  - `BuildingParams::dressings` (A/B dans l'aperçu), ≈ 300-400
    triangles : chaînes d'angle en pierre taillée à chaque angle libre
    (en saillie des deux murs, elles suivent le fruit du pied de mur),
    piédroits de part et d'autre de chaque ouverture, appui de fenêtre
    en pierre débordant, linteau de pierre une fois sur trois (sinon
    bois), cheminée avec larmier, couronnement et mitre (deux pots ou
    deux dalles inclinées).
  - Toits : la tuile est la règle (78 % : tuiles 58, tuiles moussues
    22 ; lauzes 11, chaume 9). Les plaques de reprise sont rares sur un
    toit (seuil du masque relevé) ; les murs gardent les leurs (enduit
    tombé).
  - Ce qui pèse encore : la face intérieure des murs et le dessous du
    toit doublent la coque (gardés pour les ruines), puis les chevrons
    sous l'égout et les croisillons des fenêtres.
- **2026-11-23 — B2 : l'étage de bois sur le rez-de-chaussée de pierre.**
  - `BuildingParams::storeys` (1, 2, ou -1 = tiré par la graine, 35 %
    de maisons à étage). L'étage est un VOLUME de plus
    (`VolumeKind::Upper`), posé sur le corps principal : le corps perd
    son toit (`Volume::roofed`), ses pignons s'arrêtent à l'égout, sa
    cheminée monte au-dessus du faîtage de l'étage (`chimneyTop`).
  - L'étage : murs minces (0,22 m) sans fruit, en pans de bois deux
    fois sur trois (enduit + charpente apparente en volume : sablières
    basse et haute, poteaux aux angles, de part et d'autre de chaque
    fenêtre et tous les 2,4 m, décharges dans les travées d'about,
    poinçon au pignon), sinon bardé de planches. Encorbellement de
    0,28-0,50 m sur la façade porté par des abouts de solives, parfois
    0,20 m sur le pignon libre. Plancher entre les deux niveaux.
  - Désalignement : l'étage est posé avec une petite rotation et un
    petit décalage, proportionnels à l'âge.
  - La selle du faîtage est commune aux deux niveaux (`sagShared`,
    `sagBase/From/To/Half`) : le pied de l'étage suit la tête du mur
    qui le porte.
  - Un étai : passé 0,45 d'âge, près d'une maison sur deux reçoit une
    pièce de bois butée contre son mur arrière.
  - `Room::storey` ; `BuildingBake::rooms` compte l'étage.
  - Console : `building x z [seed] [age] [yawDeg] [storeys] [wings]`.
  - Coût mesuré : maison à étage sans volume ajouté ≈ 1 900-2 000
    triangles (≈ 1 000 de plus qu'une maison basse : murs de l'étage et
    ses cinq fenêtres, charpente apparente ≈ 350, plancher et solives).
    Test de budget `< 2 100`.
  - Retour dev : un trou entre les deux niveaux. Le plancher ne
    remplissait que la moitié haute de l'intervalle ; il descend
    maintenant jusqu'aux murs porteurs et mord dedans (deux niveaux ne
    plient jamais tout à fait pareil). Au passage : un mur à pans de
    bois ne fait plus de ventre (le remplissage passait devant les
    poteaux, pièces droites), et les chaînes d'angle ont une coupe à
    mi-hauteur pour suivre le ventre du mur de pierre.
  - Demande dev : pierre visible, étage à la chaux, grenier en bois.
    `BuildingParams::upperWalls` (0 pans de bois, 1 planches, 2 enduit
    de chaux nu, -1 = graine : 45 / 25 / 30 %) et `woodenGables`
    (pignons bardés de bois au-dessus de l'égout ; -1 = graine : 60 %
    sur un étage, 30 % sur les autres volumes, jamais un appentis).
    Un mur qui suit le toit porte au-dessus de l'égout ses propres
    matières (`Volume::gableMain/gableRepair`, une seconde paire de
    sommets à l'égout dans `buildWall`). Un pignon bardé reçoit un
    entrait à la ligne d'égout et, sur le pignon libre, une trappe de
    grenier six fois sur dix.
  - Précision dev : il pensait à un vrai dernier étage en bois.
    `storeys` va jusqu'à 3 (graine : 35 % à étage, dont un quart à
    trois niveaux) ; les étages s'empilent en boucle (`Volume::level`),
    chacun en encorbellement sur celui qui le porte (le second moins :
    0,14-0,30 m), posé de travers à sa façon, avec son plancher. Le
    dernier de trois est en bois (planches 70 %, pans de bois 30 %) ;
    celui qui en porte un autre est plus souvent enduit à la chaux.
    `upperWalls` règle le premier étage. Trois niveaux ≈ 2 460-2 580
    triangles (test `< 3 000`).
  - Demande dev : pouvoir surélever la partie bois sous le toit, sur
    son plancher, jusqu'à faire une grange. `BuildingParams::loftHeight`
    (m ; 0 = aucune, < 0 = graine : une maison sur cinq, 0,6-2,4 m) :
    un niveau de bois de cette hauteur ajouté au-dessus d'un ou deux
    niveaux ; avec trois niveaux, le dernier EST cette partie bois et le
    curseur règle sa hauteur. Toujours en bois jusqu'au faîtage (pignon
    bardé), pas de fenêtre sous 1,7 m de mur (la trappe du pignon sert).
    Reste pour B4 (les types) : la grange proprement dite (grande porte,
    peu de fenêtres).
  - Non fait dans cette brique, noté : étage sur les volumes ajoutés,
    rez-de-chaussée lui-même en bois, texture de torchis propre (l'enduit
    sert de remplissage).
- **2026-11-23 — B3 : la ruine.**
  - `BuildingParams::ruin` (0 = entier, 1 = tracé de fondations), curseur
    « Ruin » du panneau Buildings, dernier argument de la commande
    `building`. Les stades, dans l'ordre : toit percé (0,05 → 0,45,
    chevrons entiers à nu sous les trous), toit disparu (0,45, quelques
    pièces de charpente au sol), pignons et étages écrêtés (0,4 → 0,65),
    murs écrêtés (0,65 → 0,9), tracé de fondations (1).
  - **Un seul champ pour tout le bâtiment** (`Volume::weakness`) : des
    plaques lentes plus un penchant (le côté par lequel il est tombé),
    dans le repère du bâtiment. Il ne dépend PAS de `ruin` : seul le
    seuil avance. C'est ce qui rend la ruine monotone — rien ne
    revient quand on pousse le curseur.
  - Murs : `layOutBands` découpe chaque mur en bandes et donne à chacune
    la hauteur qui reste (`Volume::standing`, arrondie à l'assise de
    0,3 m) ; les voisines de même hauteur sont refondues en une seule
    bande. `buildWall` monte chaque bande à SA hauteur : le dessus du
    mur descend en marches, le flanc de la plus haute est fermé. Une
    ouverture garde son linteau tant que le mur tient 0,25 m au-dessus
    d'elle, dessus et de chaque côté ; ensuite c'est une brèche jusqu'à
    l'appui (ou jusqu'au sol pour une porte).
  - Tout ce qui s'accroche suit le mur : chaînes d'angle, piédroits,
    poteaux du pan de bois arrêtés à sa hauteur ; linteaux, sablières
    hautes, décharges, poinçon retirés quand il ne tient plus. Vantaux
    et vitrages partent tôt (tirage par ouverture entre 0,10 et 0,32).
    La souche de cheminée tient 0,25 de plus que les murs, puis tombe
    avec les derniers.
  - Étages : le champ donne une hauteur ABSOLUE, les étages partent
    donc les premiers. Le plancher tient jusqu'à 0,5, puis il reste des
    solives nues là où les deux murs porteurs sont debout.
  - Toit : la dalle perd ses carreaux un à un (les plus faibles
    d'abord), chaque bord de trou est fermé. Maille de 1,6 m tant qu'il
    est percé.
  - Gravats : un tas bas (15 triangles) tous les 2,2 m environ au pied
    d'un mur qui a perdu plus de 0,6 m, dedans ou dehors.
  - Les sommets que la ruine laisse sans triangle sont retirés
    (`finish`) : le maillage et sa boîte sont ce qui tient debout. Le
    maillage du toit peut être VIDE (l'outil d'aperçu le saute).
  - Coût mesuré : le pire stade est le toit percé (maille plus fine +
    chevrons), ≈ +15-20 % sur la maison entière (1 600-2 100 triangles
    à un niveau avec volumes ajoutés, 2 150-3 000 à deux niveaux) ;
    toit disparu ≈ 1 300-1 400 ; tracé de fondations ≈ 600. Test :
    `< 3 600`, ruine monotone (hauteur, surface de toit), `ruin = 0`
    rend les mêmes octets qu'avant.
  - Non fait, noté : le remplissage d'un pan de bois qui tombe avant sa
    charpente ; la végétation dans la ruine ; la collision.
  - **La casse** (retour dev : le démontage était trop rectangulaire).
    Quatre ajouts, presque sans triangles : le dessus d'une bande
    écrêtée s'effrite en biais vers sa voisine la plus basse
    (`Wall::bandDip`, une extrémité garde toujours la pleine hauteur,
    donc `bandTop` reste le point haut et la ruine reste monotone) ; une
    pierre brisée en saillie au pied de chaque marche de 0,45 m ou plus
    (4 triangles, inégale d'un parement à l'autre) ; les bouts cassés
    (`Break_Start` / `Break_End` de `appendBeam` : les quatre coins d'un
    about rompus à des longueurs inégales, longs pour le bois, courts
    pour la pierre, zéro triangle) sur les poteaux, chaînes d'angle,
    piédroits, souche et bois tombés ; des chevrons rompus dont le pied
    tient encore à la sablière, et un ou deux blocs roulés près des tas.
- **2026-11-24 — B4 : les types.**
  - Un TYPE est un jeu de fourchettes ; un bâtiment en tire ses valeurs
    par sa graine (`building::BuildingType`, `paramsFor(type, graine,
    âge, ruine)`). L'enregistrement réfléchi et moddable est
    `data::BuildingTypeForm` (`data/forms/BuildingForms.hpp`), la
    couture données → moteur `world::toBuildingType`
    (`world/building/BuildingTypes`). Bibliothèque de base :
    `game/data/base/buildings.toml` (plugin ordinaire, chargé avant
    `adventure.toml`) — `stone-house`, `hut`, `timber-cottage`, `farm`,
    `barn`.
  - Ce que le générateur a gagné pour les porter (tous à des valeurs par
    défaut qui rendent les mêmes octets qu'avant) : `groundWalls`
    (maçonnerie, pan de bois, planches — murs de bois minces, sans
    pierre de taille, sans fruit, sans gravats), `roofCover` (tuiles,
    ardoises, chaume, planches), `chimney`, `windows` (part des fenêtres
    prévues qui sont percées), `barnShare` + `cartDoorWidth/Height`,
    `yardDepth`.
  - **La ferme est une longère** : logis et grange sous un même toit.
    `barnShare` est la part de la longueur, côté opposé à la cheminée,
    qui est grange : pas de fenêtre, une porte charretière en façade ;
    le logis garde le reste avec sa porte et ses fenêtres. À 1, c'est
    une grange seule. Une grange à part, plus haute que le logis, n'est
    pas faite (un volume ajouté est toujours plus bas que le corps).
  - Le muret de cour : pierre sèche sur trois côtés devant la façade,
    en tronçons de 2,6 m au plus qui ont chacun leur hauteur et leur
    propre tirage de ruine, portail entre deux piliers.
  - Aperçu : liste « Type » du panneau Buildings (la graine retire les
    valeurs, les curseurs les reprennent ensuite à la main) ; console
    `buildtype <type> x z [graine âge angle ruine]`.
  - Coût mesuré sur quatre graines (entier / pire stade de ruine) :
    cahute 694 / 794 ; chaumière à pans de bois 1 438 / 1 640 ; grange
    1 100 / 1 434 ; ferme avec cour 2 260 / 2 810 (14 m de long, jusqu'à
    deux volumes ajoutés, la cour ≈ 130).

- **2026-11-24 — B4, suite : architectures et courbes** (retour dev : « les
  types ne sont pas assez variés dans leurs architectures et courbes » ;
  dix-huit références choisies, deux familles retenues : le plan qui n'est
  plus un rectangle, le toit qui fait la silhouette).
  - **Le toit est fait de PANS** (`Pane`, `buildPane`) : deux longs pans et,
    aux bouts, une croupe ou un pignon. Les rangs d'un toit sont des
    niveaux de sa montée, communs à tous ses pans : deux pans se
    rejoignent rang pour rang le long d'un arêtier, et une rangée se
    réduit à un sommet à la pointe. `Volume::roofUnderside(x, z)` est le
    minimum des plans (longs pans, croupes), passé par un profil.
    `hipStart` / `hipEnd` : 0 pignon, 1 croupe depuis l'égout, entre les
    deux une demi-croupe (le pignon monte, puis un petit pan le coiffe).
  - **Le plan arrondi est un champ de position** (`Volume::rounded`),
    appliqué à tous les sommets après le vieillissement : dans le carré
    d'un angle, chaque carré centré sur le centre de l'angle devient le
    cercle qu'il contient. Rien n'est construit rond : murs, socle, toit
    et bois sont bâtis d'équerre puis passent par le même champ, donc ce
    qui était joint le reste. Un toit à croupes sur un plan carré devient
    un cône, sur un rectangle un toit à bouts ronds. `cornerRadius` : un
    mètre arrondit les angles, la demi-profondeur donne des bouts en
    abside, un plan carré une maison ronde. Les murs et les pans
    reçoivent des coupes dans les angles (`cornerMarks`, `fixedMarks`)
    que la ruine ne fusionne pas.
  - `roofBulge` : profil des pans, en part de la montée (bombé en dôme ou
    creusé). `roofOverhang` négatif : le toit est posé en retrait sur ses
    murs et laisse leur dessus à nu. Chaume et pierre sont posés épais
    (0,3 m) ; l'arêtier d'un toit de chaume est rabattu (`hipSoft`).
    `roofCover` 4 : la pierre, les murs continués par-dessus la pièce.
    `groundWalls` 3 / 4 : pierre nue, enduit.
  - `eyebrows` : les fenêtres des longs murs montent jusqu'à l'égout et
    l'égout se soulève au-dessus de chacune (mur et toit ensemble).
  - `catslide` : le pan arrière se prolonge sur un bas-côté qui court sur
    toute la longueur, à la même pente quand elle lui laisse de la place.
  - `gableRow` : le bâtiment est une rangée de cellules étroites, chacune
    sous son toit, pignon de planches en façade (`VolumeKind::Cell`).
  - Sous une croupe : la cheminée se place au bout du faîtage, un
    appentis remplace l'extension en ligne, une aile ne vient que si le
    faîtage lui laisse la place. Rien ne s'appuie contre un bout arrondi.
  - Onze types de plus dans `buildings.toml` : `blackhouse`, `oval-house`,
    `roundhouse`, `stone-hut`, `reed-house`, `steep-thatch`,
    `marsh-cottage`, `thatched-cottage`, `great-farm`, `catslide-house`,
    `turf-row`.
  - Coût sur quatre graines (entier / pire stade de ruine) : maison noire
    1 004 / 1 254 ; maison ovale 1 278 / 1 683 ; maison ronde 1 126 /
    1 450 ; cabane de pierre 650 / 822 ; maison de roseau 1 378 / 1 766 ;
    chaume raide 1 278 / 1 734 ; chaumière du marais 1 592 / 1 798 ;
    chaumière à sourcils 2 062 / 2 260 ; grande ferme 1 666 / 2 449 ;
    pan prolongé 1 454 / 1 716 ; rangée 2 028 / 2 282. Les types d'avant
    prennent deux triangles (le bout du faîtage fermé à chaque pignon).
  - **Aperçu hors écran** : le test-banc « building: dump the types »
    écrit chaque type en `.obj`, `tools/scripts/building_preview.py` les
    rend (trois vues, faces arrière en rouge). C'est ce qui a montré le
    sommet faux d'une maison ronde plus profonde que longue et le mur de
    côté qui perçait le pan prolongé.
  - Pas fait : la tourbe n'a pas de texture (la rangée est couverte de
    chaume), pas de porche à la maison ronde, pas de galerie sous le
    débord de la grande ferme, pas de pans de longueurs inégales hors du
    bas-côté.

- **2026-11-24 — B5, le village (première tranche : la pose et
  l'affichage).** B4 commité (`7546fb6`).
  - **La pose est une fonction pure du fichier des villages**
    (`settlements.txt` : villages et chemins), calculée au chargement de
    la carte : `render::terraingen::placeBuildings`
    (`engine/terrain/generation/VillageLots`). Donc **aucune recuisson,
    aucun bump de version** — c'est un écart au plan (« cuits avec la
    carte »), assumé : la disposition se juge et se règle sans attendre
    une cuisson. Les `.cmesh`, les enregistrements dans les cellules et
    la collision restent à faire (voir « pas fait »).
  - **Le tissu** : un village est son chemin de traversée plus quelques
    rues — en travers de la pente sur un escalier (une tous les ~34 m de
    terrasse), en anneaux sur une butte —, maisons des deux côtés, façade
    sur la rue, serrées au cœur et espacées vers le bord (une ruelle de
    1,5 à 4 m, parfois un jardin de 5 à 11 m). Les rues suivent le repère
    déformé du village (`villageLocalAt`), donc longent les talus sans
    les couper. Une parcelle tient si tout son rectangle est du sol plat
    d'UNE terrasse (à 0,35 m près : ni talus, ni rampe, ni jupe), hors du
    chemin, hors de la place du cœur (7 m), et à 1,2 m des autres. Une
    file s'arrête après 26 m sans place.
  - **L'emprise d'une parcelle est celle du bâtiment réel** : le placeur
    reçoit une fonction (type, graine) → emprise, que l'appelant remplit
    en générant le bâtiment (`building::lotExtentOf`, ~1 ms). Mesuré :
    les boîtes « au pire » par type gaspillaient la moitié de la place
    (une cahute de 4,8 m sort jusqu'à 7,4 m avec son extension).
  - **Les genres d'un village** : chaque type a un rôle
    (`BuildingTypeForm.role` : logis, ferme, dépendance) et une fréquence.
    Un village tire UN logis dominant, un second, une ferme et une
    dépendance : il a un style au lieu de mêler les seize types. Les
    fermes vont vers le bord (3 % au cœur, 30 % à la lisière).
  - **L'état** (`villageStates`) : un ou deux villages habités par carte
    (deux à partir de six), les autres abandonnés à un degré tiré par
    village (0,22 à 0,95) ; la ruine d'un bâtiment est ce degré ± 0,25.
    Dans un village habité, un bâtiment sur huit est en ruine.
  - **En jeu** : `world::planVillageBuildings` fait le pont données →
    moteur (un plan par carte, tenu par `SandboxWorldController`),
    `game::VillageBuildings` génère les bâtiments proches du joueur (deux
    par image, 72 au plus, portée réglable, 900 m par défaut) et les
    affiche par le chemin de rendu du bâti. Les rues et le tronçon du
    chemin bordé de maisons rejoignent le champ des chemins : sol peint,
    herbe et arbres écartés. Panneau Buildings, section « Villages » ;
    commande `village` (liste) et `village <n>` (y aller).
  - **Rapport** (`landscape-report`, lignes « buildings ») — carte
    (0, 0) : 79 bâtiments dans 6 villages (9 à 24 chacun), 2 habités,
    98 250 triangles en tout (6 000 à 33 000 par village), 31 rues ; le
    sol publié sous une parcelle est à 0,58 m au plus du niveau où elle
    est posée (les fondations descendent de 1,2 m), aucun point à plus
    d'un mètre.
  - **Aperçu hors écran** : le test-banc « village: dump the villages »
    écrit chaque village d'un `settlements.txt` en `.obj` (terrasses,
    rues, bâtiments), `building_preview.py` le rend (`NOGROUND=1`).
  - Pas fait : `.cmesh` cuits et enregistrements dans les cellules (donc
    **pas de collision** : on traverse les murs), instrument « aucun
    arbre dans une maison » (le semis ne connaît que les rues), LOD
    lointain (les bâtiments apparaissent à la portée), la terrasse reste
    en grande partie vide autour du noyau bâti (plafond de 10 à 20
    bâtiments par village, pour le budget de triangles), le chemin de
    traversée peint peut franchir un talus hors de sa rampe.

### 2026-11-25 — B5, suite : enregistrements, collision, puis le village repensé

**Enregistrements et collision.** Un bâtiment de village est un objet placé
ordinaire : `world::stageVillageBuildings` (`world/building/BuildingRecords`)
écrit, vivants dans la base résolue, un `StaticForm` par bâtiment (son propre
maillage, `collides`, hauteur absolue) et une `ReferenceForm` dans la cellule
sous lui, plus un `MaterialForm` dont le nouveau champ `building` envoie le
maillage au shader de bâti (`resolveMeshMaterials`). Identités dérivées du
guid de la carte et du rang de la parcelle : re-poser la même carte patche
les mêmes enregistrements, les références en trop sont désactivées. Le
streamer de cellules les fait apparaître, `updateStaticColliders` cuit leur
collision (maillage entier). Le paramètre `session` (nul aujourd'hui) est le
point d'entrée de l'export B7. `CellStreamer::reload` recharge une cellule
déjà résidente quand des références y arrivent.
Un bâtiment = UN maillage (`building::mergedMesh`) : un appel d'affichage au
lieu de trois. `game::VillageBuildings` génère tous les bâtiments de la carte
au chargement (101 en ~200 ms), les injecte dans le `MeshCache`, et ne dessine
lui-même que ceux qu'aucune entité ne montre déjà (au-delà des cellules
chargées) : la vue lointaine et l'objet solide sont le même maillage. Plus de
réserve de 72 emplacements ni de génération par image.
Non fait : `.cmesh` sur disque (viendra avec l'export), LOD lointain, les
maillages d'une carte quittée restent en mémoire.

**Le village repensé** (retour dev : villages peu naturels, pas de sens de
circulation, plateaux trop grands — « on dirait qu'on a rasé une colline »).
Cuisson v155.
- *Défaut trouvé* : l'ajustement du plan dans `fitVillage` n'était pas centré
  sur ses échantillons ; la hauteur du sol multipliée par ce décalage se
  lisait comme une pente (0,75 au lieu de 0,03). L'axe des villages n'était
  donc pas la ligne de pente, et les marches de 8 à 15 m étaient imposées à
  un sol presque plat. Corrigé.
- *Terrasses* : autant que la pente en demande — une par 2,6 à 3,4 m de
  dénivelé en travers de l'emprise, huit au plus, jamais moins de 17 m de
  profondeur ; marches entre 0,8 et 4,5 m ; talus épais d'une fois et demie
  sa hauteur (3 à 6 m). Emprise 50–68 m de demi-profondeur (70–95 avant).
  Sol plat : une seule terrasse, ou une butte basse à deux niveaux (marche
  1,8–2,8 m ; avant : trois niveaux de 7–10 m).
- *Circulation* : la rue principale (`villageSpine`) passe par le cœur et
  monte de la terrasse basse à la haute, en biais d'autant que sa pente (14 %)
  le demande ; elle est taillée dans le sol à son propre niveau et coupe les
  talus : elle remplace les rampes isolées. Une ruelle part d'elle sur chaque
  terrasse (`villageLaneAt` : au milieu d'une terrasse profonde, près du bord
  bas d'une terrasse étroite — un seul rang de maisons, dos au talus). Un
  chemin venu de la campagne s'arrête à la terrasse qu'il rencontre, rejoint
  sa ruelle et par elle la rue principale. Les maisons bordent d'abord la rue
  principale, puis les ruelles, les plus proches du cœur d'abord ; l'embouchure
  d'une ruelle reste dégagée.
- *Mesures, carte (0, 0)* : 7 villages (un de plus : l'emprise plus petite
  tient à plus d'endroits), 1 à 4 terrasses, 101 bâtiments, 101 772 triangles,
  sol sous une parcelle à 0,30 m au plus de son niveau.
- Limites : les sites retenus sont doux (le tri préfère le plat), donc peu de
  villages vraiment étagés ; une terrasse unique reste un grand plat ; pas de
  sentier de porte à ruelle (le champ des chemins n'a qu'une largeur) ; les
  arbres ne sont écartés que des rues.

À traiter ensuite (dev) : l'échelle — taille du personnage face aux
bâtiments (mur 2,5–2,8 m à l'égout), aux arbres et aux fougères.

**Raccords peints** (retour dev : la rue du village n'était pas reliée aux
chemins). Cause : un tronçon peint (`PathRun`) s'estompe sur 22 m à chaque
bout, donc tout raccord était un trou de peinture. `PathRun::fadeStart` /
`fadeEnd` (faux = jonction, peinte pleine) ; le tronçon d'entrée d'un chemin
part 40 m avant le village, par-dessus la fin estompée du chemin de campagne,
suit la ruelle jusqu'à la rue principale et ne s'estompe nulle part ; une
ruelle qui ne porte des maisons que d'un côté ne s'estompe pas à son
embouchure. Calculé au chargement : aucune recuisson.

### 2026-11-25 — L'échelle

Relevé (dev : le personnage paraît petit face aux arbres et aux fougères,
et face à certains bâtiments). Joueur, PNJ, bâtiments et cheval sont à
l'échelle humaine (capsule 1,8 m, yeux 1,7 m ; maison de pierre : mur
2,5–2,8 m, porte 0,9–1,0 × 1,85–2,0 m). Hors échelle : les arbres (facteur de
semis 4,8–8,4, soit 22–56 m pour un feuillu et 30–74 m pour un conifère), les
fougères (×3,5, 1,35–2,25 m) et les portes des types à mur bas (1,1–1,7 m,
sous la capsule du joueur).
- **Arbres** : le facteur de semis n'est plus une constante du code mais
  `LandscapeTuningForm::treeScaleMin` / `treeScaleMax` (→ `TerrainParams`),
  2,2–4,5 : feuillus 10–30 m, conifères 14–40 m. Impostors et collision des
  troncs suivent le même facteur. Le semis (pas de 8 m) n'est pas resserré.
- **Fougères** : ×3,5 → ×2 (0,6–1,3 m).
- **Portes** : une porte fait au moins 1,9 m (`kDoorTop`). Sur un long mur
  trop bas pour elle, l'égout se soulève au-dessus (le mécanisme des
  fenêtres à égout soulevé, `Brow`, avec une levée propre et une course
  proportionnée). Ailleurs (pignon, appentis, porte charretière) la porte
  garde ce que le mur peut tenir. Les murs ne changent pas.
- Herbe et rochers : inchangés.
- L'empreinte figée du semis (`VegetationScatterTest`) est recapturée pour
  Windows (Debug et Release d'accord) ; l'entrée macOS reste à recapturer
  sur cette machine-là.

### 2026-11-26 — L'accès aux portes

Retour dev : dans le village de départ, on ne passe pas sous le chaume pour
atteindre la porte. Mesuré par un test (`building: a traveler reaches every
door` : un gabarit de 0,6 × 1,85 m marché de 3 m jusqu'à chaque porte, 15
types × 60 graines, entiers et à toit percé) : presque toutes les portes
des types à débord étaient barrées, l'égout pendant entre 0,9 et 1,65 m
devant elles (mur bas + débord + pente raide). La collision d'un bâtiment
est son maillage : le toit arrête la capsule.
- **L'égout se soulève devant toute porte** d'un long mur, assez pour que
  son bord dégage 2,1 m (`kDoorPassage`) — et non plus seulement quand la
  porte dépasse le mur ; sur tous les volumes couverts, ailes, rallonges et
  appentis compris (`canLiftEave`).
- **Porte d'aile ou de rallonge** : hors du débord du corps contre lequel
  elle est bâtie (`Volume::bodyEave`), sinon une fenêtre à sa place. Elle
  tombait sous l'égout arrière du corps, ou derrière son étai.
- **Porte en pignon** (rangée de cellules) : jusqu'à la ligne d'égout, le
  pignon lui sert de tête ; une cellule à porte a un mur d'au moins 2,06 m.
- `Anchor::height` : la hauteur libre d'une porte.
- Résultat : 0 porte barrée sur 1 426, toutes d'au moins 1,85 m. Prix : la
  vague du toit au-dessus de la porte est marquée sur les types bas (hutte :
  0,7 m, chaume raide : plus d'un mètre) ; carte (0,0) 101 772 → 108 651
  triangles ; budget « deux volumes ajoutés » 2 200 → 2 400.
- Non couvert : le terrain et les voisins devant la porte une fois le
  bâtiment posé, les gravats des ruines avancées.
- **Rez-de-chaussée + 0,2 m** (retour dev, même jour) : `wallHeightMin/Max`
  des seize types de `buildings.toml`, les défauts de `BuildingTypeForm` /
  `BuildingType` et `BuildingParams::wallHeight` (2,6 → 2,8). La vague de
  l'égout au-dessus des portes baisse d'autant. Carte (0,0) : 108 675
  triangles ; test des portes toujours à 0 barrée.
- **Les trois types bas du village de départ** (cahute, maison ronde,
  chaumière de marais) : encore + 0,2 m de mur, pris par le soubassement
  (`plinthHeight` + 0,2) — la partie de mur au-dessus de la pierre garde
  ses proportions. Ces types valent pour toute la carte, pas pour ce seul
  village.

### 2026-11-28 — B6, premier temps : on entre dans les maisons

Une maison entière (ruine < 0,05, `world::lotHasInterior`) a un intérieur :
un espace intérieur à elle (`WorldspaceForm` + une cellule de 64 m), qui
contient **le même maillage** que dehors, vu de dedans — les murs ont déjà
leur face intérieure, portes et carreaux sont à deux faces. Rien n'est
généré en double : même plan, mêmes fenêtres, mêmes déformations.
- **Ce qui manque au maillage vu de dedans** : `building::interiorFit` —
  le dessous du toit (le toit retourné, il n'est dessiné que du dessus) et
  un plancher sous chaque pièce du rez-de-chaussée. Maillage à part,
  solide, même shader.
- **Portes** : chaque ancre de porte du bâtiment donne une paire de
  `DoorForm` sans modèle (le vantail est dans le maillage), chacune menant
  au marqueur d'arrivée de l'autre côté. `Anchor::thickness` dit l'épaisseur
  du mur traversé. Une porte sans nom n'est pas un lieu de la carte
  (`MapController`).
- **Orientation** : l'intérieur est tourné comme la maison l'est dehors,
  pour que le soleil entre par les bonnes fenêtres.
- **Lumières** : un feu au foyer (`Anchor::Kind::Hearth`), un projecteur de
  fenêtre lié au soleil par fenêtre du rez-de-chaussée.
- `building.frag` : ambiante hémisphérique en intérieur (la règle de
  `mesh.frag`), pas de pluie dedans.
- Commande `enter` : par la porte de la maison la plus proche.
- Carte (0,0) : 27 intérieurs, 43 portes, générés au chargement (182 ms
  pour les 101 bâtiments, intérieurs compris). Aucune recuisson.
- Limites connues : une aile sans porte est une pièce où l'on n'entre pas ;
  l'étage n'est pas desservi ; les carreaux sont sombres vus de dedans ;
  plancher de planches partout, cahutes comprises ; pas encore de mobilier
  ni de coffre (second temps de B6) ; l'export (B7) reçoit ces
  enregistrements par le même appel.

### 2026-11-28 — B6, second temps : le mobilier

- **Cinq meubles générés** (`engine/building/Furniture`,
  `building::furnitureMesh`) : lit, table, banc, tabouret, coffre — des
  boîtes de planches un peu de travers, 30 à 70 triangles chacun (210 pour
  les cinq), même format de sommet et même shader que le bâti. Un maillage
  par sorte pour toute la carte, injecté au démarrage.
- **Le kit est de la donnée** (`game/data/base/building-kit.toml`, patron du
  kit de mine) : `HouseBed`, `HouseBench`, `HouseStool`, `HouseChest`
  (`FurnitureForm`, avec leurs points d'usage et le contenu du coffre en
  `LoadoutEntryForm`), `HouseTable` (`StaticForm`), résolus par editorId.
  Sans le kit, les intérieurs restent nus.
- **Le placement** (`building::furnish`) : dans chaque pièce du
  rez-de-chaussée où mène une porte, dos au mur, le plus loin des portes,
  à l'écart du foyer ; table au milieu si elle tient avec de quoi tourner
  autour, banc le long ; dans un plan arrondi le meuble se décolle du mur
  (`Room::cornerRadius`). Logis : lit, coffre, table et banc (ou tabouret).
  Pièce ajoutée : second lit ou de quoi s'asseoir. Dépendance (rôle 2) :
  un banc, parfois un coffre.
- `FurnitureForm::collides` : le coffre et la table sont solides, le lit
  et les sièges non (on y va pour s'en servir).
- Carte (0,0) : 99 meubles dans 27 intérieurs.

### 2026-11-28 — B7 : l'export

- **Une carte exportée emporte ses bâtiments**
  (`world::exportVillageBuildings`, appelée par `cooker bake-map
  --export-plugin` et par « Accept map → records » de l'éditeur) : les
  mêmes enregistrements que ceux du bac à sable (`stageVillageBuildings`,
  mêmes identités dérivées), écrits dans le plugin de la carte, et les
  maillages en fichiers `.cmesh` sous
  `data/mods/terrain/map_X_Z/buildings/` (`building_N.cmesh`, plus
  `building_N_inside.cmesh` pour un bâtiment où l'on entre), inscrits
  comme assets du plugin. Une carte jouée depuis son plugin ne génère
  donc rien : le streamer de cellules charge les fichiers.
- **Placés dans le worldspace de la carte** (guid = celui de la carte),
  pas dans celui du bac à sable. La mise en scène se fait contre une base
  de travail vide : rien ne bouge dans la session en cours, et chaque
  enregistrement est CRÉÉ par le plugin de la carte (la base vivante du
  bac à sable porte déjà les mêmes guids, `RecordStager::ensure` ne
  saurait plus dire « créé » de « livré »).
- `world::bakeLot` et `world::findVillageKit` : la génération d'un lot et
  la résolution du kit, communes au bac à sable et à l'export.
- **Retouches** : un plugin chargé après celui de la carte patche les
  enregistrements par leur guid (déplacer ou désactiver une référence,
  renommer un bâtiment, remplacer un `.cmesh` par l'asset du même guid).
  Les identités suivent l'indice du lot : changer la bibliothèque de types
  ou recuire la carte peut décaler les lots, une retouche vise alors un
  autre bâtiment.
- Le contrôle `cooker validate` connaît les cinq maillages de meubles
  (`game::runtimeMeshGuids`) : le kit de B6 y laissait cinq références
  pendantes.
- Test « a map's buildings round-trip through its plugin » (export →
  TOML → relecture → résolution : cellules de la carte, portes et
  marqueurs, meubles du kit, ré-export sans doublon, maillage refusé =
  rien d'écrit).
- Carte (0,0) exportée par le cooker : 4 261 enregistrements, 118
  fichiers `.cmesh` (8 Mo), `validate` propre, jeu démarré avec le plugin
  chargé sans erreur.
- **Limites** : dans le bac à sable les bâtiments restent générés au
  chargement et remis en scène par-dessus le plugin, les retouches n'y
  sont donc pas lues ; la vue de loin (`game::VillageBuildings`) n'existe
  que dans le bac à sable ; les rues peintes des villages ne sont pas
  exportées.
- **À regarder** : `bake-map` recuit toujours la carte, et la recuisson de
  (0,0) avec la même clé a donné une autre carte que le cache livré le
  25/11 (deux villages déplacés, 90 bâtiments au lieu de 101).
- **Cause (29/11, prouvée par trois recuissons hors des dossiers du
  dev)** : l'ordre de cuisson. `game::bakeMap` donne à l'hydrologie les
  tranches de bord des cartes voisines déjà en cache
  (`loadNeighbourBorderSlices`, impureté documentée dans `TileBake.hpp`).
  Recuite seule, (0,0) redonne le cache livré à l'octet près : la
  cuisson est déterministe et le code n'a pas dérivé. Avec (1,0) en
  cache : 60 → 53 lacs, le village 5 (à 290 m du bord est) déplacé,
  1,3 % des octets de sol changés. Avec en plus (−1,0) et (0,−1), cuites
  le 28/11 dans le dossier Release : 49 lacs, le village 4 (à 1 km du
  bord nord, la largeur de `waterMargin`) déplacé aussi, 2,9 %. La clé du
  manifeste ne porte pas l'état des voisines. Conséquence pour l'export :
  `--export-plugin` recuit, donc exporte une autre carte que celle du
  cache dès qu'une voisine a été cuite entre-temps. Non corrigé.
- **Mesure des coutures (29/11, `bake-map --keep --pair`, `--keep` = lire
  le cache sans recuire)**, bande de ± 64 m autour de la ligne, (0,0)
  contre (1,0) puis contre (0,−1), deux lignes « Open » :

  | État | Sol RMS / max | Points de rivière orphelins | Écart de surface max |
  |---|---|---|---|
  | est, cuites seules | 3,1 / 55 m | 16 | 23 m |
  | est, (1,0) a lu (0,0) = le cache livré | 4,6 / 59 m | 19 | 22 m |
  | est, trois tours alternés | 8,7 / 93 m | 29 | 87 m |
  | nord, cuites seules | 5,6 / 43 m | 26 | 35 m |
  | nord, (0,−1) a lu (0,0) | 5,4 / 58 m | 36 | 21 m |
  | nord, trois tours alternés | 6,7 / 47 m | 84 | 47 m |

  La lecture des voisines n'accorde pas les coutures, elle les dégrade,
  et la recuisson alternée ne se stabilise pas en trois tours (encore
  35 000 à 200 000 octets de sol changés au dernier). Cuites seules, les
  coutures ne sont pas accordées non plus : c'est un défaut antérieur,
  cause non cherchée.
- **Lecture des voisines retirée (29/11, accord du dev)** :
  `loadNeighbourBorderSlices` et le paramètre `neighbourRegions` de
  `extractMapHydrology` / `MapGroundSampler` n'existent plus. Une carte
  est fonction de la graine et des réglages seuls. Vérifié : cinq cartes
  cuites à la suite puis recuites avec toutes leurs voisines en cache
  donnent les mêmes octets, et (0,0) reste identique au cache livré le
  25/11. Pas de bump de version : (0,0) ne change pas ; (1,0) relivrée
  dans Release et Debug, (−1,0), (0,−1) et (−1,−1) dans Release. Un
  autre poste qui aurait cuit ces cartes à côté d'une voisine garde un
  cache périmé que la clé ne voit pas : le purger. Coutures de
  référence pour la suite : est 3,1 m RMS / 16 orphelins, nord 5,6 / 26,
  ouest 2,0 / 2. Code récupérable : `git show bfad386:game/MapBaker.cpp`.
- **La couture étape par étape (29/11, `cooker bake-map <copie> 0 0
  --pair X Z --stages`, sonde `game::MapBakeProbe`)** : écart de sol
  entre les deux cartes sur la ligne même (± 2 m), RMS / max, et part de
  la ligne au-dessus de 1 m.

  | Étape | Est (1,0) | Nord (0,−1) | Ouest (−1,0) |
  |---|---|---|---|
  | sol du continent | 0 | 0 | 0 |
  | stage-1 (érosion de la carte) | 0 | 0 | 0 |
  | sol fin des tranches | 0,00 / 0,01 m | 0,01 / 0,23 m | 0,00 / 0,01 m |
  | après la percée de l'hydrologie | 1,85 / 23,7 m, 8,7 % | 4,48 / 33,2 m, 7,0 % | 1,54 / 16,4 m, 5,7 % |
  | sol publié | 2,23 / 27,9 m, 9,9 % | 4,99 / 33,2 m, 12,3 % | 1,72 / 25,7 m, 6,8 % |

  Le sol est identique des deux côtés jusqu'à l'hydrologie : la
  divergence naît entièrement dans l'hydrologie de carte (percée des
  exutoires `pierceDelta`, puis un peu dans les creusements d'eau de la
  phase C). Chaque carte la calcule sur sa propre fenêtre (carte +
  `waterMargin`), donc deux voisines ne décident pas la même eau sur la
  bande commune.
- **Ce qui diverge sur la ligne (29/11, même commande, lignes « seam
  stretch »)** : les tronçons de ligne où le sol publié s'écarte de plus
  de 1 m, nommés par le cours d'eau que chaque carte publie à moins de
  80 m.

  | Couture | Cours des deux côtés | Cours d'un seul côté | Aucun cours |
  |---|---|---|---|
  | est | 14 tronçons, 880 m, pire 27,9 m | 0 | 2 tronçons, 84 m, pire 5,1 m |
  | nord | 10 tronçons, 756 m, pire 33,2 m | 2 tronçons, 328 m, pire 12,1 m | 1 tronçon, 12 m |
  | ouest | 8 tronçons, 536 m, pire 25,7 m | 0 | 3 tronçons, 88 m, pire 3,4 m |

  Presque tout l'écart est un MÊME cours d'eau (même aire maîtresse des
  deux côtés) que les deux cartes ne posent pas au même niveau ni à la
  même largeur au passage de la ligne : surface 721,9 contre 752,7 m et
  demi-largeur 4,0 contre 24,5 m pour le fleuve de 12,7 km² de la ligne
  nord ; 737,5 contre 759,6 m pour celui de 29 km². Cause lue dans le
  code : `pierceLakeOutlets` inonde et perce la fenêtre entière de la
  carte (carte + `waterMargin`, sol grossier du stage-1 hors de la
  carte, bord de fenêtre ouvert) ; la rampe d'une percée descend vers
  l'aval, donc ce qu'une carte creuse au passage dépend de cuvettes que
  sa voisine ne voit pas ou voit tronquées.
- **Jusqu'où les deux cartes partagent leur sol d'avant l'eau (29/11,
  `--stages --band 3072`, lignes est et nord)** : le sol du continent et
  le stage-1 (érosion de la carte, maille de 16 m) sont identiques des
  deux côtés sur toute la bande mesurée, 3 km de part et d'autre de la
  ligne (écart 0,00 m, 0 % des points au-dessus de 0,1 m). Le sol fin des
  tranches n'est commun que près de la ligne : identique jusqu'à 128 m
  (max 0,02 à 0,44 m), 2 à 4 % des points au-dessus de 0,1 m entre 128 et
  256 m (bord du halo d'érosion fine), absent au-delà (une carte n'a pas
  le sol fin de sa voisine). Une hydrologie de ligne calculée à
  l'identique par les deux cartes peut donc voir 3 km de chaque côté,
  mais sur le sol à 16 m.
- **Le calcul de ligne, en rapport seul (29/11, `cooker bake-map <copie>
  0 0 --pair X Z --gates`)** : l'hydrologie de la LIGNE calculée sur le
  stage-1 (identique des deux côtés), par fenêtres carrées de 6 144 m
  centrées sur la ligne tous les 2 048 m, au texel de routage, avec la
  même suite que la fenêtre de carte hors de son rectangle (carve de
  drainage, percée, extraction, classement par le réseau maître). Une
  « porte » = un cours de cette hydrologie qui traverse la ligne.

  | | Est | Nord | Ouest |
  |---|---|---|---|
  | portes (dont rivière ou fleuve) | 14 (6) | 8 (6) | 6 (4) |
  | portes identiques calculées depuis l'une ou l'autre carte | oui | oui | oui |
  | portes avec un cours publié à moins de 120 m sur les deux cartes | 14 | 7 | 6 |
  | passages publiés sans porte à moins de 120 m | 0 | 0 | 0 |
  | écart de niveau d'eau entre les deux cartes, moyen / pire | 4,8 / 18,4 m | 7,7 / 30,0 m | 2,5 / 6,1 m |
  | écart de la porte au milieu des deux cartes, moyen / pire | 9,1 / 29,6 m | 7,7 / 16,9 m | 4,1 / 8,0 m |

  Les portes tombent sur les vrais passages : aucun passage publié sans
  porte, et une seule porte sans cours des deux côtés (nord, 3 930 m :
  un fleuve de 43 km² pour la ligne, un ruisseau pour une carte, rien
  pour l'autre, surface 22 m au-dessus du sol = une cuvette inondée sur
  la ligne ; à regarder). La percée de ligne ne coupe presque rien (0 à
  2 m) : le stage-1 est déjà percé au continent. Le NIVEAU brut de la
  porte est en revanche presque toujours AU-DESSUS de ce que les cartes
  publient (1 à 8 m en général, 20 à 30 m là où une carte perce une
  gorge à travers la ligne) : les cartes assoient ensuite le cours dans
  son lit (passes de relèvement) et percent leurs propres cuvettes de
  sol fin, ce que le calcul de ligne ne fait pas. Les largeurs brutes
  sont plus grandes que les publiées (les cartes les resserrent sur la
  vallée).
- **L'assise des portes (29/11, lignes « seat » du rapport `--gates`)** :
  pour chaque porte, le point le plus bas du sol SUR la ligne à moins de
  48 m du passage, lu sur le stage-1 de ligne et sur le sol fin d'avant
  l'eau de chaque carte (sonde « slice ground », tous les 2 m).

  | | Est | Nord | Ouest |
  |---|---|---|---|
  | assise fine, carte contre carte (niveau et place) | 0,00 m | 0,00 m | 0,00 m |
  | assise stage-1 contre assise fine, moyen / pire | 3,9 / 13,8 m | 0,9 / 2,4 m | 1,5 / 4,3 m |
  | assise fine contre niveau publié, cours accordés | 2,1 / 11,7 m | 5,1 / 16,5 m | 3,6 / 6,7 m |
  | assise fine contre niveau publié, cours désaccordés (> 3 m) | 9,4 / 18,0 m | 13,1 / 30,5 m | 4,2 / 8,3 m |

  Le sol fin sur la ligne est exactement le même pour les deux cartes :
  une assise lue dessus sort identique des deux côtés, au centimètre,
  pour les 28 portes. Le stage-1 seul ne suffit pas pour le niveau (il
  s'écarte du sol fin de 1 à 14 m). Le niveau publié est en général
  PLUS BAS que l'assise naturelle (2 à 5 m) : les cartes creusent
  ensuite un lit sous le sol fin. La largeur « mouillée » lue sur la
  ligne (1 à 13 m) n'est pas une bonne règle de largeur ; la largeur de
  porte doit venir de la loi de largeur et de l'aire maîtresse.
- **Chemins, villages et lacs à la ligne (29/11, lignes « lakes on the
  line » et « line keep-out » du rapport `--gates`)**.
  Villages et chemins restent dans leur carte par construction
  (`placeVillages` : retrait de l'emprise + 32 m ; `routeVillagePaths` :
  routes à 32 m au moins du rectangle, liens entre villages d'une même
  carte seulement). Mesuré sur les quatre cartes : l'emprise de village
  la plus proche d'une ligne est à 227 m, le point de chemin le plus
  proche à 244 m, aucun point de chemin à moins de 64 m. Rien ne
  traverse aujourd'hui ; les transitions de bordure (crêtes, bras de
  mer) appartiennent déjà à la LIGNE et non à une carte
  (`TerrainGen.hpp`, « a transition belongs to the BORDER LINE »).
  Lacs : sur 24 km de ligne, les cartes publient un lac sur la ligne
  une seule fois (nord, 7 232..7 248 m, 758,9 m, une carte seulement :
  l'autre y a percé une gorge de 20 m) ; aucun lac publié des deux
  côtés. Le calcul de ligne en voit un (nord, 3 848..3 960 m, niveau
  573,1 m, fond 543 m, traversé par un fleuve de 43 km²) que ni l'une
  ni l'autre carte ne publie : chaque carte ne voit que 1 km de cette
  cuvette au-delà de sa ligne, le bord de sa fenêtre la vide.
- **Le calcul de ligne à la profondeur d'une carte (29/11, lignes
  « one map deep » du rapport `--gates`)** : le même calcul lu
  directement sur le sol du continent (`loadContinentGround`), une seule
  fenêtre de 16 384 m centrée sur le milieu de la ligne (une carte de
  chaque côté, une demi-carte au-delà de chaque bout). Le sol du
  continent est identique au stage-1 des cartes nœud pour nœud (0 nœud
  d'écart sur ± 3 km, les trois lignes).

  | | Est | Nord | Ouest |
  |---|---|---|---|
  | portes à une carte / à 3 km | 14 / 14 | 8 / 8 | 6 / 6 |
  | appariées à moins de 60 m | 14 | 8 | 6 |
  | écart de place, moyen | 0,3 m | 0,9 m | 0,0 m |
  | écart de niveau brut, moyen / pire | 0,05 / 0,73 m | 0,53 / 2,40 m | 0,00 / 0,00 m |
  | lacs sur la ligne | 0 / 0 | le même (3 848..3 960 m, 573,1 m) | 0 / 0 |
  | temps du calcul (texel de 8 m) | 23,8 s | 23,4 s | 6,6 s |

  Voir une carte entière de chaque côté ne change ni les portes ni le
  lac : les 3 km suffisaient ici, et la cuvette de la ligne nord est
  bien un lac à l'échelle du continent. Le prix est le temps : 7 à 24 s
  par ligne au texel de 8 m, contre quelques secondes à 3 km.
- **La règle des lignes (29/11, décision dev)** : ce qui traverse une
  ligne de carte se décide au-dessus des cartes, une fois, sur des
  données que les deux voisines partagent ; une carte raffine son
  intérieur, elle ne déplace jamais une traversée. La ligne est le bord
  du calcul d'eau de chaque carte, avec trois sortes de tronçons : une
  PORTE (un cours passe, à un niveau et une largeur imposés), un LAC (un
  niveau d'eau imposé), le reste en sol naturel que la carte ne creuse
  pas. Ce qui ne traverse pas (village, bâtiment, chemin d'aujourd'hui)
  reste à distance de la ligne ; ce qui devra traverser (une route entre
  deux cartes) aura sa porte. Une ligne se lit sur les deux cartes
  qu'elle sépare (décision dev : la taille d'une carte de chaque côté).
- **Brique 1 — la ligne dans le moteur** :
  `terraingen::computeMapLine` (`engine/terrain/generation/MapLine`) lit
  une ligne sur le sol du continent, une fenêtre de deux tailles de
  carte centrée sur son milieu, et rend ses portes et ses tronçons de
  lac (`MapLine`, `LineGate`, `LineLake`). Fonction pure de (réglages,
  continent, taille de carte, identité de la ligne) : aucune carte n'y
  entre, les deux voisines obtiennent la même ligne par construction.
  Test « map line: a course crossing the line is a gate » (suite
  lente). Le rapport `cooker bake-map --pair X Z --gates` l'utilise et
  compare la maille de routage des cartes (8 m) à celle du continent
  (16 m) :

  | | Est | Nord | Ouest |
  |---|---|---|---|
  | temps à 8 m / à 16 m | 29,2 / 4,1 s | 23,1 / 1,0 s | 6,6 / 2,8 s |
  | portes à 8 m / à 16 m | 14 / 12 | 8 / 8 | 6 / 6 |
  | rivières et fleuves perdus, paliers changés | 0, 0 | 0, 0 | 0, 0 |
  | écart de place, moyen / pire | 3,2 / 16,6 m | 2,4 / 9,2 m | 2,7 / 13,6 m |
  | écart de niveau brut, moyen / pire | 0,82 / 5,60 m | 0,22 / 1,11 m | 0,58 / 2,31 m |
  | lacs sur la ligne à 8 m / à 16 m | 0 / 1 (40 m, près d'un fleuve) | 1 / 1 (le même) | 0 / 0 |

  À 16 m, deux ruisseaux de la ligne est n'ont plus de porte et un
  étang de 40 m apparaît à côté du fleuve du bout de ligne ; tout le
  reste est retrouvé. La maille est un argument de `computeMapLine`,
  le choix reste à faire.
- **Brique 2, étape a — le verrou de ligne (29/11, bascule
  `TileBakeParams::lineLocks`, non réfléchie donc hors clé ; cooker
  `--line-locks`)** : l'hydrologie de carte ne creuse plus rien à moins
  de `overlapMargin` (64 m) d'une ligne, des deux côtés ; au-delà la
  borne s'efface à la pente de mur de gorge. Un plancher de coupe par
  cellule de la fenêtre (`MapHydrology::cutFloor`) lu par les trois
  passes qui creusent : la percée (`pierceLakeOutlets`, argument
  `cutFloor`), la coupe des cols minces, la coupe de gorge du
  relèvement. Maille des lignes retenue par le dev : 16 m.

  | Écart sur la ligne (RMS / max, part > 1 m) | Est | Nord | Ouest |
  |---|---|---|---|
  | après la percée, sans verrou | 1,85 / 23,7 m, 8,7 % | 4,48 / 33,2 m, 7,0 % | 1,54 / 16,4 m, 5,7 % |
  | après la percée, avec verrou | 0,00 / 0,01 m, 0 % | 0,01 / 0,23 m, 0 % | 0,00 / 0,01 m, 0 % |
  | sol publié, sans verrou | 2,23 / 27,9 m, 9,9 % | 4,99 / 33,2 m, 12,3 % | 1,72 / 25,7 m, 6,8 % |
  | sol publié, avec verrou | 0,61 / 12,0 m, 2,5 % | 3,92 / 12,2 m, 14,7 % | 1,34 / 12,0 m, 4,1 % |

  La percée ne fait plus diverger la ligne. Ce qui reste vient de la
  phase C (creusement des lits et des lacs, plafonné à 12 m), que les
  deux cartes font sur des cours encore différents. Effet de bord
  attendu et mesuré : des lacs retenus derrière la bande verrouillée.
  (0,0) : 60 → 67 lacs, 238 → 260 ha. (0,−1) : 42 → 46, 107 → 109 ha.
  (1,0) : 44 → 72 lacs, 36 → 164 ha, dont une chaîne de six lacs de 7 à
  37 ha collés à sa ligne sud (à 72 m, le bord de la bande), longs de 1
  à 2 km : des vallées plates qui sortent par cette ligne, barrées par
  un seuil de quelques mètres du sol fin dans la bande, que la percée
  ouvrait. Le verrou seul ne suffit donc pas : une porte doit ouvrir la
  bande au niveau de la ligne (étape b).
- **Brique 2, étape b — l'entaille des portes (29/11, sous `lineLocks`)** :
  `game::bakeMap` calcule les quatre lignes de la carte
  (`computeMapLines`, maille du continent, 6 à 9 s pour les quatre) ;
  `buildGateStamps` pose une entaille par porte (`GateStamp`,
  `MapLineTypes.hpp`) : dans le talweg du sol fin SUR la ligne (point
  bas à ± 48 m du passage, place = centroïde des points à moins de
  0,5 m du minimum), niveau d'eau = le plus bas du niveau de ligne et
  de ce talweg + 0,3 m, fond 0,5 m dessous, droite, en travers de la
  ligne sur ± `overlapMargin`, au gabarit de la loi de largeur. Elle
  est appliquée à la fenêtre d'hydrologie AVANT le verrou (qui la
  protège ensuite) et, en cible absolue, au sol fin de chaque tranche
  en phase C ; le relèvement la lit (`fineAt`). Deux bornes trouvées
  par la mesure : (1) la perte d'une cellule est bornée
  (`boundedCut`, seuil de 8 m au-dessus du talweg) — sans borne, le V
  de l'entaille taillait les parois que le cours longe, jusqu'à 254 m ;
  (2) pas de porte à moins de 192 m d'un bout de segment — une entaille
  de coin débordait dans la bande de la ligne perpendiculaire, que les
  cartes du segment voisin ne connaissent pas (94 m d'écart sur la
  ligne ouest).

  | Sol publié sur la ligne (RMS / max, part > 1 m) | Est | Nord | Ouest |
  |---|---|---|---|
  | sans rien | 2,23 / 27,9 m, 9,9 % | 4,99 / 33,2 m, 12,3 % | 1,72 / 25,7 m, 6,8 % |
  | verrou seul | 0,61 / 12,0 m, 2,5 % | 3,92 / 12,2 m, 14,7 % | 1,34 / 12,0 m, 4,1 % |
  | verrou + entailles | 0,57 / 11,6 m, 2,5 % | 3,81 / 12,1 m, 14,6 % | 0,73 / 12,0 m, 2,7 % |

  Les lacs retenus ne partent presque pas : (1,0) 72 lacs, 144 ha
  (verrou seul 164, sans rien 36). Vérifié sur sa ligne sud : la ligne
  elle-même y voit des lacs au continent (z = 8 192, de x = 12 368 à
  13 424, niveaux 389,8 et 396,4 m), là où la carte garde maintenant
  des lacs de 16 à 35 ha (niveaux 375,6 à 397,3 m). Ce sont donc pour
  l'essentiel de vraies cuvettes du continent, que la carte vidait par
  le bord de sa fenêtre ; mais leurs niveaux ne sont pas ceux de la
  ligne et elles s'arrêtent à 72 m de la ligne au lieu de la toucher.
  Reste à faire : (c) le cours publié passe par la porte (même lit des
  deux côtés — l'écart restant, plafonné à 12 m, est le creusement des
  lits et des lacs en phase C) ; (d) les lacs de ligne (niveau imposé
  sur leur tronçon).
- **Brique 2, étape c — le cours passe par sa porte (29/11, sous
  `lineLocks`)** : (1) le verrou de la phase C — `bakeSliceWater` garde
  une copie du sol fin après les entailles et la remet dans la bande
  après `finalizeWater` (terrasses, chemins, lits, fonds de lac), fondu
  de `overlapMargin` à 1,5 × `overlapMargin` ; (2) à la fin de
  `extractMapHydrology`, les points de cours à moins de 2 ×
  `overlapMargin` d'une porte sont tirés sur elle (axe, niveau, demi-
  largeur = gabarit / 1,6), en plein jusqu'à `overlapMargin`, puis le
  profil est remis monotone autour de la porte.

  | Sur la ligne | Est | Nord | Ouest |
  |---|---|---|---|
  | sol publié, RMS / max, sans rien | 2,23 / 27,9 m | 4,99 / 33,2 m | 1,72 / 25,7 m |
  | sol publié, RMS / max, règle des lignes | 0,00 / 0,01 m | 0,01 / 0,13 m | 0,00 / 0,01 m |
  | tronçons de ligne à plus de 1 m d'écart | 17 → 0 | 13 → 0 | 11 → 0 |
  | niveau d'eau aux portes, carte contre carte, moyen / pire, sans rien | 4,7 / 18,6 m | 7,7 / 30,0 m | 2,4 / 6,1 m |
  | idem, règle des lignes | 0,86 / 6,22 m | 0,04 / 0,25 m | 0,18 / 1,05 m |
  | points de cours orphelins dans la bande | 16 → 17 | 26 → 22 | 2 → 1 |

  Le sol est accordé au centimètre. Restent : les portes de coin
  (exclues des entailles : 766,1 contre 770,6 m à 3 m du coin de la
  ligne est) ; les cours orphelins (dont le fleuve de 43 km² de la
  ligne nord, publié par une carte et absent de l'autre, à l'endroit
  du lac de ligne) ; les lacs de ligne (étape d, non faite : aujourd'hui
  un lac s'arrête à la bande, un isthme de 128 m le coupe à la ligne) ;
  le coût (6 à 9 s par carte pour ses quatre lignes, sans cache) ; un
  test de couture dans la suite.
- **Brique 2, étape d — le lac de ligne, essai mesuré et NON LIVRÉ
  (29/11)** : essai « la carte tient le lac de la ligne » (niveau et
  contour du calcul de ligne ; cuvette pleine pendant la percée, lac
  propre de la carte remplacé, re-assise sautée). Mesure sur les lignes
  de (0,0) et (1,0), trois lacs de ligne :

  | Lac de ligne (sol du continent, 16 m) | Ce que lisent les cartes sur leur sol fin | Rive sous le niveau |
  |---|---|---|
  | 933,3 m, 20 ha | 935,0 m, 22 ha | 256 cellules, la plus basse 907,9 m |
  | 572,9 m, 46 à 92 ha | 556,6 m (80 ha) pour (0,−1), 545 m pour (0,0) | 436 à 740 cellules, 547,6 m |
  | 389,8 m, 22 ha | 377 à 386 m | 351 cellules, 379,3 m |

  Le niveau lu sur le continent n'est PAS celui que tient le sol fin :
  deux lacs sur trois sont lus 13 à 28 m trop haut (la passe de sol A
  s'écarte du continent de 2,9 m RMS, 60 m au pire, sur (1,0)), et le
  contour de 16 m ne suit pas la cuvette fine. Imposer ce niveau
  noierait des vallées. Le mécanisme (tenir un niveau et un contour
  venus de la ligne) fonctionne ; c'est la SOURCE qui est fausse. La
  ligne doit donc lire le sol fin des deux cartes, pas le continent
  (décision à prendre). Les petits lacs de ligne (tronçons de 8 à 40 m)
  sont des mares posées (`dug`), hors du cas.
- **Brique 3 (la ligne lit le sol fin), mesure (29/11)** : décision dev,
  la ligne lit le sol fin des deux cartes. `computeMapLineOn` lit une
  ligne sur n'importe quel sol (même lecture que `computeMapLine`,
  `readLine` commun) ; `MapLine::basins` = les lacs naturels entiers
  qui ont de l'eau dans la bande ; `cooker bake-map --gates` lit la
  ligne sur le sol fin des deux cartes cuites (continent au-delà de
  leurs rects, une tranche de profondeur au-delà des bouts) et la
  compare à la ligne du continent et aux lacs publiés.

  | Couture de (0,0) | Portes, ligne fine / continent | Niveau des portes, écart moyen / pire | Lac de ligne |
  |---|---|---|---|
  | nord (0,−1) | 8 / 8 | 8,15 / 36,7 m | 574,2 m, 98,7 ha (continent : 573,1 m, 96 ha) ; aucune des deux cartes ne le publie |
  | est (1,0) | 14 / 14 | 7,26 / 21,6 m | aucun |
  | ouest (−1,0) | 6 / 6 | 4,35 / 9,6 m | aucun |

  Corrige l'entrée précédente : le lac de la ligne nord EXISTE sur le
  sol fin (le sol naturel le tient à 574 m, 99 ha). Ce sont les cartes
  qui le perdent : (0,0) le voit coupé par le bord de sa fenêtre,
  (0,−1) voit sa rive sud sur le sol grossier du voisin. Les « rives
  sous le niveau » de l'essai venaient du contour de 16 m posé sur le
  sol fin, pas d'un déversoir plus bas. Les mêmes portes aux mêmes
  places (2 à 11 m), mais des niveaux lus 4 à 8 m à côté sur le
  continent : la ligne fine est la bonne source pour les deux. Coût
  brut : 12 à 24 s par ligne à 8 m sur 16 km de fenêtre, à réduire.
  Reste à établir : le sol fin d'une tranche voisine calculé depuis la
  carte en cours est-il celui que la voisine calcule elle-même.

- **Brique 4 (l'anneau), vérification (29/11)** : `cooker bake-map
  --pair x z --ring` cuit le sol (phase A seule) des tranches de la
  voisine qui touchent la carte, trois fois : par leur propre carte
  (référence), sur UNE fenêtre de stage-1 large centrée sur la carte
  en cours (carte + une tranche + l'apron, 1409² à 16 m) avec le champ
  de drainage de leur propre carte, puis avec un drainage calculé sur
  la fenêtre large. `game::mapStage1Params` sort de `bakeGlobalStage1`
  (même code, partagé avec l'instrument).

  | Voisine de (0,0) | Stage-1 large + drainage de la propriétaire | Stage-1 large + drainage large |
  |---|---|---|
  | nord (0,−1) | 0 texel différent sur 2 tranches | 0,9 à 1,7 % des texels, pire 1,02 m |
  | est (1,0) | 0 | 0,3 à 0,4 %, pire 24,8 m |
  | ouest (−1,0) | 0 | 0,4 à 0,5 %, pire 0,03 m |
  | sud (0,1) | 0 | non relevé |

  Le sol d'une tranche voisine se calcule donc hors de sa carte AU BIT
  PRÈS, à une condition : le champ de drainage reste celui de la
  fenêtre de la carte propriétaire (0,1 s par voisine). Champs du
  stage-1 comparés sur le recouvrement des deux fenêtres : sol érodé,
  biome, couloirs doux, soulèvement identiques partout ; la distance à
  la mer dépend de la fenêtre (elle ne voit que la mer de sa fenêtre)
  mais le sol ne la lit qu'à moins de `beachBand` (90 m) du rivage, où
  les deux fenêtres voient la même mer ; le champ calme diffère sur 5 à
  7 mille cellules près des bords de fenêtre, dont UNE sous les
  tranches lues (nord), sans effet sur le sol ici — seul point non
  garanti par construction, à garder sous un test. Coûts : stage-1
  large 9,9 s (contre 3,9 s par carte, soit 31 s pour huit voisines),
  drainage 0,1 s par voisine, sol 1,9 s de calcul par tranche (12
  tranches d'anneau, en parallèle).
- **Brique 5 (l'anneau dans la cuisson, sous `lineLocks`) (29/11)** :
  nouvelle étape `readMapLines` de `game::bakeMap`, entre la passe de
  sol et l'hydrologie. Elle cuit l'anneau (les 12 tranches des huit
  voisines qui touchent la carte : stage-1 d'une fenêtre large, drainage
  de la carte propriétaire tiré du continent par la nouvelle surcharge
  de `computeMapDrainage`), réduit chaque tranche à la maille de routage
  (`LineSlice`, `lineSliceOf`), puis lit les quatre lignes sur le sol
  fin (`computeFineMapLine` : une tranche de profondeur de chaque côté,
  une au-delà de chaque bout, le continent au-delà, fondu sur 192 m ;
  fenêtre de 12 km à 8 m). Les lignes lues sur le continent ne servent
  plus à la cuisson (`computeMapLines` reste, pour le rapport `--gates`
  et son test). `sameMapLine` compare deux lectures ; `MapBakeStats`
  rend les lignes et les temps ; `bake-map --gates --line-locks`
  compare la ligne partagée telle que chacune des deux cuissons l'a lue.

  | Couture de (0,0) | Ligne lue par les deux cuissons | Sol publié sur la ligne (RMS / max) |
  |---|---|---|
  | nord (0,−1) | identique : 8 portes, 1 lac (574,2 m, 98,7 ha) | 0,01 / 0,14 m |
  | est (1,0) | identique : 14 portes, aucun lac | 0,00 / 0,01 m |
  | ouest (−1,0) | identique : 6 portes, aucun lac | 0,00 / 0,01 m |

  Identique au bit près (places, niveaux, largeurs, aires, contours des
  lacs), et la ligne nord retrouve le lac de la lecture de référence à
  16 km. Coût par carte : anneau 13 à 14 s, quatre lignes 6 à 16 s, soit
  une cuisson de 21 s portée à 47-52 s (rien en cache). Le lac de ligne
  n'est pas encore TENU : (0,0) publie 119 ha à 560,2 m derrière la
  bande, (0,−1) 96 ha à 573,1 m. Reste : tenir le lac de ligne, le test
  de garde (anneau = sol de la propriétaire), le cache des tranches
  d'anneau et des lignes, les portes de coin.
- **Brique 6 (le lac de ligne tenu, sous `lineLocks`) (30/11)** : le
  mécanisme de l'essai non livré, reposé sur les lignes fines.
  `lineBasins` (les lacs des quatre lignes, une fois chacun),
  `holdLineBasin` (le lac tel que la carte le tient sur sa fenêtre :
  niveau de la ligne, contour de la ligne dans la bande et au-delà du
  rect), `MapHydrology::lineLakes`. Dans `extractMapHydrology` : la
  cuvette est tenue pleine pendant la percée (plancher de coupe au
  niveau), le sol revient pour l'extraction, les lacs propres de la
  carte qui la recouvrent cèdent la place ; `reseatWindowLakes` ne
  relit pas un lac de ligne ; `buildGateStamps` ne pose pas d'entaille
  sous un lac de ligne.

  | Lac de la ligne nord de (0,0), 574,2 m, 98,7 ha | (0,0) | (0,−1) |
  |---|---|---|
  | Lecture propre de la carte, remplacée | 545,1 m (3 ha) et trois flaques | 564,4 m (76 ha) |
  | Publié à 574,2 m | oui | oui |
  | Part du contour dans le rect | 9,3 ha | 89,4 ha |
  | Sol publié au-dessus du niveau sous le contour | 0 ha | 0 ha |
  | Tronçon noyé sur la ligne | 3856..3960 | 3856..3960 |

  Sol publié sur la ligne nord inchangé (RMS 0,01 m, max 0,23 m). Le
  lac de 119 ha à 560,2 m de (0,0) reste : ce sont deux lacs en cascade.
  (1,0) tient quatre lacs de ligne sur ses autres lignes (935,0 / 368,0
  / 395,8 / 369,9 m), non contrôlés contre leurs voisines. Non
  contrôlé : le cours de sortie du lac tenu, les points de cours sous
  sa nappe, l'aspect en jeu.

  Correction d'instrument : `readWaterFile` remplace ses sorties, et le
  rapport `--gates` l'appelait en boucle sur les tranches de bord — il
  ne gardait que les lacs de la dernière tranche. Le « aucune des deux
  cartes ne le publie » de la brique 3 venait de là : (0,−1) publiait
  bien ce lac (96 ha à 573,1 m), seule (0,0) ne l'avait pas.
- **Brique 7 (la bascule allumée, pour le verdict en jeu) (30/11)** :
  `TileBakeParams::lineLocks` vaut `true` par défaut, bake v156 ; le
  cooker garde l'A/B par `bake-map --no-line-locks`. Caches livrés :
  Release (0,0), (0,−1), (1,0), (−1,0), (−1,−1) ; Debug (0,0), (0,−1),
  (1,0). Cuisson sans cache 40 à 57 s par carte (anneau 14-15 s, lignes
  6-15 s). Le jeu Release lit le cache (4 tranches publiées en 4 s,
  aucune recuisson). Lacs de ligne publiés : (0,0) et (0,−1) à 574,2 m ;
  (1,0) à 368,0 / 369,9 / 395,8 / 935,0 m. Verdict du dev en jeu
  attendu ; non commité.
- **Brique 8 (l'eau cuite des cartes voisines reste dans la fenêtre
  de la sim) (30/11)** : verdict dev sur la brique 7 = la transition du
  lac entre les cartes est bonne, mais en approchant la nappe lointaine
  de la voisine s'efface et laisse un trou. Cause : l'eau cuite (proche
  et lointaine, même pipeline) cède à la sim sur toute la fenêtre vive
  et les fenêtres figées, or la sim n'est nourrie que par les plans
  d'eau de la carte active. Règle : l'eau cuite ne cède qu'à l'intérieur
  du rect dont la sim possède l'eau (`WaterSystem::setSimOwnerRect`,
  posé par `SandboxWorldController` = la carte active ; lane
  `uWaterSimOwnerRect` ajoutée en fin de FrameUbo, 2304 -> 2320 octets),
  avec une bande de 4 texels en dedans de la ligne. A/B au panneau :
  `SimConfig::bakedKeepsOtherMaps` (« Neighbour maps' baked water in
  the sim window »), non persistée. Sans recuisson. Vaut pour les lacs
  et pour les rubans des voisines. Non contrôlé à l'image par moi ;
  verdict dev attendu, non commité.
- **Brique 9 (un cours ne creuse rien sous un lac) (30/11)** : retour
  dev = quand la nappe cuite cède à la sim, l'eau descend d'un cran le
  long des rives, en créneaux. Instrument : `cooker water-bench` rend,
  par lac de la fenêtre, les cellules couvertes classées contre le
  niveau cuit (au niveau, 5-50 cm, 0,5-2 m, > 2 m dessous, à sec), la
  cuvette que le contour manque (surface, fond, par distance au
  contour) et une carte de jugement `-lakes-*.png`.

  Mesure (fenêtre 512 m, à l'entrée) : l'anneau de rive non épinglé
  (une maille de contour) est à plus de 2 m sous le niveau sur tout le
  pourtour, lac naturel comme lac tenu ; au ras du contour le sol
  publié est en moyenne 11 m sous le niveau, la vraie rive 16 à 30 m
  plus loin. L'anneau, semé au niveau, se déverse dans cette bande que
  ni l'épingle ni la semence n'atteignent (frange limitée à 6 m de
  fond), et elle se remplit au débit de seuil pendant des minutes.

  Cause, par l'expérience (recuisson sans `carveRiverBeds` : bande
  manquée 3,24 -> 0,21 ha) : un cours qui traverse un lac creusait son
  lit sous le lac. Sa ligne d'eau de creusement suit le sol sous le
  cours, donc le FOND du lac, et le plancher mouillé du ruban plus
  l'épaulement arasaient les berges à cette profondeur au-delà du
  contour. Règle (`Finalize.cpp`, `carveRiverBeds`) : sous un lac à
  masque, le lit est celui du lac (`carveLakeBasins`), le cours ne
  creuse rien ; segment à cheval = test au point projeté. Bake v157.

  | Fenêtre | Bande manquée avant -> après | Anneau > 2 m dessous à l'entrée | Sous le niveau après 50 s |
  |---|---|---|---|
  | (0,0) lac naturel 560,2 m, (3900, 800) | 3,24 -> 0,21 ha (fond 17 -> 5 m) | 3 188 -> 0 | 0 |
  | (0,−1) lac tenu 574,2 m, (3900, −400) | 2,20 -> 0,47 ha (fond 23 -> 7 m) | 1 618 -> 0 | 0 |
  | (0,−1) lac tenu, (3700, −1200) | — | 0 | 60 cellules (5 cm à 2 m) |

  Prix : 1 % des cellules couvertes ont maintenant le sol au-dessus du
  niveau (173-178 par fenêtre, la berge naturelle que le lit arasait).

  Deux retouches de la sim dans `pinLakes`, mesurées ensemble : le
  cœur épinglé est mis au niveau dès l'appel (et non à la fin du
  premier pas), et les cellules de bord de fenêtre réellement
  submergées d'un lac sont tenues au niveau (le bord ouvert vidait
  l'anneau). Sans elles, sur la cuisson corrigée, il reste environ 130
  cellules basses en régime établi sur la fenêtre de (0,−1) ; avec, 0.

  Caches v157 livrés : Release (0,0), (0,−1), (1,0), (−1,0), (−1,−1) ;
  Debug (0,0), (0,−1), (1,0). Suite rapide 766/766. Non contrôlé :
  l'aspect en jeu, l'effet sur le relief des autres lacs traversés par
  un cours (pas de `landscape-report`). Non commité, verdict dev
  attendu.
- **Brique 10 (le cache des lignes), essayée et RETIRÉE (30/11)** :
  mesure sur (0,0) sans cache : sol large de l'anneau 9,3 s, drainages
  des propriétaires 0,7 s, douze tranches 3,6 s, quatre lignes 12,6 s.
  Un cache d'un fichier par ligne ne rapporte que si les quatre lignes
  d'une carte sont connues (49 s -> 23 s, sortie identique à l'octet) ;
  une carte de front, cas du joueur qui explore, paie toujours l'anneau
  (37 s contre 38 s). Retiré sur décision dev : le but est un système
  de cartes qui marche, pas le temps de recuisson. Code récupérable :
  `patch_linecache.py` de la session, non commité.
- **Brique 11 (l'eau des deux côtés de la ligne) (30/11)** : demande
  dev = finir la continuité entre cartes. Instrument d'abord :
  `game::measureMapSeam` (dans `MapBaker`, lu par `cooker bake-map
  --pair` et par le test) compare ce que deux cartes voisines publient
  — le sol de la bande, et chaque CROISEMENT de la ligne par un cours
  publié (place, niveau, demi-largeur). Un croisement sans pareil est
  une coupure quand l'autre carte ne dessine aucun ruban à moins de
  24 m. L'ancien compte « points orphelins dans la bande » comparait
  des points à 60 m de la ligne, que chaque carte dessine seule : bruit.
  `--pair --dump <le long>` liste lacs et points de cours autour d'un
  endroit de la ligne.

  État mesuré avant (v157), trois coutures de (0,0) : 18 croisements
  communs, 6 d'un seul côté, niveau jusqu'à 10,1 m d'écart (les deux
  portes de coin de la ligne est), place jusqu'à 13 m.

  Causes et règles (toutes sous `lineLocks`, bake v158) :
  1. **La fenêtre d'eau lisait un sol grossier au-delà du rect** (le
     stage-1, fondu sur 192 m), alors que la cuisson calcule déjà le sol
     fin des voisines (l'anneau). D'où des lacs fantômes de l'autre côté
     de la ligne et des rubans arrêtés avant elle. Règle :
     `MapGroundSampler` lit l'anneau au-delà du rect
     (`extractMapHydrology(..., ring)`, `MapBakeRun::ring`) ; les deux
     cartes d'une ligne posent leur eau sur le même sol des deux côtés.
  2. **Portes de coin** (à moins de 192 m d'un bout de segment) : elles
     n'avaient ni entaille ni rappel, chaque carte y publiait son propre
     niveau. Règle : la porte ne creuse toujours rien (`maxCut` 0) mais
     place le cours, au niveau du talweg naturel + 0,3 m.
  3. **Rappel sur la porte** : chaque point de cours répond à sa porte
     la PLUS PROCHE seulement, parmi celles de SON segment de ligne (la
     ligne de grille la plus proche, la cellule de carte le long d'elle),
     et un point tenu en plein n'est plus retouché par la remise en
     monotonie. Avant : toutes les portes à 128 m tiraient tour à tour,
     dans l'ordre des cours.
  4. **Mare dans l'entaille** : le verrou interdit la percée dans la
     bande, donc l'entaille d'une porte pouvait garder une mare sur une
     carte et pas sur l'autre, qui coupait le ruban. Règle : un lac
     propre contenu tout entier dans l'entaille d'une porte (+ 16 m)
     cède au cours (2 à 6 par carte). Essai écarté : vider de tout lac
     propre la bande entière — il coupait aussi de vrais lacs à cheval
     (jusqu'à 30 ha sur le second monde).
  Au passage : `dropLake` remet d'aplomb `River::sourceLake` quand un
  lac quitte la liste (le remplacement par un lac de ligne décalait les
  indices).

  | Couture (monde du jeu, v158) | Croisements communs | Place / niveau / demi-largeur, au pire | Coupés | Sol de la bande, RMS / pire |
  |---|---|---|---|---|
  | (0,0) / (0,−1) | 7 | 1,6 m / 0,15 m / 1,3 m | 0 | 0,01 / 0,27 m |
  | (0,0) / (1,0) | 10 | 0 / 0 / 0 | 1 | 0,00 / 0,05 m |
  | (0,0) / (−1,0) | 6 | 0 / 0 / 0 | 0 | 0,00 / 1,08 m |
  | (1,−1) / (0,−1) | 9 | 1,4 m / 0,44 m / 0,1 m | 0 | 0,00 / 0,02 m |
  | (1,−1) / (1,0) | 5 | 0 / 0 / 0 | 0 | 0,03 / 4,66 m |
  | (−1,−1) / (0,−1) | 2 | 0 / 0 / 0 | 0 | 0,00 / 0,01 m |
  | (−1,−1) / (−1,0) | 6 | 0 / 0 / 0 | 0 | 0,00 / 0,01 m |

  Résidus, tous nommés : (a) les trois lignes non nulles sont dans la
  zone d'un COIN — quatre cartes s'y touchent et chacune ne connaît que
  deux des quatre segments ; le « coupé » de la ligne est (à 49 m du
  coin) est une rivière que (0,0) fait passer par la porte et que (1,0)
  raccorde 27 m plus loin, dessinée en continu par (0,0). Réglage exact
  = lire aussi les portes des segments voisins près des coins (un
  anneau plus large), non fait. (b) Le pire écart de sol (4,66 m en un
  point, à 62 m de la ligne) naît dans la passe de sol, avant toute eau
  (`--stages` : « slice ground ») ; sur la ligne même le pire est
  0,34 m. (c) Lac tenu de (1,0)/(1,−1) : même niveau 935,0 m des deux
  côtés, mais (1,−1) n'en couvre que 6,1 ha sur 10,3 (le sol de la
  carte dépasse le niveau sous le contour lu par la ligne) ; cohérent à
  la couture, lac plus petit que la lecture. (d) Le cours de sortie
  d'un lac tenu : non contrôlé.

  Second monde (réglages par défaut du code, graine 1337, continent
  allumé) = le test de garde `map seam: two neighbour maps publish the
  same line` (suite « slow ») : 10 croisements communs à 0,006 m /
  0,0001 m / 0 m, 0 coupé, sol RMS 0,005 m, pire 0,70 m. Il cuit deux
  cartes voisines et échoue si un croisement manque d'un côté ou
  s'écarte. Coût : 1 min 47 s en Release, plus 4 min 40 s la première
  fois pour le sol du continent, gardé ensuite dans le dossier
  temporaire du test.

  Caches v158 livrés : Release (0,0), (0,−1), (1,0), (−1,0), (−1,−1) ;
  Debug (0,0), (0,−1), (1,0). Le jeu Release démarre sur le cache (4
  tuiles publiées en 5 s). Suite rapide 766/766. Non contrôlé : l'aspect
  en jeu, la suite complète, l'effet du nouveau sol de fenêtre sur les
  lacs et les cours près des bords (pas de `landscape-report`). Non
  commité, verdict dev attendu.
- **Brique 12 (les tranches de la voisine chargées avant la ligne)
  (30/11)** : retour dev à (6480, 57) = l'eau cuite laissée affichée
  au-delà de la carte active (brique 8) ne tient pas : la sim remplit un
  lit fin, le ruban cuit de la voisine est posé sur son sol à 64 m, les
  deux ne se raccordent pas. Cause : avant un franchissement le jeu ne
  tenait de la voisine que l'aperçu à 64 m et son eau cuite. Règle
  (sans recuisson) : `TerrainBakeStreamer` lit aussi les tranches d'une
  carte VOISINE à portée de préchargement (1 408 m) dès qu'elle est
  cuite (`neighbourBaked`, jamais de cuisson lancée d'ici : le
  préchargement d'approche s'en charge) ; chaque tranche porte les lacs
  de sa carte qui l'atteignent ; `publishTiles` les ajoute une fois
  chacun ; les tranches gardées à un franchissement sont déclarées au
  nouveau streamer (`markPublished`, sinon il les relisait en double).
  `updateSimOwnerRect` : le rect dont la sim possède l'eau = la carte
  active, agrandie d'une tranche au-delà de chaque ligne dont les
  tranches autour du joueur sont résidentes — la voisine devant, la
  carte précédente derrière. L'eau cuite ne reste affichée que là où
  rien n'est chargé (voisine non cuite). Contrôle au journal du jeu,
  téléporté à (6480, 57) : 1 tranche de (0,−1) publiée (38 -> 46 lacs,
  215 -> 261 cours), « the sim owns x 0..8192, z -4096..8192 », 35 s
  sans erreur. Non contrôlé : l'image, le franchissement lui-même (les
  tranches de la nouvelle carte déjà chargées sont encore lâchées puis
  relues), le coût mémoire (une à trois tranches de plus près d'un
  bord). Suite rapide 766/766. Non commité, verdict dev attendu.
- **Brique 13 (le franchissement garde ce qui est chargé) (30/11)** :
  `applyMap` gardait les tranches de la carte quittée et lâchait celles
  du nouveau rect, relues par le streamer neuf. Depuis la brique 12 les
  tranches de la nouvelle carte sont déjà là avant la ligne : toutes
  les tranches résidentes et leur eau sont gardées, déclarées au
  streamer (`markPublished`, qui lance aussi le registre des lacs de la
  carte active — plus aucune lecture de tranche ne le déclenchait).
  Contrôle au journal du jeu, (6480, 57) puis (6480, −80) puis retour :
  « 5 resident slice(s) kept across the line », aucune tranche relue,
  « the sim owns x 0..8192, z -8192..4096 » puis l'inverse. Outil :
  `MEADOWS_BOOT_CONSOLE` accepte `wait <secondes>` entre deux
  commandes. La durée de cuisson : docs/CPU-PERF.md §Z4 (51 -> 26 s,
  bit-exact).
- **Hameaux, brique H1 (les sites) (30/11)** : reste de Z5 jamais
  repris (les hameaux étaient hors périmètre du plan ci-dessus). Plan
  dev : 12 à 15 hameaux par carte, sentiers creusés ; trois briques —
  H1 les sites (donnée seule), H2 les sentiers et le replat (change le
  sol), H3 les bâtiments et l'export. H1 : un hameau est un `Village`
  à la taille de quelques maisons (`Village::hamlet`, demi-profondeur
  26-34 m, une ou deux terrasses, jamais de butte), tiré par
  `placeVillages` APRÈS les villages par le même relevé (replat sec,
  eau à portée, coupe bornée) ; il suit les villages dans la liste,
  l'indice d'un village n'en dépend pas. Réglages
  `FinalizeParams::hamletSpacing` 1 000 m (moitié de cet écart à un
  village), `hamletMax` 15, `hamletSlopeMax` 8°, `hamletWaterReach`
  250 m, `hamletCutMax` 4 m. Pour l'instant rien ne le lit que la
  donnée : pas taillé (`stampVillages` le saute), pas relié, pas bâti ;
  `settlements.txt` gagne les lignes `hamlet`, l'export le `kind`
  « hamlet », le rapport sa section. Premier réglage (1 600 m, 6°,
  200 m) : 8 et 5 hameaux, trop peu ; sans plafond au réglage retenu :
  11 à 25 selon la carte.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | hameaux | 15 | 14 | 12 | 15 | 11 |
  | hameau voisin, médiane | 1,3 km | 1,6 km | | | |
  | sol sous le hameau (publié, 4 m), médiane / pire | 5,0 / 10,7° | 5,3 / 9,4° | | | |
  | cours le plus proche du bord, médiane | 92 m | 160 m | | | |
  | sur deux niveaux | 3 | 3 | | | |

  Le sol est identique à l'octet (9 fichiers de carte sur 11 ; seuls le
  manifeste et `settlements.txt` changent) mais les réglages réfléchis
  déplacent la clé de carte : caches relivrés (Release 5 cartes, Debug
  3). Suite rapide 766/766, le jeu démarre sans recuire. L'écran de
  carte montre les hameaux avec la marque des villages (à distinguer
  en H3). Non commité.
- **Hameaux, H1 reprise (la répartition) (30/11)** : retour dev « ils
  sont proches du chemin existant, pas moyen de mieux les répartir ? ».
  Cause : le tirage « meilleur site d'abord » note le replat et l'eau,
  c'est-à-dire les fonds de vallée que les chemins suivent déjà. Règle
  nouvelle : `placeHamlets` passe APRÈS `routeVillagePaths` et chaque
  hameau prend le site LE PLUS VIDE restant — le plus loin de tout
  village, de tout hameau, de tout chemin et de la ligne de carte
  (chemin et ligne comptés double) —, la note du site ne départageant
  que deux sites également vides ; arrêt à `hamletMax` ou quand plus
  aucun site n'est à `hamletSpacing` (700 m) de tout le reste. Les
  sites admissibles manquaient dans les vides (grappes au premier
  essai) : critères élargis à `hamletSlopeMax` 12°, `hamletWaterReach`
  400 m, `hamletCutMax` 5 m (1 200 à 3 200 positions candidates par
  carte au lieu de 300 à 700). Remplace le réglage du paragraphe
  précédent.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | hameaux | 15 | 15 | 15 | 15 | 15 |
  | hameau -> chemin, médiane | 1 109 m (661 avant) | 777 m (564) | 911 m | 766 m | 913 m |
  | hameaux à moins de 300 m d'un chemin | 0 (4 avant) | 0 (4) | 0 | 0 | 0 |
  | carte à plus de 1,5 km de tout habitat | 7 % (13 avant) | 6 % (9) | 15 % | 4 % | 23 % |
  | sol sous le hameau, médiane / pire | 8,2 / 14,1° | 7,0 / 17,9° | | | |

  Prix : des sites plus pentus (5 -> 7-8° en médiane, 5 à 7 hameaux sur
  deux niveaux) — le replat de H2 devient nécessaire partout. Sol
  toujours identique à l'octet. Suite rapide 766/766.

- **Hameaux, brique H2 (le replat et les sentiers) (30/11)** : le
  hameau est taillé comme un village (`stampVillages` ne le saute
  plus : une ou deux terrasses et leur rue, coupe bornée à
  `hamletCutMax`) et relié par un SENTIER (`MapPath::tier` 0).
  `placeHamlets` rend maintenant les hameaux ET leurs sentiers
  (`HamletPlan`) : tirage « site le plus vide » inchangé, puis
  raccordement du plus proche du réseau au plus lointain, chaque hameau
  vers le point le moins coûteux de ce qui est déjà relié — cœur de
  village, chemin, sentier d'un autre hameau (A* à buts multiples :
  l'heuristique est la distance au réseau, `routeCells` devenu gabarit
  sur l'heuristique) —, donc un hameau lointain passe par son voisin.
  Le sentier arrive AU NIVEAU du chemin qu'il rejoint (`tracePath`,
  `endLevel`), `to == from` quand il rejoint un chemin en route et non
  un cœur. Banc plus étroit et coupe moindre (`sentierHalfWidth`
  1,5 m, `sentierCutMax` 3 m, creux d'usure à l'échelle), peint plus
  étroit et rompu (`PathRun::presence` 0,55, sans fondu à la jonction).
  Bake v159, caches livrés.
  Leçons mesurées : (1) le plus proche à vol d'oiseau n'est pas le
  plus proche à pied — sans garde, des sentiers de 9 à 11,5 km pour
  1,3 km (descente à la mer et remontée, 900 m de dénivelé) ; règle :
  un site dont le sentier marche plus de `sentierDetourMax` (3) fois la
  ligne droite cède au site le plus vide suivant (`barred`, ses voisins
  à moins d'un demi-écart avec lui), re-tirage jusqu'à ce que tous
  tiennent (1 à 4 tours). (2) Vérifier l'atteinte PENDANT le tirage
  (le plus isolé d'abord, donc sans relais) vidait un quart de carte :
  on tire d'abord, on relie ensuite du proche au lointain, et un refusé
  attend que le réseau se soit rapproché avant d'être barré. (3) Une
  borne d'effort du marcheur (2,5 par mètre) refusait tout un massif :
  sur sol raide un sentier de 2 km coûte 20 à 60 km au marcheur —
  retirée, le bon ordre ne laisse que 1 à 5 refus par carte. (4)
  Interdire le franchissement d'un fleuve vidait la rive d'en face : le
  sentier s'arrête à l'eau comme un chemin (site de pont).

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | hameaux / sentiers | 15 / 15 | 15 / 15 | 15 / 15 | 15 / 15 | 15 / 15 |
  | sites refusés (détour) | 1 | 3 | 0 | 5 | 2 |
  | sentiers, total | 28,8 km | 33,6 km | 21,3 km | 22,0 km | 20,3 km |
  | sentier médian / le plus long | 1,7 / 4,3 km | 1,9 / 4,7 km | 1,3 / 3,0 km | 1,2 / 3,3 km | 1,2 / 3,1 km |
  | sentier / ligne droite, médiane | x1,52 | x1,67 | x1,37 | x1,30 | x1,20 |
  | part au-dessus de 16,5 %, médiane / pire | 8 / 32 % | 20 / 55 % | 6 / 23 % | 5 / 28 % | 5 / 23 % |
  | franchissements ruisseau / rivière / fleuve | 12 / 3 / 2 | 17 / 5 / 0 | 9 / 2 / 0 | 12 / 1 / 0 | 6 / 4 / 0 |
  | sol sous le hameau, médiane / pire | 4,1 / 7,0° | 1,6 / 7,6° | 4,3 / 7,3° | 1,8 / 6,8° | 1,6 / 7,1° |
  | carte à plus de 1,5 km de tout habitat | 6 % | 7 % | 15 % | 10 % | 31 % |
  | cuisson | 25,5 s | 24,1 s | 17,5 s | 25,2 s | 16,6 s |

  Le sol sous un hameau à deux niveaux compte son talus (d'où 4° en
  médiane là où ils dominent). Restes : les deux franchissements de
  fleuve de (0,0) sont des sites de pont (rien de bâti) ; sentiers
  raides sur (1,0) (coupe bornée à 3 m) ; sur l'écran de carte un
  sentier a le trait d'un chemin et un hameau la marque d'un village
  (H3).

- **Hameaux, les lacets des sentiers** (retour dev : « des lacets pour
  éviter qu'un sentier soit trop raide ») — instrument d'abord (trois
  lectures par tracé : pente des pas du marcheur, pente du vrai sol
  sous la ligne, pente du profil en long) : le marcheur prenait déjà
  la pente en lacets (9 % de pas trop raides), mais le sol SOUS la
  ligne était deux à trois fois plus raide que ce qu'il avait lu (il
  lit ses pentes sur le sol lissé à 24 m ; sur un versant, quelques
  mètres d'écart latéral valent la pente fois cet écart), et le profil
  butait sur la borne de coupe de 3 m (33 % de la longueur). Trois
  règles, pour les sentiers seuls (les chemins des villages sont
  identiques) : (1) un marcheur à pied — `Walker { gradeMax,
  overGrade, turnCost }` passé à `routeCells` : pente
  `sentierGradeMax` 20 %, tenue deux fois plus durement qu'un
  charretier (`kFootOverGrade` 0,2) ; (2) la ligne cherche son niveau
  sur le vrai sol (`tracePath`, `settle` = un texel de route, 8 m de
  part et d'autre : chaque point glisse en travers de la pente vers le
  profil tenu à la pente, décalages lissés, trois passes) — c'est elle
  qui fait l'essentiel, sans coupe de plus ; (3) le détour d'un site
  est jugé contre le plus long de la ligne droite et du chemin que sa
  montée demande à la pente (dénivelé / 20 %) : des lacets ne sont pas
  un détour. Essayés et écartés : baisser le prix du virage (zigzags
  serrés, profil pire), relever la borne de coupe à 6 ou 10 m (marche,
  mais ce n'est plus un sentier). Bake v160, caches livrés.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | sites refusés (détour) | 0 | 1 | 0 | 5 | 0 |
  | sentiers, total | 24,9 km | 33,4 km | 20,0 km | 20,1 km | 27,1 km |
  | sentier médian / le plus long | 1,4 / 3,5 km | 2,0 / 4,3 km | 1,2 / 2,2 km | 1,2 / 2,6 km | 1,4 / 8,5 km |
  | sentier / ligne droite, médiane | x1,35 | x1,95 | x1,32 | x1,24 | x1,26 |
  | part au-dessus de 22 %, médiane / pire | 4 / 14 % | 5 / 36 % | 2 / 8 % | 2 / 9 % | 3 / 9 % |
  | carte à plus de 1,5 km de tout habitat | 7 % | 6 % | 15 % | 10 % | 23 % |
  | cuisson | 26,8 s | 25,2 s | 18,8 s | 27,9 s | 17,5 s |

  Sur (1,0) à réglages de tracé égaux (pente 20 %), la part trop raide
  passe de 13 à 5 % en médiane par la seule ligne calée. Restes : le
  pire sentier de (1,0) (36 %) grimpe un massif à plus de 30° où aucun
  des seize caps du marcheur ne tient la pente en travers ; le sentier
  de 8,5 km de (−1,−1) relie un hameau du bord de mer au plateau
  (914 m de montée pour 1,4 km à vol d'oiseau), admis par la règle (3).

- **Les gués des fleuves** (retour dev : « des gués à certains endroits
  pour la traversée des fleuves, que les sentiers rejoindraient » ;
  les chemins aussi) — un fleuve n'avait aucun gué : toute traversée
  était un « site de pont » où rien n'est bâti. Règle : `routeField`
  choisit les SITES avant tout tracé — au plus un par kilomètre de
  cours (`kFleuveFordSpacing`), la section aux berges les plus basses
  parmi celles qui coulent calme (pente sous 2 % lue sur 64 m), hors
  lac, et dont le fond naturel est déjà à moins de 0,4 m sous l'eau
  (un gué borne le creusement, il ne remblaie jamais) ; le marcheur y
  entre à bas prix (`kFleuveFordEnter`, traînée d'une rivière), les
  chemins et les sentiers y convergent d'eux-mêmes ; seuls les gués
  EMPRUNTÉS sont taillés (`TileBake` : le franchissement, de tier 1,
  est posé sur le point du cours ; `River::fords`). Le gué d'un fleuve
  est long à la mesure de sa largeur (`fordCoreRadius` : cœur =
  `fleuveFordSpan` 0,75 × demi-largeur, jamais moins de 18 m). Bake
  v161, caches livrés.
  Leçons mesurées : (1) exiger des berges basses ne laissait aucun
  site : un fleuve coule presque partout dans une vallée (berge à 16 m
  du bord : 14 à 31 m au-dessus de l'eau en médiane sur (0,0)) — c'est
  le marcheur qui juge la descente, pas le choix du site. (2) 38 % des
  sections de fleuve de (0,0) sont sous un lac : pas de gué là, les
  traversées de lac restent des sites de pont. (3) Le marcheur entrait
  GRATIS dans un fleuve depuis la bande d'un ruisseau (le prix d'entrée
  ne se payait que depuis le sec) — corrigé ; et à 3 000 m le prix du
  fleuve hors gué ne valait pas 1,5 km de détour : porté à 10 000
  (`kEnter`), sites tous les 1 000 m. (4) Le haut-fond était bien plus
  court que son cœur : la distance au gué se mesurait depuis la
  projection de chaque segment, et les bouts ronds des segments voisins
  recreusaient la bande sur une demi-largeur (rien sur une rivière,
  l'essentiel sur un fleuve de 70 m) — le gué est maintenant une BANDE
  en travers du cours (distance le long du cap du cours au gué,
  `carveRiverBeds`). (5) Banc d'eau au gué de (5260, 7483) : niveau
  épinglé identique en amont et en aval (540,45 m), aucun effet de
  barrage ; 0,3 à 0,4 m d'eau sur l'axe, 7,5 m de part et d'autre.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | sites de gué proposés | 37 | 25 | 13 | 25 | 7 |
  | gués de fleuve taillés (chemin / sentier) | 1 / 2 | 1 / 0 | 0 | 0 | 0 |
  | eau au plus profond de la section | 0,6 à 1,0 m | 1,1 m | — | — | — |
  | sites de pont restants, chemins (avant) | 3 (4) | 1 (2) | 0 (0) | 2 (2) | 0 (1) |
  | sites de pont restants, sentiers (avant) | 0 (2) | 0 (0) | 0 (0) | 0 (0) | 0 (0) |
  | chemins, total (avant) | 43,8 (43,7) km | 66,9 (67,3) km | 35,8 (35,8) km | 48,1 (48,0) km | 27,8 (28,3) km |

  Le nageur ne nage qu'à partir de la tête sous l'eau
  (`swimSubmergeDepth`) : un gué à 1 m se passe à pied. Restes : les
  sites de pont qui demeurent sont des traversées de lac ou des
  fleuves sans gué à portée ((0,0) : (2376, 3648), (3008, 3432) qui
  frôle un gué sans le suivre, (3720, 2976) sur un lac) ; l'instrument
  « fords walked » lit les gués de rivière à l'entrée du chemin et non
  sur le gué (son « pire » de 4 à 7 m n'est pas fiable).

- **Les murs en travers des chemins** (retour dev : « il y a des
  chemins inempruntables, comme (5190, 7445) : une soudaine montée, le
  joueur ne peut monter de telles pentes » ; le personnage cale à 50°,
  119 %) — instrument d'abord (`landscape-report` : ligne « the walls
  across the paths », plus de 100 % lu tous les 4 m sur le sol publié,
  par cause ; `--at x z` donne le profil de tout chemin à 150 m : sol,
  niveau, pente, talus). Le défaut n'était pas propre au gué : 9 à 47
  murs par carte sur les chemins, déjà là avant. Trois causes, trois
  règles, bake v162, caches livrés.
  (1) **Le profil renonçait à sa pente** : `gradeProfile` tenait le
  niveau à ± `pathCutMax` du sol, et au-delà le tronçon restait raide
  (un ressaut de 16 m en 16 m, la berge d'un fleuve). Règle : passé
  `pathSteepMax` (50 %, sentiers `sentierSteepMax` 60 % ; 0 = ancienne
  règle), le profil ENTAILLE — jamais de remblai — jusqu'à ce qu'aucun
  pas ne monte plus vite (le plus haut profil sous lui à cette pente),
  l'eau et les terrasses étant des points fixes : un ressaut est
  coupé en chemin creux, une berge devient une rampe jusqu'à l'eau.
  L'entaille est bornée (`kSteepCutMax` 15 m). Dans l'eau le chemin est
  AU niveau de l'eau (`RouteField::surface`) : le sol de la fenêtre au
  bord d'un ruban est encore la berge. Le banc descend jusqu'au bord de
  l'eau (`carvePaths` taille aussi le segment qui y entre).
  (2) **La passe d'eau recreusait le banc** : l'épaulement de berge
  d'un fleuve (1,4 demi-largeur au-delà du ruban, 45 m ici) retaillait
  le chemin 12 m sous son niveau et laissait un mur où il finit — la
  montée du dev. Règle : `carvePaths` rend le sol de ses bancs
  (`FinalizeResult::pathFloor`), l'épaulement les laisse debout
  (`carveRiverBeds`) ; le ruban, lui, reste à l'eau.
  (3) **Le banc enjambait les ruisseaux en remblai** (jusqu'à 6 m), et
  le lit, retaillé à travers, laissait une fente de 7 m en travers du
  chemin. Règle : pas de remblai sur la bande d'un ruisseau
  (`kBrookFill` 0,5 m) — le chemin descend au ruisseau.
  Leçons mesurées : à 30 % la règle (1) ouvrait des tranchées de 20 à
  38 m sur des centaines de mètres là où le tracé grimpe en lacets
  serrés (les seize caps de la route ne tiennent pas 15 % sur un
  versant à 100 %, le niveau y monte à 30-45 %) — la pente dure ne doit
  traiter que les murs, d'où 50 %. Resserrer `kFleuveFordBank` à 15 m
  coûtait 2 gués de fleuve sur 4 sans rien régler : laissé à 30.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | murs sur les chemins (avant) | 2 (15) | 10 (47) | 2 (21) | 10 (37) | 2 (9) |
  | murs sur les sentiers (avant) | 0 (9) | 5 (21) | 2 (4) | 1 (1) | 2 (4) |
  | chemins et sentiers entaillés au-delà de la borne | 6 | 9 | 5 | 4 | 4 |
  | longueur entaillée / plus profond | 435 m / 14 m | 1 556 m / 15 m | 390 m / 12 m | 1 101 m / 15 m | 213 m / 12 m |
  | gués de fleuve (inchangés) | 3 | 1 | 0 | 0 | 0 |

  Longueurs des chemins et des sentiers inchangées (le tracé ne bouge
  pas, seul le profil). Au gué de (5260, 7483) : rampe à 50 % au plus
  sur 35 m rive est et 70 m rive ouest. Restes : les murs qui
  demeurent sont des LACETS EMPILÉS — deux jambes d'une épingle à 4-8 m
  l'une de l'autre en plan pour 10-15 m d'écart de niveau, sur un
  versant à 100 % ((1,0) : (15065, 4240), (15718, 4176) ; (−1,0) :
  (−5357, 4039) et ses voisins, (−2119, 952)) ; aucun profil ne les
  règle, c'est au tracé d'espacer ses jambes à la mesure de leur
  dénivelé (brique à part).

- **Les lacets empilés** (dev : « passe aux lacets empilés ») —
  instrument d'abord : chaque mur du rapport dit son saut de niveau,
  l'écart du sol au niveau et la jambe la plus proche (autre tronçon
  ou autre chemin, distance en plan et écart de niveau). Le reste
  annoncé plus haut était mal lu : sur 36 murs, 6 ou 7 seulement
  étaient des jambes empilées ; les autres étaient deux chemins côte à
  côte à des niveaux différents, des lames de rocher traversées (le
  sol lissé de la route les cache), ou un sol recoupé après le banc.
  Cause des jambes empilées : la route payait la pente PAS À PAS. Seize
  caps ne laissent aucun pas doux en travers d'un versant raide (une
  courbe de niveau le long d'un axe n'a rien entre le plat et 45 % de
  la pente) : toute montée y coûtait le même prix énorme quel que soit
  le cap, et la route montait en zigzags de 3 ou 4 cellules, jambes
  les unes sur les autres. Deux règles, bake v163, caches livrés.
  (1) **La pente se lit sur la ligne, pas sur le pas**
  (`routeGradeBaseline` 48 m, 0 = l'ancienne règle) : un pas est payé
  à la pente moyenne tenue sur les 48 derniers mètres de route
  (moyenne glissante portée par l'état de l'A*) — un pas à plat et un
  pas montant en alternance SONT une traverse douce une fois la ligne
  lissée et le banc taillé.
  (2) **Un demi-tour est une épingle** (`kHairpinCost` 2 500 m pour un
  tour complet, croît au carré passé le quart de tour) : seule, la
  règle (1) se laissait tromper — un aller-retour à plat entre deux pas
  raides diluait la moyenne, la ligne repliée sur elle-même ne tenait
  rien (chemins 13 à 21 % plus courts, autant de murs). Une épingle se
  paie : le versant se prend en peu de longues jambes.
  Coût : le routage passe de 6 à 8-13 s par carte (l'heuristique pèse
  moins face au prix des épingles).

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | murs, chemins + sentiers (avant) | 3 + 0 (2 + 0) | 7 + 3 (10 + 5) | 4 + 1 (2 + 2) | 6 + 0 (10 + 1) | 1 + 3 (2 + 2) |
  | chemins, total (avant) | 40,1 (43,8) km | 58,1 (66,9) km | 30,3 (35,8) km | 43,0 (48,1) km | 26,5 (27,8) km |
  | part d'un chemin au-dessus de 16,5 %, médiane (avant) | 11 (12) % | 13 (18) % | 9 (19) % | 12 (20) % | 9 (14) % |
  | le pire chemin (avant) | 16 (25) % | 15 (28) % | 17 (28) % | 18 (24) % | 17 (15) % |
  | sentiers, total (avant) | 24,0 (24,8) km | 27,6 (33,9) km | 18,4 (20,0) km | 19,5 (20,1) km | 25,0 (26,5) km |
  | longueur entaillée au-delà de la borne (avant) | 412 (435) m | 537 (1 556) m | 128 (390) m | 336 (1 101) m | 80 (213) m |
  | gués de fleuve (avant) | 2 (3) | 1 (1) | 0 (0) | 2 (0) | 0 (0) |

  Restes, par cause mesurée (28 murs sur cinq cartes) : 1 jambe
  empilée ((1,0) : (15547, 4110)) ; 9 où deux chemins se longent ou se
  croisent à des niveaux différents (jambe à moins de 8 m, 3 à 9 m
  d'écart — chaque chemin est nivelé seul : (1,0) autour de
  (10240, 4400) et (9940, 4460)) ; 14 où le sol a quitté le niveau du
  chemin de 2,5 à 5 m sans autre chemin à côté (qui recoupe : à
  mesurer) ; 4 dans le niveau même du chemin.

- **Les chemins qui se longent** (dev : « passe aux chemins qui se
  longent ») — cause mesurée au profil (`--at`) : les liaisons de
  villages étaient tracées chacune pour soi, en parallèle. Deux
  liaisons qui prennent le même couloir y posaient deux lignes à 0-8 m
  l'une de l'autre, chacune nivelée seule ((1,0), chemins 3 et 5 :
  tressés sur 500 m, 0 à 5 m d'écart de niveau) ; `carvePaths` donne
  chaque texel au segment le plus proche, donc une marche à chaque
  croisement de la tresse. Règle, bake v164, caches livrés : **le
  réseau est un** (`pathLaidCost` 0,8 ; 0 = chaque liaison pour soi,
  l'ancienne règle). Les liaisons sont tracées l'une après l'autre, la
  plus courte d'abord ; un pas qui suit un chemin déjà posé coûte sa
  longueur × 0,8 et rien d'autre (sa pente est celle du banc, son gué
  existe, son épingle est taillée) — une liaison prend donc un chemin
  posé dès que le sien coûterait un quart de plus. Là où elle le suit,
  elle EST ce chemin : mêmes points, même niveau (copiés) ; là où elle
  le quitte ou le rejoint, son tronçon propre part et arrive SUR le
  point du chemin, à son niveau (`gradeProfile` tient les bouts,
  `pinFront` / `pinBack` — le bout d'un sentier sur son chemin aussi).
  Un croisement est un tronçon partagé d'un point. Les gués et sites
  de pont d'un tronçon partagé ne sont comptés qu'au premier chemin.
  Le rapport lit une fois un tronçon marché par plusieurs chemins.
  Coût : les liaisons ne se tracent plus en parallèle, routage des
  chemins 3-5 s → 6-10 s, cuisson + 1 à 3 s.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | murs, chemins + sentiers (avant) | 3 + 0 (3 + 0) | 3 + 3 (7 + 3) | 4 + 1 (4 + 1) | 4 + 0 (6 + 0) | 1 + 2 (1 + 3) |
  | tronc partagé | 2,0 km | 13,6 km | 2,0 km | 11,0 km | 1,1 km |
  | chemins, liaisons bout à bout (avant) | 40,3 (40,1) km | 57,9 (58,1) km | 30,5 (30,3) km | 45,4 (43,0) km | 26,3 (26,5) km |
  | longueur entaillée au-delà de la borne (avant) | 339 (412) m | 490 (537) m | 109 (128) m | 296 (336) m | 87 (80) m |
  | gués de fleuve (avant) | 2 (2) | 1 (1) | 0 (0) | 1 (2) | 0 (0) |

  Murs 28 → 21 ; plus aucun entre deux chemins différents.

- **Ce qui fait les 21 murs restants** (dev : « mesure ce qui fait les
  17 murs ») — sonde temporaire dans `bakeTile` (retirée) : le sol sous
  chaque segment de chemin lu à quatre étapes (A avant terrasses et
  bancs, B après `carvePaths`, C après `finalizeWater`, D publié), la
  pente la plus forte et l'écart au niveau du chemin à chaque étape, le
  cours d'eau le plus proche. Trois lectures annoncées plus haut
  étaient fausses : deux des « chemins repliés sur eux-mêmes » sont des
  falaises (la jambe voisine en est la conséquence). Par cause :
  - **12 — la passe d'eau recoupe le banc** (B marchable à 3-59 %, C un
    mur ; C = D partout, le verrou des lignes n'y est pour rien).
    10 sont un RUISSEAU (tier 0, demi-largeur 2,5 à 10 m, à 1-16 m du
    mur) dont l'eau est 3 à 9 m sous le niveau du chemin : le banc
    passe par-dessus à niveau, le lit est retaillé à travers ensuite
    (fente de 3 à 8 m). La garde « pas de remblai sur la bande d'un
    ruisseau » ne suffit pas : dans la moitié des cas le sol naturel
    est AU niveau du chemin (écart A de −1 à +2 m) — c'est le lit que
    taille `finalizeWater` qui est profond, et ni la route ni le profil
    ne le connaissent (le sol de la fenêtre ne le porte pas). 2 sont un
    banc REMBLAYÉ de 4 à 6 m au bord d'une rivière ou d'un fleuve
    (à 14-26 m), remblai que la passe d'eau retire ((0,0) (2192, 4112),
    (−1,0) (−5482, 3807)).
  - **7 — une falaise sous la ligne** (sol naturel à 150-440 % sous le
    segment : une marche de 10 à 20 m en 8 m). Le banc entaille au plus
    15 m (+ 2 de pied) ou remblaie au plus 6 : il reste 2,5 à 4 m. Dans
    5 cas la marche est dans le sol de la fenêtre lui-même (75 à 210 %
    d'un point au suivant) : la route l'a franchie en connaissance de
    cause, en un ou deux pas — la pente lue sur 48 m dilue une marche
    courte, et le prix « falaise » (× 4) reste fini. (0,0) (5574, 6878)
    et (2254, 4459) ; (1,0) (12053, 6047), (14383, 7348), (15547, 4110) ;
    (−1,0) (−2132, 5364), (−5222, 3961).
  - **1 — un chemin replié sur lui-même** : (0,−1) (5637, −2528), sol
    naturel plat (7 %), mur fait par la taille (l'autre jambe de
    l'épingle à 3 m, 5,5 m plus haut).
  - **1 — une fourche** qui quitte son tronc par-dessus une corniche de
    9 m au bord d'un ruisseau : (1,0) (13073, 1447).

- **Le chemin passe le ruisseau à gué** (dev : « fais les deux l'un
  après l'autre ») — bake v166, caches livrés, A/B
  `pathFordsBrooks` (off = le banc enjambe le ruisseau, l'ancienne
  règle et sa garde « pas de remblai sur la bande »). `RouteField`
  porte les cours des ruisseaux segment par segment (`brooks`, le
  segment le plus proche par cellule) ; un point de la ligne dans le
  ruban d'un ruisseau, ou à moins de 5 m de sa ligne (un point tous
  les 8 m : une ligne qui traverse en a toujours un), est un GUÉ :
  point fixe du profil, au niveau de l'eau du ruisseau (`brookAt`,
  `gradeProfile` `brookHeld`). Il reste un point SEC pour tout le
  reste (banc taillé jusqu'à lui, chemin peint, lu par le rapport) :
  seul le lit, 0,3 à 1 m, est retaillé en travers. La descente au gué
  est une rampe à la moitié de la pente la plus raide du profil
  (`kFordGrade` 0,5 × `pathSteepMax`, soit 25 % ; sentiers 30 %) : à
  la pente la plus raide (50 %) la rampe se lisait elle-même comme un
  mur (premier essai : 21 → 19, 7 murs neufs de 102 à 125 % sur les
  rampes).

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | murs, chemins + sentiers (avant) | 3 + 0 (3 + 0) | 2 + 2 (3 + 3) | 1 + 0 (4 + 1) | 4 + 0 (4 + 0) | 0 + 0 (1 + 2) |
  | longueur entaillée au-delà de la borne (avant) | 371 (339) m | 562 (490) m | 228 (109) m | 384 (296) m | 144 (87) m |
  | pire chemin au-dessus de 16,5 % (avant) | 18 (16) % | 16 (15) % | 20 (17) % | 18 (18) % | 16 (16) % |

  Murs 21 → 12, plus aucun sur un ruisseau ; tracés, longueurs et gués
  de fleuve inchangés. Prix : les rampes de gué entaillent (+ 362 m
  de coupe profonde sur cinq cartes). Restent : 7 falaises, les 2
  bancs remblayés au bord d'une rivière ou d'un fleuve, le repli de
  (0,−1), la fourche de (1,0), et (−1,0) (−5173, 4002) (8 m en un pas
  au pied de la falaise de (−5222, 3961)).

- **Les falaises : la règle de tracé essayée, non retenue** — idée :
  une marche du sol que le banc ne peut pas tailler ne doit plus être
  franchie (la pente lue sur 48 m dilue une marche prise en un pas).
  `routeStepMax` (réfléchi, 0 = éteint, la valeur livrée) : un pas dont
  le sol brut de la fenêtre monte plus raide que le seuil, de bout en
  bout ou jusqu'au milieu d'un pas de cavalier. Trois variantes
  mesurées sur les cinq cartes, à partir des 12 murs ci-dessus :

  | variante | murs | effets |
  |---|---|---|
  | infranchissable, seuil 57,7 % | 10 (0, 3, 4, 0, 3) | 2 liaisons de villages perdues ((1,0) 7 → 6, (−1,0) 6 → 5) |
  | au prix d'un fleuve sans gué (10 000 m), 57,7 % | 13 (0, 3, 4, 3, 3) | liaisons gardées, chemins (1,0) 57,9 → 62,6 km, (0,−1) 30,5 → 36,9 km |
  | au prix d'un fleuve, 100 % | 12 (1, 7, 0, 3, 1) | liaisons gardées |

  Les anciens murs de falaise disparaissent, d'autres naissent sur le
  détour : (0,0) et (−1,0) se vident quand (0,−1) et (−1,−1) passent
  de 1 et 0 à 4 et 3. Le mur n'est pas fait par le tracé : il naît en
  aval, partout où un chemin tient un versant raide — profil borné
  (coupe 15 m, remblai 6 m) qui lâche le niveau, jambes d'une épingle
  à 5-8 m l'une de l'autre et 10 à 18 m d'écart de niveau (sentier
  (−1,−1) (−2112, −5515)), sol fin plus raide que le sol de la fenêtre
  (150-440 % contre 33-210 %). `routeStepMax` a été retiré à la brique
  suivante, qui lit le relief sur le sol fin. Pistes : le chemin connaît sa propre trace (une
  jambe à distance de banc de l'autre), et la falaise lue sur le sol
  fin plutôt que sur la fenêtre.

- **Le chemin lit le sol fin et connaît sa trace** (dev : « passe au
  chemin qui connaît sa propre trace, et il faut en effet lire sur le
  sol fin, sinon on arrive à rien ») — bake v167, caches livrés. Le
  sol de la fenêtre du tracé est UN point du sol fin tous les 8 m : une
  ravine ou une corniche entre deux points n'y est pas. Trois pièces,
  chacune mesurée seule puis ensemble (aucune ne suffit seule) :
  - **le profil sur le sol fin** (A/B `pathReadsFineGround`, qui tient
    aussi la pièce suivante) : `extractMapHydrology` tient le sol des
    tranches, percé, sur le rectangle de la carte à leur texel
    (`GroundRead`, 67 Mo le temps du tracé) ; `tracePath` y lit le sol
    de chaque point et le plus bas / le plus haut sous la ligne à
    mi-chemin de ses voisins (tous les 2 m) ; `gradeProfile` borne le
    remblai depuis le plus bas (le profil descend dans une ravine au
    lieu de la laisser en fente) et la coupe profonde depuis le plus
    haut. Seule : 12 → 16 murs — les falaises franchies deviennent des
    sauts de 8 à 26 m DANS le niveau du chemin (lecture honnête de ce
    que la coupe de 15 m ne tient pas) ;
  - **le tracé lit le relief fin** : `RouteField::low` / `high`, le
    plus bas et le plus haut du sol fin sur chaque cellule
    (`surveyFine`, 16 lectures par cellule). Sous un pas, ce que le
    relief laisse une fois que le profil a monté tout ce qu'il peut
    (`steepMax` × longueur) est à tailler : au-delà des bornes du banc
    (2 × `cutMax`) le pas est une falaise (× 4, comme la pente lissée) ;
    au-delà de la coupe la plus profonde (15 m + `cutMax`) le profil ne
    peut pas tenir, le pas vaut un fleuve sans gué (10 000 m) — le
    tracé fait des kilomètres pour l'éviter et relie quand même ce que
    rien d'autre ne joint. Remplace `routeStepMax` (retiré : la même
    idée lue sur la fenêtre, qui déplaçait les murs) ;
  - **le chemin garde ses distances** (A/B `pathKeepsClear`) : une fois
    la ligne tracée, `crowdedSpots` cherche ses points à moins d'une
    largeur de banc (demi-largeurs + 2 m) d'un autre tronçon — un
    chemin déjà posé, ou le sien plus loin sur la ligne (à plus de 6
    points) — à un niveau qui s'en écarte de plus de 2,5 m + 0,5 m par
    mètre entre les lignes : deux bancs qui se recouvrent à des niveaux
    différents se taillent l'un l'autre. Les endroits trouvés sont
    renchéris (`Crowd` : 400 m par cellule et par essai, 16 m autour)
    et la liaison retracée, deux fois au plus ; l'essai qui serre le
    moins reste. Trois essais ne font pas mieux que deux ; s'arrêter
    dès qu'un essai n'améliore pas fait 10 murs au lieu de 7.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | murs, chemins + sentiers (avant) | 1 + 0 (3 + 0) | 3 + 1 (2 + 2) | 0 + 0 (1 + 0) | 1 + 0 (4 + 0) | 0 + 1 (0 + 0) |
  | chemins, liaisons bout à bout (avant) | 40,7 (40,3) km | 60,4 (57,9) km | 30,0 (30,5) km | 46,8 (45,4) km | 25,5 (26,3) km |
  | pire chemin au-dessus de 16,5 % (avant) | 18 (18) % | 22 (16) % | 25 (20) % | 20 (18) % | 18 (16) % |
  | longueur entaillée au-delà de la borne (avant) | 596 (371) m | 1 102 (562) m | 332 (228) m | 492 (384) m | 387 (144) m |
  | cuisson de la carte (avant) | 44 (32) s | 49 (33) s | 36 (23) s | 66 (37) s | 32 (22) s |

  Murs 12 → 7, liaisons de villages toutes gardées. Prix : la cuisson
  + 40 à 80 % (un tracé complet par essai : chemins de (−1,0) 18 → 40 s
  de tracé), la coupe profonde + 1 220 m sur cinq cartes (le profil
  voit des creux et des bosses qu'il ne voyait pas), les pentes un peu
  plus fortes sur (1,0) et (0,−1). Restent : (0,0) (2190, 4118), le
  banc remblayé au bord du fleuve que la passe d'eau retire ; (1,0)
  (13026, 1427), la fourche qui quitte son tronc par-dessus une
  corniche, (14360, 7336) et (15031, 4246), sauts de 6 et 10 m dans
  le niveau, sentier (15655, 3991) ; (−1,0) (−5244, 3958), 20 m en un
  pas — la falaise au-dessus de la rivière, 52 points serrés
  restants : rien ne passe ailleurs ; (−1,−1) sentier (−5886, −4039),
  104 %.

- **Hameaux, brique H3 (les bâtiments et l'écran de carte)** — sans
  recuisson : le placement est une fonction pure du fichier des sites.
  `placeBuildings` ne saute plus les hameaux :
  - **2 à 5 bâtisses** par hameau (tirage par hameau ; le camp de
    berger compte pour un hameau), fermes d'abord (4 sur 10). Premier
    réglage 3 à 8, ramené sur retour dev.
  - **Le long du chemin ou autour d'une cour** (un hameau sur deux,
    tirage par hameau). Les rangées le long des ruelles ne suffisent
    pas sur un replat de 26 à 34 m (0 à 2 bâtisses sur un hameau sur
    trois au premier essai) : ce que les ruelles laissent libre — tout,
    dans un hameau à cour — se pose AUTOUR DU CŒUR, façade vers lui, le
    sol libre le plus proche d'abord (anneaux de 2,5 m, 14 directions),
    le type tiré cédant aux plus petits. La cour : 6,5 m dégagés et un
    anneau de sol battu. Embouchure des ruelles 5 m, cœur 4,5 m (14 et
    7 m dans un village), ruelles foulées à 0,55.
  - **L'état** (`villageStates`) : chaque hameau tire son propre sort
    (retour dev : la catastrophe a frappé chaque lieu pour lui-même) —
    habité 1 fois sur 4, sinon ruine tirée de 0,22 à 0,95 comme un
    village. Premier essai, le sort du village le plus proche : retiré.
    Les villages gardent leur règle (1 ou 2 habités par carte).
  - **Les sentiers moins tenus** (retour dev) : présence d'un sentier
    0,55 -> 0,35 (`pathRunsOf`, lu au chargement, sans recuisson) — la
    bande nue à 0,6 de celle d'un chemin au lieu de 0,8, rompue en
    plaques par l'herbe. Le banc taillé reste à `sentierHalfWidth`
    1,5 m (le changer est une recuisson).
  - **L'export** : rien à ajouter, les enregistrements de bâtiments
    sortent du même plan ; les lots des villages gardent leurs indices
    (les hameaux suivent les villages).
  - **L'écran de carte** : un hameau est un carré plus petit au nom
    plus discret (`ui.map.hamlet`), un sentier un trait à 0,6 de celui
    d'un chemin (`MapOverlay::sentiers`, `Site::hamlet`).
  - **Le rapport** : ligne par hameau et total à part.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | bâtisses des hameaux | 47 | 48 | 48 | 56 | 48 |
  | par hameau, de … à | 2 à 5 | 2 à 5 | 2 à 5 | 2 à 5 | 2 à 5 |
  | hameaux habités sur 15 | 7 | 3 | 4 | 2 | 2 |
  | bâtisses de la carte (villages inchangés) | 148 | 147 | 115 | 127 | 100 |
  | sol sous un lot, écart au niveau, pire | 0,33 m | 0,58 m | 0,35 m | 0,39 m | 0,31 m |

  Restes : les types sont tirés dans toute la bibliothèque (un hameau
  peut mêler trois familles de maisons) ; pas de muret autour de la
  cour ; la LOD lointaine est celle des villages. À faire, demandé par
  le dev : les chemins vers les villages des cartes voisines (un
  village près d'un bord relié au village proche de la carte
  mitoyenne) — piste : une porte de chemin sur la ligne de carte, que
  les deux cartes calculent à l'identique comme les portes des cours
  (`MapLine`, `LineGate`).

- **Les chemins entre cartes : la porte de chemin** (dev : « si un
  village de notre carte est placé près d'un bord, il devrait être
  relié à un village proche de la carte mitoyenne ») — bake v168,
  caches livrés. Une carte ne connaît pas les villages de sa voisine
  (ils sortent de toute sa cuisson) : ce que les deux partagent est la
  LIGNE (`MapLine` : ses portes de cours, ses lacs) et le sol fin d'une
  tranche de part et d'autre (l'anneau de `game::bakeMap`). Règle :
  - **une porte par ligne de carte** (`pathGatesOf`, A/B
    `pathsLeaveMap`), lue sur ce sol commun, donc la même pour les deux
    cartes : le lieu sec que l'on atteint au moindre coût de marche
    depuis 1 km à l'intérieur de CHACUNE des deux cartes (deux
    parcours de Dijkstra par ligne sur une bande de 2 km au pas de
    16 m, sol seul : pente au-delà de 15 % renchérie, un ressaut de
    plus de 100 % vaut 2 000 m) ; à plus de 48 m de la rive d'un cours
    ou d'un lac de la ligne, à plus de 640 m des bouts du segment (les
    coins sont à d'autres lignes), sol à moins de 30 % dans la bande
    autour, pas de ressaut de plus de 45 % sur la traversée. Pas de
    porte sur une ligne sans lieu pareil (mer, falaise) ;
  - **chaque carte y mène un chemin** depuis son village le plus
    proche, après les liaisons de villages (il reprend donc leurs
    troncs) : `MapPath::to == from`, fin SUR la ligne au niveau du sol
    de la ligne, sans fondu de bout (`pathRunsOf`). Le format du
    fichier des sites ne change pas ;
  - **la bande des lignes** (`kMapLineBand` 96 m, où la passe d'eau
    remet le sol fin : aucun banc n'y tient) : tout tracé reste hors
    d'elle (chemins et sentiers, 32 m avant), le chemin d'une porte la
    traverse droit depuis le point qui lui fait face, ses points tenus
    au sol comme ceux d'un gué ;
  - **un sentier ne se taille pas dans le roc** (`sentierDeepMax`
    60 m) : un site de hameau dont le sentier demande plus que cette
    longueur de coupe profonde cède au suivant, comme un site trop
    détourné. Né ici : un hameau attiré par un chemin de porte y
    descendait par 523 m de falaise (12 murs).

  Essais écartés : la porte la plus douce et la plus basse sur place
  (± 96 m) — elle ouvrait sur un pays de gorges, 9 murs derrière la
  porte ouest de (1,0) ; la part de pays accidenté à 640 m — 39 à 48 %
  sur toute la ligne, ne distingue rien ; le tracé libre dans la bande
  — il longeait la ligne sur un sol jamais taillé.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | portes trouvées / reliées (sur 4 lignes) | 4 / 4 | 3 / 3 | 2 / 2 | 4 / 4 | 1 / 1 |
  | murs, chemins + sentiers (avant) | 3 + 0 (1 + 0) | 3 + 1 (3 + 1) | 0 + 0 (0 + 0) | 1 + 0 (1 + 0) | 0 + 1 (0 + 1) |
  | chemins (avant) | 57,3 (40,7) km | 66,0 (60,4) km | 42,4 (30,0) km | 57,2 (46,8) km | 28,6 (25,5) km |
  | cuisson (avant) | 52 (44) s | 48 (49) s | 38 (36) s | 59 (66) s | 30 (32) s |

  Les cinq lignes que ces cartes partagent donnent la même porte des
  deux côtés, au même point et au même niveau (au dix-millième de
  mètre) : x = 8192 (8192, 4064), z = 0 (3168, 0) et (−4384, 0),
  x = 0 (0, 1216) ; la ligne x = 0 du sud n'a de porte d'aucun côté.
  Restes : deux murs neufs sur (0,0) à (4241, 451) et (4285, 447), sur
  le raccord de 8,3 km vers la porte nord (le village le plus proche à
  vol d'oiseau n'est pas le plus proche à pied : le raccord devrait
  viser le réseau, comme un sentier) ; une carte sans village ne relie
  pas ses portes ; les eaux intérieures d'une carte ne comptent pas
  dans le choix de la porte ; la marque de porte sur l'écran de carte.

- **Un chemin ne monte pas un mur : il fait le tour** (dev : « on peut
  supprimer les chemins si le village ou le hameau est proche mais que
  le chemin est impraticable ; ça reste logique de faire le tour, et ça
  fait un effet d'annonce : on se demande comment atteindre le village
  en contrebas ou au-dessus ») — même bake v168 (clé de carte bougée par
  le paramètre réfléchi), caches relivrés, A/B `pathsShunWalls`. Un mur
  = un pas du profil du chemin à plus de 100 % (`wallSpots`, points
  secs) : l'endroit où le profil a lâché sa pente. Trois temps :
  - le mur est renchéri comme un endroit serré (`Crowd`, les mêmes deux
    essais) : le tracé le contourne s'il le peut ;
  - une liaison de villages encore murée attend les autres ; si le
    réseau joint déjà ses deux villages (groupes des liaisons posées),
    elle n'est pas posée ; si elle est le seul lien, elle reste, mur
    compris (ligne « the only way… » du log de cuisson) — une porte de
    chemin aussi ;
  - un site de hameau dont le sentier garde un mur cède au suivant,
    comme pour la coupe trop profonde.

  | | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | murs, chemins + sentiers (avant) | 2 + 0 (3 + 0) | 1 + 0 (3 + 1) | 0 + 0 (0 + 0) | 0 + 1 (1 + 0) | 0 + 0 (0 + 1) |
  | liaisons murées / laissées au tour | 0 / 0 | 1 / 0 | 0 / 0 | 1 / 1 | 0 / 0 |
  | chemins (avant) | 57,3 (57,3) km | 66,2 (66,0) km | 42,4 (42,4) km | 46,1 (57,2) km | 28,6 (28,6) km |
  | cuisson (avant) | 57 (52) s | 57 (48) s | 40 (38) s | 62 (59) s | 33 (30) s |

  Murs 9 → 4. Le contournement règle presque tout ; une seule liaison
  est retirée sur cinq cartes : (−1,0) villages 1 et 3, à 3,8 km l'un
  de l'autre, la falaise au-dessus de la rivière à (−5246, 3955).
  Restent : (0,0) (2190, 4118), le banc au bord du fleuve (le sol
  quitte le niveau après coup, le profil n'y est pas un mur) et
  (4285, 447), seul chemin vers la porte nord ; (1,0) (15031, 4246),
  seul lien du village 1 ; (−1,0) sentier neuf (−4732, 3810), sol à
  4,8 m du niveau, une jambe à 12 m — deux bancs qui se taillent.

- **Le hameau inaccessible reste debout** (dev : « un hameau proche
  mais inaccessible : debout sans sentier ; les villages : un ou deux
  habités par carte ») — bake v169, sous `pathsShunWalls`. Un hameau
  dont le sentier garde un mur, ou se taille au-delà de
  `sentierDeepMax`, est posé sans sentier ; il n'est pas un but du
  réseau (aucun sentier ne rejoint un lieu d'où aucun ne part). Deux
  hameaux sur cinq cartes : un sur (1,0), un sur (−1,−1). Les villages
  gardent leur règle de sort.

- **L'herbe sur le banc des chemins** (dev : « sur les côtés des
  chemins il y a des herbes même quand le sol sur lequel le chemin se
  situe n'a pas d'herbes ») — bake v169, caches livrés, A/B au panneau
  « Paths » (« Bench wears its hillside's ground », sol et brins ; les
  brins se resèment). Cause mesurée (ligne « the grass along the
  paths » du rapport) : le banc est plat sur n'importe quel versant, et
  la règle du sol lit un plat comme un pré — un ruban d'herbe en
  travers d'une face de roche. Règle : sur le banc, la règle du sol lit
  la pente du VERSANT où le banc a été taillé, jamais moins que la
  sienne. `surveyPathCountry` relève cette pente sous chaque point de
  chemin sur le sol d'avant la taille (`MapPath::country`, ligne
  « country » du fichier des sites, en millièmes) ; `PathRun::country`
  → `PathField::Sample::benchSlope` (plein jusqu'à 4,5 m de la ligne,
  éteint à 8 m) ; la carte des chemins la porte dans son canal bleu ;
  `terrain.frag` (`pathBenchSlope`) et le semis d'herbe
  (`terrain::pathBenchSlope`, `GrassScatterTuning::pathBenchCountry`)
  la donnent à la règle des matières. Roche, éboulis et herbe suivent
  donc ensemble, avec les réglages de biome de la règle.

  | points de chemin en pays sans herbe dont le banc en porte | (0,0) | (1,0) | (0,−1) | (−1,0) | (−1,−1) |
  |---|---|---|---|---|---|
  | par la pente du banc (avant) | 68 | 155 | 78 | 241 | 87 |
  | par la pente que lit la règle | 13 | 20 | 17 | 36 | 16 |

  Un point tous les 8 m ; « pays sans herbe » = poids d'herbe sous 0,35
  à 12 m des deux côtés. Reste (16 %) : le chemin passe sur un replat
  naturel du versant — la pente sous le point est douce, le pays à 12 m
  est raide ; l'herbe y est à sa place. Les rues de village n'ont pas
  de relevé (lues plates).

- **Le chemin se voit au-delà de la ligne** (dev : « comme on a chargé
  les détails hors de la carte quand on se tourne vers la voisine, il
  faudrait aussi qu'on voie le chemin au-delà de la limite ») — sans
  recuisson. `SandboxWorldController::applyMap` ajoute au champ des
  chemins ceux des quatre cartes mitoyennes dont le cache est valide
  (`readMapSettlements` de leur dossier) : le sol peint, le semis et
  l'herbe les lisent comme ceux de la carte. Sur (0,0) : 25 chemins +
  69 des voisines. Limites : une voisine cuite en cours de session
  montre ses chemins au prochain changement de carte ; ses bâtiments et
  ses rues ne sont pas montrés.
  Même retour : « les détails du sol ne se chargent pas » en passant de
  (0,0) à (−1,0) — le dossier Debug n'avait que trois cartes livrées,
  le jeu recuisait (−1,0) en fond. Règle de livraison : les cinq cartes
  dans les DEUX dossiers.
  Le même passage plantait en Debug : `placeBuildings` complétait une
  ruelle trop courte par `points.assign(3, points.front())`, une
  référence dans le conteneur que la bibliothèque standard refuse (et
  ne vérifie qu'en Debug) ; le point est copié d'abord.
- **Le voile ne se lève que sur une carte complète** (retour dev : « on
  ne peut pas faire jouer le joueur sur une carte sans graphisme et
  sans éléments de jeu ») — sans recuisson. Une carte absente du cache
  était lue au changement de carte pour sa seule forme de repli : le
  voile attendait la cuisson de fond puis se levait sur un sol cuit
  sans chemins, sans bâtisses et sans vue d'ensemble. Règle : la trame
  où la cuisson de fond de la carte active aboutit
  (`TerrainBakeStreamer::takeMapLanded`), la carte est rejouée au même
  point d'arrivée (`SandboxWorldController::updatePrefetch` ->
  `travelTo`, `arrival_`) — vue d'ensemble, chemins, bâtisses et point
  d'arrivée relus de la cuisson, le voile réarmé. Pendant la cuisson le
  voile dit « Generating the map... N s » (pas de pourcentage honnête
  pour une cuisson). Mesuré sur une carte froide (copie de travail,
  Release) : cuisson 62 s sous le voile, puis 125 bâtisses, 24 chemins
  + 43 des voisines. Restes : la caméra libre garde son voile léger ;
  une voisine cuite en cours de session ne montre ses chemins qu'au
  changement de carte suivant.
  Retour dev sur cette brique : « après l'écran noir, encore un paysage
  sans détail ni textures », Release comme Debug. Cause : `travelTo`
  mettait les anneaux du rendu en attente (`setStreamingHold`), levée
  par la seule arrivée d'une tranche (`publishTiles`) ; à pied, les
  tranches de la voisine sont déjà résidentes au passage de la ligne
  (gardées, `markPublished`) : rien n'arrive, l'attente ne finit pas,
  et le voile se lève puisque plus rien n'est « en cours ». L'attente
  n'est posée que si l'anneau du point d'arrivée n'est pas déjà
  publié. Le voile journalise sa levée (« World warmup: revealed after
  N s on M terrain chunk(s) »).
- **La bordure d'un chemin porte le sol qui est là** (retour dev : « une
  texture d'herbe sur le côté des chemins larges même quand le sol est
  plus sec ») — shader seul. La bordure usée peignait toujours la
  variante d'herbe verte, pesée par la part de la couche « herbe » ; or
  l'herbe sèche de steppe, la lande et le givre sont des dépôts SUR
  cette couche, sa part reste entière. `terrain.frag` tient
  `meadowGreen` (ce qui reste de pré vert une fois ces dépôts posés) ;
  la bordure et la reprise de l'herbe sur la bande le suivent. Pas de
  bascule A/B (plus de place dans `uPathLook*`).
- **Les bascules A/B des chemins retirées** (verdict dev : bon sur la
  série) — la branche ON seule reste : `pathFordsBrooks`,
  `pathReadsFineGround`, `pathKeepsClear`, `pathsLeaveMap`,
  `pathsShunWalls` (cuisson, `FinalizeParams`) et la case « Bench wears
  its hillside's ground » (`PathLook::benchCountry`,
  `GrassScatterTuning::pathBenchCountry`). `gradeProfile` perd son
  argument `brookHeld` (un ruisseau est toujours un gué). Les réglages
  chiffrés gardent leur « 0 = ancienne règle ». La clé de carte bouge
  par réflexion, pas la version : cinq cartes recuites, tranches,
  sites et vue d'ensemble identiques à l'octet près (seul le manifeste
  change), caches livrés Release et Debug.
- **Revue générale des A/B, deuxième lot retiré** (oui du dev sur le
  tableau) — cuisson : `pierceRidgeGorge` (éteinte par mesure, code
  mort), `riverGorges`, `ribbonHangGate`, `ribbonSeatOnBed` ; sim :
  `brookRibbonsNear` (et son champ `waterSimBrookRibbonsNear`) ;
  rendu : « Coarse LODs under the water » (`meshUnderWater`), « Far
  terrain cut under resident chunks », « Baked tree impostors » (les
  disques restent le repli tant que l'atlas n'est pas cuit),
  « Tree/impostor dither handoff » (le rétrécissement d'avant sort des
  shaders, `ditherHandoff()` disparaît), l'ancrage des impostors sur
  la grille (`farImpostorsFromGrid`, champ de `RenderTuningForm`).
  Clés de carte et de continent bougées par réflexion : continent
  recalculé (7 min), cinq cartes recuites, identiques à l'octet près
  hors manifeste, caches livrés Release et Debug. Gardées : les
  réglages de perf et d'allure du panneau, les replis sans compute,
  les instruments (`--no-continent`, `noplan`, `lineLocks`…), les
  bascules récentes (« Paths drawn on the ground », relief d'écran des
  bâtisses, `bakedKeepsOtherMaps`, `settleGated`), les arbres par
  colonisation (un chantier de suppression à part).
- **Relecture avant commit** (demande dev : optimiser et vérifier le
  code de la série) — sorties identiques à l'octet près, manifestes
  compris (la clé ne bouge pas). Mesure : sur (1,0) le tracé des
  chemins prenait 34 s des 63 de la cuisson, tout dans `routeCells`
  (21 recherches de 2 à 8 millions d'états). Deux accélérations : la
  falaise d'une cellule est lue une fois (`RouteField::cliff`, plus de
  racine par mouvement) et un mouvement dont le prix plancher ne bat
  pas l'état visé n'est pas chiffré ; l'heuristique d'une cellule est
  gardée. Tracé 34 -> 25 s, hameaux 6,5 -> 5,5 s. Essayé et retiré :
  un enregistrement par état au lieu de trois tableaux (pas de gain).
  Reste le vrai coût : chaque liaison est cherchée jusqu'à trois fois
  (essais de dégagement), une liaison murée six. Ménage : le rect de
  carte entre dans `routeField`, `kWallGrade` une seule fois, lambda
  `route` allégée, un `country` de `settlements.txt` de mauvaise
  longueur refuse le fichier, constantes nommées dans `pathmap.glsl`,
  journal des portes en double retiré. `FrameLanes.hpp` réaligné sur
  `frame_ubo.glsl` (le commentaire de la bascule d'arbres retirée).
  Suite rapide Release 768/768, tests de carte lents (empreinte
  `6018115868518031033`, couture) verts.
- **Revue de la cuisson, la vitesse d'abord** (demande dev) —
  inventaire chronométré puis gains sans changer le sol. Continent
  (une fois par monde) 373 -> 108 s ; une carte, continent en cache,
  63 -> 46 s. Les cinq cartes sont identiques à l'octet près, manifeste
  compris ; le relief du continent aussi, 19 valeurs de son masque de
  dépôt bougent de moins d'un micromètre (les cellules à égalité de
  niveau ne sont plus rangées par `std::sort` mais par l'inondation),
  continent relivré.
  - `erodeFluvial` 228 -> 35 s : entre deux routages chaque terme par
    cellule est rassemblé une fois dans l'ordre du routage (puissance
    du courant, capacité de transport, plancher du budget), les 48
    balayages lisent leurs tableaux d'un bout à l'autre et ne sautent
    qu'au receveur ; l'ordre est celui où l'inondation dépile ses
    cellules (`priorityFloodFill(..., order)`), plus de tri de 16,8
    millions d'indices par routage ; les receveurs par rangées
    (`steepestReceivers`, commun à `routeFlow` et
    `routeFlowUnordered`).
  - premier étage : `boxBlur3`, `shapeMapBorders`, `fillCalmDimples`,
    `erosionBounds` par rangées (bordures 7 -> 0,7 s, budget 11 ->
    2,1 s) ; `erodeThermal` lit par rangées ce que chaque cellule
    cède, puis l'applique dans l'ordre de la grille (7,3 -> 2,9 s).
  - tracé des chemins 34 -> 21 s : le tas compact de l'inondation
    (`FloodHeap.hpp`, mêmes dépilements que la file de paires) sert à
    `routeCells`.
  Ce qui reste, et ne se gagne qu'en changeant le sol : le percement
  des lacs du continent (16 passes de 2,7 s, les dix dernières sur un
  seul bassin « non drainable », puis 4 passes de cols à 2,7 s) = 54 s
  des 108 ; les quatre lignes fines d'une carte butent sur le même
  plafond de 16 passes (7 s) ; chaque liaison de villages est cherchée
  jusqu'à trois fois, six si elle est murée (21 s par carte).
  Non relu ligne à ligne : `MapHydrology.cpp`, `Hydrology.cpp` hors
  percement, `Finalize.cpp`, `PoiPlan`, `ZonePlan`, `MasterNetwork`,
  `VillageLots`.
- **Les trois postes « qui changent le sol », regardés de près** —
  consigne dev : ne pas rendre les lacs et l'eau instables.
  Percement des lacs : diagnostic posé puis retiré (la porte, le
  verrou, le fond et la rampe de chaque bassin percé aux passes
  tardives). Les passes tardives ne tournent pas à vide : sur le
  continent, les passes 10 à 15 creusent UN bassin vers (-4 750,
  10 850), carte (-1, 1), dont le fond descend de 288,6 à 273,0 m,
  2,5 à 5 m par passe — la bande de la rampe est bornée par le verrou
  du bassin + 2 m, une crête en travers se ronge passe après passe et
  le plafond de 16 l'arrête en route ; même mécanique aux lignes d'une
  carte (rampes de quelques pas, reprises à chaque passe). L'arrêter
  plus tôt laisse des cuvettes en plus, donc des mares et des lacs en
  plus : NON FAIT. Le message « a stable un-drainable set » dit mal
  la chose (un creusement lent, pas un blocage).
  Tracé des chemins : l'heuristique de `routeCells` est le coût exact
  du reste du trajet sur les mêmes mouvements au prix plancher (une
  recherche arrière sur les cellules seules, tenue à 0,999) ; mêmes
  tracés à l'octet près, 20,8 -> 18,9 s — le coût est fait des
  virages et de la pente tenue, que le plancher ignore. Les essais de
  dégagement (trois recherches par liaison) restent : les supprimer
  change les tracés validés.
- **Relecture intégrale de la génération** (demande dev) — quatre
  lectures indépendantes ligne à ligne (eau et érosion ; cuisson et
  cache ; sites et chemins ; plan du monde), constats vérifiés dans le
  code avant d'être retenus. Les deux réécritures récentes
  (`erodeFluvial`, `routeCells`) sont relues saines.
  Corrigé, sorties identiques à l'octet près (continent et cinq
  cartes) : `routeFlowUnordered` refusait le continent (4097² dépasse
  2^24 de 8 193 cellules alors que le bord ne donne rien) et retombait
  sur un tri — borne sur l'intérieur, routage d'une passe de percement
  0,82 -> 0,15 s, continent 108 -> 89 s ; `hydroEpsScale` par rangées ;
  le départ d'une recherche de route borné à sa fenêtre (un hameau à
  moins de 96 m d'une ligne écrivait hors tableau — pas atteint
  aujourd'hui, le treillis des sites tombe juste) ; sortie immédiate
  quand la fenêtre ne tient aucun but ; une cuisson retire le
  manifeste de la cuisson d'avant (il cautionnait un mélange de
  tranches après une recuisson interrompue) ; comptes bornés à la
  lecture de `settlements.txt` et des masques de lac ; commentaires
  remis d'accord avec le code.
  NON corrigé, change le sol ou l'eau, à arbitrer :
  - `reseatWindowLakes` et `discoverPools` prennent pour seuil le sol
    de la première cellule de bord dépilée (le sol 320 m plus loin) au
    lieu du col franchi : un lac qui fuit par une encoche est vidé
    jusqu'au niveau du bord de boîte ;
  - `Finalize.cpp` : l'épaulement de berge lit `params.bankShoulder`
    au lieu de celui du rang, `fleuveBankShoulder` n'élargit que la
    boîte visitée — un fleuve a l'épaulement d'une rivière ;
  - `PoiPlan.cpp` `tierKernelsAt` : le rejet d'empreinte (2,2 rayons)
    coupe en cercle les formes allongées (crête 2,8 à 4,5 rayons,
    canyon 3 à 5) ;
  - égalités de tri sans départage (`findThinNecks`, files de
    `MapHydrology`) : stable sur un binaire, pas entre compilateurs.
  NON corrigé, robustesse du jeu à arbitrer : deux cuissons de la même
  carte peuvent tourner ensemble (le verrou est par streamer, un
  streamer neuf à chaque entrée de carte) ; une tranche illisible
  reste « en cours » pour toujours et tient le voile ; une cuisson de
  fond qui échoue n'est pas relancée ; `bakeMap` attend ses tâches sur
  le même pool (blocage sur une machine à 2 fils) ; pas d'annulation
  dans l'hydrologie de carte ni les lignes ; `gMemo` du continent
  jamais vidé (134 Mo par clé essayée au panneau).
  Lenteurs relevées, pas faites : `worldSampleAt` appelé deux fois par
  texel dans la synthèse ; boucles fines de `Finalize` sur un cœur
  (16 tranches par carte) ; `MapGroundSampler::at` échantillonne
  l'étage 1 pour rien ; `masterNetworkFor` calculé en double par les
  fils d'une même synthèse. Code mort : `computeMapLines`,
  `riverHalfWidthFromArea`, `basinType`, `LineGate::pierce`.

  MESURE des quatre constats de sol (compteurs temporaires, retirés ;
  continent et cinq cartes recuits identiques) :
  - seuil des lacs : `reseatWindowLakes` ne s'échappe jamais (0 lac sur
    cinq cartes), le défaut n'y joue pas. `discoverPools` : 11 à 22
    retenues par carte s'échappent, toutes avec un bord de boîte sous
    le col (jusqu'à 279 m plus bas) ; 9 à 19 par carte sont vidées
    alors que le col en garderait 70 à 280 cellules de 8 m (fuite de
    0,2 à 1 m sous leur niveau) ; retenues gardées 1 à 6 par carte,
    13 à 1 701 cellules, contre 1 317 à 4 384 au col. Corriger AJOUTE
    donc des retenues (69 sur cinq cartes, premier ordre) ;
  - épaulement du fleuve : lire celui du rang (3,2 au lieu de 1,4)
    taillerait 0,41 à 1,36 million de texels de 2 m par carte, 6,2 à
    7,7 m en moyenne, jusqu'à la borne de 12 m ;
  - empreinte des formes : 20 moyens coupés sur cinq cartes (3 à 5 par
    carte) : toutes les crêtes (44 à 124 m de levée tranchés au bout de
    l'axe), deux canyons (toute leur profondeur, 301 et 304 m), un cap
    (98 m) ; grands et petits intacts ;
  - égalités : 15 à 34 % des dépilements du retraçage, 5 à 30 % de
    ceux des lacs, 7 à 22 % de ceux des retenues sont à égalité de clé ;
    `findThinNecks` 203 égalités sur 240 candidats (longueurs en pas de
    texel) ; portes de ligne 0.

- **Les retenues au niveau de leur col** (bake v170, à valider en jeu).
  `discoverPools` et `reseatWindowLakes` prennent pour seuil le plus
  haut sol franchi par l'inondation jusqu'au bord de la boîte, et non
  le sol du bord lui-même. Sur cinq cartes, lacs naturels 18 -> 23,
  35 -> 45, 10 -> 19, 14 -> 25, 10 -> 14 (39 de plus, moins que les 69
  du premier ordre : fusions et retenues cédées aux encoches de
  porte) ; relief, tronçons enterrés et rubans suspendus inchangés ;
  cours comptés 215 -> 255, 258 -> 316, 187 -> 209, 191 -> 253,
  97 -> 107. Effets de bord : (1,0) perd une liaison de villages (10 ->
  9 chemins) et compte 3 murs en travers au lieu de 1 ; (-1,0) déplace
  un village de (-448, 3168) à (-416, 3232) et en gagne un à
  (-64, 3232). `reseatWindowLakes` ne s'échappe sur aucune des cinq
  cartes : la règle y est la même, sans effet mesuré. Empreinte de la
  carte de référence repincée. Les cinq cartes v169 sont gardées de
  côté pour un retour arrière.

- **Une graine, un monde, sur toute plateforme** (bake v171, continent
  19 ; référence : `docs/DETERMINISM.md`). Constat : la génération
  dépendait du compilateur par 215 appels aux fonctions de la
  bibliothèque C (`hypot`, `sin`, `cos`, `atan2`, `pow`, `tan`, `atan`,
  `acos`, `exp`, `log10`), par les égalités de cinq tris et tas, par un
  parcours de table de hachage (`WaterBodiesBuilder`) et par l'absence
  d'option contre la fusion multiplication-addition. Posé :
  `dmath` (`engine/core/DetMath.hpp`, arrondi correct, CORE-MATH
  vendorisée dans `extern/core-math`, trois retouches pour MSVC) ;
  options de compilation à la racine ; ordre total dans chaque tri ;
  `tools/scripts/determinism_audit.py` en CTest (0 constat) ;
  empreinte unique de la carte de référence (plus de valeur par
  compilateur), empreintes de `dmath` épinglées, `cooker
  determinism-report`. Mesuré sur cinq cartes : lacs, villages et
  relief identiques en nombre, cours 255 -> 252 et 253 -> 245 sur deux
  cartes, tronçons enterrés à un ou deux près. Coût : continent 89 ->
  118 s, une carte + 5 à 8 s (`pow` et `hypot` trois fois plus lents
  que ceux de Windows). Empreintes `dmath` égales en Debug et Release ;
  suite Release 877 sur 877. Reste : la preuve sur un second
  compilateur (Linux / clang), les générateurs d'arbres et d'herbe hors
  semis.

- **Déterminisme, suite** (sans recuisson, clés inchangées). Arbres et
  herbe passés à `dmath` (`SpaceColonizationTree.cpp`,
  `TreeGenerator.cpp`, `GrassSystem.cpp`, 25 appels), deux tris rendus
  stables, les trois fichiers ajoutés à l'audit (0 constat). Empreinte
  du semis d'herbe repincée, une seule valeur par test (herbe, semis).
  Règle de la carte graphique écrite (`docs/DETERMINISM.md`) : aucun
  artefact généré ne dépend d'un flottant calculé sur GPU ; image et
  simulations en jeu libres. Preuve des fils : `core::parallelLimit` +
  `cooker --threads N` bornent toutes les boucles parallèles d'une
  cuisson ; continent et carte (0,0) cuits de zéro à 19 fils puis à 1
  fil, 40 fichiers identiques à l'octet (157 s contre 389 s). Reste :
  second compilateur, conversions flottant -> entier hors bornes
  (`-fsanitize=float-cast-overflow` sous clang).

- **`fleuveBankShoulder` renommé `fleuveFloorReach`** : le réglage ne
  taille pas la berge (c'est `bankShoulder` pour tous les rangs), il
  fixe la portée, en demi-largeurs, de la recherche du fond de vallée
  d'un fleuve et de la bande visitée par sa taille. Sol inchangé : cinq
  cartes recuites identiques à l'octet, seul le manifeste (la clé)
  change ; cartes relivrées.

- **La cuisson en jeu tient debout** (sans recuisson, clés inchangées ;
  les six constats de robustesse de la relecture) :
  - une tranche illisible ne tient plus le voile : le worker la rend
    marquée, le streamer recuit la carte (le manifeste qui la
    cautionnait est retiré), et après `kMapBakeAttempts` (2) cuissons
    la tranche est abandonnée — comptée publiée, le sol de la vue
    d'ensemble la remplace ;
  - `bakeMap` n'attend plus le pool qu'il occupe : `runShared`, le fil
    appelant prend sa part des tâches (une machine à un seul worker ne
    lançait aucune tranche) ;
  - une seule cuisson de carte à la fois pour le PROCESSUS (le verrou
    était par streamer, refait à chaque entrée de carte) ;
  - une cuisson qui ne laisse pas de manifeste (échec, ou jamais lancée
    parce que le verrou était pris) est relancée par
    `serviceDeferred` ;
  - annulation : le percement rend la main entre deux passes
    (continent, lignes, hydrologie de carte — un continent à demi percé
    n'est jamais mis en cache), l'hydrologie entre ses étages, chaque
    route de chemin ou de sentier (`RouteField::cancel` : une route
    annulée est une route non trouvée) ;
  - `gMemo` du continent : deux clés par cellule, la plus ancienne
    cède.
  Vérifié : deux cartes recuites identiques à l'octet ; test de la
  tranche tronquée (recuite, relue, mêmes octets). Non vérifié sur une
  vraie machine à deux fils. Durées de cuisson non comparables ce jour
  (machine chargée : les étages non touchés ralentis d'autant).

- **Les formes longues finissent dans leur empreinte** (bake v172,
  continent 20 ; à valider en jeu, NON commité à l'écriture). Constat :
  `tierKernelsAt` rejette un site au-delà de `poiFootprintReach` (2,2
  rayons), or une crête court sur 2,8 à 4,5 rayons, un canyon sur 3 à
  5, un cap sur 2,2 rayons de cône : leur bout était tranché à la
  hauteur de la forme. Posé : une forme dont l'axe dépasse l'empreinte
  (`axisExtent`) s'éteint entre 0,6 et 1 fois la portée
  (`kEndTaperStart`) ; l'empreinte ne change pas, les formes ne
  s'allongent pas. Test `poi plan: no form is cut at its footprint` :
  marche au bord des empreintes 319 m (un canyon) -> 0,06 m.
  Sur cinq cartes, avant -> après : lacs naturels 23 -> 32, 45 -> 32,
  19 -> 27, 25 -> 20, 14 -> 13 ; cours 252 -> 263, 316 -> 268,
  209 -> 164, 245 -> 210, 107 -> 118 ; villages 15 -> 14, 17 -> 19,
  12 -> 13, 14 -> 20, 10 -> 13 ; relief de carte 98 -> 89, 80 -> 81,
  67 -> 62, 75 -> 72, 74 -> 77 m ; visibilité (grand, moyen, les deux)
  à 2 points près ; moyens debout inchangés ; proéminence des crêtes
  de - 95 à + 26 m (294 -> 199 pour la plus touchée). Le continent est
  recuit : l'eau se redistribue au-delà des seuls bouts de forme.
  Cartes v171 gardées de côté.
