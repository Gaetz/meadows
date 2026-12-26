# PERSONNAGES — corps, visages, animation et première personne

> Référence courante. À lire avant de toucher `engine/character/`,
> `engine/anim/`, `world/scene/CharacterBridge`, `game/CharacterLibrary`,
> `game/scenes/PlayerBody`, `FootGround`, `CharacterBench`, `ChargenScreen`,
> `AppearanceForm`, la cuisson des personnages ou
> `tools/scripts/gen_first_person_anims.py`.
>
> Deux moitiés : **le personnage** (§1 à §7 : un mesh de base morphé, cuit sur
> le CPU) et **son mouvement** (§8 à §10 : graphe d'animation, pieds, corps du
> joueur vu de ses yeux, clips faits maison). Chantier **ouvert** ; ce qui reste
> est au §11.
>
> Doc moddeur : `userdoc/characters.md`. Rendu : `docs/RENDERING.md`.
> Combat : `docs/STATS.md`. Journal complet :
> `docs/archive/PERSONNAGES-JOURNAL.md`.

## 1. Décisions

| Décision du dev | Pourquoi |
|---|---|
| **Rendu réaliste**, base **MakeHuman / MPFB2** (CC0), mesh d'origine sans subdivision | corps et visages crédibles sans artiste ; on densifie si les curseurs extrêmes le demandent |
| **Un seul mesh pour tous les corps**, joueur et PNJ ; la forme vient des morphs | un seul jeu d'animations, de peaux et de pièces |
| **Âge borné à l'adulte** : les cibles « bébé » et « enfant » ne sont pas cuites | — |
| Détail poussé dans le créateur, visage et corps | les joueurs y passent des heures |
| Apparence du joueur = `AppearanceForm` dans la couche de sauvegarde | même format que les PNJ et les presets, aucun système de plus |
| **Retargeting général**, pas une correction pour un pack | on prendra des animations de plusieurs sources |
| **L'animation fait autorité sur la lame** : l'épée est dans la main animée, et c'est elle qui touche, joueur et PNJ | la lame qui frappe est celle qu'on voit |
| La machine à états reste pour les états francs ; le déplacement est UN état mélangé ; calques et procédural par-dessus | le « motion matching » demande une base de clips capturés que nous n'avons pas |
| **Clips faits maison** pour la vue subjective | les packs gratuits sont posés pour être vus de l'extérieur |

Choix techniques :
- **Proportions par morphs, jamais par échelle d'os** : le squelette au repos
  est recalculé pour chaque personnage.
- **Morphs additionnés une fois, sur le CPU** : 0,9 ms par personnage en
  Release. On recuit à chaque mouvement de curseur, sans mise à jour partielle
  ni tâche de fond.
- **Rig à os de poitrine** (55 os) dès le départ, pour ne pas changer de
  squelette le jour du mouvement secondaire.

## 2. Périmètre : ce qui est préparé sans être fait

| Suite | Déjà en place |
|---|---|
| Vêtements et armures ajustés | un vêtement est une pièce ajustée de plus (`FittedPart`) ; les sommets à masquer sont lus (`hidden`), **pas encore appliqués** |
| Expressions, synchro labiale | 102 cibles d'expression dans les sources, non cuites |
| Mouvement secondaire | os de poitrine présents et pondérés |

Écartés : sculpture sommet par sommet, calques par copies de mesh, assets tirés
des mods Skyrim (dérivés de Bethesda, aucun n'est réutilisable).

## 3. Architecture

```
assets-src/characters ─cooker─▶ .mchar (base) + .mmorph (cibles) + .mfit (pièces)
                                              │
AppearanceForm + AppearanceMorphForm ─▶ world::lookOf ─▶ CharacterLibrary::bake
   (CharacterDraft, CharacterBridge)                        │
                          mesh skinné ordinaire + squelette propre au personnage
```

`engine/character/` est headless, à paramètres plats.

### 3.1 Sources

- MPFB2, à une révision fixée dans `tools/scripts/fetch_character_assets.py`,
  qui vérifie la licence CC0 et refuse de continuer si elle change. Le pack
  « system assets » de MakeHuman donne peaux, yeux, sourcils, cils, cheveux.
- Sources hors dépôt (`assets-src/characters`). **Les fichiers cuits sont dans
  le dépôt** (`game/data/base/characters/`, 143 Mo) : git synchronise les
  machines du dev. `--cook` les refait à l'identique.
- Contenu : 336 cibles macro, 592 de détail, soit **245 curseurs**
  (`character-sliders.toml`, généré : 234 de détail, 8 macro, 3 axes de
  morphologie). Le visage est bien couvert ; **le corps l'est mal** (8 réglages
  de poitrine, 1 de fessier) : voir §3.7.

