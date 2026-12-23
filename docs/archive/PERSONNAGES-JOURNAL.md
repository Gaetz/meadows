# PERSONNAGES — création détaillée du corps et de la tête

> Référence et journal du chantier **PERSONNAGES** (ouvert le 2026-12-22, plan
> approuvé par le dev le même jour). À lire avant de toucher
> `engine/character/`, `engine/anim/Retarget`, la cuisson des personnages,
> `AppearanceForm`, `CharacterBench` ou `ChargenScreen`.

## 1. Contexte et décisions

Aujourd'hui un personnage est un mannequin unique (Quaternius UAL1, 65 os, pas
d'os de visage, pas de texture) teinté d'une couleur ; le joueur n'a pas de
corps. `MEADOWS-PLAN` prévoyait un créateur en P2. Ce chantier le construit,
avec le niveau de détail des références du dev : RaceMenu, High Poly Head, UBE
(Skyrim SE) et Elden Ring.

Décisions du dev (21 et 22/12) :
- **Rendu réaliste**, pas low-poly stylisé.
- **Base MakeHuman / MPFB2**, mesh d'origine **sans subdivision** ; on densifie
  plus tard si les curseurs extrêmes le demandent (brique 6).
- **Un seul mesh pour tous les corps** (hommes, femmes, PNJ) ; la forme vient
  entièrement des morphs.
- **Détail poussé**, y compris sur les caractères sexuels secondaires : les
  joueurs y passent des heures, même sans voir leur avatar en jeu.

Décisions du dev à l'approbation du plan (22/12) :
- **Âge borné à l'adulte.** Les cibles « bébé » et « enfant » de MakeHuman ne
  sont pas cuites ; le curseur d'âge va de jeune adulte à âgé.
- **Apparence du joueur = `AppearanceForm` dans la couche de sauvegarde**, même
  format que les PNJ et les presets (§3.5).
- **Scène dédiée rendue par le vrai moteur**, avec plusieurs éclairages.
- **Retargeting général**, pas une correction pour un seul pack : on prendra
  des animations d'autres sources. Sources visées dès ce chantier : Quaternius
  UAL, Mixamo, et tout squelette humanoïde en glTF (§3.4).

Choix techniques du plan :
- **Proportions par morphs, pas par échelle d'os** : le squelette au repos est
  recalculé pour chaque personnage (§3.3).
- **Morphs cuits une fois sur le CPU** ; rien de nouveau sur le GPU tant qu'on
  ne fait pas d'expressions faciales.
- **Rig à os de poitrine dès le départ** (`game_engine_with_breast`, 55 os), pour
  ne pas changer de squelette le jour où l'on ajoute le mouvement secondaire.
- **Libellés neutres** pour les trois axes de morphologie que MakeHuman nomme
  par continent.

## 2. Périmètre

**Dans le chantier** : import et cuisson de la base MakeHuman, application des
morphs, squelette recalculé, lecture des animations existantes sur ce corps,
rendu multi-matières du corps, données et sauvegarde, PNJ, banc d'essai, écran
du créateur, teintes de peau, d'yeux et de cheveux.

**Hors chantier, mais préparé** (les socles sont posés ici pour ne rien refaire) :

| Suite | Ce que ce chantier laisse prêt |
|---|---|
| Vêtements et armures ajustés | Géométrie d'aide (collant, jupe, cheveux) et ses deltas conservés dans le paquet cuit ; groupes de sommets pour masquer le corps |
| Corps visible en première personne | Un corps unique par personnage, tête dans une section séparée, articulation des yeux dans le squelette |
| Expressions faciales, synchro labiale | Les 107 cibles d'expression cuites dans un paquet à part, non chargé |
| Mouvement secondaire | Os de poitrine présents et pondérés |
| Cheveux et barbes détaillés | Emplacement et teinte ; le contenu reste à produire |

**Abandonné d'emblée** : sculpt sommet par sommet (RaceMenu), overlays par
copies de mesh.

## 3. Architecture

### 3.1 Sources

Dépôt `makehumancommunity/mpfb2`, dossier `src/mpfb/data/` (inventaire lu le
22/12) :

| Fichier | Contenu |
|---|---|
| `3dobjs/base.obj` | Mesh de base, 19 158 sommets : corps 0-13 379, puis géométrie d'aide et cubes d'articulation |
| `mesh_metadata/basemesh_vertex_groups.json` | 144 groupes : `body`, `helper-*` (yeux, dents, cils, cheveux…), `JointCubes` |
| `mesh_metadata/hm08.mirror` | Table de symétrie gauche/droite |
| `targets/**/*.target.gz` | Cibles : texte `indice dx dy dz`, une ligne par sommet touché |
| `targets/target.json` | Taxonomie des curseurs : catégories, paires négatif/positif, gauche/droite |
| `targets/macrodetails/macro.json` | Curseurs macro : genre, âge, muscle, poids, proportions, taille, bonnet, fermeté, plus trois axes de morphologie |
| `rigs/standard/rig.game_engine_with_breast.json` | 55 os ; chaque extrémité est définie par un cube d'articulation |
| `rigs/standard/weights.game_engine_with_breast.json` | Poids de skinning par os |

Licence : assets CC0 d'après le `LICENSE.md` du dépôt (mesh de base, cibles,
rigs, données JSON du mesh). Le script de récupération lit ce fichier à la
révision retenue et s'arrête s'il ne le dit plus ; il vérifie aussi le champ
`license` du fichier de poids et l'en-tête CC0 de `base.obj`. Les cibles et le
rig ne portent pas de mention par fichier : c'est la licence du dépôt qui vaut.

Les sources restent hors dépôt, comme pour les donjons : script
`tools/scripts/fetch_character_assets.py` (modèle : `fetch_dungeon_assets.py`),
dépôt dans `assets-src/characters/`, sorties cuites à l'octet près. Le dépôt
est lu à une révision fixée dans le script (`REVISION`).

**Ce que la bibliothèque contient vraiment** (compté à la cuisson, adultes
seulement) : 336 cibles macro, 592 cibles de détail, soit **234 curseurs de
détail** d'après `target.json`, plus 8 curseurs macro et 3 axes de morphologie.

| Région | Curseurs | Région | Curseurs |
|---|---|---|---|
| Asymétrie du visage | 31 | Cou | 10 |
| Bouche | 22 | Menton | 8 |
| Nez | 21 | Pieds | 8 |
| Jambes | 18 | Hanches | 7 |
| Yeux | 17 | Mains | 6 |
| Tête | 17 | **Poitrine** | **6** (+ bonnet et fermeté en macro) |
| Torse | 17 | Joues, front, ventre | 4 chacun |
| Bras | 14 | Sourcils, organes génitaux | 3 chacun |
| Oreilles | 11 | Bassin 2, **fessier 1** | |

Le visage est bien couvert, le corps beaucoup moins : la poitrine a 8 réglages
en tout et le fessier un seul, loin des dizaines de curseurs d'UBE sur ces
zones. Les 228 fichiers du dossier `breast` sont presque tous des combinaisons
macro (genre × âge × muscle × poids × bonnet × fermeté), pas des curseurs. Le
niveau de détail voulu par le dev sur ces régions demandera des **cibles
ajoutées par nous** (sculptées sur le mesh de base, un fichier de deltas
chacune) : à planifier, voir le journal du 22/12.

### 3.2 Flux

```
assets-src/characters/  ──cooker cook-character──▶  base cuite + paquets de morphs
                                                            │
valeurs de curseurs (records) ──┐                           ▼
                                ├──▶ engine/character : bakeCharacter()
curseurs macro ─────────────────┘        │
                                         ├─▶ sommets + normales  ─▶ mesh skinné ordinaire
                                         └─▶ squelette au repos  ─▶ engine/anim
```

`engine/character/` est une bibliothèque **headless**, à paramètres plats, sans
dépendance vers `data/` ni vers le rendu, sur le modèle d'`engine/anim/`. Le
passage des Forms aux paramètres se fait dans `world/scene/`, à côté
d'`AnimBridge`.

### 3.3 Cuisson d'un personnage

1. **Poids des cibles.** Les curseurs macro donnent les poids des cibles macro
   par interpolation multilinéaire (règles de `macro.json`) ; chaque curseur de
   détail donne le poids de sa cible négative ou positive.
