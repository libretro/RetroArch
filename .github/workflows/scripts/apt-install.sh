#!/bin/sh
# Installs Ubuntu packages for a CI job, from the job's apt cache when it
# has them.
#
#   apt-install.sh [--no-install-recommends] PACKAGE...
#
# APT_CACHE (default ~/.apt-cache) holds the package lists and the .deb
# files of the last install; actions/cache restores it before this runs
# and saves it after (see apt-cache-key.sh for the key). With it warm the
# packages install without the network: no apt-get update, no download,
# only the unpacking. Cold, or when the cached lists no longer resolve
# (a new runner image), the lists are refreshed and the packages fetched
# into it, under a bound, with the main archive tried when the runner's
# mirror stalls - and the cache is marked to be saved again.
#
# Packages already on the runner are left as they are, and when all of
# them are, nothing is done at all.
set -eu

opts=
while [ $# -gt 0 ]; do
   case $1 in
      --no-install-recommends) opts="$opts $1"; shift ;;
      -*) echo "apt-install.sh: unknown option $1"; exit 2 ;;
      *) break ;;
   esac
done
[ $# -gt 0 ] || { echo "apt-install.sh: no packages"; exit 2; }

# Wine 10's packages keep wineserver in Wine's library directory with
# nothing on the PATH; the jobs start and stop it by name.
wineserver_on_path() {
   command -v wineserver >/dev/null 2>&1 && return 0
   for w in /usr/lib/x86_64-linux-gnu/wine/wineserver /usr/lib/wine/wineserver64 \
            /usr/lib/wine/wineserver /usr/lib/aarch64-linux-gnu/wine/wineserver; do
      if [ -x "$w" ]; then
         sudo ln -sf "$w" /usr/local/bin/wineserver 2>/dev/null || true
         return 0
      fi
   done
   return 0
}
trap wineserver_on_path EXIT
pkgs="$*"
cache=${APT_CACHE:-$HOME/.apt-cache}

if dpkg -s $pkgs >/dev/null 2>&1; then
   echo "apt-install.sh: all present on the runner; nothing to install."
   exit 0
fi

mkdir -p "$cache/archives/partial" "$cache/lists/partial"
dirs="-o Dir::Cache::Archives=$cache/archives -o Dir::State::Lists=$cache/lists"
net="-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30"
# No package may stop the install to ask a question
apt="sudo env DEBIAN_FRONTEND=noninteractive apt-get"

saved() {
   # A later plain apt-get install in the job resolves from the same
   # lists, and the cache action runs as the runner's user
   sudo cp -a "$cache/lists/." /var/lib/apt/lists/
   sudo rm -f /var/lib/apt/lists/.complete /var/lib/apt/lists/.complete-v2 /var/lib/apt/lists/.main-archive
   sudo chown -R "$(id -u):$(id -g)" "$cache"
}

# Cached list filenames are tied to the source URI. Restore the mirror
# choice too, so a cache populated by fallback works on the next fresh VM.
main=archive.ubuntu.com/ubuntu
case $(dpkg --print-architecture) in
   amd64|i386) ;;
   *) main=ports.ubuntu.com/ubuntu-ports ;;
