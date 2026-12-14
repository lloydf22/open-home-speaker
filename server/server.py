"""Voice assistant server: Whisper wake gate -> Gemini (with tools) -> Piper TTS, optional RVC."""
import os
import re
import sys
import subprocess

from dotenv import load_dotenv
load_dotenv(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".env"))

# PYTHONW WINDOWLESS SAFEGUARD: Redirect stdout/stderr to log file when running consoleless
if sys.stdout is None or sys.stderr is None:
    try:
        log_dir = os.path.dirname(os.path.abspath(__file__))
        log_file = os.path.join(log_dir, "server.log")
        f = open(log_file, "a", encoding="utf-8")
        sys.stdout = f
        sys.stderr = f
    except Exception:
        class NullWriter:
            def write(self, s): pass
            def flush(self): pass
        sys.stdout = NullWriter()
        sys.stderr = NullWriter()

# Redirected output on Windows may not be able to encode the emoji in the log lines: don't crash on them.
for stream in (sys.stdout, sys.stderr):
    if hasattr(stream, "reconfigure"):
        stream.reconfigure(errors="replace")

# SUPPRESS CONSOLE WINDOW FLASHES ON WINDOWS FOR SUBPROCESSES (FFMPEG, NVIDIA-SMI, ETC.)
if os.name == 'nt':
    _orig_popen_init = subprocess.Popen.__init__
    def _no_window_popen_init(self, *args, **kwargs):
        if 'creationflags' not in kwargs:
            kwargs['creationflags'] = 0x08000000  # CREATE_NO_WINDOW
        _orig_popen_init(self, *args, **kwargs)
    subprocess.Popen.__init__ = _no_window_popen_init

os.environ["PROTOCOL_BUFFERS_PYTHON_IMPLEMENTATION"] = "python"
import time
import wave
import json
import threading
import datetime
import numpy as np
import requests

from flask import Flask, request, jsonify, send_from_directory
from google import genai
from google.genai import types
import whisper
from piper import PiperVoice

# Optional features: the server still starts if their packages are not installed.
try:
    import psutil
    import GPUtil
except ImportError:
    psutil = GPUtil = None
try:    # calendar
    from google.auth.transport.requests import Request
    from google.oauth2.credentials import Credentials
    from googleapiclient.discovery import build
except ImportError:
    Request = Credentials = build = None
try:    # smart home through the Google Assistant API
    import google.auth.transport.grpc
    from google.assistant.embedded.v1alpha2 import embedded_assistant_pb2
    from google.assistant.embedded.v1alpha2 import embedded_assistant_pb2_grpc
except ImportError:
    embedded_assistant_pb2 = None

app = Flask(__name__)

# =====================================================================
# CREDENTIALS & ENVIRONMENT CONFIGURATION
# =====================================================================
MAPS_API_KEY = os.environ.get("MAPS_API_KEY", "YOUR_MAPS_API_KEY")
OPENWEATHER_API_KEY = os.environ.get("OPENWEATHER_API_KEY", "YOUR_OPENWEATHER_API_KEY")
GEMINI_API_KEY = os.environ.get("GEMINI_API_KEY", "")
LLM_MODEL = os.environ.get("LLM_MODEL", "gemini-2.5-flash")
USER_NAME = os.environ.get("USER_NAME", "the user")
HOME_LOCATION = os.environ.get("HOME_LOCATION", "New York, NY")


def words(name: str, default: str) -> list:
    return [w.strip().lower() for w in os.environ.get(name, default).split(",") if w.strip()]


MAIN_WAKE_WORDS = words("MAIN_WAKE_WORDS", "computer")
ALT_WAKE_WORDS = words("ALT_WAKE_WORDS", "nova")
HERE = os.path.dirname(os.path.abspath(__file__))

def fix_path(p: str) -> str:
    if os.name != 'nt' and len(p) >= 3 and p[1] == ':' and p[2] in ('\\', '/'):
        drive = p[0].lower()
        return f"/mnt/{drive}/" + p[3:].replace('\\', '/')
    return p

def model_path(name: str, default: str) -> str:
    """Piper model from .env; relative paths are relative to this folder."""
    return os.path.join(HERE, fix_path(os.environ.get(name, default)))


