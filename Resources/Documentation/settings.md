## Edit Mode

Running vrecord in edit mode opens a GUI window that allows you to change your recording options and then start digitizing a tape. 

Run edit mode by typing:
```
vrecord -e
```
![vrecord window](../vrecord_settings.png)

After selecting all of your options and clicking "OK," you will be prompted to enter a unique ID for the file. After the ID is entered, the incoming video signal will be recorded to a file with some associated metadata files. When you are finished recording, you can close the vrecord window. If you've set a time limit for capture, the vrecord window will automatically close when the time limit has been reached.

By default, vrecord will create a video file, a framemd5 file (which creates an MD5 hash value [AKA a checksum] for every frame of video), an ffmpeg log, and a capture options log (which records the options that you selected in the GUI like codec and video bit depth). Vrecord will check all FFV1 and uncompressed video files in QuickTime or Matroska wrappers against local [MediaConch](https://mediaarea.net/MediaConch/about.html) policies, and will alert the user if the file does not conform to vrecord and archival standards. Vrecord can also create a [QCTools](https://github.com/bavc/qctools) XML file, which measures characteristics of the video signal, and a PNG file, which provides an easy-to-assess, overarching view of the video signal across time. The QCTools XML can be imported into QCTools for further analysis. 

## Options for Video Capture

All of the options in the vrecord GUI (which appears when running `vrecord -e`), or otherwise in terminal prompts, are explained below. If you want to feel like a college freshman, you can choose "Undeclared" for any of the options below. You will be prompted later to make a choice before the software actually begins recording:

**Select a recording directory** — Choose the location (on an internal or external hard drive) where you want your resulting video files and logs to be saved.

**Select video input** — Choose how the video signal will be entering the capture device. You can receive the video signal through Composite, SDI, Component, or S-Video cables.

NOTE: Setting the video input in Desktop Video Setup to match this option will reduce the likelihood of some dropped frames at the beginning of the capture.

**Select audio input** — Choose how the audio signal will be entering the capture device. You can receive the audio signal through Analog (such as XLR), SDI, or other digital audio cables.  

**Select file format** — Choose the file format that you want the video to be saved in. This is also often called the container.

**Select codec for video** — Choose how you would like the video signal to be encoded digitally. You can choose from some uncompressed, lossless, and lossy codecs.

**Select bit depth for video** — Choose the level of bit depth you would like for your video file. Vrecord supports 10 and 8-bit video capture.

**Select codec for audio** - Choose how you would like the audio signal to be encoded digitally. You can choose between uncompressed or lossless codecs.

**Select audio channel mapping** — Choose how you want the audio to be captured. Currently vrecord captures audio at 24-bits and can only capture 4 tracks. The options are: 
* "2 Stereo Tracks" — For capturing videotape formats that have four tracks which are arranged as stereo pairs.
* "1 Stereo Track (From Channels 1 & 2)" — For capturing videotape formats that have two channels of audio which were recorded as a stereo pair.
* "1 Stereo Track (From Channels 3 & 4)" — Same as above, but creates stereo track from second pair of inputs.
* "Channel 1 -> 1st Track Mono, Channel 2 -> 2nd Track Mono" — For capturing videotapes with audio recorded on Channel 1 only. Vrecord will capture the audio from Channel 1 and create a mono track. 
* "Channel 2 -> 1st Mono, Channel 1 -> 2nd Track Mono" — For capturing videotapes with with audio recorded on Channel 2 only. Vrecord will take the audio from Channel 2 and place it in a Channel 1 mono track. 

**Select timecode format** - vrecord now offers limited timecode support by (1) storing a correct first timecode value within your file, and (2) creating a sidecar .txt that will contain the timecode values, continuous or not, for all video frames. If you are uncertain about the type of historical timecode recorded on your tape, the "Scan timecode formats" button located below this drop-down menu will test your tape and provide useful information. The options for timecode include:
* rp188vitc
* rp188vitc2
* rp188ltc
* rp188any
* vitc
* vitc2
* serial

**Select standard** — Select the television standard of the tape you are digitizing. Currently vrecord only supports NTSC and PAL.

**Select view (for recording)** — Select the display you want to see as you digitize your tape. See [Video Views](#video-views) below for more details.

**Select view (for passthrough)** — Select the display you want to see as you preview your tape before capture. See [Video Views](#video-views) below for more details.

**Create QCTools XML?** — vrecord can create an XML file that contains a measurement of the characteristics of the video signal (such as luminance, color saturation, audio levels, etc.). vrecord can create this file either during capture, or as a post process. The XML will then be compressed using [gzip](https://www.gnu.org/software/gzip/).
* Choosing to create a QCTools XML is highly recommended. These files can be easily imported into QCTools for further analysis and, if you choose this option, vrecord will also (1) analyze the video for potential errors (reporting in your terminal window, post-capture, about the signal's adherence to broadcast range specifications), and (2) use this QCTools data to generate a easy-to-review [image file](https://github.com/amiaopensource/vrecord/blob/master/Resources/Documentation/analog_digitization.md#qc-graphs).

**Frame MD5s** — You can choose to create an MD5 hash value (AKA a checksum) for each frame of video captured. Frame MD5s are strongly recommended, as some dropped-frame errors will not be caught without the hash values. A separate .md5 file with all the hash values will be created along with the video file. Generally choosing to create frame-level MD5s will not slow down or hinder the capture of your video. To read more about the value of frame-level MD5s see this article: http://dericed.com/papers/reconsidering-the-checksum-for-audiovisual-preservation/ 

**Embedding logs** — If you select the Matroska file format, vrecord can embed the logs it generates into the Matroska container. Preservation metadata will then be available to the user both as sidecar logs (the vrecord default) and within the file itself. After logs have been attached, you can extract and read them as follows:
* To show a list of attachments to a video file and their IDs, type: `mkvmerge -i [video filename]`
* To extract attachments with IDs 1 through 4, type: `mkvextract [video filename] attachments 1 2 3 4`
* The logs will then be extracted into the directory you're in, where they can be opened with a text editor.

**Set recording time** — Set the amount of time that you would like vrecord to capture for. Enter hours, minutes, and seconds in the three recording time boxes (e.g. `00:33:00` will record for 33 minutes, and `01:03:00` will record for 1 hour, 3 minutes), or leave all three boxes blank to capture indefinitely. When the set time is reached, vrecord will automatically stop recording and shut down. For backwards compatibility, a duration stored in the configuration file as a plain integer or decimal is still read as minutes (e.g. `15` will record for 15 minutes, and `15.75` will record for 15 minutes and 45 seconds).

**Enter the name of the person digitizing this tape** — This field is optional. You can enter the name of the technician digitizing the tape. The name will be written to the capture options log produced at the end of the transfer.

**Invert Second Channel of Audio** — This option allows you to invert the phase of the second channel of audio on ingest. This option is only for rare cases. Use only if you are positive that the audio channels are 180 degrees out of phase!

**Themes (Config tab)** — The Themes tab (found under the Config tab) controls the look of vrecord's settings window. "System" follows your desktop's theme, "Light" forces a light theme, and "Dark" forces a dark theme. Select a theme and click "Apply Theme" to save the choice and reload the settings window with the new look. The theme is stored in the configuration file and reused in future sessions.

**Video Preview (Input Options tab)** — The Video Preview tab is the page the settings window opens on, split into a record side (left) and an output side (right). The record side shows a live preview of the incoming Decklink signal inside the settings window; the preview starts automatically when the window opens and can be toggled off. The preview uses the capture device, so vrecord stops it automatically before recording starts (the device can only be opened by one process at a time). The output side feeds the selected device's output connectors through the Blackmagic SDK: SDI on cards such as the DeckLink SDI 4K, HDMI on HDMI-equipped cards, or analogue outputs on older cards. The relay is on by default and starts with the preview: "Relay live feed to the device output" sends the live input to the output while previewing (video and audio while previewing, and the video continues during a recording). The two panes are fixed positions that populate automatically - the output pane shows the relay feed while it runs, or the file playout when one is playing, or choose a file in the "Select a file to play to the output device" field (in the row with the recording directory) and use "Play / Pause" to send it to the monitor instead. The file is converted on the fly with FFmpeg to the output mode of the selected standard (video size, frame rate, and field order), so files that do not natively match a device output mode still play out correctly. "Play / Pause" cleanly holds the exact playout position when paused and resumes from it, the scrub bar cues a start position (drag and release while stopped, then toggle Play to start there; while playing it restarts at the cued point; the scrub slider spans the whole file and its handle follows playback, the readout beside it shows the matching non-dropframe HH:MM:SS:FF timecode at the file's frame rate while dragging or playing, and releasing the slider cues or seeks that position; a transport row above the scrub bar steps the playout one or a hundred frames back or forward - while playing it seeks by the offset and continues, while paused it jogs the held position and shows that frame in the output pane - and the play/pause control freezes the playout on the current frame and resumes from it without reloading (a jogged cue restarts at the jogged position), with +1s and +3s buttons skipping forward by seconds), and the status line shows the current position and duration. Starting one output stops the other, and on systems with more than one card the output device can be selected separately from the capture device. The main Record button starts a background vrecord capture from this page without closing the window; ending the playback window stops the capture and runs its post-processing, as in the classic flow. The input used is the last input tab you selected (Decklink, DV, or Audio), and both preview panes show lossless raw RGB frames (no JPEG or other compression) at the native frame rate, held one second behind their feeds as a software playout buffer so the display stays smooth.

**Test signal (Video Preview tab, output side)** — The output side of the Video Preview tab also checks the device chain without a source or a file (both the GTK and the Qt6 GUI; there is no separate Output tab): the "Test signal output" tick sits beside "Relay live feed" under the relay output device, and the "Signal and audio generator" box below them holds the pattern and audio choices. "Test signal output" sends the selected colour-bar pattern with the selected audio to the relay output device, converted on the fly. Patterns: SMPTE SD Bars (75%/100%, EG 1 split-field), EBU Bars (75%/100%, Tech 3243 full-field), SMPTE RP 219 "HDTV" Bars (75%, locked to 1080p) and SMPTE RP 219 "UHDTV" Bars (75%, BT.2020, locked to 2160p) built to RP 219-1:2014, and ITU-R BT.2111 HDR Bars in HLG and PQ narrow-range variants (locked to 1080p or 2160p per their names, BT.2020 colorimetry, code values from the BT.2111 tables; sub-black and super-white elements render at their clipped RGB levels). The locked patterns always output progressive at their specified raster with the frame rate taken from the selected standard's family (25 when no standard is selected); switching the pattern or audio while the test signal runs restarts it immediately with the new choice.

**AJA cards (AJA tab, Qt6 version)** — With Input Mode **AJA** (the radio buttons beside Save Settings), Record, Passthrough, Audio Check and the live preview capture from an AJA card instead of a Blackmagic one. The AJA tab lists the cards (the refresh button lists them again) and shows the chosen card's model, serial number, driver and inputs. Its choices: **Video input** (SDI 1-8, HDMI 1-4, Composite, S-Video, Component; inputs the card does not have are greyed out), **Audio input** (Auto follows the video input: SDI or HDMI embedded audio, analog audio for an analog input; or Embedded, HDMI, AES/EBU, Analog), **NTSC setup** for analog NTSC sources (7.5 IRE in North America, 0 IRE in Japan) and **Component levels** for analog component (SMPTE or Betacam). Everything else - the standard (Auto follows the input), bit depth, capture channels (2, 4, 8 or 16), channel mapping, aspect ratio, codec, container and the side files - comes from the Decklink tab, as for a Blackmagic card. The input's start timecode is written into the recording, and with a container other than Matroska each frame's timecode goes into the timecode document. Frames the card drops are repeated (with silence) so the recording keeps its frame rate, and while the card delivers nothing, black frames with silence keep it going; both are counted and reported after the recording. In the configuration file these are `DEVICE_INPUT_CHOICE=4`, `AJA_DEVICE_CHOICE` (the card's serial number), `AJA_DEVICE_NAME`, `AJA_VIDEO_INPUT_CHOICE`, `AJA_AUDIO_INPUT_CHOICE`, `AJA_NTSC_SETUP_CHOICE` and `AJA_COMPONENT_LEVELS_CHOICE`. The card needs AJA's driver (see [Needed Hardware](hardware.md)).

Click "OK" when you are finished with your selections. Vrecord will save all of your selections to a configuration file. If any selections are "Undeclared" vrecord will prompt you in the terminal window to make a choice. 

Vrecord will then prompt you for a unique ID. The ID that you type in will become a prefix for the filename of all the resulting files in that recording session. After entering your unique ID you will be asked to press enter to start recording. Press enter and start playing your tape. The vrecord window will appear. Do not type any keys or click the mouse inside the window while the vrecord is working. 

## Video Views

**Unfiltered mode** — Unfiltered mode display only the playback image in the vrecord window. This option works well to aviod buffer overruns, PTS discontinuties, and crashing for setups that cannot handle the additional processing during capture.

**Visual mode** — Visual mode displays the video feed, the video feed with pixels out of selected range highlighted, the waveform monitor, and the vectorscope in the vrecord window. The video scale (Broadacast Range or Full Range) can be selected in the Config tab.

**Audio + Video** — Audio + Video mode displays similar video information with Visual mode (out of range pixels, waveform monitor and vectorscope) along side scopes for audio information. These include the following seen in the below image:
* Top Row - Graph and numerical value of audio phase, Audio Vectorscope, Video Preview with Audio Bars, Video Vectorscope
* Middle Row - Waveform monitors for video fields
* Bottom Row - Audio frequency spectrogram (combined channels) 
![Alt text](../audioPlusVideoMode-small.png "Vrecord in Audio + Video mode")

**Visual + Numerical mode** — Visual and Numerical mode displays identical views as Visual mode with the addition of numerical values for the characteristics of the video signal in the left sidebar.

![Alt text](../vrecord_visual_numerical_2016-11-22.jpg "Vrecord in Visual + Numerical Mode")

* The numerical values are as follows:

    * Y — Low, high, and average luminance of the video signal. "Diff" means the difference of the luminance between successive frames.
    * U — Low, high, and average of the U channel value of the video signal. "Diff" means the difference of the U value between successive frames.
    * V — Low, high, and average of the V channel value of the video signal. "Diff" means the difference of the V value between successive frames.
    * SAT — Low, high, and average saturation values (sometimes called chroma) of the video signal.
    * HUE — Low, high, and average hue values of the video signal.
    * TOUT — The percentage of pixels that are temporal outliers. Temporal Outliers are pixels which have different values from the pixels above or below them. This is useful for detecting noise in the video signal or other artifacts. However, the number will also increase with fast motion, camera movement, or cuts to different shots.  
    * VREP — The amount of vertical line repetitions in the video. The VREP reading can be useful for detecting video artifacts, dropout, and especially head clogs.
    * BRNG — Percentage of pixels that are in broadcast range. This may be helpful for detecting problems with the video signal such as dropout or if the signal has not been calibrated properly. If BRNG is 0.1 or greater, you probably have an issue.

**Color Matrix mode** — Color Matrix mode displays the video feed as seen through a matrix with hue and saturation differences to aid in calibrating hue and chroma. If the preferred image is not seen in the center square of the matrix, hue and chroma levels may need to be adjusted.

![Alt text](../vrecord_color_matrix_2016-11-22.jpg "Vrecord in Color Matrix Mode")

**Bit Planes mode** — Bit Planes mode allows to display the video according to the bit position of each plane.

**Frame Positioning mode** — A 24x16 section of pixels from each corner of field 1 and field 2 is magnified and shown upon a grid. This view can assist in horizontal calibration of the video; for instance, position a 704 pixel wide image to the center of a 720 pixel wide scan.

**Quality Control View mode** — Quality Control View mode can display all the views above, as well as several other quality control tools (waveforms, vectorscopes, and histograms). The menu in QC View shows options tied to keystrokes; pressing the key listed next to the name of the view you want will display that view. This feature means you can switch between several different views during the same transfer. QC View key bindings are as follows:

* Views
  * 1 — Broadcast Range Visual
  * 2 — Full Range Visual
  * 3 — Visual + Numerical
  * 4 — Color Matrix
  * 5 — Bit Planes
  * 6 — Split Fields: Splits a video frame into its two fields (odd lines appear in the top half of the image, even lines in the bottom half). QC View shows these fields in four pairs. Clockwise from top left: entire image, Y-values only, V-values only, U-values only.

  ![Alt text](../vrecord_qcview_splitfields.png "Vrecord: Split Fields view in QC View Mode")

* Other tools to monitor video transfer
  * 7 — Color waveform: Full-screen waveform rendered in the actual color values of the signal.
  * 8 — Overlaid waveform: The above, but overlaid on the video signal.
  * 9 — Color vectorscope: Full-screen vectorscope rendered in the actual color values of the signal.
  * 0 — Overlaid vectorscope: The above, but overlaid on the video signal.
  * o — Oscilloscope: Displays luma and two chroma values for one line in the frame (line is indicated by white dots).
  * h — Histogram: Displays frequency with which values in each channel occur, with one graph per channel (YUV or RGB, depending on input).
  * H — Overlaid histogram: The above, but laid end-to-end and overlaid on the video signal.
* Toggling the display
  * d — Toggle display filter: Switches between Y-only and YUV waveform displays (in views 1-3).
  * w — Toggle waveform filter: Switches between different waveform filters (in views 1-3): "lowpass," "flat," "aflat," "chroma," "color," "acolor." For more information, see [FFmpeg waveform filter documentation](https://ffmpeg.org/ffmpeg-filters.html#waveform).
  * g — Toggle graticule: Switch graticule (the lines and targets on waveforms and vectorscopes) on and off. (Applies in views 1-3 and 7-0.)
  * p — Toggle peak envelope: Switch between options to display the minimum and maximum values recorded by the waveform and vectorscope (in views 1-3). "None" means you won't see the peak values; "instant" means peak values will be highlighted as they occur; "peak" holds peak values across the full transfer for reference; and "peak+instant" combines the two.
  * i — Increase image intensity.
  * I — Decrease image intensity.
  * = — Refresh onscreen display. Useful if menu options disappear.
  * f — Make window fullscreen. (Press 'f' again to exit.)
  * ctrl + s — Turn off the above key assignments to use default mpv key bindings.
  
## Clearing the Configuration File

  By default vrecord saves the choices you made the last time you used the program in a configuration file so that these options are selected the next time you use vrecord. If you would like to clear this configuration file and create a new one type:

  ```
  vrecord -x
  ```
  Vrecord will then prompt you to make selections for video capture and proceed to start recording a new tape. If you want to interrupt vrecord hold down `ctrl + c`.