### 3.3 Cuisson d'un personnage

`character::bakeCharacter` (`engine/character/CharacterBake`) :

1. **Poids** : les axes macro partagent 1 entre leurs deux extrémités ; une
   cible macro vaut le produit de ses composantes, une cible de détail son
   curseur.
2. **Positions** : base + Σ poids × delta, géométrie d'aide et cubes
   d'articulation compris.
3. **Squelette** : chaque articulation au centre de son cube. **Toutes reposent
   avec la rotation identité** : deux personnages ne diffèrent que par leurs
   décalages, donc un clip adapté une fois vaut pour tous.
4. **Normales** sur les sommets de base, continues à travers les coutures d'UV ;
   **courbure** par sommet, que le shader de peau lit.
5. **Pièces ajustées** (`FittedPart`, format `.mhclo`) : chaque sommet lié à
   trois sommets de la base ; elles suivent tous les morphs et reçoivent les
   poids d'os de ce qui les porte.

Le personnage est posé sur y = 0, à l'origine, face à +z. Une cible faite pour
une autre topologie (nombre de sommets différent) est refusée.

### 3.4 Retargeting

`engine/anim/Retarget`. Les rotations passent en espace MODÈLE, où les axes
d'une articulation ne comptent plus ; les poses de repos sont alignées os par os
(une pose en T donne une pose en A). La main est alignée sur ses phalanges,
**torsion comprise** : ce qu'elle tient en dépend. Seul le bassin porte une
translation, remise à la hauteur de hanche (`rescaleHips`). 60 clés par
seconde : la pointe d'une épée fait un demi-mètre en un soixantième.

- Tables en données : `RetargetMapForm`, et `RetargetBoneForm` pour les
  exceptions. Par défaut, un os va sur l'os de même nom. La table qui lie le
  plus d'os d'un asset s'applique.
- Calcul une fois par clip et par base, en cache dans `CharacterLibrary`.
- **Un accessoire réglé pour la main d'un squelette source** passe par
  `retargetSourceFrame`. Le repère vient de `CharacterBaseForm.gripRig`, pas du
  premier clip chargé.
- Tables livrées : noms identiques (Quaternius, mannequins de style Unreal) et
  Mixamo — cette dernière **jamais essayée sur un vrai clip**.

### 3.5 Données

| Form | Rôle |
|---|---|
| `CharacterBaseForm` | la base cuite, ses paquets, le rig de prise |
| `MorphSliderForm`, `MorphTargetForm` | un curseur ; une cible livrée en fichier isolé |
| `CharacterPartForm`, `CharacterMaterialForm` | pièces (cheveux, sourcils, cils, globes) ; peaux et couleurs d'yeux |
| `AppearanceForm`, `AppearanceMorphForm` | une apparence et ses valeurs |
| `FirstPersonAnimForm`, `FirstPersonAttackForm` | les clips d'une arme vus des yeux du joueur, ses coups enchaînés |
| `AnimGraphForm`, `AnimStateForm`, `AnimGaitForm`, `AnimTransitionForm` | le graphe commun |

- **Joueur** : `world::playerLookRecords` écrit l'apparence sous un GUID fixe et
  un patch d'un champ de l'acteur, par `extraRecords`.
- **PNJ** : `AppearanceForm.variation` tire curseurs, coiffure, yeux et sourcils
  depuis la référence placée (`world::varyDraft`) : un villageois garde son
  visage.
- Sans peau nommée, on prend celle qui convient au genre, à la morphologie et à
  l'âge.
- **Mod** : un curseur = un fichier `.target`, un `MorphTargetForm`, un
  `MorphSliderForm` ; aucun cooker à lancer.
- Sans base cuite : PNJ dessinés par leurs meshes d'emplacement, joueur réduit à
  son épée simulée.

### 3.7 Cibles de corps à sculpter

Travail d'artiste dans Blender (MPFB2, MakeTarget), **non commencé** ; le chemin
de chargement est prêt. Une paire de cibles symétriques par ligne de curseur :

