# Phoenix - Android front-end for RetroArch.

- For instructions on importing the project correctly, please see the document, "Building in Eclipse.txt" within the docs folder.

## Optional menu assets

Phoenix Gradle builds omit the staged `assets/assets/` tree and
`assets/assets.zip` by default. Other bundles still use the normal
first-run extraction step. Pass `-PomitMenuAssets=false` to package
the staged menu assets, including when building with the native
font fallback disabled (`HAVE_STROKE_FALLBACK=0`).

Ozone, MaterialUI and monochrome XMB can use built-in fonts and icons.
RGUI and Pix16 include Han and Hangul masks for translated menus.
Use Online Updater → Update Assets for optional artwork, sounds and
broader Han coverage in filenames and playlists.