2. **Positions.** `base + Σ poids × delta` sur les 19 158 sommets, aides et
   cubes compris.
3. **Squelette.** Chaque articulation prend la position du centre de son cube.
   On obtient un squelette au repos propre au personnage, sans aucune échelle
   dans la hiérarchie. **Chaque articulation repose avec la rotation identité**,
   ses axes étant ceux du modèle : deux personnages ne diffèrent que par leurs
   décalages, ce qui permet à un clip retargeté une fois de valoir pour tous.
   Le roulis des os de MakeHuman est conservé dans le format mais n'est pas lu.
4. **Normales.** Recalculées sur les sommets de base, donc continues à travers
   les coutures d'UV.
5. **Sortie.** Un mesh skinné au format existant (`SkinnedVertex`, 4 influences),
   découpé en sections par groupe de sommets : peau, yeux, dents, langue, cils.

La cuisson hors ligne prépare ce qui ne dépend pas des curseurs : triangulation
des quads, dédoublement des sommets aux coutures d'UV avec une table de
correspondance vers les sommets de base, réduction des poids à 4 influences,
quantification des deltas.

### 3.4 Animations : retargeting général

Les clips actuels (UAL1 et UAL2) sont liés par nom d'os à un squelette de 65 os,
et le moteur n'avait pas de retargeting. Le rig MakeHuman a des noms proches
(`clavicle_l`, `calf_l`, `hand_l`, `ball_l`, `index_01_l`) mais une pose de repos
et des axes locaux différents. Le chantier pose un retargeting général dans
`engine/anim/Retarget` :

- **Table de correspondance en données** (`RetargetMapForm` et ses lignes
  `RetargetBoneForm`) : os source → os cible, plus la racine et le bassin. Une
  table par squelette source ; elle est choisie automatiquement par
  recouvrement des noms d'os de l'asset.
- **Alignement automatique des poses de repos**, par la direction des os des
  chaînes bras et jambes : c'est ce qui absorbe une pose en T face à une pose
  en A.
- **Rotations transférées en espace modèle**, puis ramenées en local. Les os
  cibles sans correspondance (poitrine, doigts absents) restent au repos.
- **Translation du bassin à l'échelle de la hauteur de hanche**, seule donnée
  par personnage.
- **Calcul une fois au chargement**, mis en cache par (asset source, rig cible).

Mixamo livre du FBX : la conversion en glTF se fait hors moteur et sera décrite
dans `userdoc/`.

`GraphState::referenceSpeed` existe déjà pour recaler la vitesse de lecture et
masquer le glissement des pieds d'un personnage aux jambes longues ou courtes.

### 3.5 Données

Tout est Form, donc modifiable par un mod (§5 de `CLAUDE.md`).

| Form | Rôle | Motif existant étendu |
|---|---|---|
| `CharacterBaseForm` | La base cuite, son rig, ses paquets de morphs | Form d'asset par GUID |
| `MorphSliderForm` | Un curseur : catégorie, libellé, cible négative, cible positive, bornes, défaut, symétrie | `REFLECT_FIELD_RANGE` pour les bornes |
| `AppearanceForm` (étendu) | Ajout de `base` et des teintes peau, yeux, cheveux | Form existante |
| `AppearanceMorphForm` | Enfant : `{parent, slider, value}` | Enregistrements enfants (`FormQuery::childrenOf`) |
| `RetargetMapForm`, `RetargetBoneForm` | Table de correspondance d'un squelette source et ses lignes | Enregistrements enfants |

Un mod ajoute un curseur en déposant un fichier de cible dans le VFS et un
`MorphSliderForm` dans son plugin.

**Distribution** (décision du 22/12, en pensant aux joueurs qui hébergeront
leurs fichiers) :
- Les fichiers cuits du jeu de base (`game/data/base/characters/`, 143 Mo)
  sont **dans le dépôt** depuis le 23/12 : le dev travaille sur deux machines
  et c'est git qui les synchronise. `fetch_character_assets.py --cook` les
  refait à l'identique.
- Une cible de mod est **un fichier isolé**, au format texte de MakeHuman
  (`indice dx dy dz`), que MakeTarget exporte depuis Blender. Pas de cooker à
  faire tourner, et deux mods qui ajoutent des curseurs ne se recouvrent pas.
- Chaque cible est contrôlée contre le nombre de sommets de la base ; une
  cible faite pour une autre topologie est refusée.
- Un preset reste un petit fichier TOML. Un preset est un `AppearanceForm` avec ses
enfants, donc un plugin ordinaire, écrit par le `TomlWriter` existant.

**Le personnage du joueur** : le créateur produit un `AppearanceForm` et ses
enfants dans la couche de sauvegarde, par le crochet `extraRecords` déjà utilisé
pour le feu et les lieux visités, et un patch sur le champ `appearance` de
l'acteur du joueur. Aucun système de sauvegarde nouveau.

### 3.7 Cibles de corps à sculpter (brique 7)

MakeHuman donne 8 réglages à la poitrine, 7 aux hanches, 2 au bassin, 4 au
ventre et 1 au fessier. La liste ci-dessous est ce qu'il faut ajouter pour
approcher la finesse d'UBE sur ces zones ; elle reprend son découpage (une
région, un axe, un curseur signé) plutôt que ses noms. Chaque ligne est une
paire de cibles `…-decr` / `…-incr` à sculpter sur le mesh de base dans
Blender (MPFB2, outil MakeTarget), symétrique.

| Région | Curseurs proposés |
|---|---|
| Poitrine | volume haut, volume bas, courbe du dessous, courbe du dessus, écartement, hauteur d'implantation, projection, affaissement, diamètre de la base, rotation vers l'extérieur, largeur vers l'aisselle, profondeur du sillon |
| Mamelons et aréoles | diamètre de l'aréole, relief de l'aréole, longueur, épaisseur, hauteur sur le sein |
| Fessier | volume, hauteur, projection, largeur, écartement, pli du dessous, forme (ronde ↔ carrée), creux latéral |
| Hanches et bassin | largeur haute, largeur basse, os de la hanche, creux de la hanche, inclinaison du bassin, pubis |
| Ventre | profondeur haute, profondeur basse, largeur, mollesse, ligne des abdominaux, nombril |
| Cuisses | intérieur haut, intérieur bas, extérieur, avant, arrière, écart entre les cuisses |
| Dos et taille | creux lombaire, largeur de la taille, hauteur de la taille, épaisseur des flancs, largeur du dos |
| Musculature | pectoraux, deltoïdes, biceps, abdominaux, quadriceps, mollets (relief en géométrie, pas en normales) |

**Pour livrer une cible** : exporter le fichier `.target`, le poser sous
`game/data/base/characters/targets/`, puis dans un plugin :
un asset pour le fichier, un `MorphTargetForm` (`parent` = la base, `name`,
`asset`, `vertexCount = 19158`) et un `MorphSliderForm` qui nomme la paire.
Le curseur apparaît dans le banc et dans l'écran sans autre code. Une cible
faite pour une autre topologie est refusée au chargement.

### 3.6 Existant réutilisé (§2.11)

| Besoin | Mécanisme existant |
|---|---|
| Curseurs de l'outil de dev | Réflexion + `FieldRange` + `PropertyGrid` |
| Aperçu hors écran | `AnimPreviewPanel` |
| Scène dédiée avec retour au jeu | `TreeCreationScene`, `RockCreationScene` |
| Écran de jeu, modèle de données | `UiScreenForm`, `ScreenStack`, `OptionsController` |
| Image 3D dans un écran RmlUi | `<img src="runtime://…">` |
| Résidence asynchrone des assets | Chemin décodage en tâche de fond, envoi sur le fil principal |
| Tirages aléatoires | `core::Rng`, graine dérivée du GUID d'instance |
| Matières | `MaterialForm`, aujourd'hui ignoré par le chemin skinné |

## 4. Briques

Chaque brique finit par une preuve, headless quand c'est possible. Les mesures
de performance se font sur le MacBook Air M1.