esac
main_archive=0
sources_written=0
use_main_archive() {
   for f in "${APT_SOURCES_LIST:-/etc/apt/sources.list}" "${APT_SOURCES_DIR:-/etc/apt/sources.list.d}"/*; do
      [ -f "$f" ] || continue
      sudo sed -i -e "s#mirror+file:/etc/apt/apt-mirrors.txt#https://$main/#g" \
         -e "s#http[s]\?://azure\.$main#https://$main#g" "$f"
   done
   main_archive=1
}
[ ! -f "$cache/lists/.main-archive" ] || use_main_archive

# Warm: everything from the cache
if [ -f "$cache/lists/.complete-v2" ] \
      && $apt install -y --no-download $dirs $opts $pkgs; then
   echo "apt-install.sh: installed from the cache."
   saved
   exit 0
fi

# Some runners of a runner image come up with an empty ubuntu.sources:
# apt then reads only packages.microsoft.com and nothing of Ubuntu's
# resolves (actions/runner-images#15501). The image's own sources are
# written back then.
ubuntu_lists() {
   ls "$cache/lists" 2>/dev/null | grep -v '^packages\.microsoft\.com' \
      | grep -q '_dists_[^_]*_main_binary-[^_]*_Packages'
}
write_ubuntu_sources() {
   . /etc/os-release
   sec=security.ubuntu.com/ubuntu
   [ "$main" = archive.ubuntu.com/ubuntu ] || sec=$main
   echo "apt-install.sh: no Ubuntu archive in the runner's sources; writing them for $VERSION_CODENAME."
   printf '%s\n' \
      "Types: deb" \
      "URIs: https://$main/" \
      "Suites: $VERSION_CODENAME $VERSION_CODENAME-updates $VERSION_CODENAME-backports" \
      "Components: main universe restricted multiverse" \
      "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg" \
      "" \
      "Types: deb" \
      "URIs: https://$sec/" \
      "Suites: $VERSION_CODENAME-security" \
      "Components: main universe restricted multiverse" \
      "Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg" \
      | sudo tee "${APT_SOURCES_DIR:-/etc/apt/sources.list.d}/ubuntu.sources" >/dev/null
}

# The runner image ships third-party sources (packages.microsoft.com)
# that no job installs from. One of them refusing a runner (a 403 from
# its CDN) fails the whole update under Error-Mode=any, on every retry.
# A source that failed and is not Ubuntu's is set aside instead.
drop_foreign_sources() {
   dropped=1
   for host in $(sed -n -e 's#^Err:[0-9]* \(https\{0,1\}\)://\([^/ ]*\).*#\2#p' \
         -e 's#^E: Failed to fetch https\{0,1\}://\([^/ ]*\).*#\1#p' "$1" | sort -u); do
      case $host in
         *ubuntu.com) continue ;;
      esac
      for f in "${APT_SOURCES_DIR:-/etc/apt/sources.list.d}"/*.list \
               "${APT_SOURCES_DIR:-/etc/apt/sources.list.d}"/*.sources; do
         [ -f "$f" ] && grep -q "$host" "$f" || continue
         echo "apt-install.sh: $host failed; setting $(basename "$f") aside."
         sudo mv "$f" "$f.disabled"
         dropped=0
      done
      f=${APT_SOURCES_LIST:-/etc/apt/sources.list}
      if [ -f "$f" ] && grep -q "^[^#].*$host" "$f"; then
         echo "apt-install.sh: $host failed; commenting it out of $(basename "$f")."
         sudo sed -i "\\#$host#s/^\\([^#]\\)/# \\1/" "$f"
         dropped=0
      fi
   done
   return $dropped
}

# A source URI change invalidates the old list filenames. Do not combine
# partial/stale indexes with a successful InRelease fetch and then report
# ordinary packages as missing. Keep downloaded archives, rebuild the lists.
refresh_lists() {
   sudo rm -rf "$cache/lists"
   mkdir -p "$cache/lists/partial"
   log=$cache/update.log
   for refresh_attempt in 1 2 3; do
      if sudo timeout -k 10 120 apt-get update -y $dirs $upd >"$log" 2>&1; then
         cat "$log"
         if ! ubuntu_lists && [ $sources_written = 0 ]; then
            write_ubuntu_sources
            sources_written=1
            sudo rm -rf "$cache/lists"
            mkdir -p "$cache/lists/partial"
            continue
         fi
         if [ $main_archive = 1 ]; then
            touch "$cache/lists/.main-archive"
         fi
         return 0
      fi
      cat "$log"
      if drop_foreign_sources "$log"; then
         sudo rm -rf "$cache/lists"
         mkdir -p "$cache/lists/partial"
         continue
      fi
      [ $refresh_attempt = 3 ] && return 1
      echo "apt-get update failed (attempt $refresh_attempt); retrying in 10s"
      sleep 10
   done
   return 1
}

echo "apt-install.sh: refreshing the cache."
upd="$net -o Acquire::Languages=none -o APT::Update::Error-Mode=any
   -o Acquire::IndexTargets::deb::CNF::DefaultEnabled=false"
refresh_lists || exit 1

# Fetch first, under a bound: a download is safe to stop and resumes, an
# install is not. A mirror that stalls is left for the main archive.
for i in 1 2 3; do
   sudo timeout -k 10 240 apt-get install -y --download-only $dirs $net $opts $pkgs \
      && break
   [ $i = 3 ] && exit 1
   echo "package download failed or stalled (attempt $i); retrying from ${main%%/*}"
   use_main_archive
   refresh_lists || exit 1
done

$apt install -y $dirs $net $opts $pkgs
# Only what this job installs is kept: the lists, and its own packages
sudo touch "$cache/lists/.complete-v2"
sudo rm -rf "$cache/archives/partial" "$cache/lists/partial" "$cache/update.log"
saved
if [ -n "${GITHUB_ENV:-}" ]; then
   echo "APT_CACHE_SAVE=1" >> "$GITHUB_ENV"
fi
