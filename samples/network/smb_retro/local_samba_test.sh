#!/bin/sh
# net_smb2.c against a local smbd: every dialect 2.0.2 to 3.1.1 with
# signing mandatory, sealing required on 3.0.2 (AES-CCM) and 3.1.1
# (AES-GCM), and the refusals that must happen. Needs samba and root
# (smbd binds 445 on the loopback only). Skips, and passes, without them.
set -e
cd "$(dirname "$0")"
# directory pages and names from hostile replies: needs no server
make -s smb_dir_bounds_test smb_cfg_race_test vfs_test
SMB_DISCOVERY_TEST=1 ${RUNNER:-} ./vfs_test${EXE:-}
${RUNNER:-} ./smb_dir_bounds_test${EXE:-}
# settings handed over while threads resolve: needs no server
${RUNNER:-} ./smb_cfg_race_test${EXE:-}
command -v smbd >/dev/null 2>&1 || { echo "skip: no smbd"; exit 0; }
[ "$(id -u)" = 0 ] || { echo "skip: needs root for port 445"; exit 0; }
make -s smb_test vfs_test vfs_threads_test smb_idle_test cloud_sync_test replace_test
# WITH_LIBSMB2=1: the VFS tests over a system libsmb2 as well (the
# --enable-libsmb build), on every case the built-in client passes
[ -n "${WITH_LIBSMB2:-}" ] && make -s vfs_test_libsmb2 vfs_threads_test_libsmb2 smb_idle_test_libsmb2 cloud_sync_test_libsmb2 replace_test_libsmb2
RUN=${RUNNER:-}
[ -z "${WITH_LIBSMB2:-}" ] || SMB_DISCOVERY_TEST=1 $RUN ./vfs_test_libsmb2
EXE=${EXE:-}
D=$(mktemp -d); chmod 755 $D; mkdir -p $D/share $D/priv $D/run /run/samba
# smbd and samba-dcerpcd each lead a session; notifyd, cleanupd and
# the rpcd workers in them keep writing into $D/run until they exit
stop() {
   me=$(ps -o sid= -p $$ | tr -d ' ')
   sids=$(for p in $(pgrep -f "$D/smb.conf"); do ps -o sid= -p $p; done | tr -d ' ' | sort -u | grep -vx "$me" | paste -sd, -)
   [ -n "$sids" ] || return 0
   for s in $(echo $sids | tr , ' '); do pkill -s $s 2>/dev/null || true; done
   i=0; while ps -o stat= -s $sids | grep -qv Z && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
   for s in $(echo $sids | tr , ' '); do pkill -KILL -s $s 2>/dev/null || true; done
   i=0; while ps -o stat= -s $sids | grep -qv Z && [ $i -lt 20 ]; do sleep 0.1; i=$((i + 1)); done
}
# Port 445 must be ours: a distribution smbd started by the package
# (the CI runner's samba comes up as a service) answers every case
# instead of the one this script configured - it maps the unknown
# user to guest and knows no [share].
port_busy() { ss -ltn 2>/dev/null | grep -q ':445 '; }
# smbd's listener gone, or there, two seconds at most each; without ss
# the fixed waits they replace
port_free() {
   command -v ss >/dev/null 2>&1 || { sleep 0.3; return 0; }
   i=0; while port_busy && [ $i -lt 40 ]; do sleep 0.05; i=$((i + 1)); done
}
port_up() {
   command -v ss >/dev/null 2>&1 || { sleep 1; return 0; }
   i=0; until port_busy || [ $i -ge 40 ]; do sleep 0.05; i=$((i + 1)); done
}
if port_busy; then
   systemctl stop smbd nmbd samba-ad-dc 2>/dev/null || true
   pkill -x smbd 2>/dev/null || true
   i=0; while port_busy && [ $i -lt 50 ]; do i=$((i + 1)); sleep 0.2; done
   port_busy && { echo "FAIL: port 445 is held by another smbd"; exit 1; }
fi
trap 'stop; rm -rf $D' EXIT
id rsmbtest >/dev/null 2>&1 || useradd -M -s /usr/sbin/nologin rsmbtest
chown rsmbtest $D/share
# More than one 64 KiB directory page, even with short entry headers.
i=0
while [ $i -lt 512 ]; do
   name=$(printf 'rsmb_page_%04d_%0150d' "$i" 0)
   touch "$D/share/$name"
   i=$((i + 1))
