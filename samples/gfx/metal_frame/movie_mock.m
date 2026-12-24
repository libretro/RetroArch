/* SHIPPING_FRAME_VIEW */

static void test_movie_history_storage_mock(void)
{
   MockDevice *device = [MockDevice new];
   @autoreleasepool
   {
   MockContext *context = [MockContext new];
   metal_main_view_t *view = metal_main_view_new();
   struct frame_shader shader = { 2 };
   id<MTLTexture> first[3];
   context->device = device; view->context = context;
   view->shader = &shader; view->init_history = YES;
   view->movie_frame = YES; metal_main_view_set_size(view, CGSizeMake(7, 5));
   metal_main_view_update_history(view);
   for (unsigned i = 0; i < 3; i++)
   {
      first[i] = view->engine.frame.texture[i].view;
      assert(first[i] && first[i].pixelFormat == MTLPixelFormatRGBA8Unorm);
      for (unsigned j = 0; j < i; j++) assert(first[i] != first[j]);
   }
   metal_main_view_update_history(view);
   assert(view->engine.frame.texture[0].view == first[2]);
   assert(view->engine.frame.texture[1].view == first[0]);
   assert(view->engine.frame.texture[2].view == first[1]);
   view->movie_frame = NO; view->format = RPixelFormatBGRA8Unorm;
   metal_main_view_ensure_front(view);
   assert(view->engine.frame.texture[0].view.pixelFormat == MTLPixelFormatBGRA8Unorm);
   assert(view->engine.frame.texture[1].view == first[0]);
   view->format = RPixelFormatBGR10A2Unorm; metal_main_view_ensure_front(view);
   assert(view->engine.frame.texture[0].view.pixelFormat == MTLPixelFormatBGR10A2Unorm);
   view->movie_frame = YES; metal_main_view_set_size(view, CGSizeMake(9, 6)); metal_main_view_update_history(view);
   assert(view->engine.frame.texture[0].view.pixelFormat == MTLPixelFormatRGBA8Unorm);
   assert(view->engine.frame.texture[0].view.width == 9 && view->engine.frame.texture[0].view.height == 6);
   view->movie_hdr = YES; view->init_history = YES; metal_main_view_update_history(view);
   for (unsigned i = 0; i < 3; i++)
      assert(view->engine.frame.texture[i].view.pixelFormat == MTLPixelFormatRGBA16Float);
   view->format = RPixelFormatBGRA8Unorm;
   metal_main_view_clear_movie_frame(view);
   assert(!view->movie_frame && !view->movie_hdr && view->init_history);
   metal_main_view_update_history(view);
   for (unsigned i = 0; i < 3; i++)
      assert(view->engine.frame.texture[i].view.pixelFormat == MTLPixelFormatBGRA8Unorm);
   view->movie_frame = YES; view->movie_hdr = NO; view->init_history = YES; metal_main_view_update_history(view);
   for (unsigned i = 0; i < 3; i++)
      assert(view->engine.frame.texture[i].view.pixelFormat == MTLPixelFormatRGBA8Unorm);
   metal_main_view_free(view); [context release];
   }
   assert(!live_textures && [device retainCount] == 1); [device release];
   puts("Metal movie history mock: independent slots, rotation, resize and same-size CPU formats passed");
}

/* A hardware core's texture: drawn from where it can be, else copied, and
 * never written to by what comes after it */
