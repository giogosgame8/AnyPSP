    .set noreorder
#include "pspimport.s"
    IMPORT_START "LoadCoreForKernel", 0x00090000
    IMPORT_FUNC "LoadCoreForKernel", 0x05D915DB, sceKernelGetModuleIdListForKernel