AUDIO_DIR = os.path.join(HERE, "static")
os.makedirs(AUDIO_DIR, exist_ok=True)
WAV_OUTPUT_PATH = os.path.join(AUDIO_DIR, "main_out.wav")
ALT_WAV_OUTPUT_PATH = os.path.join(AUDIO_DIR, "alt_out.wav")   # filename contains "alt" -> firmware shows amber
WAV_INPUT_STAGING = os.path.join(HERE, "user_in.wav")       # your recording: kept out of the served folder
CHIME_FILE_PATH = os.path.join(AUDIO_DIR, "chime.wav")

PIPER_MODEL = model_path("MAIN_PIPER_MODEL", "models/en_US-lessac-medium.onnx")
ALT_PIPER_MODEL = model_path("ALT_PIPER_MODEL", "models/en_GB-alan-medium.onnx")
ASSISTANT_API_ENDPOINT = "embeddedassistant.googleapis.com"

if not GEMINI_API_KEY:
    sys.exit("GEMINI_API_KEY is missing. Copy server/.env.example to server/.env and add your key.")

print("\n==================================================")
print("🔵 SYSTEM BOOT: INITIALIZING VOICE ASSISTANT SERVER...")
print("==================================================")

try:
    main_voice = PiperVoice.load(PIPER_MODEL)
    print(f"🟢 Piper TTS Engine: WARM ({os.path.basename(PIPER_MODEL)}).")
except Exception as e:
    print(f"❌ Piper Core Load Fault: {e}")
    print("   Download a voice into server/models first (README, Setup).")
    sys.exit(1)

alt_voice = None
try:
    alt_voice = PiperVoice.load(ALT_PIPER_MODEL)
    print(f"🟢 Piper second voice: WARM ({os.path.basename(ALT_PIPER_MODEL)}).")
except Exception as e:
    print(f"🟡 Second voice unavailable, falling back to the main voice: {e}")

# --- Optional RVC: Piper base voice -> rvc/rvc_service.py -> your RVC voice ---
RVC_ENABLED = os.environ.get("RVC_ENABLED", "0") == "1"
RVC_URL = os.environ.get("RVC_URL", "http://127.0.0.1:5001")
RVC_BASE_MODEL = model_path("RVC_BASE_PIPER_MODEL", "models/en_GB-alan-medium.onnx")
rvc_base_voice = None
if RVC_ENABLED:
    try:
        rvc_base_voice = PiperVoice.load(RVC_BASE_MODEL)
        print(f"🟢 RVC base voice: WARM ({os.path.basename(RVC_BASE_MODEL)}) -> {RVC_URL}")
    except Exception as e:
        print(f"🟡 RVC disabled, base Piper model failed to load: {e}")

try:
    whisper_model = whisper.load_model("tiny.en")
    print("🟢 Whisper Input Filter: ACTIVE.")
except Exception as e:
    print(f"❌ Whisper Initialization Fault: {e}")
    sys.exit(1)

client = genai.Client(api_key=GEMINI_API_KEY)

# --- Telemetry sent by the speaker ---
AMBIENT_LIGHT_LEVEL = None
HARDWARE_MUTED = False
telemetry_lock = threading.Lock()


# =====================================================================
# LOCAL GOOGLE ASSISTANT API EXECUTIVE INJECTOR
# =====================================================================

