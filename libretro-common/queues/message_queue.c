/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (message_queue.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <queues/message_queue.h>

struct queue_elem
{
   /* Message then title follow the header. msg_size includes the NUL
    * or is zero for an absent message. Any spare space starts with a
    * NUL when there is no title. */
   size_t msg_size;
   size_t capacity;
   unsigned duration;
   unsigned prio;
   enum message_queue_icon icon;
   enum message_queue_category category;
};

bool msg_queue_initialize(msg_queue_t *queue, size_t len)
{
   struct queue_elem **elems = NULL;

   /* The heap is len + 1 slots; SIZE_MAX would wrap that to nothing. */
   if (!queue || len == (size_t)-1)
      return false;

   if (!(elems = (struct queue_elem**)
            calloc(len + 1, sizeof(struct queue_elem*))))
      return false;

   queue->tmp                = NULL;
   queue->elems              = elems;
   queue->ptr                = 1;
   queue->size               = len + 1;

   return true;
}

/**
 * msg_queue_new:
 * @len              : maximum size of message
 *
 * Creates a message queue with maximum size different messages.
 *
 * Returns: NULL if allocation error, pointer to a message queue
 * if successful. Has to be freed manually.
 **/
msg_queue_t *msg_queue_new(size_t len)
{
   msg_queue_t *queue = (msg_queue_t*)malloc(sizeof(*queue));

   if (!msg_queue_initialize(queue, len))
   {
      if (queue)
         free(queue);
      return NULL;
   }

   return queue;
}

/**
 * msg_queue_free:
 * @queue             : pointer to queue object
 *
 * Frees message queue..
 **/
void msg_queue_free(msg_queue_t *queue)
{
   if (!queue)
      return;
   msg_queue_clear(queue);
   free(queue->elems);
   free(queue);
}

bool msg_queue_deinitialize(msg_queue_t *queue)
{
   if (!queue)
      return false;
   msg_queue_clear(queue);
   free(queue->elems);
   queue->elems   = NULL;
   queue->tmp = NULL;
   queue->ptr     = 0;
   queue->size    = 0;
   return true;
}

/**
 * msg_queue_push:
 * @queue             : pointer to queue object
 * @msg               : message to add to the queue
 * @prio              : priority level of the message
 * @duration          : how many times the message can be pulled
 *                      before it vanishes (E.g. show a message for
 *                      3 seconds @ 60fps = 180 duration). Zero is
 *                      taken as one.
 *
 * Push a new message onto the queue. Silent when the queue is full
 * or an allocation fails; msg_queue_try_push() says so instead.
 **/
static bool msg_queue_push_internal(msg_queue_t *queue, const char *msg,
      unsigned prio, unsigned duration,
      const char *title,
      enum message_queue_icon icon, enum message_queue_category category,
      bool flush)
{
   size_t tmp_ptr = 0;
   struct queue_elem *new_elem = NULL;

   size_t msg_len, title_len, block_len;
   char *block;

   if (!queue || queue->size <= 1 || (!flush && queue->ptr >= queue->size))
      return false;

   msg_len   = msg   ? strlen(msg)   + 1 : 0;
   title_len = title ? strlen(title) + 1 : 0;
   block_len = sizeof(struct queue_elem);
   if (msg_len > (size_t)-1 - block_len)
      return false;
   block_len += msg_len;
   if (title_len > (size_t)-1 - block_len)
      return false;
   block_len += title_len;

   if (flush)
   {
      /* A flush ends the lifetime of the last pull. Reuse its storage
       * for per-frame status text, or the front if it was never pulled. */
      struct queue_elem *reuse = queue->tmp;
      if (!reuse && queue->ptr > 1)
         reuse = queue->elems[1];
      /* Allow the status line to shrink and grow again without
       * retaining a large notification for a small counter. */
      if (reuse && reuse->capacity >= msg_len + title_len
            && reuse->capacity - (msg_len + title_len) <= 256)
      {
         if (reuse == queue->tmp)
            queue->tmp = NULL;
         else
            queue->elems[1] = NULL;
         new_elem = reuse;
      }
      if (queue->ptr > 1 || queue->tmp)
         msg_queue_clear(queue);
   }

   if (!new_elem)
   {
      if (!(new_elem = (struct queue_elem*)malloc(block_len)))
         return false;
      new_elem->capacity = msg_len + title_len;
   }
   block = (char*)(new_elem + 1);
   new_elem->msg_size = msg_len;
   if (msg)
      memcpy(block, msg, msg_len);
   if (title)
      memcpy(block + msg_len, title, title_len);
   else if (msg_len < new_elem->capacity)
      block[msg_len] = '\0';

   /* A duration is pulls: a message asked for none at all is shown
    * once and gone, not kept until something replaces it. Nothing in
    * the tree asks for zero; a core's message shorter than a frame
    * rounds to it. */
   new_elem->duration            = duration ? duration : 1;
   new_elem->prio                = prio;
   new_elem->icon                = icon;
   new_elem->category            = category;

   queue->elems[queue->ptr]      = new_elem;

   tmp_ptr                       = queue->ptr++;

   while (tmp_ptr > 1)
   {
      struct queue_elem *parent  = queue->elems[tmp_ptr >> 1];
      struct queue_elem *child   = queue->elems[tmp_ptr];

      if (child->prio <= parent->prio)
         break;

      queue->elems[tmp_ptr >> 1] = child;
      queue->elems[tmp_ptr]      = parent;

      tmp_ptr >>= 1;
   }
   return true;
}

bool msg_queue_try_push(msg_queue_t *queue, const char *msg,
      unsigned prio, unsigned duration,
      const char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   return msg_queue_push_internal(queue, msg, prio, duration, title, icon,
         category, false);
}

void msg_queue_replace(msg_queue_t *queue, const char *msg,
      unsigned prio, unsigned duration,
      const char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   msg_queue_push_internal(queue, msg, prio, duration, title, icon,
         category, true);
}

void msg_queue_push(msg_queue_t *queue, const char *msg,
      unsigned prio, unsigned duration,
      char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   msg_queue_try_push(queue, msg, prio, duration, title, icon, category);
}

/**
 * msg_queue_clear:
 * @queue             : pointer to queue object
 *
 * Clears out everything in the queue.
 **/
void msg_queue_clear(msg_queue_t *queue)
{
   size_t i;

   if (!queue)
      return;

   for (i = 1; i < queue->ptr; i++)
   {
      if (queue->elems[i])
      {
         free(queue->elems[i]);
         queue->elems[i] = NULL;
      }
   }
   queue->ptr     = 1;
   free(queue->tmp);
   queue->tmp = NULL;
}

/* Takes the front out of the heap: the last node moves into the hole
 * and sifts down on priority. The nodes are [1, ptr) with ptr the next
 * free index, so a child is a node only below ptr; the vacated index
 * is cleared. The caller owns the front it is handed. */
static struct queue_elem *msg_queue_remove_front(msg_queue_t *queue)
{
   struct queue_elem *front = queue->elems[1];
   size_t pos               = 1;

   queue->ptr--;
   queue->elems[1]          = queue->elems[queue->ptr];
   queue->elems[queue->ptr] = NULL;

   while ((pos << 1) < queue->ptr)
   {
      size_t child = pos << 1;
      size_t right = child + 1;
      struct queue_elem *tmp;
      if (     right < queue->ptr
            && queue->elems[right]->prio > queue->elems[child]->prio)
         child = right;
      if (queue->elems[pos]->prio >= queue->elems[child]->prio)
         break;
      tmp                 = queue->elems[pos];
      queue->elems[pos]   = queue->elems[child];
      queue->elems[child] = tmp;
      pos                 = child;
   }
   return front;
}

static struct queue_elem *msg_queue_pull_front(msg_queue_t *queue)
{
   struct queue_elem *front;
   if (!queue || queue->ptr <= 1)
      return NULL;

   front = queue->elems[1];
   if (--front->duration == 0)
   {
      /* Keep the last pull readable until the next pull or clear. */
      free(queue->tmp);
      queue->tmp = msg_queue_remove_front(queue);
   }
   return front;
}

/**
 * msg_queue_pull:
 * @queue             : pointer to queue object
 *
 * Pulls highest priority message in queue.
 *
 * Returns: NULL if no message in queue, otherwise a string
 * containing the message.
 **/
const char *msg_queue_pull(msg_queue_t *queue)
{
   struct queue_elem *front = msg_queue_pull_front(queue);
   return front && front->msg_size ? (const char*)(front + 1) : NULL;
}

static void msg_queue_copy_text(char *dst, size_t capacity,
      const char *src, size_t size)
{
   if (!size)
      dst[0] = '\0';
   else if (size <= capacity)
      memcpy(dst, src, size);
   else
   {
      memcpy(dst, src, capacity - 1);
      dst[capacity - 1] = '\0';
   }
}

void msg_queue_pull_copy(msg_queue_t *queue, char *dst, size_t capacity)
{
   struct queue_elem *front = msg_queue_pull_front(queue);
   if (!dst || !capacity)
      return;
   if (!front)
      dst[0] = '\0';
   else
      msg_queue_copy_text(dst, capacity, (const char*)(front + 1),
            front->msg_size);
}

/**
 * msg_queue_extract:
 * @queue             : pointer to queue object
 * @queue_entry       : pointer to external queue entry struct
 *
 * Removes highest priority message from queue, copying
 * contents into queue_entry struct.
 *
 * Returns: false if no messages in queue, otherwise true
 **/
bool msg_queue_extract(msg_queue_t *queue, msg_queue_entry_t *queue_entry)
{
   struct queue_elem *front  = NULL;

   if (!queue || queue->ptr == 1 || !queue_entry)
      return false;

   front = msg_queue_remove_front(queue);

   queue_entry->duration = front->duration;
   queue_entry->prio     = front->prio;
   queue_entry->icon     = front->icon;
   queue_entry->category = front->category;
   msg_queue_copy_text(queue_entry->msg, sizeof(queue_entry->msg),
         (const char*)(front + 1), front->msg_size);
   if (front->msg_size < front->capacity)
   {
      const char *title = (const char*)(front + 1) + front->msg_size;
      size_t available = front->capacity - front->msg_size;
      const char *end = (const char*)memchr(title, 0,
            available < sizeof(queue_entry->title)
            ? available : sizeof(queue_entry->title));
      msg_queue_copy_text(queue_entry->title, sizeof(queue_entry->title),
            title, end ? (size_t)(end - title) + 1 : available);
   }
   else
      queue_entry->title[0] = '\0';

   free(front);

   return true;
}

bool msg_queue_consume(msg_queue_t *queue, msg_queue_consumer_t cb)
{
   struct queue_elem *front;
   char *msg;
   size_t len;
   const size_t limit = sizeof(((msg_queue_entry_t*)0)->msg) - 1;

   if (!queue || queue->ptr <= 1 || !cb)
      return false;

   /* Detach before calling out so even a queue clear cannot invalidate
    * the borrowed string. The node owns both strings in one block. */
   front = msg_queue_remove_front(queue);
   msg = (char*)(front + 1);
   len = front->msg_size ? front->msg_size - 1 : 0;
   if (len > limit)
   {
      len = limit;
      msg[len] = '\0';
   }
   cb(front->msg_size ? msg : "", len, front->duration, front->category);
   free(front);
   return true;
}

/**
 * msg_queue_size:
 * @queue             : pointer to queue object
 *
 * Fetches number of messages in queue.
 *
 * Returns: Number of messages in queue.
 **/
size_t msg_queue_size(msg_queue_t *queue)
{
   if (!queue || queue->ptr <= 1)
      return 0;

   return queue->ptr - 1;
}
