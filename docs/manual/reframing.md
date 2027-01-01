# Reframing

A 360° clip records everything around the camera. Reframing chooses what
your flat video shows: where the virtual camera looks at each moment, and
how wide its view is. You do this with **reframe keyframes**: you set the
view at a few moments, and orbis-reframe moves the camera smoothly from one
to the next. **Track subject** can also set the keyframes for you, by
following a person or vehicle. With **split screen**, one clip shows two or
four views at once.

![Setting a keyframe: reframe authoring armed, the Reframe section, and the keyframes on the clip](images/reframing.jpg)

1. The edit toolbar, with **Arm reframe authoring** on: the button
   outlined in orange. While it's on, every look-around in the viewport
   sets a keyframe.
2. The **Reframe** section: the **View** presets, the view at the
   playhead as numbers, and **Track subject…**.
3. The clip's keyframes: the white diamonds in the lane along the bottom
   of the clip.

## The view

The view has seven settings. You can see and type them in the **Reframe**
section (settings sidebar, **Video** tab):

| Setting | What it is | Range |
|---|---|---|
| **Yaw** | Left / right: the compass direction the camera looks in. 0° is straight ahead of the camera. | −180° to 180° |
| **Pitch** | Up / down. 0° is level, 90° straight up. Past 90° the view carries on over the top, upside down: 135° looks up and back. | −180° to 180° |
| **Roll** | Tilts the picture, like tilting your head. Usually 0°. | −180° to 180° |
| **Field of view** | How much the view takes in, from one corner of the picture to the opposite one. Small values zoom in, large values give a wide view. | 20° to 330°, depending on **Distortion** |
| **Distortion** | How a wide view is drawn: **Auto**, or a fixed amount from 0 % to 100 %, and on to 200 % for a globe (see [Wide views and tiny planets](#wide-views-and-tiny-planets) and [Globes](#globes)). | Auto, 0 % to 200 % |
| **Natural** | Bends a distorted view only sideways, so upright lines stay upright: **Full**, or an amount (see [Natural](#natural)). | Off, Full, or 0 % to 100 % |
| **Fisheye** | Turns the view into a fisheye lens's picture at 100 %, and on to a mirror ball at 200 % (see [Fisheyes and mirror balls](#fisheyes-and-mirror-balls)). | 0 % to 200 % |

Above the fields, the **View** buttons set a whole view shape at once
(see [View presets](#view-presets)). In the viewport, dragging changes yaw
and pitch, and the mouse wheel changes the field of view. Yaw, pitch and
roll all go round without a stop: drag on up past straight up and the view
turns over the top, upside down, and on round. Upside down, dragging left and
right still moves the picture with the mouse. Roll, distortion, Natural and Fisheye can only be set in the
section. The
section is greyed out while there's no clip to reframe: none selected and
none under the playhead.

The field of view is measured corner to corner, so the same value takes in
as much in a landscape picture as in a portrait one; only the shape of the
picture differs. The project's aspect ratio (**File ▸ Project settings…**)
sets that shape. Changing the aspect ratio later keeps your keyframes; the
corners stay where they were, the edges of the picture move.

### View presets

The eight buttons in the **View** row of the **Reframe** section set the
shape of the view in one click; hold the pointer over one for its name and
what it sets. They keep the yaw, so the camera still looks the same way,
and set the roll to 0°:

| Button | Pitch | Field of view | Distortion | Natural | Fisheye |
|---|---|---|---|---|---|
| **Normal**: a straight grid | 0° | 115° | Auto | Off | 0 % |
| **Natural**: the grid with a bent horizon | 0° | 170° | 100 % | Full | 0 % |
| **Fisheye**: the grid bulging out | 0° | 180° | 100 % | Off | 100 % |
| **Mirror ball**: a shiny ball | 0° | 270° | 100 % | Off | 200 % |
| **Tiny planet**: a house on a small world | −89° | 300° | 100 % | Off | 0 % |
| **Globe**: a ball | −89° | 200° | 170 % | Off | 0 % |
| **Tunnel**: a house hanging into a ring | 89° | 300° | 100 % | Off | 0 % |
| **Crystal ball**: a ball on a stand | 89° | 200° | 170 % | Off | 0 % |

A button does what typing those values into the fields would: with **Arm
reframe authoring** on it sets a keyframe at the playhead, and **Edit ▸
Undo** takes the whole click back. It isn't a mode: the fields and sliders
still show the view, and you can go on from the preset to anything in
between. Two keyframes with different presets blend like any other two, so
a key on **Normal** followed by one on **Tiny planet** zooms out into the
planet, and one on **Globe** after it draws the planet together into a
ball. The sections below say what each shape does.

### Wide views and tiny planets

![The same 140° view at 0 % distortion and at Auto, and a tiny planet](images/wide-views.jpg)

1. 140° at 0 %: straight lines stay straight, but the rider in the middle
   is small and everything toward the edges is stretched.
2. The same 140° at **Auto**: the middle is larger and the edges stretch
   much less; lines away from the middle bend a little.
3. A tiny planet: pitch −89° (straight down), field of view 300°.

A normal camera view keeps straight lines straight. That works up to a
field of view of about 90°; wider, the edges of the picture stretch more and
more, and the middle shrinks. **Distortion** draws a wide view the way a
fisheye lens would instead: the edges keep their shapes, and lines away from
the middle bend.

With **Auto** ticked (the default), the distortion follows the field of
view: it uses the least amount that keeps shapes in the corners from
stretching more than half again their size, so lines stay as straight as
that allows. That is none up to about 95°, about 20 % at the default 115°,
45 % at 145° and 75 % at 200°. From 270° on, where the view is a tiny
planet, it rises to full at 300°. The slider shows the amount Auto uses.
Untick **Auto** to set the amount yourself with the slider: 0 % keeps every
line straight, 100 % keeps every shape. The widest field of view depends on
the amount: 145° at 0 %, 330° at 100 % or with Auto. Lowering the amount
narrows a view that is wider than it allows.

For a **tiny planet**, click **Tiny planet** under **View**, or look
straight down (pitch −89°) and widen the field of view to 250° or more: the ground curls into a small globe with the sky
around it. Looking straight up instead turns the sky into a tunnel, with
the world round it (**Tunnel** under **View**). A
keyframe move from a normal view to a tiny planet zooms out smoothly, and
with Auto on both keyframes the picture bends more and more as it widens.

### Globes

![A globe: looking straight down at 200° and 170 % distortion](images/globe.jpg)

Past 100 %, **Distortion** shows the world as a globe: a ball you look at
from outside, on black. At 100 % it is a tiny planet that fills the
picture; as the amount rises, the world draws together into a disc and the
picture around it turns black, as if you stepped further and further back.
At 200 % you see one half of the world in the disc, the half the view looks
at. 100 % is the middle of the slider.

**Globe** under **View** sets one up. Look straight down for a
planet-like globe, or straight up for the sky in a ball, the look of a
crystal ball photo (**Crystal ball** under **View**). On a globe, **Field of view** still sets how big the picture is: the
disc is as large as the tiny planet at that angle would be at 100 %, so
wider makes the globe smaller. Auto never goes past 100 %, so zooming out
on Auto gives a tiny planet, not a globe; untick it and drag the slider
past the middle. Between two keyframes the amount moves smoothly, so
a tiny planet can turn into a globe and back.

### Natural

![The same 157° view at 100 % distortion, without Natural and with Full](images/natural.jpg)

1. 157° at 100 % distortion: the mast on the left bows outward, and so do
   the lamp posts on the right.
2. The same view with **Natural** on **Full**: the mast and the lamp posts
   stand straight; the road still curves.

**Natural** changes how **Distortion** bends the picture. A distorted view
bends every line that doesn't run through the middle, upright ones too:
lamp posts and door frames lean outward toward the sides. Natural takes the
bend out of the up-and-down direction and leaves it in the sideways one, so
upright lines stay upright and lines through the middle stay straight,
while the width keeps the look the distortion gives it. Lines across the
picture, like a horizon above or below the middle, still curve. That suits
wide shots of streets, rooms and buildings.

Tick **Full** to take the bend out of the up-and-down direction
altogether (100 %); untick it to turn Natural off (0 %, the default). The
slider sets an amount in between: it unticks **Full**, and dragging it
back to 100 % ticks it again. With a lot of Natural the top and bottom of
a very wide view stretch, and the widest field of view is a little less;
an amount below 100 % trades some of the lean for less stretch, which can
suit a tall picture. Full Natural at 100 % distortion is the view
photographers call **Panini**.

Natural works on the distortion, so at 0 % distortion it does nothing: the
picture there has no bend to take out. With Auto, it acts on the amount
Auto uses, which is small at the default field of view. To see it clearly,
click **Natural** under **View** (or untick **Auto**, set the distortion to
100 % and the field of view to 170° or more), and look level at something
upright near the sides. Upright lines
come out upright when the view is level with the world: if the horizon is
tilted, they straighten along the tilt. Between two keyframes the amount
moves smoothly, like the distortion. Natural works on a globe too, which
draws it as a barrel.

### Fisheyes and mirror balls

![A fisheye at 180° and a mirror ball at 270°, at 100 % distortion](images/fisheye.jpg)

1. **Fisheye** at 100 %, 180°, looking a little down: the guard rail and
   the lamp post bend round the middle, and the picture reaches far to
   the sides without stretching.
2. **Fisheye** at 200 %, 270°: a mirror ball, the whole world in a disc.

**Fisheye** draws the view the way a fisheye lens does. At 100 % it is a
true fisheye: how far a thing is from the middle of the picture is how far
it is from where the view looks, so the picture can take in the whole
world, with what's behind you round its rim and black beyond. Past 100 %
the picture draws together into a **mirror ball**, the whole world in a
disc on black, at 200 %. **Fisheye** and **Mirror ball** under **View**
set them up. The middle of the ball is where the view looks; a
real mirror ball shows the camera in its middle, which you get by turning
the yaw 180°.

Between 0 % and 100 % the picture moves from what **Distortion** and
**Natural** give to the fisheye. From 100 % up they no longer change its
shape, only its size: **Field of view** sets how big the picture is as it
would without Fisheye, so at the same angle a fisheye takes in more than a
plain view. For the whole mirror ball in a 16:9 picture, set the field of
view to about 260° or more at 100 % distortion.

Between two keyframes the amount moves smoothly, so a normal view can
bend into a fisheye and on into a mirror ball. A tiny planet with Fisheye
on draws together into a disc too, and quickly over the first few per
cent. Fisheye works on a globe as well: the black round it opens out as
the amount rises.

> **Projects from earlier versions** keep their views: each keyframe takes
> the corner-to-corner angle that frames what it framed before, with
> distortion on Auto. Views wider than about 95° corner to corner now
> look less stretched at the edges; that is most of them, since the old
> default, 75° from top to bottom, is 115° corner to corner in a 16:9
> picture. To get the old look back, untick **Auto** and set 0 %.

## Composition guides

**View ▸ Composition guides** draws thin lines over the reframed picture to
compose the shot against. Each is its own tick, and any combination of them
is drawn together:

- **Rule of thirds** -- the picture in nine parts.
- **Harmonious triangles** -- the diagonal and the perpendiculars from the
  other two corners to it.
- **Golden sections** -- the two vertical and the two horizontal golden
  ratio divisions.
- **Golden spiral** -- the spiral through the nested golden rectangles.
- **Golden spiral sections** -- the nested golden rectangles' edges.
- **Golden triangles** -- the frame's diagonal and the two diagonals to the
  golden sections.

**Flip horizontally** and **Flip vertically** mirror them. **Colour…** sets
their colour and opacity.

The guides sit on the output picture's rectangle, inside the letterbox, and
on every pane of a split clip. They are only in the viewport: never in the
export or a screenshot, and they aren't part of the project. orbis-reframe
remembers the choice.

## Keyframes

A keyframe stores the view (yaw, pitch, roll, field of view, distortion,
Natural and Fisheye) at one moment of a clip. Between two keyframes the camera turns and zooms from one
view to the other, the short way round (from a pitch of 170° to −170°
that's 20° over the top), at the pace the first keyframe's
**Easing** sets (see [Easing](#easing)). Distortion changes along with the
field of view: between two keyframes on **Auto** it follows the field of view
as it zooms; otherwise it moves from one keyframe's amount to the other's. Before a clip's first keyframe the
view stays as at that keyframe, and after the last keyframe it stays as at
the last one.

Each clip has its own keyframes, stored with the clip. They move with the
clip when you reorder or trim it, and each half of a split clip keeps the
keyframes inside it. A keyframe that a trim leaves exactly on the clip's
end shows its diamond on the clip's last frame, where clicking it or
`Shift+↓` takes the playhead and you can change or delete it like any
other. A trim deletes the keyframes it leaves outside the clip, so the
view in what's left is set by the keyframes you can see. Where the view
was turning toward a deleted keyframe, it now holds at the nearest one
that's left: set a keyframe at the clip's start or end to keep it turning.
Trimming the clip longer again doesn't bring the deleted keyframes back;
`Ctrl+Z` does.

A project saved with an older version can still have keyframes outside a clip:
they have no diamond, but they steer the view up to the clip's edge. The
next trim of that clip deletes them.

> **A clip without keyframes is exported looking straight ahead** (yaw 0°,
> pitch 0°, field of view 115°, distortion Auto), whatever you looked at in
> the viewport. The viewport starts there too when playback or the playhead
> enters such a clip, so it doesn't keep the previous clip's view. Give
> every clip at least one keyframe. A clip without any shows a hollow
> diamond (◇) before its name on the timeline, the **Reframe** section warns
> while the playhead is in it, and the export dialog lists it.

### Setting keyframes

The simplest way, for a clip that should look in one direction all the
time:

1. Move the playhead into the clip.
2. Drag in the viewport until the view is right, and zoom with the mouse
   wheel.
3. Press `K`. This sets a keyframe with the current view at the playhead.

To make the camera move during a clip, set more keyframes:

1. Click **Arm reframe authoring** in the edit toolbar, or press `A`.
2. Move the playhead to where a move should start, and drag the view into
   place. When you let go of the mouse button, a keyframe is set at the
   playhead. Turning the mouse wheel sets one too.
3. Move the playhead to where the move should end, and drag the view into
   its new place. A second keyframe is set.
4. Play the clip to check the move. Add keyframes in between to shape it.
5. Click **Arm reframe authoring** again (or press `A`) to turn it off, so that looking
   around no longer changes your keyframes.

Pause before you set keyframes: they go in at the frame the playhead is on.
If there's already a keyframe at that frame, its view is replaced instead
of a second keyframe being added.

You can also type exact values into the **Reframe** section. With reframe
authoring armed, each value you enter sets a keyframe at the playhead, the
same as a drag. Without it, the values only change what the viewport shows.

### Looking around without changing anything

Without reframe authoring armed, you can drag in the viewport freely to
look around, for example to find your next subject. Your keyframes don't
change. Once the clip plays or you move the playhead, the view goes back to
following the keyframes.

### Changing and deleting keyframes

- **Go to a keyframe:** `Shift+↓` and `Shift+↑` move the playhead to the
  next and previous keyframe, across all clips. Or click a keyframe's
  diamond on the clip -- it highlights under the pointer -- to move the
  playhead to it directly.
- **Change a keyframe:** move the playhead onto it, and set the view again
  (with reframe authoring armed, or by pressing `K`). The keyframe's view is
  replaced.
- **Delete a keyframe:** move the playhead onto it, and press `Shift+K` or
  click **Delete keyframe** in the edit toolbar. The playhead doesn't have
  to be on the exact frame: a keyframe within 0.15 seconds is deleted.
  `Delete` does the same when no clip is selected.
- **Delete a stretch of keyframes:** drag along the keyframe lane at the
  bottom of the clip, over the keyframes you want to go. They take the
  highlight colour (orange in the default theme) and the stretch is
  tinted. `Ctrl`+drag adds another stretch, or takes keyframes out of
  the selection where it passes over selected ones. Press `Delete`, or
  right-click the clip and choose **Delete keyframes (N)**: they're all
  deleted, as one step that `Ctrl+Z` brings back. While keyframes are
  selected, `Delete` deletes them and never the clip. `Esc`, a click on
  the lane between keyframes, or a click on any clip outside the lane
  clears the selection. A drag in the lane never moves the clip; the
  clip's ends still trim it. The lane of a clip
  [cut from a previewed video](main-window.md#cutting-clips-from-a-360-video),
  under the clips there, works the same way.
- **Delete all keyframes of a clip:** move the playhead into the clip, and
  click **Delete all keyframes** in the edit toolbar (`Ctrl+Shift+K`).

**Edit ▸ Undo** (`Ctrl+Z`) undoes keyframe changes like any other edit.

### Copying keyframes

You can copy one keyframe or a selection of keyframes, and paste them at
another moment, on the same clip or on another clip. The copy holds the view
and the easing of each keyframe.

1. Copy the keyframe: right-click its diamond on the clip and choose **Copy
   keyframe**, or move the playhead onto it and click **Copy keyframe** in the
   **Reframe** section.
2. Move the playhead to where the view should go. The clip under the playhead
   takes the keyframe.
3. Click **Paste keyframe** in the **Reframe** section. orbis-reframe writes
   the copied view and easing at the playhead. A keyframe within 0.15 seconds
   of a pasted position is removed before the copy lands.

To copy a selection, select the keyframes on the clip's key lane (see
*Keyframes* above), right-click the clip and choose **Copy keyframes (N)**.
The selection stays after the copy. The first keyframe lands at the playhead.
The later keyframes keep their distance from it. Keyframes at 1.0 s and 3.0 s
pasted at 2.5 s land at 2.5 s and 4.5 s. A keyframe within 0.15 seconds of a
target position is removed before the block lands, so the block keeps its own
spacing. Keyframes that would land outside the clip's trim are not pasted.
orbis-reframe tells you how many.

**Paste keyframes (N)** in the clip's menu does the same at the playhead, when
the playhead is inside that clip. It writes the copy on the clip you
right-clicked.

The Reframe section keeps the copy for the session, also across projects. It
is not saved in the project file.

### Easing

**Easing** in the **Reframe** section sets how the camera moves from one
keyframe to the next:

| Easing | The move |
|---|---|
| **Smooth** | Along one curve through all the keyframes, without stopping or changing pace suddenly at any of them. New keyframes are smooth. |
| **Linear** | At an even pace, straight to the next keyframe. |
| **Fast to slow** | Starts fast and slows down, coming to rest at the next keyframe. Good for settling on a subject. |
| **Slow to fast** | Starts slowly from rest and speeds up into the next keyframe. Good for leaving a view. |

**Smooth** suits a path of many keyframes, such as the one **Track subject**
makes: the camera glides through them. It comes to rest only where the move
starts or stops, and each of its directions where that turns back. It never
swings past a keyframe: the view stays between the two keyframes it moves
between. With just two keyframes, the camera speeds up over the first half of
the move and slows down over the second.

With **Linear**, the pace can change at every keyframe, which looks jerky on a
path of many keyframes. **Fast to slow** and **Slow to fast** stop at a
keyframe, so they suit single moves.

Whatever the easing, a move never starts or stops abruptly. With the last
three, the camera speeds up gently from rest over the first quarter of the
move where it starts moving, and slows down gently over the last quarter
where it comes to a stop. That's at a clip's first and last keyframe, and at
a keyframe with the same view as the one before or after it (a hold). Where a
**Linear** move carries on through a keyframe to the next, it keeps going
without slowing down.

Each keyframe has its own easing, for the move from it to the next keyframe.
Move the playhead onto a keyframe, or anywhere between it and the next one,
and pick the easing: it applies to that move. The field shows the easing of
the move the playhead is in, and is greyed out before a clip's first
keyframe and from its last keyframe on, where nothing moves. Choosing an
easing doesn't need reframe authoring armed.

To set the easing of many keyframes at once, select them on the clip's key
lane (see [Changing and deleting
keyframes](#changing-and-deleting-keyframes)), or click a keyframe of a group
to select the whole group, and pick the easing: it applies to every selected
keyframe, in one step to undo. The field shows **Mixed** while the selected
keyframes have different easings.

New keyframes, and the keyframes **Track subject** sets, are smooth. A
keyframe keeps its easing when you change its view. Keyframes from a project
made before **Smooth** was added keep their easing, **Linear** for most: select
them and pick **Smooth** to change them. A project with smooth moves can't be
opened by version 0.15.0 or older.

### Grouping keyframes

A **keyframe group** is a set of keyframes with a transform on top of them:
the **Group yaw**, **Group pitch**, **Group roll** and **Group zoom**
fields in the **Reframe** section, or the viewport's drag and zoom while
the group is selected, turn and zoom every keyframe in the group at once.
Track subject puts the keyframes it sets into a group, so you can offset
the tracked path -- framing the subject off-centre, or zooming out a little
-- without touching the keyframes it made; tracking again inside a group
writes into it, so the framing stays.

- **Select a group:** click any of its keyframes. The whole group is
  selected, shown by a box around its diamonds, and the **Group** fields
  appear in the **Reframe** section.
- **Select one keyframe of a group:** click it again. Now the fields edit
  that keyframe alone, with the group's offset still applied on top; click
  it once more to select the whole group again.
- **Offset and zoom the group:** drag in the viewport (or zoom with the
  wheel), or use the **Group** fields. The offset turns the view about its
  own axes -- Group yaw moves the picture sideways, Group pitch up or down
  and Group roll turns it in the frame, however the camera is pointed -- and
  Group zoom scales the field of view (100 % leaves it as keyed). They work
  like the view fields: without reframe authoring armed, a change only
  previews in the viewport, and `K` sets the group's offset keyframe at the
  playhead with the offset you see. With reframe authoring armed (`A`),
  every change sets one at once. **Reset** puts the fields back to zero
  (and 100 %). The group's own keyframes never change, so the tracked path
  is never lost. An offset keyframe goes between the group's first and last
  keyframe: with the playhead outside that range, `K` (or a change with
  reframe authoring armed) shows a message and writes nothing.
- **The group's transform keyframes:** a group starts with one offset
  keyframe at its first keyframe, drawn as a small diamond on the group's
  box. Its offset applies to the whole group. Set another with the
  playhead somewhere else -- press `K` with the group selected, or edit
  with reframe authoring armed -- and the offset moves from one to the
  next, easing in between (the **Easing** field sets how that move goes).
- **Pick an offset keyframe:** click its diamond on the group's box. The
  **Easing** field then sets the offset's move, and `Delete` (or **Delete
  offset keyframe** in the clip's right-click menu) removes it.
- **Group keyframes of your own:** select the keyframes in the clip's
  keyframe lane, as you would to delete them, and press `G` (or choose
  **Group keyframes** in the clip's right-click menu). `Shift+G`, or
  **Ungroup keyframes** in the menu, ungroups the selected group and folds
  its offset and zoom into each of its keyframes at its own moment, leaving
  them as ordinary keyframes; a move the offset animated between keyframes
  is then blended between them instead. A group is one unbroken run of
  keyframes: grouping is refused, with a message, if a selected keyframe is
  already in a group (ungroup it first) or if a keyframe between the first
  and the last selected is left out, and ungrouping wants the whole group
  selected. `G` does nothing to an overlay clip's look keyframes.
- **Adding keyframes to a group:** a keyframe you set (`K`, or a drag with
  reframe authoring armed) or paste between two keyframes of a group joins
  it, and pasting onto one of its keyframes keeps it in the group: its view
  is stored under the group's offset, so the offset moves it like the rest.

A keyframe in a group at one end of a move and one outside it at the other
blend between the two views as they show: the group's offset moves its own
end of the move and fades out toward the neighbour. The offset applies as
it is at the playhead wherever a keyframe of the group has a share of the
view, so an offset keyframe set at the playhead always shows. **Distortion**,
**Natural** and **Fisheye** belong to each keyframe, not to the offset: with
a group selected, changing one of them edits the keyframe at the playhead
(its view is saved without the group's offset, which stays on top).
Keyframes you add yourself are not in the group. Deleting keyframes from a
group leaves the rest grouped; the group, with its offset keyframes, goes
when its last keyframe does.

## Track subject

Track subject follows a person, vehicle or other subject through the clip
and sets the keyframes for you, so the camera keeps it in view.

![Track subject following a car: the green box around it, and the progress in the Reframe section](images/reframing-track.jpg)

1. Move the playhead to where tracking should start. The subject has to be
   visible there.
2. Look around in the viewport until the subject is in view.
3. Click **Track subject…** in the **Reframe** section, or press `T`.
   Playback pauses.
4. Drag a box around the subject in the viewport. Fit it closely: a box
   with a lot of background around the subject is easier to lose. (`Esc`
   cancels.)
5. Tracking starts. The viewport plays the clip, with the camera following
   the subject and a box drawn around it: **green** while the tracker is
   sure it has the subject, **red** while it has lost it. The **Reframe**
   section shows how far it has come.
6. Tracking runs to the end of the clip. To stop earlier, click **Stop
   tracking**, or press `Space`, `Esc` or `T`.

The camera only turns to follow the subject. It keeps the field of view,
distortion and roll of the view you drew the box in, so choose the zoom
before you start.

When tracking ends, the tracked path is turned into keyframes, from the
start of tracking to the last frame where the subject was seen. They replace
any keyframes the clip had in that stretch. Keyframes before and after it
stay. The playhead is left at the end of the tracked stretch, and the
edit toolbar says how many seconds and keyframes were tracked.

**If the subject is lost.** When the subject is hidden for a while (behind
a truck, a tree, or out of sight), the box turns red. Tracking goes on and
may find the subject again. If it doesn't, stop it: the keyframes run up to
where the subject was last seen, and the playhead waits there. Move the
playhead to where the subject is visible again and track again from there.

The tracked keyframes are ordinary keyframes, in a group of their own (see
[Grouping keyframes](#grouping-keyframes)). You can change or delete any
of them, add your own, or delete them all and try again. Tracking sets a
lot of keyframes; where it went wrong, drag along the clip's keyframe lane
over that stretch and press `Delete` to clear it (see
[Changing and deleting keyframes](#changing-and-deleting-keyframes)), then
track that part again or set keyframes yourself.

**If Track subject is greyed out.** With a note under the button, the
tracking model is missing from the installation or damaged: install
orbis-reframe again. Without a note, the timeline is empty or an export is
running.

Tracking works on the stabilized picture, so a shaking camera doesn't throw
it off. It works best with a subject that stands out from its background
and isn't too small in the view.

## Split screen

A clip's picture can be split into two or four **panes**, or show one small
pane over a large one. Each pane shows
the same 360° clip from its own direction, with its own keyframes: the road
ahead and the road behind at once, the four sides of the camera, or the ride
with your face in a corner.

![Split screen: a 2 × 2 grid with the top right pane active](images/split-screen.jpg)

1. **Layout**, in the **Split screen** section: one picture or how the
   panes are arranged.
2. **Pane**, in the **Reframe** section: the pane you're steering, the
   *active pane*.
3. The active pane, outlined in the viewport.
4. **Fill panes**: points every pane in its own direction in one go.

### Splitting a clip

1. Move the playhead into the clip, or select it.
2. In the **Split screen** section (settings sidebar, **Video** tab, under
   **Reframe**), pick a **Layout**:

   | Layout | Panes |
   |---|---|
   | **One picture** | No split: the whole picture is one view. |
   | **Side by side** | Left and right. |
   | **Stacked** | Top and bottom. |
   | **Grid (2 × 2)** | Top left, top right, bottom left, bottom right. |
   | **Large + small** | The whole picture, and a small pane over it in a corner. |

The first pane keeps the clip's view and keyframes; if the clip has no
keyframes yet, the first pane gets one at the playhead with the view you
see. Each new pane gets a
keyframe at the playhead that looks away from the first pane's view: back
for two panes; right, left and back for the grid, with opposite views
diagonal. A new pane's field of view is set so that the pane takes in 90°
from side to side.

Each pane has its own shape. The field of view is corner to corner, so a
very wide pane takes in a lot from side to side and little up and down.
Side by side in a 16:9 video, each pane is almost square; stacked, each is
very wide.

### Steering a pane

The **active pane** is the one with the outline in the viewport. Everything
that changes the view acts on it: dragging and the mouse wheel in the
viewport, the **View** buttons, the **Yaw**, **Pitch**, **Roll**,
**Field of view**, **Distortion**, **Natural**, **Fisheye** and **Easing** fields, `K`, `Shift+K` and **Delete all keyframes**, and
**Track subject…**. The keyframe diamonds on the clip are the active
pane's, a drag in the keyframe lane selects only its keyframes, and
`Shift+↓` / `Shift+↑` go to its keyframes.

To make another pane active, click it in the viewport, or pick it under
**Pane** at the top of the **Reframe** section (it's there only while the
clip is split). A press on another pane also starts a drag there, so with reframe
authoring armed you can click and drag in one go. The outline is only in
the viewport, not in the export or a screenshot.

Track subject works in the active pane: draw the box in it, and the
tracked path becomes that pane's keyframes.

**Fill panes**, in the **Split screen** section, sets a keyframe at the
playhead in every pane: the first pane keeps its view, and the others look
back (two panes) or right, left and back (the grid) from it, as when you
first split the clip.

### The divider

**Divider** sets the line between the panes: its width, as a share of the
video's height (0.4 % is about 4 pixels at 1080p; 0 lets the panes touch),
and its colour.

### The small pane

With **Large + small** there is no divider. **Small pane size** sets the small
pane's width, as a share of the picture's width (10 to 50 %); it has the
picture's shape. **Small pane corner** puts it in one of the four corners.
Both are for the whole clip. The first pane is the large one, so a clip keeps
the view it had.

To show another video in a corner instead of a second view of this clip, use
a [picture in picture](picture-in-picture.md).

### Split clips on the timeline

The split belongs to the clip, like its keyframes. At a cut the picture
changes to the next clip's layout. A split clip's halves and a duplicate
keep the split. A transition into or out of a split clip blends the whole
split picture.

Going back to **One picture** keeps the other panes' keyframes: pick the
layout again and they're back. **Edit ▸ Undo** (`Ctrl+Z`) undoes a split
like any other edit.

> **A pane without keyframes is exported looking straight ahead**, like a
> clip without them. The **Reframe** section warns while the playhead is
> in a clip whose active pane has none.

A project with a split clip can't be opened by orbis-reframe versions
before split screen, and one with **Large + small** not by versions before
that layout.

## Flat videos

A flat video on the video track ([The timeline](timeline.md#flat-videos-on-the-video-track))
isn't reframed: there's nothing around it to look at. With one selected, or
under the playhead, the **Reframe** section has one setting instead of the
view and **Track subject…**:

| Fit | What you see |
|---|---|
| **Whole picture, with bars** | The whole video, with black bars where its shape differs from your video's. The default. |
| **Fill the frame, edges cropped** | The video fills the frame; what sticks out at two sides is cut off. |

A flat video isn't split into panes either: the **Split screen** section
has no settings then, and its info icon says why.