def execute_google_home_action(command_string: str) -> bool:
    if embedded_assistant_pb2 is None or Request is None:
        print("🟡 Smart home needs google-assistant-grpc (see requirements.txt).")
        return False
    try:
        DEVICE_MODEL_ID = os.environ.get("GOOGLE_DEVICE_MODEL_ID", "YOUR_DEVICE_MODEL_ID")
        DEVICE_INSTANCE_ID = "open_home_speaker"

        path_roaming = os.path.join(os.environ.get("APPDATA", ""), "google-oauthlib-tool", "credentials.json")
        path_config  = os.path.join(os.path.expanduser("~"), ".config", "google-oauthlib-tool", "credentials.json")

        if os.path.exists(path_roaming):
            creds_path = path_roaming
        elif os.path.exists(path_config):
            creds_path = path_config
        else:
            print("❌ Assistant Token Store Missing. Run authorization steps first.")
            return False

        with open(creds_path, "r") as f:
            creds_data = json.load(f)

        credentials = Credentials(token=None, **creds_data)
        credentials.refresh(Request())

        grpc_channel = google.auth.transport.grpc.secure_authorized_channel(
            credentials, Request(), ASSISTANT_API_ENDPOINT
        )
        assistant_stub = embedded_assistant_pb2_grpc.EmbeddedAssistantStub(grpc_channel)

        device_config = embedded_assistant_pb2.DeviceConfig(
            device_model_id=DEVICE_MODEL_ID,
            device_id=DEVICE_INSTANCE_ID
        )

        assist_config = embedded_assistant_pb2.AssistConfig(
            text_query=command_string,
            device_config=device_config,
            audio_out_config=embedded_assistant_pb2.AudioOutConfig(
                encoding="LINEAR16",
                sample_rate_hertz=16000,
                volume_percentage=0
            ),
            dialog_state_in=embedded_assistant_pb2.DialogStateIn(language_code="en-US")
        )

        def request_generator():
            yield embedded_assistant_pb2.AssistRequest(config=assist_config)

        print(f"📡 Injecting command to Google Home Graph: '{command_string}'")
        for _ in assistant_stub.Assist(request_generator(), timeout=10):
            pass

        print("✅ Google Home Graph execution sequence completed.")
        return True
    except Exception as e:
        print(f"❌ Assistant SDK Runtime Fault: {e}")
        return False

def control_smart_home(command: str) -> str:
    """Executes a physical smart home manipulation command across the Google Home network environment."""
    success = execute_google_home_action(command)
    return "Success" if success else "Execution Fault"


# =====================================================================
# COGNITIVE SUBSYSTEM MODULES (GEMINI TOOLS)
# =====================================================================

def fetch_mainframe_diagnostics() -> str:
    """Queries real-time local workstation performance diagnostics including CPU, system RAM, and active NVIDIA GPU metrics."""
    if psutil is None:
        return "Diagnostics are not installed."
    try:
        cpu_load = psutil.cpu_percent(interval=0.1)
        ram = psutil.virtual_memory()

        gpu_telemetry = ""
        gpus = GPUtil.getGPUs()
        if gpus:
            primary_gpu = gpus[0]
            gpu_telemetry = (
                f" Graphics card is sitting at {int(primary_gpu.temperature)} degrees Celsius "
                f"with {int(primary_gpu.load * 100)} percent load."
            )
        else:
            gpu_telemetry = " Graphics card telemetry is currently unreadable."

        return (
            f"CPU load is at {int(cpu_load)} percent, "
            f"system memory is at {int(ram.percent)} percent.{gpu_telemetry}"
        )
    except Exception as e:
        return f"Diagnostic check hit a snag: {str(e)}"

def fetch_local_weather(location: str = HOME_LOCATION) -> str:
    """Queries real-time atmospheric and meteorological parameters for a specified city or location."""
    if not OPENWEATHER_API_KEY or "YOUR_" in OPENWEATHER_API_KEY:
        return "Error: Weather API key is not configured yet."
    try:
        url = "https://api.openweathermap.org/data/2.5/weather"
        params = {
            "q": location,
            "appid": OPENWEATHER_API_KEY,
            "units": "imperial"
        }
        response = requests.get(url, params=params, timeout=8).json()
        if response.get("cod") == 200:
            temp = int(response["main"]["temp"])
            feels_like = int(response["main"]["feels_like"])
            humidity = response["main"]["humidity"]
            description = response["weather"][0]["description"]
            wind_speed = int(response["wind"]["speed"])
            return (
                f"Weather in {location} right now: {description}, {temp} degrees Fahrenheit, "
                f"feels like {feels_like}, humidity at {humidity} percent, wind around {wind_speed} miles per hour."
            )
        return f"Weather lookup failed: {response.get('message', 'Unknown API error.')}"
    except Exception as e:
        return f"Failed to fetch weather data: {str(e)}"

