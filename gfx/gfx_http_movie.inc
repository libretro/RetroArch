/* Seekable HTTP input for the native movie decoder. Each job owns its
 * connection; the decode worker never enters the menu task queue. */
#include <net/net_http.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#define MOVIE_HTTP_BLOCK (2 * 1024 * 1024)

struct movie_http_block
{
   const char *url;
   char validator[256];
   size_t start;
   size_t length;
   size_t total;
   retro_atomic_int_t cancel;
   uint8_t bytes[MOVIE_HTTP_BLOCK];
};

struct movie_http_reader
{
   char *url;
   struct movie_http_block *current;
   struct movie_http_block *next;
#ifdef HAVE_THREADS
   sthread_t *worker;
#endif
};

static bool movie_http_receive(void *userdata, const void *bytes, size_t count)
{
   struct movie_http_block *block = (struct movie_http_block*)userdata;
   if (count > sizeof(block->bytes) - block->length)
      return false;
   memcpy(block->bytes + block->length, bytes, count);
   block->length += count;
   return true;
}

static void movie_http_fetch(void *userdata)
{
   struct movie_http_block *block = (struct movie_http_block*)userdata;
   struct http_connection_t *conn = net_http_connection_new(block->url, "GET", NULL);
   struct http_t *http = NULL;
   char headers[sizeof(block->validator) + 128], expected[96];
   const char *range;
   size_t total = 0;
   size_t last = block->start + MIN(sizeof(block->bytes) - 1, SIZE_MAX - block->start);
   block->length = 0;
   if (!conn)
      return;
   snprintf(headers, sizeof(headers), "Range: bytes=%llu-%llu\r\nAccept-Encoding: identity\r\n%s%s%s",
         (unsigned long long)block->start, (unsigned long long)last,
         *block->validator ? "If-Range: " : "", block->validator,
         *block->validator ? "\r\n" : "");
   net_http_connection_set_headers(conn, headers);
   net_http_connection_set_sink(conn, movie_http_receive, block);
   if (net_http_connection_iterate(conn) && net_http_connection_done(conn))
      http = net_http_new_isolated(conn);
   net_http_connection_free(conn);
   if (!http)
      return;
   while (!net_http_update(http, NULL, NULL))
   {
      if (retro_atomic_load_relaxed_int(&block->cancel))
         goto invalid;
      net_http_wait(http, 50);
   }
   range = net_http_header(http, "Content-Range");
   if (net_http_status(http) == 206 && !net_http_error(http) && block->length && range)
   {
      int n = snprintf(expected, sizeof(expected), "bytes %llu-%llu/",
            (unsigned long long)block->start,
            (unsigned long long)(block->start + block->length - 1));
      if (n > 0 && !strncmp(range, expected, n))
      {
         const char *p = range + n;
         while (*p >= '0' && *p <= '9')
         {
            unsigned digit = *p++ - '0';
            if (total > (SIZE_MAX - digit) / 10)
               goto invalid;
            total = total * 10 + digit;
         }
         if (!*p && total > block->start
               && (!block->total || total == block->total)
               && block->length == MIN(total - block->start, sizeof(block->bytes)))
         {
            if (!block->total)
            {
               const char *tag = net_http_header(http, "ETag");
               if (!tag || *tag != '"')
                  tag = net_http_header(http, "Last-Modified");
               if (tag && strlen(tag) < sizeof(block->validator) && !strpbrk(tag, "\r\n"))
                  strlcpy(block->validator, tag, sizeof(block->validator));
            }
            block->total = total;
            net_http_delete(http);
            return;
         }
      }
   }
invalid:
   block->length = 0;
   net_http_delete(http);
}

static void movie_http_join(struct movie_http_reader *reader)
{
#ifdef HAVE_THREADS
   if (reader->worker)
   {
      sthread_join(reader->worker);
      reader->worker = NULL;
   }
#endif
}

static void movie_http_close(void *userdata)
{
   struct movie_http_reader *reader = (struct movie_http_reader*)userdata;
   if (reader->next)
      retro_atomic_store_relaxed_int(&reader->next->cancel, 1);
   movie_http_join(reader);
   free(reader->current);
   free(reader->next);
   free(reader->url);
   free(reader);
}

static int64_t movie_http_read(void *userdata, uint64_t offset, uint8_t *dst, size_t size)
{
   struct movie_http_reader *reader = (struct movie_http_reader*)userdata;
   size_t left = size;
   while (left)
   {
      struct movie_http_block *block = reader->current;
      size_t count, pos;
      if (offset >= block->total)
         return -1;
      if (offset < block->start || offset - block->start >= block->length)
      {
         bool prefetched = offset >= reader->next->start
               && offset - reader->next->start < MOVIE_HTTP_BLOCK;
         if (!prefetched)
            retro_atomic_store_relaxed_int(&reader->next->cancel, 1);
         movie_http_join(reader);
         if (prefetched && offset - reader->next->start < reader->next->length)
         {
            reader->current = reader->next;
            reader->next = block;
            block = reader->current;
         }
         else
         {
            block->start = (size_t)offset;
            retro_atomic_store_relaxed_int(&block->cancel, 0);
            movie_http_fetch(block);
            if (!block->length)
               return -1;
         }
      }
      pos = (size_t)offset - block->start;
      count = MIN(left, block->length - pos);
      memcpy(dst, block->bytes + pos, count);
#ifdef HAVE_THREADS
      if (!reader->worker && block->length < block->total - block->start
            && pos + count >= block->length / 2)
      {
         reader->next->start = block->start + block->length;
         reader->next->total = block->total;
         reader->next->length = 0;
         retro_atomic_store_relaxed_int(&reader->next->cancel, 0);
         reader->worker = sthread_create(movie_http_fetch, reader->next);
      }
#endif
      dst += count;
      offset += count;
      left -= count;
   }
   return size;
}

static data_transfer_t *movie_http_open(const char *url, size_t keep)
{
   struct movie_http_reader *reader;
   data_transfer_t *dt = NULL;
   if (!data_transfer_reserve_supported())
      return NULL;
   reader = (struct movie_http_reader*)calloc(1, sizeof(*reader));
   if (!reader)
      return NULL;
   reader->current = (struct movie_http_block*)calloc(1, sizeof(*reader->current));
   reader->next = (struct movie_http_block*)calloc(1, sizeof(*reader->next));
   reader->url = strdup(url);
   if (reader->current && reader->next && reader->url)
   {
      char *fragment = strchr(reader->url, '#');
      if (fragment)
         *fragment = 0;
      reader->next->url = reader->current->url = reader->url;
      movie_http_fetch(reader->current);
      strlcpy(reader->next->validator, reader->current->validator, sizeof(reader->next->validator));
      if (reader->current->length)
         dt = data_transfer_open_window_reader(reader->current->total, keep,
               movie_http_read, reader);
   }
   if (dt)
      data_transfer_set_release(dt, movie_http_close);
   else
      movie_http_close(reader);
   return dt;
}