static void test_core_texture_mock(void)
{
   MockDevice *device = [MockDevice new];
   @autoreleasepool
   {
   MockContext *context = [MockContext new];
   MockBuffer *buffer   = [MockBuffer new];
   metal_main_view_t *view      = metal_main_view_new();
   struct frame_shader shader = { 2 };
   MockTexture *a = [MockTexture new], *b = [MockTexture new];
   context->device = device; context->blit = buffer;
   buffer->_device  = [device retain]; view->context = context;
   a->_device = [device retain]; a->_width = 8; a->_height = 6;
   b->_device = [device retain]; b->_width = 8; b->_height = 6;
   a->_pixelFormat = b->_pixelFormat = MTLPixelFormatRGBA8Unorm;
   view->format = RPixelFormatBGRA8Unorm;
   view->loan_last = 3; view->pending_src = a;

   metal_main_view_update_texture(view, a, CGSizeMake(8, 6));
   assert(view->engine.frame.texture[0].view == a && view->front_lent);
   assert(view->engine.frame.texture[0].size_data.x == 8.0f);
   assert(view->loan_last == -1 && !view->pending_src);
   assert(live_textures == 2 && [a retainCount] == 2);
   metal_main_view_update_texture(view, b, CGSizeMake(8, 6));
   assert(view->engine.frame.texture[0].view == b && [a retainCount] == 1);

   /* A frame from memory, and a movie of the same format, get a texture
    * of their own */
   metal_main_view_clear_core_frame(view);
   assert(view->core_format == MTLPixelFormatInvalid);
   metal_main_view_update_history(view);
   assert(view->engine.frame.texture[0].view != b && !view->front_lent);
   assert(view->engine.frame.texture[0].view.pixelFormat == MTLPixelFormatBGRA8Unorm);
   metal_main_view_clear_core_frame(view);
   metal_main_view_update_texture(view, b, CGSizeMake(8, 6));
   view->movie_frame = YES;
   metal_main_view_update_history(view);
   assert(view->engine.frame.texture[0].view != b);
   assert(view->engine.frame.texture[0].view.pixelFormat == MTLPixelFormatRGBA8Unorm);

   /* A part of a texture, or one larger than it, is copied */
   buffer->sequence = 1;
   metal_main_view_update_texture(view, b, CGSizeMake(4, 9));
   assert(!view->movie_frame && !view->front_lent && buffer->sequence > 1);
   assert(view->engine.frame.texture[0].view != b);
   assert(view->engine.frame.texture[0].view.width == 4);
   assert(view->engine.frame.texture[0].view.height == 6);
   assert(view->engine.frame.texture[0].view.usage == MTLTextureUsageShaderRead);

   /* And so is each frame a preset keeps */
   view->shader = &shader; view->init_history = YES;
   buffer->sequence = 1;
   metal_main_view_update_texture(view, a, CGSizeMake(8, 6));
   {
      id<MTLTexture> first = view->engine.frame.texture[0].view;
      assert(first != a && first.pixelFormat == MTLPixelFormatRGBA8Unorm);
      buffer->sequence = 1;
      metal_main_view_update_texture(view, b, CGSizeMake(8, 6));
      assert(view->engine.frame.texture[1].view == first);
      assert(view->engine.frame.texture[0].view != first);
   }
   metal_main_view_free(view); [context release]; [buffer release];
   assert([a retainCount] == 1 && [b retainCount] == 1);
   [a release]; [b release];
   }
   assert(!live_textures && [device retainCount] == 1); [device release];
   puts("Metal core texture mock: lending, copies, history and what follows passed");
}

static unsigned planes_released;
static void planes_release(void *owner, uint64_t done, uint64_t value)
{
   assert(owner == &planes_released && done == 5 && value == 6);
   planes_released++;
}

/* Movie frames in memory: the planar conversion stood in for, the
 * shipping importer's checks, front slot, restore and release real */
