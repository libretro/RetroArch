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

## Android controller profiles

Stage loose profiles in `assets/autoconfig/android/` or provide the
`media/autoconfig/android/` checkout at the repository root. The staged
directory takes precedence. Both build paths use the JDK to package only
direct `.cfg` files declaring `input_driver = "android"`. Place the
collection's COPYING notice alongside the android directory. Other driver
directories and a prebuilt `assets/autoconfig.zip` are excluded.

The default APK reads the database without first-run extraction. Gradle
builds can use `-PpackGamepads=false` to install the filtered profiles as
loose files. Without a profile directory, user profiles and built-in
mappings remain available.
