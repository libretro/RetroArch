/* Stand-in: what gfx/drivers_context/orbis_ctx.c needs of Piglet. */
#ifndef CTX_STAND_IN_PIGLET_H
#define CTX_STAND_IN_PIGLET_H
#include <stdint.h>
#include <stdbool.h>
typedef struct { uint32_t id, width, height; } SceWindow;
typedef struct
{
   uint32_t size, flags, processOrder;
   uint32_t systemSharedMemorySize, videoSharedMemorySize;
   uint32_t maxMappedFlexibleMemory, drawCommandBufferSize;
   uint32_t lcueResourceBufferSize;
   uint32_t dbgPosCmd_0x40, dbgPosCmd_0x44, dbgPosCmd_0x48, dbgPosCmd_0x4C;
   uint32_t unk_0x5C;
} ScePglConfig;
#define SCE_PGL_FLAGS_USE_COMPOSITE_EXT   1
#define SCE_PGL_FLAGS_USE_FLEXIBLE_MEMORY 2
bool scePigletSetConfigurationVSH(const ScePglConfig *config);
#endif