done
export SMB_LARGE_DIRECTORY=1
conf() { # max_protocol encrypt
cat > $D/smb.conf << EOC
[global]
   workgroup = RETRO
   server role = standalone server
   security = user
   smb ports = 445
   interfaces = lo
   bind interfaces only = yes
   pid directory = $D/run
   lock directory = $D/run
   state directory = $D/run
   cache directory = $D/run
   private dir = $D/priv
   log file = $D/log
   log level = 0
   server min protocol = SMB2_02
   server max protocol = $1
   server signing = mandatory
   smb encrypt = $2
   ${3:+server smb3 signing algorithms = $3}
[share]
   path = $D/share
   read only = no
   valid users = rsmbtest
[hidden$]
   path = $D/share
   read only = yes
   valid users = rsmbtest
EOC
}
conf SMB3_11 default
(echo "Sekret1!"; echo "Sekret1!") | smbpasswd -c $D/smb.conf -s -a rsmbtest >/dev/null 2>&1
run() { # label max_protocol encrypt expect_rc password
   # smbd and the samba-dcerpcd it spawned for this config; a stale
   # rpc daemon from a previous run answers the srvsvc pipe for nobody
   stop; port_free
   conf $2 $3 "${SIGN_ALGS:-}"
   smbd -s $D/smb.conf -D
   # wait for the listener rather than guessing a delay
   i=0; while [ $i -lt 50 ]; do
      $RUN ./smb_test$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO > $D/probe 2>&1 && break
      grep -q "connect failed" $D/probe || break
      i=$((i + 1)); sleep 0.2
   done
   rm -f $D/share/rsmb_test.bin
   set +e; $RUN ./smb_test$EXE 127.0.0.1 share rsmbtest "$5" RETRO >$D/out 2>&1; rc=$?
   # the real VFS backend on top, on the file the run above wrote,
   # then four threads on a two-slot pool through it
   [ $rc -eq 0 ] && { $RUN ./vfs_test$EXE 127.0.0.1 share rsmbtest "$5" RETRO >>$D/out 2>&1 || rc=3; }
   [ $rc -eq 0 ] && { $RUN ./vfs_threads_test$EXE 127.0.0.1 share rsmbtest "$5" RETRO 'hidden$' >>$D/out 2>&1 || rc=4; }
   if [ $rc -eq 0 ] && [ -n "${WITH_LIBSMB2:-}" ] && [ $4 -eq 0 ]; then
      $RUN ./vfs_test_libsmb2$EXE 127.0.0.1 share rsmbtest "$5" RETRO >>$D/out 2>&1 || rc=5
      [ $rc -eq 0 ] && { $RUN ./vfs_threads_test_libsmb2$EXE 127.0.0.1 share rsmbtest "$5" RETRO 'hidden$' >>$D/out 2>&1 || rc=6; }
   fi
   set -e
   if [ $rc -eq $4 ]; then echo "ok:   $1"; else echo "FAIL: $1 (rc=$rc, want $4): $(cat $D/out)"; exit 1; fi
   rm -f $D/share/rsmb_test.bin
}
run "SMB 2.0.2, HMAC-SHA256 signing"        SMB2_02 default  0 'Sekret1!'
run "SMB 2.1, HMAC-SHA256 signing"          SMB2_10 default  0 'Sekret1!'
run "SMB 3.0, AES-CMAC signing"             SMB3_00 default  0 'Sekret1!'
run "SMB 3.0.2, AES-CMAC signing"           SMB3_02 default  0 'Sekret1!'
# 3.1.1 offers GMAC and CMAC: a server that has GMAC takes it, one that
# allows only CMAC gets CMAC. smb_test checks which was chosen. A Samba
# whose GnuTLS cannot do GMAC leaves it out of its default list.
if testparm -sv --suppress-prompt --parameter-name="server smb3 signing algorithms" \
      $D/smb.conf 2>/dev/null | grep -q GMAC; then
   export SMB_EXPECT_SIGN=2
   run "SMB 3.1.1, preauth + AES-GMAC signing" SMB3_11 default 0 'Sekret1!'
else
   echo "skip: SMB 3.1.1, AES-GMAC signing: this Samba has no GMAC"
   export SMB_EXPECT_SIGN=1
   run "SMB 3.1.1, preauth + the server's default signing" SMB3_11 default 0 'Sekret1!'
