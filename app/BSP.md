# Application and BSP boundary

The Linux simulator and BK7258 firmware share `app.c`, `main_ui.c` and
`status_bar.c`. The source lists are defined in `sources.cmake`. Both platforms
initialize their own LVGL display before calling the shared application entry
point. The `ATOMCAM_LCD_ONLY` firmware build excludes full application services;
`app_init_lcd_only(width, height)` also lets the simulator preview that same Home
without initializing storage, input or media.

`app/bsp_*.h` defines the application-facing interfaces. The full simulator
implementations are in `sim/bsp/`:

- `bsp_camera.h`: initialize, capture and release packed BGR24 frames, stop and
  deinitialize. A captured frame is owned by the caller until `bsp_camera_free`.
- `bsp_input.h`: register the application key callback. Report debounced press
  and release transitions in the LVGL event-loop context, not directly from an
  interrupt or another thread. The simulator adapts SDL keyboard events.
- `bsp_storage.h`: initialize storage, list and delete photos and videos. Startup must
  stop if initialization fails. A hardware BSP must verify that internal storage is
  mounted and usable; it must not create a substitute when internal storage is missing.
  External storage is optional. Capacity queries must run asynchronously: totals are
  requested on entering Settings, while free space is requested only after selecting
  the corresponding disk row and pressing Enter. Returned media paths must also be readable by the
  configured LVGL filesystem/image decoder.
- `bsp_photo.h`: save a frame; its callback is synchronous on successful save.
- `bsp_video.h`: start/stop recording and submit packed camera frames. The Linux
  backend owns the encoder process and audio capture.
- `bsp_video_player.h`: open existing video files and poll decoded frames.
  The simulator implements this with `ffmpeg`/`ffplay`.
- `bsp_audio.h`: enumerate MP3 tracks and control audio playback, pause and volume.
- `bsp_settings.h`: read/write configuration data and obtain the current time.
- `bsp_system.h`: platform action when Shutter is pressed on the home screen.

The six keys are Up, Down, Left, Right, Enter and Shutter (Space in the
simulator; SDL also accepts keypad +). Shutter returns from Settings and Gallery.
In Camera, Enter switches between photo and video modes while not recording.
A short Shutter press takes a photo in photo mode, starts recording in video
mode, or takes a photo during recording. Holding Shutter for 1000 ms stops an
active recording; otherwise it returns to the home screen. On the home screen,
Shutter invokes the platform home action; the simulator exits immediately.

Player scans regular `.mp3` files (case-insensitive extension) in the available
external disk's `music/` directory, falling back to the internal disk if the external
disk is absent. It supports up to 256 tracks. Entering Player starts the last selected track, or the first
track if it is unavailable. On the player screen, short Up/Down presses adjust
volume by 5%, and holding either for 1000 ms opens the audio list. Short
Left/Right presses seek backward/forward by 10 seconds; holding either selects
the previous/next track. The player displays elapsed time, total duration and a
progress bar. Enter pauses or resumes, and Shutter stops playback and returns
home. In the list, Up/Down selects a row, Enter switches to
that track and returns, and Shutter returns without changing tracks. The selected
track is saved when leaving Player or closing the application.

The simulator uses `ffplay` for MP3 playback and `ffprobe` to obtain duration;
both must be installed, and an accessible audio output is required. Changing
volume or seeking restarts `ffplay` at an approximately estimated position,
which can cause a brief interruption. Playback does not
continue in the background. The audio backend requires a platform-specific
implementation on MCU targets.

The simulator uses V4L2 with `/dev/video0` by default; `BSP_CAMERA_DEVICE` can
select a different device. The camera requests the largest advertised size
among MJPEG, YUYV and RGB24 formats; the driver may negotiate a different size.
Camera preview and gallery media are fitted to the window while preserving
aspect ratio; unused space remains when the aspect
ratios differ. On startup the simulator creates `./.int_disk/` and `./.ext_disk/`
relative to its working directory. Settings are stored in `.int_disk/app_config.txt`.
Photos and videos go into `photo/` on the disk selected in Settings: Auto (the
default) and External prefer the external disk and fall back to internal if it is
absent; Internal always uses the internal disk. The configured preference is retained
when falling back. Settings also displays each disk's total and available space;
free space shows `?` until Enter is pressed on its row, then a spinner while loading. Repeated presses while a query is pending do not start duplicate queries. The
simulator reports filesystem capacity, so both directories may show the same values
when they reside on the same filesystem. The disk is selected at the start of each capture; removal during
an active recording may interrupt that recording, and subsequent captures fall back.
Existing `./photo/`, `./music/`, and `./app_config.txt` are not migrated automatically. JPEG saving uses libjpeg.
Video recording requires `ffmpeg` with MPEG-4, AAC and ALSA support, and an
available microphone. It records MPEG-4 video and AAC audio in MP4; set
`BSP_AUDIO_DEVICE` to select an ALSA input (the default is `default`). The
simulator gallery uses `ffmpeg` and `ffplay` for video and audio playback, and
`ffprobe` to obtain video duration;
Videos open paused with a first-frame preview. Enter toggles playback/pause,
and Left/Right seek by 10 seconds in either state.
Video and audio run in separate processes, so synchronization and seek position
are approximate. Actual capture and playback depend on accessible audio devices.

To enable the full app on BK7258, implement the corresponding BSP services and
extend the firmware source list and capabilities. Keep hardware callbacks out of
LVGL by delivering input and UI updates on the UI task. Verify mounting, image
decoders and camera/display memory budgets first. Gallery and photo viewing still
use LVGL private image-decoder types from the simulator's pinned 9.6 revision;
port those before enabling the media pages on the SDK's LVGL 9.3.

See [`sim/README.md`](../sim/README.md) for the simulator build and smoke tests.