| # | Brique | Livrable | Preuve |
|---|---|---|---|
| 0 | Décisions | Les points du §6 tranchés, docs à jour | ✅ 22/12 |
| 1 | Import et cuisson | Script de récupération, `cooker cook-character`, format cuit, paquets séparés (macro, détail ; expressions plus tard) | ✅ 22/12 — tests de relecture, cuisson reproductible, tailles mesurées (journal) ; **emplacement des paquets cuits à trancher** |
| 2 | Cuisson d'un personnage | `engine/character` : poids macro, somme des deltas, squelette recalculé, normales | ✅ 22/12 — tests sur base synthétique et sur la base MakeHuman cuite (journal) |
| 3 | Retargeting général | `engine/anim/Retarget`, tables UAL et Mixamo | ✅ 22/12 — `engine/anim/Retarget`, tables en données ; prouvé sur de vrais clips UAL (tests et écran). **Mixamo : table écrite et testée sur squelette synthétique, pas de clip réel sous la main** |
| 4 | Rendu du corps | Sections et matières sur le chemin skinné, texture d'albédo, yeux, dents, cils | ✅ 22/12 — parties à teinte et texture propres, masque de teinte, yeux projetés ; **cils non dessinés** (il faut un matériau à découpe alpha) |
| 5 | Données et PNJ | Les quatre Forms, spawner, cuisson en tâche de fond avec mannequin d'attente, tampons partagés entre PNJ de même apparence | ✅ 22/12 — Forms, pont `world/scene/CharacterBridge`, `game/CharacterLibrary`, PNJ ; chargement synchrone (17 ms), tampons non partagés (voir différés) |
| 6 | Banc d'essai | `CharacterCreationScene` : curseurs ImGui, mise à jour incrémentale pendant le glissement, trois éclairages | ✅ 22/12 — `CharacterBench` dans la scène du monde (et non une scène à part, voir journal) ; **revue des extrêmes à faire par le dev** |
| 7 | Cibles de corps ajoutées | Chargement des cibles en fichiers isolés (format texte MakeHuman) depuis le VFS des plugins ; liste des curseurs à sculpter sur poitrine, fessier, hanches, bassin, ventre, tirée de la taxonomie d'UBE ; cibles sculptées par le dev dans Blender (MakeTarget), livrées comme un plugin ordinaire | 🔨 code fait le 22/12 (chargement des cibles en fichiers, garde-fou, liste au §3.7) ; **sculpture à faire par le dev** |
| 8 | Persistance | Apparence du joueur dans la couche de sauvegarde, export et import de presets en TOML | ✅ 22/12 — vérifié de bout en bout en jeu (adopter, sauver, recharger) ; export de preset ; pas de sélecteur de presets dans le créateur |
| 9 | Écran du créateur | Écran RmlUi : catégories, curseurs, symétrie, aléatoire, presets, annuler ; étape dans le flux « nouvelle partie » ; manette | 🔨 écrit le 22/12, document chargé sans erreur RmlUi ; **jamais vu ni joué** (la capture ne prend pas l'interface) |
| 10 | Peau, yeux, cheveux | Peaux texturées, globes oculaires et couleurs d'iris, sourcils, cils, coiffures ajustées au corps | ✅ 22/12 — pièces ajustées (`FittedPart`, format `.mhclo`), 20 peaux, 9 couleurs d'yeux, 12 sourcils, 4 cils, 10 coiffures du pack MakeHuman ; vu en capture. Pas de shader de peau ni de cheveux |
| 11 | Population et optimisation | Variation aléatoire des PNJ par les curseurs macro ; budget de cuisson, mémoire par personnage, décision sur un mesh allégé à distance | ✅ 22/12 — variation par instance, mesures ; tampons partagés et mesh allégé différés |
| 12 | Clôture | Revue des différés, `userdoc/`, ligne dans `MEADOWS-PLAN` | 🔨 revue des différés et doc moddeur écrites le 22/12 ; clôture après le tour du dev |

Notes par brique :

- **Brique 1.** Les cibles macro sont denses (une que j'ai ouverte fait 19 150
  lignes) et il y en a 352 : c'est le gros du volume. Écarter bébé et enfant en
  retire une bonne part. Deltas quantifiés sur 16 bits.
- **Brique 2.** La cuisson complète tourne sur le `JobSystem`. Budget à fixer
  après mesure.
- **Brique 3.** C'est la brique la plus risquée (§5). Si le résultat n'est pas
  propre, on s'arrête et on en parle avant la brique 4.
- **Brique 4.** Pas de shader de peau ici : albédo, teinte, et la rampe de
  lumière existante. `UiSystem` n'est pas concerné.
- **Brique 7.** Décidée le 22/12 après le constat de la brique 1 : MakeHuman
  couvre mal le corps (§3.1). Les cibles ajoutées passent par le même chemin
  que celles des futurs mods, ce qui le prouve avant les joueurs. La sculpture
  est un travail d'artiste dans Blender ; le code fournit le chargement, la
  liste et le contrôle de topologie.
- **Brique 6.** La cuisson complète prend 0,6 ms en Release (12 ms en Debug) :
  on la relance à chaque mouvement de curseur, sans mise à jour incrémentale.
- **Brique 9.** Trois manques relevés : aucun `<input type="range">` dans le
  jeu, pas d'accesseur `getNumber` dans `UiSystem`, et les pièges notés dans
  `HORIZONTAL-PASS.md` (emplacements figés à la création du modèle, pas de
  modèle imbriqué). Les curseurs passent par des lignes (`rows`).

## 5. Risques

| Risque | Parade |
|---|---|
| Le retargeting donne des poses fausses (poses de repos et axes différents d'un squelette à l'autre) | Brique 3 isolée et tôt, prouvée sur deux sources (UAL et Mixamo) avant de continuer |
| Maillage trop lâche aux extrêmes | Revue de la brique 6 ; subdivision d'un cran, les cibles suivent puisque ce sont des deltas linéaires (non testé) |
| Volume des paquets de morphs | Mesure dès la brique 1 ; paquets séparés, expressions non chargées |
| Coût mémoire des PNJ uniques | Tampons partagés par apparence (brique 5), mesure en brique 10 |
| Peaux MakeHuman insuffisantes pour un rendu réaliste | Hors code : contenu à produire ou à trouver en CC0 ; le chantier livre le support, pas les textures finales |
| Assets communautaires sous d'autres licences | Vérification du champ `license` dans le script de récupération |

## 6. Points tranchés (22/12)

| Point | Décision |
|---|---|
| Âge | Adulte seulement |
| Sauvegarde du joueur | `AppearanceForm` dans la couche de sauvegarde |
| Axes de morphologie | Libellés neutres |
| Affichage du créateur | Scène dédiée, vrai moteur |
| Animations | Retargeting général : UAL, Mixamo, autres squelettes humanoïdes en glTF ; pas de lecteur BVH pour l'instant |

## 7. Références

- MPFB2 : https://github.com/makehumancommunity/mpfb2 (licence :
  `LICENSE.md` ; format de liaison des vêtements : `docs/fileformats/mhclo.md`)
- RaceMenu, source : https://github.com/expired6978/SKSE64Plugins (`skee64`) —
  sans licence, à lire pour les algorithmes seulement
- BodySlide et Outfit Studio : https://github.com/ousnius/BodySlide-and-Outfit-Studio (GPL-3)
- Paramètres de visage d'Elden Ring :
  https://github.com/soulsmods/Paramdex/blob/master/ER/Defs/FaceParam.xml
- Rendu en première personne d'Unreal (documentation seulement, ne pas lire le
  source) : https://dev.epicgames.com/documentation/en-us/unreal-engine/first-person-rendering

## 8. Journal

### 2026-12-22 — ouverture, brique 0

