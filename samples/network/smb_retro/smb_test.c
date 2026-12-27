/* Exercises net_smb2.c against a share: connect, list the root, write
 * a file, read it back, stat it, seek, echo. Exit status is the
 * verdict: smb_test server share user password [domain] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <net/net_compat.h>
#include <net/net_smb2.h>
#include <features/features_cpu.h>

#define CHECK(x, msg) do { if (!(x)) { fprintf(stderr, "FAIL: %s (%s, status 0x%08x)\n", msg, rsmb_get_error(c), rsmb_get_status(c)); return 1; } } while (0)

/* The connect to @server/@share fails, at step @want. */
static int expect_refused(struct rsmb_ctx *c, const char *server,
      const char *share, const char *want)
{
   static const char *const names[] = { "none", "resolve", "connect", "session", "tree" };
   unsigned p;
   CHECK(rsmb_connect(c, server, share) != 0, "connect refused");
   p = (unsigned)rsmb_get_phase(c);
   if (p >= sizeof(names) / sizeof(*names) || strcmp(names[p], want) != 0)
   {
      fprintf(stderr, "FAIL: failed at step %s, want %s (%s)\n",
            p < sizeof(names) / sizeof(*names) ? names[p] : "?", want, rsmb_get_error(c));
      rsmb_free(c);
      return 1;
   }
   printf("ok: %s/%s refused at %s (%s)\n", server, share, want, rsmb_get_error(c));
   rsmb_free(c);
   return 0;
}