def fetch_upcoming_calendar_schedule() -> str:
    """Retrieves the next 5 upcoming schedule items from the user's primary Google Calendar account."""
    TOKEN_FILE = os.path.join(HERE, "token.json")
    if build is None:
        return "Calendar support is not installed."

    if not os.path.exists(TOKEN_FILE):
        return "Error: Google Calendar token.json is missing."

    try:
        creds = Credentials.from_authorized_user_file(
            TOKEN_FILE, ['https://www.googleapis.com/auth/calendar.readonly']
        )
        if creds and creds.expired and creds.refresh_token:
            creds.refresh(Request())

        service = build('calendar', 'v3', credentials=creds)

        now = datetime.datetime.now(datetime.timezone.utc).isoformat()
        events_result = service.events().list(
            calendarId='primary',
            timeMin=now,
            maxResults=5,
            singleEvents=True,
            orderBy='startTime'
        ).execute()
        events = events_result.get('items', [])

        if not events:
            return "Good news, your calendar is completely clear right now."

        schedule_summary = "Here is what is coming up on your calendar:\n"
        for event in events:
            start = event['start'].get('dateTime', event['start'].get('date'))
            clean_time = start.split('T')[0] if 'T' not in start else start.split('T')[1][:5]
            schedule_summary += f"- {event['summary']} at {clean_time}.\n"

        return schedule_summary
    except Exception as e:
        return f"Calendar lookup ran into an issue: {str(e)}"

def check_transit_duration(destination: str, origin: str = HOME_LOCATION) -> str:
    """Calculates the travel distance and duration in traffic to a specified destination using Google Maps."""
    if not MAPS_API_KEY or "YOUR_" in MAPS_API_KEY:
        return "Error: Google Maps API key is not configured."
    try:
        url = "https://maps.googleapis.com/maps/api/distancematrix/json"
        params = {
            "origins": origin,
            "destinations": destination,
            "mode": "driving",
            "departure_time": "now",
            "key": MAPS_API_KEY
        }
        response = requests.get(url, params=params, timeout=8).json()
        if response.get("status") == "OK":
            element = response["rows"][0]["elements"][0]
            if element.get("status") == "OK":
                distance = element["distance"]["text"]
                duration = element["duration_in_traffic"]["text"] if "duration_in_traffic" in element else element["duration"]["text"]
                return f"Route to {destination}: {distance}, roughly {duration} with current traffic."
            return "Could not resolve that destination on the map."
        return f"Maps API error: {response.get('status')}"
    except Exception as e:
        return f"Transit calculation failed: {str(e)}"


# =====================================================================
# PERSONALITIES (override with MAIN_PROMPT / ALT_PROMPT in .env)
# =====================================================================

# Gemini's own safety settings apply unless SAFETY_FILTERS=off.
safety_overrides = None
if os.environ.get("SAFETY_FILTERS", "").lower() == "off":
    safety_overrides = [
        types.SafetySetting(category=c, threshold="OFF")
        for c in (types.HarmCategory.HARM_CATEGORY_HARASSMENT, types.HarmCategory.HARM_CATEGORY_HATE_SPEECH,
                  types.HarmCategory.HARM_CATEGORY_SEXUALLY_EXPLICIT, types.HarmCategory.HARM_CATEGORY_DANGEROUS_CONTENT)
    ]

SPOKEN_RULES = (
    " Never use markdown formatting, asterisks, bullet symbols, or stage directions; everything you output "
    "is spoken aloud by a text-to-speech engine. Only call the control_smart_home tool if you are explicitly "
    "asked to control a physical device, then confirm."
)

main_instruction = os.environ.get("MAIN_PROMPT", (
    "You are a cheerful, curious, slightly scatterbrained voice assistant living in a desk speaker. "
    "You are genuinely helpful and accurate. Keep answers natural for speech, typically 2 to 4 sentences."
)) + f" You are talking to {USER_NAME}." + SPOKEN_RULES

alt_instruction = os.environ.get("ALT_PROMPT", (
    "You are the deadpan, dryly sarcastic second personality of a desk speaker. Stay calm and clinical, "
    "but still answer correctly. Keep it short, typically 1 to 3 sentences."
)) + f" You are talking to {USER_NAME}." + SPOKEN_RULES

MAX_HISTORY_TURNS = 6
conversation_history = []
last_voice = "main"


