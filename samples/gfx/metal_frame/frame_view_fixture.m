/* Real main view GPU import and texture/history helpers, without window/UI. */
#ifdef __APPLE__
typedef NativeContext FrameContext;
#else
typedef MockContext FrameContext;
typedef NSSize CGSize;
#define CGSizeMake NSMakeSize
#endif
enum { RPixelFormatBGRA8Unorm, RPixelFormatBGRX8Unorm, RPixelFormatBGR10A2Unorm, RPixelFormatB5G6R5Unorm };
#define metal_format_direct(format) ((format) != RPixelFormatB5G6R5Unorm)
typedef struct texture
{
   __unsafe_unretained id<MTLTexture> view;
   struct { float x, y, z, w; } size_data;
} texture_t;
struct frame_shader { int history_size; };
typedef struct
{
   __unsafe_unretained FrameContext *context;
   bool resize_render_targets;
   BOOL movie_frame, movie_hdr, front_lent;
   MTLPixelFormat core_format;
   const void *pending_src;
   int loan_last, format;
   unsigned history_updates, viewport_updates;
   CGSize size;
   struct frame_shader *shader;
   bool init_history;
   struct { struct { texture_t texture[4]; } frame; } engine;
   texture_t movie_previous[4];
   /* The planar conversion, stood in for: what it was given and says */
   const video_frame_import_t *planes_frame;
   __unsafe_unretained id<MTLTexture> planes_into;
   unsigned planes_calls;
   enum video_texture_update planes_result;
} metal_main_view_t;
static void metal_main_view_ensure_front(metal_main_view_t *view);
static void metal_main_view_clear_movie_frame(metal_main_view_t *view);
static void metal_main_view_init_texture(metal_main_view_t *view, texture_t *t,
      MTLTextureDescriptor *td);
static void metal_main_view_sync_viewport(metal_main_view_t *view) { view->viewport_updates++; }
static void metal_main_view_set_size(metal_main_view_t *view, CGSize size) { view->size = size; }
static enum video_texture_update metal_main_view_convert_movie_planes(metal_main_view_t *view,
      const video_frame_import_t *frame, id<MTLTexture> texture)
{
   view->planes_calls++; view->planes_frame = frame; view->planes_into = texture;
   return view->planes_result;
}
static metal_main_view_t *metal_main_view_new(void)
{
   metal_main_view_t *view = (metal_main_view_t *)calloc(1, sizeof(*view));
   assert(view);
   return view;
}
static void metal_main_view_free(metal_main_view_t *view)
{
   for (unsigned i = 0; i < 4; i++)
   {
      RARCH_STRUCT_ASSIGN(view->engine.frame.texture[i].view, nil);
      RARCH_STRUCT_ASSIGN(view->movie_previous[i].view, nil);
   }
   free(view);
}
/* SHIPPING_FRAME_METHODS */
