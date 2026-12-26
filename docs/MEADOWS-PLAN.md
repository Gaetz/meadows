# MEADOWS-PLAN — le plan du jeu généré

> **POINT D'ENTRÉE DE TOUS LES CHANTIERS.** Avant une session : lire l'état
> ci-dessous, ouvrir le journal du chantier en cours, et seulement lui. Ce
> fichier dit QUOI et dans quel ordre ; chaque référence `docs/*.md` tient ses
> décisions, ses briques et son état.
>
> Refait le 2026-12-23. L'ancien plan (la démo faite main, son catalogue
> détaillé, l'historique des chantiers 1 à 9) :
> `docs/archive/MEADOWS-PLAN-2026-10.md`.

## 1. Le cap (décision du dev, 2026-12-23)

**Le produit est un RPG en première personne, semi-réaliste, dont tout le
monde est généré** : décors, bâtiments, donjons, personnages, trésors, et à
terme habitants, histoires et quêtes. C'est le « bac à sable » : un graphe de
cartes sans fin, tiré d'une graine.

**Le mode histoire viendra seulement si le jeu généré a un gros succès
économique**, qui paierait des designers et des artistes. Celui qui existe (le
village fait main, ses quêtes, ses compagnons) est un **banc d'essai** : on
l'entretient pour tester, on n'y ajoute pas de contenu.

Trois conséquences pour chaque chantier :
- le contenu vient d'un générateur, de données ou de sources CC0, jamais d'une
  grande quantité de travail fait main ;
- un générateur sort des données ordinaires, retouchables dans nos éditeurs :
  c'est tout ce que le mode histoire demande d'avance ;
- on juge sur beaucoup de graines (`CLAUDE.md` §2.12 à §2.14).

## 2. Les chantiers — état au 2026-12-23

| Chantier | État | Journal |
|---|---|---|
| **PERSONNAGES** — corps et têtes générés (base MakeHuman CC0), retargeting, créateur, corps du joueur en première personne, animations | 🔨 **EN COURS** (branche `chantier-personnages`). Les 12 briques sont écrites ; depuis : bras et corps entier en vue subjective, épée et coups faits maison, enchaînements, marche/footing/course mélangés, pieds sur le relief, saut, accroupi, garde et parade, estoc, dégainer et rengainer, arc. **Reste** : l'écran du créateur n'a jamais été joué ; revue des curseurs extrêmes | `docs/PERSONNAGES.md` |
| **DONJONS v2** — cinq thèmes en données, vrais vides, échelles, kit de pièces, posés sur la carte | ✅ Passe close et fusionnée le 2026-12-21/22. **Jamais joué de bout en bout** ; différés classés par effet sur le jeu | `docs/DUNGEON-GEN.md` §8.9 |
| **BÂTI** — bâtiments et ruines générés, intérieurs, villages, hameaux | 🔨 Briques B0 à B7 livrées, hameaux et leurs bâtisses compris ; pas de clôture écrite. Hors périmètre, notés : habitants, butin, villes et ports, ruines isolées, chapelles et moulins | `docs/BATI.md` |
| **PAYSAGE** — génération du terrain : zones, points d'intérêt, continents, eau, chemins et sites | 🔨 Livré jusqu'à Z5 (chemins, villages, gués, coutures entre cartes, une graine = un monde sur toute plateforme), bake v172 validé en jeu ; pas de clôture écrite. Ponts, villes, ports : rien de bâti | `docs/PAYSAGE.md`, travail ouvert §6 |
| **ROCHE** — rochers et falaises maçonnées générés | ✅ Livré le 2026-12-17, corrigé le 23 (respecte le sol façonné à la main) | `docs/PAYSAGE.md` |
| **RENDU** — ciel et nuages « carte météo », ambiante du ciel, rebond écran, relief écran, performance | ✅ Livré en décembre ; culling par cellule, budgets mesurés sur le PC | `docs/RENDERING.md` §3, §4.5 |
| **EAU, forme et rendu** — une seule eau de loin et de près, les chutes, puis l'aspect (mer, plage, lacs, rivières, eau des sorts) | 📐 Plan validé par le dev le 2026-12-26, rien de codé ; prochaine étape : A0, mesurer | `docs/RENDERING.md` §9.1 |
| **STATS et INTERACTION** — inconscience et mort, joueur vaincu, porter un corps, saisir un objet, vol à la tire | 🔨 Premier lot livré les 2026-12-13/14. TODO ordonnée avec le dev en tête du document : motifs d'achèvement, progression des attributs, attributs par acteur | `docs/STATS.md` |
| **ESPRITS** — le monde manipulé par 9 esprits | ⏸ En pause depuis le 2026-10-05 : 4 sur 9 (Eau, Terre, Flamme, Vent). Foudre conseillée ensuite | `docs/CHANTIER-ESPRITS.md`, `docs/SPELLS.md`, `docs/FIRE-RENDER.md` |
| **HORIZON**, **AUDIT d'octobre** (séries Q et R), **CARTES**, **ÉCONOMIE CPU**, **EAU** | ✅ Clos entre août et octobre 2026 | `docs/RENDERING.md` §6.0c, `docs/archive/audits/2026-10/README.md`, `docs/PAYSAGE.md`, `docs/archive/chantiers/CPU-PERF.md` |

