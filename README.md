# Moon_Watch

ESP-Mosaico moon-phase watch built with the portable GSP 1.5.1 UI. The face
shows a ticking analog clock, local date, moon phase and illumination, and
current temperature with today's high and low.

## Development

From the workspace root:

```sh
python mosaico.py project sim --project projects/Moon_Watch --interactive
python mosaico.py project sim --project projects/Moon_Watch --headless --duration 3
```

The simulator starts with Guntakal, India and sample weather. Device Wi-Fi,
location persistence and Open-Meteo requests run only on the ESP-Mosaico.

Use the pinned ESP-IDF environment for builds. For device delivery, use
`python mosaico.py iris system-update --project projects/Moon_Watch`; the
scene includes packaged moon artwork and should be delivered as a system update.

## Location and weather

The default location is Guntakal, India; change it from the watch's location
screen to use another city. The device reads Wi-Fi
credentials from Vibe Mode shared settings and uses Open-Meteo's public
geocoding and forecast APIs for the current temperature, daily high/low and
UTC offset. No API key or GPS is required. The selected city is stored in the
application's NVS namespace; Vibe Mode owns the shared Wi-Fi preferences.

Weather uses Vibe Mode's saved Wi-Fi settings without changing them, and keeps
network requests off the UI task. The chosen city is stored in the app's NVS
partition. The face remains usable offline, showing the last available weather
or placeholders. Location and weather requests disclose the entered city and
coordinates to Open-Meteo over certificate-verified HTTPS. The moon phase and
illumination use a synodic-month approximation; moonrise, moonset and local
horizon visibility are not modeled.

## Components

- `components/app_moon_watch`: portable watch face, clock, lunar details and
  city-entry UI shared by the device and simulator.
- `components/app_weather`: device Wi-Fi, NVS location persistence and weather
  requests.
- `components/app_config`: read-only access to Vibe Mode's shared Wi-Fi settings.
- `components/app_display`: BSP-to-GSP display and optional touch support.
- `main`: application startup and dependency composition.

Keep application modules under `components/app_*`, keep `main` as the
composition root, and do not write Vibe Mode settings or credentials.
