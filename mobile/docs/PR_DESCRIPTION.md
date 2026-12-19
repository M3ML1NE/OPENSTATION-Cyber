# feat(mobile): update OpenStation Mobile companion app to 0.2.5

## What

Updates the `mobile/` companion app from 0.1.3 to **0.2.5**.

The app is a native setup shell around the station's existing web UI:

- first-run screen asks for the station IP/host and port;
- checks `GET /api/status` before opening the panel, with a fallback to `/`;
- remembers stations in a local list and supports mDNS discovery (`_http._tcp.`);
- opens the full web panel in a WebView: all 7 sections, WebSocket, APK upload,
  downloads, JS dialogs;
- provides an error screen with retry/change-station actions;
- adapts to phone screens: scrollable top/bottom bars, responsive full/mini player,
  marquee for long track titles, swipe between sections while keeping the icons
  tappable;
- **media card in the Android notification shade**: cover, title, artist,
  progress, prev/play/next, like and Alice, with lockscreen/Bluetooth-headset
  support. The phone does not play audio; it is a remote for the station;
- player layout fix: long track titles scroll instead of pushing the controls
  outside the card at 320–360 px;
- launcher icon: transparent background and logo moved down so it is not clipped.

## Why

The web panel is already the canonical UI (~180 KB JS + WebSocket). A native
rewrite would duplicate all sections and break on every firmware update. The
companion app keeps 100% parity with the station UI, works on different station
revisions and SoCs, and adds only a thin native shell for connection/errors/files
plus the media notification.

## Scope / compatibility

- **App-only**: no firmware, daemon, web UI or station settings are changed.
- Android 6+ (minSdk 23), targetSdk 34, universal APK (no native libs).
- Station side: any OpenStation build exposing `/` and optionally `/api/status`.
- Supported station revisions: 0008/00052 (Intel), 00053 (Realtek/Unisoc);
  app is hardware-agnostic.
- Web UI additions are injected at runtime into the WebView, so the station's
  current 1.6.x UI works without reflashing.
- The experimental Bluetooth remote from the 0.3.x line was removed; this PR
  contains only Wi-Fi/WebView and music notification functionality.

## Testing

- `gradlew.bat clean :app:testDebugUnitTest :app:assembleDebug :app:assembleRelease :app:lintDebug` — success.
- `testDebugUnitTest` — 17/17 tests:
  - 11 address parsing (IPv4, hostname, IPv6, full URL, ports, invalid input);
  - 6 music/assistant state parsing and time formatting.
- `lintDebug` — 0 errors.
- APK: `versionCode 12`, `versionName 0.2.5`, signed with the project release key.
- Live station 1.6.70: `/api/status` and `/ws` return the expected `music` fields;
  cover URL downloads successfully.
- Responsive player check with the station's real DOM/CSS at 320/360/800 px:
  title scrolls, controls stay inside the card, no page overflow.
- APK is not committed; attach it to the GitHub Release.

## Notes

- The station panel has no password; the app is intended for a trusted LAN/VPN.
- HTTP cleartext is allowed for the station; self-signed HTTPS is rejected.
- Please confirm the project license before merging.
