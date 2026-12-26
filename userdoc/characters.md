# Characters & the character creator

Every body in the game is **one base mesh** morphed by sliders. A slider, a
morph target, a retargeting table and a character preset are all plain
records: a mod adds any of them without code.

## The pieces

| Record | What it is |
|---|---|
| `CharacterBaseForm` | The cooked base mesh and its morph packs |
| `MorphSliderForm` | One slider of the creator |
| `MorphTargetForm` | A morph target shipped as a file |
| `CharacterPartForm` | A mesh fitted to the body: hair, eyebrows, eyelashes, eyeballs |
| `CharacterMaterialForm` | A texture for a slot: a skin, an eye colour |
| `AppearanceForm` | A look: which base, which tints, how much it varies |
| `AppearanceMorphForm` | The value an appearance gives one slider |
| `RetargetMapForm`, `RetargetBoneForm` | How an animation pack's skeleton maps onto the character rig |

## Giving an NPC a look

```toml
[[records]]
form = "…"
type = "AppearanceForm"
new = true
[records.fields]
editorId = "BlacksmithLook"
character = "c4a2ac70-0000-4000-8000-000000000020"   # HumanBase
skinTint = [0.62, 0.42, 0.32, 1.0]
eyeTint = [0.2, 0.45, 0.3, 1.0]      # tints the iris only
variation = 0.0                       # 0 = exactly this look

[[records]]
form = "…"
type = "AppearanceMorphForm"
new = true
[records.fields]
parent = "…the appearance above…"
slider = "…a MorphSliderForm guid…"
value = 0.6        # detail sliders: -1..1; macro sliders: 0..1
valueRight = 0.6   # sided sliders only
```

Sliders the appearance does not mention sit at their default. With
`variation` above 0, every placed copy of the actor draws those sliders at
random around their defaults, seeded by its own reference: a villager keeps
its face across visits and saves.

## Adding a slider

1. Sculpt the morph on the base mesh in Blender with MPFB2 and export it with
   MakeTarget (a `.target` text file, one `index dx dy dz` line per vertex).
2. Ship the file and declare it:

```toml
[assets]
"…asset guid…" = "characters/targets/jaw-wide.target"

[[records]]
form = "…"
type = "MorphTargetForm"
new = true
[records.fields]
parent = "c4a2ac70-0000-4000-8000-000000000020"   # HumanBase
name = "jaw-wide"
asset = "…asset guid…"
vertexCount = 19158     # the base it was sculpted on

[[records]]
form = "…"
type = "MorphSliderForm"
new = true
[records.fields]
editorId = "SliderJawWide"
category = "chin"            # the creator tab
displayName = "Jaw width"
negative = ""                # a second target for values below 0, if any
positive = "jaw-wide"
minValue = 0.0
maxValue = 1.0
```

A target whose vertices do not exist on the base is refused at load, with a
line in the log: it was made for another mesh.

## Hair, eyebrows, skins and eye colours

An appearance picks them by guid; what it leaves out is chosen for it (a
skin suited to its gender, age and morphology sliders, brown eyes, the first
eyebrows and eyelashes, no hair):

```toml
skin = "…a CharacterMaterialForm with slot = \"skin\"…"
eyes = "…a CharacterMaterialForm with slot = \"eyes\"…"
hair = "…a CharacterPartForm with slot = \"hair\"…"
hairTint = [0.62, 0.24, 0.10, 1.0]
```

