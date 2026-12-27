/* Exercises net_nfs3.c against an export: mount, write, read back,
 * seek, stat, mkdir / rename / unlink, list. Exit status is the
 * verdict: nfs_test server export [nfs_port mount_port] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <net/net_compat.h>
#include <net/net_nfs3.h>
#include <features/features_cpu.h>

#define CHECK(x, msg) do { if (!(x)) { fprintf(stderr, "FAIL: %s (%s, status %u)\n", msg, rnfs_get_error(c), rnfs_get_status(c)); rnfs_free(c); return 1; } } while (0)

int main(int argc, char **argv)
{
   struct rnfs_ctx *c;
   struct rnfs_file *f;
   struct rnfs_dir *d;
   struct rnfs_stat st;
   const struct rnfs_dirent *e;
   static uint8_t big[200000], back[200000];
   char small[64];
   unsigned i, n = 0, found = 0, sub = 0;
   uint16_t nport = 0, mport = 0;

   if (argc < 3)
      return 2;
   network_init();
   c = rnfs_new();
   if (!c)
      return 2;
   rnfs_set_timeout(c, 5);
   if (argc > 4)
   {
      nport = (uint16_t)atoi(argv[3]);
      mport = (uint16_t)atoi(argv[4]);
   }
   rnfs_set_ports(c, nport, mport);
   if (argc > 5)
      rnfs_set_version(c, (unsigned)atoi(argv[5]));
   CHECK(rnfs_connect(c, argv[1], argv[2]) == 0, "mount");
   CHECK(rnfs_ping(c) == 0, "null");

   for (i = 0; i < sizeof(big); i++)
      big[i] = (uint8_t)(i * 31 + 7);
   f = rnfs_open(c, "rnfs_test.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
   CHECK(f, "create");
   CHECK(rnfs_write(c, f, big, sizeof(big)) == (int64_t)sizeof(big), "write");
   CHECK(rnfs_close(c, f) == 0, "close");

   CHECK(rnfs_stat(c, "rnfs_test.bin", &st) == 0 && st.size == sizeof(big) && !st.is_dir, "stat");
   CHECK(rnfs_stat(c, "/", &st) == 0 && st.is_dir, "stat root");
   CHECK(rnfs_stat(c, "no_such", &st) != 0, "stat missing");
   CHECK(rnfs_get_status(c) == RNFS_STATUS_NOENT, "stat missing is NOENT");
   CHECK(!rnfs_open(c, "no_such", RNFS_O_RDONLY)
         && rnfs_get_status(c) == RNFS_STATUS_NOENT, "open missing is NOENT");
   /* RENAME onto an existing name replaces it in one step */
   f = rnfs_open(c, "rnfs_repl.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
   CHECK(f && rnfs_write(c, f, big, 10) == 10 && rnfs_close(c, f) == 0, "create replacement");
   f = rnfs_open(c, "rnfs_old.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
   CHECK(f && rnfs_write(c, f, big, 20) == 20 && rnfs_close(c, f) == 0, "create target");
   CHECK(rnfs_rename(c, "rnfs_repl.bin", "rnfs_old.bin") == 0, "rename over a file");
   CHECK(rnfs_stat(c, "rnfs_old.bin", &st) == 0 && st.size == 10, "rename replaced the target");
   CHECK(rnfs_stat(c, "rnfs_repl.bin", &st) != 0, "rename source gone");
   /* A file in one request, where the server takes that, and what it is
    * then: as a look says it is. In pieces it says so, too. */
   {
      static const size_t sizes[] = { 0, 1, 8191, RNFS_PUT_MAX };
      static uint8_t data[RNFS_PUT_MAX];
      struct rnfs_stat put;
      size_t   k;
      int      yes = 0;
      for (i = 0; i < 4; i++)
      {
         uint8_t *to = rnfs_put_begin(c, "rnfs_put.bin", sizes[i]);
         if (to)
         {
            uint32_t before = rnfs_get_call_count(c);
            for (k = 0; k < sizes[i]; k++)
               to[k] = (uint8_t)(k * 7 + i);
            if (rnfs_put_end(c, &put) == 0)
            {
               yes++;
               CHECK(rnfs_get_call_count(c) - before <= 1, "in one request");
               CHECK(put.size == sizes[i] && !put.is_dir, "written");
               CHECK(rnfs_stat(c, "rnfs_put.bin", &st) == 0 && st.size == sizes[i]
                     && st.mtime == put.mtime && st.mtime_nsec == put.mtime_nsec, "as it is found to be");
               f = rnfs_open(c, "rnfs_put.bin", RNFS_O_RDONLY);
               CHECK(f && rnfs_read(c, f, data, sizeof(data)) == (int64_t)sizes[i]
                     && rnfs_close(c, f) == 0, "read back");
               for (k = 0; k < sizes[i]; k++)
                  CHECK(data[k] == (uint8_t)(k * 7 + i), "its content");
            }
         }
         f = rnfs_open(c, "rnfs_put.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f && (!sizes[i] || rnfs_write(c, f, big, 5) == 5), "written in pieces");
         switch (rnfs_close_stat(c, f, &put))
         {
            case 0:
               CHECK(rnfs_stat(c, "rnfs_put.bin", &st) == 0 && put.size == (sizes[i] ? 5u : 0u)
                     && st.size == put.size && st.mtime == put.mtime
                     && st.mtime_nsec == put.mtime_nsec, "closed, and as it is found to be");
               break;
            case 1:
               printf("does not say what a closed file is\n");
               break;
            default:
               CHECK(0, "close");
         }
      }
      printf("files in one request: %d of 4\n", yes);
      if (rnfs_put_begin(c, "no_such_dir/rnfs_put.bin", 1))
         CHECK(rnfs_put_end(c, &put) == -1 && rnfs_get_status(c) == RNFS_STATUS_NOENT, "no directory for it");
      if (rnfs_put_begin(c, "rnfs_put.bin", 7))
         CHECK(rnfs_stat(c, "rnfs_put.bin", &st) == 0 && st.size == 5, "one that is not sent changes nothing");
      CHECK(!rnfs_put_begin(c, "rnfs_put.bin", RNFS_PUT_MAX + 1), "nor does a large one go");
      CHECK(rnfs_unlink(c, "rnfs_put.bin") == 0, "remove it");
      /* deeper than the lookups that go with a request */
      {
         char deep[64] = "rnfs_deep", other[80];
         for (i = 0; i < 7; i++)
         {
            CHECK(rnfs_mkdir(c, deep) == 0, "mkdir on the way down");
            strcat(deep, "/d");
         }
         snprintf(other, sizeof(other), "%s2", deep);
         f = rnfs_open(c, deep, RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f && rnfs_write(c, f, big, 9) == 9 && rnfs_close(c, f) == 0, "a file down there");
         CHECK(rnfs_rename(c, deep, other) == 0 && rnfs_stat(c, other, &st) == 0 && st.size == 9
               && rnfs_stat(c, deep, &st) != 0, "renamed");
         CHECK(rnfs_rename(c, other, "rnfs_deep/up") == 0 && rnfs_stat(c, "rnfs_deep/up", &st) == 0, "and moved up");
         CHECK(rnfs_unlink(c, "rnfs_deep/up") == 0, "and removed");
      }
   }

   /* a file opened with what it has: none, some, and more than comes */
   {
      static const size_t sizes[] = { 0, 1, 65536, 65537, 3000001 };
      uint8_t *want = (uint8_t*)malloc(2 * 3000002);
      uint8_t *have = want + 3000002;
      size_t   k, at;
      CHECK(want, "memory");
      for (k = 0; k < sizes[4]; k++)
         want[k] = (uint8_t)((k * 2654435761u) >> 9);
      for (i = 0; i < 5; i++)
      {
         struct rnfs_stat was;
         const uint8_t   *data;
         size_t           len;
         f = rnfs_open(c, "rnfs_get.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f && (!sizes[i] || rnfs_write(c, f, want, sizes[i]) == (int64_t)sizes[i])
               && rnfs_close(c, f) == 0 && rnfs_stat(c, "rnfs_get.bin", &was) == 0, "written");
         /* and again, without waiting for each piece */
         f = rnfs_open(c, "rnfs_get.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f, "create");
         for (at = 0; at < sizes[i]; at += k)
         {
            uint8_t *to;
            k = i == 3 ? 7001 : sizes[i] - at;
            if (k > sizes[i] - at)
               k = sizes[i] - at;
            to = rnfs_write_place(c, f, &k);
            CHECK(to && k, "a place for it");
            memcpy(to, want + at, k);
            CHECK(rnfs_write_send(c, f, k) == 0, "sent");
         }
         if (i & 1)
            CHECK(rnfs_write_wait(c, f) == 0, "and written");
         k = (size_t)rnfs_close_stat(c, f, &st);
         CHECK((int)k >= 0 && rnfs_stat(c, "rnfs_get.bin", &was) == 0 && was.size == sizes[i], "closed");
         CHECK((int)k == 1 || (st.size == was.size && st.mtime == was.mtime
                  && st.mtime_nsec == was.mtime_nsec), "and as it is found to be");
         f = rnfs_open_read(c, "rnfs_get.bin", &st, &data, &len);
         CHECK(f && st.size == sizes[i] && st.mtime == was.mtime
               && st.mtime_nsec == was.mtime_nsec && !st.is_dir, "opened, and what it is");
         CHECK(len <= sizes[i], "with content");
         if (len)
            memcpy(have, data, len);
         at = len;
         while (at < sizes[i])
         {
            int64_t got = rnfs_read(c, f, have + at, sizes[i] - at);
            CHECK(got > 0, "and the rest");
            at += (size_t)got;
         }
         CHECK(!memcmp(want, have, sizes[i]) && rnfs_close(c, f) == 0, "its content");
      }
      free(want);
      {
         const uint8_t *data;
         size_t         len;
         CHECK(!rnfs_open_read(c, "no_such", &st, &data, &len)
               && rnfs_get_status(c) == RNFS_STATUS_NOENT, "missing");
         CHECK(!rnfs_open_read(c, "/", &st, &data, &len), "a directory");
      }
      CHECK(rnfs_unlink(c, "rnfs_get.bin") == 0, "remove it");
   }

   /* LINK gives a file a second name, and takes no other's */
   CHECK(rnfs_stat(c, "rnfs_link.bin", &st) != 0, "no such name yet");
   if (rnfs_link(c, "rnfs_old.bin", "rnfs_link.bin") == 0)
   {
      CHECK(rnfs_stat(c, "rnfs_link.bin", &st) == 0 && st.size == 10
            && rnfs_stat(c, "rnfs_old.bin", &st) == 0 && st.size == 10, "both names");
      CHECK(rnfs_link(c, "rnfs_test.bin", "rnfs_link.bin") != 0
            && rnfs_get_status(c) == RNFS_STATUS_EXIST, "link onto a taken name is EXIST");
      CHECK(rnfs_rename(c, "rnfs_test.bin", "rnfs_old.bin") == 0, "rename over one of the names");
      CHECK(rnfs_stat(c, "rnfs_link.bin", &st) == 0 && st.size == 10, "the other name keeps the file");
      CHECK(rnfs_rename(c, "rnfs_old.bin", "rnfs_test.bin") == 0
            && rnfs_rename(c, "rnfs_link.bin", "rnfs_old.bin") == 0, "names as they were");
      CHECK(rnfs_link(c, "no_such", "rnfs_link.bin") != 0
            && rnfs_get_status(c) == RNFS_STATUS_NOENT, "link of a missing file is NOENT");
      printf("hard links: yes\n");
   }
   else
   {
      CHECK(rnfs_get_status(c) != RNFS_STATUS_NONE, "a refused link has an answer");
      printf("hard links: no (%u)\n", (unsigned)rnfs_get_status(c));
   }
   /* replaced, kept and removed only as it is known */
   {
      struct rnfs_stat was, other;
      int i2, rc;
      CHECK(rnfs_mkdir(c, "rnfs_s") == 0 && rnfs_mkdir(c, "rnfs_s/lock") == 0
            && rnfs_mkdir(c, "rnfs_s/lock") != 0 && rnfs_get_status(c) == RNFS_STATUS_EXIST, "a lock");
      CHECK(rnfs_rmdir(c, "rnfs_s/lock") == 0 && rnfs_stat(c, "rnfs_s/lock", &st) != 0, "and no more");
      for (i2 = 0; i2 < 2; i2++)
      {
         f = rnfs_open(c, i2 ? "rnfs_s/new" : "rnfs_s/a", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f && rnfs_write(c, f, big, 10 + i2) == 10 + i2 && rnfs_close(c, f) == 0, "a file");
      }
      CHECK(rnfs_stat(c, "rnfs_s/a", &was) == 0, "what it is");
      other = was;
      other.mtime_nsec ^= 1;
      rc = rnfs_replace_same(c, "rnfs_s/new", "rnfs_s/a", "rnfs_s/kept", "rnfs_s/lock", &other);
      if (rc > 0)
         printf("replaces what is known: no\n");
      else
      {
         CHECK(rc < 0 && rnfs_get_status(c) == RNFS_STATUS_NOT_SAME, "another by its date");
         other = was;
         other.size++;
         CHECK(rnfs_replace_same(c, "rnfs_s/new", "rnfs_s/a", NULL, "rnfs_s/lock", &other) < 0
               && rnfs_get_status(c) == RNFS_STATUS_NOT_SAME, "another by its size");
         CHECK(rnfs_remove_same(c, "rnfs_s/a", NULL, "rnfs_s/lock", &other) < 0
               && rnfs_get_status(c) == RNFS_STATUS_NOT_SAME, "nor is it removed");
         CHECK(rnfs_replace_same(c, "rnfs_s/new", "rnfs_s/b", NULL, "rnfs_s/lock", &was) < 0
               && rnfs_get_status(c) == RNFS_STATUS_NOENT, "none");
         CHECK(rnfs_mkdir(c, "rnfs_s/lock") == 0
               && rnfs_replace_same(c, "rnfs_s/new", "rnfs_s/a", NULL, "rnfs_s/lock", &was) < 0
               && rnfs_get_status(c) == RNFS_STATUS_LOCKED
               && rnfs_rmdir(c, "rnfs_s/lock") == 0, "locked, and the lock is left alone");
         CHECK(rnfs_stat(c, "rnfs_s/a", &st) == 0 && st.size == 10 && rnfs_stat(c, "rnfs_s/new", &st) == 0
               && rnfs_stat(c, "rnfs_s/kept", &st) != 0 && rnfs_stat(c, "rnfs_s/lock", &st) != 0, "all as it was");
         CHECK(rnfs_replace_same(c, "rnfs_s/no", "rnfs_s/a", "rnfs_s/kept", "rnfs_s/lock", &was) < 0
               && rnfs_get_status(c) != RNFS_STATUS_NOENT
               && rnfs_stat(c, "rnfs_s/kept", &st) != 0 && rnfs_stat(c, "rnfs_s/lock", &st) != 0
               && rnfs_stat(c, "rnfs_s/a", &st) == 0, "nothing to replace it with, and nothing left of that");
         CHECK(rnfs_replace_same(c, "rnfs_s/new", "rnfs_s/a", "rnfs_s/kept", "rnfs_s/lock", &was) == 0
               && rnfs_stat(c, "rnfs_s/a", &st) == 0 && st.size == 11
               && rnfs_stat(c, "rnfs_s/kept", &other) == 0 && other.size == 10
               && rnfs_stat(c, "rnfs_s/new", &other) != 0 && rnfs_stat(c, "rnfs_s/lock", &other) != 0, "replaced, and kept");
         was = st;
         f = rnfs_open(c, "rnfs_s/new", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f && rnfs_close(c, f) == 0, "another");
         CHECK(rnfs_replace_same(c, "rnfs_s/new", "rnfs_s/a", "rnfs_s/kept", "rnfs_s/lock", &was) < 0
               && rnfs_get_status(c) == RNFS_STATUS_EXIST && rnfs_stat(c, "rnfs_s/lock", &st) != 0
               && rnfs_stat(c, "rnfs_s/kept", &st) == 0 && st.size == 10, "a name that is taken");
         CHECK(rnfs_remove_same(c, "rnfs_s/a", "rnfs_s/aside", "rnfs_s/lock", &was) == 0
               && rnfs_stat(c, "rnfs_s/a", &st) != 0 && rnfs_stat(c, "rnfs_s/aside", &was) == 0, "set aside");
         CHECK(rnfs_remove_same(c, "rnfs_s/aside", NULL, "rnfs_s/lock", &was) == 0
               && rnfs_stat(c, "rnfs_s/aside", &st) != 0 && rnfs_stat(c, "rnfs_s/lock", &st) != 0, "removed");
         CHECK(rnfs_unlink(c, "rnfs_s/kept") == 0, "tidy");
         printf("replaces what is known: yes\n");
      }
      rnfs_unlink(c, "rnfs_s/new");
      rnfs_unlink(c, "rnfs_s/a");
      /* and put where there is none */
      f = rnfs_open(c, "rnfs_s/new", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
      CHECK(f && rnfs_write(c, f, big, 10) == 10 && rnfs_close(c, f) == 0, "a new file");
      if ((rc = rnfs_place_new(c, "rnfs_s/new", "rnfs_s/a")) == 1)
      {
         CHECK(rnfs_stat(c, "rnfs_s/new", &st) == 0 && rnfs_stat(c, "rnfs_s/a", &st) != 0, "nothing done");
         printf("puts a new file in place: no\n");
      }
      else
      {
         uint32_t calls;
         CHECK(rc == 0 && rnfs_stat(c, "rnfs_s/a", &st) == 0 && st.size == 10
               && rnfs_stat(c, "rnfs_s/new", &st) != 0, "in place");
         f = rnfs_open(c, "rnfs_s/new", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
         CHECK(f && rnfs_write(c, f, big, 11) == 11 && rnfs_close(c, f) == 0, "another");
         CHECK(rnfs_place_new(c, "rnfs_s/new", "rnfs_s/a") < 0
               && rnfs_get_status(c) == RNFS_STATUS_EXIST
               && rnfs_stat(c, "rnfs_s/a", &st) == 0 && st.size == 10
               && rnfs_stat(c, "rnfs_s/new", &st) == 0 && st.size == 11, "not over another");
         CHECK(rnfs_place_new(c, "rnfs_s/no", "rnfs_s/b") < 0
               && rnfs_get_status(c) == RNFS_STATUS_NOENT && rnfs_stat(c, "rnfs_s/b", &st) != 0, "none to put there");
         calls = rnfs_get_call_count(c);
         CHECK(rnfs_place_new(c, "rnfs_s/new", "rnfs_s/b") == 0
               && rnfs_get_call_count(c) - calls <= 1, "in one request");
         rnfs_unlink(c, "rnfs_s/b");
         printf("puts a new file in place: yes\n");
      }
      rnfs_unlink(c, "rnfs_s/new");
      rnfs_unlink(c, "rnfs_s/a");
      CHECK(rnfs_rmdir(c, "rnfs_s") == 0, "nothing is left in there");
   }
   CHECK(rnfs_unlink(c, "rnfs_old.bin") == 0, "unlink replaced");
   /* A call that gets no answer must not report the status of the one
    * before it: callers read NOENT as \"the file is not there\". First
    * a path refused before anything is sent, then a call whose
    * connection drops and whose redial fails, then the same call with
    * the server back, which must answer again. */
   {
      char longname[300];
      memset(longname, 'a', sizeof(longname) - 1);
      longname[sizeof(longname) - 1] = '\0';
      CHECK(rnfs_stat(c, longname, &st) != 0, "over-long name refused");
      CHECK(rnfs_get_status(c) == RNFS_STATUS_NONE, "refused path leaves no status");
      CHECK(rnfs_stat(c, "no_such", &st) != 0
            && rnfs_get_status(c) == RNFS_STATUS_NOENT, "stat missing again");
      rnfs_set_ports(c, 1, 1);
      CHECK(rnfs_get_fd(c) >= 0, "connected before the drop");
      shutdown(rnfs_get_fd(c), 2);
      CHECK(rnfs_stat(c, "no_such_either", &st) != 0, "stat without a server");
      CHECK(rnfs_get_status(c) == RNFS_STATUS_NONE, "unanswered call leaves no status");
      rnfs_set_ports(c, nport, mport);
      CHECK(rnfs_stat(c, "no_such_either", &st) != 0
            && rnfs_get_status(c) == RNFS_STATUS_NOENT, "stat missing after redial");
   }

   f = rnfs_open(c, "/rnfs_test.bin", RNFS_O_RDONLY);
   CHECK(f, "open");
   CHECK(rnfs_read(c, f, back, sizeof(back)) == (int64_t)sizeof(back), "read");
   CHECK(memcmp(big, back, sizeof(big)) == 0, "read content");
   CHECK(rnfs_read(c, f, small, sizeof(small)) == 0, "read at eof");
   CHECK(rnfs_seek(c, f, 100, 0) == 100, "seek");
   CHECK(rnfs_read(c, f, small, 10) == 10 && memcmp(small, big + 100, 10) == 0, "read after seek");
   CHECK(rnfs_seek(c, f, -5, 2) == (int64_t)sizeof(big) - 5, "seek end");
   CHECK(rnfs_read(c, f, small, 64) == 5, "short read at end");
   /* the read-ahead window: a run of small sequential reads, seeks
    * inside and outside it, a tiny window so its edges are crossed */
   {
      size_t pos = 0, ok = 1;
      rnfs_set_readahead(c, 4096);
      CHECK(rnfs_seek(c, f, 0, 0) == 0, "seek start");
      while (pos < sizeof(big) && ok)
      {
         size_t want = 1000;
         int64_t got = rnfs_read(c, f, small, want > sizeof(small) ? sizeof(small) : want);
         if (got <= 0 || memcmp(small, big + pos, (size_t)got) != 0)
            ok = 0;
         pos += (size_t)got;
      }
      CHECK(ok && pos == sizeof(big), "small sequential reads through the window");
      CHECK(rnfs_seek(c, f, 4090, 0) == 4090 && rnfs_read(c, f, small, 20) == 20
            && memcmp(small, big + 4090, 20) == 0, "read across a window edge");
      CHECK(rnfs_seek(c, f, 150000, 0) == 150000 && rnfs_read(c, f, small, 16) == 16
            && memcmp(small, big + 150000, 16) == 0, "read after a seek out of the window");
      CHECK(rnfs_seek(c, f, 150004, 0) == 150004 && rnfs_read(c, f, small, 8) == 8
            && memcmp(small, big + 150004, 8) == 0, "read inside the window after a seek");
      CHECK(rnfs_seek(c, f, -3, 2) == (int64_t)sizeof(big) - 3 && rnfs_read(c, f, small, 64) == 3
            && memcmp(small, big + sizeof(big) - 3, 3) == 0, "short read at end through the window");
      CHECK(rnfs_read(c, f, small, 64) == 0, "eof through the window");
      rnfs_set_readahead(c, 0);
      CHECK(rnfs_seek(c, f, 7, 0) == 7 && rnfs_read(c, f, small, 9) == 9
            && memcmp(small, big + 7, 9) == 0, "read with read-ahead off");
      rnfs_set_readahead(c, 1024 * 1024);
   }
   rnfs_close(c, f);

   CHECK(rnfs_mkdir(c, "rnfs_dir") == 0, "mkdir");
   CHECK(rnfs_rename(c, "rnfs_test.bin", "rnfs_dir/moved.bin") == 0, "rename");
   CHECK(rnfs_stat(c, "rnfs_dir/moved.bin", &st) == 0 && st.size == sizeof(big), "stat moved");
   f = rnfs_open(c, "rnfs_dir/moved.bin", RNFS_O_RDWR);
   CHECK(f && rnfs_ftruncate(c, f, 1000) == 0, "ftruncate");
   rnfs_close(c, f);
   CHECK(rnfs_stat(c, "rnfs_dir/moved.bin", &st) == 0 && st.size == 1000, "stat after truncate");

   d = rnfs_opendir(c, "");
   CHECK(d, "opendir");
   while ((e = rnfs_readdir(c, d)))
   {
      n++;
      if (strcmp(e->name, "rnfs_dir") == 0 && e->st.is_dir)
         sub = 1;
   }
   rnfs_closedir(c, d);
   d = rnfs_opendir(c, "rnfs_dir");
   CHECK(d, "opendir sub");
   while ((e = rnfs_readdir(c, d)))
      if (strcmp(e->name, "moved.bin") == 0 && e->st.size == 1000)
         found = 1;
   rnfs_closedir(c, d);
   CHECK(sub && found, "readdir");

   CHECK(rnfs_unlink(c, "rnfs_dir/moved.bin") == 0, "unlink");
   CHECK(rnfs_stat(c, "rnfs_dir/moved.bin", &st) != 0, "gone");
   CHECK(!rnfs_open(c, "no_such", RNFS_O_RDONLY), "open missing");

   /* NFSv3 opens in a directory walked recently cost one LOOKUP, not
    * one per component plus a GETATTR; a rename empties the cache so
    * a path through the old name does not resolve to the new one */
   if (argc <= 5 || atoi(argv[5]) != 4)
   {
      uint32_t before, cost;
      CHECK(rnfs_mkdir(c, "rnfs_dir/a") == 0, "mkdir a");
      CHECK(rnfs_mkdir(c, "rnfs_dir/a/b") == 0, "mkdir a/b");
      f = rnfs_open(c, "rnfs_dir/a/b/f.bin", RNFS_O_WRONLY | RNFS_O_CREAT | RNFS_O_TRUNC);
      CHECK(f != NULL, "create a/b/f.bin");
      rnfs_close(c, f);
      f = rnfs_open(c, "rnfs_dir/a/b/f.bin", RNFS_O_RDONLY);
      CHECK(f != NULL, "open a/b/f.bin");
      rnfs_close(c, f);
      before = rnfs_get_call_count(c);
      f = rnfs_open(c, "rnfs_dir/a/b/f.bin", RNFS_O_RDONLY);
      cost = rnfs_get_call_count(c) - before;
      CHECK(f != NULL, "open a/b/f.bin again");
      rnfs_close(c, f);
      printf("open three directories deep, directory known: %u call(s)\n", cost);
      CHECK(cost == 1, "an open in a known directory is one LOOKUP");
      CHECK(rnfs_rename(c, "rnfs_dir/a", "rnfs_dir/a2") == 0, "rename a");
      f = rnfs_open(c, "rnfs_dir/a2/b/f.bin", RNFS_O_RDONLY);
      CHECK(f != NULL, "open through the new name");
      rnfs_close(c, f);
      CHECK(!rnfs_open(c, "rnfs_dir/a/b/f.bin", RNFS_O_RDONLY), "old name gone");
      CHECK(rnfs_unlink(c, "rnfs_dir/a2/b/f.bin") == 0, "unlink a2/b/f.bin");
   }

   {
      retro_time_t t0 = cpu_features_get_time_usec();
      for (i = 0; i < 20; i++)
         CHECK(rnfs_ping(c) == 0, "null");
      printf("null latency: %.2f ms per request\n",
            (cpu_features_get_time_usec() - t0) / 1000.0 / 20);
   }
   if (argc > 5 && atoi(argv[5]) == 4)
      printf("minor version %u\n", rnfs_get_minor_version(c));
   rnfs_free(c);
   printf("ok: %s:%s (%u entries)\n", argv[1], argv[2], n);
   return 0;
}
