# Replacing FFmpeg

LANChat uses FFmpeg to transcode custom chat-bubble videos to H.264/MP4. It
scales video to fit within 960 × 960, limits it to 30 fps, removes audio, and
chooses a bitrate based on the encoded duration. It tries lower bitrates if
needed to keep the saved and synchronized video under 8 MiB.

## FFmpeg lookup

When a video is selected, LANChat looks for FFmpeg in this order:

1. `ffmpeg.exe` beside `lanchat.exe`.
2. `bin\ffmpeg.exe` inside a direct child directory whose name starts with
   `ffmpeg-`.
3. `ffmpeg.exe` found through the Windows `PATH`.

For a portable install, keep the executable beside LANChat in this layout:

```text
LANChat\
  lanchat.exe
  ffmpeg-<version>\
    bin\
      ffmpeg.exe
```

Keep only one `ffmpeg-*` directory beside `lanchat.exe`; if several match, the
one found first by the filesystem is used. Alternatively, place `ffmpeg.exe`
directly beside `lanchat.exe`, or add its `bin` directory to `PATH`.

## Replacement steps

1. Exit LANChat before replacing FFmpeg.
2. Obtain a Windows x64 FFmpeg build from the
   [FFmpeg download page](https://ffmpeg.org/download.html). A static build is
   recommended for portable use.
3. Extract the build and replace the old `ffmpeg-*` directory, preserving the
   `bin\ffmpeg.exe` layout. Remove or move the old directory so only one
   matching directory remains.
4. Confirm the executable and required H.264 encoder are present:

   ```powershell
   .\ffmpeg-<version>\bin\ffmpeg.exe -hide_banner -version
   .\ffmpeg-<version>\bin\ffmpeg.exe -hide_banner -encoders | findstr /i libx264
   ```

   The encoder list must include `libx264`. LANChat's transcode command uses
   this encoder and writes MP4 output.
5. Start LANChat and test with a short MP4 or WebM chat-bubble video. If FFmpeg
   cannot be found or cannot encode the input, LANChat reports a failure and
   does not send the original video.

Video inputs are limited to 30 MB and 60 seconds. The encoded result is capped
at 8 MiB. For videos longer than 17 seconds, FFmpeg encodes the first 7 seconds
followed by the final 10 seconds, rather than spending the size budget on
content that playback skips.

## License note

The FFmpeg build currently in this workspace identifies itself as GPL v3.
When replacing or redistributing FFmpeg, retain the license and notices that
come with the selected build and follow that build's redistribution terms.
