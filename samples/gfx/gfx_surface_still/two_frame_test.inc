typedef struct
{
   void **surfaces;
   uint32_t **anim_2frame_pix;
   struct texture_image **images;
} input_overlay_t;
SHIPPING_FUNCTION
static gfx_surface_t *pair_surface(uint32_t *pixels)
{
   gfx_surface_src_t src;
   gfx_surface_t *s=gfx_surface_new_static(VIDEO_SCALE_PACK(4,2),TEXTURE_FILTER_NEAREST);
   if (!s) return NULL;
   src.pixels=pixels; src.payload=NULL; src.payload_free=NULL;
   src.pixfmt=IMAGE_PIXFMT_8888; src.rgba=false;
   if (gfx_surface_submit_external(s,&src,NULL,NULL)!=GFX_SURFACE_SUBMIT_DONE)
   {
      gfx_surface_free(s);
      return NULL;
   }
   return s;
}
int main(void)
{
   input_overlay_t ol;
   struct texture_image image, *images[1];
   void *surfaces[1];
   uint32_t frames[24],saved[24],*canvases[1],*heap;
   gfx_surface_t *s;
   unsigned i;
   int current=1,before,loads;
   if (baseline_main()) return 1;
   memset(&image,0,sizeof(image));
   /* stacked: frame 0's 8, its last row, frame 1's first row, frame 1's 8 */
   for (i=0;i<24;i++) frames[i]=0x10203040+i;
   memcpy(saved,frames,sizeof(saved));
   canvases[0]=frames; images[0]=&image;
   ol.surfaces=surfaces; ol.anim_2frame_pix=canvases; ol.images=images;
   /* a pair's surface has no slots: every frame goes up from the pair */
   s=pair_surface(frames);
   CHECK(s && !s->num_slots,"two-frame surface"); if (!s) return 1;
   surfaces[0]=s;
   loads=st_loads;
   for (i=0;i<2;i++)
   {
      CHECK(input_overlay_update_apng_frame(&ol,0,(int)i),"direct frame");
      CHECK(st_last_pixels==frames+i*16 && st_px_first==frames[i*16] && st_px_last==frames[i*16+7],"canvas not uploaded directly");
   }
   CHECK(st_loads==loads,"a press made a new texture: the page's handle would go stale");
   image.supports_rgba=true;
   CHECK(input_overlay_update_apng_frame(&ol,0,1) && st_seen_rgba,"RGBA order lost");
   image.supports_rgba=false;
   CHECK(input_overlay_update_apng_frame(&ol,0,1) && !st_seen_rgba,"BGRA order lost");
   canvases[0]=NULL;
   CHECK(!input_overlay_update_apng_frame(&ol,0,0),"missing canvas accepted");
   canvases[0]=frames;
   st_drop=1;
   if (input_overlay_update_apng_frame(&ol,0,0)) current=0;
   CHECK(current==0 && st_last_pixels==frames,"dropped frame not sent again");
   st_refuse=1;
   CHECK(input_overlay_update_apng_frame(&ol,0,1) && st_last_pixels==frames+16,"replacement lost canvas");
   s->inflight=1; before=st_updates;
   CHECK(!input_overlay_update_apng_frame(&ol,0,0) && st_updates==before,"inflight changed");
   s->inflight=0;
   CHECK(!memcmp(frames,saved,sizeof(saved)),"canvas modified");
   gfx_surface_free(s);
   /* Threaded: the video thread reads the pair where it lies, nothing
    * is copied for it, and a second press waits for the first */
   s=pair_surface(frames);
   CHECK(s,"queued surface"); if (!s) return 1;
   surfaces[0]=s;
   st_async=1;
   CHECK(input_overlay_update_apng_frame(&ol,0,1) && s->inflight,"not queued");
   CHECK(!input_overlay_update_apng_frame(&ol,0,0),"queued upload overwritten");
   st_flush();
   CHECK(st_last_pixels==frames+16 && st_px_first==frames[16] && st_px_last==frames[23],"queued frame not read from the pair");
   CHECK(input_overlay_update_apng_frame(&ol,0,0) && s->inflight,"released upload not taken again");
   st_flush();
   gfx_surface_free(s);
   /* A release with a press still out: the surface adopts the pair and
    * frees it at the completion, after the video thread has read it */
   heap=(uint32_t*)malloc(sizeof(frames));
   CHECK(heap!=NULL,"pair alloc"); if (!heap) return 1;
   memcpy(heap,frames,sizeof(frames));
   canvases[0]=heap;
   st_async=0;
   s=pair_surface(heap);
   CHECK(s,"adopt surface"); if (!s) return 1;
   surfaces[0]=s;
   st_async=1;
   CHECK(input_overlay_update_apng_frame(&ol,0,1) && s->inflight,"adopt not queued");
   CHECK(gfx_surface_free_adopt(s,heap),"in-flight pair not adopted");
   st_flush();
   CHECK(st_last_pixels==heap+16,"adopted pair not read");
   st_async=0;
   CHECK(st_live==0,"texture leak");
   printf("%s: two-frame pair uploaded where it lies, queued and adopted\n",failures ? "FAILED" : "PASS");
   return failures ? 1 : 0;
}