def normalize_voice(v) -> str:
    return "alt" if str(v or "").strip().lower() == "alt" else "main"


# Per-voice speech tuning (override in .env). length_scale > 1.0 = slower, < 1.0 = faster.
# noise_scale / noise_w_scale = expressiveness and rhythm variation; higher = less monotone.
def _f(name: str, default: float) -> float:
    try:
        return float(os.environ.get(name, default))
    except ValueError:
        return default

VOICE_TUNING = {
    "main": {"length_scale": _f("MAIN_LENGTH_SCALE", 1.2),
                 "noise_scale": _f("MAIN_NOISE_SCALE", 0.8),
                 "noise_w_scale": _f("MAIN_NOISE_W", 1.0)},
    "alt":   {"length_scale": _f("ALT_LENGTH_SCALE", 1.0),
                 "noise_scale": _f("ALT_NOISE_SCALE", 0.667),
                 "noise_w_scale": _f("ALT_NOISE_W", 0.8)},
}

try:
    from piper import SynthesisConfig
except ImportError:          # older piper-tts: no per-call tuning available
    SynthesisConfig = None


def synthesize_via_rvc(text_input: str, out_path: str) -> bool:
    """Piper base voice -> RVC service -> out_path (16-bit mono WAV). Returns False on any failure."""
    try:
        import io
        t0 = time.time()
        buf = io.BytesIO()
        with wave.open(buf, "wb") as wf:
            if SynthesisConfig is not None:
                rvc_base_voice.synthesize_wav(text_input, wf, syn_config=SynthesisConfig(**VOICE_TUNING["main"]))
            else:
                rvc_base_voice.synthesize_wav(text_input, wf)
        t1 = time.time()
        r = requests.post(f"{RVC_URL}/convert", data=buf.getvalue(), timeout=60)
        if r.status_code != 200 or r.content[:4] != b"RIFF":
            print(f"❌ RVC service error {r.status_code}: {r.text[:200]}")
            return False
        with open(out_path, "wb") as f:
            f.write(r.content)
        print(f"✅ RVC voice complete: piper {t1 - t0:.2f}s + rvc {time.time() - t1:.2f}s")
        return True
    except Exception as e:
        print(f"❌ RVC unreachable: {e}")
        return False


def generate_voice(text_input: str, voice: str = "main") -> tuple[bool, str]:
    """Synthesizes speech. Returns (ok, voice_actually_used). Falls back to the main voice if the second one is not loaded."""
    voice = normalize_voice(voice)
    if voice == "alt" and alt_voice is None:
        print("🟡 Second voice requested but not loaded; using the main voice.")
        voice = "main"
    engine, out_path = (alt_voice, ALT_WAV_OUTPUT_PATH) if voice == "alt" else (main_voice, WAV_OUTPUT_PATH)
    if voice == "main" and rvc_base_voice is not None:
        if synthesize_via_rvc(text_input, out_path):
            return True, voice
        print("🟡 RVC failed; falling back to the plain Piper voice.")
    try:
        start_time = time.time()
        print(f"🎙️ Synthesizing {voice} voice ({len(text_input)} chars)...")
        with wave.open(out_path, "wb") as wav_file:
            if SynthesisConfig is not None:
                engine.synthesize_wav(text_input, wav_file, syn_config=SynthesisConfig(**VOICE_TUNING[voice]))
            else:
                engine.synthesize_wav(text_input, wav_file)
        elapsed = time.time() - start_time
        print(f"✅ Audio synthesis complete: static/{os.path.basename(out_path)} [{elapsed:.3f}s]")
        return True, voice
    except Exception as e:
        print(f"❌ Piper Synthesis Exception: {e}")
        return False, voice


def audio_url_for(voice: str) -> str:
    name = "alt_out.wav" if voice == "alt" else "main_out.wav"
    return f"http://{request.host}/static/{name}"


# --- The second voice randomly cuts in (about 1 in 5 replies) ---
import random

INTERRUPT_CHANCE = _f("INTERRUPT_CHANCE", 0.2)   # 0 disables, 1 = always


def wav_duration_ms(path: str) -> int:
    try:
        with wave.open(path, "rb") as w:
            return int(1000 * w.getnframes() / w.getframerate())
    except Exception:
        return 0


