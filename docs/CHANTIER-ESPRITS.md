# Chantier ESPRITS — un monde manipulé par les neuf esprits

> Référence courante. À lire avant de toucher `world/spirit/`,
> `engine/terrain/FireField`, `WindField` et `SpiritField`,
> `game/scenes/SpiritDirector` (et `SpiritWater`, `SpiritEarth`, `SpiritFire`,
> `SpiritWind`), `game/scenes/FireDirector` ou `game/data/base/spirits.toml`.
>
> **En pause depuis le 2026-10-05 : quatre esprits sur neuf** (Eau, Terre,
> Flamme, Vent). Ce qui reste : « Prochaines étapes », en fin de document.
>
> À côté : `docs/SPELLS.md` (le système de sortilèges, la matrice forme ×
> élément), `docs/FIRE-RENDER.md` (rendu du feu), `docs/PAYSAGE.md` (la sim
> d'eau). Doc moddeur : `userdoc/spirits.md`.
> Journal complet : `docs/archive/CHANTIER-ESPRITS-JOURNAL.md`.

## 1. Pourquoi

Donner au joueur un monde qu'il manipule : verser l'eau, creuser la terre,
propager le feu, tourner le vent, et voir ces champs se répondre.

### Les neuf esprits — trois triades en shifumi

Chaque triade est un cycle calé sur les canaux de résonance de `docs/STATS.md` :
**Onyx (matière) > Ambre (énergie) > Grenat (esprit) > Onyx**.

| Triade | Matière (Onyx) | Énergie (Ambre) | Esprit (Grenat) |
|---|---|---|---|
| 1 | Végétation / Arbre | Lumière / Lune | Ténèbres / Noir |
| 2 | **Terre** + contondant / Marteau | Foudre + tranchant / Lame | Psy + perçant / Miroir |
| 3 | **Eau** et froid (un seul esprit) | **Flamme** | **Vent** / souffle |

En gras : faits. États déjà codés : Flamme → Ignition, Eau → Glaciation,
Foudre → Électrocution, Psy → Mental, Ténèbres → Curse, Lame → Bleed.

## 2. Ce que la recherche a fixé

- **BotW, « chemistry engine »** : un élément change un matériau ou un élément ;
  **un matériau ne change jamais un matériau**. Imposé à la compilation des
  règles : un acteur qui n'est pas un esprit est rejeté.
- **Far Cry 2** (Levesque) : le feu est une grille de cellules à points de vie ;
  propagation modulée par le vent, l'humidité et le matériau, **sous un budget
  d'allumages par pas** (jamais « toute la carte brûle ») ; émetteurs replacés
  sur les cellules les plus utiles. La loi de vent exacte du code a changé
  depuis : voir E3.
- **From Dust** : règles simples et uniformes, zéro cas spécial.
- **Eau en champ de hauteur** : c'est notre sim ; les sources en sont la
  primitive native, le noyau ne change pas.
- **Portal 2, Splatoon** : pour une surface peinte, la vérité est une grille sur
  le CPU, qui sert aussi d'entrée au rendu.

## 3. Le cadre

- **Un esprit = un champ simulé.** Ce que le joueur pose est une **source**
  (`SpiritSource`, `engine/terrain/SpiritField.hpp`) ; le champ en est re-dérivé
  à chaque pas. **Seules les sources persistent** (`SpiritSourceForm`), avec
  l'état du feu et le terrain façonné.
- **Le shifumi est une fonction** de l'ordre de l'énumération
  (`spiritDominates`), jamais des données. Les `SpiritRuleForm` précisent.
- **Un champ n'atteint un acteur que par `contactEffect`** (un `EffectForm` à
  accumulation), plus les dégâts typés de `contactDamage`, par `applyDamage`.
- **Un sort** = un `SpellForm` enfant d'une `AbilityForm`. L'ability porte coût,
  recharge et tags ; le sort porte l'effet. `kSpellMatrix`
  (`world/spirit/Spells.hpp`) est l'unique table des cases exécutées ; une case
  absente refuse AVANT de payer.
- **Les scripts ne font que mettre en file** : `AbilityForm.script` →
  `scriptRunner` → `Vm::bindWorldActions` (`aim()`, `spirit.spawn`,
  `spirit.jet`), appliqués au point sûr de l'image
  (`SpiritDirector::applyPendingActions`). `spirit.push_terrain` n'est pas
  branché.