| Région | Curseurs |
|---|---|
| Poitrine | volumes haut et bas, courbes, écartement, implantation, projection, affaissement, base, rotation, sillon |
| Mamelons | aréole (diamètre, relief), longueur, épaisseur, hauteur |
| Fessier | volume, hauteur, projection, largeur, écartement, pli, forme, creux |
| Hanches, bassin | largeurs, os et creux de la hanche, inclinaison, pubis |
| Ventre | profondeurs, largeur, mollesse, abdominaux, nombril |
| Cuisses, dos, taille | intérieur, extérieur, avant, arrière ; creux lombaire, taille, flancs |
| Musculature | pectoraux, deltoïdes, biceps, quadriceps, mollets, en géométrie |

## 4. Où en sont les briques

Les commentaires du code citent ces numéros.

| # | Brique | État |
|---|---|---|
| 1-3 | import, cuisson, retargeting | faites |
| 4-5 | rendu, données, PNJ | faites ; chargement synchrone (17 ms, une fois) |
| 6 | **banc** : `CharacterBench`, un contrôleur de la scène du monde (vrai moteur, vraie lumière), bouton « Characters », console `chargen` | fait ; **revue des extrêmes à faire par le dev** |
| 7 | cibles de corps | code fait, sculpture non |
| 8 | persistance, presets (`chargen export`) | faite, vérifiée en jeu |
| 9 | **écran du créateur** : `ChargenScreen`, `chargen.rml`, avant une nouvelle partie | écrit ; **jamais joué** |
| 10 | peau, yeux, cheveux | faite (20 peaux, 9 couleurs d'yeux, 10 coiffures) |
| 11 | population | faite |
| 12 | clôture | à faire |

Console `chargen` : `open`, `close`, `screen`, `view
face|profile|bust|body|side|back`, `turn`, `animate`, `reset`, `random <graine>`,
`list [catégorie]`, `set <curseur> <valeur> [droite]`, `wear <slot> <n>`,
`tint`, `adopt`, `export <nom>`.

Piège de RmlUi : il émet `change` quand c'est le MODÈLE qui déplace un curseur,
avec des valeurs transitoires fausses. `UiSystem` ne transmet `change` que
pendant une saisie du joueur.

## 5. Risques ouverts

- Maillage trop lâche aux extrêmes : subdiviser d'un cran si la revue le demande.
- Peaux insuffisantes pour un rendu réaliste : c'est du contenu, pas du code.

## 6. Points tranchés

Âge adulte ; apparence dans la sauvegarde ; **libellés neutres pour les trois
axes de morphologie** que MakeHuman nomme par continent ; créateur rendu par le
vrai moteur ; animations en glTF seulement (un FBX se convertit hors moteur).

## 7. Shaders de peau, de cheveux et d'yeux (« Skin and hair shading »)

`character_light.glsl`, `skinned.frag` : une seule passe, écrite depuis les
publications d'origine. **Ne pas copier les shaders de Community Shaders : ils
sont en GPL-3.**

| Matière | Modèle |
|---|---|
| Peau | diffus qui déborde la limite ombre/lumière, le rouge le plus loin, d'autant plus que la surface est courbe ; deux lobes spéculaires ; lumière traversante sur les parties fines |
| Cheveux, sourcils | deux reflets décalés le long des mèches (axe V de la texture) |
| Yeux, dents, langue | un reflet net |

**Contrat d'éclairage** : ces termes répondent au SOLEIL seul ; GI et lumières
locales sont lues en diffus simple. Le soleil leur arrive comme au bâti
(`sunReach` : ombres portées, nuages, relief). En mode stylisé,
rien de cela ne s'applique. Le flou de sous-surface en espace écran est écarté :
des passes de plus sur M1 pour peu de détail.

## 8. Le mouvement, joueur et PNJ

Un seul graphe, `CharacterGraph` (`adventure.toml`), évalué par
`engine/anim/Anim`.

- **Les allures sont un état mélangé** (`AnimGaitForm`) : marche 0,98 m/s,
  footing 5,5, course 8,5. Les deux allures qui encadrent la vitesse sont calées
  sur le même pas (`gaitPhase`) et jouées à la cadence qui garde le pied au sol.
  **`speed` se MESURE sur le pied posé du clip** : une valeur devinée fait
  glisser les pieds d'un tiers.
- **On entend un pas quand un pied se pose** (`anim::footfalls`, lu sur le clip par
  `AnimBridge`), pour les PNJ comme pour le corps du joueur : chaque allure sonne deux
  fois par cycle, à sa cadence. Des `AnimEventForm` nommés « Footstep » sur un clip
  remplacent cette lecture. Sans base de personnage cuite, le joueur n'a pas de jambes :
  ses pas suivent alors la distance (`strideLength`).
- `stride` allonge le pas d'un clip trop court : le clip accroupi rampe, on
  étire le pas (1,9) plutôt que d'affoler la cadence.
- **Pieds sur le relief** (`anim::FootPlanter`, rayons lancés par
  `game::groundUnderFeet`) : chaque pied suit le sol sous lui, le bassin descend
  jusqu'où le pied le plus bas l'exige, la semelle se couche sur la pente. Un
  état le demande par `planted`. PNJ : jusqu'à 18 m, en fondu.
- **Joueur seulement** : saut, chute, réception, accroupi (paramètres `jump`,
  `air`, `crouch`). Un fondu ne s'interrompt pas : passer à la chute juste avant
  le sol retarderait la réception, d'où un seuil tardif.
- `poseNpc` est la seule évaluation de pose d'un PNJ, `npcWeaponSocket` la seule
  définition de sa lame.

### L'enchaînement des attaques (`gameplay::MeleeSwing`)

- `Windup` et `Active` sont **engagés** ; `Recovery` s'ouvre après
  `WeaponForm.swingChain` et un nouveau clic la coupe (`chainSwing`). Un clic
  donné un peu tôt est gardé (`attackBufferSeconds`, 0,12 s). Les PNJ
  n'enchaînent pas.
- Bouton TENU depuis le départ : charge, puis coup lourd.
- **Arrêt à l'impact** (`hitStop`) sur celui qui frappe et celui qui prend ; les
  coups des PNJ n'en ont pas.
- La lame est balayée d'une image à l'autre (`advanceBlade`,
  `sweepHitsActor`) : à basse fréquence, une frappe n'a que trois ou quatre
  échantillons.
- **`engine/anim/Inertialize` remplace le fondu** : un fondu fige la pose
  quittée et arrête un membre en plein geste ; ici l'écart s'éteint en gardant
  sa vitesse.

## 9. Le corps du joueur (première personne)

`game/scenes/PlayerBody` : le corps du créateur, **entier sauf la tête, le cou
refermé** (`closeNeck`). Un maillage continu, sinon on voit à travers dès qu'on
se penche.

Dans l'ordre, à chaque image :

1. **Base** : le graphe des personnages. Les jambes tournent vers la direction
   du pas, à reculons au-delà de 106° ; le buste reste face au regard.
2. **Suspendu sous l'œil** (`hangFromEye`) : la tête de la pose va où est la
   caméra ; les pieds vont au sol réel, les genoux font la différence. Le corps
   est mis à la taille de l'œil (1,70 m pour tous) : l'allonge du joueur ne
   dépend pas de sa taille.
3. **Bras** : attachés aux épaules, ils portent la main où le clip la met DEVANT
   L'ŒIL (`reach`, `TwoBoneIk`). Main hors d'atteinte : l'épaule vient à elle
   (`loosenLimb`), la lame reste exacte. Le balancement de la foulée n'atteint
   les mains qu'en partie (`weaponSway`, `freeHandSway`), presque plus pendant
   un coup.
4. **Retard sur le regard** (`lookLag`) : un ressort peu amorti.
5. **Regard vers le bas** : l'arme ne le suit que jusqu'à 55° environ
   (`followedPitch`), sinon la main entre dans le ventre.

- **L'œil tourne autour de la nuque** (`headArc`, 0,16 m) : il avance et descend
  quand on baisse la tête, sinon on voit le moignon du cou. C'est la caméra du
  jeu qui bouge : visée et image restent une.
- **À mains nues, seule la base se voit** : la touche des poings vient de la
  trajectoire simulée (`swingSocketLocal`).
- **L'arme sort et se range** (`gameplay::WeaponCarry`, `drawSeconds` et
  `sheatheSeconds` de l'arme) : rien ne se frappe, ne se pare ni ne se tire
  pendant ce temps ; un clic donné trop tôt attend. Changer d'avis repart d'où la
  main en est. L'arme n'est dessinée que dans une main qui l'a prise (événements
  `Take`, `Stow`). Pas de fourreau ni de carquois sur le corps.