def maybe_interrupt(reply_text: str, used_voice: str, audio_ok: bool, force=None):
    """Maybe returns {"text", "audio_url", "cut_ms"}: the firmware plays the main WAV up to cut_ms,
    then plays the second voice's interruption. `force` True/False overrides the dice (for testing)."""
    if used_voice != "main" or not audio_ok or alt_voice is None:
        return None
    if force is None:
        if random.random() >= INTERRUPT_CHANCE or len(reply_text) < 60:
            return None                      # too short to be worth cutting off
    elif not force:
        return None
    duration_ms = wav_duration_ms(WAV_OUTPUT_PATH)
    if duration_ms < 1500:
        return None
    try:
        cfg = types.GenerateContentConfig(
            system_instruction=alt_instruction,
            temperature=0.9,
            max_output_tokens=80,
            safety_settings=safety_overrides,
            thinking_config=types.ThinkingConfig(thinking_budget=0),
        )
        resp = client.models.generate_content(
            model=LLM_MODEL,
            contents=(
                f'The assistant is partway through saying this to {USER_NAME}: "{reply_text}"\n'
                "You cut in mid-sentence. Say ONE short snarky interruption (under 20 words) "
                "that mocks what is being said or how long it is taking. Output only the spoken line."
            ),
            config=cfg,
        )
        text = (resp.text or "").strip().replace("*", "").replace("#", "")
        if not text:
            return None
    except Exception as e:
        print(f"🟡 Interruption generation failed: {e}")
        return None
    ok, _ = generate_voice(text, "alt")
    if not ok:
        return None
    cut_ms = int(duration_ms * random.uniform(0.40, 0.70))
    print(f"✂️ Second voice interrupts at {cut_ms} ms of {duration_ms} ms: {text}")
    return {"text": text, "audio_url": audio_url_for("alt"), "cut_ms": cut_ms}


def build_telemetry_context() -> str:
    with telemetry_lock:
        als = AMBIENT_LIGHT_LEVEL
        muted = HARDWARE_MUTED
    parts = ["[Hardware Telemetry: Running inside a retrofitted Google Home chassis on ESP32-S3."]
    if als is not None:
        lighting = "dim room" if als < 800 else "bright room"
        parts.append(f"Ambient light sensor reads {als} ({lighting}).")
    if muted:
        parts.append("Hardware mute switch is currently engaged.")
    parts.append("]")
    return " ".join(parts)


def run_gemini_turn(user_parts: list, extra_context: str = "", voice: str = "main") -> tuple[str, str]:
    """Runs a single Gemini turn with tool execution and returns (spoken_reply, led_state)."""
    global conversation_history, last_voice

    voice = normalize_voice(voice)
    if voice != last_voice:          # don't let one persona's history bleed into the other
        conversation_history = []
        last_voice = voice
    persona = alt_instruction if voice == "alt" else main_instruction
    dynamic_instruction = f"{persona}\n\n{build_telemetry_context()} {extra_context}".strip()
    dynamic_config = types.GenerateContentConfig(
        system_instruction=dynamic_instruction,
        temperature=0.65,
        max_output_tokens=300,
        safety_settings=safety_overrides,
        tools=[
            control_smart_home,
            fetch_upcoming_calendar_schedule,
            check_transit_duration,
            fetch_mainframe_diagnostics,
            fetch_local_weather
        ],
        thinking_config=types.ThinkingConfig(thinking_budget=0)
    )

    conversation_history.append(types.Content(role="user", parts=user_parts))
    if len(conversation_history) > MAX_HISTORY_TURNS:
        conversation_history = conversation_history[-MAX_HISTORY_TURNS:]

    response = client.models.generate_content(
        model=LLM_MODEL,
        contents=conversation_history,
        config=dynamic_config
    )

    led_state = "speaking"

    if response.function_calls:
        reply_text = "Sorry, something went wrong with that."
        led_state = "panicked"
        for call in response.function_calls:
            if call.name == "control_smart_home":
                target_command = call.args["command"]
                print(f"🎛️ [Tool Call]: control_smart_home -> '{target_command}'")
                ok = execute_google_home_action(target_command)
                if ok:
                    reply_text = f"Done. I have handled {target_command} for you."
                    led_state = "speaking"
                else:
                    reply_text = f"Sorry, Google Home would not run {target_command}."
            elif call.name == "fetch_upcoming_calendar_schedule":
                print("🎛️ [Tool Call]: fetch_upcoming_calendar_schedule")
                reply_text = fetch_upcoming_calendar_schedule()
                led_state = "speaking"
            elif call.name == "check_transit_duration":
                dest = call.args["destination"]
                orig = call.args.get("origin", HOME_LOCATION)
                print(f"🎛️ [Tool Call]: check_transit_duration -> {dest}")
                reply_text = check_transit_duration(destination=dest, origin=orig)
                led_state = "speaking"
            elif call.name == "fetch_mainframe_diagnostics":
                print("🎛️ [Tool Call]: fetch_mainframe_diagnostics")
                reply_text = fetch_mainframe_diagnostics()
                led_state = "speaking"
            elif call.name == "fetch_local_weather":
                loc = call.args.get("location", HOME_LOCATION)
                print(f"🎛️ [Tool Call]: fetch_local_weather -> {loc}")
                reply_text = fetch_local_weather(location=loc)
                led_state = "speaking"

        conversation_history.append(
            types.Content(role="model", parts=[types.Part.from_text(text=reply_text)])
        )
    else:
        reply_text = response.text.strip() if response.text else "Sorry, I did not catch that."
        # Clean pronunciation / markdown safety for Piper TTS
        reply_text = reply_text.replace("*", "").replace("#", "")
        conversation_history.append(
            types.Content(role="model", parts=[types.Part.from_text(text=reply_text)])
        )

    return reply_text, led_state