## 3. Où en est le jeu généré

Ce que le joueur trouve dans un monde tiré d'une graine.

| Quoi | Généré aujourd'hui | Ce qui manque |
|---|---|---|
| Terrain, eau, végétation, roche | ✅ | climat géographique, espèces par biome, meilleures côtes et embouchures |
| Chemins, villages, hameaux | ✅ | ponts, villes, ports, lieux isolés |
| Bâtiments et intérieurs | ✅ une quinzaine de types | lieux de métier (auberge, forge), lieux de culte |
| Donjons | ✅ cinq thèmes | créatures propres au thème, cache disque, pose sans à-coup |
| Corps et visages | ✅ variation par personnage | vêtements, coiffures, barbes |
| **Trésors** | ❌ les coffres des grottes, des mines et des grottes de glace partagent un contenu fixe (25 pièces, 2 rations) ; 12 armes et 2 armures en tout | tables de butin, objets générés, rareté |
| **Habitants** | ❌ les villages « habités » sont vides | métiers, emplois du temps, commerces, noms, familles |
| **Bestiaire** | ❌ tous les ennemis des donjons sont des bandits | créatures, meutes, familles d'ennemis par lieu |
| **Quêtes et histoires** | ❌ les quêtes existent, écrites à la main | quêtes générées à partir des lieux et des gens |
| **Progression** | ◐ compétences par l'usage, sans contenu | seuils, danger croissant avec la distance |

**Le décor est très en avance sur ce qu'on y fait.** C'est l'écart à combler.

**Le socle est posé** : la graine se choisit à la nouvelle partie, la sauvegarde
retient le monde où elle a été faite et prévient quand les générateurs l'ont
changé, un objet peut avoir une existence propre (`docs/ARCHITECTURE.md` §2.2 et
§6). Reste à juger en jeu : l'écran de nouvelle partie, et la règle appliquée à
une partie dont le monde a changé.

## 4. Ordre proposé — à valider par le dev

| # | Chantier | Pourquoi là |
|---|---|---|
| 0 | **Finir PERSONNAGES** : jouer le créateur, revue des extrêmes, clore | il est ouvert, et les habitants en dépendent |
| 1 | **SOCLE DU MONDE GÉNÉRÉ** : livré, à valider en jeu (§3) | tout ce qui suit s'appuie dessus |
| 2 | **TRÉSORS** : tables de butin par lieu et par danger, armes et armures générées (matière, facture, usure, enchantement par `EffectForm`), coffres et corps des donjons et des villages | donne une raison d'explorer ce qui existe déjà |
| 3 | **HABITANTS** : peupler les villages (métier selon le bâtiment, emploi du temps, marchand, nom, liens) | tout le moteur existe : apparences, `ScheduleForm`, commerce (`VendorState`), factions, mobilier |
| 4 | **BESTIAIRE** : créatures par thème et par biome | donne aux donjons et aux terres sauvages leur identité |
| 5 | **QUÊTES GÉNÉRÉES** : à partir des lieux, des gens et des trésors du monde | a besoin de 2, 3 et 4 |
| 6 | **ESPRITS** : les cinq restants | ordre d'avant (« après PAYSAGE ») ; peut remonter si le dev le souhaite |