- **L'estoc** finit l'enchaînement (gauche, droite, gauche, pointe) et remplace le
  premier coup d'une attaque lancée en courant. C'est le corps qui choisit le clip ;
  les temps restent ceux de l'arme.
- **La garde levée** passe sous le milieu de la vue et respire. Un coup encaissé
  (`MeleeSwing::guardHit`) joue le recul du bras.
- **L'arc** se tient à gauche (`offHand`). Bander est un clip dont la charge est
  l'horloge ; tant que la flèche est encochée, la main droite est amenée sur la
  corde, donc elle y est quel que soit le gabarit. L'arc a un maillage par cran de
  tension (`bowMeshGuid(step)`, 25 crans) : ses branches se plient de ce qu'exige
  une corde qui ne s'allonge pas. Lâcher, puis `nockSeconds` jusqu'à la flèche
  suivante ; bouton tenu, l'arc se rebande dès qu'elle est là.
- **Les temps de l'arme restent l'horloge du combat** : l'armé du clip couvre
  l'armé de l'arme, son trajet entre `HitOpen` et `HitClose` la fenêtre de
  frappe, le reste la récupération. Un clip sans ces repères est frappé là où sa
  pointe est la plus rapide.
- **Coup lourd** (`FP_Sword_Heavy`) : la fin de l'armé s'étire sur la charge (la
  lame n'est jamais immobile) ; lâché tôt, le coup part d'où il en est. Une
  diagonale de l'épaule droite au pied gauche, au milieu de la vue 0,08 s après
  le lâcher.
- **Caméra du coup** : portée par le clip (`fp_eye`), appliquée à l'image
  seule ; ni la visée ni la touche ne bougent. `attackCameraMotion`,
  `landingDip`, `bladeTrail` règlent caméra, réception et traînée.
- **Ordre de l'image** : joueur, caméra, corps, extraction, avec les matrices de
  la même image. Une image de retard fait trembler l'épée ; loin de l'origine,
  ce qui est tenu se place depuis l'œil (`docs/RENDERING.md`).
- Coût : 0,06 ms (M1).

**Données** : `WeaponForm.firstPersonAnims` nomme un `FirstPersonAnimForm` ;
sans lui, `FirstPersonOneHanded`. Un rig qui porte une articulation `fp_eye` dit
d'où il est vu et se montre tel quel ; c'est le cas de tous les clips du jeu. Les
champs `viewRaise`, `viewOffset`, `strikeView` ne servent qu'à des clips posés pour
l'extérieur. Une arme de jet sans jeu nommé prend `FirstPersonBow`. `leftHandGrip` (main gauche sur la poignée) est codé, jamais
réglé : aucune arme à deux mains.

### Console `fp`

| Commande | Effet |
|---|---|
| `fp aim <lacet> <tangage>` | tourne le regard, degrés |
| `fp attack`, `fp heavy` | un coup léger ; charge et lâche un coup lourd, ou bande et tire à l'arc |
| `fp move <droite> <devant> [course]` | marche sans clavier ; zéros pour rendre la main |
| `fp jump`, `fp sneak`, `fp turn <degrés/s>` | saut, accroupi, rotation continue |
| `fp weapon <Nom\|none>` | met une arme en main |
| `fp carry` | sort ou range l'arme |
| `fp guard <0\|1>`, `fp parry` | lève la garde ; un coup encaissé dessus |
| `fp hold <clip>\|<coup>[c] <secondes>` (idle, block, parry, heavy, thrust, draw, sheathe, pull, loose) | fige un instant du clip ; `c` = version enchaînée ; seul, relâche |
| `fp clip attack\|<clip> <Animation>` | essaie un autre clip |
| `fp view <degrés> <gauche> <haut> <avant> <part>` | règle un clip vu de l'extérieur |

## 10. Écrire un clip pour l'œil

`tools/scripts/gen_first_person_anims.py` écrit `fp_sword.glb` et `fp_bow.glb`
(`game/data/base/models/`), mêmes octets à chaque passage. **Ne jamais
retoucher le `.glb`** : il est réécrit. `--report` donne trajet et vitesses.

- **Clips d'épée** : garde, taille à gauche, à droite, estoc (`Thrust`), coup lourd,
  garde levée (`Block`), parade, dégainer, rengainer ; `_Chain` = le même coup armé
  depuis la fin du précédent. **D'arc** : `Idle`, `Pull`, `Loose`, `Draw`, `Sheathe`.
- Une clé d'arc dit où est le poing gauche, où va la flèche, comment penche l'arc, à
  quelle distance est la corde ; la main droite suit la corde, dans l'axe de son
  avant-bras. `BRACE`, `FULL_DRAW` et `ARROW_REST` sont ceux de `WeaponMeshes.hpp`.
- **Une clé dit ce que ferait un bretteur** : où est le poing, où regarde la
  paume, l'ouverture entre avant-bras et lame, où penche le coude, où est la
  main gauche, comment va la tête. La lame découle du bras : aucun poignet
  impossible.
- `DRAG` : le coude part en avance, puis poing, paume, lame, bras libre.

Les douze principes, réduits à ce qui sert un coup vu de ses propres yeux :

1. **Anticipation** : un petit contre-mouvement, puis l'armé. La fin d'un coup
   sert d'armé au suivant.
2. **Mise en scène** : l'impact passe au MILIEU de l'écran, main et garde en vue.
3. **Pose à pose** : huit à dix poses par coup ; rien n'est tout à fait immobile.
4. **Continuité** : la lame dépasse, reste suspendue, puis revient.
5. **Ralentis** : serré à l'armé et à la fin, espacé à l'impact.
6. **Arcs** : pointe et poing en arcs ; deux coups enchaînés dessinent un huit.
7. **Action secondaire** : la main libre vise, puis part en arrière.
8. **Exagération** sans tricher sur les longueurs de bras.

Leçons, chacune payée :

- **Un retour qui traverse la vue se lit comme un second coup.** La lame remonte
  par où elle est venue, nettement plus lentement qu'elle n'est tombée.
- **Un armé d'enchaînement calculé file plus vite que le coup** : il s'écrit.
- **Aucun décalage ne fait une belle vue subjective d'un clip posé pour
  l'extérieur** : la garde y tient la main derrière la hanche.
- **Les deux mains du squelette UAL sont en miroir** : la paume droite est sur
  −x, la gauche sur +x. Copier l'une sur l'autre retourne les doigts.
- **La lame penche de 30° vers les phalanges** (`GRIP_LEAN`), et `gripTurn`
  (`adventure.toml`) défait le même angle : changer l'un sans l'autre fausse la
  prise.
- `strike`, `hold` et `marks` (script) et les `AnimEventForm` (données) disent les
  mêmes moments : les changer ensemble. `FirstPersonClipsTest` vérifie les noms.
- **Un estoc se fait paume en l'air**, le coude en arrière et non en bas : l'avant-bras
  pointe alors où va la lame. Paume en bas, le poignet ne peut pas.
- **Tester un combat sur du plat** : en pente, la lame passe au-dessus de la tête de
  l'adversaire, à raison.
- **Une image figée ne juge ni le rythme ni le poids** ; la vitesse de pointe
  (`--report`) en dit plus, le jeu seul tranche.

## 11. Ce qui reste

**À jouer ou à juger par le dev**
- L'écran du créateur, jamais joué : mise en page, curseurs, manette, annuler,
  asymétrie.
- Les curseurs extrêmes au banc : la réponse décide de la subdivision.
- Rythme et poids des coups, réglages de peau et de cheveux marqués
  `hand-tuned`.

**Pour le jeu**
- Armes à deux mains : rien. Masses et gourdins finissent leur enchaînement sur un
  estoc comme les épées ; un jeu à eux serait mieux.
- Fourreau, carquois, arme au côté quand elle est rangée.
- PNJ : ni saut ni accroupi, pas d'enchaînement, pas d'arrêt à l'impact ; ils
  gardent les clips d'attaque vus de l'extérieur.
- Pas de côté animés, départs et arrêts.
- Vêtements ajustés, barbes, coiffures d'époque (celles du pack sont
  contemporaines), expressions du visage.

**Pour le rendu**
- Bords de cheveux durs ; pas de carte
  de normales ; carnation non réglable en continu.
- Peaux et cheveux en PNG (106 Mo) : à cuire en `.mtex`, environ 22 Mo de
  mémoire GPU par peau.
- Du blanc à la bouche avec une peau foncée, vu une fois : à revoir.

**Contenu à trouver ou à produire**
- Cibles de corps (§3.7).
- Un clip Mixamo réel, pour prouver sa table.
- Le pack Unreal du dev (mis de côté) : `tools/scripts/unreal_export_anims.py` n'a jamais
  tourné dans Unreal ; exporter UN clip d'abord, lire la licence avant de
  committer.
- Pas de sélecteur de presets dans le créateur, pas de version allégée au loin.