**A new hairstyle** is a mesh bound to the base in MakeHuman's `.mhclo`
format (MPFB2's MakeClothes writes it). Cook it, then declare it:

```
cooker cook-fitted my-hair.mhclo characters/parts/hair-my-hair.mfit
```

```toml
[assets]
"…mesh guid…" = "characters/parts/hair-my-hair.mfit"
"…texture guid…" = "characters/textures/hair/my-hair.png"

[[records]]
form = "…"
type = "CharacterPartForm"
new = true
[records.fields]
parent = "c4a2ac70-0000-4000-8000-000000000020"   # HumanBase
slot = "hair"
displayName = "My hair"
mesh = "…mesh guid…"
albedo = "…texture guid…"   # its alpha cuts the strands out
tinted = true               # paint it dark: hairTint colours it
twoSided = true
```

The part follows every slider of the body: nothing to redo per character.
**A new skin or eye colour** is one `CharacterMaterialForm` with its texture
on the base mesh's UVs (skins) or the eyeballs' (eyes).

## Presets

In the character bench (the **Characters** button, or `chargen` in the
console), *Export preset* writes `data/mods/preset-<name>.toml`: an ordinary
plugin holding one `AppearanceForm` and its values. Share the file; point an
actor's `appearance` at it to use it.

## Supporting another animation pack

Clips are retargeted onto the character rig through a bone table. A source
joint maps to the rig joint of the same name, ignoring case and the table's
`sourcePrefix`; `RetargetBoneForm` records name the exceptions. Add one
`RetargetMapForm` for your pack's skeleton — the table that matches the most
joints of an animation file is used for it. The rig's joint names are those
of the base game's Mixamo table in `base/characters.toml`.

Hands are aligned on their knuckles (`index_01`, `middle_01`, `pinky_01`),
roll included: map those three on each side if the pack has them, or a held
weapon may sit twisted.

## First-person weapon animations

What the player's own body plays is a `FirstPersonAnimForm`. A `WeaponForm`
names one in `firstPersonAnims`; a weapon that names none uses
`FirstPersonOneHanded` (`base/adventure.toml`), so patching that record
changes every one-handed weapon at once. A weapon that shoots
(`projectileSpeed` above 0) uses `FirstPersonBow` in the same way. Bare fists
do not use it.

| Field | Meaning |
|---|---|
| `idle`, `block`, `parry`, `heavy` | `AnimClipForm`s: the guard; the raised guard (its last pose is held, or, with a `Hold` event, it goes round from there to its end); a blow caught on it; the charged swing |
| `thrust` | An attack started at a run. None = the first light attack |
| `unsheathe`, `sheathe` | Taking the weapon out and putting it away. The weapon is in the hand from the event `Take` on, until `Stow` |
| `offHand` | The left hand holds the weapon, the right one draws its string: a bow |
| `pull`, `loose` | A bow's: the string being drawn (the whole clip is a full draw), and from the release to the next arrow on the string. The arrow is in the right hand from the event `ArrowOut`, on the string from `Nock`; `Unnock` and `ArrowAway` for the way back. While it is on the string the right hand is kept there, whatever the clip |
| `eyeJoint`, `eyeOffset` | Where the clips are seen from, in their own rig at rest: a camera bone or the head, plus metres |
| `viewRaise`, `viewOffset` | For clips made to be seen from outside: raises the weapon hand (degrees), then moves it (metres; left, up, ahead). Leave at 0 for real first-person clips |
| `strikeView` | The share of those two kept during the strike, 0 to 1 |
| `shoulderOffset` | Moves the shoulders: more arm in view. Fades as the player looks down at himself |
| `gripTurn`, `gripOffset` | The weapon in the fist (degrees, metres; the blade runs along +y) |
| `weaponSway`, `freeHandSway` | How much of the arms' swing reaches each hand when the player walks or runs, 0 to 1 |
| `lookLag` | How far the weapon falls behind a turn of the head: more for a heavy one, 0 = nailed to the view |
| `leftHandGrip` | Metres below the right hand where the left one holds the handle; 0 = free hand |

Light attacks are `FirstPersonAttackForm` children (`parent`, `clip`,
`order`, `chainClip`). An attack has three times: the wind-up and the strike
are committed, no other attack starts; the recovery plays out by itself, but
from `swingChain` seconds into it a new press cuts it short and starts the
next attack of the list. That one plays its `chainClip`, wound up from where
the one before ended (its `clip` starts from the guard, and serves when there
is no `chainClip`). A press a hair early is kept
(`attackBufferSeconds`, on the combat tuning); earlier, it is lost. The weapon's
`swingWindup`, `swingActive` and `swingRecovery` stay the clock: the clip is
stretched onto them. Give the clip two `AnimEventForm`s, `HitOpen` and
`HitClose`, to say where its strike is; without them it is taken where the
blade moves fastest.

A rig that holds a joint named `fp_eye` says itself where its clips are seen
from: they are shown exactly as made, and `eyeJoint`, `eyeOffset`,
`viewRaise`, `viewOffset` and `strikeView` do not apply to them. The base
game's guard and cuts work that way; the script that writes them,
`tools/scripts/gen_first_person_anims.py`, is a starting point for more.

The blade you see is the blade that hits, and the arms never stretch: reach
is the arm plus the weapon's `bladeLength`.

How a blow feels is data too:

| Where | Field | Meaning |
|---|---|---|
| `WeaponForm` | `drawSeconds`, `sheatheSeconds` | How long the weapon takes to come out and to go away; its clips are stretched onto them, and nothing is struck, parried or shot meanwhile. 0 = at once |
| `WeaponForm` | `nockSeconds` | A bow's: from one arrow to the next on the string. Attack held down draws it as soon as it is there |
| `WeaponForm` | `hitStop` | Seconds the swing, and the one hit, hang at the impact (half as much again for a heavy); 0 = none |
| player feel tuning | `bladeTrail` | Opacity of the smear behind the blade; 0 = none |
| player feel tuning | `attackCameraMotion` | How much the view follows the blow; 0 = a still camera. Aim never moves |
| player feel tuning | `headArc` | From the nape to the eye, metres: looking down carries the eye forward and down. Below 0.13 the neck's end can show |
| player feel tuning | `landingDip` | How far the eye dips on landing; 0 = not at all |

The view follows the clip's own `fp_eye` joint: turn it in the animation and
the picture turns with it.

Try things live in the console: `fp weapon <EditorId>`, `fp attack`,
`fp clip idle|attack|heavy|block <AnimationName>`,
`fp heavy` for a charged blow, `fp move <right> <ahead> [sprint]`, `fp jump`,
`fp sneak` and `fp turn <degrees/s>` to move without the keys,
`fp view <raise> <left> <up> <ahead> <strikeShare>`, and
`fp hold <attack number|idle|block|heavy> <seconds>` to freeze one moment
(`1c` = attack 1 as it chains)
(`fp hold` alone lets go).

To bring animations over from Unreal, see
`tools/scripts/unreal_export_anims.py`.

## The player's look

The creator opens before a new game. What you make is saved with the game:
the save holds an `AppearanceForm` and a one-field patch on the player's
actor, like any other plugin layer.
