## v0.16.1 (2026-12-30)

### Fix

- **build**: the install guide names Debian Testing's ONNX Runtime package

## v0.16.0 (2026-12-30)

### Feat

- **ui**: a clip's name on the timeline, and its settings taken again
- **ui**: keyframe selection and groups in clip mode
- **ui**: a clip's speed in clip mode
- **ui**: screenshots of a previewed file and its clips
- **ui**: O plays on when a clip is cut from a playing video
- **timeline**: smooth keyframe easing, the default for new keyframes
- **ui**: I and O trim on the timeline too
- **insv**: line up the Insta360 X3's lenses at 3K, more of its modes checked
- **audio**: Wind reduction takes out the rumble and gusts, not the road
- **export**: export a clip cut from a 360 video
- **ui**: a video's clips in the Media tab
- **ui**: clip mode: cut clips from a previewed 360 video
- **core**: clips cut from a 360 video, kept in the project
- **ui**: copy all of a project's media into its folder
- **ui**: copy media from a card into the project's folder
- **insv**: open the Insta360 X3's clips
- **insv**: open the DJI Osmo 360 II's .OSV clips
- **export**: reframe_export takes the large + small split screen
- **render**: split screen with a small pane over a large one

### Fix

- **stitch**: offer lens guards the camera was calibrated with
- **track**: Track subject on a clip with nothing on the timeline
- **track**: no twitches from the tracker's box in the camera's path
- **ui**: the toolbar's in / out buttons cut clips in clip mode
- **playback**: notice a graphics card reset while waiting for it
- **export**: don't crash when the encoder's device can't be referenced
- **playback**: measure again after a graphics card reset
- **track**: keep the subject on long tracks and close passes
- **privacy**: blur a plate whole where it leaves the detector's view
- **stitch**: convert each lens by its own colour tags
- **core**: refuse lens pictures of different sizes
- **ui**: Locate file no longer takes another card's recording
- **export**: keep a Cancel pressed before the export has started
- **privacy**: find a clip's plate scan in a copy of its project
- **core**: Save As copies everything a project names, or changes nothing
- **core**: keep project folders and the project list whole
- **core**: refuse a damaged project instead of opening it with parts gone
- **playback**: wait for the pictures a seek skips on NVIDIA's VA-API
- **playback**: go on when the GPU's decoder fails part-way
- **playback**: don't reopen a clip the card can't decode
- **export**: end the video-writing tools after an error
- **ui**: open a project with hundreds of titles without freezing
- **core**: no serial number in a report on an unknown camera's file
- **playback**: carry on after the graphics card is reset
- **ui**: keep the viewport working after the project library
- **export**: a clip shows its own frames up to the cut, no more
- **privacy**: look for plates from a frame before the clip
- **timeline**: a 360 clip's trims and splits land on frames
- **export**: don't write a clip's first frame twice
- **insv**: open an X4 recording split into several files
- **playback**: redraw a crossfade's layer when the small pane moves

### Refactor

- **ui**: a clip's keyframe lane out of the timeline widget
- **ui**: the sidebar and editing keys go through an edit target
- **core**: one reader and writer for a clip

### Perf

- **stitch**: keep the stitcher's compiled shaders between clips
- **ui**: look title sizes up by hash
- **render**: read frames back through cached memory on Intel

## v0.15.0 (2026-12-22)

### Feat

