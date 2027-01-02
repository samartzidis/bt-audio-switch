# bt-audio-switch

### Bluetooth, equalizer and automatic power on/off for powered monitors

Raspberry Pi Pico W firmware that turns a pair of powered monitors (e.g. M-Audio BX5) into a multi-device switching Bluetooth speaker, which also switches the speakers on and off.

![An Echo Dot streams music over Bluetooth to the audio-switch, and a computer plays through it over USB. It switches the monitors' mains power on with sound and off after 5 minutes of silence, and sends the audio to them over a cable](docs/images/system-overview.svg)

- **Bluetooth audio sink.** An Echo Dot, phone or computer connects over Bluetooth (A2DP, SBC codec, up to 328 kbit/s at 44.1 kHz) and plays audio. The Pico decodes it and sends it over I2S to a PCM5102A DAC, whose line output feeds the monitors.
- **USB speaker.** A computer connected to the Pico's USB port can also play through it, in 16 or 24 bit at 44.1 or 48 kHz, with no driver to install. It is heard while no Bluetooth source plays: one that starts takes over, and the computer comes back when it pauses or disconnects.
- **Automatic speaker power.** A relay switches the monitors' mains power. It turns on when a stream starts or audio is heard, and off after 5 minutes with nothing above the silence threshold. A silent but open stream, which some sources keep up, also counts as nothing playing.
- **One source at a time, last one wins.** When a second paired device connects, the Pico drops the current source and plays the new one. The computer on USB stays connected meanwhile, but is silent while a Bluetooth source plays.
- **Preferred device.** The first device ever paired is the preferred one, unless you choose another, or none, on the settings page. While no source is connected, the Pico tries to connect to it every 30 s, so it comes back by itself after a dropout or once it is in range again. It doesn't after a deliberate disconnect (from that device, or a long press of the button) until that device connects again by itself or the Pico restarts. Forgetting all pairings also clears it; the next device paired becomes the preferred one.
- **Pairing.** The Pico is discoverable only while nothing is paired (first setup) or for 2 minutes after a click of its button. At any other time it refuses new devices. Devices that have paired once connect directly at any time, without it being discoverable.
- **Button.** The Pico's own BOOTSEL button (or an optional push button on GP14). A single click opens the 2-minute pairing window, also while something plays. A long press (3 s) disconnects the current source; the LED then flickers fast while the button stays held. Held on to 10 s, it forgets all pairings, and the LED flickers much faster until the button is released; the Pico is then discoverable for setup again.
- **LED.** Double blink: discoverable. Fast flashing: playing, from Bluetooth or USB. Steady: connected, nothing playing. Short blink every 2 s: waiting for a paired source.
- **Volume.** Sources that support AVRCP absolute volume control it; it is applied digitally before the DAC. Sources that don't, such as an Echo Dot, adjust their own audio and are played at full scale. Each device gets its last volume back when it returns, until the Pico restarts; a device it does not know yet starts at 25 %, unless it sets a volume itself. A computer on USB uses its own volume control and mute. A device that is louder than the others can be turned down on the settings page. With `FIXED_FULL_VOLUME = true` in `src/board.h` it is ignored and the output always plays at full scale, for setting the level on the monitors' own knobs (never use that with headphones).

Built on the Pico SDK 2.3.1 and its BTstack, with no Arduino layer. The firmware is in C\+\+.

## The finished build

The switch sits in the monitors' mains lead: plug in at one end, the speakers' socket at the other, with the Pico W, DAC and relay in a 3D-printed box between them.

![The finished switch: mains plug, box, and the socket for the speakers](docs/images/finished-closed.jpg)

Opened up, the relay has its own compartment with the mains wiring, walled off from the low-voltage side:

![The box opened, with the mains lead and the speakers' socket](docs/images/finished-open.jpg)

Inside, from left: the relay module (mains on its screw terminals: live through the relay, neutral and earth straight through), the PCM5102A DAC with its line output jack, and the Pico W:

![Inside the box: relay compartment, PCM5102A DAC and Pico W](docs/images/finished-inside.jpg)

## Main Components

- PCM5102A digital-to-analog converter module (e.g. [Amazon UK](https://www.amazon.co.uk/dp/B07PMGGMJF))
- Raspberry Pi Pico W board (headerless)
- Arduino 10 A AC relay module, 1-channel with a 5 V coil (e.g. [Amazon UK](https://www.amazon.co.uk/dp/B07CNR7K9B) or [eBay UK](https://www.ebay.co.uk/itm/198824068357))
- 2 mm self-tapping screws of various lengths

Also needed:

- **Speaker cable:** 3.5 mm stereo (TRS) plug to two 1/4" mono (TS) plugs, one into each BX5's TRS input. Don't use a 3.5 mm to single 1/4" stereo cable: a monitor would treat the two channels as one balanced signal.
- **Mains side:** a lead with a plug for mains in and a socket for the speakers (as in the photos), or a panel-mount IEC inlet with a fuse holder and a panel-mount socket. Mains-rated wire (≥ 0.75 mm², preferably 1 mm²) and ferrules for any joints inside the box.
- **Pico power:** a 5 V USB supply, and a micro-USB data cable for flashing.
- **Optional push button** (normally open), e.g. mounted on the box. The Pico's BOOTSEL button already does the job.

## Wiring: DAC to Pico W

PCM5102A module with the 11-pin header (VCC, 3.3V, GND, FLT, DMP, SCL, BCK, DIN, LCK, FMT, XMT):


|DAC pin|Connect to|Pico W pin|
|:---|:---|:---|
|VCC|VBUS (5 V)|40|
|GND|GND|38|
|BCK|GP26|31|
|LCK|GP27|32|
|DIN|GP28|34|
|XMT|DAC 3.3V pin (required: low = muted)|–|
|SCL|GND (DAC or any Pico GND)|–|
|FLT, DMP, FMT|Leave unconnected (the module's resistors hold them low)|–|

LCK must be on the pin after BCK. Before connecting XMT to 3.3V, check with the power off that XMT isn't close to a short to GND. Without the XMT wire the DAC stays silent. If the sound is garbled, measure FMT: it must be at 0 V (I2S format).

## Wiring: relay to Pico W

> **Warning:** this project switches mains voltage. Build it at your own risk; if you aren't qualified to work with mains wiring, don't, or have an electrician do it.

1-channel 5 V relay module HW-482 (relay JQC3F-05VDC-C, contacts 10 A 250 VAC; pins S, \+, −):


|Relay module pin|Connect to|Pico W pin|
|:---|:---|:---|
|S (signal)|GP15|20|
|\+|VBUS (5 V, for the relay coil)|40|
|−|GND|38|


|Relay terminal (mains side)|Connect to|
|:---|:---|
|COM|Live from mains in (after the fuse)|
|NO (normally open)|Live to the speakers' socket|
|NC|Leave unconnected|

GP15 goes high to switch the speakers on (the module switches on with a high input, matching `RELAY_ACTIVE_HIGH = true` in `src/board.h`). Using NO keeps the speakers off whenever the Pico is unpowered or rebooting. Neutral and earth go straight from mains in to the socket, never through the relay.

## Wiring: optional push button

Wire it between GP14 (pin 19) and GND (pin 18); the internal pull-up is used. It does exactly what the BOOTSEL button does. Don't hold BOOTSEL while plugging the Pico in: that starts the USB bootloader instead.

## Setting up

### Testing the relay

Before connecting mains, check the relay on its own: it should click on when audio plays and off after the off delay. Shorten `POWER_OFF_DELAY_MS` in `src/board.h` for the test, so you don't wait 5 minutes for it to switch off.

### Speakers

- Turn the BX5 volume knobs right down before the first test, then bring them up gradually.
- The relay sequences power for you: the monitors come on when audio starts and go off after the off delay. Listen for thumps at switch-on and switch-off, with the volume low at first.
- Hum or digital whine is usually noise from the Pico's USB supply or a ground loop. Try a different USB charger, ideally on the same power strip as the speakers. A USB cable to a computer can cause a ground loop too; then plug the computer into that power strip as well.

### Pairing an Echo Dot

The Pico is discoverable as "Audio Switch", or the name you gave it on the settings page, while nothing is paired yet, and for 2 minutes after a single click of the button (LED double-blinking). In the Alexa app, open the Echo's device settings and choose Bluetooth Devices, then Pair A New Device. Pairing is "Just Works", with no PIN. The first device paired becomes the preferred one, which the Pico reconnects to by itself, so pair your main source first.

Things to check on first use:

- **Alexa's voice responses** normally play through the speakers too, not only music.
- **Clipped starts:** the monitors need a moment to power up, so the first second of audio after a long silence may be lost. The relay already switches on when a stream starts, before any audio has been decoded, which helps if the Echo opens the stream only when it plays.
- **Idle stream:** if the Echo keeps the stream open and sends silence, the speakers still turn off after the off delay, because the decision is based on the audio level. If they never turn off, the source is sending low-level noise: raise `SIGNAL_THRESHOLD` in `src/board.h`.

### Playing from a computer over USB

Connect the Pico's USB port to the computer and choose **Audio Switch (USB)** as its sound output. Windows may choose it by itself the first time; click the speaker icon in the taskbar to change that. Windows 10 and 11 work; macOS and Linux should, but are untested.

- The computer is silent while a Bluetooth source has a stream open. Some sources keep one open without playing anything: disconnect such a source to hear the computer.
- A notification sound from a connected phone can also interrupt the computer briefly.
- The delay is well under 0.1 s, so films stay in sync.
- If the same computer is also connected over Bluetooth, it lists Audio Switch twice, and each entry plays over its own connection.
- To use only Bluetooth, untick **Enabled** next to **This computer** on the settings page. The computer then no longer has Audio Switch (USB) as an output. The settings page still works: it connects again after a few seconds.

## Sound settings

The settings page changes the sound over the Pico's USB port: an equalizer, a leveller that makes quiet speech louder and loud effects quieter, and a width setting that makes stereo seem wider than the speakers. It needs Chrome or Edge on a computer.

![The settings page with everything opened: devices, presets, equalizer with sliders, frequency bars and extra filters, leveller, and width](docs/images/settings-page.png)

1. Connect the Pico's USB port to the computer. A small read-only drive named **AUDIOSWITCH** appears.
2. Open **audio-switch.html** on that drive, press **Connect** and choose the Audio Switch (it may be listed as "USB Serial Device"). If another browser opens, use "Open with" and choose Chrome or Edge.
3. Choose a preset to listen to and adjust it. Changes are heard at once.
4. For the equalizer, use the five sliders. **Extra filters** adds up to four filters with their own frequency and narrowness, for precise changes. The moving bars show the sound as it plays now, after the equalizer and leveller.
5. **Width** makes sounds seem to come from beyond the speakers. It is made for speakers about as far from each other as from you, and works best when you sit centred between them. Speech in the middle and bass don't change. 0 switches it off; too much can make music sound hollow.
6. In the **Devices** list, choose which preset each device uses when it connects. The preset buttons only change what you hear now, until a device connects or another one plays.
7. Press **Save** to keep them after a restart. Saving can interrupt the sound briefly.

It starts with these presets:

- **Flat** leaves the sound untouched.
- **Dialogue** is for movies: clearer voices, louder quiet speech and quieter loud effects.
- **Night** is for listening late or quietly: little deep bass, and an even level.
- **Music** adds a little bass and treble, for music at low to medium volume.

You can adjust, rename and remove all of them except Flat. **Add preset** adds your own, up to 10 presets in total: start with Flat, a built-in preset or a copy of the current one. **Defaults** puts a preset's equalizer back to the built-in preset it came from. Devices that use a preset you remove go back to Flat.

Each Bluetooth device remembers its own preset and switches to it when it connects. New devices start with Flat. The computer on USB has a preset too, and changes to it are heard at once.

The **Devices** list shows this computer, which has a preset, a loudness and a switch for the sound over USB, and all paired devices. There you can name them, turn one down with its Loudness slider, connect or disconnect one, choose the default (preferred) device that the Pico reconnects to, and remove a device, which also unpairs it. Connecting, disconnecting and removing happen at once; press Save to keep the other changes. Names come from the devices themselves when they next connect. Below the list, you can change the Pico's own Bluetooth name (up to 24 characters; empty for "Audio Switch").

Only one program can use the port at a time. If connecting fails, close other programs that use it.

## Documents

- [docs/building.md](docs/building.md): toolchain setup, building, flashing, the debug console

## Layout


|Path|Contents|
|:---|:---|
|`src/main.cpp`|Core 0: speaker power, button, LED, USB (settings page, debug console)|
|`src/bt/`|Core 1: BTstack A2DP sink and AVRCP (`bt.cpp`), BTstack configuration|
|`src/audio/`|I2S output: PIO program and DMA-driven BTstack audio sink; equalizer, width, leveller and limiter (`dsp.*`); frequency bars (`spectrum.*`)|
|`src/settings.*`|Sound settings and the settings page's commands|
|`src/usb.cpp`, `src/usb_drive.*`|USB: serial port, speaker, and the read-only drive with the settings page|
|`src/usb_audio.*`|Audio from the computer, between the USB stack and the output|
|`src/device_names.*`|Names of the paired devices|
|`src/power_ctrl.*`, `src/button.*`, `src/settings.*`, `src/device_names.*`, `src/usb_drive.*`, `src/usb_audio.*`, `src/audio/dsp.*`, `src/audio/spectrum.*`|Pure logic, host-tested|
|`src/board.h`|Pins and tunables (off delay, silence threshold, default volume, built-in sound presets)|
|`web/audio-switch.html`|Settings page, built into the firmware|
|`tests/`|Host unit tests (`sh tests/run_tests.sh` in WSL)|

## Licence notes

BTstack is used under the Raspberry Pi licence that ships with the Pico SDK, which covers its use on Pico W boards. `src/bt/bt.cpp` adapts code from BTstack's `a2dp_sink_demo.c` and keeps its BlueKitchen notice. That notice limits redistribution to personal, non-commercial use.

## Disclaimer

This project is shared as is, for information only, with no warranty of any kind. Building or using it, including the mains wiring, is entirely at your own risk: the author accepts no responsibility for any damage, injury or loss that results. Check that your build complies with the electrical regulations where you live.