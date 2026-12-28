#include <mtp/mtp_server.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK 65536u
#define HEADER 12u
#define META_LIMIT (16u * 1024u * 1024u)
#define ALL 0xffffffffu
#define MAX_PAYLOAD (ALL - HEADER - 1u)

enum protocol_code
{
   MTP_SESSION_CLOSED = 0x2003,
   MTP_UNSUPPORTED = 0x2005,
   MTP_BAD_STORAGE = 0x2008,
   MTP_BAD_FORMAT = 0x2014,
   MTP_NO_OBJECT_INFO = 0x2015,
   MTP_BUSY = 0x2019,
   MTP_BAD_DEVICE_PROPERTY = 0x200a,
   MTP_SESSION_OPEN = 0x201e,
   MTP_BAD_PROPERTY = 0xa801,
   MTP_UNSUPPORTED_GROUP = 0xa807,
   MTP_UNSUPPORTED_DEPTH = 0xa808,
   MTP_FRIENDLY_NAME = 0xd402
};

enum operation
{
   DEVICE = 0x1001,
   OPEN_SESSION,
   CLOSE_SESSION,
   STORES,
   STORAGE,
   COUNT,
   HANDLES,
   INFO,
   GET,
   DELETE_OBJECT = 0x100b,
   SEND_INFO,
   SEND_OBJECT,
   DEVICE_DESC = 0x1014,
   DEVICE_VALUE,
   SET_DEVICE_VALUE,
   MOVE_OBJECT = 0x1019,
   COPY_OBJECT,
   PARTIAL,
   PROPERTIES = 0x9801,
   DESCRIPTION,
   VALUE,
   SET_VALUE,
   PROPERTY_LIST,
   REFERENCES = 0x9810,
   PARTIAL64 = 0x95c1,
   SEND_PARTIAL,
   TRUNCATE_OBJECT,
   BEGIN_EDIT,
   END_EDIT
};

enum property
{
   STORE = 0xdc01,
   FORMAT,
   PROTECTION,
   SIZE,
   FILENAME = 0xdc07,
   PARENT = 0xdc0b,
   UID = 0xdc41,
   DISPLAY_NAME = 0xdc44
};

struct operation_info
{
   uint16_t code;
   unsigned args;
};
static const struct operation_info operations[] = {
    {DEVICE, 0},        {OPEN_SESSION, 1}, {CLOSE_SESSION, 0},
    {STORES, 0},        {STORAGE, 1},      {COUNT, 3},
    {HANDLES, 3},       {INFO, 1},         {GET, 1},
    {DELETE_OBJECT, 1}, {SEND_INFO, 2},    {SEND_OBJECT, 0},
    {MOVE_OBJECT, 3},   {COPY_OBJECT, 3},  {PARTIAL, 3},
    {PARTIAL64, 4},     {PROPERTIES, 1},   {DESCRIPTION, 2},
    {VALUE, 2},         {SET_VALUE, 2},    {PROPERTY_LIST, 5},
    {DEVICE_DESC, 1},   {DEVICE_VALUE, 1}, {SET_DEVICE_VALUE, 1},
    {REFERENCES, 1},    {SEND_PARTIAL, 4}, {TRUNCATE_OBJECT, 3},
    {BEGIN_EDIT, 1},    {END_EDIT, 1}};
#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))
static const uint16_t properties[] = {
    STORE, FORMAT, PROTECTION, SIZE, FILENAME, PARENT, UID, DISPLAY_NAME};

struct mtp_server
{
   struct mtp_store fs;
   const struct mtp_io *io;
   uint32_t session, transaction, pending, expected, editing;
   uint32_t arg[5], reply[3], matches;
   unsigned replies;
   uint16_t op;
   unsigned char *buf;
   size_t used, capacity;
   int failed;
   struct mtp_object object;
};

static uint16_t get16(const unsigned char *p)
{
   return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}