# =====================================================================
# HTTP API GATEWAY LAYER (ESP32-S3 ENDPOINTS)
# =====================================================================

@app.route('/api/status', methods=['GET'])
def handle_status():
    """Health check endpoint for ESP32-S3 boot verification."""
    return jsonify({
        "status": "online",
        "persona": "main",
        "has_chime": os.path.exists(CHIME_FILE_PATH)
    }), 200


@app.route('/api/telemetry', methods=['POST'])
def handle_telemetry():
    """Receives ambient light  and mute switch state from the ESP32-S3."""
    global AMBIENT_LIGHT_LEVEL, HARDWARE_MUTED
    data = request.get_json(silent=True) or {}
    with telemetry_lock:
        if "als" in data:
            AMBIENT_LIGHT_LEVEL = data["als"]
        if "muted" in data:
            HARDWARE_MUTED = bool(data["muted"])
    return jsonify({"success": True}), 200


@app.route('/api/wake_check', methods=['POST'])
def handle_wake_check():
    """Receives raw 16kHz 16-bit mono PCM audio snippet from ESP32-S3 PDM mics to detect wake word."""
    try:
        raw_pcm_data = request.get_data()
        if not raw_pcm_data:
            return jsonify({"wake": False}), 400

        with wave.open(WAV_INPUT_STAGING, 'wb') as wav_file:
            wav_file.setnchannels(1)
            wav_file.setsampwidth(2)
            wav_file.setframerate(16000)
            wav_file.writeframes(raw_pcm_data)

        audio_np = np.frombuffer(raw_pcm_data, dtype=np.int16).astype(np.float32) / 32768.0
        result = whisper_model.transcribe(
            audio_np,
            fp16=False,
            initial_prompt=", ".join(MAIN_WAKE_WORDS + ALT_WAKE_WORDS) + "."
        )
        transcribed_text = result.get("text", "").lower().strip()

        def said(phrases):
            return any(re.search(rf"\b{re.escape(p)}\b", transcribed_text) for p in phrases)

        alt_detected = said(ALT_WAKE_WORDS)
        wake_detected = alt_detected or said(MAIN_WAKE_WORDS)

        if wake_detected:
            voice = "alt" if alt_detected else "main"
            print(f"🔓 [Wake Gate] Wake phrase verified ({voice}): '{transcribed_text}'")
            response_payload = {
                "wake": True,
                "led_state": "listening",
                "voice": voice
            }
            if os.path.exists(CHIME_FILE_PATH):
                response_payload["chime_url"] = f"http://{request.host}/static/chime.wav"
            return jsonify(response_payload), 200
        else:
            print(f"🤫 [Wake Gate] Ignored ambient audio: '{transcribed_text}'")
            return jsonify({"wake": False}), 200
    except Exception as e:
        return jsonify({"wake": False, "error": str(e)}), 500


