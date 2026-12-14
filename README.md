


# Open Home Speaker

Give a 2016 Google Home a new brain. An ESP32-S3 drives the original top board (12-LED ring, two
microphones, touch ring, light sensor) and an I2S amplifier. A Python server on your computer handles the
wake word (Whisper), the thinking (Gemini with tools) and the voice (Piper, optionally converted with RVC).

Not affiliated with or endorsed by Google.

https://github.com/user-attachments/assets/418f71c2-c93f-4157-8822-78381ac32b1e
* (This demo uses custom character voices that are not included in this project)

## Features

- Two personalities with their own wake word, voice and ring colour; the second one sometimes interrupts
- Tap the ring to talk or to stop a reply, turn your finger around it for volume, auto-dimming LEDs
- Tools: weather, travel time, calendar, smart home, PC diagnostics
- Optional RVC voice conversion

## Parts and wiring

ESP32-S3-WROOM-1 **N16R8**, MAX98357A amplifier, 4 ohm speaker, Google Home top daughterboard
`650-00987-01`, two 5 kOhm resistors and a solid 5 V supply.

| ESP32-S3 | Goes to |
|---|---|
| GPIO4 / 5 / 6 | Amp BCLK / LRC / DIN |
| GPIO11 | Board TP10 (SDA), with 5 kOhm pull-up to 3V3 |
| GPIO12 | Board TP8 (SCL), with 5 kOhm pull-up to 3V3 |
| GPIO13 | Board TP5 (microphone clock) |
| GPIO14 | Board TP6 (microphone data) |
| GPIO42 | Board TP9 (touch interrupt) |
| 3V3 | Board TP12 |
| 5 V supply | Board TP17 and amp VIN |
| GND | Board TP4 or TP13, amp GND, supply GND |

Apply 5 V before or together with 3V3, or the I2C bus will not respond.
Board details: [docs/hardware.md](docs/hardware.md).

## Setup

### Server (Python 3.10 or newer)

```bash
cd server
python -m venv .venv
source .venv/bin/activate        # Windows: .venv\Scripts\activate
pip install -r requirements.txt

cd models
python -m piper.download_voices en_US-lessac-medium en_GB-alan-medium
cd ..

cp .env.example .env             # then add your Gemini API key
python server.py
```

### Firmware (PlatformIO)

```bash
cp src/app/secrets.example.h src/app/secrets.h    # Wi-Fi and the server's IP
pio run -e assistant -t upload
pio device monitor
```

The ring is yellow while connecting, then green. Say "computer" (or "nova" for the second personality),
wait for the blue ring, and ask something.

## Make it yours

| To change | Where |
|---|---|
| Voices | Put Piper `.onnx` + `.onnx.json` files in `server/models`, set `MAIN_PIPER_MODEL` / `ALT_PIPER_MODEL` |
| Wake words, personalities, your name and city | `server/.env` |
| Tools | Add a function in `server/server.py` and list it in `tools=[...]` |
| Chime after the wake word | Add `server/static/chime.wav` |
| Voice conversion | `rvc/` (separate virtual environment, see `rvc/requirements.txt`; bring your own model) |
| Pins, volume, mic, timing | `src/app/app_config.h` |

Calendar needs a `server/token.json` from your own Google OAuth client, and smart home needs Google
Assistant SDK credentials. Both are optional, and those files are git-ignored.

## Testing and troubleshooting

- `python test_rig.py` checks the server; add `--serial COM5` to drive the speaker too.
- `pio run -e speaker_test -t upload`, then `python test_speaker.py -p COM5 all` checks only the amp.
- Serial commands: `status`, `ask <text>`, `mic`, `gain <x>`, `vad <n>`, `vol <0-100>`, `help`.
- **Doesn't hear you:** run `mic` while quiet and while talking, then set `vad` between the two levels.
- **Resets when it starts speaking:** the 5 V supply is sagging. Shorten the power wires, add a
  470 to 1000 uF capacitor, or lower `PLAYBACK_MAX_GAIN`.
- **No ring or touch:** check that 5 V and 3V3 both reach the board, and the pull-ups.

## Security

The server has no password. Run it only on a network you trust and never expose port 5000.
Anyone on that network can use it, including asking it about your calendar or controlling your smart home.
Your spoken questions are sent to Google's Gemini API.

Only load voice conversion models (`.pth`) from a source you trust: loading one can run code on your computer.

## License

[GPL-3.0](LICENSE). Voice models are not included and each has its own license.