Entre deux chantiers : les validations en jeu du §6, les différés du §8.9 des
donjons, la TODO de `docs/STATS.md`.

## 5. Décisions actées

1. **Vulkan est le moteur de rendu**, sur les deux machines du dev : MacBook
   Air M1 (macOS, MoltenVK) et PC à RTX 4070 (Windows et Linux). OpenGL est
   gelé. Le jeu se fait dans Meadows ; Godot n'est plus au plan, mais la
   simulation reste sans rendu (`CLAUDE.md` §2.10), pour les tests.
2. **UI : RmlUi**, documents servis par le VFS de plugins. Outils : ImGui.
3. **Pas de root motion** : contrôleur cinématique, animations sur place.
4. **Progression par l'usage** : événements → expérience → seuils =
   GameplayEffects passifs.
5. **Rendu semi-réaliste** : matières photographiées CC0, corps réalistes.
   Remplace l'albédo plat stylisé de juillet.
6. **Le monde est GÉNÉRÉ** (2026-12-23). **Renverse** « le monde est fait
   main » (2026-07-05) et rend inutiles ses deux dérogations (bâtiments,
   donjons). Le procédural EST le système d'exécution du monde ; ce qui en
   reste vrai : sa sortie est toujours faite de records et de prefabs
   retouchables, et une carte tirée s'exporte en mod ordinaire.
7. **Première personne.** Le joueur est un personnage au sens de
   `docs/STATS.md`, avec un corps visible ; l'animation fait autorité sur la
   lame qui touche.
8. **Tout contenu est un Form moddable, tout outil écrit des plugins.**
9. **Pas de SQL** : la `FormDatabase` résolue est la base.

## 6. À valider en jeu

Livré et testé sans le jeu, mais jamais joué ou jamais confirmé par le dev :
- **Donjons** : une partie entière (porte, échelle, nage, combat sur un pont,
  sortie), une sauvegarde faite dedans (`docs/DUNGEON-GEN.md` §8.6 quinquies) ;
- **Nouvelle partie** : l'écran de la graine, à la souris et à la manette ; le
  message d'une partie dont le monde a changé ;
- **Créateur de personnage** : l'écran, la manette, les curseurs extrêmes ;
- **Image** : l'anticrénelage temporel en jeu (traînées, foule, combat), la lumière du jour, sur les
  deux machines (`docs/RENDERING.md` §3.7) ;
- **Paysage** : lacs au niveau de leur col, coutures entre cartes, falaises
  maçonnées — la table de `docs/PAYSAGE.md` §5.7 ;
- **Esprits** : la liste de `docs/CHANTIER-ESPRITS.md`, « Prochaines étapes ».

## 7. Catalogue — ce qui reste, par domaine

Les lettres sont stables : le code et les journaux les citent. L'état vient du
catalogue d'octobre, corrigé là où un commit postérieur le dit ; il n'a pas été
revérifié ligne à ligne. Le détail de ce qui est fait :
`docs/archive/MEADOWS-PLAN-2026-10.md`.

### A. Monde, niveaux et éditeur
Fait : streaming, cellules implicites, éditeur de niveau, prefabs, intérieurs,
marqueurs, génération du terrain, des bâtiments, des donjons et de la roche.
- **Volumes de gameplay** : faits (`TriggerSystem`) ; restent les zones de son.
- Objets du semis (rochers, troncs) devenant de vraies références : il manque
  une identité par instance (`docs/PAYSAGE.md` §5.5).
