# Fonts

`Inter.ttf` is the official variable build of Inter 4.001 (axes `opsz` and
`wght`), converted from WOFF2 to TTF without other changes so it can be memory
mapped. SIL Open Font License 1.1, `licenses/Inter-LICENSE.txt`.

Times and log text use the system's monospace font (`Cascadia Mono`, then
`Consolas` on Windows; the fontconfig `monospace` default on Linux). Scripts
Inter does not cover fall back to system fonts too, so nothing else is bundled.
