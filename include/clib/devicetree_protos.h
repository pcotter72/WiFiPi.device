#ifndef CLIB_DEVICETREE_PROTOS_H
#define CLIB_DEVICETREE_PROTOS_H
#include <exec/types.h>
APTR DT_OpenKey(CONST_STRPTR name);
void DT_CloseKey(APTR key);
APTR DT_GetChild(APTR key, APTR prev);
APTR DT_FindProperty(APTR key, CONST_STRPTR property);
APTR DT_GetProperty(APTR key, APTR prev);
ULONG DT_GetPropLen(APTR property);
CONST_STRPTR DT_GetPropName(APTR property);
CONST_APTR DT_GetPropValue(APTR property);
APTR DT_GetParent(APTR key);
CONST_STRPTR DT_GetKeyName(APTR key);
APTR DT_FindPropertyRecursive(APTR key, CONST_STRPTR property);
#endif
