# Security

## Report a vulnerability

Please report it privately: on GitHub, open the **Security** tab of this repository and choose **Report a vulnerability**. If that is not available to you, open an issue that only asks for a private way to get in touch, without any details.

Helpful are the version or commit, your Windows version, what an attacker could do, and steps or a small example. Leave out private data in logs.

Please give the maintainer time to fix it before you publish anything. You are welcome to write about it afterwards.

## What counts

- the local WebSocket between the app and the capture service
- updates: where they come from and how they are checked
- themes: pictures, fonts, style sheets and files from the web
- files and paths: the library, imports, exports, uninstalling
- the signed OBS hook files, how they are checked and started, and which program is captured
- *Recording priority*, which runs the capture service with administrator rights

[Releasing](docs/RELEASING.md#what-protects-an-update) says what protects an update today, and [Themes](docs/THEMES.md#limits) what a theme is allowed to do.

Shard needs no kernel driver, no weaker Windows settings and nothing that gets around anti-cheat. Proposals that need one of them are not accepted.

## Versions

Fixes are made for the latest release and `main`.