- Ponts, villes, ports, lieux isolés ; climat géographique.
- Contenu généré par cellule sauvage (campements, restes, rencontres).
- Éditeur : sélection multiple, brosses de semis.

### B. Rendu
Fait : matières, lumières groupées, GI, ombres reçues partout, brume volumétrique, nuages, horizon à
24 km, skinning, peau, cheveux et yeux, anticrénelage temporel et mise à l'échelle, ciel diffusé par
l'air, reflets du ciel sur les matières, exposition locale.
- Carte de normales pour les objets posés ; découpe alpha.
- Décals (sang, brûlures), transparence triée, effets de matière animés.
- Imposteurs des bâtiments au loin.

### C. Personnages et animation
Fait : graphes en données, mélange d'allures, couches par os, pieds au sol, IK
des bras, retargeting, événements, armes attachées.
- Coup vertical et armes à deux mains, en vue subjective.
- PNJ : saut, accroupi, regard vers l'interlocuteur.
- Visages : expressions, bouche en dialogue. Ragdoll. Cadence d'animation
  réduite au loin.

#### C.1 La fiche de personnage
`ActorForm` est la définition complète d'un personnage : apparence, graphe,
emploi du temps, dialogue, et par enregistrements enfants l'équipement
(`LoadoutEntryForm`), les capacités, les étiquettes, le commerce. **Un habitant
généré est donc un `ActorForm` produit par un générateur**, sans autre
mécanisme.

### D. Physique et contrôleur
Fait : Jolt, capsule, saut, nage, chute, accroupi, objets saisis et corps
portés.
- Portes animées, serrures ; objets poussés par le vent et les coups.

### E. IA et navigation
Fait : emplois du temps, perception, combat, fuite, appel à l'aide ; navigation
sur terrain, en intérieur, en donjon à plusieurs niveaux.
- Contournement des meubles et des pièces de kit ; évitement entre PNJ.
- **Vie hors champ** : ce que font les habitants quand le joueur est loin.
- Le bandit tourne sans fin autour d'un joueur immobile.

### F. Gameplay
Fait : combat à la lame, blocage, parade, arc, esquive, furtivité, crime et
prime par faction, commerce, repos, compagnons, compétences par l'usage.
- La TODO de `docs/STATS.md` (progression, attributs par acteur, motifs).
- Artisanat ; contenu des compétences ; danger croissant.

### G. Interface
Fait : tous les écrans de base, manette, français et anglais, carte.
- Feuille de personnage, montée de niveau, boussole, chargements.
- Écran de nouvelle partie du monde généré : la graine est faite ; restent des
  options (taille des terres, climat, difficulté).

### H. Effets visuels
Fait : particules, éditeur, repères (`CueForm`), traînée de lame, feu.
- Effets d'écran (dégâts, poison, ivresse) ; rayons ; soin, sang, magie.

### I. Audio
Fait : moteur, bus, variantes, pas par matière.
- **Ambiances** par lieu, météo et heure. Musique selon la situation.
  Réverbération des intérieurs. Bruit des pas du joueur calé sur ses pieds.

### J. Données et outils
Fait : éditeurs de données, de quêtes, de dialogues, d'animation, d'effets ;
validation des mods, arbitrage des conflits, console, mesures CPU et GPU.
- Réglages sauvegardés : n'écrire que les champs qui diffèrent.
- **Banc commun des générateurs** : beaucoup de graines, règles dures, mesures,
  planche d'images. Chacun a aujourd'hui le sien.
- Référence des champs tirée de la réflexion ; rapports de plantage.
- Dette : `LandscapeScene.cpp` (6 500 lignes), cycles d'`engine/`
  (`docs/ARCHITECTURE.md` §1).

### K. Sauvegarde et streaming
Fait : une sauvegarde est une couche de patches (`docs/ARCHITECTURE.md` §6).
- **La graine et les versions des générateurs** (§3).
- Objets avec une existence propre (§3).
