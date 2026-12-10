#ifndef __MODDING_H__
#define __MODDING_H__

#define RECOMP_IMPORT(mod, func) extern func;
#define RECOMP_EXPORT
#define RECOMP_PATCH
#define RECOMP_FORCE_PATCH
#define RECOMP_DECLARE_EVENT(func) extern void func;
#define RECOMP_CALLBACK(mod, event)
#define RECOMP_HOOK(func)
#define RECOMP_HOOK_RETURN(func)

#endif
