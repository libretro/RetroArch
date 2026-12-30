# Phoenix - Android front-end for RetroArch.

- For instructions on importing the project correctly, please see the document, "Building in Eclipse.txt" within the docs folder.

## Building without bundled menu assets

Pass `-PomitMenuAssets=true` to Gradle to omit the staged `assets/assets/`
tree and `assets/assets.zip` from the APK. The default keeps them. Other
bundles still use the normal first-run extraction step.

Keep the default Android native font fallback enabled for this build.
Ozone, MaterialUI and monochrome XMB can use built-in fonts and icons.
RGUI and Pix16 include Han and Hangul masks for translated menus.
Use Online Updater → Update Assets for optional artwork, sounds and
broader Han coverage in filenames and playlists.
