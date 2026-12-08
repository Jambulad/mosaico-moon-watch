# app_moon_watch

Owns the portable GSP watch face, clock hands, lunar-phase presentation,
location-entry keyboard and the tap-through lunar details view. The same
controller and scene run on device and in the native simulator. Device-specific
networking and persistence are owned by `app_weather`; it publishes snapshots
through `app_moon_watch_set_weather()`.

The controller owns one timer and the GSP application event callback. Create it
from the startup task and keep the GSP UI alive for its entire lifetime. Timer
and event callbacks run on GSP's render task. Weather snapshots may be published
from another task through GSP's queued setters; keep the publisher context alive
until `app_moon_watch_destroy()` succeeds. Teardown requires GSP dispatch to be
quiescent.

The moon phase is calculated from UTC using a synodic-month approximation.
The selected location supplies the local UTC offset and weather; moonrise,
moonset and horizon visibility are not modeled. Weather values are degrees
Celsius and remain unavailable until a location and internet connection exist.

The PC adapter uses deterministic sample weather after a city is entered. It
does not access device Wi-Fi, NVS or the weather service.