- **stitch**: analyse VA-API clips' seams in the background
- **stitch**: VA-API- and CPU-decoded clips stitch from GPU lens frames
- **core**: VulkanVideoDecoder takes VA-API and software-decoded pictures
- **ui**: composition guides over the viewport (#101)
- **ui**: viewport drag can grab the picture, not only orbit the camera (#99)
- **ui**: select, group and offset keyframes on the timeline
- **track**: keyframe groups with an offset layer

### Fix

- **playback**: don't hold the cut for a crossfade layer that fell behind
- **stitch**: chart detection gives its freed memory back after each picture
- **core**: destroy the shared Vulkan device before main returns
- **build**: ship the bundled components' own licence notices
- **core**: open the whole take from a later part's proxy
- **core**: destroy the shared Vulkan device at exit
- **render**: make the lens images' views per call, not kept by image handle
- **core**: drop the zero bytes H.264 NAL units end in before decoding
- **ui**: the view turns on over the top instead of stopping at ±89°
- **stab**: a stabilizer's build asks its stop through every long stretch
- **timeline**: a selected clip always holds the playhead
- **ui**: a file previewed from the Media tab takes no keyframes
- **export**: overlays' motion data is read on the export's thread
- **ui**: a notice about an opening clip counts from its first frame
- **insv**: each calibration block goes on the lens field 80 names
- **stab**: a stabilizer's build can be stopped
- **stab**: the stabilizer is built off the GUI thread

### Perf

- **core**: upload a VA-API or software pair's two lenses side by side
- **stitch**: chart detection decodes the clip on the GPU
- **stitch**: read equirect frames into a reused buffer

## v0.14.0 (2026-12-13)

### Feat

- **ui**: start on Windows
- **audio**: play through WASAPI on Windows
- **playback**: decode through VA-API where Vulkan video can't
- **core**: FisheyeDemux decodes on a VA-API device when given one

### Fix

- **render**: a frame read before a grade change doesn't bring the old grade back
- **core**: the RGB conversion runs on one thread again
- **core**: reading a pair allocates no frames of its own again
- **core**: VA-API decodes on one thread
- **export**: the From and To arrows step seconds and set the part
- **ui**: spin box arrows are drawn by the theme
- **ui**: the export's From and To fields take the theme on Windows
- **insv**: clip reports leave out Windows folders too
- **stitch**: read a seam cache file's id through its path
- **core**: the project lock knows its own computer on Windows
- **privacy**: a new scan replaces the saved one on Windows
- **export**: export at constant QP when the driver has no bitrate control

### Refactor

- **ui**: the app's settings through one appSettings()
- **core**: load optional libraries through one portable helper

### Perf

- **core**: the RGB conversion runs on four threads again
- **core**: a decoded frame reaches RGB faster

## v0.13.1 (2026-12-12)

### Fix

- **build**: the AppImage bundles dbus 1.16.6

## v0.13.0 (2026-12-12)

### Feat

- **ui**: open a clip from the command line trimmed to --in and --out
- **insv**: the Insta360 ONE R's 5.7K takes, measured on two cameras
- **insv**: the X4's lens guards, measured, and read from the file
- **insv**: the X4 opens experimentally, with its own row

### Fix

- **audio**: the voice model is ready only when its graphs fit
- **ui**: a tinted icon cut short by a full disk is written again
- **privacy**: an empty plate model counts as missing
- **track**: an empty tracking model counts as missing
- **core**: a reused lens reader cuts a new file to its own lens rects
- **export**: Cancel ends a crossfade layer's wait for its motion data
- **stab**: a file replaced before its motion data is read keeps its read
- **export**: warn about voice modes only for clips the part plays
- **insv**: the ONE R's LOG clips ask for their LUT
- **stitch**: the seam's blend band ends where the video frame does
- **insv**: the ONE R's lens correction is the mean of its two cameras'
- **ui**: Calibrate lenses no longer says it takes every Insta360
- **insv**: the tools time a ONE R's telemetry by its file's tick
- **core**: OpenCV 5 builds again, its moved modules' headers in one place
- **core**: the clip report's format is 2, since guard_fitted went
- **playback**: stitching the frame again no longer undoes a seek
- **timeline**: a clip put on the timeline is selected
- **timeline**: files put on the timeline take the keys there

### Refactor

- **ui**: one check for whether a path to open is a project
- **insv**: the clip keeps the telemetry tick it was read with
- **core**: DJI's lens and GPS conversion in orbis-core
- **core**: the DJI table and attitude track in orbis-core
- **core**: the GoPro table and motion track in orbis-core
- **insv**: the model rows name their fields

### Perf

- **core**: a DJI clip's motion and GPS come from one pass over the file
- **core**: working out a clip's motion can be stopped
- **stab**: the sync measurement and the plate scan take the cached IMU track

## v0.12.0 (2026-12-07)

### Feat

- **ui**: the clip report dialog opens the folder it saved to
- **core**: a clip report can add measurements and pictures
- **core**: a clip report describes a recording without its pictures
- **ui**: a 360 video's own stabilization and colour
- **timeline**: Shift+click adds to the selection; only it looks selected
- **timeline**: delete media files and select several clips
- **stitch**: measure the 360 file previewed from the Media tab too
- **stitch**: a file's stitch settings are its own, kept in the media pool
- **timeline**: Ctrl+drag on a keyframe lane adds or takes out keyframes
- **timeline**: pick a part of the timeline to export
- **export**: export a window of the timeline
- **stab**: read each file's motion data once, in the background
- **timeline**: fast forward a clip at 4x, 8x or 16x

### Fix

- **build**: the AppImage bundles FFmpeg 9.1
- **build**: the AppImage bundles FFmpeg 9.0.3
- **core**: a split recording's refused part says what differs
- **ui**: the Colour section shows the grade of the clip it edits
- **timeline**: the button that picks the part to export is Export range
- **audio**: a voice mode that can't run here is kept and said, not silently skipped
- **export**: a 360 clip's file ending early never moves the clips after it
- **privacy**: plate scans of media inside a project folder survive renaming it
- **core**: the new stitcher's seam choices survive another stitcher being picked
- **privacy**: a failing plate detector fails the scan, never reads as no plates
- **ui**: removing a clip from the disk takes the camera's side files too
- **ui**: a window size saved on a bigger screen comes back no bigger than the screen
- **ui**: the editor's keys act only when the main window has the focus
- **playback**: frames refused for their blur don't hold the clock
- **playback**: the clock waits for a decoder that can't keep up
- **insv**: a GoPro MAX chapter a packet short still counts as full

### Refactor

- **core**: group a clip's per-file stitch settings and measurements

## v0.11.0 (2026-11-29)

### Feat

- **ui**: pick the graphics card under View > Graphics card
- **render**: one GPU choice for the whole app
- **insv**: a GoPro MAX take with a chapter missing leaves a gap or names the file
- **insv**: a GoPro MAX take in chapters opens as one clip
- **insv**: the X4 Air gets its own row in the Insta360 model table
- **ui**: media information shows a GoPro MAX clip's cube strips
- **ui**: the Stitching panel greyed out for a clip the camera stitched
- **stitch**: GoPro MAX stitched from its cubemap, on the GPU
- **core**: GoPro MAX reader — EAC streams, GPMF IMU, .THM/.LRV siblings
- **core**: GPMF telemetry parser and measured GoPro MAX format notes
- **timeline**: paste keyframes from the clip menu
- **timeline**: copy and paste a selection of keyframes
- **timeline**: copy a reframe keyframe and paste it at another time
- **ui**: add media removal shortcuts
- **ui**: remove the camera's proxy and backup files with the clip
- **ui**: remove media files from the file system
- **ui**: remember the window size between starts
- **ui**: a clip from an untested camera says so when it's added
- **stitch**: a new X5 clip starts with the lens guards the camera recorded
- **stitch**: an X5 photo series stitches with the lens guard set
- **stab**: a series of Interval photos is levelled photo by photo
- **insv**: an X5 Interval photo series opens and exports as one clip
- **core**: a clip in parts opens its files as it reaches them, and plays stills
- **ui**: the media pool hides the cameras' backup audio files
- **ui**: Ctrl+wheel zoom on media and project cards, a grid media view
- **core**: three more built-in colour looks
- **timeline**: an overlay clip's look keys in a lane, selected and deleted
- **timeline**: select a stretch of reframe keys in a clip's lane and delete it
- **ui**: a Sharpen tile in the Effects tab and its settings
- **render**: draw a clip's sharpen on every render path
- **core**: sharpen, an unsharp mask on the luma
- **ui**: colour looks in the Effects tab and the clip's Effects section
- **render**: draw a clip's colour look on every render path
- **core**: a clip's colour look, and Black & White built in
- **playback**: offer the preview files when a clip plays slowly
- **playback**: play from the camera's preview files
- **core**: map each lens in the camera's preview file
- **insv**: name the Avata 360's modes 8K, 6K and 4K

### Fix

- **ui**: a restart for the graphics card leaves no file of the old process open
- **render**: a laptop with two GPUs runs everything on the one that decodes
- **insv**: a GoPro MAX chapter goes to the clip that takes it in
- **insv**: the X4 Air reads its lens calibration its own way
- **insv**: a camera filmed in a mode we haven't measured says it's untested
- **ui**: Delete in the Media tab removes its files, not the timeline's
- **stitch**: the GoPro MAX cross-fade spans the overlap, not twice it
- **core**: walk GPMF by GoPro's documented framing
- **insv**: line the GoPro MAX's picture up 10 ms later on the gyro
- **insv**: the GoPro MAX gyro's axis map, measured from the picture
- **timeline**: address the keyframe paste review
- **ui**: keep the file actions disabled for media on the timeline
- **ui**: address the media removal review
- **stitch**: the seam fit sees lenses a degree apart and drops a fit that doesn't help
- **ui**: keep the window's normal size across a maximized close
- **build**: build the bench's shift matrix without Mat_<<
- **insv**: a camera without its own row stitches with no X5-only corrections
- **ui**: the Reframe fields stay put while you edit them during playback
- **ui**: a project opens in one window at a time
- **core**: a recovery file says which save it was made from
- **core**: undo keeps measured sync, seam and lens colour
- **stitch**: an X5 photo series stitches with lens 1 placed for photos
- **stitch**: a photo series' lens colour is measured
- **stitch**: a photo series' seam is measured on photos from all of it
- **stitch**: seam fits stored on the X5's old lens model are measured again
- **stitch**: read each X5 lens's radial model from the other lens's place
- **insv**: a clip's parts follow on to the millisecond
- **ui**: a file's first preview stitches with its own lens-guard profiles
- **ui**: a letter typed in a number field reaches its shortcut
- **playback**: an inset that fails to read a frame tries it again
- **core**: a DJI clip whose metadata can't be read says so
- **build**: the app builds without OpenCV again, and CI checks it
- **build**: the tests that call FFmpeg compile against the FFmpeg they link
- **build**: FFmpeg 7.1 is required, and the install hint is complete
- **build**: a new shader include rebuilds the shaders that use it
- **ui**: a file replaced in place shows the new file's facts
- **ui**: an import that lands during New or Open project is asked about
- **ui**: an import for one project leaves nothing behind in the next
- **ui**: a measurement for one project never lands in the next
- **ui**: a clip opened from the file manager keeps its take's files
- **playback**: an emptied timeline stops playing
- **timeline**: a held drag follows its clip through model changes
- **stitch**: size a kept lens pair by its stream's real picture
- **stitch**: hand FFmpeg the lens frames' real last access
- **stitch**: a GPU stitch that doesn't finish in time is not taken as done
- **stitch**: pair the two lenses' frames by time, not by position
- **export**: never write over a source, and fail cleanly on write errors
- **playback**: a crossfade's layer reads on past a frame too busy to blur
- **stitch**: overlapping privacy blurs never weaken each other
- **stitch**: seeks and resumes find frames by exact time
- **export**: pick overlay and transition pictures in exact time
- **export**: conform the main clip in exact time, not rounded ms
- **stitch**: a read error before an exact seek's target fails the seek
- **playback**: a seek that fails is retried, never read on from before it
- **core**: a frame that fails to convert is an error, not a blank picture
- **core**: a decoder allocation that fails is an error, not a crash
- **export**: a flat clip's failed rewind is an error, not frame 0
- **export**: report read and decode errors instead of ending the clip
- **privacy**: blur up to 256 regions in a frame, never only some of them
- **stitch**: take the shared queue's lock from the start of adoption
- **ui**: the media grid adds on a double-click, not a click
- **stitch**: allow the copy writes the stitch makes into its buffers
- **playback**: a crossfade's layer keeps the source playback lends it
- **ui**: the keypad's Enter adds from the lists again
- **ui**: adding is a double-click, not a click, whatever the desktop says
- **ui**: Media information shows the preview file for DJI clips too

### Refactor

- **insv**: the GoPro cube layout, IMU axes and lag as the reader's data

### Perf

- **playback**: a series of photos plays at about ten photos a second
- **ui**: read media pictures again once the wheel settles, and only bigger

## v0.10.1 (2026-11-16)

### Fix

- **ui**: the Media tab preview shows the camera's marks on a file's first look
- **insv**: the Avata 360's 3000 px modes are a known scale, no warning

## v0.10.0 (2026-11-15)

### Feat

- **track**: track_subject --project tracks in a project clip's stabilization
- **stab**: stabilize the DJI Avata 360 from its fused attitude
- **stitch**: lens masks, where a lens sees its own camera
- **insv**: open the DJI Avata 360's .OSV clips
- **stitch**: a second lens model, the theta-polynomial
- **ui**: a Grain tile in the Effects tab and its settings
- **render**: film grain on every render path
- **core**: film grain, the second video effect
- **ui**: the Effects tab, effects on a clip and its Effects section
- **render**: clip effects on every render path, a vignette first
- **core**: a clip's video effects, starting with a vignette
- **ui**: Fisheye, Mirror ball, Tunnel and Crystal ball view presets
- **render**: Fisheye, the fisheye and the mirror ball
- **ui**: view presets in the Reframe section
- **render**: Natural, the Panini view
- **render**: the globe, distortion past 100 %
- **ui**: highlight marks in the Media tab preview
- **insv**: a file re-written with cuts or a speed change is flagged
- **ui**: Media information lists a split recording's files
- **core**: a split recording with a part gone plays the rest
- **audio**: a split recording's sound plays across the join
- **insv**: a split recording opens as one clip

### Fix

- **ui**: file dialogs show files named in capitals
- **insv**: a cover picture stored as a video stream isn't a lens
- **ui**: key pane 1 when a layout splits a clip without keys
- **privacy**: the plate blur covers its region in every frame and stops flickering
- **insv**: a split recording's -trim copies join each other

### Refactor

- **insv**: keep the camera formats out of orbis-core's core
- **render**: rename the INSV_* environment variables to ORBIS_*
- **insv**: rename the insv:: namespace to orbiscore::
- **insv**: VulkanVideoDecoder runs on a device its caller passes in
- **insv**: move src/insv to lib/orbis-core with its own CMakeLists
- **insv**: read a DJI clip's frame metadata from the clip, not its proxy
- **stitch**: the lens pose is the camera reader's data
- **render**: region outlines follow their arcs
- **audio**: one streaming STFT for the noise filters

## v0.9.1 (2026-11-12)

### Fix

- **build**: the AppImage takes upstream's runtime binary, not our rebuild

## v0.9.0 (2026-11-12)

### Feat

- **insv**: print the extended calibration string in insv_trailer_dump
- **ui**: preview a file from the Media tab
- **timeline**: your own highlight marks, and hiding the camera's
- **timeline**: show the camera's highlight marks
- **stitch**: new clips use the new stitcher
- **stab**: X5 timelapses stabilize from the orientation the camera stores

### Fix

- **ui**: name the Overlay tab in the shortcut help
- **build**: the AppImage needs glibc 2.39, not 2.41
- **calib**: put the chart's corners in the stitch's pixel frame
- **calib**: aim the synthetic chart at project() pixel centres
- **export**: the last frame of an export is shown again
- **render**: titles and gauges no longer depend on what was drawn before
- **render**: the viewport draws from the lenses again after a failed import
- **audio**: read only the audio stream's packets from a clip
- **playback**: a crossfade's other 360 clip reads playback's own decode
- **stitch**: a stitch source can be told to decode on the CPU
- **playback**: a frame that fails to read is tried again, not taken as the clip's end
- **render**: the viewport survives having no room for its picture
- **playback**: keep clips on the graphics card only while it has room
- **stitch**: a stitch source can give its graphics memory back while idle
- **stitch**: the new stitcher's lenses meet in a narrow fade, wide where they still differ
- **stitch**: the seam colour blend follows the lenses within a quarter second
- **render**: keep the seam flow texture in GENERAL layout
- **stitch**: keep the seam flow still on bright featureless sky
- **stab**: Horizon lock levels on a swinging camera
- **build**: tell a snapshot.debian.org outage from a missing package
- **stab**: residual_stab reads the exposure record on the camera's clock
- **stab**: take each frame half its exposure before the camera's frame time
- **stab**: take the correction at the frame's exact time, not the rounded ms
- **render**: the equirect reproject wraps its left-edge column properly

### Refactor

- **core**: remove unused code and share duplicated helpers

## v0.8.0 (2026-11-04)

### Feat

- **stab**: slow motion and timelapses follow the time they were filmed in
- **stitch**: the new stitcher takes a low sun's haze out at the seam
- **stitch**: seam_regress measures the new stitcher
- **stitch**: the seam flow on the GPU
- **stitch**: the new stitcher's seam flow
- **stitch**: the camera model's full lens correction, not only a turn
- **stitch**: the camera model's lens 1 turn in the new stitcher
- **stitch**: the new stitcher's seam colour blend
- **stitch**: choose the stitcher per clip, the new one experimental
- **stitch**: calibrate lenses without a project or clip
- **stitch**: calibrate a camera's lenses with a chart on the monitor
- **stitch**: the seam's state from the frames either side, analysed per clip
- **stitch**: match the lenses' colour per clip
- **stab**: hold one direction in Custom stabilization
- **ui**: animate a picture in picture coming on and going off
- **ui**: give the Overlay tab the Overlays library's icon
- **ui**: call the settings sidebar's Title tab Overlay
- **ui**: route gauge seen ahead, heading up
- **ui**: lean dial, G circle and route gauges, {lean} and {g} fields
- **ui**: read clips' GPS and motion off the GUI thread
- **insv**: line the X5's GPS up with the video by the IMU
- **stab**: hold Direction lock's heading by the Antigravity A1's attitude
- **insv**: line the Antigravity A1's GPS up with the video by its speed
- **insv**: show the Antigravity A1's own preview on its cards
- **stab**: level the Antigravity A1 by its flight controller's attitude
- **stab**: measure the Antigravity A1's IMU axis map
- **stitch**: turn each camera's lenses into the picture by its mount
- **insv**: give the Antigravity A1 its own model row

### Fix

- **stitch**: the GPU seam flow tears the picture where its strip wraps round
- **stitch**: a seek measures every frame before it for the seam colour blend
- **stitch**: the depth seam counts only unique matches within its range
- **stitch**: match the lenses' colour where they meet, and follow it
- **stitch**: take a low sun's haze out of one lens at the seam
- **stitch**: match the lenses' colour along the seam, stretch by stretch
- **ui**: one status line for the seam and the lens colour
- **stitch**: match the depth-aware seam on texture, not on glare
- **insv**: find a renamed clip's recording time and proxy
- **playback**: say when the graphics card can't decode a clip's format
- **render**: draw every overlay in the viewport, not five
- **render**: keep a frame's LUTs while it draws
- **ui**: show a route that stays in one place
- **stab**: keep Horizon lock's level out of fast bends and accelerations
- **ui**: keep PlateJobController complete where MainWindow deletes it
- **ui**: say when the selected clip has no sound
- **stitch**: compose the lens extrinsics pitch first, then yaw, then roll
- **insv**: take trailer record ids and sizes from the offsets table
- **test**: make zip LUT fixtures and title checks locale-safe

### Refactor

- **export**: move MainWindow export/screenshot wiring into its own TU
- **ui**: move MainWindow library/open-project wiring into its own TU
- **track**: move MainWindow subject-tracking wiring into its own TU
- **stitch**: move MainWindow stitch/stab wiring into its own TU
- **privacy**: move MainWindow privacy wiring into its own TU

## v0.7.0 (2026-10-28)

### Feat

- **ui**: gauges draw GPS values as a dial, a bar or a heading tape
- **ui**: titles show speed, altitude and heading from the GPS
- **insv**: read the GPS track and its values between fixes
- **ui**: name the tabs Picture in picture and Overlays
- **ui**: date tiles show the date as a field
- **ui**: a title's clock in 24 or 12 hours
- **ui**: titles show the recording time as a running clock
- **ui**: type titles on and off
- **ui**: animated title tiles play while hovered
- **ui**: slide and pop titles in and out
- **ui**: ready-made titles as tiles in the Titles tab
- **ui**: outline, shadow, box, spacing and alignment for titles

### Fix

- **ui**: send FFmpeg's log to the opt-in verbose log
- **ui**: no font size warnings from the title font list
- **export**: say when the video encoder fails, not just its error
- **render**: say when the viewport runs out of graphics memory
- **stitch**: say when a clip decodes or stitches on the CPU

## v0.6.1 (2026-10-25)

### Fix

- **playback**: compare the audio with where the video is now
- **audio**: hold the output clock still while the sound is stopped
- **playback**: seek the audio when the video seek lands, not before
- **insv**: read calibration and LUT numbers regardless of the locale
- **ui**: grey out the Reframe section when there is no clip
- **ui**: grey out the text of disabled widgets
- **ui**: grey out disabled checkboxes and radio buttons

## v0.6.0 (2026-10-24)

### Feat

- **audio**: play sound through miniaudio instead of Qt Multimedia
- **build**: file types for .orp and .insv
- **ui**: Load LUT takes the camera maker's zip
- **render**: Auto eases on to stereographic for tiny planets
- **render**: Auto distortion holds the corners' stretch at 1.5
- **ui**: pick a title's font from a list, the last three on top
- **stitch**: match the lenses' colour along the depth-aware seam
- **stitch**: cut the depth-aware seam where the lenses agree
- **stitch**: fit the lens centre and scale in the seam fine-tune
- **render**: diagonal field of view and per-keyframe distortion
- **ui**: split screen gets its own section in the Video tab
- **ui**: split screen in the viewport and the Reframe section
- **export**: draw a split clip's panes on every render path
- **core**: split screen in the clip model and the project file
- **stab**: Direction lock, a level view that keeps pointing one way

### Fix

- **playback**: a clip without keys starts at its forward view
- **ui**: draw the arrow on drop-down lists
- **timeline**: delete the keyframes a trim or split leaves outside the clip
- **stitch**: keep the depth-aware seam steady between near and far matches
- **ui**: fill every clip section when a project or clip opens
- **stitch**: offer only the lens guards a clip's file has profiles for

### Refactor

- **stitch**: one SeamCorrection for the per-clip seam fine-tune
- **render**: one view projection with a distortion, shared by every path

## v0.5.0 (2026-10-21)

### Feat

- **insv**: give a ONE X2 clip its preview picture
- **core**: keep a ONE X2 clip's second file with it in the project
- **insv**: read the Insta360 ONE X2's two-file 5.7K clips
- **timeline**: click a keyframe diamond to go to it
- **export**: 10-bit export as HEVC Main 10
- **ui**: recognise HLG clips and ship an HLG to Rec.709 LUT
- **insv**: read the X6's focal reference from the file and name its 6K mode
- **stitch**: 10-bit 360 clips (HEVC Main 10)
- **ui**: recognise log clips and ask for their LUT
- **render**: 3D LUTs per clip in the Colour panel

### Fix

- **stab**: turn a ONE X2 clip's gyro the right way
- **ui**: import a ONE X2 take once, from any of its files
- **stitch**: give a failed seam / gyro-sync measurement's reason in words
- **playback**: pick up a media file repaired in place
- **ui**: give each clip its own reason when its measurement fails
- **playback**: leave the path out of every demuxer error
- **playback**: name the file and its clip in the playback error box
- **render**: a transition layer jumps to the frame showing at its time
- **playback**: show the next clip's frame on a step onto a cut
- **timeline**: show a key on a clip's trim-out on its last frame
- **ui**: copy a pasted grade's LUT into the project
- **ui**: list missing files on hidden and muted tracks when a project opens
- **timeline**: no keyframe diamond on a clip's trim-out point
- **playback**: play a missing clip as black and go on past it
- **ui**: name a 360 clip's mode on media cards from its camera's reader
- **ui**: give Export an outgoing arrow instead of the download icon
- **ui**: report a stop at a missing file without a stat per clip switch
- **ui**: say which file and which clip a missing-media error belongs to
- **stitch**: build the ycbcr conversion for the format the decoder produces
- **stitch**: decode lens streams with their own colour matrix and range

### Refactor

- **insv**: decode a clip's lenses from one file or a file each
- **timeline**: one helper for a key's place on the timeline
- **insv**: common camera model -- clips read through one description

### Perf

- **export**: run the Vulkan encoder on the decoders' Vulkan device

## v0.4.0 (2026-10-18)

### Feat

- **export**: skip Vulkan encoders when the device is NVIDIA's
- **export**: try VAAPI before Vulkan video
- **export**: set VBR and quality hints on Vulkan and VA-API encoders
- **export**: ORBIS_ENCODER env var pins the encoder backend
- **export**: probe Vulkan and VA-API encoders when NVENC is absent
- **export**: refuse to export when a source file is missing
- **timeline**: crossfade and dip-to-black transitions at cuts
- **timeline**: keyframe moves start and stop gently
- **ui**: text titles on overlay tracks
- **timeline**: keyframes ease fast to slow or slow to fast
- **timeline**: duplicate a clip from its menu
- **stitch**: lens guards and depth-aware seam per clip
- **timeline**: flat videos on the main track, mixed with 360 clips

### Fix

- **export**: probe each encoder once, off the GUI thread, and say why none works
- **export**: fall back to the next encoder when open fails
- **render**: check the viewport's descriptor set layout, pools and sets
- **build**: link OpenCV 5's features and geometry modules
- **render**: size the stitch descriptor pool from the ycbcr sampler's count
- **render**: build on FFmpeg before 9, name the right queue flag
- **render**: adopt FFmpeg's Vulkan queue with its creation flags
- **insv**: include features2d.hpp for goodFeaturesToTrack
- **export**: missing overlay or sound files block the export too
- **playback**: a cut changes the view and grade on the same frame as the picture
- **ui**: tracking status shows under the Track subject button
- **ui**: a new project starts from a blank view and default settings
- **privacy**: saving removes plate scans no clip uses
- **privacy**: each clip has its own plate scan
- **privacy**: the plate blur shows only on the clip it's on
- **playback**: a flat main-track clip can't be dragged out of place
- **playback**: a flat clip's colour change shows while paused
- **export**: overlay videos decoded at their own size no longer overrun the frame
- **timeline**: draw linked clips' link mark as an icon, not an emoji

### Refactor

- **privacy**: the plate scanner's geometry and quad tracker apart
- **playback**: the decoder thread apart from the controller
- **timeline**: split the timeline widget into layout, paint and input
- **render**: the viewport's renderer apart from its window
- remove dead code found by a whole-build link check
- **render**: stitcher setup apart from its per-frame work
- **ui**: split MainWindow's constructor into its parts
- **timeline**: adding track files out of MainWindow
- **ui**: project saving and its dialogs out of MainWindow
- **ui**: media import and Locate file out of MainWindow
- **export**: render jobs and the export runner out of MainWindow
- **privacy**: the blur's data side out of MainWindow
- **ui**: keyboard shortcut help dialog out of MainWindow
- **ui**: stabilizer cache and clip measurements out of MainWindow

### Perf

- **export**: flat clips export many times faster

## v0.3.0 (2026-10-14)

### Feat

- **timeline**: split the clip at the playhead from the edit toolbar
- **ui**: pick a theme under View ▸ Theme: Ember, Light or Neutral dark
- **core**: autosave unsaved changes to a recovery file
- **ui**: rename and duplicate projects from the project library
- **ui**: notice media files going missing or coming back while the app runs
- **ui**: show each overlay track's layer and move it forward or backward
- **timeline**: fold a video track's sound tracks away under it
- **timeline**: keep unlinked audio in place and own-sound tracks to their source
- **timeline**: tracks in fixed groups, each overlay with its own sound track
- **audio**: an overlay's sound works like a video clip's
- **audio**: Audio tab lists every audio clip of the video clip
- **audio**: Audio tab in three sections
- **audio**: every .insv audio stream on its own track
- **timeline**: edit toolbar above the timeline, centred
- **timeline**: timeline across the full window width
- **ui**: Help ▸ User manual opens the manual on GitHub
- **ui**: player bar under the viewport
- **ui**: settings sidebar in tabs, with collapsible sections
- **ui**: locate a moved or renamed media file
- **ui**: the left sidebar can be resized
- **ui**: left sidebar with the Media tab, the project's media pool
- **ui**: the Ember theme, built from colour tokens
- **ui**: project library start screen and one folder per project
- **insv**: read the camera's stitched thumbnail from the trailer

### Fix

- **ui**: show "1 key" / "3 keys" instead of "key(s)" style plurals
- **ui**: keep the player bar's time moving while Track subject or Blur a plate runs
- **timeline**: keep a folded overlay track folded through undo and redo
- **core**: write a finished sync or seam measurement into the project file
- **ui**: keep a video overlay's frame rate in the media pool
- **timeline**: scroll the tracks while a drag is held at their top or bottom
- **timeline**: name an overlay's track "audio" and indent the mic tracks
- **audio**: move hand-placed mics onto their stream tracks on open
- **core**: opening a project no longer empties the project library
- **ui**: Enter presses a dialog's default button again

### Refactor

- **core**: drop the "micAir" track role alias
- **timeline**: drop the "overlaySound" role alias
- **timeline**: call an overlay's track its audio track in the code too

### Perf

- **ui**: keep the Media tab's thumbnails on disk

## v0.2.0 (2026-10-11)

### Feat

- **timeline**: drop .insv clips from the file manager
- **stab**: set stabilization per clip

### Fix

- **build**: .deb file names without '~', as GitHub serves them

## v0.1.0 (2026-10-10)

### Feat

- orbis-reframe, a 360 video editor for the Insta360 X5