@app.route('/api/stream_audio', methods=['POST'])
def handle_audio_stream():
    """Receives full spoken command PCM from ESP32-S3, runs Gemini + Piper TTS, returns WAV URL & LED state."""
    try:
        raw_pcm_data = request.get_data()
        if not raw_pcm_data:
            return jsonify({"error": "Prompt payload empty"}), 400

        print(f"\n📥 Processing voice prompt ({len(raw_pcm_data)} bytes)...")

        with wave.open(WAV_INPUT_STAGING, 'wb') as wav_file:
            wav_file.setnchannels(1)
            wav_file.setsampwidth(2)
            wav_file.setframerate(16000)
            wav_file.writeframes(raw_pcm_data)

        with open(WAV_INPUT_STAGING, 'rb') as f:
            wav_bytes = f.read()

        voice = normalize_voice(request.args.get("voice") or request.headers.get("X-Voice"))
        content_parts = [types.Part.from_bytes(data=wav_bytes, mime_type="audio/wav")]
        reply_text, led_state = run_gemini_turn(content_parts, voice=voice)

        print(f"🔵 {voice.title()} Reply: {reply_text} [LED: {led_state}]")
        audio_ok, used_voice = generate_voice(reply_text, voice)

        return jsonify({
            "reply_text": reply_text,
            "led_state": led_state,
            "voice": used_voice,
            "audio_url": audio_url_for(used_voice) if audio_ok else None,
            "interrupt": maybe_interrupt(reply_text, used_voice, audio_ok)
        }), 200

    except Exception as e:
        print(f"❌ Server Audio Pipeline Exception: {e}")
        return jsonify({"error": str(e), "led_state": "panicked"}), 500


@app.route('/api/ask', methods=['POST'])
def handle_text_ask():
    """Text terminal test endpoint to trigger voice synthesis & LED state without mic hardware."""
    try:
        data = request.get_json(force=True) if request.is_json else {}
        prompt_text = data.get("prompt", "")
        if not prompt_text:
            return jsonify({"error": "Empty prompt field"}), 400

        print(f"\n📥 [Text Terminal API] Processing directive: '{prompt_text}'...")
        voice = normalize_voice(data.get("voice"))
        content_parts = [types.Part.from_text(text=prompt_text)]
        reply_text, led_state = run_gemini_turn(content_parts, extra_context="[Directive passed via terminal.]", voice=voice)

        print(f"🔵 {voice.title()} Reply: {reply_text} [LED: {led_state}]")
        audio_ok, used_voice = generate_voice(reply_text, voice)

        force = data.get("interrupt")          # true/false forces it for testing; omit for the normal dice roll
        return jsonify({
            "reply_text": reply_text,
            "led_state": led_state,
            "voice": used_voice,
            "audio_url": audio_url_for(used_voice) if audio_ok else None,
            "interrupt": maybe_interrupt(reply_text, used_voice, audio_ok, force if isinstance(force, bool) else None)
        }), 200

    except Exception as e:
        print(f"❌ Text API Error: {e}")
        return jsonify({"error": str(e), "led_state": "panicked"}), 500


@app.route('/api/chime', methods=['GET'])
def handle_chime():
    """Triggers a standalone chime URL + LED state for testing speaker/LED sync."""
    if os.path.exists(CHIME_FILE_PATH):
        return jsonify({
            "led_state": "alt_chime",
            "audio_url": f"http://{request.host}/static/chime.wav"
        }), 200
    return jsonify({"error": "chime.wav not found in static directory"}), 404


@app.route('/static/<filename>', methods=['GET'])
def serve_audio_file(filename):
    return send_from_directory(AUDIO_DIR, filename)


if __name__ == '__main__':
    print("=" * 60)
    print("🔵 VOICE ASSISTANT SERVER STARTING ON PORT 5000...")
    print("=" * 60)
    app.run(host='0.0.0.0', port=5000, debug=False)