static void test_movie_planes_mock(void)
{
   static const uint8_t planes[12] = { 0 };
   static const enum video_texture_update results[3] = {
      VIDEO_TEXTURE_UPDATE_REFUSED, VIDEO_TEXTURE_UPDATE_DROPPED,
      VIDEO_TEXTURE_UPDATE_DONE };
   unsigned r;
   MockDevice *device = [MockDevice new];
   for (r = 0; r < 3; r++)
   {
      @autoreleasepool
      {
         MockContext *context = [MockContext new];
         metal_main_view_t *view = metal_main_view_new();
         video_frame_import_t f;
         context->device = device; view->context = context;
         view->pending_src = (const void*)1; view->loan_last = 3;
         metal_main_view_set_size(view, CGSizeMake(3, 3));
         memset(&f, 0, sizeof(f));
         f.planar.planes[0] = planes; f.planar.planes[1] = planes + 8;
         f.planar.planes[2] = planes + 10; f.planar.strides[0] = 4;
         f.planar.strides[1] = f.planar.strides[2] = 2;
         f.planar.chroma_step = 1;
         f.dims = VIDEO_SCALE_PACK(4, 2); f.pixfmt = IMAGE_PIXFMT_I420;
         f.abandon = planes_release; f.owner = &planes_released;
         f.done = 5; f.done_value = 6;
         planes_released = 0;
         /* Refused before anything moves: no kernel, no size, not SDR */
         context->disable_planar = YES;
         assert(metal_main_view_import_movie_frame(view, &f) == VIDEO_TEXTURE_UPDATE_REFUSED);
         context->disable_planar = NO;
         f.dims = VIDEO_SCALE_PACK(0, 2);
         assert(metal_main_view_import_movie_frame(view, &f) == VIDEO_TEXTURE_UPDATE_REFUSED);
         f.dims = VIDEO_SCALE_PACK(4, 2); f.output_pixfmt = IMAGE_PIXFMT_FP16;
         assert(metal_main_view_import_movie_frame(view, &f) == VIDEO_TEXTURE_UPDATE_REFUSED);
         f.output_pixfmt = IMAGE_PIXFMT_8888;
         assert(!view->planes_calls && !view->history_updates && !planes_released);
         /* The conversion's answer */
         view->planes_result = results[r];
         assert(metal_main_view_import_movie_frame(view, &f) == results[r]);
         assert(view->planes_calls == 1 && view->planes_frame == &f && view->planes_into);
         if (results[r] == VIDEO_TEXTURE_UPDATE_DONE)
         {
            /* Converted into the front slot, RGBA8 at the movie's size */
            assert(view->planes_into == view->engine.frame.texture[0].view);
            assert(view->planes_into.pixelFormat == MTLPixelFormatRGBA8Unorm);
            assert(view->planes_into.width == 4 && view->planes_into.height == 2);
            assert(view->movie_frame && !view->movie_hdr && planes_released == 1);
            assert(view->size.width == 4 && view->size.height == 2);
            assert(!view->pending_src && view->loan_last == -1);
            assert(metal_main_view_import_movie_frame(view, &f) == VIDEO_TEXTURE_UPDATE_DONE
                  && planes_released == 2 && view->planes_calls == 2);
            assert(metal_main_view_import_movie_frame(view, NULL) == VIDEO_TEXTURE_UPDATE_DONE
                  && !view->movie_frame && planes_released == 2);
         }
         else
         {
            /* Put back as it was, the planes still the producer's to release */
            assert(!view->movie_frame && !planes_released);
            assert(!view->engine.frame.texture[0].view);
            assert(view->size.width == 3 && view->size.height == 3);
            assert(view->pending_src == (const void*)1 && view->loan_last == 3);
         }
         metal_main_view_free(view); [context release];
      }
   }
   assert(!live_textures && [device retainCount] == 1); [device release];
   puts("Metal movie planes mock: kernel, size and format refusals, drop, refusal and release passed");
}