static uint32_t get32(const unsigned char *p)
{
   return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static void put32(unsigned char *p, uint32_t x)
{
   p[0] = (unsigned char)x;
   p[1] = (unsigned char)(x >> 8);
   p[2] = (unsigned char)(x >> 16);
   p[3] = (unsigned char)(x >> 24);
}

/* Metadata is length-prefixed. Bound growth even for a wildcard query. */
static void number(struct mtp_server *s, uint64_t x, unsigned width)
{
   unsigned i;
   if (s->failed)
      return;
   if (s->used + width > s->capacity)
   {
      unsigned char *b;
      if (s->capacity >= META_LIMIT)
      {
         s->failed = 1;
         return;
      }
      b = (unsigned char *)realloc(s->buf, s->capacity * 2);
      if (!b)
      {
         s->failed = 1;
         return;
      }
      s->buf = b;
      s->capacity *= 2;
   }
   for (i = 0; i < width; i++)
   {
      s->buf[s->used++] = (unsigned char)x;
      x >>= 8;
   }
}

static void word(struct mtp_server *s, uint16_t x)
{
   number(s, x, 2);
}

static void dword(struct mtp_server *s, uint32_t x)
{
   number(s, x, 4);
}

static void ascii(struct mtp_server *s, const char *str)
{
   number(s, *str ? strlen(str) + 1 : 0, 1);
   if (*str)
   {
      while (*str)
         word(s, (uint16_t)*str++);
      word(s, 0);
   }
}

static int valid_name(const uint16_t *name)
{
   unsigned i;
   if (!*name)
      return 0;
   for (i = 0; i < 255 && name[i]; i++)
   {
      unsigned c = name[i];
      if (c < 32 || c == '/' || c == '\\' || c == ':')
         return 0;
      if (c >= 0xd800 && c <= 0xdfff)
      {
         if (c >= 0xdc00 || ++i >= 255 || name[i] < 0xdc00 || name[i] > 0xdfff)
            return 0;
      }
   }
   return i < 255 && name[i - 1] != '.' && name[i - 1] != ' ';
}

static void filename(struct mtp_server *s, const uint16_t *name)
{
   unsigned n = 0, i;
   if (!valid_name(name))
   {
      s->failed = 1;
      return;
   }
   while (name[n])
      n++;
   number(s, n + 1, 1);
   for (i = 0; i <= n; i++)
      word(s, name[i]);
}

static int parse_name(uint16_t *out, const unsigned char *p, size_t len)
{
   unsigned i, count;
   if (!len)
      return 0;
   count = *p++;
   if (count < 2 || 1 + count * 2 > len)
      return 0;
   for (i = 0; i < count; i++)
   {
      out[i] = get16(p + 2 * i);
      if (!out[i] && i + 1 < count)
         return 0;
   }
   return !out[count - 1] && valid_name(out);
}

static void header(struct mtp_server *s, uint32_t size, uint16_t type,
                   uint16_t code)
{
   put32(s->buf, size);
   put32(s->buf + 4, type | ((uint32_t)code << 16));
   put32(s->buf + 8, s->transaction);
}

static int transmit(struct mtp_server *s, size_t n, int final)
{
   return s->io->send(s->io->userdata, s->buf, n, final);
}

static int receive_bytes(struct mtp_server *s, size_t n)
{
   return s->io->receive(s->io->userdata, s->buf, n);
}

static int available(const struct mtp_store *fs, uint16_t op)
{
   switch (op)
   {
      case SEND_PARTIAL:
      case TRUNCATE_OBJECT:
      case BEGIN_EDIT:
      case END_EDIT:
         return fs->begin_edit != NULL;
      case SEND_INFO:
      case SEND_OBJECT:
         return fs->create != NULL;
      case DELETE_OBJECT:
         return fs->erase != NULL;
      case SET_VALUE:
         return fs->rename_object != NULL;
      case COPY_OBJECT:
      case MOVE_OBJECT:
         return fs->relocate != NULL;
   }
   return 1;
}

static void device_info(struct mtp_server *s)
{
   unsigned i, n = 0;
   word(s, 100);
   dword(s, 6);
   word(s, 100);
   ascii(s, s->fs.begin_edit ? "microsoft.com: 1.0; android.com: 1.0;"
                             : "microsoft.com: 1.0;");
   word(s, 0);
   for (i = 0; i < LENGTH(operations); i++)
      n += available(&s->fs, operations[i].code);
   dword(s, n);
   for (i = 0; i < LENGTH(operations); i++)
      if (available(&s->fs, operations[i].code))
         word(s, operations[i].code);
   dword(s, 0);
   dword(s, 1);
   word(s, MTP_FRIENDLY_NAME);
   dword(s, 0);
   dword(s, 2);
   word(s, MTP_FILE);
   word(s, MTP_FOLDER);
   ascii(s, "libretro");
   ascii(s, s->fs.model);
   ascii(s, "1.0");
   ascii(s, s->fs.serial);
}

static uint16_t storage_info(struct mtp_server *s)
{
   uint64_t total, free_bytes;
   uint16_t rc = s->fs.space(s->fs.userdata, &total, &free_bytes);
   if (rc != MTP_OK)
      return rc;
   word(s, 4);
   word(s, 2);
   word(s, s->fs.create || s->fs.begin_edit || s->fs.erase || s->fs.relocate ||
                   s->fs.rename_object
               ? 0
               : 1);
   number(s, total, 8);
   number(s, free_bytes, 8);
   dword(s, ALL);
   ascii(s, "Storage");
   ascii(s, "");
   return MTP_OK;
}

static void object_info(struct mtp_server *s, const struct mtp_object *o)
{
   unsigned i;
   dword(s, MTP_STORE_ID);
   word(s, o->format);
   word(s, 0);
   dword(s, o->size > ALL ? ALL : (uint32_t)o->size);
   word(s, 0);
   for (i = 0; i < 6; i++)
      dword(s, 0);
   dword(s, o->parent);
   word(s, o->format == MTP_FOLDER ? 1 : 0);
   dword(s, 0);
   dword(s, 0);
   filename(s, o->name);
   ascii(s, "");
   ascii(s, "");
   ascii(s, "");
}

static uint16_t datatype(uint32_t prop)
{
   switch (prop)
   {
      case STORE:
      case PARENT:
         return 6;
      case PROTECTION:
      case FORMAT:
         return 4;
      case SIZE:
         return 8;
      case UID:
         return 10;
      case FILENAME:
      case DISPLAY_NAME:
         return 0xffff;
   }
   return 0;
}

static void describe(struct mtp_server *s, uint16_t prop)
{
   uint16_t type = datatype(prop);
   word(s, prop);
   word(s, type);
   number(s, prop == FILENAME && s->fs.rename_object, 1);
   if (type == 0xffff)
      ascii(s, "");
   else
      number(s, 0, 1u << (type / 2 - 1));
   dword(s, 0);
   number(s, 0, 1);
}

static void value(struct mtp_server *s, const struct mtp_object *o,
                  uint16_t prop)
{
   switch (prop)
   {
      case STORE:
         dword(s, MTP_STORE_ID);
         break;
      case PARENT:
         dword(s, o->parent);
         break;
      case FORMAT:
         word(s, o->format);
         break;
      case PROTECTION:
         word(s, 0);
         break;
      case SIZE:
         number(s, o->size, 8);
         break;
      case UID:
         number(s, o->persistent_id, 8);
         number(s, MTP_STORE_ID, 8);
         break;
      case FILENAME:
      case DISPLAY_NAME:
         filename(s, o->name);
         break;
   }
}

static uint16_t visit(void *ctx, const struct mtp_object *o)
{
   struct mtp_server *s = (struct mtp_server *)ctx;
   const uint32_t *a = s->arg;
   unsigned i;
   if (a[1] && a[1] != o->format)
      return MTP_OK;
   if (s->op == PROPERTY_LIST)
   {
      if (a[0] != ALL && !(a[0] && o->handle == a[0]) &&
          !(a[4] && o->parent == a[0]) && !(a[0] == 0 && a[4] == ALL))
         return MTP_OK;
      for (i = 0; i < LENGTH(properties); i++)
      {
         uint16_t prop = properties[i];
         if (a[2] != ALL && a[2] != prop)
            continue;
         dword(s, o->handle);
         word(s, prop);
         word(s, datatype(prop));
         value(s, o, prop);
         s->matches++;
      }
   }
   else
   {
      if (a[2] && o->parent != (a[2] == MTP_ROOT ? 0 : a[2]))
         return MTP_OK;
      if (s->op == HANDLES)
         dword(s, o->handle);
      s->matches++;
   }
   return s->failed ? MTP_ERROR : MTP_OK;
}

static uint16_t lookup(struct mtp_server *s, uint32_t handle)
{
   if (!handle || handle == ALL)
      return MTP_BAD_HANDLE;
   return s->fs.stat(s->fs.userdata, handle, &s->object);
}

static uint16_t enumerate(struct mtp_server *s)
{
   uint32_t *a = s->arg;
   uint16_t rc;
   s->matches = 0;
   if (s->op == PROPERTY_LIST)
   {
      if (a[3])
         return MTP_UNSUPPORTED_GROUP;
      if (a[4] > 1 && a[4] != ALL)
         return MTP_UNSUPPORTED_DEPTH;
      if (!datatype(a[2]) && a[2] != ALL)
         return MTP_BAD_PROPERTY;
      if (a[0] && a[0] != ALL)
      {
         if (a[4] == ALL)
            return MTP_UNSUPPORTED_DEPTH;
         rc = lookup(s, a[0]);
         if (rc != MTP_OK)
            return rc;
      }
   }
   else if (a[0] != MTP_STORE_ID && a[0] != ALL)
      return MTP_BAD_STORAGE;
   if (s->op != COUNT)
      dword(s, 0);
   if (s->op == PROPERTY_LIST && a[0] && a[0] != ALL && !a[4])
      rc = visit(s, &s->object);
   else if (s->fs.children && s->op == PROPERTY_LIST && a[0] != ALL
         && a[4] == 1)
   {
      rc = a[0] ? visit(s, &s->object) : (uint16_t)MTP_OK;
      if (rc == MTP_OK && (!a[0] || s->object.format == MTP_FOLDER))
         rc = s->fs.children(s->fs.userdata, a[0], visit, s);
   }
   else if (s->fs.children && s->op != PROPERTY_LIST && a[2])
      rc = s->fs.children(s->fs.userdata, a[2] == MTP_ROOT ? 0 : a[2],
            visit, s);
   else
      rc = s->fs.list(s->fs.userdata, visit, s);
   if (s->op == COUNT)
      s->reply[s->replies++] = s->matches;
   else
      put32(s->buf + HEADER, s->matches);
   return rc;
}

static uint16_t download(struct mtp_server *s)
{
   uint64_t offset = 0, remaining = s->object.size;
   uint32_t *a = s->arg;
   int first = 1;
   if (s->object.format == MTP_FOLDER)
      return MTP_BAD_HANDLE;
   if (s->op != GET)
   {
      uint32_t limit = a[2];
      offset = a[1];
      if (s->op == PARTIAL64)
      {
         offset |= (uint64_t)a[2] << 32;
         limit = a[3];
      }
      remaining = offset >= remaining ? 0 : remaining - offset;
      if (remaining > limit)
         remaining = limit;
      s->reply[s->replies++] = (uint32_t)remaining;
   }
   header(s, remaining > MAX_PAYLOAD ? ALL : (uint32_t)remaining + HEADER, 2,
          s->op);
   do
   {
      size_t start = first ? HEADER : 0;
      size_t n = CHUNK - start;
      if (remaining < n)
         n = (size_t)remaining;
      if (n)
      {
         uint16_t rc =
             s->fs.read(s->fs.userdata, a[0], offset, s->buf + start, n);
         if (rc != MTP_OK)
            return first ? rc : 0;
      }
      remaining -= n;
      if (!transmit(s, n + start, !remaining))
         return 0;
      first = 0;
      offset += n;
   } while (remaining);
   return MTP_OK;
}

static void cancel_upload(struct mtp_server *s)
{
   if (s->pending)
      s->fs.finish(s->fs.userdata, s->pending, 0);
   s->pending = 0;
}

static void cancel_edit(struct mtp_server *s)
{
   if (s->editing)
      s->fs.finish(s->fs.userdata, s->editing, 0);
   s->editing = 0;
}

/* Drain the declared data phase on a storage error so that the next
 * command starts on a container boundary. Transport errors instead
 * invalidate the session and roll back all staged writes. */
static uint16_t upload(struct mtp_server *s, uint32_t size)
{
   uint32_t offset = 0, handle = s->pending;
   uint64_t base = 0;
   uint16_t rc = MTP_OK;
   if (s->op == SEND_PARTIAL)
   {
      handle = s->editing;
      base = s->arg[1] | ((uint64_t)s->arg[2] << 32);
      if (!handle || handle != s->arg[0] || size != s->arg[3] ||
          base + size < base)
         rc = MTP_BAD_PARAMETER;
   }
   else if (s->expected != ALL && size != s->expected)
      rc = MTP_INCOMPLETE;
   while (offset < size)
   {
      size_t n = size - offset;
      if (n > CHUNK)
         n = CHUNK;
      if (!receive_bytes(s, n))
         return 0;
      if (rc == MTP_OK)
         rc = s->fs.write(s->fs.userdata, handle, base + offset, s->buf, n);
      offset += (uint32_t)n;
   }
   if (s->op == SEND_PARTIAL)
   {
      if (rc == MTP_OK)
         s->reply[s->replies++] = size;
      else
         cancel_edit(s);
      return rc;
   }
   s->pending = 0;
   if (rc != MTP_OK)
   {
      s->fs.finish(s->fs.userdata, handle, 0);
      return rc;
   }
   return s->fs.finish(s->fs.userdata, handle, 1);
}

static int valid_parent(struct mtp_server *s, uint32_t parent)
{
   return !parent ||
          (lookup(s, parent) == MTP_OK && s->object.format == MTP_FOLDER);
}

static uint16_t incoming(struct mtp_server *s)
{
   unsigned char *p = s->buf;
   struct mtp_object *o = &s->object;
   uint32_t len, parent;
   uint16_t rc;
   if (!receive_bytes(s, HEADER) || get16(p + 4) != 2 ||
       get16(p + 6) != s->op || get32(p + 8) != s->transaction ||
       get32(p) < HEADER || get32(p) == ALL)
      return 0;
   len = get32(p) - HEADER;
   if (s->op == SEND_OBJECT || s->op == SEND_PARTIAL)
      return upload(s, len);
   if (len > CHUNK || (len && !receive_bytes(s, len)))
      return 0;
   if (s->op == SET_DEVICE_VALUE)
      return s->arg[0] == MTP_FRIENDLY_NAME ? (uint16_t)MTP_DENIED
                                             : (uint16_t)MTP_BAD_DEVICE_PROPERTY;
   if (s->op == SET_VALUE)
   {
      if (s->arg[1] != FILENAME)
         return MTP_BAD_PROPERTY;
      rc = lookup(s, s->arg[0]);
      if (rc != MTP_OK)
         return rc;
      if (!parse_name(o->name, p, len) || len != 1u + 2u * p[0])
         return MTP_BAD_NAME;
      return s->fs.rename_object(s->fs.userdata, s->arg[0], o->name);
   }
   if (len < 53)
      return MTP_NO_OBJECT_INFO;
   if (s->arg[0] && s->arg[0] != MTP_STORE_ID)
      return MTP_BAD_STORAGE;
   parent = s->arg[1] == MTP_ROOT ? 0 : s->arg[1];
   if (!valid_parent(s, parent))
      return MTP_BAD_PARENT;
   memset(o, 0, sizeof(*o));
   o->parent = parent;
   o->format = get16(p + 4);
   o->size = get32(p + 8);
   if (o->format != MTP_FILE && o->format != MTP_FOLDER)
      return MTP_BAD_FORMAT;
   if (!parse_name(o->name, p + 52, len - 52))
      return MTP_BAD_NAME;
   s->expected = (uint32_t)o->size;
   rc = s->fs.create(s->fs.userdata, o);
   if (rc != MTP_OK)
      return rc;
   if (o->format == MTP_FOLDER)
   {
      rc = s->fs.finish(s->fs.userdata, o->handle, 1);
      if (rc != MTP_OK)
         return rc;
   }
   else
      s->pending = o->handle;
   s->reply[0] = MTP_STORE_ID;
   s->reply[1] = parent;
   s->reply[2] = o->handle;
   s->replies = 3;
   return MTP_OK;
}

static uint16_t object_command(struct mtp_server *s)
{
   uint32_t *a = s->arg;
   struct mtp_store *fs = &s->fs;
   uint16_t rc;

   rc = lookup(s, a[0]);
   if (rc != MTP_OK)
      return rc;
   switch (s->op)
   {
      case BEGIN_EDIT:
         if (s->editing || s->object.format == MTP_FOLDER)
            return MTP_DENIED;
         rc = fs->begin_edit(fs->userdata, a[0]);
         if (rc == MTP_OK)
            s->editing = a[0];
         return rc;
      case REFERENCES:
         dword(s, 0);
         return MTP_OK;
      case INFO:
         object_info(s, &s->object);
         return MTP_OK;
      case GET:
      case PARTIAL:
      case PARTIAL64:
         return download(s);
      case VALUE:
         if (!datatype(a[1]))
            return MTP_BAD_PROPERTY;
         value(s, &s->object, (uint16_t)a[1]);
         return MTP_OK;
      case DELETE_OBJECT:
         if (a[1] && a[1] != s->object.format)
            return MTP_BAD_FORMAT;
         return fs->erase(fs->userdata, a[0]);
      case MOVE_OBJECT:
      case COPY_OBJECT:
         if (a[1] != MTP_STORE_ID)
            return MTP_BAD_STORAGE;
         if (a[2] == MTP_ROOT)
            a[2] = 0;
         if (a[2] == a[0] || !valid_parent(s, a[2]))
            return MTP_BAD_PARENT;
         if (s->op == COPY_OBJECT)
            s->replies = 1;
         return fs->relocate(fs->userdata, a[0], a[2],
                             s->replies ? s->reply : NULL);
   }
   return MTP_UNSUPPORTED;
}

static uint16_t dispatch(struct mtp_server *s, unsigned argc)
{
   unsigned i;
   uint32_t *a = s->arg;
   uint16_t rc;
   struct mtp_store *fs = &s->fs;
   if (s->op != SEND_OBJECT)
      cancel_upload(s);
   if (!s->session && s->op != DEVICE && s->op != OPEN_SESSION)
      return MTP_SESSION_CLOSED;
   for (i = 0; i < LENGTH(operations); i++)
      if (operations[i].code == s->op)
         break;
   if (i == LENGTH(operations) || !available(fs, s->op))
      return MTP_UNSUPPORTED;
   if (s->editing &&
       (s->op == SEND_INFO || s->op == MOVE_OBJECT || s->op == COPY_OBJECT ||
        s->op == SET_VALUE || s->op == DELETE_OBJECT))
      return MTP_BUSY;
   if (argc < operations[i].args)
      return MTP_BAD_PARAMETER;
   switch (s->op)
   {
      case DEVICE:
         device_info(s);
         return MTP_OK;
      case OPEN_SESSION:
         if (!a[0])
            return MTP_BAD_PARAMETER;
         if (s->session)
         {
            s->reply[s->replies++] = s->session;
            return MTP_SESSION_OPEN;
         }
         s->session = a[0];
         return MTP_OK;
      case DEVICE_DESC:
      case DEVICE_VALUE:
         if (a[0] != MTP_FRIENDLY_NAME)
            return MTP_BAD_DEVICE_PROPERTY;
         if (s->op == DEVICE_DESC)
         {
            word(s, MTP_FRIENDLY_NAME);
            word(s, 0xffff);
            number(s, 0, 1);
            ascii(s, fs->model);
         }
         ascii(s, fs->model);
         if (s->op == DEVICE_DESC)
            number(s, 0, 1);
         return MTP_OK;
      case SET_DEVICE_VALUE:
      case SEND_PARTIAL:
         return incoming(s);
      case TRUNCATE_OBJECT:
         if (!s->editing || s->editing != a[0])
            return MTP_BAD_HANDLE;
         rc = fs->truncate_object(fs->userdata, a[0],
                                  a[1] | ((uint64_t)a[2] << 32));
         if (rc != MTP_OK)
            cancel_edit(s);
         return rc;
      case END_EDIT:
         if (!s->editing || s->editing != a[0])
            return MTP_BAD_HANDLE;
         s->editing = 0;
         return fs->finish(fs->userdata, a[0], 1);
      case CLOSE_SESSION:
         cancel_edit(s);
         s->session = 0;
         return MTP_OK;
      case STORES:
         dword(s, 1);
         dword(s, MTP_STORE_ID);
         return MTP_OK;
      case STORAGE:
         if (a[0] != MTP_STORE_ID)
            return MTP_BAD_STORAGE;
         return storage_info(s);
      case COUNT:
      case HANDLES:
      case PROPERTY_LIST:
         return enumerate(s);
      case SEND_INFO:
      case SET_VALUE:
         return incoming(s);
      case SEND_OBJECT:
         if (!s->pending)
            return MTP_NO_OBJECT_INFO;
         return incoming(s);
      case PROPERTIES:
         dword(s, LENGTH(properties));
         for (i = 0; i < LENGTH(properties); i++)
            word(s, properties[i]);
         return MTP_OK;
      case DESCRIPTION:
         if (!datatype(a[0]))
            return MTP_BAD_PROPERTY;
         describe(s, (uint16_t)a[0]);
         return MTP_OK;
   }
   return object_command(s);
}

static int transaction(struct mtp_server *s)
{
   unsigned i, argc;
   uint32_t len;
   uint16_t rc;
   if (!receive_bytes(s, HEADER))
      return 0;
   len = get32(s->buf);
   if (get16(s->buf + 4) != 1 || len < HEADER || len > 32 || len % 4)
      return 0;
   s->op = get16(s->buf + 6);
   s->transaction = get32(s->buf + 8);
   argc = (len - HEADER) / 4;
   if (argc && !receive_bytes(s, len - HEADER))
      return 0;
   memset(s->arg, 0, sizeof(s->arg));
   for (i = 0; i < argc; i++)
      s->arg[i] = get32(s->buf + i * 4);
   s->used = HEADER;
   s->replies = 0;
   s->failed = 0;
   rc = dispatch(s, argc);
   if (!rc)
      return 0;
   if (s->failed)
      rc = MTP_ERROR;
   if (rc == MTP_OK && s->used > HEADER)
   {
      header(s, (uint32_t)s->used, 2, s->op);
      if (!transmit(s, s->used, 1))
         return 0;
   }
   if (rc != MTP_OK && rc != MTP_SESSION_OPEN)
      s->replies = 0;
   len = HEADER + 4 * s->replies;
   header(s, len, 3, rc);
   for (i = 0; i < s->replies; i++)
      put32(s->buf + HEADER + i * 4, s->reply[i]);
   return transmit(s, len, 1);
}

struct mtp_server *mtp_server_new(const struct mtp_store *fs)
{
   struct mtp_server *s;
   if (!fs || !fs->space || !fs->list || !fs->stat || !fs->read ||
       ((fs->create || fs->begin_edit) && (!fs->write || !fs->finish)) ||
       (fs->begin_edit && !fs->truncate_object) ||
       (fs->model && strlen(fs->model) > 254) ||
       (fs->serial && strlen(fs->serial) > 254))
      return NULL;
   s = (struct mtp_server *)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->buf = (unsigned char *)malloc(CHUNK);
   if (!s->buf)
   {
      free(s);
      return NULL;
   }
   s->capacity = CHUNK;
   s->fs = *fs;
   if (!fs->model)
      s->fs.model = "MTP Storage";
   if (!fs->serial)
      s->fs.serial = "0000000000000001";
   return s;
}

int mtp_server_step(struct mtp_server *s, const struct mtp_io *io)
{
   int ok;
   if (!s || !io || !io->receive || !io->send)
      return 0;
   s->io = io;
   ok = transaction(s);
   s->io = NULL;
   if (!ok)
      mtp_server_reset(s);
   return ok;
}

void mtp_server_reset(struct mtp_server *s)
{
   if (s)
   {
      cancel_upload(s);
      cancel_edit(s);
      s->session = 0;
   }
}

void mtp_server_free(struct mtp_server *s)
{
   if (!s)
      return;
   mtp_server_reset(s);
   free(s->buf);
   free(s);
}