Recherche préalable (mods Skyrim, créateurs des jeux publiés, bases libres,
première personne d'Unreal), plan approuvé, décisions du §6 prises. Branche
`chantier-personnages`. Aucun code encore.

### 2026-12-22 — brique 1 : import et cuisson

- **Sources** : `fetch_character_assets.py` lit MPFB2 à la révision `30c159e`,
  1 266 fichiers, 127 Mo une fois les cibles décompressées (le cooker lit du
  texte ; pas de zlib dans les outils).
- **Format** : `engine/character/CookedCharacter` — `.mchar` (base) et
  `.mmorph` (paquet de cibles), sur `core::ByteWriter` / `ByteReader`. Tout est
  indexé par sommet de base ; les sommets dessinés sont un second espace, un
  sommet de base dédoublé par UV. Deltas sur 16 bits avec une échelle par
  cible, disposition dense quand elle est plus petite.
- **Cooker** : `cooker cook-character <sources> <sortie> <rig>`, 2 s. Lecteur
  JSON minimal dans `tools/cooker/Json.hpp` plutôt qu'une dépendance de plus.
- **Mesuré** : base 19 158 sommets, 15 316 dessinés, 28 044 triangles
  (peau 26 756, yeux 280, dents 192, langue 448, cils 368), 55 os, 144 groupes.
  1 287 sommets ramenés de 5-7 influences à 4. Paquets : macro 336 cibles
  **18,3 Mo**, détail 592 cibles **5,4 Mo**, base 1,2 Mo. 228 cibles non
  adultes écartées, 102 cibles d'expression laissées de côté.
- **Axes macro** : les bornes rembourrées de MakeHuman (−0,01, 0,49998) sont
  ramenées à des valeurs exactes ; l'axe d'âge, privé de bébé et enfant, est
  réétalé sur [0, 1] de jeune adulte à âgé.
- **Preuves** : `tests/CharacterTest.cpp` (aller-retour à l'octet près, fichier
  tronqué refusé à chaque longueur, quantification, dense contre épars) ; deux
  cuissons donnent les mêmes octets ; suite rapide 864 cas verts.
- **Constat** : la couverture du corps est mince (§3.1), contrairement à ce
  que laissait croire le nombre de fichiers. À traiter avec le dev.
- **Tranché le même jour** : les paquets cuits (25 Mo) restent hors du dépôt,
  cuits localement par le script dans `game/data/base/characters/` (ignoré par
  git) ; une brique 7 « cibles de corps ajoutées » est inscrite (§4).

### 2026-12-22 — brique 2 : cuisson d'un personnage

- **Code** : `engine/character/CharacterBake` — `macroComponents` (une portion
  d'axe partage 1 entre ses deux extrémités, la première portion qui contient
  la valeur l'emporte pour ne pas compter deux fois une valeur de bord),
  `targetWeights` (produit des composantes pour une cible macro, valeur du
  curseur pour une cible de détail), `applyTarget`, `bakeCharacter`.
- **Sortie** : `SkinnedMeshData` au format existant, sections, squelette
  `anim::Skeleton`, et les sommets de base déformés (pour l'ajustement des
  vêtements). Le personnage est posé sur y = 0, à l'origine : la tête de l'os
  racine (cube `joint-ground`) sert de sol.
- **Squelette** : rotations de repos à l'identité (§3.3). Plus simple que de
  convertir le roulis Blender, et c'est ce dont le retargeting a besoin.
- **Preuves** (`tests/CharacterTest.cpp`, 12 cas) : partage des axes macro,
  poids des cibles, os allongé par un morph, normales unitaires et couture
  d'UV partagée, mêmes curseurs → mêmes octets, paquet d'une autre base
  refusé. Sur la base MakeHuman cuite (cas sauté si elle est absente) : la
  somme des poids des cibles `universal-*` vaut 1, adulte moyen de **1,65 m**,
  bassin à 0,88 m, gauche et droite symétriques à 2 mm près, l'axe de taille
  allonge la cuisse sans aucune échelle d'os.
- **Mesuré** : une cuisson complète = **0,6 ms en Release, 11,8 ms en Debug**
  (M1). La mise à jour incrémentale prévue en brique 6 devient inutile.
- **À surveiller au banc** : l'axe de taille à 1 donne une articulation de
  tête à 2,18 m. C'est l'amplitude de MakeHuman ; les bornes du curseur du
  créateur la restreindront (`MorphSliderForm`).
- Suite rapide : 871 cas verts ; audit des couches inchangé.

### 2026-12-22 — brique 3 : retargeting général

- **Code** : `engine/anim/Retarget` — `retargetClip`, `retargetHips`,
  `rescaleHips`. Les rotations passent en espace modèle, où les axes d'une
  articulation ne comptent plus. Chaque os est aligné sur la direction de son
  unique enfant couvert par la table ; un os qui se ramifie (main, bassin) ou
  finit (tête, orteils) prend la correction de son parent. Rééchantillonnage
  à 30 clés par seconde.
- **Données** : `RetargetMapForm` et ses exceptions `RetargetBoneForm`. Par
  défaut un os source va sur l'os du rig de même nom, casse et préfixe mis à
  part ; la table qui lie le plus d'os d'un asset est appliquée. Le pack UAL
  ne demande aucune exception ; Mixamo en a 52 (`characters.toml`).
- **Preuves** : identité sur un même squelette, pose en T vers pose en A,
  bassin à l'échelle de la hauteur de hanche, os non couverts. Sur de vrais
  clips (Walk, Sitting, Sword_Attack, Roll) : les directions de onze os sont
  conservées exactement sur le corps MakeHuman. À l'écran, en mode jeu, les
  villageois tiennent des poses naturelles.
- **Limite connue** : le test des directions est exact par construction pour
  les os à un seul enfant ; l'orientation des mains, de la tête et la torsion
  le long des os ne sont jugées qu'à l'œil. À regarder de près au banc.
- **Non fait** : aucun clip Mixamo réel n'a été joué (il faut un compte pour
  en télécharger). La conversion FBX → glTF reste à décrire dans `userdoc/`
  le jour où un clip arrive.

### 2026-12-22 — briques 4 et 5 : rendu, données, PNJ

- **Rendu** : `RenderSnapshot::SkinnedPart` — une plage d'indices, une teinte,
  une texture d'albédo. Le renderer tient un UBO et un groupe par partie ;
  sans partie, le dessin d'avant est inchangé. La passe d'ombre projette
  toujours le mesh entier.
- **Forms** : `CharacterBaseForm`, `MorphSliderForm`, `AppearanceMorphForm`,
  `MorphTargetForm`, et `character`, `eyeTint`, `variation` sur
  `AppearanceForm`. Les 245 curseurs sont un plugin généré par le script
  (`character-sliders.toml`), avec des GUID dérivés du nom du curseur.
- **Ponts** : `world/scene/CharacterBridge` (Forms → forme, brouillon,
  records) et `game/CharacterLibrary` (chargement, cuisson, clips retargetés
  par base).
- **PNJ** : `VillagerAppearance` nomme la base humaine ; le mannequin UAL
  reste ce qui est dessiné là où les paquets cuits manquent. `poseNpc`
  remplace les trois copies de l'évaluation de pose.
- **Écart au plan** : pas de cuisson en tâche de fond ni de mannequin
  d'attente. Mesuré : base chargée en 17 ms, cuisson 0,6 ms — en dessous de
  ce qui justifierait la machinerie.
- **Preuves** : 4 cas de test sur les couches (un mod ajoute un curseur,
  retouche une valeur, un curseur disparu est ignoré) ; captures en jeu.

### 2026-12-22 — brique 6 : banc d'essai

- **Écart au plan, à valider** : le banc est un contrôleur de la scène du
  monde (`CharacterBench`, sur le modèle de `DungeonBench`), pas une
  `CharacterCreationScene` à part. C'est ce qui donne le vrai moteur et la
  vraie lumière sans dupliquer le montage du renderer ; l'écran du créateur
  s'appuie dessus.
- **Usage** : bouton « Characters » de la barre, ou console `chargen`
  (`set`, `view face|profile|bust|body|side|back`, `turn`, `random`,
  `reset`, `animate`, `tint`, `adopt`, `export`, `list`).
- **Vu en capture** : corps féminin, masculin musclé, personnage aléatoire,
  pose de repos animée. Défauts relevés et corrigés : âge par défaut trop
  avancé (l'axe va de jeune adulte à très âgé, défaut ramené à 0,1), taille
  trop ample (curseur borné à [0,2 ; 0,8]).
- **Reste au dev** : la revue des extrêmes (poitrine, hanches, visage), qui
  décide de la subdivision.

### 2026-12-22 — briques 7 et 8 : cibles en fichiers, persistance

- **Cibles en fichiers** : `MorphTargetForm` + `character::parseTargetText`
  (le cooker passe par le même lecteur ; la cuisson est restée identique à
  l'octet). Refus d'une cible hors topologie testé.
- **Persistance** : `world::playerLookRecords` — un `AppearanceForm` sous un
  GUID fixe et un patch d'un seul champ sur l'acteur du joueur, écrits par
  le crochet `extraRecords`. Vérifié en jeu : `chargen adopt`, `save`,
  relance, `load`, le banc rouvre sur les valeurs du joueur.
- **Presets** : `chargen export <nom>` écrit `data/mods/preset-<nom>.toml`,
  un plugin ordinaire. Aller-retour par le texte testé.

### 2026-12-22 — brique 9 : écran du créateur

- `chargen.rml`, `ChargenScreen`, deux modèles (`chargen`, `chargenTabs`),
  20 textes en anglais et en français. Une nouvelle partie sans apparence
  ouvre le créateur ; « Commencer » adopte et lance, « Passer » lance sans.
  Les démarrages scriptés (`MEADOWS_BOOT`) ne passent pas par lui.
- **Non vu** : le document se charge sans erreur RmlUi et la scène derrière
  est correcte, mais la capture ne prend pas l'interface. La mise en page,
  les curseurs (`<input type="range">`, premier usage dans le jeu) et la
  manette n'ont pas été vus. **À jouer par le dev avant de compter cette
  brique comme faite.**

### 2026-12-22 — briques 10 et 11 : yeux, peau, population

- **Yeux** : texture générée (`gen_eye_texture.py`), UV projetés de face à
  la cuisson, masque de teinte par l'alpha (`uMeshInfo.y`) pour ne teinter
  que l'iris. `vksmoke` passe.
- **Cheveux** : rien. La géométrie d'aide de MakeHuman est l'enveloppe des
  cheveux longs, visage compris ; essayée, retirée.
- **Variation** : `AppearanceForm.variation` et `world::varyDraft`, graine
  tirée du GUID de la référence placée. Le genre est bimodal. Sept
  villageois alignés : sept corps distincts.
- **Mesuré sur M1** (Release, village) : +2,7 ms GPU pour huit personnages
  de plus dans une image à 45 ms, dans le bruit de la mesure ; `npcs`
  0,37 ms CPU. Environ 1,3 Mo de tampons par personnage.

### 2026-12-22 — revue des différés

| Différé | Décision proposée |
|---|---|
| Écran du créateur jamais joué | **À faire en premier** par le dev |
| Revue des extrêmes, subdivision | Au banc, par le dev |
| Cibles de corps (§3.7) | Sculpture par le dev ; le chemin est prêt |
| Barbes, coiffures d'époque | Contenu à produire ; le chemin (pièce ajustée + un enregistrement) est prêt |
| Carnation réglable en continu | Aujourd'hui : choix d'une peau et teinte multipliée. Un mélange de deux peaux par curseur demande un shader à deux textures : à planifier |
| Peaux en PNG 2048² non compressées | Les cuire en `.mtex` BC7 ; ~22 Mo de mémoire GPU par peau utilisée aujourd'hui |
| Bords des cheveux | Découpe dure aujourd'hui. Piste : cœur opaque puis frange en fondu, cartes triées de l'intérieur vers l'extérieur par le cooker (Scheuermann) ; deux à trois dessins des cheveux |
| Ombres portées du soleil sur les personnages | Le chemin skinné ne les reçoit pas, comme les objets posés : sujet de rendu à part, à traiter avec son contrat (cascades, coût) |
| Carte de normales et de détail de la peau | Contenu ; le shader n'en lit pas |
| Sélecteur de couleur libre dans l'écran | L'écran propose 9 couleurs de cheveux ; le banc a un sélecteur libre |
| Clip Mixamo réel | Dès qu'un clip est disponible |
| Sélecteur de presets dans le créateur | Planifier après le tour du dev |
| Tampons partagés entre PNJ identiques | Abandonner tant que la variation est active (chaque corps est unique) |
| Mesh allégé à distance | Planifier si le coût par personnage gêne dans un village plein |
| Chargement en tâche de fond | Abandonner : 17 ms une fois par session |
| 102 cibles d'expression | Chantier expressions faciales |
| Suite de tests complète (Release) | Avant un push |

### 2026-12-22 — peau, yeux, sourcils, cils, cheveux

Demande du dev après la première passe : que faire pour les cheveux, les
textures de peau et la couleur des yeux. Réponse : le pack « system assets »
de MakeHuman (280 Mo, chaque fichier texte porte sa mention CC0, vérifiée
par le script) fournit les trois, et tout passe par un seul mécanisme.

- **Pièces ajustées** : `engine/character/FittedPart` lit le format
  `.mhclo` de MakeHuman — chaque sommet lié à trois sommets de la base, plus
  un décalage mis à l'échelle par l'envergure de la tête. `bakeCharacter`
  place chaque pièce sur la base déformée, lui donne les poids d'os des
  sommets auxquels elle est liée, et l'ajoute au mesh comme une section.
  Format cuit `.mfit`, `cooker cook-fitted`. **C'est le socle du chantier
  vêtements** : un vêtement est une pièce ajustée de plus (les sommets à
  masquer, `delete_verts`, sont déjà lus et conservés, pas encore appliqués).
- **Données** : `CharacterPartForm` (cheveux, sourcils, cils, globes) et
  `CharacterMaterialForm` (peaux, couleurs d'yeux), enfants de la base ;
  `AppearanceForm` gagne `skin`, `eyes`, `hair`, `eyebrows`, `eyelashes`.
  Plugin généré `character-wear.toml` : 56 enregistrements, 82 fichiers.
- **Choix par défaut** : une apparence qui ne nomme pas de peau reçoit celle
  qui convient à ses curseurs (genre d'abord, puis morphologie, puis âge le
  plus proche). Yeux bruns, premiers sourcils et cils, pas de cheveux.
- **Rendu** : découpe alpha (`uMeshInfo.z`) et double face (`uMeshInfo.w`,
  second pipeline sans culling) sur le chemin skinné. Les textures de
  cheveux sont peintes presque noires : la teinte est multipliée avec un
  gain. `vksmoke` passe.
- **Variation** : chaque villageois tire aussi une coiffure (ou aucune), une
  couleur d'yeux, des sourcils et une couleur de cheveux, après les tirages
  des curseurs pour ne pas les déplacer.
- **Banc et écran** : `chargen wear <slot> <n>`, listes déroulantes dans le
  banc ; dans l'écran, cinq lignes à flèches et neuf couleurs de cheveux
  (toujours non vu, comme le reste de l'écran).
- **Vu en capture** : visage de près (peau, yeux verts, sourcils, cils,
  cheveux longs teintés), buste, rangée de sept villageois tous différents.
- **Mesuré sur M1**, même point de vue avec et sans : sept personnages
  complets de plus coûtent 2,5 à 5 ms GPU dans une image à 61-64 ms.
- **Retiré** : mon œil procédural reste seulement comme repli quand la
  pièce « yeux » manque.
- **Taille** : `game/data/base/characters/` fait 143 Mo (hors dépôt), dont
  ~80 Mo de peaux en PNG.
- **Limites vues** : coiffures contemporaines et en plaques ; arêtes dures
  aux bords des cheveux (découpe sans fondu) ; une capture a montré du blanc
  à la bouche avec une peau foncée (dents ou texture), à revoir de près.
- Tests : 23 cas dans `CharacterTest.cpp` ; suite rapide verte.

### 2026-12-22 — shaders de peau, de cheveux et d'yeux

Référence de rendu donnée par le dev : les extensions de Community Shaders
(Skyrim). Lues pour comprendre, pas pour copier : leurs shaders de peau, de
cheveux et de sous-surface sont en **GPL-3** (vérifié dans le dépôt). Tout
est écrit ici depuis les publications d'origine.

**Ce qu'ils font** : sous-surface par flou en espace écran (3 à 4 passes
plein écran, masque de peau, profondeur, normales) ; peau à spéculaire à
deux lobes dans le shader du matériau ; cheveux à deux reflets décalés ou
approximation de Marschner, avec tangentes de sommet et carte de décalage.

**Ce qui est fait** — `shaders/character_light.glsl`, `skinned.frag`, une
seule passe, aucun rendu plein écran en plus :

| Matière | Modèle | Source |
|---|---|---|
| Peau | Diffus qui déborde la limite ombre/lumière, le rouge le plus loin, d'autant plus que la surface est courbe | Penner, peau pré-intégrée (forme analytique maison, pas de LUT) |
| Peau | Spéculaire GGX à deux lobes (rugosité 0,52 et 0,30, F0 0,028), atténué dans les creux | d'Eon et Luebke ; valeurs usuelles |
| Peau | Lumière traversante sur les parties fines, à contre-jour | Barré-Brisebois et Bouchard |
| Cheveux, sourcils | Deux reflets le long des mèches : celui de la lumière vers la pointe, celui de la couleur du cheveu vers la racine ; diffus adouci | Scheuermann, d'après Kajiya et Kay |
| Yeux, dents, langue | Un reflet net (film humide) | GGX, rugosité 0,12 |

- **Courbure** : calculée par sommet à la cuisson du personnage
  (`baseCurvature`, vitesse à laquelle la normale tourne le long des
  arêtes, lissée une fois), rangée dans le premier canal de la couleur de
  sommet. Elle sert aussi d'épaisseur : oreilles, narines et doigts sont là
  où la surface se courbe le plus. La cuisson passe de 0,6 à 0,9 ms.
- **Direction des mèches** : tirée des dérivées écran des UV (Schüler),
  sans tangentes de sommet ; les mèches sont supposées suivre l'axe V de la
  texture. Le grain des reflets vient de la luminance de la texture.
- **Matière par partie** : `SkinnedPart::material`, passé par
  `uMeshInfo2.x`. Une partie sans matière se rend comme avant.
- **Mode stylisé** : ces modèles ne s'appliquent qu'en éclairage classique
  (`tuning.stylized` faux, le défaut) ; en stylisé, le rendu d'avant.

**Contrat d'éclairage** (rien ne bouge ailleurs) :
- GI (Radiance Cascades, GI écran) et lumières locales : lues comme avant,
  appliquées en diffus simple à la peau comme au reste. Pas de débordement
  rouge ni de spéculaire sur elles : seul le soleil a ces termes.
- Froxels, brume : inchangés (`applyFog`).
- Ombres : inchangées. Le chemin skinné ne reçoit toujours pas les ombres
  portées des cascades, seulement l'ombre lointaine du terrain ; les termes
  nouveaux sont multipliés par elle.
- Injection GI des personnages : inchangée.

**Vu en capture** : visage de face et de trois quarts sous le soleil de
15 h. **Mesuré sur M1**, même point de vue : 62,7 ms sans sept villageois,
67 avec — le même écart qu'avant les shaders.

**À régler à l'œil par le dev** (constantes marquées `hand-tuned` dans
`character_light.glsl`) : portée du débordement rouge, force des deux
reflets des cheveux, sensibilité de la courbure (10 % des sommets
saturent à 1 : doigts, détails du visage).

**Non fait** : spéculaire et débordement sous les lumières locales
(torches, feux) ; bords de cheveux en fondu ; flou de sous-surface en
espace écran (écarté : seule option qui coûte des passes sur M1, et sans
carte de normales il y a peu de détail à adoucir).

### 2026-12-23 — corps du joueur en première personne, épée animée

Demande du dev : brancher une animation d'attaque d'épée à la première
personne. Décision du dev : **l'animation fait autorité** sur la lame.

- **`game/scenes/PlayerBody`** : le corps du créateur (ou l'apparence par
  défaut), dont on dessine les avant-bras, les mains, le bassin et les
  jambes. Buste, cou et tête sont retirés : la caméra est dedans. Il joue
  les clips des PNJ, retargetés.
- **L'épée est dans la main animée**, et **le test de touche du joueur suit
  cette lame** (`PlayerContext::weaponSocket`), comme pour les PNJ. Sans
  base de personnage sur la machine, l'ancienne trajectoire simulée reste.
- **Les temps de l'arme restent l'horloge du combat** : le clip est calé
  dessus. L'armement du clip couvre l'armement de l'arme, son passage le
  plus rapide (cherché par la vitesse de la pointe) couvre la fenêtre de
  frappe, le reste la récupération.
- **Les bras suivent le regard** en pivotant autour de l'œil ; le bas du
  corps reste droit. Pencher le torse amenait le dos dans le champ.
- **Port de l'arme** : `carryRaise` et `carryForward`, réglables en console
  (`fp carry <degrés> [mètres]`). Les clips tiennent l'épée bas et en
  arrière ; il faut l'amener devant l'œil.
- **Repère de la main** : `anim::retargetSourceFrame`. Les articulations du
  corps cuit ont leurs axes alignés sur le modèle ; un accessoire réglé
  pour la main du squelette d'origine a besoin de retrouver ce repère.
  **Corrige aussi l'épée des PNJ au corps MakeHuman**, qui était mal
  orientée depuis la brique 5 sans que je l'aie vu.
- **Console** : `fp aim <lacet> <tangage>`, `fp attack`, `fp carry`,
  `fp clip idle|attack|block <NomDuClip>` pour essayer un clip en direct.
- **Données** : `PlayerSwordIdle`, `PlayerSwordAttack`, `PlayerSwordBlock`
  (`adventure.toml`).

**Constat, partagé par le dev : le problème vient des animations.** Les
clips Quaternius sont posés pour être vus de l'extérieur : garde de profil,
main d'épée derrière la hanche (mesuré : 0,5 m derrière l'œil). Aucun
décalage n'en fait une belle vue subjective. Essayés en capture :
`Sword_Regular_A`, `Sword_Attack`, `Sword_Regular_B`, `Sword_Regular_C`,
`Sword_Dash`. `Sword_Regular_C` est le plus lisible.

**Animations faites pour la vue subjective, cherchées le 23/12** : un seul
pack CC0 trouvé (« LowPoly Animated Sword », OpenGameArt, 12 animations),
en `.blend` uniquement — Blender n'est pas installé sur la machine de
travail ; un pack payant (Exouch, 14 $, plus de 60 animations) ; rien de
gratuit, CC0, en glTF et avec des coups d'épée.

**Limites** : l'ombre du joueur est celle des avant-bras et des jambes
(pas de mesh d'ombre séparé) ; pas de cinématique inverse, donc la main
gauche ne tient pas l'épée ; les mains nues et l'arc gardent leur rendu
d'avant ; rien de tout cela n'a été joué, seulement vu en capture.

### 2026-12-23 — les fichiers cuits entrent dans le dépôt

Décision du dev : il garde les ressources sur ses deux machines de
développement, donc `game/data/base/characters/` (143 Mo : paquets de
morphs, pièces ajustées, peaux, cheveux, yeux) est commité tel quel et
sort du `.gitignore`. Le script reste l'outil pour tout régénérer. À
faire plus tard : cuire les peaux et les cheveux (106 Mo de PNG) au format
compressé du moteur, ce qui allégera aussi la mémoire GPU.

### 2026-12-23 — première personne : bugs, IK des bras, clips par arme

Relecture du code à la reprise, puis plan approuvé par le dev. Le pack
Unreal acheté est fait pour la première personne ; ce qui suit ne l'attend
pas.

**Bugs corrigés** :
- La lame qui touche chez les PNJ n'était pas celle affichée : le repère de
  main manquait dans le test. Une seule définition, `npcWeaponSocket`.
- Poings et arc suivaient la main animée au repos. Le corps ne rend une lame
  que pour une arme de mêlée qu'il anime ; sinon l'ancien trajet simulé.
- Le repère de l'arme dépendait du premier clip chargé. Il vient de
  `CharacterBaseForm.gripRig`. L'arme est posée au centre du poing fermé
  (mesuré sur la garde Quaternius), plus au poignet : change aussi les PNJ.
- Créateur : RmlUi émet `change` quand c'est le modèle qui déplace un
  curseur, avec des valeurs transitoires fausses (vu dans le journal : une
  vingtaine à l'ouverture). `UiSystem` ne transmet `change` que pendant une
  saisie du joueur. Vérifié par clics simulés ; **annuler et l'asymétrie
  restent à jouer**.
- À 60 ms par image, une frappe n'avait que 3 ou 4 échantillons : le test
  balaye la lame entre deux images (`advanceBlade`, `sweepHitsActor`).

**Bras** : `engine/anim/TwoBoneIk`. Un clip donne ses rotations et le trajet
de ses mains vu de son œil (`anim::jointPath`) ; les bras sont pliés pour y
amener les mains de ce corps. Le buste, non dessiné, reste au repos face à
la vue. `carryForward` (0,75 m) disparaît : allonge mesurée 1,4 m, contre
2,3 m avant et 1,45 m pour le trajet simulé.

**Paume** : `Retarget` aligne la main sur ses phalanges, torsion comprise.

**Données** : `FirstPersonAnimForm`, `FirstPersonAttackForm` (coups
enchaînés), `WeaponForm.firstPersonAnims`. `strikeView` existe parce que le
relevé qui amène la garde Quaternius dans le champ faisait passer la frappe
au-dessus des têtes.

**Mesuré** (M1, Release) : `PlayerBody::update` 0,03 ms ; 8 637 sommets
envoyés au lieu du corps entier.

**Vu en capture et au journal** : garde, frappes, arc, poings ; un bandit
touche et est touché, une fois par coup. Rien n'a été joué à la main.

**Pack Unreal, à faire** : exporter UN clip avec
`tools/scripts/unreal_export_anims.py` sur la machine où Unreal est installé
(la partie Unreal du script n'a jamais tourné : noms d'options lus dans la
documentation 5.8), le lire avec `describe`, puis écrire la table du
squelette et `mods/first-person-pack.toml` (ignoré par git jusqu'à lecture
de la licence).

**Relevé, non corrigé** : un bandit prêt à frapper, entre sa portée
d'attaque et sa portée préférée, tourne sans fin autour d'un joueur immobile
(`chooseCombatMove`).

| Différé | Décision proposée |
|---|---|
| Ombres du soleil reçues par les personnages | Prochaine brique de rendu, avec son contrat (cascades, coût) |
| Peaux et cheveux en `.mtex` | Planifier : 106 Mo de PNG, 22 Mo GPU par peau |
| Ombre complète du joueur | Planifier avec les ombres reçues |
| Main gauche sur la poignée (`leftHandGrip`) | Codé, à régler avec la première arme à deux mains ou le pack |
| Bords des cheveux | Inchangé (revue du 22/12) |

### 2026-12-23 — nouvelle épée

Demande du dev : un modèle d'acier, d'aspect dangereux, plus long.
`makeSwordMesh` : lame de 1,10 m (0,90 avant) à deux tranchants affûtés,
gouttière puis arête, pointe effilée ; garde de fer aux pointes relevées,
fusée de cuir cordé, pommeau à facettes. Reflet métallique :
`docs/RENDERING.md`, « Metal ». `WeaponForm.bladeLength` vaut 1,10 par
défaut, comme le modèle par défaut (un test tient les deux ensemble) :
toutes les épées sans modèle propre, celles des PNJ comprises, **portent
plus loin** (0,24 m de plus, `hitTolerance` inclus).

### 2026-12-23 — trois clips faits maison : garde, taille à gauche, revers

Accord du dev : animations écrites ici pour la vue subjective, l'animation
gardant l'autorité sur la lame.

- **`tools/scripts/gen_first_person_anims.py`** écrit `fp_sword.glb` (mêmes
  octets à chaque passage), lu comme n'importe quel pack. Une clé dit où est
  le poing, où regarde la paume, l'ouverture entre l'avant-bras et la lame,
  où penche le coude : la lame découle du bras, donc pas de poignet
  impossible (49° de flexion au plus). `--report` donne trajet et vitesse.
- **`fp_eye`** : une articulation de ce nom dit d'où le clip est vu ; il est
  montré tel quel. Les réglages de vue ne servent plus qu'au blocage et au
  coup chargé, encore en Quaternius.
- **Tranchant** : mesuré sur les coups Quaternius, la main mène du côté des
  phalanges et la lame penche de 30° vers elles. L'épée présentait son plat :
  modèle tourné (PNJ compris), inclinaison dans `gripTurn` (joueur seul).
- **Fenêtre de frappe** : la fin du trajet, jusqu'à la pose de fermeture,
  n'était pas testée à basse fréquence d'image. Corrigé pour le joueur et
  les PNJ.
- Retargeting à 60 clés par seconde (30 avant) : la pointe dépasse 15 m/s.
- `fp hold <coup> <secondes>` fige un instant.

**Vérifié** : images figées des deux coups ; deux combats scriptés, chaque
coup touche une fois. **Le mouvement n'a été jugé que sur images fixes et
sur vitesses** : le rythme et le poids sont à juger en jeu par le dev.

**Suite proposée** : blocage, coup chargé, coup vertical, estoc, dégainer.

### 2026-12-23 — enchaînement des attaques, et les 12 principes

Retour du dev : à clics répétés, la seconde attaque légère bugue ; il faut
préparation, exécution engagée, et une fin qu'un nouveau clic interrompt
pour enchaîner.

**Causes** : un clic encore enfoncé à la fin de l'armé passait en charge et
montrait le clip lourd ; le fondu figeait la pose quittée ; les clics de la
fin du coup étaient perdus.

**Règle, dans la simulation** (`MeleeSwing`, testée) : `Windup` et `Active`
engagés ; `Recovery` ouverte après `WeaponForm.swingChain` (0,1 s, le temps du
dépassement) ; `chainSwing` reprend en `Windup` avec `combo + 1` ; une fin
jouée entière remet la chaîne au premier coup. Un clic donné moins de
`attackBufferSeconds` (0,12 s) trop tôt est gardé. Seul le bouton tenu depuis
le clic de départ charge un coup. Les PNJ n'enchaînent pas.

**Transitions** : `engine/anim/Inertialize` remplace le fondu. L'écart de pose
s'éteint sur le nouveau clip en gardant sa vitesse : le geste coupé file au
lieu de s'arrêter.

**Armés d'enchaînement** : un armé calculé faisait filer la pointe à 50 m/s,
plus vite que le coup. Deux clips les écrivent (`…_Chain`), la lame passant
par-dessus la main ; pointe à 19 m/s au plus dans l'armé, 23 à 33 au coup.

| Principe | Sur l'attaque légère |
|---|---|
| Anticipation | Petit contre-mouvement, puis armé ; la fin d'un coup sert d'armé au suivant |
| Mise en scène | Main et garde en vue, impact au milieu de l'écran |
| Pose à pose | Huit à dix poses clés par coup ; la respiration de la garde aussi |
| Continuité, chevauchement | `DRAG` : coude en avance, poing, paume, lame en retard, bras libre en dernier ; dépassement avant le retour |
| Ralentis | Points serrés à l'armé et en fin, écartés à l'impact |
| Arcs | Pointe et poing en arcs, les deux coups dessinent un huit |
| Action secondaire | Main libre qui vise, puis part en arrière |
| Rythme | 0,25 s, 0,20 s, 0,52 s interruptible |
| Exagération | Armé plus haut, coup de fouet du poignet, fin plus basse |
| Dessin en volume | Longueurs de bras tenues, poignet plié de 51° au plus |
| Attrait | Deux coups différents, main retournée entre les deux |
| Écrasement, étirement | **Non traité** : une lame ne s'étire pas ; l'équivalent est une traînée de vitesse |

**Vérifié** : clics toutes les 0,09 s, trace image par image ; combat
scripté. Rythme et poids à juger en jeu par le dev. **Idées** : traînée de
lame, bref arrêt à l'impact, léger mouvement de caméra.

### 2026-12-23 — du poids : arrêt à l'impact, traînée, caméra, fin plus longue

Demande du dev.

- **Fin du coup** : la lame passe hors du cadre et y reste suspendue avant un
  retour lent. Pointe à 1,25 m à gauche (0,86 avant) et 1,29 m à droite (0,49
  avant) ; la main reste au bord du cadre. Fin de 0,64 s, ouverte à
  l'enchaînement après 0,13 s (épée rouillée).
- **Arrêt à l'impact** : `MeleeSwing::hitStop`, dans la simulation, posé par
  `WeaponForm.hitStop` (0,07 s) sur le coup du joueur et sur celui qui le
  prend. Plusieurs cibles ne s'ajoutent pas. Les coups des PNJ n'en ont pas.
- **Traînée** : `docs/RENDERING.md`, « Blade trail ».
- **Caméra** : animée par le clip (articulation `fp_eye`, 2,3° au plus) et
  appliquée à la copie de la caméra donnée au rendu ; ni la visée ni la touche
  ne bougent. `Camera3D` gagne un roulis, nul partout ailleurs.

**Trouvé en chemin** : la traînée se décollait de l'épée en mouvement. Elle
était juste ; l'épée et les personnages étaient dessinés avec les matrices de
l'image suivante (écrites en pleine passe). Corrigé dans `WorldRenderer`,
voir `docs/RENDERING.md`. Mesuré au même point de vue : 37,5 ms GPU contre
36,9 avant, dans le bruit.

**Limite** : le corps est posé après le test de touche. L'arrêt fige donc
l'image qui suit le contact ; vers 15 images par seconde, la lame s'arrête un
peu après la cible.

### 2026-12-23 — la main et l'épée ne tremblent plus

Signalé par le dev, immobile comme en marche. Deux causes : le corps était
posé avant que le joueur et la caméra ne bougent (une image de retard, que
l'ancienne course du rendu compensait en partie), et loin de l'origine les
positions perdent leur demi-millimètre. Voir `docs/RENDERING.md`, « held
before the eye ». La lame lue par le test de touche est la même pose.

### 2026-12-23 — marche, footing, course : allures mélangées et calques

Demande du dev, avec une question : garder la machine à états, ou passer à un
système procédural et de mélange comme GASPALS (Unreal) ?

**Position retenue** (à confirmer par le dev) : la machine à états reste pour
les états francs (assis, à terre, mort, attaque) ; le déplacement devient UN
état mélangé ; les calques et le procédural viennent par-dessus. De GASPALS
on prend l'idée des calques par partie du corps, héritée d'ALS, pas le
« motion matching » : il choisit ses images dans une base de clips capturés
que nous n'avons pas, et le contenu est réservé à Unreal
(docs.polygonhive.com/gaspals, page « credits »).

- **État mélangé** : `AnimGaitForm`, `anim::GraphGait`. Les deux allures qui
  encadrent la vitesse, calées sur le même pas (`gaitPhase` : le pied gauche
  mène à 6 % du cycle en marche, 90 % en footing), à la cadence qui garde le
  pied au sol. PNJ et joueur. Vitesses mesurées sur les clips : 0,98, 5,5 et
  8,5 m/s ; les anciennes (1,5 et 4,0) faisaient glisser les pieds d'environ
  35 %. Mesuré maintenant : 5 à 13 % de 1 à 10 m/s (test).
- **Calques** (`anim::layerPose`) : la base du joueur est le graphe des
  personnages ; l'arme couvre le corps depuis la taille, orientée par rapport
  au corps et non au bassin (`layerPoseUpright`), sinon la foulée fausse
  l'angle de la lame, donc la touche.
- **Procédural** : les jambes tournent vers la direction du pas, à reculons
  au-delà de 106° ; le balancement des bras passe dans les mains (20 % pour
  l'arme, 70 % pour la main libre), presque coupé pendant un coup.
- `fp move <droite> <devant> [course]` fait marcher sans clavier.

### 2026-12-23 — pieds sur le relief, saut, accroupi, retard de l'arme

- **Pieds** (`anim::FootPlanter`, headless ; `game/scenes/FootGround` lance
  les rayons) : chaque pied suit le sol sous lui, le bassin descend jusqu'où
  le pied le plus bas l'exige, la semelle se couche sur la pente. PNJ et
  joueur ; un état le demande par `planted`. PNJ : jusqu'à 18 m, en fondu.
- **Joueur** : son corps se tient maintenant sur le vrai sol, sous l'œil de sa
  posture (`stanceEyeHeight`). Avant, il pendait de la caméra, pieds 15 cm
  trop haut debout et sous terre accroupi.
- **Accroupi** : deux états de plus, la caméra descend en 0,22 s au lieu de
  sauter. Le clip rampe à 0,78 m/s pour une marche furtive de 3 m/s :
  `AnimGaitForm.stride` allonge le pas (x 1,9) plutôt que d'affoler la cadence.
- **Saut** : départ, chute, réception, sur les paramètres `jump` et `air` ;
  la vue fléchit à la réception (`landingDip`). Un fondu ne s'interrompt pas :
  passer à la chute juste avant le sol retardait la réception de 0,3 s, d'où
  le seuil tardif (1,6 s en l'air).
- **Arme en retard sur le regard** (`lookLag`) : un ressort peu amorti, 5° au
  plus à 200°/s, presque coupé pendant un coup.
- Mesures (M1) : corps du joueur 0,06 ms, pieds d'un PNJ 0,023 ms, main
  immobile à moins de 0,1 mm d'une image à l'autre.

**Pas fait** : PNJ qui sautent ou s'accroupissent, pas de côté animés, départs
et arrêts, bruit de pas du joueur calé sur ses pieds (il suit la distance).

### 2026-12-23 — le corps entier sous le regard

Retour du dev : en se penchant, on voyait au travers des jambes. La cause
n'était pas l'angle : seuls les bras et les jambes étaient dessinés, donc des
tubes ouverts. Limiter l'angle n'aurait rien réglé accroupi (visible à 65°).

- **Un maillage continu, sans la tête**, le cou refermé (`closeNeck`). Rien
  n'est plus dessiné en morceaux ; l'arc et ses flèches gardent donc les bras.
- **Le tronc est celui du graphe de base, pendu sous l'œil**
  (`hangFromEye`, `FootPlanter::Stance::rise`) : la tête de la pose va où est
  la caméra, les genoux font la différence jusqu'au sol.
- **Les bras restent aux épaules** et portent la main où le clip la met devant
  l'œil ; avant, tout le haut du corps tournait avec le regard. Une main hors
  d'atteinte tire son épaule à elle (`loosenLimb`), la lame reste donc exacte.
- **Vers le bas, l'arme ne suit le regard que jusqu'à 55°** (`followedPitch`) :
  au-delà, la main entrerait dans le ventre. Le regard, lui, va à 89°.

### 2026-12-23 — l'œil tourne autour de la nuque

Retour du dev : corps entier, mais on voyait le moignon du cou en baissant la
tête. La caméra pivotait sur place, juste au-dessus.

- **Arc** (`headArc`, 0,16 m) : l'œil avance et descend quand on baisse la
  tête, recule quand on la lève. C'est la caméra du jeu qui bouge, donc la
  visée et l'image restent une ; l'arme suit l'œil (`Frame::headShift`).
- **Corps rapproché** de la caméra (`kBodyBack`, 0,16 -> 0,10 m).
- **Corps à la taille de l'œil** : la caméra est à 1,70 m pour tout le monde,
  un petit personnage pendait 40 cm dessous. Son corps vu de l'intérieur est
  mis à l'échelle ; sa carrure reste la sienne, et l'allonge du joueur ne
  dépend plus de sa taille.
- Mesuré sur tous les angles, le bord du cou reste à 15° au moins hors de
  l'image pour les gabarits extrêmes du créateur (10 cm d'arc ne suffisent pas).

### 2026-12-23 — le coup lourd, fait pour l'œil

Retour du dev : un coup bizarre après l'attaque puissante. La simulation n'en
donnait qu'un ; c'était le retour du clip Quaternius (`Sword_Attack`, posé
pour être vu de dehors), dont la pointe retraversait toute la vue en 0,2 s.
Pendant la charge, la main passait aussi derrière l'œil.

- `FP_Sword_Heavy`, dans `gen_first_person_anims.py` : épée levée au-dessus de
  la tête, coup droit de haut en bas, la lame pèse devant puis remonte par où
  elle est venue. **Règle retenue : un retour qui traverse la vue se lit
  comme un second coup.**
- La fin de l'élan se joue pendant la charge (`kChargeDraw`) : la lame recule
  au lieu de rester figée, et un coup lâché tôt part de là où elle en est.
- `fp heavy` charge et lâche le coup sans la souris.

Seule la garde levée vient encore d'un clip fait pour la vue extérieure.

**Repris le même jour** : trop lent, et pas assez bas. La lame passait la
moitié de la fenêtre de frappe à démarrer et s'arrêtait 0,6 m sous l'œil.

- Le coup reprend la diagonale du clip Quaternius : de l'épaule droite
  jusqu'à côté du pied gauche (pointe 1,36 m sous l'œil), au centre de la vue
  0,08 s après le lâcher, à 42 m/s (23 pour un coup léger).
- Il remonte par la gauche en 0,4 s, cinq fois moins vite qu'il n'est tombé.
  Lame en bas, elle est hors de l'image 0,3 s ; la tête plonge avec elle.
- **Main gauche à l'envers** dans tous les clips du script : les deux mains du
  squelette UAL sont en miroir, la paume gauche est sur +x et la droite sur -x.