- **Un travail en vol à la fois par champ**, copies par valeur, grille déplacée
  dans le job et rendue avec lui (`docs/ARCHITECTURE.md` §7).
- **La porte est par élément, pas par mode de jeu** : l'Eau demande une sim
  valide ; Feu, Terre et Vent ne demandent que le sol. En intérieur,
  ni le feu, ni les jets, ni les torches n'agissent (`WorldPolicy::allowsSpirits`).

> État réel de la table de règles : les noyaux lisent les **propriétés de
> matériau** (`SurfaceMaterialForm` : combustible, inflammabilité, moiteur,
> dureté). La partie esprit contre esprit est compilée et testée, mais **aucun
> noyau ne la consulte** : l'eau qui éteint le feu est écrite dans `fireStep`.

### Qui possède quoi

| Où | Quoi |
|---|---|
| `engine/terrain/FireField`, `WindField` | les noyaux, purs et bit-exacts |
| `world/spirit/` | sources, règles, compilation des sorts, jets, lecture de l'eau, corps du job de feu, arbres en feu |
| `SpiritDirector` | le lancer (`cast`), les gestes tenus, le champ de vent, la voie du feu |
| `FireDirector` | ce que le feu montre et mord : flammes, props, arbres, contact, lumières |
| `AmbientFxController` | torches et foyers, événements d'eau et de feu au sol |
| `LooseProps` | corps dynamiques des rochers saisis (partagé avec la prise d'objets du joueur) |

**Commandes** : Q lance, la molette ou X / C change de sort. Console : `spirit cast
<AbilityEditorId>`, `spirit spawn <esprit> <x> <z> [débit] [rayon] [s]`,
`spirit list`, `spirit clear`.

## 4. Ce qui existe, par esprit

Les étiquettes E1 à E6 sont celles que citent le code et les données.

### E1 — Eau

| Sort | Ce qu'il fait |
|---|---|
| `SpellWaterSpring` | une source posée au sol visé |
| `SpellWaterStream` (E1.d) | un jet tenu : un chapelet de sphères d'eau, chacune éclabousse où elle tombe et **pousse les PNJ** qu'elle traverse |
| `SpellWaterDrain` | la même source, débit négatif |
| `SpellWaterHold` | aspire l'eau visée dans un volume porté, lâché au relâché |
| `SpellWaterUnderstand` | profondeur, courant, volume ; à sec, l'eau la plus proche |

- Les sources entrent dans le job de step seulement, **jamais dans le
  pré-calcul** : le solveur stationnaire rendrait une source de dix secondes
  éternelle.
- **Un lac cuit est épinglé à son niveau** : verser dedans est avalé, donc
  refusé. Seule une source à débit négatif relâche l'épingle sur son disque.
- Une source de rayon supérieur à 4 m devient un anneau de sept.
- Un jet est un geste, jamais sauvé. Seize sources au plus, la plus ancienne cède.
- Limites : le jet ne heurte ni troncs ni objets ; ni nage ni collision dans le
  volume porté.

### E2 — Terre

| Sort | Ce qu'il fait |
|---|---|
| `SpellEarthBump` | une bosse instantanée qui lance ce qui est dessus |
| `SpellEarthPaint` / `SpellEarthDig` | pinceau de pierre / creuser, tenus sous la visée |
| `SpellEarthWall` | un mur droit, de l'appui au relâché |
| `SpellEarthControl` | saisit le rocher le plus proche, pas plus grand que `intensity` ; relâché, il vole et roule |
| `SpellEarthUnderstand` | sol, dureté, pente, humidité, inflammabilité |

- Tout se divise par la **dureté** du sol. Aperçu à 20 Hz, une seule validation
  au relâché (collision, semis, posé des objets).
- L'eau réagit pendant la fouille : un canal vide une mare, une bosse barre une
  source.
- **Le sol qui monte lance les acteurs** : `throwActorsOnGroundRise`, dans
  l'entonnoir unique `republishTerrain`. Tout changement de sol y passe, outil
  de sculpture compris. Deux versions propres à la bosse ont échoué : elles
  dépendaient de l'ordre de l'image et de la collision.
- **E2.b — sauvegarde** : le terrain façonné part en fichiers `.ter` dans
  l'emplacement de sauvegarde (`world::stageTerrainPatchRecords`), les rochers
  par le composant `world::Displaced` (hauteur au-dessus du sol). Les `.ter` ne
  sont ni compressés ni nettoyés (environ 17 Ko par morceau touché).
- Seuls les `StaticForm` placés et marqués `surfaceMaterial = "rock"` se
  saisissent, pas les rochers du semis.

### E3 — Flamme

| Sort | Ce qu'il fait |
|---|---|
| `SpellFireIgnite` | une étincelle au sol |
| `SpellFireStream` | un jet de flammes court, tenu |
| `SpellFireDouse` / `SpellFireWard` | éteint au point visé / globe tenu où rien ne brûle, lanceur compris |
| `SpellFireBrand` | une flamme portée qui allume |
| `SpellFireUnderstand` | état de la cellule, combustible, front, vent |

**Le champ** : fenêtre de 512 m à 2 m, centrée caméra, 10 Hz, un job à la fois ;
**aucun job tant que rien ne brûle**. Combustible lu paresseusement (matières du
sol, humidité). Une cellule passe par dormante, brûle, brûlée, mouillée.

**La loi de propagation**, en parts de `spreadRate` : 0,4 par temps calme dans
toutes les directions ; à plein vent, 1,6 sous le vent et 0,1 contre. Une cellule
dormante refroidit À CHAQUE pas (`heatDecay`). Deux inégalités font le feu, à
garder quand on règle :

- `calmSpread × spreadRate > heatDecay` : un voisin suffit par temps calme ;
- `3 × upwindSpread × spreadRate < heatDecay` : trois voisins ne remontent pas
  un vent plein. Sans refroidissement permanent, un filet de chaleur s'accumule
  et le front finit par remonter le vent.

- **E3.c — le feu mord** : contact toutes les 0,5 s sur une cellule qui BRÛLE
  (pas sur la lueur des braises : elle s'éteint en 3 s et laissait le cœur du
  feu inoffensif) : ignition, plus dégâts de feu. Les PNJ le contournent
  (`steerFromFire`). Un objet marqué `wood` chauffe, prend, disparaît pour de
  bon (référence désactivée).
- **Règle du dev : l'état brûlé est transitoire.** L'herbe repousse
  (`regrowSeconds`, 6 min, jusqu'à quatre fois plus vite sur sol humide). Une
  première version retirait les plantes par un masque : rejetée.
- **E3.e — un arbre ne disparaît jamais** : il chauffe, prend, perd son
  feuillage progressivement par la même règle que l'hiver, reste nu, puis
  repousse (`TreeFire`, `advanceTreeFire`). Il lui faut 7 s de pleines flammes
  (`treeIgnitionSeconds`), et ce nombre doit rester **sous** la durée de
  l'herbe (`MaterialGrass.fuel`, 8 s) : à 9 s, aucun arbre ne pouvait prendre.
  Le **jet de flammes** tourné vers un tronc ou un feuillage le chauffe deux
  fois plus vite (`flameReachesTree`), même sur un sol nu, et un arbre allumé
  brûle jusqu'au bout quand le sol s'est éteint.
- **Buissons, fougères et touffes brûlent avec leur sol** (`plantBurnAt`,
  `firemask.glsl`) : leur état est celui du masque, donc la repousse et la
  sauvegarde suivent. Le buisson perd ses feuilles, la fougère se flétrit ;
  `FireDirector` ne tient que les flammes des buissons proches.
- **Pluie** : elle ralentit le front, et l'éteint à partir de la moitié de sa
  force. **Sauvegarde** : `FireStateForm`, cellules brûlantes et brûlées ; la
  chaleur des voisines n'est pas gardée. L'état des arbres non plus.
- **Torches et foyers** (`StaticForm` : lumière, flammes, son, `douseByWater`,
  `snuffWind`, `snuffRain`, `igniteRadius`) : l'eau, une rafale ou une forte
  pluie les éteint, le feu les rallume ; une torche allume le bois à moins d'un
  mètre, pas l'herbe. L'état éteint n'est pas sauvé.
- **Rendu** : tout est dans `docs/FIRE-RENDER.md`. Retenu : planches CC0 de
  vraies simulations ; les flammes procédurales et stylisées ont été essayées
  puis retirées.

### E4 — Vent

| Sort | Ce qu'il fait |
|---|---|
| `SpellWindGust` | une rafale posée, orientée comme le regard |
| `SpellWindBlow` | le Souffle, une rafale portée, tenue |
| `SpellWindCalm` / `SpellWindDirect` | le vent de la météo calmé / tourné vers où l'on regarde |

- **Un champ** (`WindField`) : vent de la météo (5 m/s à force 1) plus rafales.
  Il est lu par le feu (10 m/s = vent plein), les particules, les objets
  flottants et les acteurs. Les acteurs ne sentent que les RAFALES, à 60 % de
  leur vitesse, jamais le vent ambiant.
- Le vent souffle VERS `WeatherForm.windDirectionDeg` (0 = est, 90 = nord).
- Calmer et diriger partent d'une base mémorisée et y reviennent par lissage.
- **Ce qui dérive intègre la dérive** (`windDrift`) au lieu de multiplier une
  direction par une horloge : sinon tourner le vent téléporte les nuages.
- Limite : il ne pousse que du cinématique, pas de corps rigide.

### E5, E6 — garniture

Fumée discrète (E4.c), ombres des canopées brûlées, fondu et allègement des
flammes au loin, distorsion de chaleur, crépitement 3D, bruit de rafale. Réglages
et bascules : panneau « Fire ».

## 5. Leçons

- **Une horloge de contact partagée se remet à zéro toute seule** : le jet de
  flammes marque ses cibles, une seule passe décide.
- **Dans un vertex shader, lire en `textureLod`** : sans dérivées, Vulkan rend
  zéro. Une valeur portée par UN texel se lit par `texelFetch`, sinon le filtrage
  la dilue.
- **Un bruit sur de grandes coordonnées s'escalope** : le replier sur un tore de
  256 mailles avant de le hacher.
- **Un axe de rotation n'est pas une direction** : l'herbe penchait à 90° du vent.
- `WindField` vit dans la bibliothèque du cœur : la sim l'utilise, et
  `meadows-simlink` refuse qu'elle dépende du rendu.
- Un sort sur soi doit quand même avoir une portée positive, sinon il ne compile
  pas.
- Deux plantages d'octobre venaient du backend Vulkan (étapes de barrière hors de
  la file, copie libérée une image trop tôt), pas du feu : `docs/RENDERING.md`.

## 6. Prochaines étapes

### Jamais confirmé en jeu par le dev

- crépitement 3D des foyers ;
- torche qui allume une caisse ou un arbre, extinction et rallumage ;
- distorsion de chaleur ;
- feu gardé dans une sauvegarde ;
- feu sous le Souffle : le bord au vent ne doit pas avancer.

### Les cinq esprits restants

Chacun = des données (`SpiritForm`, règles, sorts), un petit noyau headless à
côté de `FireField`, un branchement dans `SpiritDirector`. **Foudre d'abord** :
elle répond à l'Eau et à la Terre déjà là.

- **Foudre** : parcours borné sur le mouillé, l'eau et les objets conducteurs ;
  contact `electrocution` et tranchant ; un mur de pierre coupe l'arc ; allume le
  sec.
- **Végétation** : un canal de croissance sur la grille ; la repousse du feu
  (`FireGrid::regrow`) EST ce canal, à unifier.
- **Lumière** : un champ de rayonnement (soleil et orbes) lu par la perception
  des PNJ et la croissance.
- **Ténèbres** : le même champ en négatif ; éteint lentement, flétrit ; contact
  `curse`.
- **Psy** : pas de champ, une impulsion d'activation sur ce qui porte un tag
  (mécanismes, consciences) ; contact `mental`. À inventer en jouant.
- **Eau froide** (même esprit que l'Eau) : la glace comme couverture sur l'eau,
  marchable, sans toucher au noyau ; contact `glaciation`.

### Reste sur les quatre esprits faits

- **Transformer × tout élément** : aucune case, un chantier à part (eau → glace,
  peindre la pierre).
- Saisir les rochers du semis : ils doivent d'abord devenir des références
  (`docs/PAYSAGE.md`).
- L'eau ignore les troncs : jet et crue les traversent.
- Le vent qui pousse des corps rigides.
- Les esprits en intérieur : un mur de glace à fondre en donjon en dépend.
- Barre ou roue de sorts : aujourd'hui la molette et un nom en brouillon.
- Une règle esprit contre esprit lue par un noyau (voir §3).