fi
SIGN_ALGS=AES-128-CMAC; SMB_EXPECT_SIGN=1
run "SMB 3.1.1, preauth + AES-CMAC signing (server allows no GMAC)" SMB3_11 default 0 'Sekret1!'
SIGN_ALGS=; unset SMB_EXPECT_SIGN
run "SMB 3.0.2, AES-CCM sealing required"   SMB3_02 required 0 'Sekret1!'
run "SMB 3.1.1, AES-GCM sealing required"   SMB3_11 required 0 'Sekret1!'
# A guest / anonymous session is returned unsigned even under mandatory
# signing; the client must drop signing for it, not read the unsigned
# SUCCESS as a bad signature.
guestconf() {
cat > $D/smb.conf << EOC
[global]
   workgroup = RETRO
   server role = standalone server
   security = user
   map to guest = Bad User
   guest account = nobody
   smb ports = 445
   interfaces = lo
   bind interfaces only = yes
   pid directory = $D/run
   lock directory = $D/run
   state directory = $D/run
   cache directory = $D/run
   private dir = $D/priv
   log file = $D/log
   log level = 0
   server min protocol = SMB2_02
   server max protocol = SMB2_02
   server signing = mandatory
[public]
   path = $D/share
   read only = no
   guest ok = yes
   guest only = yes
   force user = root
EOC
}
stop; port_free; guestconf; smbd -s $D/smb.conf -D
i=0; while [ $i -lt 50 ] && ! SMB_GUEST=1 $RUN ./smb_test$EXE 127.0.0.1 public nobody x RETRO >$D/out 2>&1; do
   grep -q "bad signature" $D/out && break
   i=$((i + 1)); sleep 0.2
done
if SMB_GUEST=1 $RUN ./smb_test$EXE 127.0.0.1 public nobody x RETRO >$D/out 2>&1; then
   echo "ok:   guest session (unsigned under mandatory signing)"
else
   echo "FAIL: guest session: $(cat $D/out)"; exit 1
fi

run "wrong password is refused"             SMB3_11 default  1 'wrong'
# a refused connect names the step that failed
refused() { # label step server share password [port]
   if SMB_PORT=${6:-0} SMB_EXPECT_PHASE=$2 $RUN ./smb_test$EXE "$3" "$4" rsmbtest "$5" RETRO >$D/out 2>&1; then
      echo "ok:   $1"
   else
      echo "FAIL: $1: $(cat $D/out)"; exit 1
   fi
}
refused "wrong password fails at the session" session 127.0.0.1      share  'wrong'
refused "unknown share fails at the tree"     tree    127.0.0.1      nosuch 'Sekret1!'
refused "closed port fails at the connect"    connect 127.0.0.1      share  'Sekret1!' 1
refused "unknown host fails at the lookup"    resolve nosuch.invalid share  'Sekret1!'
# the VFS keeps why a share's connect failed, with no share configured;
# 127.0.0.2 is on the loopback with nothing listening. libsmb2 cannot
# tell a failed lookup from a failed connect.
failed() { # label code server share password [binary]
   if SMB_EXPECT_FAILURE=$2 $RUN ./${6:-vfs_test}$EXE "$3" "$4" rsmbtest "$5" RETRO >$D/out 2>&1; then
      echo "ok:   $1"
   else
      echo "FAIL: $1: $(cat $D/out)"; exit 1
   fi
}
# a frozen server reads as connect, then connected once it answers
frozen() { # label binary
   pid=$(cat $D/run/smbd.pid)
   rm -f $D/out
   kill -STOP $pid
   SMB_EXPECT_FAILURE=connect SMB_WAIT_OK=20 $RUN ./$2$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO >$D/out 2>&1 &
   waiter=$!
   i=0; while ! grep -q '^ok:' $D/out 2>/dev/null && [ $i -lt 100 ]; do i=$((i + 1)); sleep 0.1; done
   kill -CONT $pid
   if wait $waiter; then echo "ok:   $1"; else echo "FAIL: $1: $(cat $D/out)"; exit 1; fi
}
# URL host and share against the settings; no server needed
urls() { # label binary
   if SMB_CHECK_URLS=1 $RUN ./$2$EXE >$D/out 2>&1; then
      echo "ok:   $1"
   else
      echo "FAIL: $1: $(cat $D/out)"; exit 1
   fi
}
failed "VFS: wrong password reads as a login failure" login   127.0.0.1      share  'wrong'
failed "VFS: unknown share reads as a share failure"  share   127.0.0.1      nosuch 'Sekret1!'
failed "VFS: closed port reads as a connect failure"  connect 127.0.0.2      share  'Sekret1!'
failed "VFS: unknown host reads as a lookup failure"  resolve nosuch.invalid share  'Sekret1!'
frozen "VFS: frozen server reads as a connect failure, then connected" vfs_test
urls "VFS: URL host and share checked against the settings" vfs_test
if [ -n "${WITH_LIBSMB2:-}" ]; then
   failed "libsmb2 VFS: wrong password reads as a login failure" login   127.0.0.1      share  'wrong'    vfs_test_libsmb2
   failed "libsmb2 VFS: unknown share reads as a share failure"  share   127.0.0.1      nosuch 'Sekret1!' vfs_test_libsmb2
   failed "libsmb2 VFS: closed port reads as a connect failure"  connect 127.0.0.2      share  'Sekret1!' vfs_test_libsmb2
   failed "libsmb2 VFS: unknown host reads as a connect failure" connect nosuch.invalid share  'Sekret1!' vfs_test_libsmb2
   frozen "libsmb2 VFS: frozen server reads as a connect failure, then connected" vfs_test_libsmb2
   urls "libsmb2 VFS: URL host and share checked against the settings" vfs_test_libsmb2
