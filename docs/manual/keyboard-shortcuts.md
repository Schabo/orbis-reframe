# Keyboard shortcuts

All of orbis-reframe's keyboard shortcuts and mouse actions on one page.
In the program, **Help ▸ Keyboard shortcuts** (`F1`) shows the keyboard
shortcuts.

## Playback and moving the playhead

| Key | Does |
|---|---|
| `Space` | Play / pause. |
| `←` / `→` | One frame back / forward (pauses playback). |
| `Shift+←` / `Shift+→` | One second back / forward. |
| `↑` / `↓` | To the previous / next cut or clip edge. |
| `Shift+↑` / `Shift+↓` | To the previous / next reframe keyframe, on any clip. With an overlay clip selected: to its previous / next keyframe instead. |
| `Ctrl+↑` / `Ctrl+↓` | To the previous / next highlight mark, set while recording or by you (see [The timeline](timeline.md#highlight-marks)). |
| `Home` / `End` | To the start / end of the timeline. |
| `Ctrl+G` | Type a time to jump to (the player bar's time display). |
| `J` / `L` | Play slower / faster, `0.25×` to `2×`; `L` also starts playback. Only for watching; the sound plays at `1×` only. |
| `F11` | Full screen on / off (or double-click the picture). `Esc` leaves it too. |
| `Ctrl+Shift+P` | Save a screenshot of the frame at the playhead. |

## Editing

| Key | Does |
|---|---|
| `[` / `]` | Trim: make the clip start / end at the playhead. Works on the selected audio or overlay clip, otherwise on the video clip. |
| `I` / `O` | On the timeline: trim, the same as `[` / `]`. In a 360° video previewed from the **Media** tab: start a clip at the playhead / end the selected clip there; playback goes on. See [Cutting clips from a 360° video](main-window.md#cutting-clips-from-a-360-video). |
| `R` | Restore: give the clip back its full length. Works on the selected audio or overlay clip, otherwise on the video clip. |
| `S` | Split at the playhead: the selected audio or overlay clip, otherwise the video clip. |
| `Ctrl+A` | Select every clip on the timeline: video, overlay and audio clips, also on folded sound tracks. |
| `Delete` or `Backspace` | Delete the keyframes selected in a clip's keyframe lane. Otherwise: delete the selected clip or transition; with nothing selected, the reframe keyframe at the playhead. |
| `Shift+Delete` | Remove the selected clips and move their files to the trash. Asks first. A file that another clip still uses stays. |
| `Ctrl+Shift+Delete` | Remove the selected clips and delete their files for good. Asks first. A file that another clip still uses stays. |
| `M` | Add a highlight mark at the playhead, on the clip under it (in a file previewed from the **Media** tab, on the file). |
| `Shift+M` | Delete the highlight mark at the playhead; one set while recording is hidden. |
| `Esc` | Clear the selection. While picking a part to export (**Export range** on the toolbar above the timeline): stop picking. While drawing a box for Track subject or Blur a plate: cancel it. In full screen: leave full screen. With a clip of a previewed video selected: back to the video. While a Media tab file previews: back to the timeline. |
| `Ctrl+Z` | Undo. |
| `Ctrl+Shift+Z` | Redo. |

## Reframing

| Key | Does |
|---|---|
| `A` | Arm or disarm reframe authoring: while it's on, every drag or zoom in the viewport sets a keyframe. |
| `K` | Set a reframe keyframe at the playhead, with the current view. With an overlay clip selected: set an overlay keyframe instead, with its current position, size and opacity. With a keyframe group (or one of its offset keyframes) selected: set the group's offset keyframe at the playhead, with the offset the view shows -- only from the group's first to its last keyframe; outside that range it shows a message. |
| `Shift+K` | Delete the reframe keyframe at the playhead. With an overlay clip selected: delete its keyframe at the playhead instead. |
| `Ctrl+Shift+K` | Delete all reframe keyframes of the clip under the playhead. With an overlay clip selected: delete all its keyframes instead. |
| `G` | Group the keyframes selected in a clip's keyframe lane, as one group whose transform offsets them together. Refused (with a message) if one of them is already in a group, or if a keyframe between the first and the last selected is left out. Does nothing to an overlay clip's keyframes. |
| `Shift+G` | Ungroup the selected keyframes' group: the group's offset and zoom go into each of its keyframes, which stay where they are. |
| `T` | Track subject: draw a box around the subject. Press again to cancel. While tracking runs, `T`, `Space` or `Esc` stops it. |

## Privacy

| Key | Does |
|---|---|
| `B` | Blur a plate: draw a box around it. Press again to cancel, or to stop following the plate. |

## Timeline view

| Key | Does |
|---|---|
| `Ctrl++` (or `Ctrl+=`) | Zoom in. |
| `Ctrl+-` | Zoom out. |
| `Ctrl+0` | Zoom to fit the whole timeline. |

## Sidebars

| Key | Does |
|---|---|
| `Ctrl+B` | Close or open the left sidebar (**Media**). |
| `Ctrl+Shift+B` | Close or open the right sidebar (the settings). |
| `Alt+1` … `Alt+8` | Show a tab of the settings sidebar, from left to right: Video, Colour & effects, Audio, Picture in picture, Overlay, Transition, Privacy, Media information (opening the sidebar if it's closed). The key of the tab already showing closes the sidebar. |

In the **Media** tab: `Enter` (or a double-click) puts the selected files on
the timeline, `Delete` or `Backspace` removes them from the project's media
(the files stay; a file used on the timeline or a video with clips isn't
removed, and the timeline isn't touched either) or deletes the selected clips
of a video, `Shift+Delete` moves them to the trash and
`Ctrl+Shift+Delete` deletes them from the disk for good (both ask first; see
[The media sidebar](main-window.md#the-media-sidebar)), and `Space` plays
the selected file in the viewport without putting it on the timeline
(again: pause). While a file previews, the
playback keys above move in that file (`↑` / `↓` and `Home` / `End` to its
start and end, `Ctrl+↑` / `Ctrl+↓` to its highlight marks), `M` / `Shift+M`
add and delete the file's marks, `K` and `Shift+K` set and delete no
keyframes (a file previewed takes none), and `Esc` goes back to the
timeline; see
[Previewing a file](main-window.md#previewing-a-file). With a clip cut from
the video selected, they all work on that clip instead (`Delete` in the
strip below the viewport deletes it, or the keyframes selected in its lane). The Media tab keeps
`Delete` and `Space` while it has the focus, from a click in it until you
click the timeline or the viewport, or put files on the timeline (then
`Space` plays the timeline).

## Files

| Key | Does |
|---|---|
| `Ctrl+N` | New project. |
| `Ctrl+O` | Open a project file. |
| `Ctrl+S` | Save the project. |
| `Ctrl+Shift+S` | Save a copy of the project in a new project folder. |
| `Ctrl+E` | Export the video; with a clip of a previewed 360° video selected, that clip. |
| `Ctrl+Q` | Quit. |
| `F1` | Show the keyboard shortcuts. |

In the project library: `Enter` opens the selected project, `F2` renames
it, `Delete` removes it from the list (its files stay), and `Ctrl` + mouse
wheel makes the cards bigger or smaller.

## Media

| Key | Does |
|---|---|
| `Ctrl+I` | Import files into the project's media. |
| `Ctrl+Shift+A` | Add a clip to the timeline. |
| `Ctrl+Shift+M` | Add an audio file. |
| `Ctrl+Shift+V` | Add a picture in picture. |

`Ctrl` + mouse wheel over the **Media** tab makes the files' pictures
bigger or smaller, in the list and in the grid.

When orbis-reframe asks whether to save unsaved changes, `S` saves, `D`
discards them and `Esc` cancels. In the window for choosing where to save a
file, `Alt+S` saves (`Enter` does too).

## Mouse: viewport

| Action | Does |
|---|---|
| Drag | Look around. With reframe authoring armed, sets a keyframe when you let go. **View ▸ Viewport drag ▸ Grab the picture** makes the point under the cursor follow it instead. |
| Mouse wheel | Zoom in / out (field of view). With reframe authoring armed, sets a keyframe. |
| Click a PiP or title | Select it. |
| Drag a PiP or title | Move it. |
| Right-click a privacy blur | Remove it (or, with **Show regions** on, restore a removed one). |

## Mouse: timeline

| Action | Does |
|---|---|
| Click or drag on the ruler | Move the playhead / scrub. |
| Click a clip | Select it. |
| Drag on empty space | Draw a selection rectangle. Every video, overlay and audio clip it touches is selected. `Ctrl`+drag flips the clips it touches: an unselected clip joins, a selected one leaves. |
| `Ctrl`+click a clip | Add it to the selection, or take it out. |
| `Shift`+click a clip | Add the clips from the last clicked clip to this one, the same clips a rectangle between the two would select. Clips picked with `Ctrl` stay selected; another `Shift`+click replaces only that range. |
| Drag a clip | Move it: reorder on the video track; move in time or to another track on audio and overlay tracks (a linked audio clip stays put). |
| Drag a clip's edge | Trim it. |
| Right-click a clip | Its menu acts on every selected clip. Entries that need one clip are greyed out when several are selected. |
| Drag along a video or overlay clip's keyframe lane (its bottom strip; for a clip cut from a previewed video, the lane under the clips) | Select the keyframes in that stretch; `Ctrl`+drag flips the ones it passes over: adds those not selected, takes out those that are. `Delete` or the clip's right-click **Delete keyframes** removes them; **Copy keyframes** copies them; **Paste keyframes** writes the copy at the playhead. Right-clicking one diamond adds **Copy keyframe** to the clip's menu, which copies that keyframe alone. `Esc` or a click on the lane between keyframes clears the selection. Clicking a keyframe of a group selects the whole group; clicking it again selects that keyframe alone. `G` groups the selected keyframes and `Shift+G` ungroups them. A group's offset keyframes are the small diamonds on its box; clicking one selects it and `Delete` removes it. |
| Click a highlight mark's dot | Move the playhead to it. Right-click: delete it (yours) or hide it (set while recording). |
| Right-click an empty spot | Add clips, audio or overlays there; add, rename, move or remove tracks; zoom. |
| Click **M** / **H** in a track header | Mute an audio track (the camera's sound: the *Camera mic* track) / hide an overlay track. |
| Double-click a track name | Rename the track. |
| Drag a track header | Change the order of tracks. |
| `Ctrl` + mouse wheel | Zoom in / out around the pointer. |
| Mouse wheel | Scroll along the timeline, while zoomed in. |
| Mouse wheel over the track names, or `Shift` + mouse wheel | Scroll the tracks up / down, when they don't all fit. |
| Drop files from the file manager | Add `.insv` clips at the nearest cut, flat videos too when dropped on the video track, or audio files and flat videos (as picture in picture) where you drop them (those need a clip on the video track first). |
| Drop a title from the **Overlays** tab | Add a title where you drop it, on an overlay track (needs a clip on the video track first). |
| Drop a transition from the **Transitions** tab | Put it on the cut nearest where you drop it (needs two clips on the video track). |
| Drop an effect from the **Effects** tab | Put it on the clip on the video track you drop it on. |
| Click a transition's box | Select it. Right-click: remove it. |

## When typing in a field

While the cursor is in a number or text field of the settings sidebar, keys
like `Space`, the arrow keys and `Delete` go to the field, not to the
shortcuts above; in a text field the letters do too. In a number field a
letter works as its shortcut, with the number you typed taken first: type a
Pitch of `-45` and press `K`, and the key holds −45°. Press `Enter` or
`Esc`, or click somewhere else, to leave the field. Shortcuts with `Ctrl`
or `Alt` work in fields too.
