/* Private storage for the row callbacks borrowed by one decoder.
 * Keep the active member alive until image_transfer_free(). */
#ifndef IMAGE_TRANSFER_ROWS_H
#define IMAGE_TRANSFER_ROWS_H

#include <formats/image.h>
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#ifdef HAVE_RJPEG
#include <formats/rjpeg.h>
#endif
#ifdef HAVE_RTGA
#include <formats/rtga.h>
#endif
#ifdef HAVE_RBMP
#include <formats/rbmp.h>
#endif
#ifdef HAVE_RWEBP
#include <formats/rwebp.h>
#endif

union image_transfer_rows
{
   char unused;
#ifdef HAVE_RPNG
   struct rpng_out_rows png;
#endif
#ifdef HAVE_RJPEG
   struct rjpeg_rows jpeg;
#endif
#ifdef HAVE_RTGA
   struct rtga_rows tga;
#endif
#ifdef HAVE_RBMP
   struct rbmp_rows bmp;
#endif
#ifdef HAVE_RWEBP
   struct rwebp_rows webp;
#endif
};

static bool image_transfer_bind_rows(union image_transfer_rows *hooks,
      void *data, enum image_type_enum type,
      bool (*size)(void *user, unsigned width, unsigned height),
      void (*done)(void *user, unsigned y, const uint8_t *px),
      void *user)
{
   (void)hooks;
   (void)size;
   (void)done;
   (void)user;
   if (!data)
      return false;
   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         {
            struct rpng_out_rows *rows = &hooks->png;
            rows->size = size;
            rows->done = done;
            rows->user = user;
            rpng_set_rows((rpng_t*)data, rows);
            return true;
         }
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         {
            struct rwebp_rows *rows = &hooks->webp;
            rows->size = size;
            rows->done = done;
            rows->user = user;
            rwebp_set_rows((rwebp_t*)data, rows);
            return true;
         }
#else
         break;
#endif
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         {
            struct rbmp_rows *rows = &hooks->bmp;
            rows->size = size;
            rows->done = done;
            rows->user = user;
            rbmp_set_rows((rbmp_t*)data, rows);
            return true;
         }
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         {
            struct rjpeg_rows *rows = &hooks->jpeg;
            rows->size = size;
            rows->row  = NULL;
            rows->done = done;
            rows->user = user;
            rjpeg_set_rows((rjpeg_t*)data, rows);
            return true;
         }
#else
         break;
#endif
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         {
            struct rtga_rows *rows = &hooks->tga;
            rows->size = size;
            rows->row  = NULL;
            rows->done = done;
            rows->user = user;
            rtga_set_rows((rtga_t*)data, rows);
            return true;
         }
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

#endif