int main(int argc, char **argv)
{
   struct rsmb_ctx *c;
   struct rsmb_file *f;
   struct rsmb_dir *d;
   struct rsmb_stat st;
   const struct rsmb_dirent *e;
   static uint8_t big[200000];
   static uint8_t back[200000];
   char small[64];
   unsigned i, n = 0, found = 0;
   unsigned page_entries = 0;
   uint8_t page_seen[64];

   if (argc < 5)
      return 2;
   network_init();
   c = rsmb_new();
   if (!c)
      return 2;
   rsmb_set_credentials(c, argv[3], argv[4], argc > 5 ? argv[5] : "");
   rsmb_set_timeout(c, 5);
   /* SMB_KRB_REALM (and SMB_KRB_KDC, SMB_KRB_PORT) in the environment:
    * authenticate with Kerberos; SMB_KRB_REQUIRE=1 fails the run if
    * the session did not come from a ticket */
   if (getenv("SMB_KRB_REALM"))
      rsmb_set_kerberos(c, getenv("SMB_KRB_REALM"), getenv("SMB_KRB_KDC"),
            getenv("SMB_KRB_PORT") ? (uint16_t)atoi(getenv("SMB_KRB_PORT")) : 0);
   if (getenv("SMB_PORT"))
      rsmb_set_port(c, (uint16_t)atoi(getenv("SMB_PORT")));
   /* SMB_EXPECT_PHASE (resolve, connect, session or tree): the connect
    * must fail, at that step */
   if (getenv("SMB_EXPECT_PHASE"))
      return expect_refused(c, argv[1], argv[2], getenv("SMB_EXPECT_PHASE"));
   CHECK(rsmb_connect(c, argv[1], argv[2]) == 0, "connect");
   /* the signing algorithm negotiated, when the harness says which */
   if (getenv("SMB_EXPECT_SIGN"))
      CHECK(rsmb_get_sign_alg(c) == (unsigned)atoi(getenv("SMB_EXPECT_SIGN")), "signing algorithm");
   if (getenv("SMB_KRB_REQUIRE"))
      CHECK(rsmb_used_kerberos(c), "session authenticated with Kerberos");
   CHECK(rsmb_echo(c) == 0, "echo");

   CHECK(rsmb_mkdir(c, "rsmb_test_dir") == 0, "mkdir");
   CHECK(rsmb_mkdir(c, "rsmb_test_dir") == -EEXIST, "mkdir existing directory");
   CHECK(rsmb_stat(c, "rsmb_test_dir", &st) == 0 && st.is_dir, "stat directory");
   CHECK(rsmb_mkdir(c, "no_such_parent/child") == -ENOENT, "mkdir missing parent");
   CHECK(rsmb_unlink(c, "rsmb_test_dir") == 0, "remove directory");
   CHECK(rsmb_unlink(c, "rsmb_test_dir") == -ENOENT, "remove missing");

   /* a rename onto a name that is taken, refused and not */
   for (i = 0; i < 2; i++)
   {
      f = rsmb_open(c, i ? "rsmb_ren_b" : "rsmb_ren_a", RSMB_O_WRONLY | RSMB_O_CREAT | RSMB_O_TRUNC);
      CHECK(f && rsmb_write(c, f, "abc", i + 1) == (int64_t)i + 1 && rsmb_close(c, f) == 0, "create for rename");
   }
   CHECK(rsmb_rename(c, "rsmb_ren_a", "rsmb_ren_b", 0) == -EEXIST, "rename onto a taken name");
   CHECK(rsmb_stat(c, "rsmb_ren_a", &st) == 0 && st.size == 1
         && rsmb_stat(c, "rsmb_ren_b", &st) == 0 && st.size == 2, "both as they were");
   CHECK(rsmb_rename(c, "rsmb_ren_a", "rsmb_ren_b", 1) == 0, "rename over a file");
   CHECK(rsmb_stat(c, "rsmb_ren_a", &st) == -ENOENT
         && rsmb_stat(c, "rsmb_ren_b", &st) == 0 && st.size == 1, "replaced");
   CHECK(rsmb_rename(c, "rsmb_ren_b", "rsmb_ren_a", 0) == 0, "rename to a free name");
   CHECK(rsmb_rename(c, "rsmb_ren_b", "rsmb_ren_a", 1) == -ENOENT, "rename a missing file");
   CHECK(rsmb_unlink(c, "rsmb_ren_a") == 0, "remove the renamed");

   /* a file in one message, and what it is then: as a look says it is */
   {
      static const size_t sizes[] = { 0, 1, 8192, RSMB_PUT_MAX };
      uint8_t *data = (uint8_t*)malloc(RSMB_PUT_MAX);
      size_t   n;
      CHECK(data, "memory");
      for (i = 0; i < 4; i++)
      {
         struct rsmb_stat put;
         uint8_t *to = rsmb_put_begin(c, "rsmb_put", sizes[i]);
         int      rc;
         CHECK(to, "a small file goes in one message");
         for (n = 0; n < sizes[i]; n++)
            to[n] = (uint8_t)(n * 7 + i);
         rc = rsmb_put_end(c, &put);
         CHECK(rc == 0 && put.size == sizes[i] && !put.is_dir, "written");
         CHECK(rsmb_stat(c, "rsmb_put", &st) == 0 && st.size == sizes[i]
               && st.mtime == put.mtime && st.mtime_nsec == put.mtime_nsec, "as it is found to be");
         f = rsmb_open(c, "rsmb_put", RSMB_O_RDONLY);
         CHECK(f && (!sizes[i] || rsmb_read(c, f, data, sizes[i]) == (int64_t)sizes[i])
               && rsmb_close(c, f) == 0, "read back");
         for (n = 0; n < sizes[i]; n++)
            CHECK(data[n] == (uint8_t)(n * 7 + i), "its content");
         /* and in pieces */
         f = rsmb_open(c, "rsmb_put", RSMB_O_WRONLY | RSMB_O_CREAT | RSMB_O_TRUNC);
         CHECK(f && (!sizes[i] || rsmb_write(c, f, data, sizes[i]) == (int64_t)sizes[i]), "written in pieces");
         CHECK(rsmb_close_stat(c, f, &put) == 0 && put.size == sizes[i], "closed, and what it is");
         CHECK(rsmb_stat(c, "rsmb_put", &st) == 0
               && st.mtime == put.mtime && st.mtime_nsec == put.mtime_nsec, "as it is found to be");
      }
      free(data);
      CHECK(!rsmb_put_begin(c, "rsmb_put", RSMB_PUT_MAX + 1), "a large one does not");
      CHECK(rsmb_put_begin(c, "no_such_dir/rsmb_put", 1) && rsmb_put_end(c, &st) == -ENOENT, "no directory");
      CHECK(rsmb_put_begin(c, "rsmb_put", 5) != NULL, "one that is not sent");
      CHECK(rsmb_unlink(c, "rsmb_put") == 0, "leaves nothing behind");
   }

   /* a file opened with what it has: none, some, and more than comes */
   {
      static const size_t sizes[] = { 0, 1, 65536, 1000000, 3000001 };
      uint8_t *want = (uint8_t*)malloc(2 * 3000002);
      uint8_t *have = want + 3000002;
      size_t   n, at;
      CHECK(want, "memory");
      for (n = 0; n < sizes[4]; n++)
         want[n] = (uint8_t)((n * 2654435761u) >> 9);
      for (i = 0; i < 5; i++)
      {
         struct rsmb_stat was;
         const uint8_t   *data;
         size_t           len;
         int              error;
         f = rsmb_open(c, "rsmb_get", RSMB_O_WRONLY | RSMB_O_CREAT | RSMB_O_TRUNC);
         CHECK(f, "create");
         for (at = 0; at < sizes[i]; )
         {
            int64_t put = rsmb_write(c, f, want + at, sizes[i] - at);
            CHECK(put > 0, "write");
            at += (size_t)put;
         }
         CHECK(rsmb_close(c, f) == 0 && rsmb_stat(c, "rsmb_get", &was) == 0, "written");
         /* and again, without waiting for each piece */
         f = rsmb_open(c, "rsmb_get", RSMB_O_WRONLY | RSMB_O_CREAT | RSMB_O_TRUNC);
         CHECK(f, "create");
         for (at = 0; at < sizes[i]; at += n)
         {
            uint8_t *to;
            n = i == 3 ? 70001 : sizes[i] - at;
            if (n > sizes[i] - at)
               n = sizes[i] - at;
            to = rsmb_write_place(c, f, &n);
            CHECK(to && n, "a place for it");
            memcpy(to, want + at, n);
            CHECK(rsmb_write_send(c, f, n) == 0, "sent");
         }
         CHECK(rsmb_tell(f) == (int64_t)sizes[i], "where it is then");
         if (i & 1)
            CHECK(rsmb_write_wait(c) == 0, "and written");
         CHECK(rsmb_close_stat(c, f, &was) == 0 && was.size == sizes[i], "closed");
         f = rsmb_open_read(c, "rsmb_get", &st, &data, &len, &error);
         CHECK(f && !error && st.size == sizes[i] && st.mtime == was.mtime
               && st.mtime_nsec == was.mtime_nsec, "opened, and what it is");
         CHECK(len == sizes[i] || (len >= 65536 && len < sizes[i]), "with content");
         if (len)
            memcpy(have, data, len);
         at = len;
         while (at < sizes[i])
         {
            int64_t got = rsmb_read(c, f, have + at, sizes[i] - at);
            CHECK(got > 0, "and the rest");
            at += (size_t)got;
         }
         CHECK(!memcmp(want, have, sizes[i]), "its content");
         rsmb_close_later(c, f);
         CHECK(rsmb_stat(c, "rsmb_get", &st) == 0 && st.size == sizes[i], "a call after one that is not waited for");
      }
      {
         const uint8_t *data;
         size_t         len;
         int            error;
         CHECK(!rsmb_open_read(c, "no_such", &st, &data, &len, &error) && error == -ENOENT, "missing");
         CHECK(!rsmb_open_read(c, "/", &st, &data, &len, &error) && error == -1, "a directory");
      }
      free(want);
      CHECK(rsmb_unlink(c, "rsmb_get") == 0, "remove it");
   }

   /* a directory that is there while it is held */
   {
      int error;
      struct rsmb_stat  made;
      struct rsmb_file *held = rsmb_mkdir_held(c, "rsmb_held", &made, &error);
      CHECK(held && !error, "made");
      CHECK(!rsmb_mkdir_held(c, "rsmb_held", NULL, &error) && error == -EEXIST, "once");
      CHECK(rsmb_mkdir(c, "rsmb_held") == -EEXIST, "by either name");
      CHECK(rsmb_stat(c, "rsmb_held", &st) == 0 && st.is_dir && st.mtime, "there");
      CHECK(st.mtime == made.mtime && st.mtime_nsec == made.mtime_nsec, "as it was said to be");
      rsmb_close_later(c, held);
      held = rsmb_mkdir_held(c, "rsmb_held", NULL, &error);
      CHECK(held && !error, "and free again right after");
      CHECK(rsmb_close(c, held) == 0 && rsmb_stat(c, "rsmb_held", &st) == -ENOENT, "and gone");
      CHECK(!rsmb_mkdir_held(c, "no_such/rsmb_held", NULL, &error) && error == -ENOENT, "nowhere to be");
   }

   /* a session that was lost, which the server has not missed: what it
    * holds goes as the next one names it, and not before. Not a guest's,
    * who could be anyone */
   if (!getenv("SMB_GUEST"))
   {
      struct rsmb_ctx  *lost = c;
      struct rsmb_file *held;
      int               error;
      CHECK((held = rsmb_mkdir_held(lost, "rsmb_held", NULL, &error)), "held");
      for (i = 0; i < 2; i++)
      {
         CHECK((c = rsmb_new()), "another");
         rsmb_set_credentials(c, argv[3], argv[4], argc > 5 ? argv[5] : "");
         rsmb_set_timeout(c, 5);
         if (getenv("SMB_KRB_REALM"))
            rsmb_set_kerberos(c, getenv("SMB_KRB_REALM"), getenv("SMB_KRB_KDC"),
                  getenv("SMB_KRB_PORT") ? (uint16_t)atoi(getenv("SMB_KRB_PORT")) : 0);
         if (getenv("SMB_PORT"))
            rsmb_set_port(c, (uint16_t)atoi(getenv("SMB_PORT")));
         if (i)
            rsmb_set_previous(c, rsmb_get_session(lost));
         CHECK(rsmb_connect(c, argv[1], argv[2]) == 0, "connect");
         CHECK(rsmb_mkdir(c, "rsmb_held") == (i ? 0 : -EEXIST), "there until it is named");
         if (!i)
            rsmb_free(c);
      }
      CHECK(rsmb_unlink(c, "rsmb_held") == 0, "and free");
      CHECK(rsmb_stat(lost, "rsmb_held", &st) < 0, "the other is no more");
      rsmb_free(lost);                /* and @held with it */
   }

   /* a copy made by the server: of nothing, of a little, and of more than
    * one request takes */
   {
      static const size_t sizes[] = { 0, 1, 0x100000, 17 * 0x100000 + 5 };
      struct rsmb_stat was;
      uint8_t *data = (uint8_t*)malloc(sizes[3] * 2);
      size_t   n, at;
      CHECK(data, "memory");
      for (n = 0; n < sizes[3]; n++)
         data[n] = (uint8_t)((n * 2654435761u) >> 13);
      for (i = 0; i < 4; i++)
      {
         f = rsmb_open(c, "rsmb_cp_a", RSMB_O_WRONLY | RSMB_O_CREAT | RSMB_O_TRUNC);
         CHECK(f, "create for copy");
         for (at = 0; at < sizes[i]; at += n)
         {
            n = sizes[i] - at < 60000 ? sizes[i] - at : 60000;
            CHECK(rsmb_write(c, f, data + at, n) == (int64_t)n, "write for copy");
         }
         CHECK(rsmb_close(c, f) == 0 && rsmb_stat(c, "rsmb_cp_a", &was) == 0, "written");
         CHECK(rsmb_copy(c, "rsmb_cp_a", "rsmb_cp_b") == 0, "copy");
         CHECK(rsmb_stat(c, "rsmb_cp_b", &st) == 0 && st.size == sizes[i]
               && st.mtime == was.mtime && st.mtime_nsec == was.mtime_nsec, "its size and date");
         f = rsmb_open(c, "rsmb_cp_b", RSMB_O_RDONLY);
         CHECK(f, "open the copy");
         for (at = 0; at < sizes[i]; at += n)
         {
            int64_t got = rsmb_read(c, f, data + sizes[3] + at, 60000);
            CHECK(got > 0, "read the copy");
            n = (size_t)got;
         }
         CHECK(rsmb_close(c, f) == 0 && !memcmp(data, data + sizes[3], sizes[i]), "the copy's content");
         CHECK(rsmb_copy(c, "rsmb_cp_a", "rsmb_cp_b") == -EEXIST, "copy onto a taken name");
         CHECK(rsmb_unlink(c, "rsmb_cp_b") == 0, "remove the copy");
      }
      free(data);
      CHECK(rsmb_unlink(c, "rsmb_cp_a") == 0, "remove the copied");
      CHECK(rsmb_copy(c, "rsmb_cp_a", "rsmb_cp_b") == -ENOENT
            && rsmb_stat(c, "rsmb_cp_b", &st) == -ENOENT, "copy of a missing file");
   }

   for (i = 0; i < sizeof(big); i++)
      big[i] = (uint8_t)(i * 31 + 7);
   f = rsmb_open(c, "rsmb_test.bin", RSMB_O_WRONLY | RSMB_O_CREAT | RSMB_O_TRUNC);
   CHECK(f, "create");
   CHECK(rsmb_write(c, f, big, sizeof(big)) == (int64_t)sizeof(big), "write");
   CHECK(rsmb_close(c, f) == 0, "close after write");

   CHECK(rsmb_stat(c, "rsmb_test.bin", &st) == 0, "stat");
   CHECK(st.size == sizeof(big) && !st.is_dir, "stat size");
   CHECK(rsmb_stat(c, "/", &st) == 0 && st.is_dir, "stat root");
   CHECK(rsmb_stat(c, "no_such_file", &st) == -ENOENT, "stat missing");
   CHECK(rsmb_stat(c, "no_such_dir/file", &st) == -ENOENT,
         "stat in missing directory");

   f = rsmb_open(c, "/rsmb_test.bin", RSMB_O_RDONLY);
   CHECK(f, "open");
   CHECK(rsmb_read(c, f, back, sizeof(back)) == (int64_t)sizeof(back), "read");
   CHECK(memcmp(big, back, sizeof(big)) == 0, "read content");
   CHECK(rsmb_read(c, f, small, sizeof(small)) == 0, "read at eof");
   CHECK(rsmb_seek(c, f, 100, 0) == 100, "seek");
   CHECK(rsmb_read(c, f, small, 10) == 10 && memcmp(small, big + 100, 10) == 0, "read after seek");
   CHECK(rsmb_seek(c, f, -5, 2) == (int64_t)sizeof(big) - 5, "seek end");
   CHECK(rsmb_read(c, f, small, 64) == 5, "short read at end");
   /* the read-ahead window: a run of small sequential reads, seeks
    * inside and outside it, a tiny window so its edges are crossed */
   {
      size_t pos = 0, ok = 1;
      rsmb_set_readahead(c, 4096);
      CHECK(rsmb_seek(c, f, 0, 0) == 0, "seek start");
      while (pos < sizeof(big) && ok)
      {
         size_t want = 1000;
         int64_t got = rsmb_read(c, f, small, want > sizeof(small) ? sizeof(small) : want);
         if (got <= 0 || memcmp(small, big + pos, (size_t)got) != 0)
            ok = 0;
         pos += (size_t)got;
      }
      CHECK(ok && pos == sizeof(big), "small sequential reads through the window");
      CHECK(rsmb_seek(c, f, 4090, 0) == 4090 && rsmb_read(c, f, small, 20) == 20
            && memcmp(small, big + 4090, 20) == 0, "read across a window edge");
      CHECK(rsmb_seek(c, f, 150000, 0) == 150000 && rsmb_read(c, f, small, 16) == 16
            && memcmp(small, big + 150000, 16) == 0, "read after a seek out of the window");
      CHECK(rsmb_seek(c, f, 150004, 0) == 150004 && rsmb_read(c, f, small, 8) == 8
            && memcmp(small, big + 150004, 8) == 0, "read inside the window after a seek");
      CHECK(rsmb_seek(c, f, -3, 2) == (int64_t)sizeof(big) - 3 && rsmb_read(c, f, small, 64) == 3
            && memcmp(small, big + sizeof(big) - 3, 3) == 0, "short read at end through the window");
      CHECK(rsmb_read(c, f, small, 64) == 0, "eof through the window");
      rsmb_set_readahead(c, 0);
      CHECK(rsmb_seek(c, f, 7, 0) == 7 && rsmb_read(c, f, small, 9) == 9
            && memcmp(small, big + 7, 9) == 0, "read with read-ahead off");
      rsmb_set_readahead(c, 1024 * 1024);
   }
   CHECK(rsmb_close(c, f) == 0, "close");

   d = rsmb_opendir(c, "");
   CHECK(d, "opendir");
   memset(page_seen, 0, sizeof(page_seen));
   while ((e = rsmb_readdir(c, d)))
   {
      n++;
      if (strcmp(e->name, "rsmb_test.bin") == 0 && e->st.size == sizeof(big) && !e->st.is_dir)
         found = 1;
      if (getenv("SMB_LARGE_DIRECTORY")
            && sscanf(e->name, "rsmb_page_%u_", &i) == 1)
      {
         CHECK(i < 512, "directory fixture index");
         CHECK(!(page_seen[i / 8] & (1u << (i % 8))), "no duplicate directory entries");
         page_seen[i / 8] |= (uint8_t)(1u << (i % 8));
         page_entries++;
         if (!(page_entries % 64))
            CHECK(rsmb_echo(c) == 0, "connection reused between directory entries");
      }
   }
   rsmb_closedir(c, d);
   CHECK(found, "readdir sees the file");
   CHECK(!getenv("SMB_LARGE_DIRECTORY") || page_entries == 512,
         "all entries across directory pages");
   CHECK(!rsmb_open(c, "no_such_file", RSMB_O_RDONLY), "open missing");

   rsmb_disconnect(c);

   /* share enumeration through IPC$: the share we used must be listed,
    * IPC$ itself comes back typed as IPC */
   {
      static struct rsmb_share list[64];
      int cnt, i, seen = 0, ipc = 0;
      CHECK(rsmb_connect(c, argv[1], "IPC$") == 0, "connect IPC$");
      cnt = rsmb_enum_shares(c, list, 64);
      CHECK(cnt > 0, "enum shares");
      for (i = 0; i < cnt && i < 64; i++)
      {
         if (strcmp(list[i].name, argv[2]) == 0 && (list[i].type & 3) == 0)
            seen = 1;
         if (strcmp(list[i].name, "IPC$") == 0 && (list[i].type & 3) == 3)
            ipc = 1;
      }
      CHECK(seen && ipc, "enum shares content");
      rsmb_disconnect(c);
   }
   /* request latency on this link, so a stall like the two-write
    * NetBIOS framing once cost (40 ms per request) shows in the log */
   {
      retro_time_t t0;
      int i, echoes = 20;
      CHECK(rsmb_connect(c, argv[1], argv[2]) == 0, "reconnect for latency");
      t0 = cpu_features_get_time_usec();
      for (i = 0; i < echoes; i++)
         CHECK(rsmb_echo(c) == 0, "echo");
      printf("echo latency: %.2f ms per request\n",
            (cpu_features_get_time_usec() - t0) / 1000.0 / echoes);
      rsmb_disconnect(c);
   }
   rsmb_free(c);
   printf("ok: %s/%s (%u entries)\n", argv[1], argv[2], n);
   return 0;
}