static void test_movie_import_mock(void)
{
   unsigned ten, full, color, action;
   for (ten = 0; ten < 2; ten++) for (full = 0; full < 2; full++)
      for (color = 0; color < 4; color++) for (action = 0; action < 8; action++)
   {
      @autoreleasepool
      {
         bool hdr = color >= 2;
         bool refused = action == 1 || (action >= 3 && action <= 5) || (action == 6 && hdr) || action == 7;
         MockDevice *device = [MockDevice new];
         MockTexture *y = [MockTexture new], *uv = [MockTexture new], *out = [MockTexture new];
         MockSDRPipeline *pipeline = [MockSDRPipeline new];
         MockEvent *ready = [MockEvent new], *done = [MockEvent new];
         MTLSharedEventListener *listener = [MTLSharedEventListener new];
         MockBuffer *buffer = [MockBuffer new];
         MockContext *context = [MockContext new];
         metal_main_view_t *view = metal_main_view_new();
         metal_frame_source_t source;
         video_hw_frame_t frame;
         video_frame_import_t imported;
         context->device = device; context->blit = buffer;
         context->hdr_enabled = action != 6; device->fail_alloc = action == 7;
         context->frame_sdr_pipeline = action == 4 ? NULL : pipeline;
         view->context = context; RARCH_STRUCT_ASSIGN(view->engine.frame.texture[0].view, out);
         view->pending_src = (const void*)1; view->loan_last = 3;
         assert(metal_main_view_import_movie_frame(view, NULL) == VIDEO_TEXTURE_UPDATE_DONE);
         assert(view->pending_src == (const void*)1);
         y->_device = [device retain]; y->_width = 10; y->_height = 8;
         uv->_device = [device retain]; uv->_width = 5; uv->_height = 4;
         out->_device = [device retain]; out->_width = 7; out->_height = 5;
         y->_pixelFormat = ten ? MTLPixelFormatR16Unorm : MTLPixelFormatR8Unorm;
         uv->_pixelFormat = ten ? MTLPixelFormatRG16Unorm : MTLPixelFormatRG8Unorm;
         out->_pixelFormat = MTLPixelFormatRGBA8Unorm;
         pipeline->_device = [device retain]; buffer->_device = [device retain];
         memset(&source, 0, sizeof(source));
         source.device = device; source.planes[0] = y; source.planes[1] = uv;
         source.ready = ready; source.done = done; source.listener = listener;
         source.ready_value = 3; source.done_value = 7;
         source.width = 7; source.height = 5; source.crop_x = 2; source.crop_y = 2;
         source.pixfmt = ten ? IMAGE_PIXFMT_P010 : IMAGE_PIXFMT_NV12;
         source.color.primaries = source.color.matrix = hdr ? 9 : 1;
         source.color.transfer = color == 3 ? 18 : color == 2 ? 16 : color == 1 ? 13 : 1;
         if (action == 3) source.color.matrix = 10;
         source.color.range = full ? 2 : 1;
         for (unsigned i = 0; i < 3; i++) source.backing[i] = [MockBacking new];
         assert(metal_frame_create(&source, &frame));
         [y release]; [uv release];
         for (unsigned i = 0; i < 3; i++) [(id)source.backing[i] release];
         memset(&imported, 0, sizeof(imported));
         imported.image = frame.image; imported.owner = frame.owner; imported.abandon = frame.abandon;
         imported.wait = frame.wait; imported.wait_value = frame.wait_value;
         imported.done = frame.done; imported.done_value = frame.done_value;
         imported.pixfmt = frame.pixfmt; imported.dims = VIDEO_SCALE_PACK(7, 5);
         imported.crop_x = imported.crop_y = 2;
         imported.output_pixfmt = (hdr != (action == 5)) ? IMAGE_PIXFMT_FP16 : IMAGE_PIXFMT_8888;
         buffer->fail_encoder = action == 1;
         if (refused)
         {
            assert(metal_main_view_import_movie_frame(view, &imported) == VIDEO_TEXTURE_UPDATE_REFUSED);
            assert(!view->movie_frame && view->pending_src == (const void*)1);
            assert(view->loan_last == 3 && view->history_updates == ((action == 1 || action == 7) ? 1u : 0u));
            assert(!buffer->completion && view->engine.frame.texture[0].view == out);
            video_hw_frame_abandon(&frame);
         }
         else
         {
            assert(metal_main_view_import_movie_frame(view, &imported) == VIDEO_TEXTURE_UPDATE_DONE);
            assert(view->movie_frame && view->movie_hdr == hdr && !view->pending_src && view->loan_last == -1);
            assert(view->history_updates == 1 && view->viewport_updates == 1);
            assert(view->size.width == 7 && view->size.height == 5);
            assert(buffer->sequence == 3 && buffer->completion);
            assert(metal_main_view_import_movie_frame(view, NULL) == VIDEO_TEXTURE_UPDATE_DONE && !view->movie_frame);
         }
         [out release]; [pipeline release]; metal_main_view_free(view); [context release];
         if (action == 2) [buffer complete:MTLCommandBufferStatusError];
         assert(!done.signaledValue && live_backing == 3);
         [ready setSignaledValue:3];
         if (!refused && action != 2) [buffer complete:MTLCommandBufferStatusCompleted];
         assert(done.signaledValue == 7 && !live_backing && !live_textures && !live_sdr_pipelines);
         [buffer release]; [ready release]; [done release]; [listener release]; [device release];
      }
   }
   puts("Metal movie importer mock: 128 SDR/PQ/HLG conversion, capability, refusal, clear and retirement cases passed");
   test_movie_history_storage_mock();
   test_movie_planes_mock();
   test_core_texture_mock();
}