fi
# Kerberos configured with a realm whose KDC is not there: the client
# must fall back to NTLMSSP and still get in (a standalone server has
# no KDC); the AD DC matrix covers the ticket path itself
if SMB_KRB_REALM=NOWHERE.TEST SMB_KRB_KDC=127.0.0.1 SMB_KRB_PORT=1 \
      $RUN ./smb_test$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO >$D/out 2>&1; then
   echo "ok:   Kerberos unavailable falls back to NTLMSSP"
else
   echo "FAIL: Kerberos fallback: $(cat $D/out)"; exit 1
fi
# cloud sync beside the VFS's private connections, and a first sync
# finding no server manifest
if $RUN ./cloud_sync_test$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO >$D/out 2>&1; then
   echo "ok:   cloud sync connects beside the VFS, first sync"
else
   echo "FAIL: cloud sync beside the VFS, first sync: $(cat $D/out)"; exit 1
fi
# the same on libsmb2's one list of contexts
if [ -n "${WITH_LIBSMB2:-}" ]; then
   if $RUN ./cloud_sync_test_libsmb2$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO >$D/out 2>&1; then
      echo "ok:   libsmb2: cloud sync connects beside the VFS"
   else
      echo "FAIL: libsmb2: cloud sync beside the VFS: $(cat $D/out)"; exit 1
   fi
fi
rm -f $D/share/rsmb_test.bin

# a save replaced on the share, whole through every cut of the
# connection; its relay listens on 127.0.0.2:445
replaced() { # label binary
   if $RUN ./$2$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO >$D/out 2>&1; then
      echo "ok:   $1"
   else
      echo "FAIL: $1: $(cat $D/out)"; exit 1
   fi
}
replaced "a save replaced on the share, and across cut connections" replace_test
[ -z "${WITH_LIBSMB2:-}" ] || replaced "libsmb2: a save replaced on the share, and across cut connections" replace_test_libsmb2

# smb:// files kept open across a server restart (a NAS rebooting):
# the stream mends its connection, opens its file again and goes on
# from where it was - the read first, then the write first, since the
# first call after the restart is the one that finds it gone.
restart_round() { # binary order label
   rm -f $D/share/idle.bin $D/share/idle_w.bin
   stop; port_free; conf SMB3_11 default; smbd -s $D/smb.conf -D; port_up
   $RUN ./$1$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO 10 $2 >$D/out 2>&1 &
   idler=$!
   sleep 3
   stop
   smbd -s $D/smb.conf -D
   if wait $idler; then
      echo "ok:   $3: files read and written across a server restart ($2 first)"
   else
      echo "FAIL: $3 across a server restart ($2 first): $(cat $D/out)"; exit 1
   fi
}
# A server that never comes back: the reads fail, and closing the
# streams still lets their connections go (the sanitizer lane's LSan).
gone_round() { # binary label
   rm -f $D/share/idle.bin $D/share/idle_w.bin
   stop; port_free; conf SMB3_11 default; smbd -s $D/smb.conf -D; port_up
   $RUN ./$1$EXE 127.0.0.1 share rsmbtest 'Sekret1!' RETRO 10 g >$D/out 2>&1 &
   idler=$!
   sleep 3
   stop
   if wait $idler; then
      echo "ok:   $2: streams closed after the server went for good"
   else
      echo "FAIL: $2 after the server went for good: $(cat $D/out)"; exit 1
   fi
}
restart_round smb_idle_test r "built-in client"
restart_round smb_idle_test w "built-in client"
gone_round smb_idle_test "built-in client"
if [ -n "${WITH_LIBSMB2:-}" ]; then
   restart_round smb_idle_test_libsmb2 r "libsmb2"
   restart_round smb_idle_test_libsmb2 w "libsmb2"
   gone_round smb_idle_test_libsmb2 "libsmb2"
fi
echo "[pass] smb_retro local samba matrix"
