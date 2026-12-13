# Pix16 media acceptance

Build the frontend with pix16 enabled, then run:

```
python3 samples/menu/rgui_media/run.py --driver pix16 movie.mp4
python3 samples/menu/rgui_media/run.py --driver pix16 --external --external-settings movie.mp4
python3 samples/menu/rgui_media/run.py --driver pix16 --continuous movie.mp4
python3 samples/menu/rgui_media/run.py --driver pix16 --browser-image picture.png
python3 samples/menu/rgui_media/run.py --driver pix16 music.flac
```

The harness includes the shipping driver and uses real shared media sessions.
Null video checks lifecycle, controls, statusbar policy and file navigation;
native video also compares movie readbacks after forward/backward seeks.
Use `--video-driver vulkan --threaded --gpu-surface --hardware-decode`
for native GPU import checks. GDI exercises software decode and composition.
`MEDIA_TEST_NEXT` names a second file in the same directory for wheel,
held-direction and previous/next transport checks. `MEDIA_TEST_REINIT=1`
checks video context reset and pause restoration. Audio-track fixtures use
`MEDIA_TEST_AUDIO_TRACKS=1` and a functioning audio device.

`MEDIA_TEST_ARCHIVE_IMAGES=1` takes a ZIP fixture instead of a media file and
checks decoded member pixels through next/previous navigation. The same shared
regression runs with RGUI, Ozone, XMB and MaterialUI.
